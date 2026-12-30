#!/usr/bin/env python3
"""Compare W5100 copy routine cycles to a git revision. No device model here.
Run scripts/test-direct-workstation.sh for socket semantics and full-call costs.
"""
from pathlib import Path
import re
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
DRV = Path('os/maux/direct/drv')
TC = ROOT / 'toolchains/.install/cc65/bin'


def build(tmp, revision):
    src = DRV / 'w5100.s'
    if revision:
        data = subprocess.check_output(['git', 'show', f'{revision}:{src}'], cwd=ROOT)
        src = tmp / 'before.s'
        src.write_bytes(data)
    subprocess.run([TC / 'ca65', '--cpu', '65C02', '-g', '-I', DRV, '-o', tmp / 'w.o',
                    src], cwd=ROOT, check=True)
    subprocess.run([TC / 'ld65', '-C', DRV / 'drv.cfg', '-Ln', tmp / 'w.lbl',
                    '-o', tmp / 'w.drv', tmp / 'w.o'], cwd=ROOT, check=True)
    return {name: int(addr, 16) for addr, name in
            re.findall(r'^al (\w+) \.(\w+)$', (tmp / 'w.lbl').read_text(), re.M)}


def measure(tmp, labels, tx, length):
    # Time JSR through RTS, including address setup and pointer advancement.
    # Preload each mailbox chunk, preserving the logical ring and RAM offsets.
    routine = labels['tx_copy' if tx else 'rx_copy']
    (tmp / 'call').write_bytes(bytes([0x20]) + routine.to_bytes(2, 'little'))
    data = bytearray((tmp / 'w.drv').read_bytes())
    ticks = 0
    for pos in range(0, length, 255):
        buf = 0x3000 + pos
        fields = {'cnt': min(255, length-pos), 'ptrlo': pos & 255, 'ptrhi': pos >> 8,
                  'ringbase': 0x40 if tx else 0x60}
        for key, value in fields.items():
            data[labels[key]-0xE200] = value
        addr = labels['buffer' if tx else 'dst'] - 0xE200
        data[addr:addr+2] = buf.to_bytes(2, 'little')
        (tmp / 'chunk').write_bytes(data)
        out = subprocess.check_output(
            ['a2emu65', '--load', 'lchi:0xE200:chunk', '--load', 'main:0x300:call',
             '--lc-ram', '--pc', '0x300', '--halt-pc', '0x303'], cwd=tmp, text=True)
        match = re.search(r'HALT=HALT_PC cycles=(\d+)', out)
        if not match:
            raise RuntimeError(out)
        ticks += int(match[1])
    return ticks


if __name__ == '__main__':
    if len(sys.argv) != 2:
        sys.exit('usage: bench-w5100-copy.py BASE_REVISION')
    with tempfile.TemporaryDirectory() as directory:
        tmp = Path(directory)
        for revision in (sys.argv[1], None):
            labels = build(tmp, revision)
            for length in (512, 1024):
                for direction in ('TX', 'RX'):
                    ticks = measure(tmp, labels, direction == 'TX', length)
                    print(f"{revision or 'working tree'} {direction} {length} B {ticks} cycles "
                          f"{ticks/length:.3f} cycles/B {1023*length/ticks:.2f} kB/s @1.023 MHz")
                    if not revision and ticks > 20*length:
                        sys.exit('copy exceeds 20 cycles/byte')
