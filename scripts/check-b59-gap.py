#!/usr/bin/env python3
"""Inject a type-ahead IRQ into the actual Bank-59 page-1 window (HOST).

Run after building the direct and ProDOS-hosted cards. Pass an alternate
hosted Bank-59 image path if the VFS scratch is outside build/b59wt.
"""
from pathlib import Path
import re
import subprocess
import sys
import tempfile

BUILD = Path(__file__).resolve().parents[1] / 'build'
COPY = bytes.fromhex('34 12 78 56 09 00')


def exercise(name, image, resident, bank_cell, template_size=48):
    # Enter from aux 59, with main ZP and I set. The vector at $0142
    # stands in for COPYOUT. Record its inputs before returning to aux.
    driver = bytes.fromhex('78 a2 f0 9a a9 3b 8d 73 c0 8d 03 c0 8d 05 c0 '
                           'a9 42 a2 02 20 48 01')
    copyout = bytes.fromhex('8d 00 04 8e 01 04 60')
    # Tick writes a byte to the selected process and uses all six copy
    # cells. Return with registers preserved and a different bank selected.
    irq = bytes.fromhex('48 8d 05 c0 a9 4b 8d 00 50 8d 04 c0 '
                        '85 f7 85 f8 85 f9 85 fa 85 fb 85 fc '
                        'a9 07 8d 73 c0 68 40')
    loads = [('main', 0x1000, resident.read_bytes()),
             ('main', bank_cell, b'\x03'), ('main', 0xF7, COPY),
             ('main', 0x148, image.read_bytes()[8:8 + template_size]),
             ('main', 0x142, b'\x00\x30'), ('main', 0x3000, copyout),
             ('rom', 0xFFFE, b'\x00\x40'), ('main', 0x4000, irq),
             ('main', 0x6000, driver), ('aux59', 0x6000, driver)]
    with tempfile.TemporaryDirectory() as directory:
        cmd = ['a2emu65', '--pc', '0x6000', '--halt-pc', hex(0x6000 + len(driver)),
               '--max-cycles', '2000']
        for i, (region, addr, data) in enumerate(loads):
            f = Path(directory) / str(i)
            f.write_bytes(data)
            cmd.extend(['--load', f'{region}:{addr}:{f}'])
        for spec in ('main:0xf7:6', 'main:0x400:2', 'aux3:0x5000:1', 'aux59:0x5000:1'):
            cmd.extend(['--dump', spec])
        trace = subprocess.check_output(cmd + ['--trace'], text=True)
        cycles = [c for c, p in re.findall(r'(?m)^\s*(\d+) .* P=(\w\w) ', trace)
                  if not int(p, 16) & 4]
        if not cycles:
            raise SystemExit(f'{name}: no interrupt window')
        result = subprocess.check_output(cmd + ['--irq-at', cycles[0]], text=True)
    data = [bytes.fromhex(row.split(':')[-1]) for row in result.splitlines() if ':$' in row]
    if ('HALT=HALT_PC' not in result or 'SP=$F0' not in result or
            'R=A W=A ZP=M' not in result or 'B=$3B' not in result or
            not int(re.search(r'P=\$(\w\w) R=', result)[1], 16) & 4 or
            data != [COPY, b'\x42\x02', b'K', b'\x00']):
        raise SystemExit(f'{name}: IRQ guard failed\n{result}')
    print(f'{name}: PASS at cycle {cycles[0]}, key in bank 3, bank 59 intact, '
          'copy cells, A/X, stack and mapping restored')


if __name__ == '__main__':
    hosted = BUILD / 'maux-vfs'
    direct = BUILD / 'direct/obj'
    image = Path(sys.argv[1]) if len(sys.argv) > 1 else BUILD / 'b59wt/build/m7e2e/bank59_vfs.bin'
    addr = re.search(r'al (\w+) \.vfs_cur_bank', (hosted / 'vfsmaux.lbl').read_text())
    exercise('hosted', image, hosted / 'VRES', int(addr[1], 16))
    addr = re.search(r'K_CURBANK\s*= \$(\w+)', (direct / 'kbind.inc').read_text())
    # The direct template includes an LC dispatch tail above the original
    # hosted page-one code. Load the whole emitted template even on ROM.
    exercise('direct', direct / 'b59.bin', direct / 'direct.res', int(addr[1], 16),
             (direct / 'p1code.bin').stat().st_size)
