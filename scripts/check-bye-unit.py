#!/usr/bin/env python3
"""A2-1294: `bye -u N` chain boot, end to end in the sim.c harness.

usage: check-bye-unit.py SIM CARDROM WORKDIR IMAGE ROOT [KERNEL LISTING]

With KERNEL and LISTING (the direct build's MAUXPLAY.SYSTEM and its
Merlin32 listing), the trampoline itself also runs alone in a2emu65:
entered with hostile softswitches (RamWorks bank 3, ALTZP/RAMRD/RAMWRT
aux, 80STORE on, LC RAM, INTCXROM on) and a fake SmartPort card, it must
read unit 1's block 0 into $0800, leave the handoff and reach $0801 with
IRQs masked, main RAM and ZP selected, RamWorks bank 0, the card's ROM
showing and X = slot * 16.

Boots the direct card (unit 1) to the shell, types `bye -u 2` with a
second SmartPort disk in --unit2, and checks the machine chain-boots
from unit 2: the boot info says slot 7 unit 2, no reset-vector jump was
taken (sim.c's --reboot hook counts those, and the trampoline enters
$0801 itself), the unit-2 volume's own /etc/issue is on the screen, and
stage 1 cleared the handoff ($03E0-$03E1 are zero in the final main-RAM
dump) -- so the following plain `bye` cold-starts unit 1 instead of
chaining to unit 2 again. Invalid units are the usage error (exit 2, the
machine stays up), and a bare `bye` is the unchanged unit-1 reboot.

The image is copied and only /etc/issue is replaced, so unit 2 is a
bootable volume whose boot block, /boot/a2boot and /boot/maux are the
same bytes; the marker is what tells the two boots apart."""
import os
import re
import shutil
import subprocess
import sys

SIM, ROM, W, IMAGE, ROOT = sys.argv[1:6]
KERNEL = sys.argv[6] if len(sys.argv) > 6 else None
LISTING = sys.argv[7] if len(sys.argv) > 7 else None
A2M = os.path.join(ROOT, 'build/tools/a2minix')
PROMPT = '$'
MARK2 = 'A2-1294 UNIT2 ISSUE'
fails = []


def run(img, *args, dump=None, max_cycles='700000000'):
    boot = os.path.join(W, 'bye-unit.boot')
    with open(img, 'rb') as f, open(boot, 'wb') as g:
        g.write(f.read(512))
    cmd = [SIM, boot, ROM, img, '--mockingboard', '--max', max_cycles]
    if dump:
        cmd += ['--dump', dump]
    cmd += list(args)
    r = subprocess.run(cmd, capture_output=True, timeout=1500)
    out = r.stdout.decode('latin-1')
    if r.returncode:
        raise SystemExit('sim failed: ' + r.stderr.decode('latin-1')[-500:])
    st = dict(re.findall(r'(\w+)=(\S+)', re.search(r'(?m)^STATE .*$', out)[0]))
    bi = bytes(int(x, 16) for x in
               re.search(r'(?m)^BOOTINFO((?: [0-9A-F]{2}){100})$',
                         out).group(1).split())
    return st, re.findall(r'(?m)^SCREEN +\d+\|(.*)$', out), bi


def steps(*commands):
    """Type each line when the one before it has printed its marker."""
    args, wait = [], PROMPT
    for i, c in enumerate(commands, 1):
        args += ['--on', wait, c + '; echo E""ND%d\\r' % i]
        wait = 'END%d' % i
    return args + ['--until', wait]


def check(ok, what, screen=()):
    print('  %s %s' % ('ok ' if ok else 'BAD', what))
    if not ok:
        fails.append(what)
        for line in screen:
            if line:
                print('      | ' + line)


def handoff(dump):
    with open(dump, 'rb') as f:
        data = f.read()
    return data[0x03E0:0x03E2]


print('the handoff: handoff.h and the applied kernel module agree')
hh = open(os.path.join(ROOT, 'os/maux/a2boot/handoff.h')).read()
km_path = os.path.join(ROOT, 'build/direct/maux/src/kernel/byeunit.s')
km = open(km_path).read() if os.path.exists(km_path) else ''
for name, hpat, kpat in (('address', r'#define BYE_HANDOFF\s+0x([0-9A-Fa-f]+)',
                          r'^HANDOFF\s+equ\s+\$([0-9A-Fa-f]+)'),
                         ('magic0', r'#define BYE_HANDOFF_M0\s+0x([0-9A-Fa-f]+)',
                          r'^HANDOFF_0\s+equ\s+\$([0-9A-Fa-f]+)'),
                         ('magic1', r'#define BYE_HANDOFF_M1\s+0x([0-9A-Fa-f]+)',
                          r'^HANDOFF_1\s+equ\s+\$([0-9A-Fa-f]+)')):
    a = re.search(hpat, hh, re.M)
    b = re.search(kpat, km, re.M)
    check(a and b and int(a.group(1), 16) == int(b.group(1), 16),
          '%s: header %s kernel %s' % (name, a and a.group(1), b and b.group(1)))

print('the trampoline alone (a2emu65): hostile softswitches in, clean at $0801')
if not shutil.which('a2emu65') or not KERNEL or not LISTING:
    print('  skip (needs a2emu65, KERNEL and LISTING)')
else:
    text = open(LISTING, errors='replace').read()

    def sym(n):
        m = re.search(r'^\s+' + n + r'\s+=\s+\$([0-9A-F]+)\s*$', text, re.M)
        return int(m.group(1), 16)
    chain, unit_cell, finish_cell = (sym('K_BYE_CHAIN'), sym('K_BYE_UNIT'),
                                     sym('K_BYE_FINISH'))
    kernel = open(KERNEL, 'rb').read()
    # A2-3037: the trampoline may live in the LSEG segment ($1300+), which
    # the direct image stages separately from the flat MAUXPLAY.SYSTEM.
    lseg_org = sym('LSEG_ORG')
    lseg_loads = []
    if chain >= lseg_org:
        lseg_path = os.path.join(os.path.dirname(KERNEL), 'MAUXPLAY_LSEG')
        if not os.path.exists(lseg_path):
            raise SystemExit('check-bye-unit: %s missing; cannot load LSEG '
                             'trampoline' % lseg_path)
        lsegf = os.path.join(W, 'bye-unit-lseg.bin')
        open(lsegf, 'wb').write(open(lseg_path, 'rb').read())
        for bank in ('main', 'aux0', 'aux3'):
            lseg_loads += ['--load', '%s:0x%04X:%s' % (bank, lseg_org, lsegf)]
    llvm = os.path.join(ROOT, 'toolchains/.install/llvm-mos-repaired/bin')
    fake = os.path.join(W, 'bye-unit-fakesp.bin')
    subprocess.run([llvm + '/mos-common-clang', '-mcpu=mos65c02', '-nostdlib',
                    '-T', os.path.join(ROOT, 'os/maux/a2boot/test/fakesp.ld'),
                    '-o', fake,
                    os.path.join(ROOT, 'os/maux/a2boot/test/fakesp.S')],
                   check=True)
    vol = bytes((i * 7 + 5) & 0xFF for i in range(512))
    # the hostile-state stub: RamWorks bank 3, ALTZP/RAMRD/RAMWRT aux,
    # 80STORE on, LC RAM, INTCXROM on, then the trampoline. It runs from
    # the same address in main, aux bank 0 and aux bank 3 (the kernel
    # image is copied to both aux banks), so the fetch survives every
    # switch the trampoline is about to undo.
    stub = (bytes([0xA9, 0x03, 0x8D, 0x73, 0xC0]) +          # bank 3
            bytes([0xA9, 0x00, 0x8D, 0x09, 0xC0, 0x8D, 0x03, 0xC0,
                   0x8D, 0x05, 0xC0, 0x8D, 0x01, 0xC0]) +      # ALTZP/RAM aux, 80STORE
            bytes([0xAD, 0x83, 0xC0, 0xAD, 0x83, 0xC0]) +      # LC RAM
            bytes([0xAD, 0x07, 0xC0]) +                        # INTCXROM on
            bytes([0x4C, chain & 0xFF, chain >> 8]))
    STUB = 0x0500
    blob = os.path.join(W, 'bye-unit-stub.bin')
    open(blob, 'wb').write(stub)
    volf = os.path.join(W, 'bye-unit-vol.bin')
    open(volf, 'wb').write(vol)
    kf = os.path.join(W, 'bye-unit-kernel.bin')
    open(kf, 'wb').write(kernel)
    bi = bytearray(0x40)
    bi[10] = 7                      # BI_SLOT
    bi[12], bi[13] = 0x23, 0xC7     # BI_SP_ENTRY
    bif = os.path.join(W, 'bye-unit-bi.bin')
    open(bif, 'wb').write(bytes(bi))
    cells = bytearray(3)
    cells[0] = 1                    # K_BYE_UNIT
    cells[1] = chain & 0xFF         # K_BYE_FINISH
    cells[2] = chain >> 8
    cf = os.path.join(W, 'bye-unit-cells.bin')
    open(cf, 'wb').write(bytes(cells))
    args = ['a2emu65'] + lseg_loads + [
            '--load', 'main:0x2000:' + kf, '--load', 'aux0:0x2000:' + kf,
            '--load', 'aux3:0x2000:' + kf,
            '--load', 'main:0x%04X:%s' % (STUB, blob),
            '--load', 'aux0:0x%04X:%s' % (STUB, blob),
            '--load', 'aux3:0x%04X:%s' % (STUB, blob),
            '--load', 'main:0xC700:' + fake,
            '--load', 'main:0x0300:' + bif,
            '--load', 'main:0x%04X:%s' % (unit_cell, cf),
            '--load', 'aux2:0x4000:' + volf,
            '--dump', 'main:0x0800:512', '--dump', 'main:0x03E0:3',
            '--pc', '0x%04X' % STUB, '--halt-pc', '0x0801',
            '--max-cycles', '2000000']
    r = subprocess.run(args, capture_output=True, text=True, timeout=120)
    end = re.search(r'(?m)^HALT=(\S+) .* PC=\$([0-9A-F]{4}) .*P=\$([0-9A-F]{2}) '
                    r'R=(\w) W=(\w) ZP=(\w) LC=(\S+) B=\$([0-9A-F]{2})',
                    r.stdout)
    mem = {}
    for m in re.finditer(r'(?m)^(\w+):\$([0-9A-F]{4}):((?: [0-9A-F]{2})+)',
                         r.stdout):
        mem[m.group(1), int(m.group(2), 16)] = bytes.fromhex(m.group(3))
    check(end and end.group(1) == 'HALT_PC' and int(end.group(2), 16) == 0x0801,
          'reaches the boot block at $0801 (%s)' %
          (end.group(1) if end else 'no halt'), )
    check(mem.get(('main', 0x0800)) == vol, 'unit 1 block 0 is in $0800')
    check(mem.get(('main', 0x03E0)) == bytes([0x42, 0x59, 1]),
          'the handoff is magic+unit 1 (%s)' %
          (mem.get(('main', 0x03E0), b'').hex(),))
    if end:
        _, pc, p, rd, wr, zp, lc, bank = end.groups()
        check(rd == 'M' and wr == 'M' and zp == 'M' and bank == '00',
              'main RAM and ZP selected, RamWorks bank 0 (R=%s W=%s ZP=%s B=%s)'
              % (rd, wr, zp, bank))
        check(lc.startswith('RO'), 'ROM at $D000 (LC=%s)' % lc)
        check(int(p, 16) & 4, 'IRQs masked (P=$%s)' % p)
        x = re.search(r'(?m)^HALT=.* X=\$([0-9A-F]{2}) ', r.stdout)
        check(x and x.group(1) == '70', 'X = slot * 16 (%s)' %
              (x.group(1) if x else '?'))

print('unit 2: a copy of the card with its own /etc/issue')
img2 = os.path.join(W, 'unit2.hdv')
shutil.copyfile(IMAGE, img2)
issue = subprocess.run([A2M, 'cat', img2, '/etc/issue'],
                       capture_output=True, check=True).stdout
marker = bytes(c | 0x80 for c in MARK2.encode()) + b'\x8D'
issue_path = os.path.join(W, 'unit2.issue')
with open(issue_path, 'wb') as f:
    f.write(issue + marker)
subprocess.run([A2M, 'rm', img2, '/etc/issue'], check=True)
subprocess.run([A2M, 'put', img2, issue_path, '/etc/issue', '--mode', '0644'],
               check=True)

print('bye -u 2: the chain boot')
dump = os.path.join(W, 'bye-unit-chain.bin')
st, sc, bi = run(IMAGE, '--unit2', img2, '--unit2-rw', dump=dump,
                 *['--on', PROMPT, 'bye -u 2\\r',
                   '--on', MARK2, 'echo CHAINED; echo E""ND1\\r',
                   '--until', 'END1'])
check('CHAINED' in sc and any(MARK2 in l for l in sc),
      "unit 2's /etc/issue is on the screen and the shell answers", sc)
check(bi[0:4] == b'A2BI' and bi[10] == 7 and bi[11] == 2,
      'the final boot info is slot %d unit %d' % (bi[10], bi[11]), sc)
check(st['rebooted'] == '0',
      'no reset-vector jump: the trampoline entered the boot block', sc)
check(handoff(dump) == b'\x00\x00',
      'stage 1 consumed the handoff (main $03E0-$03E1 clear)')

print('a plain bye after it: the cold start is unit 1 again')
dump = os.path.join(W, 'bye-unit-fallback.bin')
st, sc, bi = run(IMAGE, '--unit2', img2, '--unit2-rw', '--reboot',
                 '--settle', '150000000',
                 dump=dump,
                 *['--on', PROMPT, 'bye -u 2\\r',
                   '--on', PROMPT, 'bye\\r',
                   '--on', PROMPT, 'echo AFTER; echo E""ND2\\r',
                   '--until', 'END2'])
check('AFTER' in sc and st['rebooted'] == '1',
      'the card boots again (one reset-vector jump)', sc)
check(bi[10] == 7 and bi[11] == 1,
      'the cold start boots slot %d unit %d, not the stale handoff'
      % (bi[10], bi[11]), sc)
check(handoff(dump) == b'\x00\x00', 'the handoff is still clear')

print('bye -u with a bad operand: usage, exit 2, the machine stays up')
st, sc, bi = run(IMAGE, *steps('bye -u 9; echo S=$?',
                               'bye -u; echo T=$?',
                               'echo STILL1'))
check('S=2' in sc and 'T=2' in sc, 'both exits are 2', sc)
check(any('usage: bye' in l for l in sc), 'the usage line is printed', sc)
check(st['rebooted'] == '0' and bi[11] == 1,
      'no reboot: still slot %d unit %d' % (bi[10], bi[11]), sc)

print('check-bye-unit: ' + ('FAIL' if fails else 'PASS'))
sys.exit(1 if fails else 0)
