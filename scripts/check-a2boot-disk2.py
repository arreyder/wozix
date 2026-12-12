#!/usr/bin/env python3
"""Exercise the linked Disk II cold transfer under a2emu65 (HOST)."""
import re,subprocess,tempfile
from pathlib import Path
root=Path(__file__).resolve().parent.parent
stage=root/'build/a2boot/stage2.bin'
elf=root/'build/a2boot/stage2.bin.elf'
nm=root/'toolchains/.install/llvm-mos-repaired/bin/llvm-nm'
symbols=subprocess.check_output([nm,elf],text=True)
m=re.search(r'^([0-9a-fA-F]+)\s+T\s+disk2_boot$',symbols,re.M)
assert m
entry=int(m[1],16)
# Begin with aux ZP/read/write and internal Cx ROM selected.
driver=bytes.fromhex('78 a9 00 8d 07 c0 8d 09 c0 8d 05 c0 8d 03 c0 4c')+entry.to_bytes(2,'little')
with tempfile.TemporaryDirectory() as tmp:
 p=Path(tmp)/'driver';p.write_bytes(driver)
 cmd=['a2emu65','--pc','0x0200','--halt-pc','0xc600','--max-cycles','1000',
      '--load',f'main:0x0200:{p}','--load',f'aux0:0x0200:{p}',
      '--load',f'main:0x0c00:{stage}','--load',f'aux0:0x0c00:{stage}','--trace']
 result=subprocess.check_output(cmd,text=True)
for addr in ('c002','c004','c008','c006','c000','c00c','c051','c054','c082'):
 assert '$'+addr in result,addr
last=result.splitlines()[-1]
assert 'HALT=HALT_PC' in last and 'PC=$C600' in last
assert 'X=$60' in last and 'SP=$FF' in last and 'R=M W=M ZP=M LC=RO-' in last
p=int(re.search(r' P=\$([0-9A-F]+)',last)[1],16)
assert (p&0x0c)==4
print('Disk II chainload: PASS (main, ROM, text/page switches, stack, I/D)')
