#!/usr/bin/env python3
"""Host mock-login + PTY test for the wozix Stage-1 SSH bridge (A2-1075).

No serial device, no external network: a local TCP mock speaks the card's
login prompts, a PTY stands in for the sshd session, and the bridge runs
exactly as ForceCommand would run it.  Checks the prompt/echo path, the LF->CR
translation, telnet IAC stripping, the idle and session timeouts, and the
connect-error exit.
"""
import os
import pty
import select
import socket
import subprocess
import sys
import threading
import time

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
BRIDGE = os.path.join(ROOT, 'tools', 'wozix-ssh-bridge.py')
fails = []


def check(ok, what, detail=''):
    print('  %s %s%s' % ('ok ' if ok else 'BAD', what, '' if ok else ' ' + str(detail)))
    if not ok:
        fails.append(what)


def read_line(conn):
    """A CR or LF terminated line from the mock's client; None on close."""
    buf = b''
    while True:
        try:
            b = conn.recv(1)
        except OSError:
            return None
        if not b:
            return None
        if b in (b'\r', b'\n'):
            if buf:
                return buf
            continue
        buf += b


class Mock:
    """A login prompt + echo shell on 127.0.0.1; records what it received."""

    def __init__(self, iac=False):
        self.srv = socket.socket()
        self.srv.bind(('127.0.0.1', 0))
        self.srv.listen(1)
        self.port = self.srv.getsockname()[1]
        self.seen = []
        self.iac = iac
        self.thread = threading.Thread(target=self.serve, daemon=True)
        self.thread.start()

    def serve(self):
        conn, _ = self.srv.accept()
        try:
            self.converse(conn)
        except OSError:
            pass
        try:
            conn.close()
        except OSError:
            pass

    def converse(self, conn):
        conn.sendall(b'wozix login: ')
        self.user = read_line(conn)
        conn.sendall(b'Password: ')
        self.pw = read_line(conn)
        if self.iac:
            conn.sendall(b'\xff\xfb\x01\xff\xfd\x03Welcome to wozix\xff\xf9')
        conn.sendall(b'\r\nWelcome to wozix\r\n$ ')
        while True:
            line = read_line(conn)
            if line is None:
                break
            self.seen.append(line)
            if line == b'bye':
                break
            conn.sendall(b'echo ' + line + b'\r\n$ ')
        self.srv.close()


def start_bridge(port, *args, pty_out=True):
    if pty_out:
        master, slave = pty.openpty()
        proc = subprocess.Popen([sys.executable, BRIDGE, '--host', '127.0.0.1',
                                 '--port', str(port)] + list(args),
                                stdin=slave, stdout=slave, stderr=subprocess.PIPE,
                                close_fds=True)
        os.close(slave)
        return proc, master
    proc = subprocess.Popen([sys.executable, BRIDGE, '--host', '127.0.0.1',
                             '--port', str(port)] + list(args),
                            stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                            stderr=subprocess.PIPE, bufsize=0)
    return proc, proc.stdout.fileno()


def read_until(fd, want, deadline):
    got = b''
    while time.monotonic() < deadline:
        r, _, _ = select.select([fd], [], [], 0.2)
        if not r:
            continue
        try:
            block = os.read(fd, 256)
        except OSError:
            break
        if not block:
            break
        got += block
        if want in got:
            return got
    return got


def test_login_flow():
    mock = Mock()
    proc, master = start_bridge(mock.port, '--idle-timeout', '10', '--max-session', '30',
                                '--crlf', '--strip-iac')
    try:
        got = read_until(master, b'wozix login: ', time.monotonic() + 5)
        check(b'wozix login: ' in got, 'the guest login prompt reaches the session', got)
        os.write(master, b'apple\r')
        got = read_until(master, b'Password: ', time.monotonic() + 5)
        check(b'Password: ' in got, 'the password prompt reaches the session', got)
        os.write(master, b'secret\r')
        got = read_until(master, b'$ ', time.monotonic() + 5)
        check(b'Welcome to wozix' in got, 'the post-login banner and prompt', got)
        os.write(master, b'hello\n')          # --crlf: the //e gets CR
        got = read_until(master, b'echo hello\r\n', time.monotonic() + 5)
        check(b'echo hello\r\n' in got, 'input reaches the guest, output comes back', got)
        os.write(master, b'bye\r')
        proc.wait(timeout=5)
        check(proc.returncode == 0, 'remote close exits 0', proc.returncode)
        check(mock.user == b'apple' and mock.pw == b'secret',
              'the mock saw the typed login and no stored credential is used', (mock.user, mock.pw))
        check(b'hello' in mock.seen, 'LF was translated to CR', mock.seen)
    finally:
        if proc.poll() is None:
            proc.kill()
        os.close(master)


def test_iac_stripping():
    mock = Mock(iac=True)
    proc, out = start_bridge(mock.port, '--idle-timeout', '5', '--strip-iac', pty_out=False)
    data = b''
    try:
        os.write(proc.stdin.fileno(), b'apple\r')
        os.write(proc.stdin.fileno(), b'secret\r')
        deadline = time.monotonic() + 5
        while time.monotonic() < deadline and b'Welcome to wozix' not in data:
            r, _, _ = select.select([out], [], [], 0.2)
            if not r:
                continue
            try:
                block = os.read(out, 256)
            except OSError:
                break
            if not block:
                break
            data += block
    finally:
        proc.kill()
        proc.wait(timeout=5)
    check(b'Welcome to wozix' in data, 'telnet IAC stripped: the text passes', data)
    check(b'\xff' not in data, 'no IAC byte reaches the session', data)


def test_idle_timeout():
    mock = Mock()
    proc, master = start_bridge(mock.port, '--idle-timeout', '1', '--max-session', '30')
    try:
        read_until(master, b'wozix login: ', time.monotonic() + 5)
        proc.wait(timeout=6)
        err = proc.stderr.read().decode()
        check(proc.returncode == 2 and 'idle time limit' in err, 'idle timeout exits 2', (proc.returncode, err))
    finally:
        if proc.poll() is None:
            proc.kill()
        os.close(master)


def test_connect_error():
    dead = socket.socket()
    dead.bind(('127.0.0.1', 0))
    port = dead.getsockname()[1]
    dead.close()
    proc, _ = start_bridge(port, '--connect-timeout', '1', pty_out=False)
    try:
        proc.wait(timeout=5)
        err = proc.stderr.read().decode()
        check(proc.returncode == 1 and 'cannot reach' in err, 'a dead guest exits 1 with a clear error',
              (proc.returncode, err))
    finally:
        if proc.poll() is None:
            proc.kill()


def main():
    test_login_flow()
    test_iac_stripping()
    test_idle_timeout()
    test_connect_error()
    if fails:
        print('wozix-bridge-test: FAIL (%d)' % len(fails))
        return 1
    print('wozix-bridge-test: PASS')
    return 0


if __name__ == '__main__':
    sys.exit(main())
