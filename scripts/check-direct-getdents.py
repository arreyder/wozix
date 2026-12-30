#!/usr/bin/env python3
"""A2-3756: PD_GETDENTS (0xDC) executed by the real Bank-59 and Bank-58 code.

No syscall reaches $DC yet, so sim.c --getdents rewrites the kernel's READ of
0x130|flags bytes into it.  The guest (os/maux/direct/test/gdprobe.c) prints
every record; this compares exact name sets and metadata with what a2minix
reads from the saved volume, and with the known contents of a tmpfs directory.

usage: check-direct-getdents.py SIM CARDROM WORKDIR IMAGE ROOT [--tmpfs]
"""
import os
import re
import shutil
import subprocess
import sys

SIM, ROM, W, IMAGE, ROOT = sys.argv[1:6]
TMPFS = sys.argv[6:] == ["--tmpfs"]
A2M = os.path.join(ROOT, 'build/tools/a2minix')
W = os.path.join(W, 'getdents-tmpfs' if TMPFS else 'getdents-plain')
checks, fails = 0, []


def check(ok, what, detail=''):
    global checks
    checks += 1
    if not ok:
        fails.append(what)
        print('  BAD %s %s' % (what, detail))


def a2m(*args):
    return subprocess.run([A2M, *args], capture_output=True, check=True).stdout


os.makedirs(W, exist_ok=True)
probe = os.path.join(W, 'bin')
os.makedirs(probe, exist_ok=True)
subprocess.run([os.path.join(ROOT, 'sdk/maux/bin/mos-maux-clang'), '-Oz', '-Wall',
                '-Werror', '-o', os.path.join(probe, 'gdprobe'),
                os.path.join(ROOT, 'os/maux/direct/test/gdprobe.c')], check=True)
subprocess.run([os.path.join(ROOT, 'sdk/maux/bin/mos-maux-clang'), '-Oz', '-Wall',
                '-Werror', '-o', os.path.join(probe, 'gdlenprobe'),
                os.path.join(ROOT, 'os/maux/direct/test/gdlenprobe.c')], check=True)
disk, saved = os.path.join(W, 'disk.hdv'), os.path.join(W, 'saved.hdv')
shutil.copy(IMAGE, disk)
a2m('populate', disk, probe, '--dest', '/root', '--mode', '755',
    '--exec-aux', '0x800')

runs = [('e2', '/etc', 2), ('e3', '/etc', 3), ('b0', '/bin', 0), ('b1', '/bin', 1)]
cmds = []
FILES = ['f%x' % i for i in range(14)]
if TMPFS:
    cmds.append('mkdir /tmp/gd; for i in 0 1 2 3 4 5 6 7 8 9 a b c d; '
                'do echo abc >/tmp/gd/f$i; done')
    runs += [('t2', '/tmp/gd', 2), ('t3', '/tmp/gd', 3), ('t0', '/tmp/gd', 0)]
cmds += ['/root/gdprobe %s %d >/root/%s.out' % (d, f, n) for n, d, f in runs]
if TMPFS:
    # unlink an entry the first call already returned: nothing may be skipped
    cmds.append('/root/gdprobe /tmp/gd 2 /tmp/gd/f0 >/root/tu.out')
    runs.append(('tu', '/tmp/gd', 2))
cmds.append('/root/gdlenprobe /bin >/root/len.out')
cmds.append('shutdown')

args, wait = [], '$'
for i, c in enumerate(cmds[:-1], 1):
    args += ['--on', wait, c + '; echo E""ND%d\\r' % i]
    wait = 'END%d' % i
args += ['--on', wait, cmds[-1] + '\\r']
wait = 'System halted'
boot = os.path.join(W, 'boot.bin')
with open(disk, 'rb') as f, open(boot, 'wb') as g:
    g.write(f.read(512))
r = subprocess.run([SIM, boot, ROM, disk, '--mockingboard', '--settle', '6000000',
                    '--max', '1500000000', '--getdents', '--save', saved,
                    *args, '--until', wait], capture_output=True, timeout=1200)
out = r.stdout.decode('latin-1')
with open(os.path.join(W, 'sim.out'), 'w') as f:
    f.write(out)
if r.returncode:
    raise SystemExit('sim failed: ' + r.stderr.decode('latin-1')[-500:])
calls = re.findall(r'(?m)^GD flags=(\d) done=(\d+) ref=(\w\w) a=(\w\w) c=(\d)$', out)


def listing(name):
    raw = a2m('cat', saved, '/root/%s.out' % name)      # high-bit ASCII on disk
    text = bytes(c & 0x7f for c in raw).decode('ascii').replace('\r', '\n')
    lines = [l for l in text.split('\n') if l]
    recs = [l.split(' ') for l in lines if l.startswith('R ')]
    end = re.search(r'(?m)^END rc=(-?\d+) calls=(\d+)$', text)
    leg = re.search(r'(?m)^LEGACY blocks=(\d+) same=(\d)$', text)
    check(end and end[1] == '0', name + ': ends in EOF, not an error', lines[-3:])
    check(leg and int(leg[1]) >= 1 and leg[2] == '1',
          name + ': interleaved legacy READ on another fd is undisturbed', leg and leg[0])
    check('UNLINK FAILED' not in text, name + ': unlink')
    return {rec[-1]: rec[1:-1] for rec in recs}, len(recs), int(end[2]) if end else 0


def stat(path):
    s = a2m('stat', saved, path).decode()
    f = dict(re.findall(r'(\w+): +(\S+)', s))
    mode = int(f['mode'], 8) | (0o040000 if f['type'].startswith('dir') else 0o100000)
    return (int(f['inode']), mode, int(f['uid']), int(f['gid']), int(f['links']),
            int(f['size']), int(f['mtime']))


def minix_expected(path, flags):
    names = [n for n in a2m('ls', saved, path).decode().split('\n') if n]
    want = {}
    for n in names:
        ino, mode, uid, gid, links, size, mtime = stat(path + '/' + n)
        if flags < 2:
            want[n] = [str(ino), '0' if flags else '4' if mode & 0o040000 else '8']
        elif flags == 3:
            want[n] = [str(ino)] + ['0'] * 7
        else:
            want[n] = [str(ino), '%o' % mode] + [str(v) for v in (
                uid, gid, links, size, (size + 511) // 512 or 1, mtime)]
    return want


for name, path, flags in runs:
    got, count, ncalls = listing(name)
    check(count == len(got), name + ': no entry returned twice', (count, len(got)))
    if path.startswith('/tmp'):
        want = FILES            # tu: f0 was returned before its unlink
        check(sorted(got) == sorted(want), name + ': exact names', sorted(got))
        for n, rec in got.items():
            if flags == 0:
                check(rec[1] == '8', name + ': d_type ' + n, rec)
            elif flags == 3:
                check(rec[1:] == ['0'] * 7, name + ': NO_TYPE clears ' + n, rec)
            else:
                check(rec[1:] == ['100644', '0', '0', '1', '4', '1', '0'],
                      name + ': metadata ' + n, rec)
    else:
        want = minix_expected(path, flags)
        check(got == want, '%s: exact names and metadata of %s' % (name, path),
              sorted(set(got) ^ set(want)) or
              [(n, got[n], want[n]) for n in want if got[n] != want[n]][:4])
    if path == '/bin' or (path != '/etc' and flags >= 2):
        check(ncalls > 1, name + ': resumed over more than one call', ncalls)

flagset = {int(c[0]) for c in calls}
check(flagset == {0, 1, 2, 3}, 'all flag combinations reached $DC', flagset)
check(calls and all(c[3] == '00' and c[4] == '0' for c in calls),
      'every $DC call succeeded', [c for c in calls if c[4] != '0'][:3])
# A2-3837 KERN-01: kernel PRC_GETDENTS length cap via real MLI $DC calls
raw = a2m('cat', saved, '/root/len.out')
ltext = bytes(c & 0x7f for c in raw).decode('ascii').replace('\r', '\n')
len256 = re.search(r'(?m)^LEN256 err=(\d+) trans=(\d+) canary=(\d)$', ltext)
len0 = re.search(r'(?m)^LEN0 err=(\d+) trans=(\d+) canary=(\d)$', ltext)
len0full = re.search(r'(?m)^LEN0FULL err=\d+ trans=\d+ aa=(\d)$', ltext)
len512 = re.search(r'(?m)^LEN512 err=(\d+) trans=(\d+) canary=(\d)$', ltext)
check(len256 and len256[1] == '0' and 0 < int(len256[2]) <= 256 and
      len256[3] == '1',
      'kernel $DC len=256 succeeds, transfers 1..256', ltext.splitlines()[:2])
check(len0 and len0full and len0full[1] == '1' and
      (int(len0[2]) == 0 or int(len0[1]) != 0),
      'kernel $DC len=0 transfers nothing, writes nothing (E_PARAM ok)',
      ltext.splitlines()[2:4])
check(len512 and len512[1] == '0' and 256 < int(len512[2]) <= 512 and
      len512[3] == '1',
      'kernel $DC len=512 succeeds, transfers 257..512',
      ltext.splitlines()[4:6])
print('check-direct-getdents%s: %s (%d checks, %d $DC calls, %d failed)'
      % (' --tmpfs' if TMPFS else '', 'FAIL' if fails else 'PASS', checks,
         len(calls), len(fails)))
sys.exit(1 if fails else 0)
