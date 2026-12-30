#!/usr/bin/env python3
"""A2-3352: native-asm /bin/head and /bin/fold on LF, CR and CRLF text.

usage: check-a2-3352-head-fold-lf-sim.py SIM SPROM WORKDIR CARD ROOT [OLD_BINDIR]

Boots the workstation card and compares raw card bytes against the model
below: a terminator is CR, LF or a CRLF pair, either high bit.  head copies
bytes through unchanged; fold emits $8D for every line end and keeps the
content bytes.  Fixtures include a CRLF split across head/fold's 255 B read.

With OLD_BINDIR (the pre-change head.bin and fold.bin) the script also times
old against new, per tool, on $8D-terminated input, where both must print
identical bytes, and fails if the new one is more than 10% slower.
"""
import shutil
import subprocess
import sys
from pathlib import Path

if len(sys.argv) not in (6, 7):
    sys.exit(__doc__)
SIM, SPROM, WORK, CARD, ROOT = sys.argv[1:6]
OLD = Path(sys.argv[6]) if len(sys.argv) == 7 else None
WORK, ROOT = Path(WORK), Path(ROOT)
WORK.mkdir(parents=True, exist_ok=True)
A2M = ROOT / 'build' / 'tools' / 'a2minix'
checks = fails = 0


def check(ok, what, detail=''):
    global checks, fails
    checks += 1
    if not ok:
        fails += 1
        print('  FAIL %s %s' % (what, detail))


def lines(data):
    """[(content, terminator bytes)], terminator b'' on an unterminated tail."""
    out, start, i = [], 0, 0
    while i < len(data):
        c = data[i] & 0x7F
        if c not in (0x0A, 0x0D):
            i += 1
            continue
        end = i + 1
        if c == 0x0D and end < len(data) and data[end] & 0x7F == 0x0A:
            end += 1
        out.append((data[start:i], data[i:end]))
        start = i = end
    if start < len(data):
        out.append((data[start:], b''))
    return out


def head_model(data, n):
    got = lines(data)[:n]
    out = b''.join(c + t for c, t in got)
    # A native $8D on the last wanted line is not looked past (tty safety).
    if got and len(got) == n and len(got[-1][1]) == 2 and got[-1][1][0] == 0x8D:
        out = out[:-1]
    return out


def width_of(row, byte, col, bflag):
    c = byte | 0x80
    if not bflag and c == 0x89:
        return (col & ~7) + 8
    if not bflag and c == 0x88:
        return max(col - 1, 0)
    return col + 1


def fold_row(line, width, bflag, sflag):
    rows, row, col = [], bytearray(), 0
    for byte in line:
        while True:
            new = width_of(row, byte, col, bflag)
            if new <= width or col == 0 or (not bflag and byte | 0x80 == 0x88):
                row.append(byte)
                col = new
                break
            blanks = [k for k, b in enumerate(row) if b | 0x80 in (0xA0, 0x89)]
            cut = blanks[-1] + 1 if sflag and blanks else len(row)
            rows.append(bytes(row[:cut]))
            row, col = row[cut:], 0
            for b in row:
                col = width_of(row, b, col, bflag)
    return b'\x8d'.join(rows + [bytes(row)])


def fold_model(data, width=80, bflag=False, sflag=False):
    return b''.join(fold_row(c, width, bflag, sflag) + (b'\x8d' if t else b'')
                    for c, t in lines(data))


# Rows validated against GNU fold (from the A2-2993 suite): pin the model.
for data, w, sf, want in (
        (b'12345678X\n', 8, False, b'12345678\nX\n'),
        (b'12345678\tx\n', 8, False, b'12345678\n\t\nx\n'),
        (b'1234567\tx\n', 9, False, b'1234567\tx\n'),
        (b'aaa bbb ccc\n', 5, True, b'aaa \nbbb \nccc\n')):
    got = fold_model(data, w, False, sf)
    if got != want.replace(b'\n', b'\x8d'):
        sys.exit('model self-test: %r -> %r' % (data, got))


def hi(data):
    return bytes(b | 0x80 for b in data)


words = [b'alpha', b'beta one two', b'', b'col\tumn\ttabs', b'delta words here']
FIX = {
    'lf': b'\n'.join(words) + b'\n',
    'lfhi': hi(b'\n'.join(words) + b'\n'),
    'cr': hi(b'\r'.join(words) + b'\r'),
    'cr0': b'\r'.join(words),
    'crlf': b'\r\n'.join(words) + b'\r\n',
    'crlfhi': hi(b'\r\n'.join(words) + b'\r\n'),
    'mixed': b'one\x8dtwo\rthree\x8d\x0afour\nfive\r\nsix',
    'blank': b'\n\n\r\n\r\x8d\x8aend\n\n',
    'empty': b'',
    'nonl': b'no terminator at all',
    'split': b'x' * 254 + b'\r\n' + b'y' * 253 + b'\r\n' + b'tail\n',
    'long': b'z' * 600 + b'\ntail\n',
    'bs': b'abcdefg\bhij\tk\n1234567\t8\n',
}
TESTS = []
for f, data in FIX.items():
    path = '/root/f-' + f
    for n in (0, 1, 2, 3, 10):
        TESTS.append(('head -n %d %s' % (n, path), head_model(data, n)))
    TESTS.append(('cat %s | head -n 2' % path, head_model(data, 2)))
    for opts, kw in (('', {}), ('-w 8 ', dict(width=8)),
                     ('-s -w 5 ', dict(width=5, sflag=True)),
                     ('-b -w 8 ', dict(width=8, bflag=True))):
        TESTS.append(('fold %s%s' % (opts, path), fold_model(data, **kw)))
    TESTS.append(('cat %s | fold -w 8' % path, fold_model(data, 8)))


def a2(*args):
    return subprocess.run([str(A2M)] + [str(a) for a in args],
                          capture_output=True)


def stage(card, name, data, guest, mode='0644'):
    host = card.parent / name
    host.write_bytes(data)
    a2('put', card, host, guest, '--mode', mode)
    check(a2('cat', card, guest).stdout == data, 'staged ' + guest)


def boot(card, typed, extra=()):
    boot_img = card.with_suffix('.boot')
    with open(card, 'rb') as f:
        boot_img.write_bytes(f.read(512))
    saved = card.with_suffix('.after')
    r = subprocess.run(
        [SIM, str(boot_img), SPROM, str(card), '--mockingboard',
         '--settle', '12000000', '--max', '2000000000', '--save', str(saved),
         *extra, '--on', 'a2e0$', typed + '; echo A""3352DONE\r',
         '--until', 'A3352DONE'], capture_output=True, timeout=1500)
    check(r.returncode == 0 and b'A3352DONE' in r.stdout, 'boot: ' + typed)
    return saved


# --- semantics, on the shipped card -----------------------------------------
bdir = WORK / 'sem'
bdir.mkdir(exist_ok=True)
card = bdir / 'card.hdv'
shutil.copyfile(CARD, card)
for f, data in FIX.items():
    stage(card, 'f-' + f, data, '/root/f-' + f)
scripts = ['true >/root/rc\n']
for i, (cmd, _) in enumerate(TESTS):
    line = '%s >/root/o%d 2>>/root/err; echo %d=$? >>/root/rc\n' % (cmd, i, i)
    if len(scripts[-1]) + len(line) > 2800:
        scripts.append('')
    scripts[-1] += line
for i, body in enumerate(scripts):
    stage(card, 's%d.msh' % i, body.encode(), '/root/s%d.msh' % i, '0755')
stage(card, 'drv.msh',
      ''.join('msh /root/s%d.msh\n' % i for i in range(len(scripts))).encode(),
      '/root/drv.msh', '0755')
saved = boot(card, 'msh /root/drv.msh')
log = bytes(b & 0x7F for b in a2('cat', saved, '/root/rc').stdout)
rcs = set(log.replace(b'\r', b'\n').decode().split())
for i, (cmd, want) in enumerate(TESTS):
    got = a2('cat', saved, '/root/o%d' % i)
    check('%d=0' % i in rcs and got.returncode == 0 and got.stdout == want,
          cmd, 'want=%r got=%r' % (want[:80], got.stdout[:80]))
check(a2('cat', saved, '/root/err').stdout == b'', 'stderr stays empty')
print('  semantics: %d commands' % len(TESTS))

# --- old vs new, per tool, same work ----------------------------------------
if OLD:
    stress = hi(b''.join(b'r%04d xy\r' % i for i in range(2000)))
    cases = (('head file', 'head -n 2000 /root/s >/root/o'),
             ('head pipe', 'cat /root/s | head -n 2000 >/root/o'),
             ('fold file', 'fold -w 4 /root/s >/root/o'),
             ('fold pipe', 'cat /root/s | fold -w 4 >/root/o'))
    for name, cmd in cases:
        tool, result = name.split()[0], {}
        for tag in ('old', 'new'):
            d = WORK / ('%s-%s' % (tag, name.replace(' ', '-')))
            d.mkdir(exist_ok=True)
            card = d / 'card.hdv'
            shutil.copyfile(CARD, card)
            if tag == 'old':
                sd = d / 'stage'
                sd.mkdir(exist_ok=True)
                shutil.copyfile(OLD / (tool + '.bin'), sd / tool)
                a2('populate', card, sd, '--dest', '/bin', '--mode', '0755',
                   '--exec-aux', '$0800', '--replace')
                check(a2('cat', card, '/bin/' + tool).stdout ==
                      (sd / tool).read_bytes(), 'old /bin/%s staged' % tool)
            stage(card, 's', stress, '/root/s')
            prof = d / 'prof.txt'
            after = boot(card, cmd, ('--profile', str(prof)))
            total = sum(int(p[2]) for p in
                        (l.split() for l in prof.read_text().splitlines())
                        if len(p) == 3)
            result[tag] = (total, a2('cat', after, '/root/o').stdout)
        (old, oout), (new, nout) = result['old'], result['new']
        check(oout == nout and len(oout) >= len(stress),
              name + ': identical output', '%d/%d' % (len(oout), len(nout)))
        check(0 < new <= old * 1.10, name + ': within +10% cycles')
        print('  %s: old %d new %d cycles (%+.2f%%), %d B output'
              % (name, old, new, (new / old - 1) * 100, len(nout)))

print('check-a2-3352-head-fold-lf-sim: %s %d/%d'
      % ('FAIL' if fails else 'PASS', checks - fails, checks))
sys.exit(1 if fails else 0)
