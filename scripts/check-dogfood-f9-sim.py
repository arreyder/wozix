#!/usr/bin/env python3
"""A2-1945: root-cause and reprove the A2-1928 Pillar 3 pager/editor exit
choreography in sim.c (HOST, 0 MAME boots).

usage: check-dogfood-f9-sim.py SIM SP_BIN CARD ROOT

The dogfood gate types a fixed key stream at the console: it starts
`less`/`more`/`top`/`ed`/`evi`, waits 300-600 frames, sends the quit key,
waits again, then sends `echo p3-after-<tool> > /root/p3-<tool>.txt`.  In
the A2-1928 run only `top` wrote its proof file.  Each case here replays
one tool's sequence on a fresh boot of the same RC4 card, saves the disk
and checks whether `/root/p3-<tool>.txt` exists: the wait is a +N-cycle
trigger (1 frame = 17030 cycles at 60 Hz) exactly like the harness.

Cases: the A2-1928 sequence (`-old`) and candidate fixes (`-new`).
"""
import re
import shutil
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

if len(sys.argv) < 5:
    sys.exit(__doc__)
SIM, SP, CARD, ROOT = sys.argv[1:5]
ROOT = Path(ROOT)
WORK = ROOT / 'build' / 'a21945' / 'f9'
WORK.mkdir(parents=True, exist_ok=True)
A2M = str(ROOT / 'build/tools/a2minix')
FRAME = 17030.0                     # 60 Hz at 1.0218 MHz

# (name, command, wait-before-quit frames, quit keys, stage p3-edit.txt)
CASES = [
    ('less-old',    'less /etc/profile',  300, 'q',      True),
    ('less-new',    'less /etc/profile', 1800, 'q',      True),
    ('more-old',    'more /etc/profile',  300, 'q',      True),
    ('more-new-q',  'more /etc/profile', 1800, 'q',      True),
    ('more-new-noq', 'more /etc/profile', 1800, '',      True),
    ('top-old',     'top',                600, 'q',      True),
    ('ed-old',      'ed /root/p3-edit.txt', 300, 'Q',    True),
    ('ed-old-missing', 'ed /root/p3-edit.txt', 300, 'Q', False),
    ('ed-new-Qcr',  'ed /root/p3-edit.txt', 1800, 'Q\r', True),
    ('evi-old',     'evi /root/p3-vi.txt', 600, ':q!\r', True),
    ('evi-new',     'evi /root/p3-vi.txt', 1800, ':q!\r', True),
]


def proof(tool):
    return 'p3-%s.txt' % tool.split('-')[0]


def boot(case):
    name, command, wait_frames, quit_keys, stage_edit = case
    tool = name.split('-')[0]
    disk = WORK / (name + '.hdv')
    shutil.copyfile(CARD, disk)
    if stage_edit:
        seed = WORK / (name + '.seed')
        seed.write_text('seed line\n')
        subprocess.run([A2M, 'put', str(disk), str(seed), '/root/p3-edit.txt',
                        '--mode', '0644'], check=True, capture_output=True)
    bootf = WORK / (name + '.boot')
    bootf.write_bytes(disk.read_bytes()[:512])
    saved = WORK / (name + '.save')
    marker = 'P3%s""OK' % tool.upper()
    args = [SIM, str(bootf), SP, str(disk), '--mockingboard',
            '--settle', '200000', '--max', '250000000', '--save', str(saved),
            '--on', 'a2e0$', command + '\r']
    wait_cyc = int(wait_frames * FRAME)
    if quit_keys:
        args += ['--on', '+%d' % wait_cyc, quit_keys]
        args += ['--on', '+%d' % 2000000,
                 'echo %s > /root/%s\r' % (marker, proof(name))]
    else:
        args += ['--on', '+%d' % (wait_cyc + 2000000),
                 'echo %s > /root/%s\r' % (marker, proof(name))]
    args += ['--on', '+%d' % 4000000, 'cat /root/%s\r' % proof(name)]
    args += ['--until', 'P3%sOK' % tool.upper()]
    p = subprocess.run(args, capture_output=True, text=True, timeout=900)
    state = re.search(r'(?m)^STATE .*$', p.stdout)
    got = ''
    if saved.exists():
        r = subprocess.run([A2M, 'cat', str(saved), '/root/%s' % proof(name)],
                           capture_output=True)
        got = r.stdout.decode('latin-1').strip()
    return (name, 'reached' if p.returncode == 0 and got else 'no-proof',
            got[:20], state.group(0)[:90] if state else 'no STATE')


with ThreadPoolExecutor(4) as pool:
    rows = list(pool.map(boot, CASES))
print('%-14s %-9s %-20s %s' % ('case', 'result', 'proof file', 'state'))
for name, res, got, state in rows:
    print('%-14s %-9s %-20s %s' % (name, res, repr(got), state))
