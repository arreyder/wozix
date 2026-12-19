#!/usr/bin/env python3
"""A2-1921: msh line-editor write(1) counts (HOST only, no MAME).

The live //e CRT "backspace dance" was the editor's one-byte-per-write
redraw: an end-of-line Backspace was three separate write(2) calls and a
mid-line Backspace 13+, which the /bin/msh PTY relay turned into visible
cursor bounces.  This builds msh twice -- plain and with write(2) renamed
(-Dwrite=msh_count_write, logged by apps/maux/msh_writecount_host.c) --
types each edit case at the counted shell through a pty, and asserts:

  - end-of-line Backspace: one write, exactly "\\b \\b" (3 bytes; was 3);
  - mid-line Backspace (10 chars from the end): one write, exactly
    "\\b" + tail + " " + 11 * "\\b" (was 14);
  - mid-line insert and Delete: one write each (was 11 and 12);
  - the plain build shows the same pty bytes as the counted build.

    python3 -I -B scripts/test-a21921-console-ux.py     (needs gcc)
"""
import os
import pty
import select
import subprocess
import sys
import tempfile
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PROMPT = b'P> '
LINE = b'ABCDEFGHIJKLMNOPQRST'          # 20 chars; 10 left arrows -> cursor at 'K'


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


def run_shell(exe, keys, log):
    pid, fd = pty.fork()
    if pid == 0:
        env = {'PS1': PROMPT.decode(), 'PATH': '/bin',
               'ASAN_OPTIONS': 'detect_leaks=0'}
        if log:
            env['MSH_WRITE_LOG'] = log
        os.execve(exe, ['msh'], env)

    out = bytearray()

    def drain(timeout):
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            r = select.select([fd], [], [], max(0, end - time.monotonic()))[0]
            if not r:
                break
            try:
                chunk = os.read(fd, 4096)
            except OSError:
                return False
            if not chunk:
                return False
            out.extend(chunk)
        return True

    # wait for the first prompt
    end = time.monotonic() + 10
    while PROMPT not in out and time.monotonic() < end:
        drain(0.5)
    if PROMPT not in out:
        raise SystemExit('a21921: no prompt; got %r' % bytes(out))
    del out[:out.index(PROMPT) + len(PROMPT)]
    os.write(fd, keys)
    drain(0.6)                       # the edit happens here
    os.write(fd, b'exit\n')
    drain(0.8)
    try:
        os.waitpid(pid, 0)
    except ChildProcessError:
        pass
    drain(0.2)
    os.close(fd)
    return bytes(out)


def read_log(path):
    writes = []
    with open(path, 'rb') as f:
        for line in f:
            parts = line.split()
            if len(parts) >= 2:
                writes.append((int(parts[0]), bytes.fromhex(parts[2].decode()) if len(parts) > 2 else b''))
    return writes


def fd1(writes):
    return [b for fd, b in writes if fd == 1]


def main():
    fails = []

    def check(ok, what, detail=''):
        print('  %s %s' % ('ok ' if ok else 'BAD', what))
        if not ok:
            if detail:
                print('      %s' % detail)
            fails.append(what)

    with tempfile.TemporaryDirectory() as t:
        plain, counted = build(t)
        cases = {
            # keys, expected fd-1 writes for the redraw after the 10 arrows
            # (or after 'a','b','c' for the end-of-line case)
            'eol-backspace': (b'abc\x7f\n', [b'\b \b']),
            'mid-backspace': (LINE + b'\x1b[D' * 10 + b'\x7f\n',
                              [b'\b' + LINE[10:20] + b' ' + b'\b' * 11]),
            'mid-insert': (LINE + b'\x1b[D' * 10 + b'x\n',
                           [b'x' + LINE[10:20], b'\b' * 10]),
            'mid-delete': (LINE + b'\x1b[D' * 10 + b'\x1b[3~\n',
                           [LINE[11:20], b' ' + b'\b' * 10]),
        }
        for name, (keys, want) in cases.items():
            log = os.path.join(t, name + '.log')
            pout = run_shell(plain, keys, None)
            cout = run_shell(counted, keys, log)
            w = fd1(read_log(log))
            if name == 'eol-backspace':
                i = w.index(b'c')
                got = w[i + 1:i + 1 + len(want)]
            else:
                # the 10 left arrows are the first 10 single BS writes; the
                # redraw follows them
                arrows = sum(1 for x in w if x == b'\b')
                check(arrows == 10, '%s leaves only the 10 arrow writes' % name,
                      'single BS writes: %d' % arrows)
                j = 0
                for k, x in enumerate(w):
                    if x == b'\b':
                        j += 1
                        if j == 10:
                            got = w[k + 1:k + 1 + len(want)]
                            break
                else:
                    got = []
            check(got == want, '%s redraw is %d write(s), batched' % (name, len(want)),
                  'writes after the key: %r; want %r' % (got, want))
            check(pout == cout, '%s: plain and counted pty bytes identical' % name,
                  'plain %d B, counted %d B' % (len(pout), len(cout)))

    print('test-a21921-console-ux: %s' % ('FAIL' if fails else 'PASS'))
    return 1 if fails else 0


if __name__ == '__main__':
    sys.exit(main())
