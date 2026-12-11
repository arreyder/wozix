#!/usr/bin/env python3
"""A2-882: msh TAB completion, typed at a host build of msh through a pty.

usage: test-msh-tab.py            (needs gcc)

Each case types a line containing TAB and checks what the shell then ran.
The directory walk is the host's opendir here; the ProDOS directory reader and
its case mask are exercised on the guest (test-direct-workstation.sh).
"""
import os
import pty
import select
import shutil
import subprocess
import sys
import tempfile
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PROMPT = b'P> '


def main():
    fails = []
    with tempfile.TemporaryDirectory() as t:
        msh = os.path.join(t, 'msh-host')
        subprocess.run(['gcc', '-std=gnu99', '-O1', '-g', '-w',
                        '-fsanitize=address,undefined', '-DMSH_HOST',
                        '-I', os.path.join(ROOT, 'apps/maux'), '-o', msh,
                        os.path.join(ROOT, 'apps/maux/msh.c')], check=True)
        work = os.path.join(t, 'w')
        os.makedirs(os.path.join(work, 'sub'))
        os.makedirs(os.path.join(work, 'many'))
        for name in ['foo.txt', 'alpha1', 'alpha2', 'Mixed.Case', '.hidden',
                     'sub/deepfile'] + ['many/m%02d' % i for i in range(30)]:
            open(os.path.join(work, name), 'w').close()

        pid, fd = pty.fork()
        if pid == 0:
            os.chdir(work)
            os.execve(msh, ['msh'], {'PS1': PROMPT.decode(), 'PATH': '/bin',
                                     'ASAN_OPTIONS': 'detect_leaks=0'})
        got = bytearray()

        def until_prompt(timeout=10):
            """Everything up to the next prompt, which is consumed."""
            end = time.time() + timeout
            while PROMPT not in got:
                if not select.select([fd], [], [], max(0, end - time.time()))[0]:
                    raise SystemExit('test-msh-tab: no prompt; got %r' % got)
                got.extend(os.read(fd, 4096))
            at = got.index(PROMPT)
            out = bytes(got[:at])
            del got[:at + len(PROMPT)]
            return out.replace(b'\r', b'')

        until_prompt()

        def run(keys, want, what):
            for k in keys:                      # one key per write, as typed
                os.write(fd, bytes([k]))
            out = until_prompt()
            lines = out.split(b'\n')
            ok = want in lines
            print('  %s %s' % ('ok ' if ok else 'BAD', what))
            if not ok:
                print('      got %r' % out)
                fails.append(what)

        run(b'echo fo\t\n', b'foo.txt', 'a unique name is completed')
        run(b'echo al\t\n', b'alpha', 'two matches: their common prefix')
        run(b'echo al\t2\n', b'alpha2', 'and the rest can be typed')
        run(b'echo sub/de\t\n', b'sub/deepfile', 'inside a directory')
        run(b'echo Mi\t\n', b'Mixed.Case', 'case is kept')
        run(b'echo .hi\t\n', b'.hidden', 'a dot file when asked for')
        run(b'echo zz\tq\n', b'zzq', 'no match: nothing is typed')
        run(b'echo many/m\t\n', b'many/m',
            'a full match list completes nothing')
        run(b'echo one fo\t two\n', b'one foo.txt two', 'in mid line')
        if os.path.exists('/bin/sha256sum'):
            run(b'sha256s\t foo.txt\n',
                b'e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855  foo.txt',
                'a command name, from /bin')
        run(b'echo first\n', b'first', 'a plain line')
        run(b'echo second\n', b'second', 'another')
        run(b'\x1b[A\x1b[A\n', b'first', 'history: up twice')
        run(b'\x1b[A\x1b[A\x1b[A\x1b[B\n', b'second', 'history: three up, one down')
        run(b'echo ab\x7fc\n', b'ac', 'backspace')
        os.write(fd, b'exit\n')
        os.waitpid(pid, 0)
    print('test-msh-tab: ' + ('FAIL' if fails else 'PASS'))
    return 1 if fails else 0


if __name__ == '__main__':
    sys.exit(main() if shutil.which('gcc') else 0)
