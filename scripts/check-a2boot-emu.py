#!/usr/bin/env python3
"""A2-878: boot the a2boot volume in a2emu65, to the stub kernel.

The volume's boot block is loaded at $0800 and entered as a card's ROM would
(X = $70). A stand-in SmartPort in slot 7 (os/maux/a2boot/test/fakesp.S)
serves sectors from the volume preloaded in aux banks. With no key pressed,
a2boot must count down, load /boot/maux and enter it with the promised state.

usage: check-a2boot-emu.py [VOLUME]
"""
import os
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
B = os.path.join(ROOT, 'build/a2boot')
LLVM = os.path.join(ROOT, 'toolchains/.install/llvm-mos-repaired/bin')
DRIVER = 0x0220
BANK0, PER_BANK = 2, 64         # as fakesp.S
PARK = 62                       # A2K_PARK_BANK(64); A2-2094 stages from $0800


def main():
    vol = sys.argv[1] if len(sys.argv) > 1 else os.path.join(
        ROOT, 'build/disks/a2boot-phase-a.hdv')
    emu = shutil.which('a2emu65')
    if not os.path.exists(vol) or not emu:
        print('check-a2boot-emu: SKIP (needs a built volume and a2emu65)')
        return 0
    image = open(vol, 'rb').read()
    nm = subprocess.run([LLVM + '/llvm-nm', os.path.join(B, 'stub.bin.elf')],
                        capture_output=True, text=True, check=True).stdout
    halt = int(re.search(r'(?m)^([0-9a-f]+) \w stub_halt$', nm).group(1), 16)
    stub = open(os.path.join(B, 'stub.main'), 'rb').read()
    auxseg = open(os.path.join(B, 'aux.seg'), 'rb').read()
    lc1seg = open(os.path.join(B, 'lc1.seg'), 'rb').read()

    with tempfile.TemporaryDirectory() as tmp:
        def blob(name, data):
            path = os.path.join(tmp, name)
            with open(path, 'wb') as f:
                f.write(bytes(data))
            return path

        rom = os.path.join(tmp, 'fakesp.bin')
        subprocess.run(
            [LLVM + '/mos-common-clang', '-mcpu=mos65c02', '-nostdlib', '-T',
             os.path.join(ROOT, 'os/maux/a2boot/test/fakesp.ld'), '-o', rom,
             os.path.join(ROOT, 'os/maux/a2boot/test/fakesp.S')], check=True)
        base = [emu,
                '--load', 'main:0x0800:' + blob('boot', image[:512]),
                '--load', 'main:0xC700:' + rom,
                '--load', 'rom:0xFBB3:' + blob('id', [0x06]),
                '--load', 'rom:0xFBC0:' + blob('id2', [0xE0]),
                # ldx #$70, jmp $0801
                '--load', 'main:0x%04X:%s' % (DRIVER, blob(
                    'drv', [0xA2, 0x70, 0x4C, 0x01, 0x08]))]
        chunk = PER_BANK * 512
        for i in range((len(image) + chunk - 1) // chunk):
            base += ['--load', 'aux%d:0x4000:%s' % (
                BANK0 + i, blob('c%d' % i, image[i * chunk:(i + 1) * chunk]))]
        # a few of the banks whose page $40 the memory test borrowed
        spot = [5, 9, 17, 33]
        dumps = [('main', 0x0300, 100), ('main', 0x03E0, 3),
                 ('main', 0x0C00, 4),
                 ('main', 0x0400, 1024),
                 ('main', 0x0052, 4),
                 ('aux0', 0x0400, 1024), ('main', 0x2000, len(stub)),
                 ('aux1', 0x4000, len(auxseg)), ('lcb1', 0xD000, len(lc1seg)),
                 # A2-2094: the park bank (A2K_PARK_BANK(64) = 62) -- the
                 # staged MAIN segment must sit at $0800, never $0200-$07FF.
                 ('aux%d' % PARK, 0x0200, 0x600),
                 ('aux%d' % PARK, 0x0800, len(stub))]
        dumps += [('aux%d' % b, 0x4000, 256) for b in spot]

        def launch(handoff=None, max_cycles=60000000):
            args = list(base)
            if handoff is not None:
                args += ['--load', 'main:0x03E0:' + blob('handoff', handoff)]
            for d in dumps:
                args += ['--dump', '%s:0x%04X:%d' % d]
            args += ['--pc', '0x%04X' % DRIVER, '--halt-pc', '0x%04X' % halt,
                     '--max-cycles', str(max_cycles)]
            r = subprocess.run(args, capture_output=True, text=True,
                               timeout=600)
            out = r.stdout
            end = re.search(r'(?m)^HALT=(\S+) cycles=(\d+) .*P=\$([0-9A-F]{2}) '
                            r'R=(\w) W=(\w) ZP=(\w) LC=(\S+) B=\$([0-9A-F]{2})',
                            out)
            mem = {}
            for m in re.finditer(
                    r'(?m)^(\w+):\$([0-9A-F]{4}):((?: [0-9A-F]{2})+)', out):
                mem[m.group(1), int(m.group(2), 16)] = bytes.fromhex(m.group(3))
            if not end or len(mem) < len(dumps):
                raise SystemExit('check-a2boot-emu: a2emu65 failed:\n' +
                                 out[-2000:] + r.stderr[-1000:])
            return out, end, mem

        # the runs must happen while the blobs are still on disk: the
        # temporary directory is gone once this block exits
        out, end, mem = launch()
        handoffs = {}
        for hname, hbytes in (('magic+unit 1', bytes([0x42, 0x59, 1])),
                              ('unit 0', bytes([0x42, 0x59, 0])),
                              ('unit 9', bytes([0x42, 0x59, 9])),
                              ('bad magic', bytes([0x41, 0x59, 2]))):
            handoffs[hname] = launch(handoff=hbytes)
        noraise = launch(handoff=bytes([0x42, 0x59, 2]), max_cycles=2000000)

    bad = []

    def screen(cols, mem):
        main_, aux = mem['main', 0x0400], mem['aux0', 0x0400]
        lines = []
        for row in range(24):
            base = (row % 8) * 128 + (row // 8) * 40
            if cols == 80:
                cells = [(aux if c % 2 == 0 else main_)[base + c // 2]
                         for c in range(80)]
            else:
                cells = main_[base:base + 40]
            lines.append(''.join(chr(c & 0x7F) if c & 0x7F >= 32 else ' '
                                 for c in cells).rstrip())
        return lines

    bi = mem['main', 0x0300]
    lines = screen(bi[19], mem)
    text = '\n'.join(lines)
    status, cycles, p, rd, wr, zp, lc, bank = end.groups()
    if status != 'HALT_PC':
        bad.append('did not reach the stub (%s)' % status)
    if (rd, wr, zp, bank) != ('M', 'M', 'M', '00') or not int(p, 16) & 4 \
            or int(p, 16) & 8:
        bad.append('entry state: R=%s W=%s ZP=%s B=%s P=%s' % (rd, wr, zp,
                                                             bank, p))
    if not lc.startswith('RO'):
        bad.append('entry state: ROM not selected (LC=%s)' % lc)
    want = {'magic': (bi[0:4], b'A2BI'), 'version': (bi[4], 1),
            'length': (bi[5], 100), 'cpu': (bi[6], 1), 'machine': (bi[7], 2),
            'hardware': (bi[8], 0x0F), 'banks': (bi[9], 64),
            'slot': (bi[10], 7), 'unit': (bi[11], 1),
            'smartport entry': (bi[12:14], b'\x23\xc7'),
            'block entry': (bi[14:16], b'\x20\xc7'),
            'fs start': (bi[16:19], b'\0\0\0'), 'cols': (bi[19], 80),
            'flags': (bi[20], 0), 'baud code': (bi[21], 14),
            'baud': (bi[22:26], (9600).to_bytes(4, 'little')),
            'slot map': (bi[26:34], bytes([0, 0, 0, 6, 0, 0, 0, 1])),
            'kernel': (bi[34], 0), 'bad bank': (bi[35], 0),
            'cmdline': (bi[36], 0)}
    for name, (got, exp) in want.items():
        if got != exp:
            bad.append('boot-info %s is %r, want %r' % (name, got, exp))
    for line in ('a2boot 1.0', '//e enhanced, 65C02, 80 col',
                 'RAM 4096 KiB aux (64 banks), LC ok', 'memtest ok',
                 'slots: 7:smartport*', 'root: minix v2, slot 7 unit 1',
                 ' 1  /boot/maux (default)', 'loading /boot/maux... ok',
                 'MAUX STUB RUNNING'):
        if line not in text:
            bad.append('screen lacks %r' % line)
    # A2-1108/A2-4230: the placement plane, published by jump_kernel: $52
    # the live bulk bank, $53 the tmpfs, $54 the VFS, $55 the dedicated KEXT
    # bank -- 63/61/63/60 of 64 banks here.
    if mem['main', 0x0052] != bytes([63, 61, 63, 60]):
        bad.append('placement zero page is %s, want 63/61/63/60' %
                   mem['main', 0x0052].hex())
    if mem['main', 0x2000] != stub:
        bad.append('main segment differs from the image')
    if mem['aux1', 0x4000] != auxseg:
        bad.append('aux segment differs from the image')
    if mem['lcb1', 0xD000] != lc1seg:
        bad.append('LC bank 1 segment differs from the image')
    for b in spot:
        at = (b - BANK0) * PER_BANK * 512
        if mem['aux%d' % b, 0x4000] != image[at:at + 256]:
            bad.append('bank %d was not restored after the memory test' % b)

    # A2-2094: the parked MAIN segment must be staged at $0800 in the park
    # bank so the loader's banked write never lands in the text window
    # $0200-$07FF -- the window a write-snooping card mirrors to the text
    # page (A2-2086).  The phase-A stub is code + zero padding, so the
    # discriminating bytes are the nonzero code prefix at the staging base:
    # pre-fix it sits at $0200 (in the window), post-fix at $0800.
    if mem['aux%d' % PARK, 0x0800][:len(stub)] != stub:
        bad.append('the MAIN segment is not parked at $0800 in bank %d' % PARK)
    if mem['aux%d' % PARK, 0x0200][:0x100] == stub[:0x100]:
        bad.append('the parked MAIN code still lands at $0200 in bank %d' % PARK)

    # A2-1294: the `bye -u N` handoff. stage 1 (stage1.S) reads $03E0-$03E2
    # at entry: magic $42 $59 and a unit 1..8 select the unit for every
    # read of that boot and land in BI_UNIT (stage 2 and the kernel's root
    # mount follow it); anything else is unit 1; the magic is cleared
    # either way, so the next Ctrl-Reset -- the card ROM loads unit 1 --
    # is a unit-1 boot.
    print('handoff (A2-1294)')
    for name, (_, _, m) in handoffs.items():
        b = m['main', 0x0300]
        stage2 = m['main', 0x0C00][:4] == b'A2S2'
        if b[11] != 1 or not stage2 or m['main', 0x03E0][:2] != b'\0\0':
            bad.append('handoff %s: BI_UNIT=%d stage2=%s magic=%s' %
                       (name, b[11], stage2, m['main', 0x03E0][:2].hex()))
    # a valid unit with nothing behind it: fakesp serves unit 1 only, so
    # stage 1's read of unit 2 fails at the loader's own message and the
    # boot stops there instead of falling back -- and the magic is still
    # cleared on the way out.
    out, _, m = noraise
    if m['main', 0x03E0][:2] != b'\0\0':
        bad.append('failed unit-2 read: magic not cleared')
    if m['main', 0x0C00][:4] == b'A2S2':
        bad.append('failed unit-2 read: stage 2 loaded anyway')
    if not any('A2BOOT: READ ERROR' in r for r in screen(40, m)):
        bad.append('unit 2 with no volume: no READ ERROR on the screen')
    print('  stage 1 honours the handoff unit, falls back to 1, and clears')
    print('  stub reached after %s cycles; screen:' % cycles)
    for line in lines:
        if line:
            print('    | ' + line)
    for x in bad:
        print('  BAD', x)
    print('check-a2boot-emu: ' + ('FAIL' if bad else 'PASS'))
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
