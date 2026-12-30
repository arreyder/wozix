#!/usr/bin/env python3
"""Deterministic HOST contract tests for tools/wozix-ssh-bridge.py (A2-1471).

No serial device, no external network, no MAME: a loopback TCP mock speaks the
card's login/terminal and a PTY stands in for the sshd session, exactly as
ForceCommand runs the bridge.  Covers the A2-1471 hardening:

  * key-only policy: the sshd example is publickey-only and the bridge refuses
    to start (exit 4) without a publickey proof in $SSH_USER_AUTH;
  * private-target guard (exit 4 for a public literal) and --allow-public;
  * bounded concurrent sessions (exit 3 at the cap, stale slot reclaim);
  * NAWS: IAC WILL NAWS + IAC SB NAWS on start and on SIGWINCH;
  * interactive PTY relay: full-duplex ANSI frames, ESC/backspace/^C bytes,
    CRLF translation, IAC strip/passthrough;
  * clean EOF teardown both directions, no leaked session slots;
  * a mid-session backend reset exits 1 promptly; an unreachable port exits 1;
  * structured JSON logging and the --check dependency probe.

Run:  python3 -I -B scripts/test-wozix-ssh-bridge.py
"""
import fcntl
import json
import os
import pty
import select
import shutil
import signal
import socket
import struct
import subprocess
import sys
import tempfile
import termios
import threading
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BRIDGE = os.path.join(ROOT, 'tools', 'wozix-ssh-bridge.py')
SSHD_CONF = os.path.join(ROOT, 'tools', 'wozix-sshd.conf.example')

fails = []
count = [0]


def check(ok, what, detail=''):
    count[0] += 1
    print('  %s %s%s' % ('ok ' if ok else 'BAD', what,
                         '' if ok else ' ' + repr(detail)))
    if not ok:
        fails.append(what)


def base_env(**over):
    env = {k: v for k, v in os.environ.items() if not k.startswith('SSH_')}
    env.update(over)
    return env


def set_winsize(fd, cols, rows):
    fcntl.ioctl(fd, termios.TIOCSWINSZ, struct.pack('HHHH', rows, cols, 0, 0))


def start_bridge(port, extra=(), env=None, pty_out=True, winsize=None,
                 host='127.0.0.1'):
    argv = [sys.executable, BRIDGE, '--host', host, '--port', str(port)] + list(extra)
    if pty_out:
        master, slave = pty.openpty()
        if winsize:
            set_winsize(master, *winsize)
        proc = subprocess.Popen(argv, stdin=slave, stdout=slave,
                                stderr=subprocess.PIPE, env=env, close_fds=True)
        os.close(slave)
        return proc, master
    proc = subprocess.Popen(argv, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                            stderr=subprocess.PIPE, bufsize=0, env=env, close_fds=True)
    return proc, None


def run_exit(port, extra=(), env=None, host='127.0.0.1', timeout=8):
    proc, _ = start_bridge(port, extra, env=env, pty_out=False, host=host)
    try:
        rc = proc.wait(timeout=timeout)
    except subprocess.TimeoutExpired:
        proc.kill()
        proc.wait()
        rc = None
    return rc, proc.stderr.read().decode(errors='replace')


def dead_port():
    s = socket.socket()
    s.bind(('127.0.0.1', 0))
    p = s.getsockname()[1]
    s.close()
    return p


def read_until(fd, want, deadline):
    got = b''
    while time.monotonic() < deadline:
        r, _, _ = select.select([fd], [], [], 0.1)
        if not r:
            continue
        try:
            block = os.read(fd, 512)
        except OSError:
            break
        if not block:
            break
        got += block
        if want in got:
            return got
    return got


def read_line(conn):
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


class RawBackend:
    """Loopback terminal backend: records every client byte, optionally sends
    a banner first, or resets the connection right after accept."""

    def __init__(self, banner=b'', reset=False):
        self.srv = socket.socket()
        self.srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.srv.bind(('127.0.0.1', 0))
        self.srv.listen(8)
        self.srv.settimeout(0.2)
        self.port = self.srv.getsockname()[1]
        self.banner = banner
        self.reset = reset
        self.raw = bytearray()
        self.conns = []
        self.lock = threading.Lock()
        self.eof = threading.Event()
        self._stop = False
        self.thread = threading.Thread(target=self._serve, daemon=True)
        self.thread.start()

    def _serve(self):
        while not self._stop:
            try:
                conn, _ = self.srv.accept()
            except socket.timeout:
                continue
            except OSError:
                break
            with self.lock:
                self.conns.append(conn)
            threading.Thread(target=self._client, args=(conn,), daemon=True).start()

    def _client(self, conn):
        conn.settimeout(0.2)
        try:
            if self.banner:
                conn.sendall(self.banner)
            if self.reset:
                # A2-3436: wait until the bridge has actually begun the
                # session (its startup NAWS announcement arrives right
                # after connect on a tty) before resetting. Resetting
                # immediately after accept races the connect itself:
                # under load the reset can surface in _connect as
                # "cannot reach ... Connection reset by peer" instead of
                # the mid-session "read error" this scenario asserts
                # (ci pr-qualify #573, 1/55).
                deadline = time.monotonic() + 5
                while time.monotonic() < deadline:
                    try:
                        data = conn.recv(4096)
                    except socket.timeout:
                        continue
                    except OSError:
                        break
                    if not data:
                        break
                    with self.lock:
                        self.raw += data
                    break
                conn.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER,
                                struct.pack('ii', 1, 0))
                return
            while not self._stop:
                try:
                    data = conn.recv(4096)
                except socket.timeout:
                    continue
                except OSError:
                    break
                if not data:
                    self.eof.set()
                    break
                with self.lock:
                    self.raw += data
        finally:
            # close() owns the socket once _stop is set: it drains inbound
            # bytes before closing so the peer sees a clean FIN (below).
            if not self._stop:
                try:
                    conn.close()
                except OSError:
                    pass

    def seen(self, pattern):
        with self.lock:
            return bytes(pattern) in bytes(self.raw)

    def count(self, pattern):
        with self.lock:
            return bytes(self.raw).count(bytes(pattern))

    def wait_for(self, pattern, deadline):
        while time.monotonic() < deadline:
            if self.seen(pattern):
                return True
            time.sleep(0.02)
        return False

    def wait_conns(self, n, deadline):
        while time.monotonic() < deadline:
            with self.lock:
                if len(self.conns) >= n:
                    return True
            time.sleep(0.02)
        return False

    def close(self):
        self._stop = True
        try:
            self.srv.close()
        except OSError:
            pass
        with self.lock:
            conns = list(self.conns)
        for c in conns:
            # A2-1480: a close() with unread inbound bytes (the bridge's NAWS
            # announcement is still in flight when the test closes right after
            # accept) makes the kernel send RST, not FIN, so the bridge reports
            # "connection reset" (exit 1) about one run in four.  Shut the write
            # side first, then drain: the peer sees a clean EOF and the test's
            # guest-close check is deterministic.
            # A2-4051: the drain must also outlast a slow bridge start under
            # CI load -- one 0.2 s recv timeout is not enough (WP #1459,
            # 1/55 'guest close exits 0' rc=1): the bridge may not have sent
            # its startup bytes, let alone seen our FIN, within 0.2 s.  Drain
            # until the peer closes its side (recv == b'') or a generous
            # deadline passes, so no unread bytes remain at close().
            try:
                c.shutdown(socket.SHUT_WR)
            except OSError:
                pass
            try:
                c.settimeout(0.5)
            except OSError:
                pass
            deadline = time.monotonic() + 10
            while time.monotonic() < deadline:
                try:
                    if not c.recv(4096):
                        break
                except socket.timeout:
                    continue
                except OSError:
                    break
            try:
                c.close()
            except OSError:
                pass


class LineBackend:
    """login prompt + echo shell on loopback (the A2-1075 mock)."""

    def __init__(self):
        self.srv = socket.socket()
        self.srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.srv.bind(('127.0.0.1', 0))
        self.srv.listen(4)
        self.srv.settimeout(0.2)
        self.port = self.srv.getsockname()[1]
        self.user = None
        self.pw = None
        self.seen = []
        self._stop = False
        self.thread = threading.Thread(target=self._serve, daemon=True)
        self.thread.start()

    def _serve(self):
        while not self._stop:
            try:
                conn, _ = self.srv.accept()
            except socket.timeout:
                continue
            except OSError:
                break
            try:
                conn.sendall(b'wozix login: ')
                self.user = read_line(conn)
                conn.sendall(b'Password: ')
                self.pw = read_line(conn)
                conn.sendall(b'\r\nWelcome to wozix\r\n$ ')
                while not self._stop:
                    line = read_line(conn)
                    if line is None:
                        break
                    self.seen.append(line)
                    if line == b'bye':
                        break
                    conn.sendall(b'echo ' + line + b'\r\n$ ')
            except OSError:
                pass
            try:
                conn.close()
            except OSError:
                pass

    def close(self):
        self._stop = True
        try:
            self.srv.close()
        except OSError:
            pass


# --- tests ------------------------------------------------------------------

def test_sshd_config_key_only():
    print('== sshd example: public-key-only policy ==')
    block = {}
    glob = {}
    in_match = False
    with open(SSHD_CONF) as f:
        for raw in f:
            line = raw.split('#', 1)[0].strip()
            if not line:
                continue
            if line.lower().startswith('match '):
                in_match = True
                continue
            parts = line.split(None, 1)
            key = parts[0].lower()
            val = parts[1].strip() if len(parts) > 1 else ''
            (block if in_match else glob)[key] = val
    check(block.get('passwordauthentication') == 'no', 'PasswordAuthentication no')
    check(block.get('kbdinteractiveauthentication') == 'no', 'KbdInteractiveAuthentication no')
    check(block.get('permitemptypasswords') == 'no', 'PermitEmptyPasswords no')
    check(block.get('pubkeyauthentication') == 'yes', 'PubkeyAuthentication yes')
    check(block.get('authenticationmethods') == 'publickey', 'AuthenticationMethods publickey')
    check(block.get('exposeauthinfo') == 'yes', 'ExposeAuthInfo yes (SSH_USER_AUTH proof)')
    check(block.get('permittty') == 'yes', 'PermitTTY yes')
    fc = block.get('forcecommand', '')
    check('wozix-ssh-bridge.py' in fc and '--require-ssh-auth' in fc,
          'ForceCommand wires --require-ssh-auth', fc)
    check(block.get('allowtcpforwarding') == 'no', 'AllowTcpForwarding no')
    check(block.get('permittunnel') == 'no', 'PermitTunnel no')
    check(glob.get('allowusers') == 'wozix', 'AllowUsers wozix', glob)


def test_auth_gate():
    print('== key-only gate (--require-ssh-auth) ==')
    rc, err = run_exit(dead_port(), ('--require-ssh-auth',), env=base_env())
    check(rc == 4 and 'public-key authentication required' in err,
          'no $SSH_USER_AUTH is refused (exit 4)', (rc, err))
    rc, err = run_exit(dead_port(), ('--require-ssh-auth',),
                       env=base_env(SSH_USER_AUTH='/nonexistent/authfile'))
    check(rc == 4 and 'cannot read SSH_USER_AUTH' in err,
          'a missing proof file is refused', (rc, err))
    with tempfile.NamedTemporaryFile('w', delete=False) as f:
        f.write('password yes\n')
        pwfile = f.name
    try:
        rc, err = run_exit(dead_port(), ('--require-ssh-auth',),
                           env=base_env(SSH_USER_AUTH=pwfile))
        check(rc == 4 and 'no publickey entry' in err,
              'a password-only proof is refused', (rc, err))
    finally:
        os.unlink(pwfile)
    with tempfile.NamedTemporaryFile('w', delete=False) as f:
        f.write('password yes\npublickey ssh-ed25519 AAAAC3NzaC1lZDI1NTE5 test\n')
        keyfile = f.name
    backend = LineBackend()
    d = tempfile.mkdtemp(prefix='a21471-auth-')
    proc, master = start_bridge(
        backend.port, ('--require-ssh-auth', '--crlf', '--strip-iac',
                       '--idle-timeout', '10', '--session-dir', d),
        env=base_env(SSH_USER_AUTH=keyfile), winsize=(80, 24))
    try:
        got = read_until(master, b'wozix login: ', time.monotonic() + 5)
        check(b'wozix login: ' in got, 'an authorized publickey session reaches the guest', got)
        os.write(master, b'apple\r')
        read_until(master, b'Password: ', time.monotonic() + 5)
        os.write(master, b'secret\r')
        read_until(master, b'$ ', time.monotonic() + 5)
        os.write(master, b'bye\r')
        rc = proc.wait(timeout=5)
        check(rc == 0, 'the authorized session exits 0', rc)
        check(backend.pw == b'secret', 'the guest login still authenticates the user',
              backend.pw)
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait()
        os.close(master)
        backend.close()
        os.unlink(keyfile)
        shutil.rmtree(d, ignore_errors=True)


def test_private_target_guard():
    print('== private-target guard ==')
    rc, err = run_exit(0, (), host='8.8.8.8')
    check(rc == 4 and 'refusing non-private target' in err,
          'a public target is refused (exit 4)', (rc, err))
    check('8.8.8.8' in err, 'the refusal names the address', err)
    rc, err = run_exit(1, ('--allow-public', '--connect-timeout', '0.3'),
                       host='198.51.100.1')
    check(rc == 1 and 'cannot reach' in err,
          '--allow-public dials but reports the unreachable peer', (rc, err))
    rc, err = run_exit(dead_port(), (), host='127.0.0.1')
    check(rc == 1 and 'cannot reach' in err, 'loopback is allowed by the guard', (rc, err))


def test_bind_interface():
    print('== explicit local bind ==')
    rc, err = run_exit(dead_port(), ('--bind', '203.0.113.1', '--connect-timeout', '0.5'))
    check(rc == 1 and 'cannot reach' in err,
          'a non-local --bind fails fast and clearly', (rc, err))
    backend = RawBackend()
    d = tempfile.mkdtemp(prefix='a21471-bind-')
    proc, master = start_bridge(backend.port, ('--bind', '127.0.0.1', '--session-dir', d,
                                               '--idle-timeout', '20'), winsize=(80, 24))
    try:
        check(backend.wait_conns(1, time.monotonic() + 5),
              '--bind 127.0.0.1 still reaches the guest')
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait()
        os.close(master)
        backend.close()
        shutil.rmtree(d, ignore_errors=True)


def test_session_cap():
    print('== bounded concurrent sessions ==')
    backend = RawBackend()
    d = tempfile.mkdtemp(prefix='a21471-cap-')
    procs = []
    try:
        for _ in range(2):
            p, m = start_bridge(backend.port, ('--max-sessions', '2', '--session-dir', d,
                                               '--idle-timeout', '30'), winsize=(80, 24))
            procs.append((p, m))
        check(backend.wait_conns(2, time.monotonic() + 5), 'two sessions are admitted')
        # A2-1569: the bridge writes its slot file just after the connection
        # is up; poll so the slot assertion cannot race it (and so the cap
        # probe below sees both live sessions).  A live process with no slot
        # would mean the claim path itself regressed -- report that too.
        slots = []
        deadline = time.monotonic() + 20
        while time.monotonic() < deadline:
            slots = sorted(n for n in os.listdir(d) if n.endswith('.pid'))
            if len(slots) >= 2:
                break
            time.sleep(0.1)
        procs_alive = [p.poll() is None for p, _ in procs]
        check(len(slots) == 2, 'two slots are claimed',
              (slots, 'bridge procs alive: %s' % procs_alive))
        check(all(procs_alive), 'both bridge processes are still alive',
              procs_alive)
        rc, err = run_exit(backend.port, ('--max-sessions', '2', '--session-dir', d,
                                          '--idle-timeout', '30'))
        check(rc == 3 and 'session cap reached' in err,
              'the third session is refused (exit 3)', (rc, err))
        procs[0][0].kill()
        procs[0][0].wait()
        time.sleep(0.3)
        p3, m3 = start_bridge(backend.port, ('--max-sessions', '2', '--session-dir', d,
                                             '--idle-timeout', '30'), winsize=(80, 24))
        procs.append((p3, m3))
        check(backend.wait_conns(3, time.monotonic() + 5),
              'a stale slot is reclaimed for a new session')
    finally:
        for p, m in procs:
            if p.poll() is None:
                p.kill()
                p.wait()
            os.close(m)
        backend.close()
        shutil.rmtree(d, ignore_errors=True)


def test_naws_sigwinch():
    print('== NAWS window resize ==')
    backend = RawBackend()
    d = tempfile.mkdtemp(prefix='a21471-naws-')
    proc, master = start_bridge(backend.port, ('--naws', '--session-dir', d,
                                               '--idle-timeout', '20'),
                                winsize=(100, 40))
    try:
        check(backend.wait_for(b'\xff\xfa\x1f\x00\x64\x00\x28\xff\xf0',
                               time.monotonic() + 5),
              'startup NAWS reports 100x40', bytes(backend.raw[:64]))
        check(backend.count(b'\xff\xfb\x1f') == 1,
              'IAC WILL NAWS is announced exactly once')
        set_winsize(master, 132, 50)
        os.kill(proc.pid, signal.SIGWINCH)
        check(backend.wait_for(b'\xff\xfa\x1f\x00\x84\x00\x32\xff\xf0',
                               time.monotonic() + 5),
              'SIGWINCH sends the new 132x50 size')
        check(backend.count(b'\xff\xfb\x1f') == 1,
              'the resize does not repeat the WILL announcement')
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait()
        os.close(master)
        backend.close()
        shutil.rmtree(d, ignore_errors=True)


def test_full_duplex_ansi_ctrl():
    print('== interactive PTY relay (ANSI, ESC, ^C, CRLF) ==')
    frame = b'\x1b[2J\x1b[H\x1b[7mtop - 12:00\x1b[0m\r\n'
    backend = RawBackend(banner=frame)
    d = tempfile.mkdtemp(prefix='a21471-ansi-')
    proc, master = start_bridge(backend.port, ('--crlf', '--session-dir', d,
                                               '--idle-timeout', '20'),
                                winsize=(80, 24))
    try:
        got = read_until(master, frame, time.monotonic() + 5)
        check(frame in got, 'the full-screen ANSI frame reaches the session', got)
        keys = b'\x1b[A\x1b[B\x7f\x08\x03\x04'
        os.write(master, keys)
        check(backend.wait_for(keys, time.monotonic() + 5),
              'ESC/backspace/^C/^D reach the guest byte-for-byte', bytes(backend.raw))
        os.write(master, b'\r\n')
        os.write(master, b'\n')
        check(backend.wait_for(b'\r\n', time.monotonic() + 5),
              'CRLF passes through unchanged')
        check(backend.seen(b'\r\n\r'), 'a lone LF becomes CR (--crlf)',
              bytes(backend.raw))
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait()
        os.close(master)
        backend.close()
        shutil.rmtree(d, ignore_errors=True)


def test_iac_strip_and_passthrough():
    print('== IAC strip / passthrough ==')
    iac = b'\xff\xfb\x01'
    backend = RawBackend(banner=iac + b'body')
    d = tempfile.mkdtemp(prefix='a21471-iac-')
    proc, master = start_bridge(backend.port, ('--strip-iac', '--session-dir', d,
                                               '--idle-timeout', '20'),
                                winsize=(80, 24))
    try:
        got = read_until(master, b'body', time.monotonic() + 5)
        check(b'body' in got and b'\xff' not in got,
              '--strip-iac removes the telnet bytes', got)
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait()
        os.close(master)
        backend.close()
        shutil.rmtree(d, ignore_errors=True)
    backend2 = RawBackend(banner=iac + b'body')
    d2 = tempfile.mkdtemp(prefix='a21471-iac2-')
    proc, master = start_bridge(backend2.port, ('--session-dir', d2,
                                                '--idle-timeout', '20'),
                                winsize=(80, 24))
    try:
        got = read_until(master, b'body', time.monotonic() + 5)
        check(iac in got, 'without --strip-iac the telnet bytes pass', got)
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait()
        os.close(master)
        backend2.close()
        shutil.rmtree(d2, ignore_errors=True)


def test_clean_eof():
    print('== clean EOF teardown ==')
    # client side (the SSH session) closes
    backend = RawBackend()
    d = tempfile.mkdtemp(prefix='a21471-eof1-')
    proc, master = start_bridge(backend.port, ('--session-dir', d, '--idle-timeout', '20'),
                                winsize=(80, 24))
    try:
        check(backend.wait_conns(1, time.monotonic() + 5), 'session established')
        os.close(master)
        master = None
        rc = proc.wait(timeout=5)
        check(rc == 0, 'client EOF exits 0', rc)
        check(backend.eof.wait(3), 'the guest sees the socket EOF')
        check(proc.poll() is not None, 'the bridge process is reaped (no zombie)')
        check([n for n in os.listdir(d) if n.endswith('.pid')] == [],
              'no session slot is leaked')
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait()
        if master is not None:
            os.close(master)
        backend.close()
        shutil.rmtree(d, ignore_errors=True)
    # backend closes mid-session
    backend2 = RawBackend()
    d2 = tempfile.mkdtemp(prefix='a21471-eof2-')
    proc, master = start_bridge(backend2.port, ('--session-dir', d2, '--idle-timeout', '20'),
                                winsize=(80, 24))
    try:
        check(backend2.wait_conns(1, time.monotonic() + 5), 'second session established')
        backend2.close()
        rc = proc.wait(timeout=5)
        check(rc == 0, 'guest close exits 0', rc)
        r, _, _ = select.select([master], [], [], 3)
        closed = False
        if r:
            try:
                closed = os.read(master, 64) == b''
            except OSError:
                closed = True
        check(closed, 'the SSH side sees the terminal close')
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait()
        os.close(master)
        backend2.close()
        shutil.rmtree(d2, ignore_errors=True)


def test_backend_reset():
    print('== backend reset / unreachable ==')
    backend = RawBackend(banner=b'hi', reset=True)
    d = tempfile.mkdtemp(prefix='a21471-rst-')
    proc, master = start_bridge(backend.port, ('--session-dir', d, '--idle-timeout', '20'),
                                winsize=(80, 24))
    try:
        rc = proc.wait(timeout=6)
        err = proc.stderr.read().decode(errors='replace')
        check(rc == 1 and 'read error' in err,
              'a mid-session reset exits 1 with a clear error', (rc, err))
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait()
        os.close(master)
        backend.close()
        shutil.rmtree(d, ignore_errors=True)
    rc, err = run_exit(dead_port(), ())
    check(rc == 1 and 'cannot reach' in err,
          'an unreachable endpoint exits 1', (rc, err))


def test_structured_logging():
    print('== structured logging ==')
    backend = RawBackend()
    d = tempfile.mkdtemp(prefix='a21471-log-')
    proc, master = start_bridge(backend.port, ('--log-format', 'json', '--session-dir', d,
                                               '--idle-timeout', '20'), winsize=(80, 24))
    try:
        check(backend.wait_conns(1, time.monotonic() + 5), 'session established')
        time.sleep(0.2)
        proc.terminate()
        rc = proc.wait(timeout=5)
        err = proc.stderr.read().decode(errors='replace')
        recs = [json.loads(ln) for ln in err.splitlines() if ln.strip().startswith('{')]
        events = {r.get('event') for r in recs}
        check(rc == 0, 'SIGTERM ends the session cleanly', rc)
        check('session_start' in events and 'session_end' in events,
              'start/end events are emitted', events)
        start = next((r for r in recs if r.get('event') == 'session_start'), {})
        check(all(k in start for k in ('session', 'host', 'port', 'tty', 'naws')),
              'session_start carries the session context', start)
        end = next((r for r in recs if r.get('event') == 'session_end'), {})
        check(all(k in end for k in ('status', 'bytes_in', 'bytes_out', 'seconds')),
              'session_end carries the byte counters', end)
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait()
        os.close(master)
        backend.close()
        shutil.rmtree(d, ignore_errors=True)


def test_check_dependencies():
    print('== dependency probe ==')
    r = subprocess.run([sys.executable, BRIDGE, '--check'],
                       capture_output=True, text=True, timeout=10)
    out = r.stdout + r.stderr
    check(r.returncode == 0, '--check exits 0', (r.returncode, out))
    check('python' in out and 'stdlib-ok' in out,
          '--check reports the runtime and stdlib status', out)


def main():
    test_sshd_config_key_only()
    test_auth_gate()
    test_private_target_guard()
    test_bind_interface()
    test_session_cap()
    test_naws_sigwinch()
    test_full_duplex_ansi_ctrl()
    test_iac_strip_and_passthrough()
    test_clean_eof()
    test_backend_reset()
    test_structured_logging()
    test_check_dependencies()
    if fails:
        print('test-wozix-ssh-bridge: FAIL (%d/%d)' % (len(fails), count[0]))
        return 1
    print('test-wozix-ssh-bridge: PASS (%d checks)' % count[0])
    return 0


if __name__ == '__main__':
    sys.exit(main())
