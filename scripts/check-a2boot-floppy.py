#!/usr/bin/env python3
"""A2-932: a2boot's Disk II floppy bootstrap, booted in the CPU harness.

usage: check-a2boot-floppy.py SIM WORKDIR ROOT

SIM is os/maux/a2boot/test/sim.c built. Each case builds a floppy (scripts/a2floppy.py),
nibblizes it and boots it the way a slot 6 Disk II ROM does: the drive turns, one nibble
every 32 cycles; the data latch is read as the card gives it; the head moves with the
stepper phases. What is checked:

  load       stage 2 in memory at $0C00 is the file, byte for byte, with the real one and
             with stage 2s of 1, 13, 14, 29, 30 and 32 pages (where the tracks change)
  every try  every sector the loader needs was read once and read right: the 6-and-2
             loops keep up with the disk (a missed nibble is a checksum error)
  seek       the head went in a half-track at a time, 4 steps for 3 tracks, and waited:
             the phases were not turned on closer than 4,000 cycles
  retry      a bad nibble in a sector's data: read again until it is right (1 to 5 bad
             tries recovered, the sixth gives up and says so); in boot1's own sectors too
  missing    a sector with no address field: boot1 gives up with the message, boot0 does not
  handoff    stage 2 runs and says where it was booted from (slot 6, drive 1)
"""
import os
import re
import subprocess
import sys

sys.path.insert(0, os.path.join(sys.argv[3], 'scripts'))
import a2floppy  # noqa: E402

SIM, W, ROOT = sys.argv[1:4]
CC65 = os.path.join(ROOT, 'toolchains/.install/cc65/bin')
# A2FLOPPY_SRC / A2FLOPPY_BUILD: another copy of the sources and of what the builder made of
# them, to try a mutant (the checks must fail it)
SRC = os.environ.get('A2FLOPPY_SRC', os.path.join(ROOT, 'os/maux/a2boot/floppy'))
B = os.environ.get('A2FLOPPY_BUILD', os.path.join(ROOT, 'build/a2boot-floppy/one'))
STAGE2 = os.path.join(ROOT, 'build/a2boot/stage2.bin')
os.makedirs(W, exist_ok=True)
fails = []


def check(ok, what, detail=()):
    print('  %s %s' % ('ok ' if ok else 'BAD', what))
    if not ok:
        fails.append(what)
        for line in detail:
            if line:
                print('      | ' + str(line))


def assemble(pages, tag):
    """boot0 (as built) and boot1 for `pages`, to files; returns the two binaries."""
    d = os.path.join(W, tag)
    os.makedirs(d, exist_ok=True)
    inc = os.path.join(d, 'boot0.inc')
    open(inc, 'w').write(open(os.path.join(B, 'boot0.inc')).read())
    obj, out = os.path.join(d, 'boot1.o'), os.path.join(d, 'boot1.bin')
    subprocess.run([os.path.join(CC65, 'ca65'), '--cpu', '6502', '-D', 'NPAGES=%d' % pages,
                    '-I', d, '-o', obj, os.path.join(SRC, 'boot1.s')], check=True)
    subprocess.run([os.path.join(CC65, 'ld65'), '-C', os.path.join(SRC, 'boot1.cfg'), '-o', out, obj],
                   check=True)
    return open(os.path.join(B, 'boot0.bin'), 'rb').read(), open(out, 'rb').read()


def floppy(stage2, tag, boot0=None, boot1=None):
    pages = (len(stage2) + 255) // 256
    b0, b1 = assemble(pages, tag)
    dsk, _ = a2floppy.build(boot0 or b0, boot1 or b1, stage2)
    nib = os.path.join(W, tag + '.nib')
    open(nib, 'wb').write(a2floppy.nibblize(dsk))
    return nib


def labels():
    lbl = open(os.path.join(B, 'boot0.lbl')).read()
    return {n: int(re.search(r'al ([0-9A-F]+) \.%s\b' % n, lbl)[1], 16) for n in ('rdata', 'rdata_end')}


L = labels()


def boot(nib, tag, *args, halt='0x0C04', limit=400000000):
    """Returns the sim's STATE, DISK2 and SCREEN, and main memory after."""
    dump = os.path.join(W, tag + '.dump')
    cmd = [SIM, '/dev/null', '/dev/null', '/dev/null', '--disk2', nib,
           '--disk2-data', '0x%04X' % L['rdata'], '0x%04X' % L['rdata_end'],
           '--max', str(limit), '--dump', dump] + (['--halt', halt] if halt else []) + list(args)
    r = subprocess.run(cmd, capture_output=True, timeout=600)
    out = r.stdout.decode('latin-1')
    if r.returncode:
        raise SystemExit('sim failed: ' + r.stderr.decode('latin-1')[-300:])
    st = dict(re.findall(r'(\w+)=(\S+)', re.search(r'(?m)^STATE .*$', out)[0]))
    d2 = dict(re.findall(r'(\w+)=(\S*)', re.search(r'(?m)^DISK2 .*$', out)[0]))
    tries = {}
    for t, s, n in re.findall(r'(\d+)\.(\d+):(\d+)', d2.get('tries', '')):
        tries[(int(t), int(s))] = int(n)
    trace = [int(x) for x in d2.get('trace', '').split(',') if x]
    screen = [l.strip() for l in re.findall(r'(?m)^SCREEN +\d+\|(.*)$', out)]
    return {'pc': int(st['pc'], 16), 'cycles': int(st['cycles']), 'tries': tries, 'trace': trace,
            'ht': int(d2['ht']), 'steps': int(d2['steps']), 'mingap': int(d2['mingap']),
            'screen': screen, 'mem': open(dump, 'rb').read()}


real = open(STAGE2, 'rb').read()
print('the real stage 2 (%d bytes, %d pages)' % (len(real), (len(real) + 255) // 256))
nib = floppy(real, 'real')
r = boot(nib, 'real')
check(r['pc'] == 0x0C04, 'the loader enters stage 2 at $0C04', [hex(r['pc'])])
check(r['mem'][0x0C00:0x0C00 + len(real)] == real, 'stage 2 in memory is stage2.bin, byte for byte (%d bytes)' % len(real))
need = [(0, s) for s in (2, 4)] + a2floppy.plan((len(real) + 255) // 256)
check(sorted(r['tries']) == sorted(need) and all(n == 1 for n in r['tries'].values()),
      'every sector it needs (boot1 and %d pages: %d in all) was read once, right the first time'
      % (len(need) - 2, len(need)), [sorted(r['tries'].items())])
check(r['trace'] == [1, 2, 3, 4] and r['ht'] == 4 and r['steps'] == 4,
      'the head went in a half-track at a time to track 2: half-tracks 1, 2, 3, 4', [r['trace'], r['ht']])
check(r['mingap'] >= 4000, 'and waited between phase changes (the closest were %d cycles apart)' % r['mingap'])
check(r['mem'][0x30A] == 6 and r['mem'][0x30B] == 1 and r['mem'][0x30C:0x313] == bytes(7),
      'boot info: slot 6, drive 1, no SmartPort, no block driver, no file-system offset')
print('  cycles to the handoff: %d (%.2f s at 1.023 MHz)' % (r['cycles'], r['cycles'] / 1.023e6))

print('where the tracks change')
for pages in (1, 13, 14, 29, 30, 32):
    stage2 = b'A2S2' + bytes((i * 7 + pages) & 255 for i in range(pages * 256 - 4))
    r = boot(floppy(stage2, 'p%d' % pages), 'p%d' % pages)
    tracks = a2floppy.plan(pages)[-1][0]
    check(r['pc'] == 0x0C04 and r['mem'][0x0C00:0x0C00 + len(stage2)] == stage2 and
          r['trace'] == list(range(1, 2 * tracks + 1)) and all(n == 1 for n in r['tries'].values()),
          '%2d pages (last on track %d): loaded exactly, %d steps, each sector once'
          % (pages, tracks, 2 * tracks), [hex(r['pc']), r['trace']])

print('a bad nibble in a data field: read again')
for n, (t, s) in ((1, (1, 5)), (3, (0, 6)), (5, (2, 2)), (2, (1, 0))):
    r = boot(nib, 'noise%d' % n, '--disk2-noise', str(t), str(s), str(n))
    check(r['pc'] == 0x0C04 and r['mem'][0x0C00:0x0C00 + len(real)] == real and r['tries'].get((t, s)) == n + 1,
          '%d bad tries of sector %d of track %d: read %d times, and right' % (n, s, t, n + 1),
          [r['tries'].get((t, s)), hex(r['pc'])])
r = boot(nib, 'noiseb1', '--disk2-noise', '0', '2', '4')
check(r['pc'] == 0x0C04 and r['tries'].get((0, 2)) == 5 and r['mem'][0x0C00:0x0C00 + len(real)] == real,
      'a bad boot1 sector (boot0 reads it) 4 times: read 5, then boot1 runs', [r['tries'].get((0, 2)), hex(r['pc'])])
r = boot(nib, 'noise6', '--disk2-noise', '1', '5', '6', halt=None, limit=60000000)
check(r['pc'] != 0x0C04 and r['tries'].get((1, 5)) == 6 and
      any('A2BOOT: DISK II READ ERROR' in l for l in r['screen']),
      'a sector bad 6 times is read 6 times and given up: "A2BOOT: DISK II READ ERROR", no handoff',
      [r['tries'].get((1, 5)), r['screen'][-3:]])
r = boot(nib, 'noise5', '--disk2-noise', '1', '5', '5')
check(r['pc'] == 0x0C04 and r['tries'].get((1, 5)) == 6, 'bad 5 times: the sixth try is the last and it is enough')

print('a sector that is not there')
r = boot(nib, 'miss', '--disk2-miss', '1', '5', halt=None, limit=120000000)
check(r['pc'] != 0x0C04 and any('A2BOOT: DISK II READ ERROR' in l for l in r['screen']),
      'sector 5 of track 1 has no address field: boot1 gives up and says so', r['screen'][-3:])
r = boot(nib, 'missb1', '--disk2-miss', '0', '2', halt=None, limit=40000000)
check(r['pc'] < 0x0900 and not any('A2BOOT' in l for l in r['screen']),
      'boot1\'s own sector missing: boot0 keeps looking and never gives up (as the ROM does)', [hex(r['pc'])])
bad = bytearray(real)
bad[0:4] = b'XXXX'
r = boot(floppy(bytes(bad), 'nomark'), 'nomark', halt=None, limit=60000000)
check(r['pc'] != 0x0C04 and any('A2BOOT: NO STAGE 2' in l for l in r['screen']),
      'stage 2 without its "A2S2" mark is not entered: "A2BOOT: NO STAGE 2"', r['screen'][-3:])

print('stage 2 runs')
r = boot(nib, 'run', '--until', 'drive 1', halt=None, limit=200000000)
screen = ' '.join(r['screen'])
check('a2boot 1.0' in screen and 'booted from a Disk II: slot 6 drive 1' in screen,
      'stage 2 prints "booted from a Disk II: slot 6 drive 1"', r['screen'][:6])

print('check-a2boot-floppy: ' + ('FAIL' if fails else 'PASS'))
sys.exit(1 if fails else 0)
