#!/usr/bin/env python3
"""A2-843: run the shipped syscall 32/33 trampolines and check that each
one reaches its own CSEG body and nothing else.

CSEG_SA_TRAMP and CSEG_RN_TRAMP had no `rts` after the KSEG_CALL inline
pointer, so a successful SYS_VSETATTR ran on into VRENAME and then
CSEG_REFUSE, and a successful rename ran into CSEG_REFUSE.  Both reported
failure for work already done (post-cutover chmod, and mv errno $46).

The bodies are replaced by stubs that count their entries and post success
(K_RESULT=0, K_RESULT_ERR=0); the trampoline, KSEG_CALL and CSEG_REFUSE /
PRC_FAIL_A are the real built bytes, executed in a2emu65.

usage: check-vfs-tramp.py [--build DIR]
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
CNT_SA, CNT_RN = 0x0300, 0x0301
K_RESULT, K_RESULT_ERR = 0x00F3, 0x00F4
DRIVER, HALT = 0x0400, 0x0403
ERR_NOSYS = 0xE2


def code_addr(listing, label):
    """Address of the first instruction at or after the line `label`."""
    seen = False
    for line in listing:
        cols = line.split('|')
        if len(cols) < 8:
            continue
        text = cols[7][1:]              # one separator space
        src = text.split()
        if not seen:
            seen = bool(src) and src[0] == label and text[:1] != ' '
        m = re.match(r'\s*00/([0-9A-F]{4}) : ((?:[0-9A-F]{2} )+)', cols[6])
        if seen and m:
            return int(m.group(1), 16), bytes.fromhex(m.group(2))
    raise SystemExit(f'check-vfs-tramp: {label} not in listing')


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--build', default=os.path.join(
        ROOT, 'third_party/src/maux-patched/build'))
    a = ap.parse_args()
    image = os.path.join(a.build, 'MAUXPLAY.SYSTEM')
    emu = shutil.which('a2emu65')
    if not os.path.exists(image) or not emu:
        print('check-vfs-tramp: SKIP (needs a built MAUXPLAY.SYSTEM and '
              'a2emu65 on PATH)')
        return 0
    listing = open(image + '_Output.txt', errors='replace').read().splitlines()
    code = bytearray(open(image, 'rb').read())

    # `lda K_CUTDONE` opens each trampoline; its operand is the cell.
    bad = []
    tramp = {}
    for name in ('CSEG_SA_TRAMP', 'CSEG_RN_TRAMP'):
        addr, _ = code_addr(listing, name)
        off = addr - ORG
        if code[off] != 0xAD or code[off + 5] != 0x20:
            raise SystemExit(f'check-vfs-tramp: unexpected shape at {name}')
        cutdone = code[off + 1] | code[off + 2] << 8
        body = code[off + 8] | code[off + 9] << 8
        tramp[name] = (addr, cutdone, body)

    def run(name, cutdone_value):
        addr, cutdone, _ = tramp[name]
        with tempfile.TemporaryDirectory() as tmp:
            def blob(file, data):
                path = os.path.join(tmp, file)
                with open(path, 'wb') as f:
                    f.write(bytes(data))
                return path
            args = [emu, '--load', f'main:0x{ORG:04X}:{image}']
            for i, (_, _, body) in enumerate(tramp.values()):
                cnt = CNT_SA + i
                stub = [0xEE, cnt & 255, cnt >> 8,      # inc counter
                        0x64, K_RESULT, 0x64, K_RESULT_ERR,  # post success
                        0x60]
                args += ['--load', f'lchi:0x{body:04X}:{blob(f"s{i}", stub)}']
            driver = [0x20, addr & 255, addr >> 8, 0x4C, HALT & 255, HALT >> 8]
            args += [
                '--load', f'main:0x{DRIVER:04X}:{blob("drv", driver)}',
                '--load', f'main:0x{cutdone:04X}:'
                          f'{blob("cut", [cutdone_value])}',
                '--load', f'main:0x{CNT_SA:04X}:{blob("cnt", [0, 0])}',
                '--pc', f'0x{DRIVER:04X}', '--halt-pc', f'0x{HALT:04X}',
                '--max-cycles', '20000',
                '--dump', f'main:0x{CNT_SA:04X}:2',
                '--dump', f'main:0x{K_RESULT:04X}:2']
            p = subprocess.run(args, capture_output=True, text=True)
        out = p.stdout + p.stderr
        dumps = {}
        for m in re.finditer(r'(?im)\$([0-9a-f]{4}):((?: +[0-9a-f]{2}\b)+)', out):
            dumps[int(m.group(1), 16)] = bytes.fromhex(m.group(2))
        if p.returncode or CNT_SA not in dumps or K_RESULT not in dumps:
            raise SystemExit(f'check-vfs-tramp: a2emu65 failed:\n{out}')
        return tuple(dumps[CNT_SA][:2]), tuple(dumps[K_RESULT][:2])

    cases = [
        # name, K_CUTDONE, (SA entries, RN entries), (result, err)
        ('CSEG_SA_TRAMP', 1, (1, 0), (0, 0)),
        ('CSEG_RN_TRAMP', 1, (0, 1), (0, 0)),
        ('CSEG_SA_TRAMP', 0, (0, 0), (ERR_NOSYS, 1)),
        ('CSEG_RN_TRAMP', 0, (0, 0), (ERR_NOSYS, 1)),
    ]
    for name, cut, want_cnt, want_res in cases:
        cnt, res = run(name, cut)
        ok = (cnt, res) == (want_cnt, want_res)
        print(f'  {"ok " if ok else "BAD"} {name} K_CUTDONE={cut}: bodies '
              f'SA/RN={cnt[0]}/{cnt[1]} result=${res[0]:02X} err={res[1]}')
        if not ok:
            bad.append(name)
    print('check-vfs-tramp: ' + ('FAIL' if bad else 'PASS'))
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
