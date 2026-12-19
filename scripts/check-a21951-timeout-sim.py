#!/usr/bin/env python3
"""A2-1951: price the `timeout` busy-poll fix in the full-system sim.c
harness (HOST, 0 MAME boots) on the A2-1928 RC4 workstation card.

usage: check-a21951-timeout-sim.py SIM SP_BIN CARD_OLD CARD_NEW OUTDIR

CARD_OLD is the RC4 card as shipped to A2-1949 (its /bin/timeout is the
pre-patch build); CARD_NEW is the same card with build/timeout.bin from
the patched maux tree at /bin/timeout.

Cases (each one fresh boot, cycles from the kernel reading Return to the
END1 marker, as bench-direct-workstation.py / check-a21949-du-sim.py):

  old/new  time -p timeout 240 du /bin    the A2-1949 cost row
  new      time -p du /bin                the bare-walk control
  old/new  time -p timeout 2 du /bin      deadline accuracy / rc=124
  new      time -p timeout 240 true       child-exit detection latency

The point of the pair is the OVERHEAD of the watchdog: old vs new
timeout, and new vs bare, on identical walks.  Saved cards carry the
guest's own `time -p` output (`real`), which is the number to quote.
"""
import os
import re
import shutil
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

if len(sys.argv) < 6:
    sys.exit(__doc__)
SIM, SP, CARD_OLD, CARD_NEW, OUT = sys.argv[1:6]
OUT = Path(OUT)
OUT.mkdir(parents=True, exist_ok=True)
HZ = 1021800.0

CASES = [
    # name, card, command
    ('old timeout 240 du /bin', 'old',
     'time -p timeout 240 du /bin > /root/a21951-old.out '
     '2>> /root/a21951-old.t; echo OLDrc=$?'),
    ('new timeout 240 du /bin', 'new',
     'time -p timeout 240 du /bin > /root/a21951-new.out '
     '2>> /root/a21951-new.t; echo NEWrc=$?'),
    ('new bare du /bin', 'new',
     'time -p du /bin > /root/a21951-bare.out '
     '2>> /root/a21951-bare.t; echo BARErc=$?'),
    ('old timeout 2 du /bin (kill)', 'old',
     'time -p timeout 2 du /bin > /root/a21951-okill.out '
     '2>> /root/a21951-okill.t; echo OKILLrc=$?'),
    ('new timeout 2 du /bin (kill)', 'new',
     'time -p timeout 2 du /bin > /root/a21951-nkill.out '
     '2>> /root/a21951-nkill.t; echo NKILLrc=$?'),
    ('new timeout 240 true', 'new',
     'time -p timeout 240 true > /root/a21951-quick.out '
     '2>> /root/a21951-quick.t; echo QUICKrc=$?'),
]

cards = {'old': CARD_OLD, 'new': CARD_NEW}


def run(case):
    name, which, cmd = case
    with tempfile.TemporaryDirectory() as t:
        boot = os.path.join(t, 'boot')
        with open(cards[which], 'rb') as f, open(boot, 'wb') as g:
            g.write(f.read(512))
        run_card = os.path.join(t, 'card.hdv')
        shutil.copyfile(cards[which], run_card)
        args = [SIM, boot, SP, run_card, '--mockingboard', '--max',
                '2000000000', '--on', 'a2e0$', cmd + '; echo E""ND1\\r',
                '--until', 'END1',
                '--save', str(OUT / (re.sub(r'\W+', '-', name) + '.save'))]
        try:
            out = subprocess.run(args, capture_output=True,
                                 timeout=3600).stdout.decode('latin-1')
        except subprocess.TimeoutExpired:
            return name, -1, 'sim wall timeout'
    st = re.search(r'(?m)^STATE .*$', out)
    cycles = int(dict(re.findall(r'(\w+)=(\S+)', st.group(0)))['cycles']) \
        - int(dict(re.findall(r'(\w+)=(\S+)', st.group(0)))['consumed'])
    rc = re.search(r'(?:OLD|NEW|BARE|OKILL|NKILL|QUICK)rc=(\d+)', out)
    return name, cycles, ('rc=%s' % rc.group(1)) if rc else ''


with ThreadPoolExecutor(3) as pool:
    rows = list(pool.map(run, CASES))

print('%-32s %12s %9s  %s' % ('case', 'cycles', 'guest s', 'result'))
for name, cycles, extra in rows:
    print('%-32s %12d %9.2f  %s' % (name, cycles, cycles / HZ, extra))
