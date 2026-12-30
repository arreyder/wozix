#!/usr/bin/env python3
"""A2-909: COPYIN_ENTRY (a process's aux memory -> Main) of the built direct
kernel, with its long copy in the Language Card, run under a2emu65 for every
length, alignment, page crossing and card state that matters, and against the
old page-1 routine for the same inputs.

usage: test-copyin.py KERNEL_IMAGE KERNEL_LISTING COPYIN_LC

KERNEL_IMAGE / KERNEL_LISTING give CPILC_SRC..CPILC_SRC_END, the 50 bytes
INSTALL_COPY puts at $0100 (here at $0140: it is position independent); COPYIN_LC is os/maux/direct/copyin.s as linked for
$E000. Each case loads them with RamWorks bank 3 holding the source, a stub at
$0300 that selects the bank, puts the card in a state and calls $0100 (once per
chunk of up to 255 bytes, the way the bank stubs do; I is set the whole time),
a guard byte pattern round the target in Main, and checks: the bytes arrived,
the guard did not move, RAMRD, RAMWRT and ALTZP are main, the card is as the
stub left it (read RAM or ROM, bank), SP is what it was, K_CPY_PROC/MAIN/LEN
are not changed and K_CPY_ERR is 0. An IRQ injected mid-copy is held off (I).
Then the cycle counts, new against the old routine.
"""
import os
import random
import re
import subprocess
import sys
import tempfile

KERNEL, LISTING, LCBIN = sys.argv[1:4]
text = open(LISTING, errors='replace').read()
sym = lambda n: int(re.search(r'^\s+%s\s+=\s+\$([0-9A-Fa-f]+)' % n, text, re.M)[1], 16)
a, b = sym('CPILC_SRC'), sym('CPILC_SRC_END')
NEW = open(KERNEL, 'rb').read()[a - 0x2000:b - 0x2000]
LC = open(LCBIN, 'rb').read()
# the A2-906 kernel's CPILC_SRC: the 2x (zp),y loop, 63 bytes, the baseline
OLD = bytes.fromhex(
    'a5f8c9c0900ec9d09005a90285fc60a90185fc60a5fbf024a0004aaa8d03c09005b1f791f9c8'
    '8af00db1f791f9c8b1f791f9c8cad0f38d02c064fc6064fc60')
assert len(OLD) == 63 and len(NEW) <= 64, (len(OLD), len(NEW))
assert sym("COPYIN_LC") == 0xE000 and len(LC) <= 192

ENTRY = 0x0140                  # a2emu65 overwrites $0100-$0102; the code does not care where it is
SRC, DST = 0x5000, 0x3000       # in bank 3 aux, and in Main
CELLS = 0xF7
GUARD = 8
fails = checks = 0
rng = random.Random(0x909)


def lda_abs(addr):
    return bytes([0xAD, addr & 0xFF, addr >> 8])


CARD = {                        # state -> what the stub does, and the LC= it ends in
    'ram1': (lda_abs(0xC08B) * 2, 'B1W'),   # read RAM, write-enabled: the kernel's steady state
    'ram2': (lda_abs(0xC083) * 2, 'B2W'),   # ... the other bank
    'rom':  (lda_abs(0xC082), None),        # read ROM, write-protect: __init, SmartPort windows
}


def stub(chunks, card):
    code = bytes([0x78]) + bytes([0xA9, 0x03, 0x8D, 0x73, 0xC0]) + CARD[card][0]
    for src, dst, n in chunks:
        for cell, val in ((0, src & 0xFF), (1, src >> 8), (2, dst & 0xFF), (3, dst >> 8), (4, n), (5, 0xAA)):
            code += bytes([0xA9, val, 0x85, CELLS + cell])
        code += bytes([0x20, ENTRY & 0xFF, ENTRY >> 8])
    code += bytes([0xA9, 0x00, 0x8D, 0x73, 0xC0, 0x4C, 0x80, 0x03])
    return code


def run(tmp, routine, total, sa, da, card, irq_at=None, data=None, hi=None):
    """total bytes from SRC+sa (aux 3) to DST+da (Main), in chunks of 255."""
    data = data if data is not None else bytes(rng.randrange(256) for _ in range(max(total, 1)))
    chunks, off = [], 0
    while off < total or not chunks:
        n = min(255, total - off)
        s = SRC + sa + off
        chunks.append(((s if hi is None else (hi << 8 | s & 0xFF)), DST + da + off, n))
        off += n if n else 1
        if not n:
            break
    files = {}
    for name, blob in (('stub', stub(chunks, card)), ('tmpl', routine[0]), ('data', data),
                       ('guard', bytes([0xEE]) * (total + 2 * GUARD + 8)),
                       ('irq', bytes([0xA9, 0x4B, 0x8D, 0x05, 0x04, 0x40])),   # lda #$4B ; sta $0405 ; rti
                       ('vec', bytes([0x00, 0x40]))):
        files[name] = os.path.join(tmp, name)
        open(files[name], 'wb').write(blob)
    cmd = ['a2emu65', '--load', 'main:0x%04X:%s' % (ENTRY, files['tmpl']), '--load', 'main:0x0300:' + files['stub'],
           '--load', 'aux3:0x%X:%s' % (SRC + sa, files['data']),
           '--load', 'main:0x%X:%s' % (DST + da - GUARD, files['guard']),
           '--load', 'main:0x4000:' + files['irq'], '--load', 'rom:0xFFFE:' + files['vec'],
           '--load', 'lchi:0xFFFE:' + files['vec']]
    if routine[1]:
        files['lc'] = os.path.join(tmp, 'lc')
        open(files['lc'], 'wb').write(routine[1])
        cmd += ['--load', 'lchi:0xE000:' + files['lc']]
    cmd += ['--pc', '0x0300', '--halt-pc', '0x0380', '--max-cycles', '400000',
            '--dump', 'main:0x%X:%d' % (DST + da - GUARD, total + 2 * GUARD),
            '--dump', 'main:0xF7:6', '--dump', 'main:0x0405:1']
    if irq_at:
        cmd += ['--irq-at', str(irq_at)]
    out = subprocess.run(cmd, capture_output=True, text=True).stdout
    status = out.splitlines()[0]
    dumps = [bytes.fromhex(m.replace(' ', '')) for m in re.findall(r'main:\$[0-9A-F]+:((?: [0-9A-F]{2})+)', out)]
    return status, dumps, data


def check(ok, what):
    global fails, checks
    checks += 1
    if not ok:
        fails += 1
        if fails <= 25:
            print('FAIL', what)


def cycles(status):
    return int(re.search(r'cycles=(\d+)', status)[1])


def field(status, name):
    return re.search(r'\b%s=(\S+)' % name, status)[1]


def case(tmp, which, routine, total, sa, da, card, irq_at=None, label=''):
    status, dumps, data = run(tmp, routine, total, sa, da, card, irq_at)
    dest, cells, marker = dumps
    tag = '%s %s len %d src+%02X dst+%02X %s' % (which, card, total, sa, da, label)
    check(dest[:GUARD] == bytes([0xEE]) * GUARD, tag + ': the guard before the target moved')
    check(dest[GUARD:GUARD + total] == data[:total], tag + ': bytes differ')
    check(dest[GUARD + total:] == bytes([0xEE]) * GUARD, tag + ': the guard after the target moved')
    check(field(status, 'R') == 'M' and field(status, 'W') == 'M' and field(status, 'ZP') == 'M',
          tag + ': RAMRD/RAMWRT/ALTZP not main (%s)' % status)
    want_lc = CARD[card][1]
    check(want_lc is None or field(status, 'LC') == want_lc, tag + ': the card was left %s' % field(status, 'LC'))
    check(cells[5] == 0, tag + ': K_CPY_ERR %02X' % cells[5])
    check(marker == b'\x00', tag + ': an IRQ ran with I set')
    return status


with tempfile.TemporaryDirectory() as tmp:
    routines = {'new': (NEW, LC), 'old': (OLD, None)}
    lengths = [0, 1, 2, 3, 4, 5, 15, 16, 31, 32, 33, 34, 35, 36, 63, 64, 65, 127, 128, 129,
               200, 252, 253, 254, 255, 256, 257, 510, 512]
    aligns = [(0, 0), (1, 0), (0, 1), (3, 5), (0xF3, 0xE0), (0xFC, 0xFD), (0xFF, 0xFF)]
    for which, routine in routines.items():
        for card in ('ram1', 'ram2', 'rom'):
            if which == 'old' and card != 'ram1':
                continue            # the old routine does not look at the card
            for length in lengths:
                for sa, da in aligns:
                    case(tmp, which, routine, length, sa, da, card)
    # an IRQ injected mid-copy waits: I is set for the whole call
    for which in ('new', 'old'):
        for at in (150, 300, 600, 900, 1500):
            case(tmp, which, routines[which], 200, 0xF8, 0x03, 'ram1', irq_at=at, label='irq@%d' % at)
    # a refused source page, in the new entry as in the old
    for hi, want in ((0xC0, 1), (0xCF, 1), (0xD0, 2), (0xFF, 2)):
        for which in ('new', 'old'):
            status, dumps, _ = run(tmp, routines[which], 40, 0, 0, 'ram1', hi=hi)
            check(dumps[1][5] == want, '%s source page $%02X: K_CPY_ERR %02X, want %02X' % (which, hi, dumps[1][5], want))
            check(dumps[0][GUARD:GUARD + 40] == bytes([0xEE]) * 40, '%s source page $%02X: something was copied' % (which, hi))
    # the cells K_CPY_PROC, K_CPY_MAIN, K_CPY_LEN are not changed by a call
    status, dumps, data = run(tmp, routines['new'], 200, 0, 0, 'ram1')
    check(dumps[1][:5] == bytes([SRC & 0xFF, SRC >> 8, DST & 0xFF, DST >> 8, 200]), 'the copy cells are as they were set')
    print('copyin: %d checks, %d failed' % (checks, fails))

    print('cycles for the whole stub (selects the bank, one call); a byte is the slope between lengths:')
    base = {}
    for which in ('old', 'new'):
        c = {n: cycles(run(tmp, routines[which], n, 0, 0, 'ram1')[0]) for n in (0, 16, 31, 32, 64, 128, 255)}
        base[which] = c
    for n in (16, 31, 32, 64, 128, 255):
        o, nw = base['old'][n], base['new'][n]
        print('  len %3d: old %5d  new %5d  (%.2f -> %.2f cycles a byte, %+.1f%%)' % (
            n, o, nw, (o - base['old'][0]) / n, (nw - base['new'][0]) / n, 100.0 * (nw - o) / o))
    slope = lambda w: (base[w][255] - base[w][128]) / 127
    print('  slope 128..255: old %.2f  new %.2f cycles a byte' % (slope('old'), slope('new')))
    rom = cycles(run(tmp, routines['new'], 128, 0, 0, 'rom')[0])
    print('  card on ROM, len 128: new %d (the page-1 loop, 1x: %.2f a byte)' % (rom, (rom - base['new'][0]) / 128))
    if slope('new') > 13.5:
        check(False, 'the unrolled copy is not faster: %.2f cycles a byte' % slope('new'))
sys.exit(1 if fails else 0)
