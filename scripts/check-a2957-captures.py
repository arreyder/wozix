#!/usr/bin/env python3
"""A2-957 scorecard: the A2-917/A2-943 qualification oracle plus the A2-952 checks.

Runs scripts/check-a2917-captures.py first and prints its scorecard verbatim
(that is the qualification oracle: ping 2/2, the HTTP body, the nc echo and
daytime answers, a refused closed port, netd.stat crc_errors 0 with traffic
both ways, netstat overruns 0 / drops 0, the dmesg slot 2 6551 line, the halt,
and the host peer's own stats).  Then it adds the three witnesses this task
needs on top of that oracle:

  * hardware: zero `OVRN` taps -- with A2_DEBUG_SSC=3 MAME prints one line
    every time the guest reads the 6551 status register with OVRN latched, so
    this is the emulator's own witness that no character was lost, not the
    guest's arithmetic;
  * hardware: the `RD` taps -- every byte the program read out of the 6551
    DATA register.  A link that never received anything cannot pass a ping,
    but the count is the receive-side proof, and it is what the host peer's
    frame count should agree with;
  * the halt marker -- the run must have stopped on the guest's own
    `shutdown` banner, not on the wall cap.

The stock checker can be replaced for testing with A2957_STOCK.

usage: check-a2957-captures.py <run-dir> <work-dir> <mode>
"""
import os
import re
import subprocess
import sys
from pathlib import Path

CAPS = Path(sys.argv[1] if len(sys.argv) > 1 else 'build/a2917-mame/run-a2957-ppp')
WORK = Path(sys.argv[2] if len(sys.argv) > 2 else 'build/a2917-mame')
MODE = sys.argv[3] if len(sys.argv) > 3 else 'ppp'

STOCK = Path(os.environ.get('A2957_STOCK') or Path(__file__).with_name('check-a2917-captures.py'))

ok = fail = note = 0


def report(kind, name, detail=''):
    global ok, fail, note
    if kind == 'ok':
        ok += 1
    elif kind == 'FAIL':
        fail += 1
    else:
        note += 1
    print(f'  {kind:4} {name}{(" -- " + detail) if detail else ""}')


print(f'== A2-957: --{MODE} on the a2-952 card (A2-917 oracle first) ==')
p = subprocess.run([sys.executable, '-I', str(STOCK), str(CAPS), str(WORK), MODE],
                   capture_output=True, text=True)
sys.stdout.write(p.stdout)
sys.stderr.write(p.stderr)
base_rc = p.returncode

# ---- hardware: the 6551's own witnesses ------------------------------------
mame = CAPS / 'mame.log'
if not mame.exists():
    report('FAIL', 'hardware: MAME tap log', f'{mame} is missing')
else:
    text = mame.read_text(errors='replace')
    ovrn = [ln for ln in text.splitlines() if ln.startswith('OVRN ')]
    rds = [ln for ln in text.splitlines() if ln.startswith('RD ')]
    if not ovrn:
        report('ok', 'hardware: no 6551 overrun was ever latched (OVRN taps 0)')
    else:
        report('FAIL', 'hardware: no 6551 overrun was ever latched',
               f'{len(ovrn)} OVRN taps, first: {ovrn[0][:60]}')
    if not rds:
        report('FAIL', 'hardware: the guest read bytes out of the 6551', 'no RD taps at all')
    elif len(rds) < 100:
        report('note', 'hardware: the guest read bytes out of the 6551',
               f'only {len(rds)} RD taps (a ping + HTTP + nc run expects hundreds)')
    else:
        report('ok', 'hardware: the guest read bytes out of the 6551', f'{len(rds)} RD taps')
    cmds = [ln for ln in text.splitlines() if ln.startswith('CMD ')]
    report('note', 'hardware: 6551 command writes', f'{len(cmds)} CMD taps')

# ---- the run stopped where it should ---------------------------------------
markers = CAPS / 'markers.log'
if markers.exists() and re.search(r'halted frame=\d+', markers.read_text(errors='replace')):
    report('ok', 'halt: the run stopped on the shutdown banner')
else:
    report('FAIL', 'halt: the run stopped on the shutdown banner',
           'no "halted frame=" in markers.log (wall cap or MAME exit)')

print(f'== A2-957 scorecard: {ok} ok / {fail} FAIL / {note} notes '
      f'(A2-917 oracle rc {base_rc}) ==')
sys.exit(1 if (fail or base_rc) else 0)
