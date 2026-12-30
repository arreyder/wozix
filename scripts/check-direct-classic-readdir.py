#!/usr/bin/env python3
"""A2-3837 ABI-02: classic READDIR guest contract on the direct kernel.

Stages the patched native maux ls (which links src/liba/readdir.s's classic
READDIR door) onto a direct-boot Minix image and lists a dated fixture.  A
first classic READDIR must latch the legacy walk and preserve the entry's
nonzero RD_MDATE/RD_MTIME words; the $DC path zeroes them and prints "-".

usage: check-direct-classic-readdir.py SIM CARDROM WORKDIR IMAGE ROOT
"""
import datetime
import os
import re
import shutil
import subprocess
import sys

SIM, ROM, W, IMAGE, ROOT = sys.argv[1:6]
A2M = os.path.join(ROOT, 'build/tools/a2minix')
W = os.path.join(W, 'classic-readdir')
checks, fails = 0, []


def check(ok, what, detail=''):
    global checks
    checks += 1
    if not ok:
        fails.append(what)
        print('  BAD %s %s' % (what, detail))


def a2m(*args):
    return subprocess.run([A2M, *args], capture_output=True, check=True).stdout


ls_bin = os.path.join(ROOT, 'third_party/src/maux-patched/build/ls.bin')
if not os.path.isfile(ls_bin):
    raise SystemExit('check-direct-classic-readdir: missing patched %s '
                     '(run os/maux/build.sh patched)' % ls_bin)
os.makedirs(W, exist_ok=True)
probe = os.path.join(W, 'probe')
os.makedirs(probe, exist_ok=True)
shutil.copyfile(ls_bin, os.path.join(probe, 'classic-ls'))
os.chmod(os.path.join(probe, 'classic-ls'), 0o755)

disk, saved = os.path.join(W, 'disk.hdv'), os.path.join(W, 'saved.hdv')
shutil.copy(IMAGE, disk)
a2m('populate', disk, probe, '--dest', '/root', '--mode', '755',
    '--exec-aux', '0x800')
FIXTURES = (('dated.txt', 1700000000), ('later.txt', 1600000000))
for name, epoch in FIXTURES:
    src = os.path.join(W, name)
    with open(src, 'w') as f:
        f.write('fixture\n')
    # populate a one-file tree so each entry gets its own fixed mtime
    one = os.path.join(W, 'one')
    os.makedirs(one, exist_ok=True)
    os.replace(src, os.path.join(one, name))
    a2m('populate', disk, one, '--dest', '/root/classic', '--mode', '0644',
        '--mtime', str(epoch))
    os.remove(os.path.join(one, name))
    os.rmdir(one)

cmds = ['/root/classic-ls -l /root/classic > /root/classic-ls.out; '
        'echo C""LASSIC_RC=$?', 'shutdown']
args, wait = [], '$'
for i, c in enumerate(cmds[:-1], 1):
    args += ['--on', wait, c + '; echo C""MD%d\\r' % i]
    wait = 'CMD%d' % i
args += ['--on', wait, cmds[-1] + '\\r']
wait = 'System halted'
boot = os.path.join(W, 'boot.bin')
with open(disk, 'rb') as f, open(boot, 'wb') as g:
    g.write(f.read(512))
r = subprocess.run([SIM, boot, ROM, disk, '--mockingboard', '--settle',
                    '6000000', '--max', '1500000000', '--save', saved,
                    *args, '--until', wait], capture_output=True, timeout=600)
out = r.stdout.decode('latin-1')
with open(os.path.join(W, 'sim.out'), 'w') as f:
    f.write(out)
if r.returncode:
    raise SystemExit('sim failed: ' + r.stderr.decode('latin-1')[-500:])

check('CLASSIC_RC=0' in out, 'classic ls exited 0', out[-500:])
raw = a2m('cat', saved, '/root/classic-ls.out')
text = bytes(c & 0x7f for c in raw).decode('ascii').replace('\r', '\n')
lines = [l for l in text.split('\n') if l.strip()]
for name, epoch in FIXTURES:
    want = datetime.datetime.fromtimestamp(
        epoch, datetime.timezone.utc).strftime('%Y-%m-%d %H:%M')
    hit = [l for l in lines
           if l.endswith(' ' + name) and want in l]
    check(bool(hit), '%s keeps nonzero RD_MDATE/RD_MTIME (%s)' % (name, want),
          lines)
    check(not any(l.endswith(' ' + name) and re.search(
        r' {2,}-{1,} +[^ ]+$', l) for l in lines),
        '%s is not on the zero-date $DC path' % name, lines)
print('check-direct-classic-readdir: %s (%d checks, %d failed)'
      % ('FAIL' if fails else 'PASS', checks, len(fails)))
sys.exit(1 if fails else 0)
