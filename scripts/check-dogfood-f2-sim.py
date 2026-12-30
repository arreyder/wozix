#!/usr/bin/env python3
"""A2-1945: decompose the A2-1928 Pillar 4 "~9 s per command" fixed overhead
in the full-system sim.c harness (HOST, 0 MAME boots).

usage: check-dogfood-f2-sim.py SIM SP_BIN CARD [ROOT]

The dogfood gate times each benchmarked line with an a2prof mark window
(`mkmark` opens/closes) *and* the guest's `time -p`.  The two disagree by
~9 s in every window: e.g. `cat /etc/hosts` had a 10.71 s mark window but
1.41 s guest real.  This checker boots the same RC4 workstation card in
sim.c (cycle-exact, no device latency, 1.0218 MHz) and prices every part
of the window -- the command itself, the `time` wrapper, the two `mkmark`
spawns, the `echo` proof line and the redirections -- so the fixed cost
can be attributed instead of guessed.

Each case is one fresh boot (cold caches), cycles from the kernel reading
the Return key to the completion marker, as bench-direct-workstation.py.
"""
import importlib.util
import shutil
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

if len(sys.argv) < 4:
    sys.exit(__doc__)
SIM, SP, CARD, ROOT = sys.argv[1:5]
ROOT = Path(ROOT)
WORK = ROOT / 'build' / 'a21945'
WORK.mkdir(parents=True, exist_ok=True)

spec = importlib.util.spec_from_file_location(
    'wsbench', ROOT / 'scripts' / 'bench-direct-workstation.py')
wsbench = importlib.util.module_from_spec(spec)
sys.modules[spec.name] = wsbench
spec.loader.exec_module(wsbench)

# stage mkmark (the gate's mark writer) onto a scratch card
mk = WORK / 'mkmark.bin'
subprocess.run([str(ROOT / 'sdk/maux/bin/mos-maux-clang'), '-Oz', '-o', str(mk),
                str(ROOT / 'tests/prof/mkmark.c')], check=True,
               env={**__import__('os').environ, 'MAUX_NOSTDIO': '1'})
card = WORK / 'rc4-f2-card.hdv'
shutil.copyfile(CARD, card)
subprocess.run([str(ROOT / 'build/tools/a2minix'), 'put', str(card), str(mk),
                '/bin/mkmark', '--mode', '0755', '--uid', '0', '--gid', '2048'],
               check=True)

CASES = [
    ('true', 'true'),
    ('true; true', 'true; true'),
    ('echo hi', 'echo hi'),
    ('cat /etc/hosts', 'cat /etc/hosts'),
    ('time -p cat /etc/hosts', 'time -p cat /etc/hosts'),
    ('time -p true', 'time -p true'),
    ('uptime', 'uptime'),
    ('id', 'id'),
    ('mkmark 1; mkmark 2', 'mkmark 1; mkmark 2'),
    ('mkmark 1; cat; mkmark 2', 'mkmark 1; cat /etc/hosts; mkmark 2'),
    ('echo W8 rc >> log', 'echo W8 hosts rc=0 >> /root/f2-lat.log'),
    ('echo hi > file', 'echo hi > /root/f2-out.txt'),
    ('full W8 window',
     'mkmark 17; time -p cat /etc/hosts > /root/f2-hosts.out 2>> /root/f2-time.log; '
     'echo W8 hosts rc=$? >> /root/f2-lat.log; mkmark 18'),
]

with ThreadPoolExecutor(4) as pool:
    rows = list(pool.map(
        lambda c: wsbench.one(str(SIM), str(SP), str(card), c[0], c[1], None),
        CASES))

print('%-24s %12s %8s  %s' % ('case', 'cycles', 's', 'done'))
for name, cycles, reads, writes, done in rows:
    print('%-24s %12d %8.2f  %s' % (name, cycles, cycles / 1021800.0,
                                    'yes' if done else 'NO'))
