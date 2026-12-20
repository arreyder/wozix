#!/usr/bin/env python3
"""A2-2085: price `ls` option variants in the full-system sim.c harness
(HOST, cycle-exact 65C02, instant card, 0 MAME boots).

usage: a22085-ls-sim.py SIM SP_BIN CARD OUTDIR [--profile] [--tz SPEC]

Each case is one fresh boot of a scratch copy of CARD; the command is typed
at the root prompt and the cycles from the kernel reading the Return key to
the END marker are reported (as check-a21949-du-sim.py), together with the
SmartPort block count the run issued (the card is instant in sim, so a real
disk adds per-block latency on top).  With --profile the per-PC cycle split
(k kernel / v VFS bank / u user) is summarised per context.
"""
import os
import re
import shutil
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

args = [a for a in sys.argv[1:] if not a.startswith('--')]
if len(args) < 4:
    sys.exit(__doc__)
SIM, SP, CARD, OUT = args[:4]
PROFILE = '--profile' in sys.argv
TZ = None
if '--tz' in sys.argv:
    TZ = sys.argv[sys.argv.index('--tz') + 1]
    args = [a for a in args if a != TZ]
OUT = Path(OUT)
OUT.mkdir(parents=True, exist_ok=True)
HZ = 1021800.0

CASES = [
    ('true', 'true'),
    ('ls /', 'ls / > /tmp/o'),
    ('ls -a /', 'ls -a / > /tmp/o'),
    ('ls -l /', 'ls -l / > /tmp/o'),
    ('ls -al /', 'ls -al / > /tmp/o'),
    ('ls -an /', 'ls -an / > /tmp/o'),
    ('ls -i /bin', 'ls -i /bin > /tmp/o'),
    ('ls -1 /bin', 'ls -1 /bin > /tmp/o'),
    ('ls -C /bin', 'ls -C /bin > /tmp/o'),
    ('ls /bin', 'ls /bin > /tmp/o'),
    ('ls -l /bin', 'ls -l /bin > /tmp/o'),
    ('ls -d /', 'ls -d / > /tmp/o'),
    ('ls -R /etc', 'ls -R /etc > /tmp/o'),
]
if os.environ.get('A22085_CASES'):
    keep = os.environ['A22085_CASES'].split(',')
    CASES = [c for c in CASES if c[0] in keep]


def run(name, cmd):
    pre = ('export TZ=%s; ' % TZ) if TZ else ''
    with tempfile.TemporaryDirectory(dir=str(OUT)) as t:
        boot = os.path.join(t, 'boot')
        with open(CARD, 'rb') as f, open(boot, 'wb') as g:
            g.write(f.read(512))
        card = os.path.join(t, 'card.hdv')
        shutil.copyfile(CARD, card)
        prof = os.path.join(t, 'prof')
        argv = [SIM, boot, SP, card, '--mockingboard', '--max', '3000000000']
        if pre:
            argv += ['--on', 'a2e0$', pre + 'echo P""RE\r', '--on', 'PRE',
                     cmd + '; echo E""ND1\r']
        else:
            argv += ['--on', 'a2e0$', cmd + '; echo E""ND1\r']
        argv += ['--until', 'END1']
        if PROFILE:
            argv += ['--profile', prof]
        out = subprocess.run(argv, capture_output=True,
                             timeout=3600).stdout.decode('latin-1')
        ctx = {}
        if PROFILE and os.path.exists(prof):
            with open(prof) as f:
                for line in f:
                    c, pc, n = line.split()
                    ctx.setdefault(c, []).append((int(n), int(pc, 16)))
            shutil.copyfile(prof, OUT / (re.sub(r'\W+', '_', name) + '.prof'))
    st = dict(re.findall(r'(\w+)=(\S+)', re.search(r'(?m)^STATE .*$', out).group(0)))
    cycles = int(st['cycles']) - int(st['consumed'])
    done = any('END1' in l and 'E""ND1' not in l
               for l in out.split('\n') if l.startswith('SCREEN'))
    return name, cycles, done, st, ctx


with ThreadPoolExecutor(max_workers=8) as ex:
    res = list(ex.map(lambda c: run(*c), CASES))

base = None
print('%-12s %12s %8s %6s %s' % ('case', 'cycles', 'sec', 'done', 'k/v/u Mcyc'))
for name, cyc, done, st, ctx in res:
    if name == 'true':
        base = cyc
    split = ' '.join('%s=%.2f' % (c, sum(n for n, _ in v) / 1e6)
                     for c, v in sorted(ctx.items()))
    blocks = ' '.join('%s=%s' % (k, st[k]) for k in ('read', 'written', 'reads', 'writes')
                      if k in st)
    print('%-12s %12d %8.2f %6s %s %s' % (name, cyc, cyc / HZ, done, split, blocks))
if base is not None:
    print('(subtract the `true` row for the command alone: %d cycles = %.2f s)'
          % (base, base / HZ))
