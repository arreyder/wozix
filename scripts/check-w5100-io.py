#!/usr/bin/env python3
"""Fail if the two W5100 writers acquire indexed I/O store instructions."""
import re
import shutil
import subprocess
import sys
from pathlib import Path

root = Path(__file__).resolve().parents[1]
driver, elf = map(Path, sys.argv[1:3])
code = driver.read_bytes()
expected = b''.join(bytes((op, addr, 0xC0, 0x60))
                    for addr in (0xB4, 0xB5, 0xB6, 0xB7) for op in (0xAD, 0x8D))
assert code[26:58] == expected, 'driver I/O stubs changed; audit their bus cycles'
objdump = root / 'toolchains/.install/llvm-mos-repaired/bin/llvm-objdump'
dis = subprocess.run([objdump, '-d', '--no-show-raw-insn', elf], check=True,
                     text=True, capture_output=True).stdout
m = re.search(r'(?ms)^[0-9a-f]+ <wr>:\n(.*?)(?=^[0-9a-f]+ <|\Z)', dis)
assert m, 'utility writer not found'
stores = re.findall(r'\bsta\s+\$([cC]0[0-9a-fA-F]{2})([^;\n]*)', m[1])
assert {int(a, 16) for a, _ in stores} == {
    0xC084 + 16*slot + reg for slot in range(1, 8) for reg in range(4)
}, 'utility is missing an absolute slot store'
assert all(not re.search(r',[xy]', suffix, re.I) for _, suffix in stores), 'indexed I/O store'
# No instruction of the utility may use an absolute-indexed operand in the I/O page, load or
# store. (The compiler reads the ports with (zp),y loads off a $C0n4 base, one bus read each;
# check-w5100-boot.py's readback is what shows those land on the right register.)
idx = re.findall(r'^\s*[0-9a-f]+:\s*(\w+)\s+\$[cC]0[0-9a-fA-F]{2}\s*,\s*[xyXY]', dis, re.M)
assert not idx, 'indexed access to $C0xx in the utility: %s' % idx
# The driver: no instruction with an indexed operand in $C080-$C0FF. Disassemble it so a
# data byte cannot be mistaken for an opcode.
da65 = shutil.which('da65')
if da65:
    out = subprocess.run([da65, '--cpu', '65C02', '-S', '0xE100', '--start-addr', '0xE100',
                          driver], capture_output=True, text=True)
    lines = [l for l in out.stdout.splitlines() if re.search(r'\$C0[89A-F][0-9A-F]\s*,\s*[XYxy]', l)]
    assert not lines, 'indexed I/O in the driver: %s' % lines[:3]
# The streaming loops patch their data-port operand along with the stubs: each is an
# absolute load or store of $C0B7 (slot 3's, rewritten for another slot at init), four times.
assert code.count(bytes((0xB9, 0xFF, 0xFF, 0x8D, 0xB7, 0xC0))) == 4, 'TX loop is not lda buf,y / sta data-port'
assert code.count(bytes((0xAD, 0xB7, 0xC0, 0x99, 0xFF, 0xFF))) == 4, 'RX loop is not lda data-port / sta buf,y'
print('check-w5100-io: PASS (absolute I/O writers in driver and utility, no indexed I/O)')
