#!/usr/bin/env python3
"""A2-882: msh TAB completion, typed at a host build of msh through a pty.
A2-915: and its line editor: the cursor keys, ^A ^E ^U, backspace in the middle of a
line, history up and down, as VT100 sequences and as the //e's Up arrow.

usage: test-msh-tab.py            (needs gcc)

Each case types a line containing TAB and checks what the shell then ran. The
editor cases also feed what the shell sent to a small model of a terminal (BS,
carriage return, text over text) and check the line it SHOWS and where the cursor
is, before the line is entered: a redraw that is wrong shows there and not in what
the shell runs.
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
import termios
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
        # $(( )) and the decimal output: msh divides by its own routine now (A2-915),
        # so every sign combination, the edges of 16 bits and a spread of values are
        # compared with C's own / and % (toward zero)
        def c_div(a, b):
            q = abs(a) // abs(b)
            return q if (a < 0) == (b < 0) else -q

        def c_mod(a, b):
            return a - b * c_div(a, b)

        vals = [0, 1, 2, 3, 7, 9, 10, 11, 99, 100, 101, 255, 256, 999, 1000, 9999, 10000,
                12345, 32766, 32767, -1, -7, -10, -100, -12345, -32767]
        pairs = [(a, b) for a in vals for b in (1, 2, 3, 7, 10, 100, 255, 1000, 32767, -1, -3, -10, -777)]
        exprs, want = [], []
        for a, b in pairs:
            exprs.append('echo $((%d / %d)) $((%d %% %d))' % (a, b, a, b))
            want.append('%d %d' % (c_div(a, b), c_mod(a, b)))
        exprs += ['echo $((5 / 0)) $((5 %% 0))' % (), 'echo $((0)) $((9)) $((10)) $((-32768)) $((32767 + 1 - 1))',
                  'echo $((1 + 2 * 3 - 4 / 2 + 7 % 4))']
        want += ['0 0', '0 9 10 -32768 32767', '8']
        r = subprocess.run([msh, '-c', '\n'.join(exprs)], capture_output=True, text=True, timeout=120,
                           env={'PATH': '/bin', 'ASAN_OPTIONS': 'detect_leaks=0'})
        got_lines = r.stdout.splitlines()
        bad = [(e, w, g) for e, w, g in zip(exprs, want, got_lines) if w != g]
        ok = len(got_lines) == len(want) and not bad
        print('  %s %d divisions, remainders and decimal outputs against C' % ('ok ' if ok else 'BAD', len(want)))
        if not ok:
            print('      first differences %r of %d lines' % (bad[:4], len(got_lines)))
            fails.append('arithmetic')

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
            end = time.monotonic() + timeout
            while PROMPT not in got:
                if not select.select([fd], [], [], max(0, end - time.monotonic()))[0]:
                    raise SystemExit('test-msh-tab: no prompt; got %r' % got)
                got.extend(os.read(fd, 4096))
            at = got.index(PROMPT)
            out = bytes(got[:at])
            del got[:at + len(PROMPT)]
            # msh prints the prompt before entering raw mode. Wait until the
            # PTY stops echoing so only msh redraws the next line of input.
            while termios.tcgetattr(fd)[3] & (termios.ICANON | termios.ECHO):
                if time.monotonic() >= end:
                    raise SystemExit('test-msh-tab: terminal stayed in cooked mode after prompt')
                time.sleep(0.001)
            return out.replace(b'\r', b'')

        until_prompt()

        def screen(timeout=0.4):
            """What the terminal shows after the shell has gone quiet: (row, column)."""
            row, col = list(PROMPT.decode()), len(PROMPT)    # the prompt was consumed
            end = time.time() + 5
            while time.time() < end:
                if not select.select([fd], [], [], timeout)[0]:
                    break
                got.extend(os.read(fd, 4096))
            for b in bytes(got):
                if b == 8:
                    col = max(0, col - 1)
                elif b == 13:
                    col = 0
                elif b == 10:
                    row, col = [], 0
                elif b >= 32:
                    while len(row) <= col:
                        row.append(' ')
                    row[col] = chr(b)
                    col += 1
            del got[:]
            return ''.join(row).rstrip(), col

        def edit(keys, line, col, what):
            """Type keys, check the line on the screen and the cursor in it; ^U and Enter end it."""
            for k in keys:
                os.write(fd, bytes([k]))
            row, c = screen()
            ok = row == (PROMPT.decode() + line).rstrip() and c == len(PROMPT) + col
            print('  %s %s' % ('ok ' if ok else 'BAD', what))
            if not ok:
                print('      shows %r, cursor %d; want %r, cursor %d' % (row, c, PROMPT.decode() + line, len(PROMPT) + col))
                fails.append(what)
            os.write(fd, b'\x15\n')          # ^U, Enter: an empty line, a new prompt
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
        # the line editor (A2-915)
        L, R = b'\x1b[D', b'\x1b[C'
        edit(b'echo ac' + L + b'b', 'echo abc', 7, 'insert in the middle: the tail is redrawn, the cursor after it')
        run(b'echo ac' + L + b'b\n', b'abc', 'and the line that runs is the edited one')
        edit(b'echo abxc' + L + b'\x7f', 'echo abc', 7, 'backspace in the middle')
        run(b'echo abxc' + L + b'\x7f\n', b'abc', 'and what runs')
        edit(b'echo a' + R + R + b'b', 'echo ab', 7, 'right at the end of the line goes nowhere')
        edit(b'ab' + L * 5 + b'x', 'xab', 1, 'left at the start goes nowhere')
        edit(b'ho hi\x01ec', 'echo hi', 2, '^A: the start of the line')
        run(b'ho hi\x01ec\n', b'hi', 'and the line runs')
        edit(b'echo ab\x01\x05c', 'echo abc', 8, '^E: the end of the line')
        edit(b'garbage\x15', '', 0, '^U kills the line')
        run(b'garbage\x15echo ok\n', b'ok', 'and a new one can be typed')
        edit(b'echo abc' + L * 3 + b'\x15', '', 0, '^U kills it from the middle')
        edit(b'abcd' + L + L + b'\x7f\x7f\x7f', 'cd', 0, 'backspace to the start, then nothing more')
        edit(b'echo abc\x01' + R * 5 + b'X', 'echo Xabc', 6, 'right across the line (^A, five rights)')
        run(b'echo aaa\n', b'aaa', 'history for the next cases')
        run(b'echo bbb\n', b'bbb', 'a line')
        run(b'echo bbb\n', b'bbb', 'the same again: one history entry')
        run(b'\x1b[A\x1b[A\n', b'aaa', 'up twice skips the repeated line')
        run(b'echo bbb\n', b'bbb', 'history is aaa, bbb')
        edit(b'\x1b[A', 'echo bbb', 8, 'up: the last line, the cursor at its end')
        edit(b'\x1b[A\x1b[A\x1b[B', 'echo bbb', 8, 'up, up, down')
        edit(b'\x1b[A\x1b[B', '', 0, 'down past the newest: an empty line')
        edit(b'\x1b[A' + b'\x7f' * 2 + b'XY', 'echo bXY', 8, 'a history line can be edited')
        run(b'\x1b[A' + b'\x7f' * 2 + b'ife\n', b'bife', 'and run')
        edit(b'\x1b[Aab\x1b[A', 'echo bbb', 8, 'up after an edit: the line before')
        edit(b'\x1b[A' + L * 2 + b'Z', 'echo biZfe', 8, 'history, then left, then a character')
        run(b'\x0b\n', b'bife', 'the //e up arrow ($0B) is up')
        edit(b'\x0b\x0b', 'echo bbb', 8, 'twice')
        edit(b'echo hello\x01\t', 'echo hello', 0, 'TAB with the cursor not at the end does nothing')
        # Home, End and Delete as VT100 and xterm send them (A2-919)
        for name, home, end in (('ESC [ H / ESC [ F', b'\x1b[H', b'\x1b[F'),
                                ('ESC [ 1 ~ / ESC [ 4 ~', b'\x1b[1~', b'\x1b[4~'),
                                ('ESC O H / ESC O F', b'\x1bOH', b'\x1bOF')):
            edit(b'ho hi' + home + b'ec', 'echo hi', 2, 'Home, ' + name)
            edit(b'echo ab' + home + end + b'c', 'echo abc', 8, 'End, ' + name)
            run(b'ho hi' + home + b'ec\n', b'hi', 'and the line that runs, ' + name)
        edit(b'echo hi\x1b[H\x1b[H' + b'x', 'xecho hi', 1, 'Home twice, then a character')
        edit(b'echo ab\x1b[F\x1b[F' + b'c', 'echo abc', 8, 'End twice')
        edit(b'\x1b[H\x1b[F', '', 0, 'Home and End on an empty line')
        edit(b'echo axbc' + L * 3 + b'\x1b[3~', 'echo abc', 6, 'Delete (ESC [ 3 ~) removes the character at the cursor')
        run(b'echo axbc' + L * 3 + b'\x1b[3~\n', b'abc', 'and what runs')
        edit(b'echo hi\x1b[H\x1b[3~', 'cho hi', 0, 'Delete at the start')
        edit(b'echo hi\x1b[3~', 'echo hi', 7, 'Delete at the end does nothing')
        edit(b'echo hi' + L * 2 + b'\x1b[3~\x1b[3~', 'echo ', 5, 'Delete to the end of the line')
        # what is not a key is swallowed whole, and the line is as it was
        for name, seq in (('ESC [ 2 ~ (Insert)', b'\x1b[2~'), ('ESC [ 5 ~ (PgUp)', b'\x1b[5~'),
                          ('ESC [ 15 ~ (F5)', b'\x1b[15~'), ('ESC [ 3 ; 5 ~', b'\x1b[3;5~'),
                          ('ESC [ Z', b'\x1b[Z'), ('ESC O P (F1)', b'\x1bOP'), ('ESC [ 1 ; 5 C', b'\x1b[1;5C'),
                          ('ESC [ 99 ~', b'\x1b[99~'), ('ESC [ ~', b'\x1b[~')):
            if b'C' not in seq:             # a right with a modifier is a right: it moves
                edit(b'echo abc' + L + seq, 'echo abc', 7, 'ignored, the cursor mid-line: ' + name)
            edit(b'echo ab' + seq + b'c', 'echo abc', 8, 'ignored, the line goes on: ' + name)
        edit(b'echo ab\x1b[1;5D' + b'X', 'echo aXb', 7, 'ESC [ 1 ; 5 D: a left with a modifier is a left')
        os.write(fd, b'exit\n')
        os.waitpid(pid, 0)
    print('test-msh-tab: ' + ('FAIL' if fails else 'PASS'))
    return 1 if fails else 0


if __name__ == '__main__':
    sys.exit(main() if shutil.which('gcc') else 0)
