#!/usr/bin/env python3
"""a2sshgw -- Stage-1 private SSHv2 -> Wozix telnet gateway (A2-2034).

OpenSSH on the gateway host does all SSH work (key-gated authorized_keys, ForceCommand).
This program is the ForceCommand.  It pumps bytes between the SSH session's PTY
and the Apple //e Wozix telnet service on the private link (default
192.0.2.2:23, an RFC 5737 documentation address; set A2_APPLE_IP / --host).

The W5100 has a single port-23 socket, so the gateway's main job is to never
strand it:

  * single-session flock: only one gateway owns the //e at a time.  A second
    SSH client gets a clear "busy" message and exit code 3 (no TCP dial).
  * graceful teardown: SIGTERM/SIGINT/SIGHUP, SSH-side EOF and idle timeout all
    send "exit\\r\\n" to the guest, half-close (FIN), and wait --exit-wait
    seconds for the guest's FIN before closing.  W5100 port 23 frees at once.
  * telnet: IAC negotiation is answered (DO ECHO/SGA, everything else
    refused), subnegotiations are swallowed, IAC IAC <-> 0xFF is escaped, so
    the SSH tty never sees protocol bytes.
  * CRLF: client CR (Enter in a raw tty) or LF becomes NVT CR LF; a lone LF
    from the guest becomes CR LF on the SSH tty.
  * guardrails: --idle-timeout, --max-session, --audit-log (JSON lines),
    --read-only-banner (notice printed before bridging), private-target guard.

Stdlib only (Python 3.8+).  No credentials are stored or prompted for.

Exit codes: 0 guest/SSH side closed, 2 idle or session limit, 3 busy (lock
held), 4 policy refusal (non-private target), 5 signal teardown, 1 error.
"""
import argparse
import errno
import fcntl
import ipaddress
import json
import math
import os
import select
import signal
import socket
import sys
import termios
import time
import tty

IAC, DONT, DO, WONT, WILL, SB, SE = 255, 254, 253, 252, 251, 250, 240
OPT_ECHO, OPT_SGA = 1, 3
ACCEPT_WILL = {OPT_ECHO, OPT_SGA}  # server may echo and suppress go-ahead

EXIT_OK, EXIT_ERR, EXIT_IDLE, EXIT_BUSY, EXIT_POLICY, EXIT_SIGNAL = 0, 1, 2, 3, 4, 5

DEFAULT_LOCK = os.path.join(
    os.environ.get("A2_LOCKS_DIR", "/run/lock/a2sshgw"), "physical-telnet.lock")


def enter_raw_tty(fd):
    """Put a tty fd into raw mode without discarding pending input.

    `tty.setraw` defaults to TCSAFLUSH, which throws away whatever the
    client typed before the gateway started (A2-2385/A2-2391).  Applying
    the raw mode with TCSANOW preserves early input; the caller keeps
    the returned saved attrs and hands them to `restore_tty`.
    Raises termios.error for a non-tty fd.
    """
    return tty.setraw(fd, termios.TCSANOW)


def restore_tty(fd, saved):
    """Restore saved tty attrs once pending output has drained.

    TCSADRAIN (never TCSAFLUSH) so input typed at teardown is not
    silently discarded either.  A None saved attrs is a no-op, and a
    termios.error on restore must never mask the session result.
    """
    if saved is None:
        return
    try:
        termios.tcsetattr(fd, termios.TCSADRAIN, saved)
    except termios.error:
        pass


class Audit:
    def __init__(self, path):
        self.path = path
        self.sid = "%d-%d" % (int(time.time()), os.getpid())

    def __call__(self, event, **kw):
        if not self.path:
            return
        rec = {"ts": time.strftime("%Y-%m-%dT%H:%M:%S%z"), "sid": self.sid,
               "event": event, "user": os.environ.get("USER", ""),
               "ssh_client": os.environ.get("SSH_CLIENT", "")}
        rec.update(kw)
        try:
            with open(self.path, "a") as f:
                f.write(json.dumps(rec, sort_keys=True) + "\n")
        except OSError:
            pass  # auditing must never take the session down


class Telnet:
    """Incremental RFC 854 decoder; returns (data, replies)."""

    def __init__(self):
        self.state = 0  # 0 data, 1 IAC, 2 IAC verb, 3 SB, 4 SB IAC
        self.verb = 0
        self.answered = set()

    def decode(self, buf):
        out, rep = bytearray(), bytearray()
        for b in buf:
            s = self.state
            if s == 0:
                if b == IAC:
                    self.state = 1
                else:
                    out.append(b)
            elif s == 1:
                if b == IAC:
                    out.append(IAC)
                    self.state = 0
                elif b in (DO, DONT, WILL, WONT):
                    self.verb, self.state = b, 2
                elif b == SB:
                    self.state = 3
                else:
                    self.state = 0  # NOP/GA/etc: drop
            elif s == 2:
                self.state = 0
                key = (self.verb, b)
                if key in self.answered:
                    continue  # no negotiation loops
                self.answered.add(key)
                if self.verb == WILL:
                    rep += bytes((IAC, DO if b in ACCEPT_WILL else DONT, b))
                elif self.verb == DO:
                    rep += bytes((IAC, WONT, b))
                # WONT/DONT: acknowledged silently
            elif s == 3:
                if b == IAC:
                    self.state = 4
            elif s == 4:
                self.state = 0 if b == SE else 3
        return bytes(out), bytes(rep)


def encode_client(buf, last_cr):
    """SSH tty -> NVT.  Returns (bytes, last_was_cr)."""
    out = bytearray()
    for b in buf:
        if b == 0x0D:
            out += b"\r\n"
        elif b == 0x0A:
            if not last_cr:
                out += b"\r\n"
        elif b == IAC:
            out += bytes((IAC, IAC))
        else:
            out.append(b)
        last_cr = b == 0x0D
    return bytes(out), last_cr


def encode_guest(buf, last_cr):
    """Guest data -> SSH tty: lone LF -> CR LF, NUL after CR dropped."""
    out = bytearray()
    for b in buf:
        if b == 0x0A and not last_cr:
            out += b"\r\n"
        elif b == 0x00 and last_cr:
            pass
        else:
            out.append(b)
        last_cr = b == 0x0D
    return bytes(out), last_cr


def private_target(host):
    try:
        infos = socket.getaddrinfo(host, None)
    except socket.gaierror:
        return False
    for info in infos:
        ip = ipaddress.ip_address(info[4][0])
        if not (ip.is_private or ip.is_loopback or ip.is_link_local):
            return False
    return True


def write_all(fd, data):
    while data:
        n = os.write(fd, data)
        data = data[n:]


def _validate_args(a):
    """Reject non-finite/negative timeouts and out-of-range ports/hosts."""
    if not isinstance(a.host, str) or not a.host or any(
            c.isspace() or ord(c) < 0x20 or ord(c) > 0x7E for c in a.host):
        return "invalid --host %r" % (a.host,)
    if isinstance(a.port, bool) or not isinstance(a.port, int) or \
            not 0 < a.port < 65536:
        return "invalid --port %r (expected 1..65535)" % (a.port,)
    for name, value in (("--lock-wait", a.lock_wait),
                        ("--idle-timeout", a.idle_timeout),
                        ("--max-session", a.max_session),
                        ("--connect-timeout", a.connect_timeout),
                        ("--exit-wait", a.exit_wait)):
        if isinstance(value, bool) or not isinstance(value, (int, float)) or \
                not math.isfinite(value) or value < 0:
            return "invalid %s %r (must be finite and >= 0)" % (name, value)
    bind = getattr(a, "bind", None)
    if bind is not None:
        try:
            ip = ipaddress.ip_address(bind)
        except (ValueError, TypeError):
            return "invalid --bind %r (expected a private/loopback/link-local IP literal)" % (bind,)
        if not (ip.is_private or ip.is_loopback or ip.is_link_local):
            return "invalid --bind %r (expected a private/loopback/link-local IP literal)" % (bind,)
    exit_command = getattr(a, "exit_command", None)
    if exit_command is not None and (
            not isinstance(exit_command, str) or len(exit_command) > 255 or
            any(not 0x20 <= ord(c) <= 0x7E for c in exit_command)):
        return "invalid --exit-command %r (printable ASCII, max 255 chars)" % (exit_command,)
    return None


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--host", default=os.environ.get("A2_APPLE_IP", "192.0.2.2"), help="guest address; env A2_APPLE_IP")
    ap.add_argument("--port", type=int, default=23)
    ap.add_argument("--bind", help="local source address (e.g. 192.0.2.1)")
    ap.add_argument("--lock-file", default=DEFAULT_LOCK)
    ap.add_argument("--lock-wait", type=float, default=0.0,
                    help="seconds to wait for the session lock (0: refuse at once)")
    ap.add_argument("--idle-timeout", type=float, default=600.0, help="0 disables")
    ap.add_argument("--max-session", type=float, default=3600.0, help="0 disables")
    ap.add_argument("--connect-timeout", type=float, default=5.0)
    ap.add_argument("--exit-command", default="exit",
                    help="line sent to the guest on teardown ('' disables)")
    ap.add_argument("--exit-wait", type=float, default=2.0,
                    help="seconds to wait for the guest FIN after exit")
    ap.add_argument("--audit-log", help="append JSON-lines session audit here")
    ap.add_argument("--read-only-banner", metavar="TEXT",
                    help="notice printed to the SSH user before bridging")
    ap.add_argument("--allow-public", action="store_true",
                    help="permit a non-private --host (not for the gateway host)")
    a = ap.parse_args(argv)

    out_fd, in_fd = sys.stdout.fileno(), sys.stdin.fileno()

    def say(msg):
        try:
            write_all(out_fd, ("a2sshgw: " + msg + "\r\n").encode(
                errors="backslashreplace"))
        except OSError:
            pass

    problem = _validate_args(a)
    if problem:
        say(problem)
        return EXIT_POLICY
    audit = Audit(a.audit_log)
    if not a.allow_public and not private_target(a.host):
        say("refusing non-private target %s" % a.host)
        audit("refused", reason="public_target", host=a.host)
        return EXIT_POLICY

    # --- single-session lock -------------------------------------------
    try:
        d = os.path.dirname(a.lock_file)
        if d:
            os.makedirs(d, exist_ok=True)
        lock_fd = os.open(a.lock_file, os.O_RDWR | os.O_CREAT, 0o660)
    except OSError as e:
        say("cannot open lock %s: %s" % (a.lock_file, e))
        return EXIT_ERR
    deadline = time.monotonic() + a.lock_wait
    while True:
        try:
            fcntl.flock(lock_fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
            break
        except OSError as e:
            if e.errno not in (errno.EWOULDBLOCK, errno.EAGAIN):
                raise
            if time.monotonic() >= deadline:
                say("the Apple //e terminal is busy (another session holds it); "
                    "try again later")
                audit("refused", reason="busy", lock=a.lock_file)
                return EXIT_BUSY
            time.sleep(0.2)
    os.ftruncate(lock_fd, 0)
    os.write(lock_fd, ("%d %s\n" % (os.getpid(), audit.sid)).encode())

    # --- signals ---------------------------------------------------------
    stop = {"sig": 0}
    wake_r, wake_w = os.pipe()
    os.set_blocking(wake_w, False)

    def on_sig(signum, _frame):
        stop["sig"] = signum
        try:
            os.write(wake_w, b"x")
        except OSError:
            pass

    for s in (signal.SIGTERM, signal.SIGINT, signal.SIGHUP):
        signal.signal(s, on_sig)

    # --- connect ---------------------------------------------------------
    try:
        sock = socket.create_connection(
            (a.host, a.port), timeout=a.connect_timeout,
            source_address=(a.bind, 0) if a.bind else None)
    except OSError as e:
        say("cannot reach %s:%d: %s" % (a.host, a.port, e))
        audit("error", reason="connect", detail=str(e))
        return EXIT_ERR
    sock.setblocking(False)
    sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
    audit("session_start", host=a.host, port=a.port)
    if a.read_only_banner:
        say(a.read_only_banner)

    saved_tty = None
    if os.isatty(in_fd):
        saved_tty = enter_raw_tty(in_fd)

    tn = Telnet()
    c_cr = g_cr = False
    start = last = time.monotonic()
    bytes_in = bytes_out = 0
    reason, code = "guest_closed", EXIT_OK
    stdin_open = True
    try:
        while True:
            if stop["sig"]:
                reason, code = "signal_%d" % stop["sig"], EXIT_SIGNAL
                break
            now = time.monotonic()
            waits = []
            if a.idle_timeout > 0:
                waits.append(last + a.idle_timeout - now)
            if a.max_session > 0:
                waits.append(start + a.max_session - now)
            timeout = max(0.0, min(waits)) if waits else None
            rset = [sock, wake_r] + ([in_fd] if stdin_open else [])
            try:
                r, _, _ = select.select(rset, [], [], timeout)
            except InterruptedError:
                continue
            now = time.monotonic()
            if not r:
                if a.max_session > 0 and now - start >= a.max_session:
                    reason, code = "max_session", EXIT_IDLE
                else:
                    reason, code = "idle_timeout", EXIT_IDLE
                say("\r\nsession %s; logging out" % reason.replace("_", " "))
                break
            if wake_r in r:
                os.read(wake_r, 64)
                continue
            if sock in r:
                try:
                    data = sock.recv(4096)
                except BlockingIOError:
                    data = None
                if data == b"":
                    reason, code = "guest_closed", EXIT_OK
                    sock.close()
                    sock = None
                    break
                if data:
                    last = now
                    bytes_in += len(data)
                    text, reply = tn.decode(data)
                    if reply:
                        sock.sendall(reply)
                    text, g_cr = encode_guest(text, g_cr)
                    if text:
                        write_all(out_fd, text)
            if stdin_open and in_fd in r:
                data = os.read(in_fd, 4096)
                if not data:
                    stdin_open = False
                    reason, code = "ssh_closed", EXIT_OK
                    break
                last = now
                enc, c_cr = encode_client(data, c_cr)
                bytes_out += len(enc)
                sock.setblocking(True)
                sock.sendall(enc)
                sock.setblocking(False)
    except OSError as e:
        reason, code = "transport_error", EXIT_ERR
        audit("error", reason="transport", detail=str(e))
    finally:
        restore_tty(in_fd, saved_tty)
        if sock is not None:
            graceful_close(sock, a.exit_command, a.exit_wait)
        audit("session_end", reason=reason, code=code, bytes_in=bytes_in,
              bytes_out=bytes_out, seconds=round(time.monotonic() - start, 3))
        os.close(lock_fd)  # releases the flock
    return code


def graceful_close(sock, exit_command, wait):
    """Log the guest out, half-close, wait for its FIN, then close."""
    try:
        sock.setblocking(True)
        if exit_command:
            sock.sendall(exit_command.encode() + b"\r\n")
        sock.shutdown(socket.SHUT_WR)
        deadline = time.monotonic() + wait
        while True:
            left = deadline - time.monotonic()
            if left <= 0:
                break
            sock.settimeout(left)
            try:
                if sock.recv(4096) == b"":
                    break  # guest FIN: W5100 port 23 is free
            except socket.timeout:
                break
    except OSError:
        pass
    finally:
        sock.close()


if __name__ == "__main__":
    sys.exit(main())
