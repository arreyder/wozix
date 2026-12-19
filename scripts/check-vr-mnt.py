#!/usr/bin/env python3
"""A2-849: run the built VR_XLATE on /mnt paths in a2emu65.

Before cutover ProDOS is the filesystem under /mnt/<volume>, so the "/mnt"
must come off before the MLI sees the path. After cutover the path stays
virtual for the VFS probes (A2-827). VR_MNTCK (is the volume mounted?) is
stubbed to pass; VR_LOOK, VR_DEL and VR_XLATE are the built bytes.

Also checks that the boot handshake cells, which overlap the tail of the
image, do not hold a harness magic value by accident.

usage: check-vr-mnt.py [--build DIR]
"""
import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ORG = 0x2000
DRIVER, HALT = 0x0400, 0x0406
# cell, magic pair (src/test/playtestb.s)
MAGICS = (('PT_HOLD', 'PT_HOLD2', 0xC5, 0xAA), ('PT_N80', 'PT_N80B', 0xE8, 0x1C),
          ('PT_VC', 'PT_VC2', 0x7A, 0xB3), ('PT_F40', 'PT_F40B', 0xF4, 0x0A))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--build', default=os.path.join(
        ROOT, 'third_party/src/maux-patched/build'))
    a = ap.parse_args()
    image = os.path.join(a.build, 'MAUXPLAY.SYSTEM')
    emu = shutil.which('a2emu65')
    if not os.path.exists(image) or not emu:
        print('check-vr-mnt: SKIP (needs a built MAUXPLAY.SYSTEM and a2emu65)')
        return 0
    listing = open(image + '_Output.txt', errors='replace').read()
    code = bytearray(open(image, 'rb').read())

    def value(name):
        m = re.search(r'(?m)^\s+%s\s+=\s+(\S.*?)\s*$' % name, listing)
        if not m:
            raise SystemExit('check-vr-mnt: %s not in the listing' % name)
        expr = m.group(1).replace('{', '(').replace('}', ')').replace('$', '0x')
        return eval(expr)

    bad = 0
    for lo, hi, a_, b_ in MAGICS:
        at = (value(lo) - ORG, value(hi) - ORG)
        if all(o < len(code) for o in at) and \
                (code[at[0]], code[at[1]]) == (a_, b_):
            print('  BAD image bytes at %s/%s equal the harness magic' % (lo, hi))
            bad += 1

    xlate, pathbuf = value('VR_XLATE_P'), value('PRC_PATHBUF')
    pend, dst = value('VR_PEND'), value('PRC_PATH_DST')
    cutdone = value('K_CUTDONE')
    mntck = value('VR_MNTCK')   # runs from below the image

    def run(path, post):
        with tempfile.TemporaryDirectory() as tmp:
            def blob(name, data):
                p = os.path.join(tmp, name)
                with open(p, 'wb') as f:
                    f.write(bytes(data))
                return p
            drv = [0x20, xlate & 255, xlate >> 8, 0x4C, HALT & 255, HALT >> 8]
            args = [emu, '--load', f'main:0x{ORG:04X}:{blob("k", code)}',
                    '--load', f'main:0x{pathbuf:04X}:'
                              f'{blob("p", [len(path)] + list(path.encode()))}',
                    '--load', f'main:0x{pend:04X}:{blob("v", [1])}',
                    '--load', f'main:0x{dst:04X}:{blob("d", [0])}',
                    '--load', f'main:0x{cutdone:04X}:{blob("c", [post])}',
                    '--load', f'main:0x{DRIVER:04X}:{blob("r", drv)}',
                    '--load', f'main:0x{mntck:04X}:'
                              f'{blob("m", [0x18, 0x60])}',
                    '--pc', f'0x{DRIVER:04X}', '--halt-pc', f'0x{HALT:04X}',
                    '--max-cycles', '20000',
                    '--dump', f'main:0x{pathbuf:04X}:65',
                    '--dump', f'main:0x{pend:04X}:1']
            r = subprocess.run(args, capture_output=True, text=True)
        out = r.stdout + r.stderr
        mem = {}
        for m in re.finditer(r'(?im)\$([0-9a-f]{4}):((?: +[0-9a-f]{2}\b)+)', out):
            addr = int(m.group(1), 16)
            for i, byte in enumerate(bytes.fromhex(m.group(2))):
                mem[addr + i] = byte
        if r.returncode or pathbuf not in mem or pend not in mem:
            raise SystemExit('check-vr-mnt: a2emu65 failed:\n' + out)
        n = mem[pathbuf]
        got = bytes(mem[pathbuf + 1 + i] for i in range(n)).decode('latin1')
        carry = re.search(r'\bP=\$([0-9A-Fa-f]{2})', out)
        return got, mem[pend], int(carry.group(1), 16) & 1 if carry else None

    cases = [
        # path, after cutover?, expected (path, VR_PEND)
        ('/mnt/MAUX', 0, ('/MAUX', 0)),
        ('/mnt/MAUX/BIN/DF', 0, ('/MAUX/BIN/DF', 0)),
        ('/mnt/MINIX/bin/rm', 1, ('/mnt/MINIX/bin/rm', 1)),
        ('/mnt/MAUX', 1, ('/mnt/MAUX', 1)),
    ]
    for path, post, want in cases:
        got, p, carry = run(path, post)
        ok = (got, p) == want and carry == 0
        bad += not ok
        print(f'  {"ok " if ok else "BAD"} cutover={post} {path} -> {got} '
              f'pend={p} carry={carry}')
    print('check-vr-mnt: ' + ('FAIL' if bad else 'PASS'))
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
