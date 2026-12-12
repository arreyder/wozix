#!/usr/bin/env python3
"""Fail if the two W5100 writers acquire indexed I/O store instructions."""
import re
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
print('check-w5100-io: PASS (absolute I/O writers in driver and utility)')
