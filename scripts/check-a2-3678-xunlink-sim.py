#!/usr/bin/env python3
"""A2-3678 (PR #66 EVID-01): shipped-binary typed deletion on the direct
kernel, booted in sim.c against the exact-head workstation card.

Guest-side oracle (log on the Minix volume, read back from the saved
image), using the card's own /bin/rmdir, /bin/rm and the SDK:

  * native tmpfs: rmdir of an empty dir succeeds; rmdir of a regular
    file is refused and the file survives; rm of an empty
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
    survives both ways. The SDK fallback passes this too (the swap
    precedes its own GFI), so it is the trace below that pins the SDK
    to the syscall; the negative control -- the same rendezvous
    ending in a raw MLI DESTROY -- deletes the replacement file,
    proving the swap really lands between check and destroy.
  * trace (sim --sys): each SDK unlink()/rmdir() under test, including
    both race deletes, asks the kernel for exactly one syscall 37 with
    its mode and no DESTROY. Negative control: a second probe whose SDK
    sees ERR_NOSYS (raw syscall 37 still served) behaves the same but
    fails that trace check on every operation.
  * shipped /bin/rmdir directory removals ask for syscall 37 and never
    DESTROY. Shipped /bin/rm is native asm and still uses DESTROY; it is
    not covered by the trace.

Guest evidence is fail-closed: the saved image is removed before the
run, the simulator and the image reader must both exit 0, and the log
must end in XU-DONE, written by the last step. Negative controls replant
this run's passing image and require a failed simulator, a successful one
that saves nothing, and an unfinished log to be rejected.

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
CC = os.path.join(ROOT, 'sdk', 'maux', 'bin', 'mos-maux-clang')
fallback_bin = os.path.join(W, 'xunlinkfb')
for out_bin, extra in ((probe_bin, []),
                       (fallback_bin, ['-DXP_FORCE_NOSYS',
                                       '-Wl,--wrap=maux_syscall'])):
    subprocess.run([CC, '-Os'] + extra + ['-o', out_bin, probe_src],
                   check=True)
    host(A2M, 'put', card, out_bin, '/bin/' + os.path.basename(out_bin),
         '--mode', '0755', '--gid', '2048')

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
    '{ xunlinkprobe sdk; echo SD=$?; }' + L,
    '{ echo FALLBACK; xunlinkfb direct; echo FBXD=$?; xunlinkfb sdk;'
    ' echo FBSD=$?; xunlinkfb dirfile; xunlinkfb filedir; }' + L,
    'echo XU-DONE' + L,
]
saved = os.path.join(W, 'xunlink-after.hdv')
args = [SIM, boot, SPROM, card, '--mockingboard', '--sys', '--settle', '12000000',
        '--max', '1500000000', '--save', saved]
wait = 'a2e0$'
for i, c in enumerate(steps, 1):
    args += ['--on', wait, c + '; echo E""ND%d\\r' % i]
    wait = 'END%d' % i
args += ['--until', wait]


def decode(raw):
    return bytes(b & 0x7F for b in raw).decode('ascii', 'replace').replace('\r', '\n')


def guest_log(argv, image):
    """Run the simulator; return (its stdout, the guest log it saved)."""
    if os.path.exists(image):
        os.remove(image)
    r = subprocess.run(argv, capture_output=True, timeout=1200)
    if r.returncode:
        raise SystemExit('simulator failed: exit %d\n%s' %
                         (r.returncode, r.stderr.decode('latin-1')[-2000:]))
    if not os.path.exists(image):
        raise SystemExit('simulator saved no image: %s' % image)
    cat = subprocess.run([A2M, 'cat', image, '/root/xu.log'], capture_output=True)
    if cat.returncode:
        raise SystemExit('cannot read the guest log: %s' %
                         cat.stderr.decode('latin-1')[-2000:])
    text = decode(cat.stdout)
    if not text.rstrip().endswith('XU-DONE'):
        raise SystemExit('guest log is incomplete (no final XU-DONE):\n' +
                         text[-2000:])
    return r.stdout.decode('latin-1'), text


out, text = guest_log(args, saved)

# Negative controls: a prior passing image must not stand in for this run.
with open(saved, 'rb') as f:
    passing = f.read()
stale = os.path.join(W, 'xunlink-stale.hdv')
unfinished = os.path.join(W, 'xunlink-unfinished.hdv')
shutil.copyfile(card, unfinished)
partial = os.path.join(W, 'xu.partial')
with open(partial, 'w') as f:
    f.write('RD=0\n')
host(A2M, 'put', unfinished, partial, '/root/xu.log')
NOOP = [sys.executable, '-c', 'pass']
CONTROLS = (
    ('failed simulator', [sys.executable, '-c', 'raise SystemExit(3)'], 'simulator failed'),
    ('nothing saved', NOOP, 'saved no image'),
    ('unfinished log', [sys.executable, '-c', 'import shutil,sys; shutil.copyfile(*sys.argv[1:])',
                        unfinished, stale], 'incomplete'),
)
rejected = []
for name, argv, want in CONTROLS:
    with open(stale, 'wb') as f:
        f.write(passing)
    try:
        guest_log(argv, stale)
        rejected.append((name, False))
    except SystemExit as e:
        rejected.append((name, want in str(e)))
text, _, fbtext = text.partition('FALLBACK')

# (bank, cmd, parm0, path) for every delete any user program asked for.
trace = [(int(m.group(1)), int(m.group(2), 16), int(m.group(3), 16), m.group(4))
         for m in re.finditer(r'(?m)^SYS \d+ (\d+) ([0-9A-F]{2}) ([0-9A-F]{2}) (.*)$', out)]
XUNLINK, DESTROY, MARK = 0x25, 0xC1, '/tmp/xp.m-'


def windows():
    """tag -> [calls per occurrence], the marked process's calls only."""
    found = {}
    for i, (bank, _, _, path) in enumerate(trace):
        if not path.startswith(MARK) or path == MARK + 'end':
            continue
        calls = []
        for b, cmd, p0, q in trace[i + 1:]:
            if b != bank:
                continue
            if q == MARK + 'end':
                found.setdefault(path[len(MARK):], []).append(calls)
                break
            calls.append((cmd, p0, q))
    return found


# tag -> (mode, operand) of each SDK delete under test.
SDK_OPS = {'race-dirfile': (2, '/tmp/xp.d'), 'race-filedir': (1, '/tmp/xp.f')}
for fs, base in (('tmpfs', '/tmp/xs'), ('minix', '/root/xs')):
    SDK_OPS.update({fs + '-dir-on-file': (2, base + '.f'),
                    fs + '-file-on-dir': (1, base + '.d'),
                    fs + '-file-on-file': (1, base + '.f'),
                    fs + '-dir-on-dir': (2, base + '.d')})


def typed_only(calls, mode, path):
    return calls == [(XUNLINK, mode, path)]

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


for name, ok in rejected:
    check(ok, 'evidence control: %s is rejected despite a prior passing image' % name)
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
check('SD=0' in text and 'XP sdk bad=0' in text, 'probe sdk exit 0')
# Each tag is marked once by the real probe, then once by the fallback one.
seen = windows()
for tag, (mode, path) in sorted(SDK_OPS.items()):
    runs = seen.get(tag, [])
    check(len(runs) == 2 and typed_only(runs[0], mode, path),
          'trace %s: one syscall 37 mode %d on %s, no DESTROY (got %s)' %
          (tag, mode, path, runs[:1]))
    check(len(runs) == 2 and not typed_only(runs[1], mode, path) and
          not any(c[0] == XUNLINK for c in runs[1]),
          'negative control %s: the NOSYS fallback fails the trace (got %s)' %
          (tag, runs[1:]))
    if tag.endswith(('-file-on-file', '-dir-on-dir')):
        check(len(runs) == 2 and runs[1] == [(DESTROY, 1, path)],
              'negative control %s: the fallback is seen to DESTROY' % tag)
check('FBXD=0' in fbtext and 'XP direct bad=0' in fbtext,
      'negative control: raw syscall 37 still served in the fallback probe')
check('FBSD=0' in fbtext and 'XP sdk bad=0' in fbtext,
      'negative control: fallback behaviour passes, only the trace tells it apart')
for path in ('/tmp/xd', '/tmp/xn', '/root/xu/a/b/c', '/root/xu/a/b',
             '/root/xu/a', '/root/xv/a/b', '/root/xv/a'):
    asked = [(cmd, p0) for _, cmd, p0, q in trace if q == path]
    check((XUNLINK, 2) in asked and all(c != DESTROY for c, _ in asked),
          'trace shipped rmdir %s: syscall 37 DIR, no DESTROY (got %s)' %
          (path, asked))
check('DF=0' in text, 'probe dirfile exit 0')
check('FD=0' in text, 'probe filedir exit 0')
check('NC=0' in text, 'probe negctl exit 0')
if fails:
    print('\n'.join('    | ' + l for l in text.split('\n')[-40:]))
print('check-a2-3678-xunlink-sim: %d checks, %d failed' % (checks, fails))
sys.exit(1 if fails else 0)
