#!/usr/bin/env python3
"""Fail if the CoGS driver or cogsctl could touch a card register in any but one bus cycle.

usage: check-cogs-io.py cogs.drv cogsctl.bin.elf

A read of DATA pops the card's FIFO and an indexed store reads first, so every access is an
absolute lda or sta, the streaming loops' too."""
import re
import shutil
import subprocess
import sys
from pathlib import Path

root = Path(__file__).resolve().parents[1]
driver, elf = map(Path, sys.argv[1:3])
code = driver.read_bytes()

# the stubs: DATA r/w, STATUS, RXLO, RXHI, CONTROL, ID, VERSION, SYNC, each one instruction
stubs = [(0xAD, 0), (0x8D, 0), (0xAD, 1), (0xAD, 2), (0xAD, 3), (0x8D, 4), (0xAD, 5), (0xAD, 6),
         (0xAD, 10)]
expected = b''.join(bytes((op, 0x80 + reg, 0xC0, 0x60)) for op, reg in stubs)
assert code[26:26 + len(expected)] == expected, 'driver I/O stubs changed; audit their bus cycles'
# the unrolled loops and their remainders: lda buf,y / sta DATA and lda DATA / sta buf,y
tx = bytes((0xB9, 0xFF, 0xFF, 0x8D, 0x80, 0xC0, 0xC8))
rx = bytes((0xAD, 0x80, 0xC0, 0x99, 0xFF, 0xFF, 0xC8))
assert code.count(tx) == 9, 'TX loops are not nine lda buf,y / sta DATA / iny (%d)' % code.count(tx)
assert code.count(rx) == 9, 'RX loops are not nine lda DATA / sta buf,y / iny (%d)' % code.count(rx)
assert tx * 8 in code, 'TX is not unrolled eight times'
assert rx * 8 in code, 'RX is not unrolled eight times'
da65 = shutil.which('da65')
if da65:
    out = subprocess.run([da65, '--cpu', '65C02', '-S', '0xF000', str(driver)],
                         capture_output=True, text=True, check=True).stdout
    bad = [l for l in out.splitlines() if re.search(r'\$C0[89A-F][0-9A-F]\s*,\s*[XYxy]', l)]
    assert not bad, 'indexed I/O in the driver: %s' % bad[:3]

# cogsctl: exactly one absolute lda for each slot's eight registers, one sta for DATA and
# CONTROL, and nothing else in $C0xx
objdump = root / 'toolchains/.install/llvm-mos-repaired/bin/llvm-objdump'
dis = subprocess.run([objdump, '-d', '--no-show-raw-insn', elf], check=True, text=True,
                     capture_output=True).stdout
uses = re.findall(r'(?m)^\s*[0-9a-f]+:\s+(\w+)\s+\$([cC]0[0-9a-fA-F]{2})\b([^;\n]*)', dis)
assert uses, 'no register access found in cogsctl'
assert not [u for u in uses if u[2].strip()], 'indexed access to $C0xx: %s' % uses[:3]
assert {op for op, _, _ in uses} == {'lda', 'sta'}, 'an access that is not lda or sta: %s' % uses
loads = sorted(int(a, 16) for op, a, _ in uses if op == 'lda')
stores = sorted(int(a, 16) for op, a, _ in uses if op == 'sta')
assert loads == [0xC080 + 16 * s + r for s in range(1, 8) for r in (0, 1, 2, 3, 4, 5, 6, 10)], \
    'cogsctl reads: %s' % [hex(a) for a in loads]
assert stores == [0xC080 + 16 * s + r for s in range(1, 8) for r in (0, 4)], \
    'cogsctl writes: %s' % [hex(a) for a in stores]
print('check-cogs-io: PASS (absolute single-cycle register access in driver and utility)')
