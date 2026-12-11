#!/usr/bin/env python3
"""A2-872: the cutover's scratch copy must verify itself.

SYS_CUTOVER loads CSEG to a bank-1 $D000 scratch and moves five absolute
operands from $E0xx to $D0xx before running it there. A stale site or page byte
refuses the image or hangs the cutover (A2-798). a2emu65 runs the built
kernel's own patching instructions, then CSEG's verify block from the scratch:
it must reach the copy, and the jsr CSEG_DEC1 operand must have moved too.

usage: check-cseg-verify.py [--build DIR]
"""
import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ORG, KSEG_AT, SCRATCH, DELTA, DRIVER = 0x2000, 0xD400, 0xD000, 0x1000, 0x0300


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--build', default=os.path.join(
        ROOT, 'third_party/src/maux-patched/build'))
    a = ap.parse_args()
    flat = os.path.join(a.build, 'MAUXPLAY.SYSTEM')
    cseg = os.path.join(a.build, 'MAUXPLAY_CSEG')
    kseg = os.path.join(a.build, 'MAUXPLAY_KSEG')
    emu = shutil.which('a2emu65')
    if not all(map(os.path.exists, (flat, cseg, kseg))) or not emu:
        print('check-cseg-verify: SKIP (needs a built kernel and a2emu65)')
        return 0
    listing = open(flat + '_Output.txt', errors='replace').read()
    kcode = open(kseg, 'rb').read()

    def value(name):
        m = re.search(r'(?m)^\s+%s\s+=\s+\$([0-9A-F]{4})\b' % name, listing)
        if not m:
            raise SystemExit('check-cseg-verify: %s not in the listing' % name)
        return int(m.group(1), 16)

    def word(v):
        return [v & 255, v >> 8]

    # CSEG_STAGE patches after its load; CSEG_ENTER after the KSEG_CALL
    stage = value('CSEG_STAGE')
    load = bytes([0x20] + word(value('KSEG_LD3')))
    at = kcode.find(load, stage - KSEG_AT, stage - KSEG_AT + 64)
    if at < 0:
        raise SystemExit('check-cseg-verify: CSEG_STAGE has no jsr KSEG_LD3')
    stage_after_load = KSEG_AT + at + 3
    enter_after_stage = value('CSEG_ENTER') + 5
    verify = value('CSEG_V_M1') - DELTA - 3          # the stz BANKSEL
    ok_at = value('CSEG_DOCOPY') - DELTA
    dec_site = value('CSEG_V_DEC') - DELTA
    dec1 = value('CSEG_DEC1') - DELTA

    drv = ([0xA2, 0xFF, 0x9A, 0xAD, 0x83, 0xC0, 0xAD, 0x83, 0xC0] +
           [0x20] + word(stage_after_load) +
           [0x4C] + word(enter_after_stage))
    with tempfile.TemporaryDirectory() as tmp:
        def blob(name, data):
            path = os.path.join(tmp, name)
            with open(path, 'wb') as f:
                f.write(bytes(data))
            return path
        # the first scratch instruction goes straight to the verify block
        r = subprocess.run(
            [emu, '--load', f'main:0x{ORG:04X}:{flat}',
             '--load', f'lcb2:0x{SCRATCH:04X}:{cseg}',
             '--load', f'lcb2:0x{KSEG_AT:04X}:{kseg}',
             '--load', f'lcb2:0x{SCRATCH:04X}:{blob("go", [0x4C] + word(verify))}',
             '--load', f'main:0x{DRIVER:04X}:{blob("drv", drv)}',
             '--pc', f'0x{DRIVER:04X}', '--halt-pc', f'0x{ok_at:04X}',
             '--max-cycles', '20000', '--dump', f'lcb2:0x{dec_site:04X}:3'],
            capture_output=True, text=True)
    bad = []
    if not re.search(r'(?m)^HALT=HALT_PC\b', r.stdout):
        bad.append('the verify block did not reach the copy from the scratch')
    want = '20 %02X %02X' % tuple(word(dec1))
    if want.lower() not in r.stdout.lower():
        bad.append('scratch jsr CSEG_DEC1 is not "%s"' % want)
    cells = [value(n) for n in ('CSEG_MAGIC_HI', 'CSEG_MAGIC_LO',
                                'CSEG_TAIL_HI', 'CSEG_TAIL_LO')]
    if len({c >> 8 for c in cells}) != 1:
        bad.append('the verify cells straddle a page')
    size = os.path.getsize(cseg)
    if size > KSEG_AT - SCRATCH:
        bad.append('CSEG is %d B; the scratch holds %d' % (size, KSEG_AT - SCRATCH))
    for b in bad:
        print('  BAD', b)
    print('  verify cells $%04X-$%04X, CSEG %d B' % (cells[0], cells[-1], size))
    print('check-cseg-verify: ' + ('FAIL' if bad else 'PASS'))
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
