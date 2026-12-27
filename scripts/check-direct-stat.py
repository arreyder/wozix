#!/usr/bin/env python3
"""A2-3860: native PD_STAT (0xDE) executed by the real direct kernel
bank-1 broker, Bank-59 Minix VFS and Bank-58 tmpfs.

The guest probe (os/maux/direct/test/statprobe.c) creates files through the
SDK, checks stat/fstat/access on open, unlinked, synthetic (/ and /dev/null)
and permission-constrained files (as uid 1000/100, 1001/100 and 1002/200),
and compares the 22-byte LE replies and SDK struct stat fields.  This script
checks the raw replies against a2minix's view of the saved plain volume,
against fixed tmpfs metadata, and requires the child access() summaries.

usage: check-direct-stat.py SIM CARDROM WORKDIR IMAGE ROOT [--tmpfs]
"""
import os
import re
import shutil
import subprocess
import sys

SIM, ROM, W, IMAGE, ROOT = sys.argv[1:6]
TMPFS = sys.argv[6:] == ["--tmpfs"]
A2M = os.path.join(ROOT, 'build/tools/a2minix')
W = os.path.join(W, 'stat-tmpfs' if TMPFS else 'stat-plain')
checks, fails = 0, []


def check(ok, what, detail=''):
    global checks
    checks += 1
    if not ok:
        fails.append(what)
        print('  BAD %s %s' % (what, detail))


def a2m(*args):
    return subprocess.run([A2M, *args], capture_output=True, check=True).stdout


def text_of(name):
    raw = a2m('cat', saved, '/root/' + name)
    return bytes(c & 0x7f for c in raw).decode('ascii').replace('\r', '\n')


os.makedirs(W, exist_ok=True)
probe = os.path.join(W, 'bin')
os.makedirs(probe, exist_ok=True)
subprocess.run([os.path.join(ROOT, 'sdk/maux/bin/mos-maux-clang'), '-Oz', '-Wall',
                '-Werror', '-o', os.path.join(probe, 'statprobe'),
                os.path.join(ROOT, 'os/maux/direct/test/statprobe.c')], check=True)
disk, saved = os.path.join(W, 'disk.hdv'), os.path.join(W, 'saved.hdv')
shutil.copy(IMAGE, disk)
a2m('populate', disk, probe, '--dest', '/root', '--mode', '755',
    '--exec-aux', '0x800')
boot = os.path.join(W, 'boot.bin')
with open(disk, 'rb') as f, open(boot, 'wb') as g:
    g.write(f.read(512))
args = ['--on', '$', '/root/statprobe /tmp >/root/sp.out; echo E""ND1\\r',
        '--on', 'END1', 'shutdown\\r']
r = subprocess.run([SIM, boot, ROM, disk, '--mockingboard', '--settle', '6000000',
                    '--max', '1500000000', '--save', saved, *args,
                    '--until', 'System halted'],
                   capture_output=True, timeout=1200)
with open(os.path.join(W, 'sim.out'), 'wb') as f:
    f.write(r.stdout)
if r.returncode:
    raise SystemExit('sim failed: ' + r.stderr.decode('latin-1')[-500:])

parent = text_of('sp.out')
plines = [l for l in parent.split('\n') if l]
check(not [l for l in plines if l.startswith('FAIL')],
      'parent reports no FAIL lines', [l for l in plines if l.startswith('FAIL')])
m = re.search(r'(?m)^statprobe: (\d+) checks, 0 failed$', parent)
check(m and int(m[1]) >= 50, 'parent summary 0 failed', plines[-3:])
ok = set(l[3:] for l in plines if l.startswith('ok '))
for name in (
    'started as root', 'setup files', 'stat spf path', 'stat base path',
    'stat spx path', 'stat missing ENOENT', 'stat through file ENOENT/ENOTDIR',
    'stat bad out EINVAL', 'stat bad kind EINVAL', 'stat synthetic root dir',
    'stat synthetic bad out EINVAL', 'stat synthetic chr dev',
    'stat fd spf matches path', 'stat fd bad out EINVAL',
    'stat closed fd EBADF', 'stat bad fd EBADF', 'stat bad high fd EBADF',
    'stat dir fd mode', 'stat spu before unlink', 'stat spu fd before unlink',
    'unlink spu', 'stat spu gone ENOENT', 'access spu gone ENOENT',
    'stat spu closed fd EBADF', 'sdk stat spf',
    'sdk stat synthetic root dir',
    'sdk stat synthetic chr dev', 'sdk fstat spf', 'sdk fstat stdio fd',
    'sdk fstat closed EBADF',
    'sdk root access RW', 'sdk root access X EACCES',
    'sdk root access missing ENOENT', 'root: spf X EACCES',
    'root: spx X_OK', 'root: bad mask EINVAL', 'root: bad high mask EINVAL',
    'root: synthetic dir X_OK', 'root: synthetic chr X EACCES'):
    check(name in ok, 'parent ok: ' + name)
check(plines.count('ok spawn child') == 3 and plines.count('ok child passed') == 3,
      'three credential children ran and passed',
      (plines.count('ok spawn child'), plines.count('ok child passed')))

# Child access() logs are written to /root/sp<uid>.out before dropping ids.
child_expect = {
    1000: ['owner: spf F_OK', 'owner: spf R_OK', 'owner: spf W_OK',
           'owner: spf RW_OK', 'owner: spf X EACCES', 'owner: spx X_OK',
           'owner: spx R EACCES', 'owner: spo R_OK', 'owner: missing ENOENT',
           'owner: bad mask EINVAL', 'owner: sdk access RW',
           'owner: sdk access X EACCES'],
    1001: ['group: spf R_OK', 'group: spf W EACCES', 'group: spf X EACCES',
           'group: spx X_OK', 'group: spx R EACCES', 'group: spo R EACCES',
           'group: missing ENOENT', 'group: sdk access R',
           'group: sdk access W EACCES'],
    1002: ['other: spf R EACCES', 'other: spf W EACCES', 'other: spo R_OK',
           'other: spo W EACCES', 'other: spx X_OK', 'other: spx R EACCES',
           'other: missing ENOENT', 'other: sdk access R EACCES',
           'other: sdk access spo R'],
}
for uid, names in child_expect.items():
    t = text_of('sp%d.out' % uid)
    clines = [l for l in t.split('\n') if l]
    check(not [l for l in clines if l.startswith('FAIL')],
          'child %d no FAIL' % uid, [l for l in clines if l.startswith('FAIL')])
    cm = re.search(r'(?m)^statprobe as %d: (\d+) checks, 0 failed$' % uid, t)
    check(cm and int(cm[1]) >= len(names), 'child %d summary 0 failed' % uid,
          clines[-2:])
    cok = set(l[3:] for l in clines if l.startswith('ok '))
    check(all(n in cok for n in names), 'child %d expected access checks' % uid,
          [n for n in names if n not in cok])


def statrec(tag):
    m = re.search(r'(?m)^S %s((?: \d+){9})$' % re.escape(tag), parent)
    check(m is not None, 'raw S line ' + tag)
    return tuple(int(x) for x in m[1].split()) if m else None


def host(path):
    s = a2m('stat', saved, path).decode()
    f = dict(re.findall(r'(\w+): +(\S+)', s))
    mode = int(f['mode'], 8) | (0o040000 if f['type'].startswith('dir') else 0o100000)
    return (int(f['inode']), mode, int(f['uid']), int(f['gid']), int(f['links']),
            int(f['size']), int(f['mtime']))


spf = statrec('spf')
spf_fd = statrec('spf-fd')
spo = statrec('spo')
base = statrec('base')
root = statrec('root')
devnull = statrec('devnull')
if TMPFS:
    check(spf == (3, 33184, 1000, 100, 1, 7, 1, 0, 128),
          'tmpfs spf metadata', spf)
    check(spf_fd == spf, 'tmpfs fd reply matches path', (spf_fd, spf))
    check(spo == (5, 33156, 1000, 100, 1, 7, 1, 0, 128),
          'tmpfs spo metadata', spo)
    check(base == (1, 0o41777, 0, 0, 2, 0, 1, 0, 128),
          'tmpfs /tmp root metadata', base)
else:
    for tag, got, path in (('spf', spf, '/tmp/spf'), ('spo', spo, '/tmp/spo'),
                           ('base', base, '/tmp')):
        ino, mode, uid, gid, links, size, mtime = host(path)
        want = (ino, mode, uid, gid, links, size, (size + 511) // 512 or 1,
                mtime, 0)
        check(got == want, 'minix %s matches a2minix' % tag, (got, want))
    check(spf_fd == spf, 'minix fd reply matches path', (spf_fd, spf))
check(root == (0, 16895, 0, 0, 2, 0, 1, 0, 0), 'synthetic / metadata', root)
check(devnull == (0, 8630, 0, 0, 1, 0, 1, 0, 0),
      'synthetic /dev/null metadata', devnull)
print('check-direct-stat%s: %s (%d checks, %d failed)'
      % (' --tmpfs' if TMPFS else '', 'FAIL' if fails else 'PASS', checks, len(fails)))
sys.exit(1 if fails else 0)
