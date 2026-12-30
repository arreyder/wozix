#!/usr/bin/env python3
"""A2-890: COPYOUT_ENTRY (main -> a process bank) in the built direct kernel, run
under a2emu65 for every length, alignment and page crossing that matters.

usage: test-copyout.py KERNEL_IMAGE KBIND_INC [BASELINE_IMAGE]

Each case loads the flat kernel image at $2000, a stub at $0300 that selects
RamWorks bank 3 and calls COPYOUT_ENTRY, the K_CPY_* cells, a random source in
main memory and 0xEE in the target in bank 3, then checks: the bytes arrived,
the bytes round them did not move, RAMRD and RAMWRT are main again, K_CPY_ERR
is what the call promises. With BASELINE_IMAGE it also prints the cycle count of
the same call on the old kernel.
"""
import os
import random
import re
import subprocess
import sys
import tempfile

KERNEL, KBIND = sys.argv[1], sys.argv[2]
BASELINE = sys.argv[3] if len(sys.argv) > 3 else None
entry = int(re.search(r'K_COPYOUT_ENTRY\s*=\s*\$([0-9A-Fa-f]+)', open(KBIND).read())[1], 16)
CELLS = 0xF7                    # K_CPY_PROC, K_CPY_MAIN, K_CPY_LEN, K_CPY_ERR
STUB = bytes([0xA9, 0x03, 0x8D, 0x73, 0xC0,                    # lda #3 ; sta $C073
              0x20, entry & 0xFF, entry >> 8,                  # jsr COPYOUT_ENTRY
              0xA9, 0x00, 0x8D, 0x73, 0xC0,                    # lda #0 ; sta $C073
              0x4C, 0x80, 0x03])                               # jmp $0380 (halt)
SRC = 0x0900                    # a main buffer below the kernel
DST = 0x3000                    # the target page in bank 3
fails = checks = 0
rng = random.Random(0x890)


def run(kernel, tmp, length, src, dst, proc_hi=None, data=None):
    """One call; returns (status line, target dump, err cell)."""
    data = data if data is not None else bytes(rng.randrange(256) for _ in range(max(length, 1)))
    ph = (dst >> 8) if proc_hi is None else proc_hi
    cells = bytes([dst & 0xFF, ph, src & 0xFF, src >> 8, length & 0xFF, 0xAA])
    files = {}
    for name, blob in (('stub', STUB), ('cells', cells), ('data', data),
                       ('guard', bytes([0xEE]) * (length + 32))):
        files[name] = os.path.join(tmp, name)
        open(files[name], 'wb').write(blob)
    r = subprocess.run(
        ['a2emu65', '--load', 'main:0x2000:' + kernel, '--load', 'main:0x0300:' + files['stub'],
         '--load', 'main:0x%X:%s' % (CELLS, files['cells']), '--load', 'main:0x%X:%s' % (src, files['data']),
         '--load', 'aux3:0x%X:%s' % (dst - 8 if proc_hi is None else DST, files['guard']),
         '--pc', '0x0300', '--halt-pc', '0x0380', '--max-cycles', '200000',
         '--dump', 'aux3:0x%X:%d' % (dst - 8 if proc_hi is None else DST, length + 16),
         '--dump', 'main:0xFC:1'], capture_output=True, text=True)
    out = r.stdout
    status = out.splitlines()[0]
    dump = bytes.fromhex(re.search(r'aux3:\$[0-9A-F]+:((?: [0-9A-F]{2})+)', out)[1].replace(' ', ''))
    err = int(re.search(r'main:\$00FC: ([0-9A-F]{2})', out)[1], 16)
    return status, dump, err, data


def check(ok, what):
    global fails, checks
    checks += 1
    if not ok:
        fails += 1
        if fails <= 20:
            print('FAIL', what)


def cycles(status):
    return int(re.search(r'cycles=(\d+)', status)[1])


with tempfile.TemporaryDirectory() as tmp:
    lengths = [0, 1, 2, 3, 4, 5, 7, 8, 9, 11, 12, 15, 16, 17, 31, 32, 33, 63, 64, 65, 127, 128, 129,
               200, 252, 253, 254, 255]
    aligns = [(0, 0), (1, 0), (0, 1), (3, 5), (0xF3, 0xE0), (0xFC, 0xFD), (0xFF, 0xFF)]
    for length in lengths:
        for sa, da in aligns:
            src, dst = SRC + sa, DST + da
            status, dump, err, data = run(KERNEL, tmp, length, src, dst)
            tag = 'len %d src+%02X dst+%02X' % (length, sa, da)
            check('R=M W=M' in status, tag + ': RAMRD/RAMWRT back to main (%s)' % status)
            check(err == 0, tag + ': K_CPY_ERR %02X' % err)
            check(dump[:8] == bytes([0xEE]) * 8, tag + ': the 8 bytes before the target moved')
            check(dump[8:8 + length] == data[:length], tag + ': bytes differ')
            check(dump[8 + length:] == bytes([0xEE]) * 8, tag + ': the 8 bytes after the target moved')
    for hi, want in ((0xC0, 1), (0xC8, 1), (0xCF, 1), (0xD0, 2), (0xFF, 2)):
        status, dump, err, _ = run(KERNEL, tmp, 16, SRC, DST, proc_hi=hi)
        check(err == want, 'target page $%02X: K_CPY_ERR %02X, want %02X' % (hi, err, want))
        check('R=M W=M' in status, 'target page $%02X: RAMWRT main (%s)' % (hi, status))
        check(dump[:16] == bytes([0xEE]) * 16, 'target page $%02X: something was copied' % hi)
    print('copyout: %d checks, %d failed' % (checks, fails))
    if BASELINE:
        print('cycles for one call (the stub adds ~30):')
        for length in (16, 64, 128, 255):
            new = cycles(run(KERNEL, tmp, length, SRC, DST)[0])
            old = cycles(run(BASELINE, tmp, length, SRC, DST)[0])
            print('  len %3d: old %5d  new %5d  (%.1f -> %.1f cycles a byte)' % (
                length, old, new, (old - 30) / length, (new - 30) / length))
sys.exit(1 if fails else 0)
