#!/usr/bin/env python3
"""A2-1927: msh long-line boundary sweep (HOST only, no MAME).

A2-1921's staging helper filled fbuf[256] unboundedly: a Ctrl-U (ed_set) or
history recall of a line longer than 128 chars staged 2*blanks bytes, wrapped
eon at 128 and ran past fbuf from 129 (ASAN/fortify abort on HOST, silent
corruption on the //e).  ed_fix() -- the only two-run stager -- now flushes
the spaces before the BS run when blanks > 127, the exact threshold for its
callers, so no staging passes 255 bytes.

This drives one pty session per build through a N = 126..254 sweep with four
rounds per N -- (1) Ctrl-U on a full line, (2) a space-padded line Enter +
Up recall + Ctrl-U (a long line that executes nothing, so find_cmd's own
long-token limit is not in the way), (3) left arrows + insert + Delete +
Backspace + Ctrl-U, (4) all the way left (Backspace at col 0) + Ctrl-U --
and asserts:

  - every build exits 0 under -fsanitize=address,undefined (no OOB);
  - the counted build's largest single write(1) is <= 255 bytes (no wrapped
    or overrun stage) and its pty bytes equal the plain build's;
  - with A21927_MSH_BASE=<base-msh> (a host build of fa9eb352 msh.c) the
    candidate pty bytes are identical to the base's for every N.

    A21927_MSH_BASE=/tmp/base-msh python3 -I -B scripts/test-a21927-longline.py

Without the env var the base comparison is skipped (candidate-only gates);
the handback run sets it.
"""
import errno
import os
import pty
import select
import signal
import subprocess
import sys
import tempfile
import time
import tty

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PROMPT = b'P> '
N_MIN, N_MAX = 126, 254
SHELL_DEADLINE_S = 60.0
WRITE_SLICE = 256


def build(t):
    plain = os.path.join(t, 'msh-plain')
    counted = os.path.join(t, 'msh-counted')
    obj = os.path.join(t, 'msh-count.o')
    pobj = os.path.join(t, 'msh-plain.o')
    common = ['gcc', '-std=gnu99', '-O1', '-g', '-w',
              '-fsanitize=address,undefined', '-DMSH_HOST',
              '-I', os.path.join(ROOT, 'apps/maux')]
    src = os.path.join(ROOT, 'apps/maux/msh.c')
    # Compile both objects separately so ccache can reuse them across runs
    # (a compile+link gcc call is not cached); the produced binaries and
    # diagnostic flags are unchanged.
    subprocess.run(common + ['-c', src, '-o', pobj], check=True)
    subprocess.run(common + ['-Dwrite=msh_count_write', '-c', src, '-o', obj],
                   check=True)
    subprocess.run(common + [pobj, '-o', plain], check=True)
    subprocess.run(common + [obj, os.path.join(ROOT, 'apps/maux/msh_writecount_host.c'),
                             '-o', counted], check=True)
    return plain, counted


def key_round(n):
    a = b'a' * n
    left = b'\x1b[D' * 10
    return (a + b'\x15'                                      # Ctrl-U, full line
            + b' ' * n + b'\n' + b'\x1b[A' + b'\x15'         # Enter, Up, Ctrl-U
            + a + left + b'x' + b'\x1b[3~' + b'\x7f' + b'\x15'
            + a + b'\x1b[D' * n + b'\x7f' + b'\x15'          # col 0 BS, Ctrl-U
            + b'\n')


def run_shell(exe, keys, log):
    """Return (pty bytes, child exit status).

    A2-3903 / gh#47: a Linux PTY buffers only ~4 KiB in each direction.  A
    single blocking write of a whole key_round() can fill the master->slave
    buffer while msh's echoed repaint fills slave->master, leaving both sides
    blocked at 0% CPU.  Keep the master non-blocking and drive input/output
    together with bounded select() windows plus one hard per-shell deadline;
    on expiry kill/reap the child and fail loudly with the progress state.
    """
    pid, fd = pty.fork()
    if pid == 0:
        env = {'PS1': PROMPT.decode(), 'PATH': '/bin',
               'ASAN_OPTIONS': 'detect_leaks=0'}
        if log:
            env['MSH_WRITE_LOG'] = log
        os.execve(exe, ['msh'], env)

    # Raw from the start: msh saves the termios it sees into `saved_tm` and
    # restores it while a command runs, so a cooked save would let the kernel
    # echo keys that race a command's execution window (timing-dependent pty
    # bytes).  Raw saves make the whole sweep byte-deterministic.
    tty.setraw(fd)
    os.set_blocking(fd, False)

    out = bytearray()
    start = time.monotonic()
    deadline = start + SHELL_DEADLINE_S
    phase = 'prompt'
    chunk_len = 0
    chunk_off = 0
    closed = False
    reaped = False
    fd_closed = False

    def read_ready():
        """Drain all currently readable PTY bytes; False on EOF/EIO."""
        nonlocal closed
        while True:
            try:
                data = os.read(fd, 65536)
            except BlockingIOError:
                return True
            except OSError as exc:
                if exc.errno == errno.EIO:
                    closed = True
                    return False
                raise
            if not data:
                closed = True
                return False
            out.extend(data)

    def close_and_reap(force):
        nonlocal reaped, fd_closed
        if force and not reaped:
            try:
                os.kill(pid, signal.SIGKILL)
            except (ProcessLookupError, PermissionError):
                pass
            reap_end = time.monotonic() + 2.0
            while time.monotonic() < reap_end:
                try:
                    wp, _ = os.waitpid(pid, os.WNOHANG)
                except ChildProcessError:
                    wp = pid
                if wp == pid:
                    reaped = True
                    break
                time.sleep(0.01)
        if not fd_closed:
            try:
                os.close(fd)
            except OSError:
                pass
            fd_closed = True

    def fail(reason):
        detail = ('%s (phase=%s elapsed=%.2fs deadline=%.1fs out=%d B '
                  'pending=%d/%d B closed=%s)'
                  % (reason, phase, time.monotonic() - start,
                     SHELL_DEADLINE_S, len(out), chunk_len - chunk_off,
                     chunk_len, closed))
        if out:
            detail += ' tail=%r' % bytes(out[-120:])
        close_and_reap(True)
        raise SystemExit('a21927: shell %s: %s' % (exe, detail))

    def pump_write(data):
        """Write small slices of data while draining output whenever ready."""
        nonlocal phase, chunk_len, chunk_off, closed
        view = memoryview(data)
        chunk_len = len(view)
        chunk_off = 0
        while chunk_off < len(view):
            if closed:
                return
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                fail('wall deadline exceeded writing keys')
            readable, writable, _ = select.select(
                [fd], [fd], [], min(remaining, 0.25))
            if readable and not read_ready():
                return
            if writable and not closed:
                try:
                    written = os.write(
                        fd, view[chunk_off:chunk_off + WRITE_SLICE])
                except BlockingIOError:
                    written = 0
                except OSError as exc:
                    if exc.errno == errno.EIO:
                        closed = True
                        return
                    raise
                chunk_off += written

    finished = False
    try:
        # Wait for the initial prompt (10s sub-limit inside the hard deadline).
        prompt_end = min(deadline, time.monotonic() + 10)
        while PROMPT not in out:
            if closed:
                fail('child closed PTY before initial prompt')
            now = time.monotonic()
            if now >= prompt_end:
                fail('no prompt')
            readable = select.select(
                [fd], [], [], min(prompt_end - now, 0.5))[0]
            if readable:
                read_ready()
        del out[:out.index(PROMPT) + len(PROMPT)]

        for chunk in keys:
            phase = 'keys'
            pump_write(chunk)
            if closed:
                break
            read_ready()

        if not closed:
            phase = 'exit'
            pump_write(b'exit\n')

        # Wait for exit while draining any remaining output, deadline-bounded.
        phase = 'wait-exit'
        status = None
        while status is None:
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                fail('wall deadline exceeded waiting for shell exit')
            try:
                wp, st = os.waitpid(pid, os.WNOHANG)
            except ChildProcessError:
                wp, st = pid, 0
            if wp == pid:
                reaped = True
                status = st
                break
            if not closed:
                readable = select.select(
                    [fd], [], [], min(remaining, 0.05))[0]
                if readable:
                    read_ready()
            else:
                time.sleep(0.01)
        while not closed:
            if not select.select([fd], [], [], 0)[0]:
                break
            if not read_ready():
                break
        rc = os.waitstatus_to_exitcode(status) if os.WIFEXITED(status) else -status
        finished = True
        return bytes(out), rc
    finally:
        close_and_reap(not finished)


def read_log(path):
    writes = []
    with open(path, 'rb') as f:
        for line in f:
            parts = line.split()
            if len(parts) >= 2:
                writes.append((int(parts[0]),
                               bytes.fromhex(parts[2].decode()) if len(parts) > 2 else b''))
    return writes


def main():
    fails = []
    base = os.environ.get('A21927_MSH_BASE')

    def check(ok, what, detail=''):
        print('  %s %s' % ('ok ' if ok else 'BAD', what))
        if not ok:
            if detail:
                print('      %s' % detail)
            fails.append(what)

    with tempfile.TemporaryDirectory() as t:
        plain, counted = build(t)
        keys = [key_round(n) for n in range(N_MIN, N_MAX + 1)]
        log = os.path.join(t, 'sweep.log')

        pout, prc = run_shell(plain, keys, None)
        cout, crc = run_shell(counted, keys, log)

        check(prc == 0, 'plain build exits 0 (ASan/UBSan clean)', 'rc=%r' % prc)
        check(crc == 0, 'counted build exits 0 (ASan/UBSan clean)', 'rc=%r' % crc)
        check(pout == cout, 'plain and counted pty bytes identical for N=%d..%d'
              % (N_MIN, N_MAX), 'plain %d B, counted %d B' % (len(pout), len(cout)))

        w = [b for fd, b in read_log(log) if fd == 1]
        mx = max((len(x) for x in w), default=0)
        check(mx <= 255, 'largest staged write is <= 255 bytes', 'max write = %d B' % mx)

        if base:
            bout, brc = run_shell(base, keys, None)
            check(brc == 0, 'base build exits 0 (ASan/UBSan clean)', 'rc=%r' % brc)
            check(bout == pout, 'candidate pty bytes identical to base for N=%d..%d'
                  % (N_MIN, N_MAX), 'base %d B, candidate %d B' % (len(bout), len(pout)))
        else:
            print('  ..  A21927_MSH_BASE not set: base comparison skipped')

    print('test-a21927-longline: %s' % ('FAIL' if fails else 'PASS'))
    return 1 if fails else 0


if __name__ == '__main__':
    sys.exit(main())
