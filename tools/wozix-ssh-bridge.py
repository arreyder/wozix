#!/usr/bin/env python3
"""wozix-ssh-bridge -- Stage-1 SSH-to-//e bridge (A2-1075).

Run as the sshd ForceCommand on bench-a: SSH terminates on the host, then this
bridge pumps bytes between the session's PTY and the Apple IIe's TCP terminal
(the card's inetd speaks RFC 854 on port 23 and runs /bin/login).  The lab
network is the private net0 link (bench-a 192.0.2.1, the //e 192.0.2.2);
nothing here stores or prompts for credentials -- sshd authenticates, and the
card's login authenticates as it always does.

Dependencies: Python 3 standard library only.  No credentials, no config with
secrets, no serial device: the bridge is a socket-to-PTY pump with bounded
session and idle timeouts and clean exit codes.

Exit codes: 0 remote closed / SSH side closed, 2 idle or session time limit,
1 setup or transport error.
"""
import argparse
import errno
import os
import select
import socket
import sys
import time

IAC = 255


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


def bridge(args):
    try:
        sock = socket.create_connection((args.host, args.port), args.connect_timeout)
    except OSError as e:
        print(f'wozix-bridge: cannot reach {args.host}:{args.port}: {e}', file=sys.stderr)
        return 1
    sock.setblocking(False)
    fd_in, fd_out = sys.stdin.fileno(), sys.stdout.fileno()
    saved = None
    if os.isatty(fd_in):
        try:
            import termios
            import tty
            saved = termios.tcgetattr(fd_in)
            tty.setraw(fd_in)
        except (ImportError, OSError):
            saved = None
    start = last = time.monotonic()
    status = 0
    try:
        while True:
            now = time.monotonic()
            if now - start >= args.max_session:
                status = 2
                print('wozix-bridge: session time limit reached', file=sys.stderr)
                break
            if now - last >= args.idle_timeout:
                status = 2
                print('wozix-bridge: idle time limit reached', file=sys.stderr)
                break
            wait = min(args.idle_timeout, args.max_session) - (now - last)
            try:
                ready, _, _ = select.select([fd_in, sock], [], [], max(0.1, wait))
            except InterruptedError:
                continue
            if fd_in in ready:
                data = os.read(fd_in, 4096)
                if not data:
                    break
                if args.crlf:
                    data = translate_lf(data)
                sock.sendall(data)
                last = time.monotonic()
            if sock in ready:
                try:
                    data = sock.recv(4096)
                except OSError as e:
                    if e.errno in (errno.EAGAIN, errno.EWOULDBLOCK, errno.EINTR):
                        continue
                    print(f'wozix-bridge: read error: {e}', file=sys.stderr)
                    status = 1
                    break
                if not data:
                    break
                if args.strip_iac:
                    data = strip_iac(data)
                os.write(fd_out, data)
                last = time.monotonic()
    except (BrokenPipeError, ConnectionResetError):
        status = 1
    finally:
        try:
            sock.close()
        except OSError:
            pass
        if saved is not None:
            try:
                import termios
                termios.tcsetattr(fd_in, termios.TCSADRAIN, saved)
            except (ImportError, OSError):
                pass
    return status


def main(argv=None):
    ap = argparse.ArgumentParser(description='SSH Stage-1 bridge to the Wozix //e terminal')
    ap.add_argument('--host', default='192.0.2.2', help='the //e (default 192.0.2.2)')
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
    return bridge(ap.parse_args(argv))


if __name__ == '__main__':
    sys.exit(main())
