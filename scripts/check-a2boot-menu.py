#!/usr/bin/env python3
"""A2-878: a2boot's menu, options and failure paths, typed into the test
harness os/maux/a2boot/test/sim.c (a2emu65 cannot type).

usage: check-a2boot-menu.py SIM FAKESP WORKDIR   (volumes in WORKDIR, built by
scripts/test-a2boot.sh: full.hdv, cmdline.hdv, optout.hdv, noold.hdv, badk.hdv,
small.hdv, w128.hdv)
"""
import os
import re
import subprocess
import sys

SIM, ROM, W = sys.argv[1:4]
fails = []
OK_TEXT = 'MAUX STUB RUNNING'
OLD_TEXT = 'MAUX STUB (old) RUNNING'
DOWN = 'booting 1 in'


def run(vol, *args, boot=None, rom=None):
    if not boot:
        boot = os.path.join(W, vol + '.boot')
        with open(os.path.join(W, vol), 'rb') as f, open(boot, 'wb') as g:
            g.write(f.read(512))
    r = subprocess.run([SIM, boot, rom or ROM, os.path.join(W, vol), *args],
                       capture_output=True, text=True, timeout=300)
    if r.returncode:
        raise SystemExit('sim failed: ' + r.stderr)
    st = dict(re.findall(r'(\w+)=(\S+)', r.stdout.split('\n')[0]))
    bi = bytes.fromhex(re.search(r'(?m)^BOOTINFO(.*)$', r.stdout)[1])
    screen = re.findall(r'(?m)^SCREEN +\d+\|(.*)$', r.stdout)
    return st, bi, '\n'.join(screen)


def check(ok, what, screen=''):
    print('  %s %s' % ('ok ' if ok else 'BAD', what))
    if not ok:
        fails.append(what)
        for line in screen.split('\n'):
            if line:
                print('      | ' + line)


def cmdline(bi):
    return bi[36:100].split(b'\0')[0].decode()


def handed_over(st, bi):
    """Booted: boot-info written and the promised memory state."""
    return (bi[:4] == b'A2BI' and st['pc'] == '3F00' and st['rd'] == '0' and
            st['wr'] == '0' and st['zp'] == '0' and st['bank'] == '0' and
            st['80store'] == '0')


st, bi, sc = run('full.hdv', '--until', OK_TEXT)
check(handed_over(st, bi) and bi[34] == 0 and bi[19] == 80 and bi[20] == 0 and
      OK_TEXT in sc, 'no key: /boot/maux after the countdown', sc)
waited = int(st['cycles'])
st, bi, sc = run('full.hdv', '--on', DOWN, '1', '--until', OK_TEXT)
took = waited - int(st['cycles'])
check(handed_over(st, bi) and bi[34] == 0, '1 boots at once', sc)
check(2.8e6 < took < 3.4e6, 'the countdown is about 3 s (%d cycles)' % took)
st, bi, sc = run('full.hdv', '--on', DOWN, r'\r', '--until', OK_TEXT)
check(handed_over(st, bi) and bi[34] == 0, 'Return boots the default', sc)
st, bi, sc = run('full.hdv', '--on', DOWN, '2', '--until', OLD_TEXT)
check(handed_over(st, bi) and bi[34] == 1 and OLD_TEXT in sc,
      '2 boots /boot/maux.old', sc)

st, bi, sc = run('full.hdv', '--on', DOWN, 'x', '--on', 'o options', 'o',
                 '--on', 'opts> ', r'cols=40 singlx\be baud=19200\r',
                 '--on', 'o options', '1', '--until', OK_TEXT)
check(handed_over(st, bi) and st['cols'] == '40' and bi[19] == 40 and
      bi[20] == 0x01 and bi[21] == 15 and
      bi[22:26] == (19200).to_bytes(4, 'little') and
      cmdline(bi) == 'cols=40 single baud=19200',
      'menu: typed options, backspace, 40 columns: %r' % cmdline(bi), sc)
st, bi, sc = run('full.hdv', '--on', DOWN, 'x', '--on', 'o options', 'o',
                 '--on', 'opts> ', r'quiet\e', '--on', 'o options', '1',
                 '--until', OK_TEXT)
check(handed_over(st, bi) and bi[20] == 0 and cmdline(bi) == '' and
      st['cols'] == '80', 'Escape drops the edit', sc)
st, bi, sc = run('full.hdv', '--on', DOWN, 'x', '--on', 'o options', 'r')
check(st['rebooted'] == '1', 'r reboots through the reset vector', sc)

st, bi, sc = run('cmdline.hdv', '--until', OK_TEXT)
optst, optbi, optsc = run('optout.hdv', '--until', OK_TEXT)
check(handed_over(optst, optbi) and optbi[20] & 0x10 and
      cmdline(optbi) == 'timer=off nodrv=mouse,ssc',
      'timer flag and driver list pass in boot info', optsc)
check(handed_over(st, bi) and st['cols'] == '40' and bi[19] == 40 and
      bi[20] == 0x0A and bi[21] == 6 and
      cmdline(bi) == 'cols=40 quiet console=serial baud=300',
      '/boot/cmdline sets the defaults: %r' % cmdline(bi), sc)

st, bi, sc = run('noold.hdv', '--on', DOWN, '2', '--until', 'not found')
check('loading /boot/maux.old... not found' in sc and bi[:4] != b'A2BI',
      'a missing maux.old is reported', sc)
st, bi, sc = run('noold.hdv', '--on', DOWN, '2', '--on', 'not found', ' ',
                 '--on', 'o options', '1', '--until', OK_TEXT)
check(handed_over(st, bi), 'and the menu still boots /boot/maux', sc)
st, bi, sc = run('badk.hdv', '--until', 'not a kernel image')
check('not a kernel image' in sc and bi[:4] != b'A2BI',
      'a damaged kernel is refused', sc)

# a kernel that covers all of a2boot: its segments wait in aux memory and the
# page-1 stub moves them over the loader
mem = os.path.join(W, 'mem.bin')
st, bi, sc = run('low.hdv', '--until', OK_TEXT, '--dump', mem)
data = open(mem, 'rb').read() if os.path.exists(mem) else bytes(0xC000)
check(handed_over(st, bi) and OK_TEXT in sc, 'a 46 KiB kernel boots', sc)
for name, addr in (('low', 0x0800), ('stub', 0x2000), ('high', 0x5000)):
    want = open(os.path.join(W, name + '.seg'), 'rb').read()
    got = data[addr:addr + len(want)]
    check(got == want, '%s segment: $%04X-$%04X as in the image'
          % (name, addr, addr + len(want) - 1))

st, bi, sc = run('full.hdv', '--until', 'NO STAGE 2',
                 boot=os.path.join(os.path.dirname(W), 'a2boot', 'stage1.bin'),
                 )
check('A2BOOT: NO STAGE 2' in sc, 'a boot block never installed says so', sc)
blank = os.path.join(W, 'blank.rom')
open(blank, 'wb').write(bytes(256))
st, bi, sc = run('full.hdv', '--until', 'NOT A SMARTPORT', rom=blank)
check('A2BOOT: NOT A SMARTPORT' in sc, 'another kind of card is refused', sc)

st, bi, sc = run('small.hdv', '--banks', '8', '--until', OK_TEXT)
check(handed_over(st, bi) and bi[9] == 8 and
      'RAM 512 KiB aux (8 banks)' in sc, 'an 8-bank RamWorks', sc)
st, bi, sc = run('full.hdv', '--banks', '128', '--until', OK_TEXT)
check(handed_over(st, bi) and bi[9] == 128 and 'RAM 8192 KiB' in sc,
      '128 banks', sc)
st, bi, sc = run('full.hdv', '--stuck', '40', '--until', OK_TEXT)
check('memtest FAILED in bank 40' in sc and bi[35] == 41 and
      not bi[8] & 0x08 and handed_over(st, bi),
      'a stuck bit is found, reported and passed on', sc)
st, bi, sc = run('full.hdv', '--banks', '0', '--on', DOWN, '1',
                 '--until', '4 banks')
check(st['cols'] == '40' and '4 banks' in sc and
      bi[9] == 0 and not bi[8] & 0x03,
      'no aux memory: 40 columns, and says why it cannot boot', sc)
st, bi, sc = run('full.hdv', '--banks', '3', '--on', DOWN, '1',
                 '--until', '4 banks')
check('RAM 192 KiB aux (3 banks)' in sc and '4 banks' in sc and
      bi[9] == 3 and not handed_over(st, bi),
      '3 banks: refused with the count it needs', sc)

# P6.10: a universal card's one-bank default is /boot/wozix128 when the
# volume carries it; the 2 choice and RamWorks machines are not diverted.
W128_TEXT = 'WOZ128 STUB RUNNING'
st, bi, sc = run('w128.hdv', '--banks', '1', '--until', W128_TEXT)
check(handed_over(st, bi) and bi[34] == 2 and W128_TEXT in sc,
      'one aux bank: the default boots /boot/wozix128', sc)
st, bi, sc = run('w128.hdv', '--banks', '1', '--on', DOWN, '1', '--until', W128_TEXT)
check(handed_over(st, bi) and bi[34] == 2 and W128_TEXT in sc,
      'one aux bank: 1 is the default, same kernel', sc)
st, bi, sc = run('w128.hdv', '--banks', '1', '--on', DOWN, '2', '--until', '4 banks')
check('loading /boot/maux.old... 4 banks' in sc and W128_TEXT not in sc and
      bi[:4] != b'A2BI', 'one aux bank: 2 still asks for /boot/maux.old', sc)
st, bi, sc = run('full.hdv', '--banks', '1', '--until', '4 banks')
check('loading /boot/maux... 4 banks' in sc and W128_TEXT not in sc and
      bi[:4] != b'A2BI',
      'one aux bank without the file: falls back to /boot/maux', sc)
st, bi, sc = run('w128.hdv', '--banks', '4', '--until', OK_TEXT)
check(handed_over(st, bi) and bi[34] == 0 and OK_TEXT in sc,
      'four banks: the default stays /boot/maux', sc)
st, bi, sc = run('full.hdv', '--banks', '4', '--until', OK_TEXT)
check(handed_over(st, bi) and bi[34] == 0 and OK_TEXT in sc,
      'four banks without the file: unchanged', sc)

st, bi, sc = run('full.hdv', '--nmos', '--until', 'needs a 65C02')
check('maux needs a 65C02' in sc, 'an NMOS 6502 is told', sc)

print('check-a2boot-menu: ' + ('FAIL' if fails else 'PASS'))
sys.exit(1 if fails else 0)
