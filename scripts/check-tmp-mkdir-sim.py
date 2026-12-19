#!/usr/bin/env python3
"""A2-1820: directories under the tmpfs /tmp (mode 1777), booted in sim.c.

A2-1784 found `mkdir /tmp/x` and `mktemp -d` failing on the workstation card:
/tmp is the flat Bank-58 tmpfs, whose CREATE refused directories (the 1777
sticky mode was a coincidence -- a 1777 directory on the Minix volume always
worked).  A2-1820 gives the tmpfs one level of directories.  This boots the
card and checks, from the guest:

  mkdir /tmp/x rc 0; a file inside it round-trips; `ls /tmp/x` lists it;
  rmdir of the non-empty directory is refused; rm + rmdir then succeed;
  a nested mkdir /tmp/x/y is refused; mktemp -d (default TMPDIR) rc 0 and
  prints a /tmp path; /tmp is still world-writable (1777); cd into the
  mktemp -d directory works with relative paths and `cd ..` (SET_PREFIX).

usage: check-tmp-mkdir-sim.py SIM SPROM WORKDIR CARD
"""
import os
import re
import shutil
import subprocess
import sys

SIM, SPROM, W, CARD = sys.argv[1:5]
os.makedirs(W, exist_ok=True)
card = os.path.join(W, 'tmpdir.hdv')
shutil.copyfile(CARD, card)
boot = os.path.join(W, 'tmpdir.boot')
with open(card, 'rb') as f, open(boot, 'wb') as g:
    g.write(f.read(512))

# Every step appends to /root/tmpdir.log on the Minix volume (read back from
# the saved image), so nothing depends on what is still on the 24-row screen.
L = ' >>/root/tmpdir.log 2>&1'
steps = [
    '{ mkdir /tmp/x; echo MK=$?; echo hi >/tmp/x/f; cat /tmp/x/f; ls /tmp/x; }' + L,
    '{ rmdir /tmp/x; echo R1=$?; mkdir /tmp/x/y; echo NS=$?; }' + L,
    '{ rm /tmp/x/f; rmdir /tmp/x; echo R2=$?; mktemp -d; echo MD=$?; }' + L,
    'ls -ld /tmp' + L,
    '{ d=$(mktemp -d); cd $d; echo yo >rel; cat rel; pwd; cd ..; pwd; }' + L,
    '{ cd /; rm $d/rel; rmdir $d; echo R3=$?; }' + L,
]
saved = os.path.join(W, 'tmpdir-after.hdv')
args = [SIM, boot, SPROM, card, '--mockingboard', '--settle', '12000000',
        '--max', '1500000000', '--save', saved]
wait = 'a2e0$'  # A2-1814 PS1
for i, c in enumerate(steps, 1):
    args += ['--on', wait, c + '; echo E""ND%d\\r' % i]
    wait = 'END%d' % i
args += ['--until', wait]
out = subprocess.run(args, capture_output=True, timeout=900).stdout.decode('latin-1')
screen = [l.rstrip() for l in re.findall(r'(?m)^SCREEN +\d+\|(.*)$', out)]
A2M = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))),
                   'build', 'tools', 'a2minix')
raw = subprocess.run([A2M, 'cat', saved, '/root/tmpdir.log'], capture_output=True).stdout
text = bytes(b & 0x7F for b in raw).decode('ascii', 'replace').replace('\r', '\n')
screen = [l.rstrip() for l in text.split('\n')]

checks = fails = 0


def check(ok, what):
    global checks, fails
    checks += 1
    if not ok:
        fails += 1
        print('  FAIL ' + what)
    else:
        print('  ok   ' + what)


check('MK=0' in text, 'mkdir /tmp/x rc 0')
check(any(l.strip() == 'hi' for l in screen), 'a file inside /tmp/x round-trips')
check(any(l.strip() == 'f' for l in screen), 'ls /tmp/x lists the file')
check('R1=1' in text, 'rmdir of the non-empty /tmp/x is refused')
check('NS=1' in text, 'a nested mkdir /tmp/x/y is refused (one level)')
check('R2=0' in text, 'rm + rmdir /tmp/x then succeed')
check('MD=0' in text and re.search(r'(?m)^/tmp/tmp\.\S{6}\s*$', text) is not None,
      'mktemp -d (default TMPDIR) rc 0 and prints a /tmp path')
# The tmpfs root is 01777 inside the backend (may_remove enforces the sticky
# rule), but the ProDOS-shaped GET_FILE_INFO has no sticky bit, so stat
# shows rwxrwxrwx -- pre-existing, display only.
check(re.search(r'(?m)^drwxrwxrw[xt]\b', text) is not None,
      '/tmp is still a world-writable directory (1777; sticky not displayable)')
check(any(l.strip() == 'yo' for l in screen), 'cd into a mktemp -d dir; a relative file round-trips')
check(re.search(r'(?m)^/tmp/tmp\.\S{6}/?\s*$', text) is not None and
      any(l.strip() in ('/tmp', '/tmp/') for l in screen),
      'pwd inside it is the /tmp/tmp.XXXXXX path; cd .. normalises back to /tmp')
check('R3=0' in text, 'the relative file landed inside it (rm + rmdir rc 0)')
if fails:
    print('\n'.join('    | ' + l for l in screen[-30:]))
print('check-tmp-mkdir-sim: %d checks, %d failed' % (checks, fails))
sys.exit(1 if fails else 0)
