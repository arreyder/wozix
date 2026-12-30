#!/usr/bin/env python3
"""wozix-ssh-bridge -- Stage-1 SSH-to-//e bridge (A2-1075, hardened A2-1471).

Run as the sshd ForceCommand on the gateway host: SSH terminates on the host, then this
bridge pumps bytes between the session's PTY and the Apple IIe's TCP terminal
(the card's inetd speaks RFC 854 on port 23 and runs /bin/login).  The lab
network is a private link (gateway A2_HOST_IP default 192.0.2.1, the //e
A2_APPLE_IP default 192.0.2.2 \u2014 RFC 5737 documentation addresses);
nothing here stores or prompts for credentials.

A2-1471 hardening for interactive PTY sessions (vi/top/less, ^C, resize):

  * public-key-only gate: with --require-ssh-auth the bridge refuses to run
    unless sshd's ExposeAuthInfo file ($SSH_USER_AUTH) proves a publickey
    authentication.  Password/none/kbd-interactive sessions never reach the
    guest.
  * private-target guard: the bridge refuses to dial a public address unless
    --allow-public is given (loopback/RFC1918/link-local only by default).
  * bounded concurrent sessions: --max-sessions N (default 8) uses a small
    flock-serialized slot directory so a flood of SSH connections cannot pin
    more than N guest PTYs; exit code 3 when full (A2-1471, A2-2576).
  * NAWS window resize: --naws (default: on when stdin is a tty) announces
    IAC WILL NAWS and sends IAC SB NAWS on start and on every SIGWINCH.
  * raw terminal: the SSH-side tty is set raw (^C/^D/ESC/backspace pass
    through byte-for-byte) and restored on exit.
  * structured logging: --log-format json emits one JSON object per event on
    stderr (session_start/session_end/error/naws/...).

Dependencies: Python 3.8+ standard library only.  No credentials, no config
with secrets, no serial device: the bridge is a socket-to-PTY pump with
bounded session and idle timeouts and clean exit codes.

Exit codes: 0 remote closed / SSH side closed, 2 idle or session time limit,
3 session cap reached, 4 policy refusal (public-key / non-private target),
1 setup or transport error.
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
import tempfile
import time

IAC = 255
WILL = 251
SB = 250
SE = 240
NAWS = 31
SESSION = None            # "pid-hex" set in main(), used by log()
LOGFMT = 'text'


def log(event, **fields):
    """One structured event on stderr.  Text keeps the historic
    'wozix-bridge: <message>' shape; JSON is one object per line."""
    if LOGFMT == 'json':
        rec = {'ts': round(time.time(), 3), 'event': event}
        if SESSION:
            rec['session'] = SESSION
        rec.update(fields)
        print(json.dumps(rec, sort_keys=True), file=sys.stderr, flush=True)
    else:
        extra = ' '.join('%s=%s' % (k, v) for k, v in fields.items() if v is not None)
        print('wozix-bridge: %s%s' % (event, (' ' + extra) if extra else ''),
              file=sys.stderr, flush=True)


def strip_iac(data):
    """Drop telnet IAC sequences (the guest's inetd filter does the real
    negotiation; this only keeps stray control bytes out of the terminal)."""
    out = bytearray()
    i = 0
    while i < len(data):
        if data[i] == IAC and i + 1 < len(data):
            cmd = data[i + 1]
            if cmd == IAC:                      # escaped 255
                out.append(IAC)
                i += 2
            elif cmd in (251, 252, 253, 254):   # WILL/WONT/DO/DONT + option
                i += 3
            elif cmd == SB:                     # subnegotiation .. IAC SE
                j = i + 2
                while j + 1 < len(data) and not (data[j] == IAC and data[j + 1] == SE):
                    j += 1
                i = j + 2 if j + 1 < len(data) else len(data)
            else:                               # two-byte command
                i += 2
        else:
            out.append(data[i])
            i += 1
    return bytes(out)


def translate_lf(data):
    """A lone LF from the SSH side becomes CR: the //e keyboard ends lines with
    CR, and the card's login/msh expect it.  CRLF passes through unchanged."""
    out = bytearray()
    for i, b in enumerate(data):
        if b == 10 and (i == 0 or data[i - 1] != 13):
            out.append(13)
        else:
            out.append(b)
    return bytes(out)


def naws_announce():
    return bytes([IAC, WILL, NAWS])


def naws_resize(cols, rows):
    """IAC SB NAWS <cols hi><cols lo><rows hi><rows lo> IAC SE."""
    cols = max(0, min(0xFFFF, int(cols)))
    rows = max(0, min(0xFFFF, int(rows)))
    return bytes([IAC, SB, NAWS,
                  (cols >> 8) & 0xFF, cols & 0xFF,
                  (rows >> 8) & 0xFF, rows & 0xFF,
                  IAC, SE])


def window_size(fd):
    """(cols, rows) from the tty, or (0, 0) when it is not a tty / unknown."""
    try:
        import fcntl
        import struct
        import termios
        buf = fcntl.ioctl(fd, termios.TIOCGWINSZ, b'\0' * 8)
        rows, cols = struct.unpack('HH', buf[:4])
        return int(cols), int(rows)
    except (ImportError, OSError):
        return 0, 0


def _valid_ascii_token(value):
    """True for a non-empty printable-ASCII token with no whitespace."""
    return (isinstance(value, str) and bool(value) and
            all(0x21 <= ord(ch) <= 0x7E for ch in value))


def target_is_private(host):
    """True for loopback / RFC1918 / link-local literals and for names that
    resolve only to such addresses.  Fail closed on anything else."""
    if not _valid_ascii_token(host):
        return False, 'invalid host'
    try:
        ip = ipaddress.ip_address(host)
    except ValueError:
        try:
            infos = socket.getaddrinfo(host, None)
        except OSError as e:
            return False, 'cannot resolve: %s' % e
        addrs = sorted({i[4][0] for i in infos})
        if not addrs:
            return False, 'no addresses'
        for a in addrs:
            try:
                ip2 = ipaddress.ip_address(a)
            except ValueError:
                return False, a
            if not (ip2.is_private or ip2.is_loopback or ip2.is_link_local):
                return False, a
        return True, ','.join(addrs)
    if ip.is_private or ip.is_loopback or ip.is_link_local:
        return True, str(ip)
    return False, str(ip)


def ssh_auth_ok():
    """Public-key-only gate: sshd writes the method(s) it accepted to the
    ExposeAuthInfo file.  Require at least one well-formed `publickey <key>`
    line; a bare or blank publickey line fails closed."""
    path = os.environ.get('SSH_USER_AUTH')
    if not path:
        return False, 'SSH_USER_AUTH is not set (sshd ExposeAuthInfo off?)'
    try:
        with open(path, 'r', errors='replace') as f:
            lines = f.read().splitlines()
    except OSError as e:
        return False, 'cannot read SSH_USER_AUTH: %s' % e
    keys = [ln for ln in lines if ln.startswith('publickey ')]
    if not keys:
        return False, 'no publickey entry in SSH_USER_AUTH'
    for ln in keys:
        parts = ln.split()
        if len(parts) >= 2 and parts[0] == 'publickey':
            return True, parts[1]
    return False, 'malformed publickey entry in SSH_USER_AUTH'


class SessionSlot:
    """Bounded concurrent sessions via flock-serialized slot pid files.

    sshd spawns one bridge per connection, so a shared directory of pid files
    is the cheapest cross-process cap.  A claimant takes a non-blocking
    exclusive flock on the slot file before inspecting/reclaiming it and
    writes its pid while still holding the lock; the lock remains held until
    release, so a contender can never observe and unlink a slot whose owner is
    between create and write.  Stale slots (dead or empty pid file) are
    reclaimed in place under the same lock.
    """

    def __init__(self, directory, limit):
        self.dir = directory
        self.limit = limit
        self.path = None
        self._fd = None

    def _live(self, path):
        try:
            with open(path, 'r') as f:
                pid = int(f.read().split()[0])
        except (OSError, ValueError, IndexError):
            return False
        if pid == os.getpid():
            return True
        try:
            os.kill(pid, 0)
            return True
        except OSError as e:
            return e.errno == errno.EPERM

    def acquire(self):
        if self.limit <= 0:
            return True
        try:
            os.makedirs(self.dir, mode=0o700, exist_ok=True)
        except OSError as e:
            log('error', message='cannot create session dir', detail=str(e))
            return False
        for i in range(self.limit):
            path = os.path.join(self.dir, 'slot-%d.pid' % i)
            try:
                fd = os.open(path, os.O_CREAT | os.O_RDWR, 0o600)
            except OSError as e:
                log('error', message='cannot claim session slot', detail=str(e))
                return False
            try:
                fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
            except OSError as e:
                os.close(fd)
                if e.errno in (errno.EACCES, errno.EAGAIN, errno.EWOULDBLOCK):
                    continue
                log('error', message='cannot claim session slot', detail=str(e))
                return False
            # The lock serializes inspect/reclaim/write against every other
            # bridge, including one whose O_CREAT just produced an empty file.
            if self._live(path):
                os.close(fd)
                continue
            try:
                payload = ('%d %d\n' % (os.getpid(), int(time.time()))).encode('ascii')
                os.ftruncate(fd, 0)
                os.lseek(fd, 0, os.SEEK_SET)
                written = 0
                while written < len(payload):
                    written += os.write(fd, payload[written:])
            except OSError as e:
                os.close(fd)
                log('error', message='cannot claim session slot', detail=str(e))
                return False
            self._fd = fd
            self.path = path
            return True
        log('session cap reached', limit=self.limit)
        return False

    def release(self):
        # Unlink while still holding the flock: closing first would let a new
        # owner reclaim this inode before unlink removes its live slot.
        if self.path:
            try:
                os.unlink(self.path)
            except OSError:
                pass
            self.path = None
        if self._fd is not None:
            try:
                os.close(self._fd)
            except OSError:
                pass
            self._fd = None


_state = {'stop': False, 'winch': False}


def _on_stop(signum, _frame):
    _state['stop'] = True


def _on_winch(signum, _frame):
    _state['winch'] = True


def send_all(sock, data):
    """Blocking-ish send on a nonblocking socket; raises OSError on error."""
    view = memoryview(data)
    while view:
        try:
            n = sock.send(view)
        except OSError as e:
            if e.errno in (errno.EAGAIN, errno.EWOULDBLOCK):
                select.select([], [sock], [], 1.0)
                continue
            raise
        if n <= 0:
            raise ConnectionResetError('send returned %d' % n)
        view = view[n:]


def write_all(fd, data):
    view = memoryview(data)
    while view:
        n = os.write(fd, view)
        if n <= 0:
            raise OSError(errno.EIO, 'short write')
        view = view[n:]


def _validate_args(args):
    if not _valid_ascii_token(getattr(args, 'host', None)):
        return 'invalid --host %r' % (getattr(args, 'host', None),)
    if isinstance(args.port, bool) or not isinstance(args.port, int) or \
            not 1 <= args.port <= 65535:
        return 'invalid --port %r' % (args.port,)
    for name, value in (('--connect-timeout', args.connect_timeout),
                        ('--idle-timeout', args.idle_timeout),
                        ('--max-session', args.max_session)):
        if isinstance(value, bool) or not isinstance(value, (int, float)) or \
                not math.isfinite(value) or value < 0:
            return 'invalid %s %r' % (name, value)
    if isinstance(args.max_sessions, bool) or \
            not isinstance(args.max_sessions, int) or args.max_sessions < 0:
        return 'invalid --max-sessions %r' % (args.max_sessions,)
    for name, value in (('--cols', args.cols), ('--rows', args.rows)):
        if isinstance(value, bool) or not isinstance(value, int) or \
                not 0 <= value <= 0xFFFF:
            return 'invalid %s %r' % (name, value)
    if args.bind is not None and not _valid_ascii_token(args.bind):
        return 'invalid --bind %r' % (args.bind,)
    session_dir = getattr(args, 'session_dir', None)
    if session_dir is not None and (not isinstance(session_dir, str) or
                                    not session_dir):
        return 'invalid --session-dir %r' % (session_dir,)
    return None


def bridge(args):
    global LOGFMT
    LOGFMT = args.log_format
    if sys.version_info < (3, 8):
        log('error', message='Python 3.8+ required', have='%d.%d' % sys.version_info[:2])
        return 1

    # Policy guards run before dialing; malformed CLI values still fail closed
    # here, before a session slot is claimed or any socket is created.
    if not args.allow_public:
        ok, detail = target_is_private(args.host)
        if not ok:
            log('refusing non-private target', host=args.host, address=detail)
            return 4

    problem = _validate_args(args)
    if problem:
        log('invalid argument', detail=problem)
        return 4

    if args.require_ssh_auth:
        ok, detail = ssh_auth_ok()
        if not ok:
            log('public-key authentication required', detail=detail)
            return 4

    slot = SessionSlot(args.session_dir, args.max_sessions)
    if not slot.acquire():
        return 3

    try:
        return _pump(args)
    finally:
        slot.release()


def _connect(args):
    """Connect to the guest, optionally binding the local end first so the
    bridge can be pinned to an explicit private/loopback interface."""
    if not args.bind:
        return socket.create_connection((args.host, args.port), args.connect_timeout)
    sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    sock.settimeout(args.connect_timeout)
    try:
        sock.bind((args.bind, 0))
        sock.connect((args.host, args.port))
    except OSError:
        sock.close()
        raise
    sock.settimeout(None)
    return sock


def _pump(args):
    try:
        sock = _connect(args)
    except OSError as e:
        where = ('%s via %s' % (args.host, args.bind)) if args.bind else args.host
        log('cannot reach %s:%d: %s' % (where, args.port, e))
        return 1
    sock.setblocking(False)
    fd_in, fd_out = sys.stdin.fileno(), sys.stdout.fileno()
    is_tty = os.isatty(fd_in)
    naws = args.naws if args.naws is not None else is_tty
    saved = None
    if is_tty:
        try:
            import termios
            import tty
            saved = termios.tcgetattr(fd_in)
            # TCSANOW, not the TCSAFLUSH default: keep early input (A2-2391).
            tty.setraw(fd_in, termios.TCSANOW)
        except Exception as e:                # ImportError/OSError/termios.error
            log('warning', message='cannot set the tty raw', detail=str(e))
            saved = None

    for sig in ('SIGHUP', 'SIGTERM', 'SIGINT'):
        s = getattr(signal, sig, None)
        if s is not None:
            try:
                signal.signal(s, _on_stop)
            except (ValueError, OSError):
                pass
    if naws and hasattr(signal, 'SIGWINCH'):
        try:
            signal.signal(signal.SIGWINCH, _on_winch)
        except (ValueError, OSError):
            pass

    log('session_start', host=args.host, port=args.port, tty=is_tty, naws=bool(naws))

    start = last = time.monotonic()
    status = 0
    bytes_in = bytes_out = 0
    naws_announced = False

    def send_naws(force=False):
        nonlocal naws_announced
        if not naws:
            return
        cols, rows = (args.cols, args.rows) if args.cols and args.rows else window_size(fd_in)
        if cols <= 0 or rows <= 0:
            return
        if not naws_announced:
            send_all(sock, naws_announce())
            naws_announced = True
        send_all(sock, naws_resize(cols, rows))
        log('naws', cols=cols, rows=rows)

    try:
        send_naws()
        while True:
            now = time.monotonic()
            if _state['stop']:
                log('session_stop', signal='ssh side closed')
                break
            if now - start >= args.max_session:
                status = 2
                log('session time limit reached')
                break
            if now - last >= args.idle_timeout:
                status = 2
                log('idle time limit reached')
                break
            if _state['winch']:
                _state['winch'] = False
                try:
                    send_naws()
                except OSError as e:
                    log('read error', detail=str(e))
                    status = 1
                    break
            wait = min(args.idle_timeout, args.max_session) - (now - last)
            # Cap the wait so SIGWINCH/SIGTERM are noticed promptly even when
            # the session is quiet (PEP 475 retries select after a handler).
            wait = max(0.1, min(wait, 1.0))
            try:
                ready, _, _ = select.select([fd_in, sock], [], [], wait)
            except InterruptedError:
                continue
            if fd_in in ready:
                try:
                    data = os.read(fd_in, 4096)
                except OSError as e:
                    if e.errno == errno.EIO:      # the peer hung up the tty
                        break
                    raise
                if not data:
                    break
                if args.crlf:
                    data = translate_lf(data)
                send_all(sock, data)
                bytes_in += len(data)
                last = time.monotonic()
            if sock in ready:
                try:
                    data = sock.recv(4096)
                except OSError as e:
                    if e.errno in (errno.EAGAIN, errno.EWOULDBLOCK, errno.EINTR):
                        continue
                    log('read error', detail=str(e))
                    status = 1
                    break
                if not data:
                    break
                if args.strip_iac:
                    data = strip_iac(data)
                write_all(fd_out, data)
                bytes_out += len(data)
                last = time.monotonic()
    except (BrokenPipeError, ConnectionResetError) as e:
        log('read error', detail=str(e))
        status = 1
    except OSError as e:
        log('read error', detail=str(e))
        status = 1
    finally:
        try:
            sock.shutdown(socket.SHUT_RDWR)
        except OSError:
            pass
        try:
            sock.close()
        except OSError:
            pass
        if saved is not None:
            try:
                import termios
                termios.tcsetattr(fd_in, termios.TCSADRAIN, saved)
            except Exception:                # termios.error is not always an OSError
                pass
        log('session_end', status=status, bytes_in=bytes_in, bytes_out=bytes_out,
            seconds=round(time.monotonic() - start, 3))
    return status


def check_dependencies():
    """--check: fail fast with an actionable line if the runtime is unusable."""
    print('wozix-ssh-bridge: python %d.%d.%d' % sys.version_info[:3])
    missing = []
    for mod in ('select', 'socket', 'termios', 'tty', 'fcntl'):
        try:
            __import__(mod)
        except ImportError:
            missing.append(mod)
    if missing:
        print('wozix-ssh-bridge: MISSING stdlib module(s): %s' % ', '.join(missing))
        return 1
    print('wozix-ssh-bridge: stdlib-ok (3.8+ required)')
    return 0


def main(argv=None):
    global SESSION
    ap = argparse.ArgumentParser(description='SSH Stage-1 bridge to the Wozix //e terminal',
                                 allow_abbrev=False)
    ap.add_argument('--host', default=os.environ.get('A2_APPLE_IP', '192.0.2.2'), help='the //e; env A2_APPLE_IP')
    ap.add_argument('--port', type=int, default=23, help='the card terminal port (default 23)')
    ap.add_argument('--connect-timeout', type=float, default=5.0)
    ap.add_argument('--idle-timeout', type=float, default=600.0,
                    help='seconds without traffic before the bridge hangs up (default 600)')
    ap.add_argument('--max-session', type=float, default=3600.0,
                    help='hard session cap in seconds (default 3600)')
    ap.add_argument('--crlf', action='store_true',
                    help='translate a lone LF from the SSH side to CR')
    ap.add_argument('--strip-iac', action='store_true',
                    help='drop telnet IAC sequences coming from the guest')
    ap.add_argument('--naws', dest='naws', action='store_true', default=None,
                    help='send telnet NAWS window size (default: on for a tty)')
    ap.add_argument('--no-naws', dest='naws', action='store_false',
                    help='never send telnet NAWS window size')
    ap.add_argument('--cols', type=int, default=0, help='override NAWS columns')
    ap.add_argument('--rows', type=int, default=0, help='override NAWS rows')
    ap.add_argument('--max-sessions', type=int, default=8,
                    help='concurrent bridge cap; 0 disables (default 8)')
    ap.add_argument('--session-dir', default=None,
                    help='slot directory for --max-sessions (default under TMPDIR)')
    ap.add_argument('--require-ssh-auth', action='store_true',
                    help='require a publickey line in $SSH_USER_AUTH (sshd ExposeAuthInfo)')
    ap.add_argument('--allow-public', action='store_true',
                    help='allow dialing a non-private/non-loopback host')
    ap.add_argument('--bind', default=None,
                    help='bind the local end to this private/loopback address')
    ap.add_argument('--log-format', choices=('text', 'json'), default='text')
    ap.add_argument('--check', action='store_true',
                    help='print the runtime dependency status and exit')
    args = ap.parse_args(argv)

    if args.check:
        return check_dependencies()
    if args.session_dir is None:
        args.session_dir = os.path.join(tempfile.gettempdir(),
                                        'wozix-ssh-bridge-%d' % os.getuid())
    SESSION = '%d-%04x' % (os.getpid(), os.urandom(2)[0] << 8 | os.urandom(2)[0])
    return bridge(args)


if __name__ == '__main__':
    sys.exit(main())
