#!/usr/bin/env python3
"""A2-1848: msh `VAR=val cmd` prefix assignments, booted in sim.c.

A2-1832 found msh dropped prefix assignments for external commands, so
`WOZIX_NO_OFFLOAD=1 time sha256sum big` never reached sha256sum. This boots
the workstation card and checks, from the guest:

  - `A=1 env` shows A=1 and the shell's $A stays unset afterwards;
  - two prefixes reach the child; a prefix on a pipeline's middle stage;
  - `WOZIX_OFFLOAD_TRACE=1 sha256sum /etc/group` prints the trace line;
  - `WOZIX_NO_OFFLOAD=1 WOZIX_OFFLOAD_TRACE=1 time sha256sum /etc/group`
    reports reason=offload_disabled through `time`;
  - afterwards no WOZIX_ variable is in the shell's environment and a plain
    sha256sum prints no trace.

usage: check-msh-prefix-env-sim.py SIM SPROM WORKDIR CARD
"""
import os
import re
import shutil
import subprocess
import sys

SIM, SPROM, W, CARD = sys.argv[1:5]
os.makedirs(W, exist_ok=True)
card = os.path.join(W, 'pfx.hdv')
shutil.copyfile(CARD, card)
boot = os.path.join(W, 'pfx.boot')
with open(card, 'rb') as f, open(boot, 'wb') as g:
    g.write(f.read(512))

L = ' >>/root/pfx.log 2>&1'
steps = [
    '{ echo PONE; A=1 env | grep "^A="; echo "[$A]"; }' + L,
    '{ echo PTWO; A=1 B=2 env | grep -c "^[AB]="; echo x | C=3 env | grep "^C="; '
    'echo "[$B][$C]"; }' + L,
    '{ echo PTRC; WOZIX_OFFLOAD_TRACE=1 sha256sum /etc/group; }' + L,
    '{ echo PTIM; WOZIX_NO_OFFLOAD=1 WOZIX_OFFLOAD_TRACE=1 time sha256sum /etc/group; }' + L,
    '{ echo PEND; env | grep -c WOZIX_; sha256sum /etc/group; }' + L,
]
saved = os.path.join(W, 'pfx-after.hdv')
args = [SIM, boot, SPROM, card, '--mockingboard', '--settle', '12000000',
        '--max', '3000000000', '--save', saved]
wait = 'a2e0$'  # A2-1814 PS1
for i, c in enumerate(steps, 1):
    args += ['--on', wait, c + '; echo E""ND%d\\r' % i]
    wait = 'END%d' % i
args += ['--until', wait]
subprocess.run(args, capture_output=True, timeout=1500)
A2M = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))),
                   'build', 'tools', 'a2minix')
raw = subprocess.run([A2M, 'cat', saved, '/root/pfx.log'], capture_output=True).stdout
text = bytes(b & 0x7F for b in raw).decode('ascii', 'replace').replace('\r', '\n')

checks = fails = 0


def check(ok, what):
    global checks, fails
    checks += 1
    print(('  ok   ' if ok else '  FAIL ') + what)
    if not ok:
        fails += 1


def section(name):
    m = re.search(r'(?ms)^%s\n(.*?)(?=^P[A-Z]{3}\n|\Z)' % name, text)
    return m.group(1) if m else ''


s1, s2, s3, s4, s5 = (section(n) for n in ('PONE', 'PTWO', 'PTRC', 'PTIM', 'PEND'))
check(re.search(r'(?m)^A=1\s*$', s1) is not None, 'A=1 env: the child sees A=1')
check('[]' in s1, 'A=1 env: the shell\'s $A stays unset (no leak)')
check(re.search(r'(?m)^2\s*$', s2) is not None, 'A=1 B=2 env: both reach the child')
check(re.search(r'(?m)^C=3\s*$', s2) is not None, 'echo x | C=3 env: a pipeline stage prefix')
check('[][]' in s2, 'no leak of B or C into the shell')
check('sha256sum: /etc/group: backend=sw reason=no_card' in s3,
      'WOZIX_OFFLOAD_TRACE=1 sha256sum: trace line (sim has no CoGS)')
check('sha256sum: /etc/group: backend=sw reason=offload_disabled' in s4,
      'WOZIX_NO_OFFLOAD=1 WOZIX_OFFLOAD_TRACE=1 time sha256sum: offload_disabled through time')
check(re.search(r'(?m)^0\s*$', s5) is not None and 'backend=' not in s5 and
      re.search(r'(?m)^[0-9a-f]{64}  /etc/group', s5) is not None,
      'afterwards: no WOZIX_ in the environment, no trace, digest printed')
if fails:
    print('\n'.join('    | ' + l for l in text.split('\n')[-40:]))
print('check-msh-prefix-env-sim: %d checks, %d failed' % (checks, fails))
sys.exit(1 if fails else 0)
