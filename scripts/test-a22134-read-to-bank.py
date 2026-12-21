#!/usr/bin/env python3
"""A2-2134 HOST tests: the loader's uncached blocks go from the volume
straight into its PMLI_XFER_BUF (no bounce -> zone cache -> XFER_BUF copies),
paired base vs head in sim.c (cycle-exact, 0 MAME boots).

usage: test-a22134-read-to-bank.py BASE_CARD HEAD_CARD [OUTDIR]

HEAD_CARD is the direct workstation card built from this tree (its kernel
listing and VFS map under build/direct must match: the counters resolve from
them). BASE_CARD is the same build from the base commit.  Every probe and
command runs on both cards, each from a fresh boot.

  1. cold-load cost: cycles(pp) - cycles(pz) per extra byte, base vs head
     (the probes differ only in 27,000 B of .rodata), and head < base;
  2. head load-path invariants for the cold 28 KB probe: loader chunks ==
     VFS READ calls == ceil(size / 512) (unchanged); every block straight
     full block straight into XFER_BUF: SmartPort reads == VFS block reads
     + floor(size / 512) (a short last chunk goes the cache way: a READ may
     write only what it transfers); few zone cache fills; determinism;
  3. warm spawn unchanged: `pp; pp` adds one lz_hit, 0 chunks, 0 READs;
  4. byte-identical output, base vs head, for ls/du/cat/wc/head/sort/lsslot
     with their options (each one an exec load of a different binary);
  5. dirty memory: head output identical with aux banks zeroed, $AA-filled
     and $55-filled (a byte the direct path missed would show), and warm
     reuse of a bank another program dirtied;
  6. coherence: a just-written program (cp /bin/ls; run the copy, its zones
     partly still in the VFS cache) gives the same output as /bin/ls.

Prints "A2-2134 read-to-bank: N checks, F failures"; exit 1 on any failure.
"""
import importlib.util
import math
import os
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
if len(sys.argv) < 3:
    sys.exit(__doc__)
BASE = Path(sys.argv[1]).resolve()
HEAD = Path(sys.argv[2]).resolve()
OUT = Path(sys.argv[3] if len(sys.argv) > 3 else ROOT / 'build' / 'a22134-test').resolve()
OUT.mkdir(parents=True, exist_ok=True)
VR = os.environ.get('A2_VRCPU', '~/wozix/tools/vendor/vrEmu6502/src')

checks = 0
fails = []


def check(ok, what, detail=''):
    global checks
    checks += 1
    print('  %s %s%s' % ('ok  ' if ok else 'FAIL', what, '' if ok or not detail else ': ' + str(detail)))
    if not ok:
        fails.append(what)


sim, sp = OUT / 'sim', OUT / 'sp.bin'
r = subprocess.run(['gcc', '-std=gnu99', '-O2', '-Wall', '-DVR_EMU_6502_STATIC', '-I', VR,
                    '-o', str(sim), str(ROOT / 'os/maux/a2boot/test/sim.c'), VR + '/vrEmu6502.c'],
                   capture_output=True)
if r.returncode:
    sys.exit(r.stderr.decode())
subprocess.run([str(ROOT / 'toolchains/.install/llvm-mos-repaired/bin/mos-common-clang'),
                '-mcpu=mos65c02', '-nostdlib', '-T', str(ROOT / 'os/maux/direct/test/sp.ld'),
                '-o', str(sp), str(ROOT / 'os/maux/direct/test/sp.S')], check=True)

spec = importlib.util.spec_from_file_location('acct', HERE / 'a22118-exec-acct.py')
acct = importlib.util.module_from_spec(spec)
sys.modules[spec.name] = acct
spec.loader.exec_module(acct)
if not any(n == 'zone_src' for n, *_ in acct.COUNTERS):
    sys.exit('test-a22134: this tree has no pd_zone_src (build/direct is not an A2-2134 build)')

# probes on both cards (same probe binaries: built once, populated twice)
acct.configure(sim, sp, BASE, OUT / 'base')
bcard, small, big = acct.build_probes()
acct.configure(sim, sp, HEAD, OUT / 'head')
hcard, small2, big2 = acct.build_probes()
assert (small, big) == (small2, big2)
acct.WANT_FILES[:] = ['/root/o1', '/root/o2']
print('probes: pz %d B, pp %d B; base %s; head %s' % (small, big, BASE.name, HEAD.name))


def boot(card, cmd, extra=()):
    return acct.boot(card, cmd, False, 'x', extra)


def many(jobs):
    with ThreadPoolExecutor(8) as ex:
        return list(ex.map(lambda j: boot(*j), jobs))


def reads(r):
    return r['hist'].get('vfs_call', {}).get(0xCA, 0)


print('== 1. cold-load cost, base vs head ==')
bz, bp, hz, hp, hp2, hw, bw = many([(bcard, 'pz'), (bcard, 'pp'), (hcard, 'pz'), (hcard, 'pp'),
                                    (hcard, 'pp'), (hcard, 'pp; pp'), (bcard, 'pp; pp')])
n = big - small
cb = (bp['cycles'] - bz['cycles']) / n
ch = (hp['cycles'] - hz['cycles']) / n
print('  base %.2f c/B, head %.2f c/B (saved %.2f c/B); pp cold base %d head %d; pz base %d head %d' % (
    cb, ch, cb - ch, bp['cycles'], hp['cycles'], bz['cycles'], hz['cycles']))
check(all(r['done'] for r in (bz, bp, hz, hp, hp2, hw, bw)), 'all probe runs finished')
check(ch < cb, 'head cold load cheaper per byte (%.2f < %.2f)' % (ch, cb))
# A2-2932: pz (1,356 B) is two chunks either way; one cold sample is
# phase-locked to the tick, so it may cost up to 2 % more than base
check(hp['cycles'] < bp['cycles'] and hz['cycles'] <= bz['cycles'] * 1.02,
      'head cold spawn cheaper (pp; pz within 2 %%: %+.2f %%)' % (100.0 * (hz['cycles'] - bz['cycles']) / bz['cycles']))

print('== 2. head load-path invariants (pp, %d B) ==' % big)
z = boot(hcard, ':')
d = {k: hp['cnt'].get(k, 0) - z['cnt'].get(k, 0) for k in hp['cnt']}
rd = reads(hp) - reads(z)
CH = acct.LD_CHUNK_BYTES          # A2-2932: 1024 (the loader's io_buffer)
want = math.ceil(big / CH)
check(hp['cycles'] == hp2['cycles'] and hp['cnt'] == hp2['cnt'], 'deterministic (%d cycles)' % hp['cycles'])
check(d['ld_chunk'] == want and rd == want, 'chunks == VFS READs == ceil(size/%d) = %d' % (CH, want),
      (d['ld_chunk'], rd))
# 512-B chunks: every full block straight in (the short last chunk goes
# through the cache); A2-2932's 1 KB READs: both blocks of every zone, the
# last one too (the READ asks for 1 KB, so its buffer holds the zone)
full = big // 512 if CH == 512 else 2 * math.ceil(big / 1024)
check(d['spr'] - d['vfs_rdblk'] == full, 'every chunk straight into the loader buffer: SmartPort '
      'reads - VFS block reads == %d' % full, (d['spr'], d['vfs_rdblk']))
check(d['cache_miss'] * 2 < big // 1024, 'the load no longer fills the zone cache per zone '
      '(%d misses for %d zones: path, inode, indirect block)' % (d['cache_miss'], math.ceil(big / 1024)))
check(d['bankcopy'] >= want, 'the kernel still BankCopies each chunk (%d)' % d['bankcopy'])
check(d['lz_try'] == 1 and d['lz_miss'] == 1 and d['lz_hit'] == 0, 'one warm try, a miss, no hit')

print('== 3. warm spawn unchanged ==')
# One warm spawn's cost moves by up to ~30 % with the tick phase it starts in
# (base itself: 339 K..456 K for the 2nd..4th pp), so compare the mean of
# the 2nd, 3rd and 4th spawns of one boot.
hw3, hw4, bw3, bw4 = many([(hcard, 'pp; pp; pp'), (hcard, 'pp; pp; pp; pp'),
                           (bcard, 'pp; pp; pp'), (bcard, 'pp; pp; pp; pp')])
dw = {k: hw['cnt'].get(k, 0) - hp['cnt'].get(k, 0) for k in hp['cnt']}
check(dw['lz_hit'] == 1 and dw['ld_chunk'] == 0 and reads(hw) == reads(hp),
      'second pp: one warm hit, 0 chunks, 0 READs', (dw['lz_hit'], dw['ld_chunk']))
d4 = {k: hw4['cnt'].get(k, 0) - hp['cnt'].get(k, 0) for k in hp['cnt']}
check(d4['lz_hit'] == 3 and d4['ld_chunk'] == 0, '2nd..4th pp: three warm hits, 0 chunks',
      (d4['lz_hit'], d4['ld_chunk']))
wh = [hw['cycles'] - hp['cycles'], hw3['cycles'] - hw['cycles'], hw4['cycles'] - hw3['cycles']]
wb = [bw['cycles'] - bp['cycles'], bw3['cycles'] - bw['cycles'], bw4['cycles'] - bw3['cycles']]
print('  warm pp 2nd/3rd/4th: base %s head %s' % (wb, wh))
mh, mb = sum(wh) / 3, sum(wb) / 3
check(abs(mh - mb) * 10 <= mb, 'mean warm spawn within 10 %% of base (%d vs %d)' % (mh, mb))

print('== 4. byte-identical output, base vs head ==')
CMDS = ['ls /', 'ls -l /etc', 'ls -al /', 'ls -laR /etc', 'ls -1 /bin', 'ls -a /root',
        'du /bin', 'du -s /bin', 'du -k /etc', 'du -s -k / /bin', 'cat /etc/motd /etc/passwd',
        'wc /etc/passwd',
        'head -n 3 /etc/passwd', 'sort /etc/group', 'lsslot', 'ls -l /bin/ls /bin/du /bin/msh']
jobs = []
for c in CMDS:
    jobs += [(bcard, c + ' > /root/o1 2>&1'), (hcard, c + ' > /root/o1 2>&1')]
res = many(jobs)
for i, c in enumerate(CMDS):
    b, h = res[2 * i], res[2 * i + 1]
    ob, oh = b['files']['/root/o1'], h['files']['/root/o1']
    check(b['done'] and h['done'] and ob is not None and len(ob) > 0 and ob == oh,
          '%-28s identical (%d B; cycles base %d head %d)' % (c, len(ob or b''), b['cycles'], h['cycles']))

print('== 5. dirty memory (head) ==')
DIRTY = ['ls -al /', 'ls -laR /etc', 'du -s -k / /bin', 'cat /etc/passwd', 'ls -l /bin']
jobs = []
for c in DIRTY:
    for fill in ((), ('--fill-aux', '0xAA'), ('--fill-aux', '0x55')):
        jobs.append((hcard, c + ' > /root/o1', fill))
res = many(jobs)
for i, c in enumerate(DIRTY):
    o = [r['files']['/root/o1'] for r in res[3 * i:3 * i + 3]]
    check(o[0] and o[0] == o[1] == o[2], 'zeroed / $AA / $55 aux: identical: %s (%d B)' % (c, len(o[0] or b'')),
          o)
seq = boot(hcard, 'ls -al / > /root/o1; ls -al /bin > /root/o2; ls -al / > /root/o2', ('--fill-aux', '0xAA'))
check(seq['files']['/root/o1'] and seq['files']['/root/o1'] == seq['files']['/root/o2'],
      'cold ls -al / == warm ls -al / after ls -al /bin dirtied the bank ($AA fill)')

# /etc/rc must run under every fill (A2-2134 found a fill-$80+ boot that
# skipped it when the last short chunk was written as a whole block)
res = many([(hcard, 'ls /tmp > /root/o1', f) for f in
            ((), ('--fill-aux', '0xAA'), ('--fill-aux', '0x80'), ('--fill-aux', '0xFF'), ('--fill-aux', '0x55'))])
check(all(r['files']['/root/o1'] and b'runlevel' in bytes(c & 0x7F for c in r['files']['/root/o1'])
          for r in res), '/etc/rc ran (/tmp/runlevel) with aux zeroed and filled $AA/$80/$FF/$55',
      [r['files']['/root/o1'] for r in res])

print('== 6. coherence: a just-written program ==')
cp, ref = many([(hcard, 'cp /bin/ls /root/l; /root/l -l /etc > /root/o1; ls -l /etc > /root/o2'),
                (bcard, 'cp /bin/ls /root/l; /root/l -l /etc > /root/o1; ls -l /etc > /root/o2')])
check(cp['files']['/root/o1'] and cp['files']['/root/o1'] == cp['files']['/root/o2'],
      'head: copy of ls just written == /bin/ls (%d B)' % len(cp['files']['/root/o1'] or b''))
check(cp['files']['/root/o1'] == ref['files']['/root/o1'], 'head == base for the copied program')
dc = {k: cp['cnt'].get(k, 0) - z['cnt'].get(k, 0) for k in cp['cnt']}
print('  head counters: direct blocks %d vfs_rdblk %d READs %d chunks %d' % (
    dc['spr'] - dc['vfs_rdblk'], dc['vfs_rdblk'], reads(cp) - reads(z), dc['ld_chunk']))

print('A2-2134 read-to-bank: %d checks, %d failures' % (checks, len(fails)))
sys.exit(1 if fails else 0)
