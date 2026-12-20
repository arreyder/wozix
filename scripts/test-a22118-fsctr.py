#!/usr/bin/env python3
"""A2-2118 HOST tests: sim.c work counters, warm-spawn accounting, and
dirty-memory (.noinit) safety of ls.

usage: test-a22118-fsctr.py CARD [OUTDIR]

CARD is a direct workstation card built from this tree (its kernel listing
and VFS map under build/direct must match).  Builds sim.c and the SmartPort
ROM, then (0 MAME boots):

  1. option parsing: malformed --count/--count-a specs exit 2;
  2. counter determinism: the same cold probe run twice gives identical
     cycles and counters;
  3. load-path invariants for a cold spawn of the 28 KB probe:
       ld_chunk == VFS READ calls == ceil(size / 512) (+0 for the probe's
       own I/O, which is none), SmartPort reads == VFS block reads ==
       2 x cache misses, one lz_try and one lz_miss, no warm hit;
  4. warm spawn: `pp; pp` adds exactly one lz_hit and zero chunks / READs,
     and the warm run costs < 15 % of the cold one;
  5. relative spawn is never warm (`./pp` twice: both cold, 0 hits);
  6. dirty memory: ls output is byte-identical between a zeroed-aux boot
     and a --fill-aux $A5 boot, and between a cold `ls -al /` and a warm
     `ls -al /` that reuses the bank `ls -al /bin` just dirtied.

Prints "A2-2118 fsctr: N checks, F failures"; exit 1 on any failure.
"""
import importlib.util
import math
import os
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
if len(sys.argv) < 2:
    sys.exit(__doc__)
CARD = Path(sys.argv[1]).resolve()
OUT = Path(sys.argv[2] if len(sys.argv) > 2 else ROOT / 'build' / 'a22118-test').resolve()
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
spec.loader.exec_module(acct)
acct.configure(sim, sp, CARD, OUT)

print('== 1. option parsing ==')
for bad in ('nocolon', 'x=q:1234', 'x=k:XYZ', 'x=k:12345', 'x=v:0200@1FFFF'):
    flag = '--count-a' if '@' in bad else '--count'
    r = subprocess.run([str(sim), '/dev/null', str(sp), '/dev/null', flag, bad],
                       capture_output=True)
    check(r.returncode == 2 and b'sim: bad' in r.stderr, 'rejects %s %s' % (flag, bad))

card, small, big = acct.build_probes()
print('probes: pz %d B, pp %d B' % (small, big))
acct.WANT_FILES[:] = ['/root/o1', '/root/o2']


def boot(cmd, extra=()):
    return acct.boot(card, cmd, False, 'x', extra)


print('== 2. determinism ==')
a, b = boot('pp'), boot('pp')
check(a['done'] and b['done'], 'both probe runs finished')
check(a['cycles'] == b['cycles'], 'identical cycles (%d)' % a['cycles'], (a['cycles'], b['cycles']))
check(a['cnt'] == b['cnt'] and a['hist'] == b['hist'], 'identical counters and VFS histogram')

print('== 3. cold-load invariants (pp, %d B) ==' % big)
z = boot(':')                     # the builtin: no spawn
c = a['cnt']
d = {k: c.get(k, 0) - z['cnt'].get(k, 0) for k in c}
reads = a['hist'].get('vfs_call', {}).get(0xCA, 0) - z['hist'].get('vfs_call', {}).get(0xCA, 0)
want = math.ceil(big / 512)
check(d['ld_chunk'] == want, 'loader chunks == ceil(size/512) = %d' % want, d['ld_chunk'])
check(reads == want, 'VFS READ calls == chunks', reads)
if 'zone_src' in d:
    # A2-2134: the loader's uncached full blocks go straight into XFER_BUF,
    # not through b59_read_blk512 and the cache; the short last one does not
    check(d['spr'] == d['vfs_rdblk'] + big // 512, 'SmartPort reads == VFS block reads + %d blocks '
          'straight into XFER_BUF (%d)' % (big // 512, d['spr']), d['vfs_rdblk'])
else:
    check(d['spr'] == d['vfs_rdblk'], 'SmartPort reads == VFS block reads (%d)' % d['spr'], d['vfs_rdblk'])
check(d['vfs_rdblk'] == 2 * d['cache_miss'], 'VFS block reads == 2 x cache misses (1 KB zones)',
      (d['vfs_rdblk'], d['cache_miss']))
check(d['lz_try'] == 1 and d['lz_miss'] == 1 and d['lz_hit'] == 0, 'one warm try, a miss, no hit',
      (d['lz_try'], d['lz_miss'], d['lz_hit']))
check(d['bankcopy'] >= want, 'at least one BankCopy per chunk', d['bankcopy'])

print('== 4. warm spawn ==')
w = boot('pp; pp')
dw = {k: w['cnt'].get(k, 0) - c.get(k, 0) for k in c}
rw = w['hist'].get('vfs_call', {}).get(0xCA, 0) - a['hist'].get('vfs_call', {}).get(0xCA, 0)
check(dw['lz_hit'] == 1, 'second spawn is one warm hit', dw['lz_hit'])
check(dw['ld_chunk'] == 0 and rw == 0, 'warm spawn reads no chunk and no VFS READ', (dw['ld_chunk'], rw))
cold = a['cycles'] - z['cycles']
warm = w['cycles'] - a['cycles']
check(warm * 100 < cold * 15, 'warm run < 15%% of cold (%d vs %d cycles)' % (warm, cold))

print('== 5. relative spawn is never warm ==')
rel = boot('cd /root; ../bin/pp; ../bin/pp')
check(rel['cnt']['lz_hit'] == z['cnt']['lz_hit'], 'relative ../bin/pp twice: no warm hit',
      rel['cnt']['lz_hit'] - z['cnt']['lz_hit'])
check(rel['cnt']['ld_chunk'] - z['cnt']['ld_chunk'] >= 2 * want, 'both relative spawns load cold (>= 2 x %d chunks)' % want,
      rel['cnt']['ld_chunk'] - z['cnt']['ld_chunk'])

print('== 6. dirty memory (.noinit) ==')
for cmd in ('ls -al / > /root/o1', 'ls -l /etc > /root/o1', 'ls /bin > /root/o1',
            'ls -laR /etc > /root/o1'):
    clean = boot(cmd)
    dirty = boot(cmd, ['--fill-aux', '0xA5'])
    o1, o2 = clean['files']['/root/o1'], dirty['files']['/root/o1']
    check(o1 is not None and len(o1) > 0 and o1 == o2,
          'zeroed vs $A5-filled aux: identical output: %s (%d B)' % (cmd.split(' >')[0], len(o1 or b'')))
seq = boot('ls -al / > /root/o1; ls -al /bin > /root/o2; ls -al / > /root/o2')
lz = seq['cnt']['lz_hit'] - z['cnt']['lz_hit']
check(lz >= 2, 'the 2nd and 3rd ls are warm hits (bank reused dirty)', lz)
check(seq['files']['/root/o1'] == seq['files']['/root/o2'] and seq['files']['/root/o1'],
      'cold ls -al / == warm ls -al / after ls -al /bin dirtied the bank')

print('A2-2118 fsctr: %d checks, %d failures' % (checks, len(fails)))
sys.exit(1 if fails else 0)
