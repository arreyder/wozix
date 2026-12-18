#!/usr/bin/env python3
"""A2-876: mem's access routine, run for real in a2emu65.

The built mem.bin sits in aux bank 3 and runs as a process does (RAMRD,
RAMWRT and ALTZP on, interrupts enabled). Main memory, bank 3 and bank 5
hold different bytes at the same addresses, so each access shows which one
it reached. Afterwards the switches, stack pointer, interrupt flag, 80STORE
and everything it was not asked to write must be as before, and interrupts
must have been off for as long as ZP/stack were main's.

a2emu65 does not model 80STORE: $C018 is preloaded to read as "on", and the
trace is checked for the routine clearing it and setting it again.

usage: check-mem-access.py [mem.bin.elf]
"""
import os
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OWN, OTHER = 3, 5
DRIVER, RESULTS = 0x6000, 0x3000     # clear of every cell tested


def main():
    elf = sys.argv[1] if len(sys.argv) > 1 else os.path.join(
        ROOT, 'build/bin/maux-llvm/mem.bin.elf')
    image = elf[:-4]
    emu = shutil.which('a2emu65')
    nm = os.path.join(ROOT, 'toolchains/.install/llvm-mos-repaired/bin/llvm-nm')
    if not os.path.exists(elf) or not emu:
        print('check-mem-access: SKIP (needs a built mem.bin and a2emu65)')
        return 0
    sym = {}
    for line in subprocess.run([nm, elf], capture_output=True, text=True,
                               check=True).stdout.split('\n'):
        f = line.split()
        if len(f) == 3:
            sym[f[2]] = int(f[0], 16)

    code = []

    def lda_sta(v, addr):
        code.extend([0xA9, v & 255, 0x8D, addr & 255, addr >> 8])

    def sta(addr):
        code.extend([0x8D, addr & 255, addr >> 8])

    def lda(addr):
        code.extend([0xAD, addr & 255, addr >> 8])

    # become a process in bank OWN (the driver is loaded in both halves)
    lda_sta(OWN, 0xC073)
    for switch in (0xC003, 0xC005, 0xC009):
        sta(switch)
    code.extend([0xA2, 0xF0, 0x9A, 0x58])               # ldx #$f0, txs, cli
    results = []

    def access(name, main, bank, addr, write, value, want):
        lda_sta(addr & 255, sym['mx_addr'])
        lda_sta(addr >> 8, sym['mx_addr'] + 1)
        lda_sta(main, sym['mx_main'])
        lda_sta(bank, sym['mx_bank'])
        lda_sta(OWN, sym['mx_own'])
        lda_sta(write, sym['mx_write'])
        lda_sta(value, sym['mx_value'])
        f = sym['mx_access']
        code.extend([0x20, f & 255, f >> 8])
        sta(RESULTS + len(results))
        results.append((name, want))

    access('read main $1234', 1, OWN, 0x1234, 0, 0, 0x11)
    access('read main zero page', 1, OWN, 0x0050, 0, 0, 0x1A)
    access('read main $E100', 1, OWN, 0xE100, 0, 0, 0x1E)
    access('read bank 5 $1234', 0, OTHER, 0x1234, 0, 0, 0x55)
    access('write main $0400', 1, OWN, 0x0400, 1, 0xC1, 0xC1)
    access('write bank 5 $4000', 0, OTHER, 0x4000, 1, 0xC5, 0xC5)
    access('write main $0401', 1, OWN, 0x0401, 1, 0xC2, 0xC2)
    # state afterwards: own memory visible, own ZP, stack, I clear
    lda(0x1234)
    sta(RESULTS + len(results))
    results.append(('own $1234 after', 0x33))
    code.extend([0xA5, 0x50])                           # lda $50
    sta(RESULTS + len(results))
    results.append(('own zero page after', 0x3A))
    code.extend([0xBA, 0x8A])                           # tsx, txa
    sta(RESULTS + len(results))
    results.append(('stack pointer after', 0xF0))
    code.extend([0x08, 0x68, 0x29, 0x04])               # php, pla, and #4
    sta(RESULTS + len(results))
    results.append(('interrupt flag after', 0x00))
    halt = DRIVER + len(code)
    code.extend([0x4C, halt & 255, halt >> 8])

    # page 1 of main: the kernel's code, which the stub must leave alone
    kernel = bytes((i * 5 + 1) & 255 for i in range(0xC0))
    cells = [('main', 0xC018, 0x80), ('main', 0x1234, 0x11), ('aux%d' % OWN, 0x1234, 0x33),
             ('aux%d' % OTHER, 0x1234, 0x55), ('main', 0x0050, 0x1A),
             ('aux%d' % OWN, 0x0050, 0x3A), ('lchi', 0xE100, 0x1E),
             ('main', 0x0400, 0x00), ('main', 0x0401, 0x00),
             ('main', 0x4000, 0x14), ('aux%d' % OWN, 0x4000, 0x34),
             ('aux%d' % OTHER, 0x4000, 0x00),
             ('aux%d' % OWN, 0x0400, 0x30), ('aux%d' % OTHER, 0x0400, 0x50)]
    with tempfile.TemporaryDirectory() as tmp:
        def blob(name, data):
            path = os.path.join(tmp, name)
            with open(path, 'wb') as f:
                f.write(bytes(data))
            return path

        args = [emu, '--lc-ram',
                '--load', 'aux%d:0x0800:%s' % (OWN, image),
                '--load', 'main:0x%04X:%s' % (DRIVER, blob('d', code)),
                '--load', 'aux%d:0x%04X:%s' % (OWN, DRIVER, blob('d2', code)),
                '--load', 'main:0x0100:%s' % blob('k', kernel)]
        for i, (region, addr, value) in enumerate(cells):
            args += ['--load', '%s:0x%04X:%s' % (region, addr,
                                                 blob('c%d' % i, [value]))]
        dumps = [('aux%d' % OWN, RESULTS, len(results)), ('main', 0x0100, 0xC0),
                 ('main', 0x0050, 1)]
        dumps += [(r, a, 2 if a == 0x0400 else 1) for r, a, _ in cells
                  if a in (0x0400, 0x4000)]
        for region, addr, n in dumps:
            args += ['--dump', '%s:0x%04X:%d' % (region, addr, n)]
        args += ['--pc', '0x%04X' % DRIVER, '--halt-pc', '0x%04X' % halt,
                 '--max-cycles', '200000', '--trace']
        r = subprocess.run(args, capture_output=True, text=True)

    out = r.stdout
    if not re.search(r'(?m)^HALT=HALT_PC\b', out):
        raise SystemExit('check-mem-access: did not finish:\n' + out[-1500:])
    # "--dump" output follows the HALT line, in the order asked for
    after = out[out.index('\nHALT='):]
    blocks = []
    for line in after.split('\n'):
        m = re.match(r'(?:[a-z0-9]+:)?\$?([0-9A-Fa-f]{4}):((?: +[0-9A-Fa-f]{2})+)',
                     line.strip())
        if m:
            at, data = int(m.group(1), 16), bytes.fromhex(m.group(2))
            if blocks and blocks[-1][0] + len(blocks[-1][1]) == at:
                blocks[-1][1].extend(data)
            else:
                blocks.append([at, bytearray(data)])
    if len(blocks) < len(dumps):
        raise SystemExit('check-mem-access: cannot read the dumps:\n' + after[:1500])
    got = blocks[0][1]
    bad = []
    for i, (name, want) in enumerate(results):
        ok = (got[i] & 0x80) if want is None else got[i] == want
        if not ok:
            bad.append('%s: got $%02X, want %s' % (
                name, got[i], 'bit 7' if want is None else '$%02X' % want))
    page1 = bytes(blocks[1][1])
    # a2emu65 plants its own return sentinel just above its initial stack
    # pointer after loading: $0101-$0102 in older builds; today a 3-byte
    # frame at SP+1..SP+3 ($0184-$0186 with SP=$83).  A2-1698 reads SP off
    # the first trace line instead of assuming it; those bytes are the
    # emulator's, not the routine's (no traced instruction touches them).
    m0 = re.search(r'(?m)^\s*0\s+\$[0-9A-Fa-f]{4}\s.*\bSP=([0-9A-Fa-f]{2})', out)
    emu_sent = {1, 2}
    if m0:
        sp0 = int(m0.group(1), 16)
        emu_sent |= {(sp0 + k) & 0xFF for k in (1, 2, 3)}
    changed = [i for i in range(len(kernel))
               if i not in emu_sent and page1[i] != kernel[i]]
    if changed:
        first = changed[0]
        bad.append('main page 1 changed at $%04X' % (0x100 + first))
    if blocks[2][1][0] != 0x1A:
        bad.append('main zero page was written')
    after_want = {('main', 0x0400): [0xC1, 0xC2], ('main', 0x4000): [0x14],
                  ('aux%d' % OWN, 0x4000): [0x34],
                  ('aux%d' % OTHER, 0x4000): [0xC5],
                  ('aux%d' % OWN, 0x0400): [0x30, 0x00],
                  ('aux%d' % OTHER, 0x0400): [0x50, 0x00]}
    for (region, addr, n), block in zip(dumps[3:], blocks[3:]):
        want = after_want[(region, addr)]
        if list(block[1][:len(want)]) != want:
            bad.append('%s $%04X holds %s, want %s' % (
                region, addr, block[1].hex(), bytes(want).hex()))
    # interrupts off for the whole time ZP and stack are main's
    row = re.compile(r'^\s*\d+\s+\$([0-9A-F]{4})\s+(.{18})\s+A=.*? P=([0-9A-F]{2})')
    inside, exposed, windows, cleared, restored = False, 0, 0, 0, 0
    for line in out[:out.index('\nHALT=')].split('\n'):
        m = row.match(line)
        if not m:
            continue
        ins, p = m.group(2).strip().lower(), int(m.group(3), 16)
        if inside and not p & 4:
            exposed += 1
        cleared += ins == 'sta $c000' and not inside
        restored += ins == 'sta $c001' and not inside
        if ins == 'sta $c008':
            inside, windows = True, windows + 1
        elif ins == 'sta $c009' and int(m.group(1), 16) >= 0x0800:
            inside = False
    if windows != 7:
        bad.append('saw %d windows with main ZP, expected 7' % windows)
    if (cleared, restored) != (windows, windows):
        bad.append('80STORE cleared %d and restored %d times in %d accesses'
                   % (cleared, restored, windows))
    if exposed:
        bad.append('interrupts enabled for %d instructions with main ZP' % exposed)
    for b in bad:
        print('  BAD', b)
    print('  %d accesses, %d values checked' % (windows, len(results)))
    print('check-mem-access: ' + ('FAIL' if bad else 'PASS'))
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
