#!/usr/bin/env python3
"""a2xterm-serial-tee.py -- a transparent byte relay with a hex log.

MAME's SSC bitbanger connects to --listen; the relay dials --to (a2netgw) and
forwards both directions, one log line per read:

    > 0000  31 01 01 00 4f 00 ...  1.........O.     MAME -> a2netgw
    < 0000  31 01 01 00 4f 00 ...  1.........O.     a2netgw -> MAME

This is the A2-921 wire witness: it shows whether the guest put a frame on
the line at all, and what the gateway answered, without changing the
protocol (a2netgw still sees a plain stream, and MAME still sees one).

usage: a2xterm-serial-tee.py --listen PORT --to HOST:PORT --log FILE
       a2xterm-serial-tee.py --check-file FILE [--require-open]

HF-02 (A2-1387): if a getty owns SSC2, its ASCII login banner reaches the
raw SYS_NET wire instead of SYS_NET frames and the run otherwise sits out
the full mock timeout. The relay therefore fails fast (exit 2, diagnostic
`getty-on-ssc2`) on a `login:`/`Wozix` banner in the guest->gateway stream,
or -- with --open-timeout SECONDS -- when no OPEN frame arrives within
SECONDS of the first guest byte. --check-file replays a raw capture or a
tee hex log through the same detector with no sockets (HOST tests).
"""
import argparse
import select
import socket
import sys
import time


GETTY_BANNERS = (b"login:", b"Wozix")
GETTY_EXIT = 2


def find_getty_banner(data):
    """First getty/login banner substring in data, or None."""
    for pat in GETTY_BANNERS:
        if pat in data:
            return pat
    return None


def has_open_frame(data):
    """True if data holds a SYS_NET OPEN request frame.

    Wire format (internal/netgw/frame.go): $7E escaped(body) $7E with
    body = ver<<4|svc, pid, seq LE16, cmd, ...; CmdOpen is 'O' at body[4].
    Escaped bytes ($7D, b^$20) are unescaped before the check.
    """
    body = None
    esc = False
    for b in data:
        if esc:
            esc = False
            if body is not None:
                body.append(b ^ 0x20)
            continue
        if b == 0x7E:  # flag: start/end of frame
            if body is not None and len(body) >= 6 and body[4:5] == b"O":
                return True
            body = bytearray()
            continue
        if b == 0x7D:
            esc = True
            continue
        if body is not None:
            body.append(b)
    return body is not None and len(body) >= 6 and body[4:5] == b"O"


def check_stream(data, require_open=False):
    """Classify a captured guest->gateway stream.

    Returns (exit_code, diagnostic-or-None): banner or (require_open and
    no OPEN frame) -> getty-on-ssc2 failure; otherwise clean.
    """
    pat = find_getty_banner(data)
    if pat is not None:
        return GETTY_EXIT, ("getty-on-ssc2: %r banner on SYS_NET wire "
                            "(getty owns SSC2; disable getty/autologin or "
                            "use the guest console, not SSC2)" % pat.decode())
    if require_open and not has_open_frame(data):
        return GETTY_EXIT, ("getty-on-ssc2: zero OPEN frames in stream "
                            "(%d guest bytes; getty owns SSC2 or SYS_NET "
                            "never opened)" % len(data))
    return 0, None


def hexline(prefix, off, data):
    h = " ".join("%02x" % b for b in data)
    a = "".join(chr(b) if 32 <= b < 127 else "." for b in data)
    return "%s %04x  %-47s  %s" % (prefix, off, h, a)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--listen", type=int)
    ap.add_argument("--to")
    ap.add_argument("--log")
    ap.add_argument("--timeout", type=float, default=1800.0)
    ap.add_argument("--open-timeout", type=float, default=0.0,
                    help="fail fast if no OPEN frame within N s of the "
                         "first guest byte (0 = disabled, HF-02)")
    ap.add_argument("--check-file",
                    help="replay a captured stream through the HF-02 "
                         "detector instead of relaying (HOST tests)")
    ap.add_argument("--require-open", action="store_true",
                    help="with --check-file: also fail on zero OPEN frames")
    a = ap.parse_args()
    if a.check_file:
        with open(a.check_file, "rb") as fh:
            data = fh.read()
        rc, diag = check_stream(data, require_open=a.require_open)
        if diag:
            print("a2xterm-serial-tee: %s" % diag, file=sys.stderr, flush=True)
        return rc
    if a.listen is None or a.to is None or a.log is None:
        ap.error("--listen, --to and --log are required (or use --check-file)")
    to_host, to_port = a.to.rsplit(":", 1)
    log = open(a.log, "w")

    def say(s):
        log.write(s + "\n")
        log.flush()

    ls = socket.socket()
    ls.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    ls.bind(("127.0.0.1", a.listen))
    ls.listen(1)
    ls.settimeout(a.timeout)
    say("tee listening on 127.0.0.1:%d -> %s" % (a.listen, a.to))
    print("a2xterm-serial-tee: listening on 127.0.0.1:%d -> %s" % (a.listen, a.to),
          flush=True)
    mame = None
    peer = None
    off = {">": 0, "<": 0}
    n = {">": 0, "<": 0}
    try:
        mame, addr = ls.accept()
        say("MAME connected from %s:%d" % addr)
        peer = socket.create_connection((to_host, int(to_port)))
        mame.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        peer.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        print("a2xterm-serial-tee: connected to %s" % a.to, flush=True)
        guest_tail = b""       # guest->gateway bytes, for HF-02 detection
        first_guest_at = None  # monotonic time of first guest byte
        open_seen = False
        while True:
            r, _, _ = select.select([mame, peer], [], [], 1.0)
            if (a.open_timeout > 0 and first_guest_at is not None
                    and not open_seen
                    and time.monotonic() - first_guest_at > a.open_timeout):
                diag = ("getty-on-ssc2: zero OPEN frames within %.0fs of "
                        "first guest byte (%d guest bytes; getty owns SSC2 "
                        "or SYS_NET never opened)"
                        % (a.open_timeout, n[">"]))
                say(diag)
                print("a2xterm-serial-tee: %s" % diag, file=sys.stderr,
                      flush=True)
                return GETTY_EXIT
            if not r:
                continue
            for s, direction, other in ((mame, ">", peer), (peer, "<", mame)):
                if s not in r:
                    continue
                try:
                    data = s.recv(4096)
                except OSError:
                    data = b""
                if not data:
                    say("EOF on %s after %d bytes both ways" % (direction, n[">"] + n["<"]))
                    return 0
                n[direction] += len(data)
                if direction == ">":  # guest -> gateway: HF-02 detection
                    if first_guest_at is None:
                        first_guest_at = time.monotonic()
                    guest_tail = (guest_tail + data)[-4096:]
                    pat = find_getty_banner(guest_tail)
                    if pat is not None:
                        diag = ("getty-on-ssc2: %r banner on SYS_NET wire "
                                "(getty owns SSC2; disable getty/autologin "
                                "or use the guest console, not SSC2)"
                                % pat.decode())
                        say(diag)
                        print("a2xterm-serial-tee: %s" % diag,
                              file=sys.stderr, flush=True)
                        return GETTY_EXIT
                    if not open_seen and has_open_frame(guest_tail):
                        open_seen = True
                for i in range(0, len(data), 16):
                    say(hexline(direction, off[direction] + i, data[i:i + 16]))
                off[direction] += len(data)
                other.sendall(data)
    except socket.timeout:
        say("timeout (mame bytes %d, netgw bytes %d)" % (n[">"], n["<"]))
        return 1
    except Exception as e:  # noqa: BLE001
        say("error: %s: %s" % (type(e).__name__, e))
        return 1
    finally:
        for s in (mame, peer, ls):
            if s is not None:
                try:
                    s.close()
                except OSError:
                    pass
        time.sleep(0.05)
        log.close()


if __name__ == "__main__":
    sys.exit(main())
