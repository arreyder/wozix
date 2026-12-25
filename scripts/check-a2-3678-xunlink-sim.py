#!/usr/bin/env python3
"""A2-3678 (PR #66 EVID-01): shipped-binary typed deletion on the direct
kernel, booted in sim.c against the exact-head workstation card.

Guest-side oracle (log on the Minix volume, read back from the saved
image), using the card's own /bin/rmdir, /bin/rm and the SDK:

  * native tmpfs: rmdir of an empty dir succeeds; rmdir of a regular
    file is refused and the file survives; rm (SDK unlink) of an empty
    directory is refused (EISDIR shape) and the dir survives; rm of the
    file and rmdir of the dir then succeed; rmdir of a missing path
    fails; rmdir of a non-empty dir fails and it survives.
  * parent traversal: rmdir -p removes a nested Minix chain; with a
    non-empty parent it removes the leaf, reports failure, and the
    parent (and its keeper file) survive.
  * syscall 37 called directly by the probe (no SDK fallback, no
    userland type check), on tmpfs and Minix: mismatches answer
    $EC/$ED and the operand survives, matches succeed. This is the
    part that fails on a kernel whose slot 37 refuses $E2.
  * controlled concurrent replacement (probe built from
    os/maux/direct/test/xunlink_probe.c, staged only into this
    disposable card copy): a forked child swaps the operand type
    (dir->file, file->dir) between the parent's stat and its delete.
    The delete refuses (ENOTDIR/EISDIR) and the replacement
    survives both ways (the SDK fallback passes this too: the swap
    precedes its own GFI); the negative control -- the same rendezvous
    ending in a raw MLI DESTROY -- deletes the replacement file,
    proving the swap really lands between check and destroy.

usage: check-a2-3678-xunlink-sim.py SIM SPROM WORKDIR CARD
"""
import os
import re
import shutil
import subprocess
import sys

SIM, SPROM, W, CARD = sys.argv[1:5]
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
A2M = os.path.join(ROOT, 'build', 'tools', 'a2minix')
os.makedirs(W, exist_ok=True)


def host(*args):
    r = subprocess.run(args, capture_output=True, text=True)
    if r.returncode:
        raise SystemExit('host command failed: %s\n%s%s' %
                         (' '.join(args), r.stdout, r.stderr))
    return r


card = os.path.join(W, 'xunlink.hdv')
shutil.copyfile(CARD, card)

# Guest probe against the worktree SDK (cf. check-mount-vroot-sim.py).
lib = os.path.join(ROOT, 'build', 'sdk', 'maux', 'libmaux.a')
if not os.path.exists(lib):
    host('make', '-C', ROOT, 'maux-sdk')
probe_src = os.path.join(ROOT, 'os', 'maux', 'direct', 'test',
                         'xunlink_probe.c')
probe_bin = os.path.join(W, 'xunlinkprobe')
subprocess.run([os.path.join(ROOT, 'sdk', 'maux', 'bin',
                             'mos-maux-clang'), '-Os', '-o', probe_bin,
                probe_src], check=True)
host(A2M, 'put', card, probe_bin, '/bin/xunlinkprobe', '--mode', '0755',
     '--gid', '2048')

boot = os.path.join(W, 'xunlink.boot')
with open(card, 'rb') as f, open(boot, 'wb') as g:
    g.write(f.read(512))

L = ' >>/root/xu.log 2>&1'
steps = [
    '{ mkdir /tmp/xd; echo hi >/tmp/xf; rmdir /tmp/xf; echo RF=$?; cat /tmp/xf; }' + L,
    '{ rm /tmp/xd; echo UD=$?; ls -ld /tmp/xd; }' + L,
    '{ rmdir /tmp/xd; echo RD=$?; rm /tmp/xf; echo UF=$?; }' + L,
    '{ rmdir /tmp/nope; echo RM=$?; mkdir /tmp/xn; echo hi >/tmp/xn/f;'
    ' rmdir /tmp/xn; echo RN=$?; ls /tmp/xn; rm /tmp/xn/f;'
    ' rmdir /tmp/xn; echo RN2=$?; }' + L,
    '{ mkdir -p /root/xu/a/b/c; rmdir -p /root/xu/a/b/c; echo RP=$?;'
    ' ls /root/xu; echo LX=$?; }' + L,
    '{ mkdir -p /root/xv/a/b; echo keep >/root/xv/a/keep;'
    ' rmdir -p /root/xv/a/b; echo RP2=$?; cat /root/xv/a/keep;'
    ' rm /root/xv/a/keep; rmdir -p /root/xv/a; echo RP3=$?; }' + L,
    '{ xunlinkprobe direct; echo XD=$?; }' + L,
    '{ xunlinkprobe dirfile; echo DF=$?; }' + L,
    '{ xunlinkprobe filedir; echo FD=$?; }' + L,
    '{ xunlinkprobe negctl; echo NC=$?; }' + L,
]
saved = os.path.join(W, 'xunlink-after.hdv')
args = [SIM, boot, SPROM, card, '--mockingboard', '--settle', '12000000',
        '--max', '1500000000', '--save', saved]
wait = 'a2e0$'
for i, c in enumerate(steps, 1):
    args += ['--on', wait, c + '; echo E""ND%d\\r' % i]
    wait = 'END%d' % i
args += ['--until', wait]
out = subprocess.run(args, capture_output=True, timeout=1200).stdout.decode('latin-1')
raw = subprocess.run([A2M, 'cat', saved, '/root/xu.log'],
                     capture_output=True).stdout
text = bytes(b & 0x7F for b in raw).decode('ascii', 'replace').replace('\r', '\n')

def revealed(m):
    return m is not None


checks = fails = 0


def check(ok, what):
    global checks, fails
    checks += 1
    if not ok:
        fails += 1
        print('  FAIL ' + what)
    else:
        print('  ok   ' + what)


check('hi' in text, 'typed setup: regular file created')
check('RF=1' in text and 'hi' in text, 'rmdir of a regular file is refused, file survives')
check('UD=1' in text and re.search(r'(?m)^d.*\bxd\b', text) is not None,
      'rm (unlink) of an empty directory is refused, dir survives')
check('RD=0' in text, 'rmdir of the empty native dir succeeds')
check('UF=0' in text, 'rm of the regular file succeeds')
check('RM=1' in text, 'rmdir of a missing path fails')
check('RN=1' in text and 'RN2=0' in text, 'rmdir of a non-empty dir fails; after emptying it succeeds')
check('RP=0' in text and 'LX=1' in text, 'rmdir -p removes the nested chain')
check('RP2=1' in text and 'keep' in text and 'RP3=0' in text,
      'rmdir -p stops at the non-empty parent (survives with keeper), then completes')
for tag in ('tmpfs', 'minix'):
    for case, e, alive in (('dir-on-file', 'EC', 1), ('file-on-dir', 'ED', 1),
                           ('mode-0', 'E1', 1), ('mode-3', 'E1', 1),
                           ('mode-81', 'E1', 1), ('mode-82', 'E1', 1),
                           ('file-on-file', '00', 0), ('dir-on-dir', '00', 0),
                           ('missing', '46', 0)):
        check('XP direct %s %s e=%s alive=%d ok' % (tag, case, e, alive) in text,
              'syscall 37 %s %s: e=$%s alive=%d' % (tag, case, e, alive))
check('XD=0' in text, 'probe direct exit 0')
m = re.search(r'(?m)^XP mode=dirfile rc=(-?\d+) errno=(-?\d+) e=([0-9A-F]{2}) alive=(\d) alive_dir=(\d)$', text)
check( revealed(m) and m.group(1) != '0' and m.group(2) == '20' and m.group(4) == '1' and m.group(5) == '0',
       'race dir->file: rmdir refuses ENOTDIR(20), replacement file survives')
m = re.search(r'(?m)^XP mode=filedir rc=(-?\d+) errno=(-?\d+) e=([0-9A-F]{2}) alive=(\d) alive_dir=(\d)$', text)
check( revealed(m) and m.group(1) != '0' and m.group(2) == '21' and m.group(4) == '1' and m.group(5) == '1',
       'race file->dir: unlink refuses EISDIR(21), replacement dir survives')
m = re.search(r'(?m)^XP mode=negctl rc=(-?\d+) errno=(-?\d+) e=([0-9A-F]{2}) alive=(\d) alive_dir=(\d)$', text)
check( revealed(m) and m.group(1) == '0' and m.group(4) == '0',
       'negative control: raw DESTROY after stat deletes the swapped-in file')
check('DF=0' in text, 'probe dirfile exit 0')
check('FD=0' in text, 'probe filedir exit 0')
check('NC=0' in text, 'probe negctl exit 0')
if fails:
    print('\n'.join('    | ' + l for l in text.split('\n')[-40:]))
print('check-a2-3678-xunlink-sim: %d checks, %d failed' % (checks, fails))
sys.exit(1 if fails else 0)
