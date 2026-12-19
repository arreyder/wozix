#!/usr/bin/env python3
"""A2-1832 (GitHub #14): sha256sum backend provenance, booted in sim.c.

On a real A2CoGS fw 1.51 card `sha256sum /bin/msh.real` (46 KiB) took
211.81 s and nothing said the card was never used: HASH ($30) is one-shot
(at most 2,045 data bytes, no continuation), so a 46 KiB file is 65C02
software by protocol. A2-1832 sends every input up to 2,045 bytes to the
card and adds WOZIX_OFFLOAD_TRACE=1. sim.c models no CoGS, so this checks,
from the guest:

  - the digests of an empty file, /etc/group (< 2,045 B) and the 46 KiB
    /bin/msh.real equal hashlib's over the same files read back from the
    saved image, with and without the trace (stdout is unchanged);
  - with WOZIX_OFFLOAD_TRACE=1 each input names its engine on stderr:
    small and empty files `backend=sw reason=no_card` (no card here),
    msh.real `backend=sw reason=too_large`;
  - WOZIX_NO_OFFLOAD=1 reports `reason=offload_disabled`;
  - without WOZIX_OFFLOAD_TRACE nothing reaches stderr.

The variables are exported, not given as a `VAR=1 cmd` prefix: msh's
exec_simple applies prefix assignments only to an assignment-only statement
and drops them for an external command (A2-1832 finding, reported for a
follow-up, fixed in A2-1848; scripts/check-msh-prefix-env-sim.py covers the
prefix form), so this check keeps the export form.

usage: check-sha256-trace-sim.py SIM SPROM WORKDIR CARD
"""
import hashlib
import os
import re
import shutil
import subprocess
import sys

SIM, SPROM, W, CARD = sys.argv[1:5]
os.makedirs(W, exist_ok=True)
card = os.path.join(W, 'sha.hdv')
shutil.copyfile(CARD, card)
boot = os.path.join(W, 'sha.boot')
with open(card, 'rb') as f, open(boot, 'wb') as g:
    g.write(f.read(512))

L = ' >>/root/sha.log 2>&1'
steps = [
    ': >/root/empty' + L,
    '{ echo PLAIN; sha256sum /root/empty /etc/group /bin/msh.real; }' + L,
    '{ echo QUIET; sha256sum /etc/group 2>/root/sha.err >/dev/null; '
    'cat /root/sha.err; echo QE=$?; }' + L,
    '{ echo TRACE; export WOZIX_OFFLOAD_TRACE=1; sha256sum /root/empty '
    '/etc/group /bin/msh.real; }' + L,
    '{ echo NOOFF; export WOZIX_NO_OFFLOAD=1; sha256sum /etc/group; '
    'unset WOZIX_NO_OFFLOAD WOZIX_OFFLOAD_TRACE; }' + L,
]
saved = os.path.join(W, 'sha-after.hdv')
args = [SIM, boot, SPROM, card, '--mockingboard', '--settle', '12000000',
        '--max', '6000000000', '--save', saved]
wait = 'a2e0$'  # A2-1814 PS1
for i, c in enumerate(steps, 1):
    args += ['--on', wait, c + '; echo E""ND%d\\r' % i]
    wait = 'END%d' % i
args += ['--until', wait]
subprocess.run(args, capture_output=True, timeout=1800)
A2M = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))),
                   'build', 'tools', 'a2minix')


def guest(path):
    return subprocess.run([A2M, 'cat', saved, path], capture_output=True).stdout


text = bytes(b & 0x7F for b in guest('/root/sha.log')).decode(
    'ascii', 'replace').replace('\r', '\n')
want = {p: hashlib.sha256(guest(p)).hexdigest()
        for p in ('/root/empty', '/etc/group', '/bin/msh.real')}
sizes = {p: len(guest(p)) for p in want}

checks = fails = 0


def check(ok, what):
    global checks, fails
    checks += 1
    print(('  ok   ' if ok else '  FAIL ') + what)
    if not ok:
        fails += 1


def section(name):
    m = re.search(r'(?ms)^%s\n(.*?)(?=^[A-Z]{4,5}\n|\Z)' % name, text)
    return m.group(1) if m else ''


check(sizes['/root/empty'] == 0 and 0 < sizes['/etc/group'] <= 2045 and
      sizes['/bin/msh.real'] > 40 * 1024,
      'inputs: 0 B, %d B (one HASH frame), %d B (over it)' %
      (sizes['/etc/group'], sizes['/bin/msh.real']))
for sec in ('PLAIN', 'TRACE'):
    body = section(sec)
    for p, h in want.items():
        check(re.search(r'(?m)^%s  %s\s*$' % (h, re.escape(p)), body) is not None,
              '%s: %s digest equals hashlib' % (sec.lower(), p))
tr = section('TRACE')
check('sha256sum: /root/empty: backend=sw reason=no_card' in tr,
      'trace: empty file -> backend=sw reason=no_card (sim has no CoGS)')
check('sha256sum: /etc/group: backend=sw reason=no_card' in tr,
      'trace: small file -> backend=sw reason=no_card')
check('sha256sum: /bin/msh.real: backend=sw reason=too_large' in tr,
      'trace: 46 KiB msh.real -> backend=sw reason=too_large')
no = section('NOOFF')
check('sha256sum: /etc/group: backend=sw reason=offload_disabled' in no and
      re.search(r'(?m)^%s  /etc/group' % want['/etc/group'], no) is not None,
      'WOZIX_NO_OFFLOAD=1 -> reason=offload_disabled, digest unchanged')
q = section('QUIET')
check('backend=' not in q and 'QE=0' in q,
      'no WOZIX_OFFLOAD_TRACE: nothing on stderr')
check('backend=' not in section('PLAIN'), 'plain run prints no trace')
if fails:
    print('\n'.join('    | ' + l for l in text.split('\n')[-40:]))
print('check-sha256-trace-sim: %d checks, %d failed' % (checks, fails))
sys.exit(1 if fails else 0)
