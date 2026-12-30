#!/usr/bin/env python3
"""A2-1949: price the Pillar 4 W4 `du /bin` rc=124 row in the full-system
sim.c harness (HOST, 0 MAME boots) on the A2-1928 RC4 workstation card.

usage: check-a21949-du-sim.py SIM SP_BIN CARD OUTDIR

The A2-1928/A2-1945 harness contains

    time -p timeout 60 du /bin > lat-du.out 2>> lat-time.log ; rc=$?

and the retained run (and A2-1945's sim replay) both show rc=124, i.e. the
guest `timeout` killed `du` at 60 s.  This checker boots the same card in
sim.c (cycle-exact, no device latency, 1.0218 MHz) once per case and asks
whether `du /bin` is an infinite loop (never finishes) or slow traversal
(finishes, but only after the 60 s budget), with `ls /bin` as the known
74 s traversal control and small trees as completed-du controls.

Each case is one fresh boot, cycles from the kernel reading the Return key
to the completion marker, as bench-direct-workstation.py.  Cases marked
(save) also write the scratch card so the guest output files can be read
back with a2minix (the busy cases run the real `du /bin` unbounded).
"""
import os
import re
import shutil
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

if len(sys.argv) < 5:
    sys.exit(__doc__)
SIM, SP, CARD, OUT = sys.argv[1:5]
OUT = Path(OUT)
OUT.mkdir(parents=True, exist_ok=True)
HZ = 1021800.0

card = OUT / 'du-card.hdv'
shutil.copyfile(CARD, card)

CASES = [
    # name, command, save?, expected
    ('du /bin (unbounded)', 'time -p du /bin > /root/a21949-dufull.out '
     '2>> /root/a21949-dufull.t', True),
    ('ls /bin (control)', 'time -p ls /bin > /root/a21949-lsbin.out '
     '2>> /root/a21949-lsbin.t', True),
    ('du /etc', 'du /etc', False),
    ('du /etc/hosts', 'du /etc/hosts', False),
    ('du /root', 'du /root', False),
    ('W4 exact: timeout 60 du /bin', 'time -p timeout 60 du /bin > '
     '/root/a21949-du.out 2>> /root/a21949-du.t; echo W4rc=$?', True),
]


def run(name, cmd, save):
    with tempfile.TemporaryDirectory() as t:
        boot = os.path.join(t, 'boot')
        with open(card, 'rb') as f, open(boot, 'wb') as g:
            g.write(f.read(512))
        run_card = os.path.join(t, 'card.hdv')
        shutil.copyfile(card, run_card)
        args = [SIM, boot, SP, run_card, '--mockingboard', '--max',
                '2000000000', '--on', 'a2e0$', cmd + '; echo E""ND1\\r',
                '--until', 'END1']
        if save:
            args += ['--save', str(OUT / (re.sub(r'\W+', '-', name) + '.save'))]
        try:
            out = subprocess.run(args, capture_output=True,
                                 timeout=3600).stdout.decode('latin-1')
        except subprocess.TimeoutExpired:
            return name, -1, False, 'sim wall timeout'
    st = re.search(r'(?m)^STATE .*$', out)
    cycles = int(dict(re.findall(r'(\w+)=(\S+)', st.group(0)))['cycles']) \
        - int(dict(re.findall(r'(\w+)=(\S+)', st.group(0)))['consumed'])
    done = any('END1' in l and 'E""ND1' not in l
               for l in out.split('\n') if l.startswith('SCREEN'))
    rc = re.search(r'(W4rc=|rc=)(\d+)', out)
    extra = ('rc=%s' % rc.group(2)) if rc else ''
    return name, cycles, done, extra


with ThreadPoolExecutor(4) as pool:
    rows = list(pool.map(lambda c: run(*c), CASES))

print('%-34s %12s %8s  %s' % ('case', 'cycles', 's', 'result'))
for name, cycles, done, extra in rows:
    print('%-34s %12d %8.2f  %s%s' % (
        name, cycles, cycles / HZ,
        'FINISHED' if done else 'DID NOT FINISH',
        ('  ' + extra) if extra else ''))
