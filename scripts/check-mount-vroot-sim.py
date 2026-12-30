#!/usr/bin/env python3
"""A2-3139: SYS_VROOT mount/umount and directory routing, booted in sim.c.

The direct workstation card is booted with a second Minix v2 SmartPort
volume in unit 2.  The guest log (written on the card and read back with
a2minix) proves, from real guest bytes:

  * `/` lists the real Minix root (home, root, var ...), not the stale
    synthetic root table (bin, usr, etc, tmp, dev, mnt);
  * `/mnt` is an ordinary empty directory before a mount -- the SDK no
    longer falls back to the synthetic volume table when SYS_VROOT op 5
    succeeds with 0 for an ordinary path, while `/dev` still lists the
    synthetic fixed device names;
  * `mount /dev/s7d2 /mnt` returns 0 and the op 6 table row appears;
    the path was copied into Main for Bank 59 instead of forwarding the
    user-bank pointer;
  * `ls`, `cat` and a write under /mnt reach unit 2 (path_enter calls
    mnt_use with the slot, not the prefix length);
  * `umount /dev/s7d2`, `umount /mnt`, the duplicate-mount EBUSY refusal,
    the root-umount guard and a second mount at /home all behave;
  * `mount -a` mounts an /etc/fstab row and skips noauto;
  * the guest write survives umount and a remount in the saved unit-2
    image;
  * over-long op 1/op 2 paths (length byte 65) are refused as ERR_INVAL
    by PCPY_MLI_RAW before K_NOSWITCH/MLI, and a valid mount/umount still
    works afterwards with the kernel stack above its floor (the failing
    path-copy branch's :perr4 return is stack-balanced).

usage: check-mount-vroot-sim.py SIM SPROM WORKDIR CARD
"""
import os
import re
import shutil
import subprocess
import sys

SIM, SPROM, W, CARD = sys.argv[1:5]
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
A2M = os.path.join(ROOT, 'build', 'tools', 'a2minix')
STACK_FLOOR = 0x80
os.makedirs(W, exist_ok=True)

card = os.path.join(W, 'mountvroot.hdv')
shutil.copyfile(CARD, card)
unit2 = os.path.join(W, 'unit2.minix')
if os.path.exists(unit2):
    os.remove(unit2)


def host(*args):
    r = subprocess.run(args, capture_output=True, text=True)
    if r.returncode:
        raise SystemExit('host command failed: %s\n%s%s' %
                         (' '.join(args), r.stdout, r.stderr))
    return r


host(A2M, 'mkfs', '-2', '-n', '30', '-i', '256', '-z', '4096', unit2)
b_txt = os.path.join(W, 'b.txt')
n_txt = os.path.join(W, 'n.txt')
fstab = os.path.join(W, 'fstab')
with open(b_txt, 'w') as f:
    f.write('second volume\n')
with open(n_txt, 'w') as f:
    f.write('nested file\n')
with open(fstab, 'w') as f:
    f.write('/dev/s7d2 /mnt minix2 rw\n'
            '/dev/s7d2 /home minix2 rw,noauto\n')
host(A2M, 'put', unit2, b_txt, '/b.txt', '--mode', '0644')
host(A2M, 'mkdir', unit2, '/sub', '--mode', '0755')
host(A2M, 'put', unit2, n_txt, '/sub/n.txt', '--mode', '0644')
host(A2M, 'put', card, fstab, '/root/fstab.test', '--mode', '0644')

# A2-3139 KERN-01: supplemental guest probe for the failing PCPY_MLI_RAW
# branch (SYS_VROOT op 1/2 with a 65-byte path).  It is built against the
# worktree SDK and staged only into this disposable card copy; all shipped
# /, /mnt, mount and umount checks still run the card's own binaries.
badpath_src = os.path.join(ROOT, 'os', 'maux', 'direct', 'test',
                           'vroot_badpath.c')
badpath_bin = os.path.join(W, 'vroot_badpath')
subprocess.run([os.path.join(ROOT, 'sdk', 'maux', 'bin',
                             'mos-maux-clang'), '-Os', '-o', badpath_bin,
                badpath_src], check=True)
host(A2M, 'put', card, badpath_bin, '/bin/vrootbad', '--mode', '0755',
     '--gid', '2048')

boot = os.path.join(W, 'mountvroot.boot')
with open(card, 'rb') as f, open(boot, 'wb') as g:
    g.write(f.read(512))

L = ' >>/root/mv.log 2>&1'
steps = [
    '{ echo S1; ls /; echo RC=$?; }' + L,
    '{ echo S2; ls -a /mnt; echo RC=$?; mount; ls /dev; echo D=$?; }' + L,
    '{ echo S3; mount /dev/s7d2 /mnt; echo M=$?; mount; ls /mnt; '
    'cat /mnt/b.txt; cat /mnt/sub/n.txt; }' + L,
    '{ echo S4; echo guest-wrote >/mnt/new.txt; echo W=$?; '
    'cat /mnt/new.txt; }' + L,
    '{ echo S5; mount /dev/s7d2 /home; echo B=$?; umount /dev/s7d2; '
    'echo U=$?; mount; }' + L,
    '{ echo S6; cp /root/fstab.test /etc/fstab; echo F=$?; }' + L,
    '{ echo S7; mount -a; echo A=$?; mount; cat /mnt/b.txt; }' + L,
    '{ echo S8; umount /mnt; echo U=$?; umount /mnt; echo U2=$?; '
    'umount /; echo UR=$?; mount; }' + L,
    '{ echo S9; mount -t minix2 /dev/s7d2 /home; echo H=$?; '
    'cat /home/sub/n.txt; mount; umount /home; echo HU=$?; }' + L,
    '{ echo S10; mount /dev/s7d2 /mnt; echo M9=$?; '
    'cat /mnt/new.txt; umount /mnt; echo U9=$?; }' + L,
    '{ echo S11; mount /dev/s7d2 /var; echo V=$?; '
    'mount /dev/s7d2 /mnt/x; echo X=$?; mount; }' + L,
    '{ echo S12; vrootbad; echo O=$?; mount /dev/s7d2 /mnt; echo M=$?; '
    'umount /mnt; echo U=$?; mount; }' + L,
]
saved = os.path.join(W, 'mountvroot-after.hdv')
saved_unit2 = os.path.join(W, 'unit2-after.minix')
args = [SIM, boot, SPROM, card, '--mockingboard', '--settle', '12000000',
        '--max', '1500000000', '--unit2-rw', unit2, '--save', saved,
        '--save-unit2', saved_unit2]
wait = 'a2e0$'
for i, c in enumerate(steps, 1):
    args += ['--on', wait, c + '; echo E""ND%d\\r' % i]
    wait = 'END%d' % i
args += ['--until', wait]
r = subprocess.run(args, capture_output=True, timeout=900)
out = r.stdout.decode('latin-1')
if r.returncode:
    raise SystemExit('sim failed: ' + r.stderr.decode('latin-1')[-500:])
m = re.search(r'(?m)^STATE .*$', out)
st = dict(re.findall(r'(\w+)=(\S+)', m[0])) if m else {}
raw = subprocess.run([A2M, 'cat', saved, '/root/mv.log'],
                     capture_output=True).stdout
text = bytes(b & 0x7F for b in raw).decode('ascii', 'replace').replace('\r', '\n')
lines = [line.rstrip() for line in text.split('\n')]

checks = fails = 0


def check(ok, what):
    global checks, fails
    checks += 1
    if not ok:
        fails += 1
        print('  FAIL ' + what)
    else:
        print('  ok   ' + what)


def section(n):
    try:
        a = lines.index('S%d' % n)
    except ValueError:
        return []
    b = len(lines)
    for k in range(a + 1, len(lines)):
        if re.fullmatch(r'S\d+', lines[k]):
            b = k
            break
    return lines[a + 1:b]


def has(n, want):
    return want in section(n)


check('minsp' in st and int(st['minsp'], 16) >= STACK_FLOOR and
      st.get('rebooted') == '0',
      'kernel stack stayed above $0180 (lowest $01%s)' % st.get('minsp', '??'))

s1 = section(1)
check('bin' in s1 and 'home' in s1 and 'root' in s1 and 'var' in s1,
      '/ lists the real Minix root (home/root/var, not the synthetic root table)')
check(has(1, 'RC=0'), 'ls / exit 0')

s2 = section(2)
check(not any(l.strip() == 'ROOT' for l in s2),
      '/mnt before mount is empty, not the synthetic volume list')
check(has(2, 'RC=0'), 'ls -a /mnt exit 0')
check(has(2, '/dev/s7d1 on / type minix2 (rw)') and
      not any('/mnt' in l for l in s2),
      'the initial mount table has only the root row')
check(has(2, 'D=0') and 'null' in s2 and 'tty' in s2 and 'ttya0' in s2,
      'ls /dev still lists the synthetic fixed device names')

s3 = section(3)
check(has(3, 'M=0'), 'mount /dev/s7d2 /mnt returns 0')
check(has(3, '/dev/s7d2 on /mnt type minix2 (rw)'),
      'SYS_VROOT op 6 returns the /mnt row into the caller buffer')
check('b.txt' in s3 and 'sub' in s3, 'ls /mnt lists the unit-2 root')
check(has(3, 'second volume') and has(3, 'nested file'),
      'cat reads unit-2 files under /mnt')

s4 = section(4)
check(has(4, 'W=0') and has(4, 'guest-wrote'),
      'a write and read under /mnt use unit 2')

s5 = section(5)
check(has(5, 'B=1') and any('cannot mount' in l for l in s5),
      'mounting the same unit at a second point is refused (EBUSY)')
check(has(5, 'U=0'), 'umount by /dev/s7d2 resolves and unmounts the point')
check(has(5, '/dev/s7d1 on / type minix2 (rw)') and
      not any('/dev/s7d2 on /mnt' in l for l in s5),
      'the table has only the root row after umount')

check(has(6, 'F=0'), 'the test fstab was staged on the card')

s7 = section(7)
check(has(7, 'A=0'), 'mount -a returns 0')
check(has(7, '/dev/s7d2 on /mnt type minix2 (rw)') and
      not any('/dev/s7d2 on /home' in l for l in s7),
      'mount -a mounts the fstab /mnt row and skips noauto /home')
check(has(7, 'second volume'), 'the mount -a volume serves its files')

s8 = section(8)
check(has(8, 'U=0'), 'umount /mnt returns 0')
check(has(8, 'U2=1') and any('not mounted: /mnt' in l for l in s8),
      'umount of an unmounted point is refused')
check(has(8, 'UR=1') and any('root volume cannot be unmounted' in l for l in s8),
      'umount of / hits the root-umount guard')
check(has(8, '/dev/s7d1 on / type minix2 (rw)') and
      not any('/dev/s7d2 on /' in l for l in s8),
      'the table is back to the root row only')

s9 = section(9)
check(has(9, 'H=0'), 'mount -t minix2 /dev/s7d2 /home returns 0')
check(has(9, 'nested file') and has(9, 'HU=0'),
      '/home serves unit-2 subdirectories and umount /home returns 0')
check(has(9, '/dev/s7d2 on /home type minix2 (rw)'),
      'the /home row appears in the table')

s10 = section(10)
check(has(10, 'M9=0') and has(10, 'guest-wrote') and has(10, 'U9=0'),
      'the guest file survives umount and a remount')

s11 = section(11)
check(has(11, 'V=1') and has(11, 'X=1'),
      'non-point and nested mount targets are refused')
check(has(11, '/dev/s7d1 on / type minix2 (rw)') and
      not any('/dev/s7d2 on /' in l for l in s11),
      'the refused mounts left the table unchanged')

s12 = section(12)
check(has(12, 'VROOTBAD e1=E1 e2=E1'),
      'over-long op 1/op 2 paths fail PCPY_MLI_RAW with ERR_INVAL ($E1)')
check(has(12, 'O=0'),
      'the over-long path probe exits cleanly (carry/stack intact)')
check(has(12, 'M=0') and has(12, 'U=0'),
      'a valid mount/umount still succeeds after the failed path copies')
check(has(12, '/dev/s7d1 on / type minix2 (rw)') and
      not any('/dev/s7d2 on /' in l for l in s12),
      'the failed path copies left the mount table unchanged')


def fsck_ok(path):
    """a2minix fsck; a volume mounted after its last sync may carry only the
    honest s_state=0 dirty finding (same rule as check-direct-workstation.py)."""
    q = subprocess.run([A2M, 'fsck', path], capture_output=True, text=True)
    o = q.stdout + q.stderr
    return q.returncode == 0 or ('found 1 problem' in o and 's_state=0' in o)


check(fsck_ok(saved_unit2), 'unit 2 has no filesystem corruption after umount')
new = subprocess.run([A2M, 'cat', saved_unit2, '/new.txt'],
                     capture_output=True).stdout
norm = bytes(b & 0x7F for b in new).replace(b'\r', b'\n')
check(norm == b'guest-wrote\n', 'the saved unit-2 image holds the guest write')

if fails:
    print('\n'.join('    | ' + l for l in lines[-60:]))
print('check-mount-vroot-sim: %d checks, %d failed' % (checks, fails))
sys.exit(1 if fails else 0)
