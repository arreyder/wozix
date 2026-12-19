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
import os
import pty
import select
import subprocess
import sys
import tempfile
import time
import tty

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PROMPT = b'P> '
N_MIN, N_MAX = 126, 254


def build(t):
    plain = os.path.join(t, 'msh-plain')
    counted = os.path.join(t, 'msh-counted')
    obj = os.path.join(t, 'msh-count.o')
    common = ['gcc', '-std=gnu99', '-O1', '-g', '-w',
              '-fsanitize=address,undefined', '-DMSH_HOST',
              '-I', os.path.join(ROOT, 'apps/maux')]
    subprocess.run(common + ['-o', plain, os.path.join(ROOT, 'apps/maux/msh.c')],
                   check=True)
    subprocess.run(common + ['-Dwrite=msh_count_write', '-c',
                             os.path.join(ROOT, 'apps/maux/msh.c'), '-o', obj],
                   check=True)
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
    """Return (pty bytes, child exit status)."""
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

    out = bytearray()

    def drain(timeout):
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            r = select.select([fd], [], [], max(0, end - time.monotonic()))[0]
            if not r:
                break
            try:
                chunk = os.read(fd, 65536)
            except OSError:
                return False
            if not chunk:
                return False
            out.extend(chunk)
        return True

    end = time.monotonic() + 10
    while PROMPT not in out and time.monotonic() < end:
        drain(0.5)
    if PROMPT not in out:
        raise SystemExit('a21927: no prompt; got %r' % bytes(out))
    del out[:out.index(PROMPT) + len(PROMPT)]

    for chunk in keys:
        try:
            os.write(fd, chunk)
        except OSError:
            break
        drain(0.02)
        while True:
            more = select.select([fd], [], [], 0)[0]
            if not more:
                break
            try:
                chunk = os.read(fd, 65536)
            except OSError:
                chunk = b''
            if not chunk:
                break
            out.extend(chunk)

    try:
        os.write(fd, b'exit\n')
    except OSError:
        pass
    drain(0.5)
    try:
        _, st = os.waitpid(pid, 0)
    except ChildProcessError:
        st = 0
    drain(0.1)
    os.close(fd)
    return bytes(out), (os.waitstatus_to_exitcode(st) if os.WIFEXITED(st) else -st)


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
