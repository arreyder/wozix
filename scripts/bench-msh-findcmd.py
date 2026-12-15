#!/usr/bin/env python3
"""A2-1078: matched a2emu65 bench of msh find_cmd (PATH lookup).

Enters the linked find_cmd in the built msh.bin directly (LC overlay split
exactly like bench-msh-parse.py) with a stubbed $FF00 syscall vector:
MLI_GET_FILE_INFO (0xC4) succeeds only for paths whose second character is
'g' (/good/...) or 'b' (/bin/...), and clears the dir markers in the
caller's gfi block.  The harness installs a one-Var list (PATH=...) by
hand, then calls find_cmd("ls", out) ITERS times, verifying the result
each round.  Usage: bench-msh-findcmd.py [msh.bin ...]
"""
import hashlib
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

TC = Path('toolchains/.install/cc65/bin')
NM = Path('toolchains/.install/llvm-mos-repaired/bin/llvm-nm')
ITERS = 200

STUB = """
        .setcpu "65C02"
        .export stub
stub:   sta $ec
        stx $ed
        ldy #4
        lda #0
        sta ($ec),y
        ldy #7
        sta ($ec),y
        ldy #1
        lda ($ec),y
        sta $ee
        iny
        lda ($ec),y
        sta $ef
        ldy #2
        lda ($ee),y
        cmp #$67
        beq ok
        cmp #$62
        beq chkbin
        lda #$2b
        sec
        rts
chkbin: ldy #3
        lda ($ee),y
        cmp #$69
        bne fail
        ldy #4
        lda ($ee),y
        cmp #$6e
        bne fail
        beq ok
fail:   lda #$2b
        sec
        rts
ok:     clc
        lda #0
        rts
"""


def harness(symbols, path_value, expect):
    return f"""
.setcpu "65C02"
        sei
        cld
        ldx #255
        txs
        bit $c08b
        stz $00
        lda #$bf
        sta $01
start:  lda #<kv
        sta $600
        lda #>kv
        sta $601
        stz $604
        stz $605
        lda #$00
        sta ${symbols['vars']:04x}
        lda #$06
        sta ${symbols['vars']+1:04x}
        lda #200
        sta $701
loop:   lda #<cmd
        sta $02
        sta $14
        lda #>cmd
        sta $03
        sta $15
        lda #<out
        sta $04
        sta $18
        lda #>out
        sta $05
        sta $19
        jsr ${symbols['find_cmd']:04x}
        sta $703
        cmp #1
        bne bad
        ldx #0
chk:    lda ${symbols['cmd_path']:04x},x
        cmp expect,x
        bne bad
        inx
        cpx #{len(expect)}
        bne chk
        dec $701
        bne loop
        lda #$aa
        sta $702
bad:    ldx #0
cp:     lda ${symbols['cmd_path']:04x},x
        sta $710,x
        inx
        cpx #16
        bne cp
        jmp $780
cmd:    .byte "ls",0
kv:     .byte "PATH={path_value}",0
expect: .byte {','.join(str(b) for b in expect.encode())}
out:    .res 65
"""


def bench(path, tmp):
    data = path.read_bytes()
    nm = subprocess.check_output([NM, str(path) + '.elf'], text=True)
    sym = {k: int(v, 16) for v, k in re.findall(r'^(\w+) \w (\w+)$', nm, re.M)}
    split = sym['__maux_lc_lma'] - 0x800
    if split + sym['__maux_lc_size'] != len(data):
        sys.exit('LC size mismatch')
    main = bytearray(data[:split])
    # bench-only: retarget the kernel syscall gate jsr $ff00 to the RAM stub
    i = 0
    while True:
        i = main.find(bytes([0x20, 0x00, 0xFF]), i)
        if i < 0:
            break
        main[i + 2] = 0x05
        i += 3
    (tmp / 'main').write_bytes(bytes(main))
    (tmp / 'lo').write_bytes(data[split:split + 4096])
    (tmp / 'hi').write_bytes(data[split + 4096:])
    (tmp / 'h.cfg').write_text('MEMORY { M: start=$0300,size=$0500,file=%O; }\n'
                               'SEGMENTS { CODE: load=M,type=ro; }\n')
    (tmp / 'stub.s').write_text(STUB)
    subprocess.run([TC / 'ca65', '-o', tmp / 'stub.o', tmp / 'stub.s'], check=True)
    subprocess.run([TC / 'ld65', '-C', tmp / 'h.cfg', '-o', tmp / 'stub.bin', tmp / 'stub.o'], check=True)
    # stub.bin CODE is linked at $0300; relocate by loading at $FF00-$0300 offset:
    # instead link a dedicated config in the bench loop below.
    print(path, len(data), hashlib.sha256(data).hexdigest(), 'find_cmd=%x vars=%x maux_path=%x' % (sym['find_cmd'], sym['vars'], sym['maux_path']))
    cases = [
        ('deep4', '/bad1:/bad2:/bad3:/good', '/good/ls'),
        ('single', '/bin', '/bin/ls'),
    ]
    stubcfg = ('MEMORY { M: start=$0500,size=$0100,file=%O; }\n'
               'SEGMENTS { CODE: load=M,type=ro; }\n')
    (tmp / 'stub.cfg').write_text(stubcfg)
    subprocess.run([TC / 'ld65', '-C', tmp / 'stub.cfg', '-o', tmp / 'stub.bin', tmp / 'stub.o'], check=True)
    for name, pval, expect in cases:
        (tmp / 'h.s').write_text(harness(sym, pval, expect))
        subprocess.run([TC / 'ca65', '-o', tmp / 'h.o', tmp / 'h.s'], check=True)
        subprocess.run([TC / 'ld65', '-C', tmp / 'h.cfg', '-o', tmp / 'h.bin', tmp / 'h.o'], check=True)
        out = subprocess.check_output([os.getenv('A2EMU65', '../tools/a2emu65'),
            '--load', f'main:0x800:{tmp}/main', '--load', f'lcb1:0xd000:{tmp}/lo',
            '--load', f'lchi:0xe000:{tmp}/hi', '--load', f'main:0x300:{tmp}/h.bin',
            '--load', f'main:0x500:{tmp}/stub.bin',
            '--pc', '0x300', '--halt-pc', '0x780', '--max-cycles', '50000000',
            '--dump', 'main:0x700:4', '--dump', 'main:0x710:16', '--dump', f"main:{sym['maux_path']:04x}:20", '--dump', f"main:{sym['vars']:04x}:2", '--dump', 'main:0x600:8'], text=True)
        m = re.search(r'HALT=HALT_PC cycles=(\d+)', out)
        if not m or 'main:$0700: 00 00 AA' not in out:
            sys.exit(f'{name}: FAIL\n{out}')
        cyc = int(m[1])
        print(f'  {name}: PATH={pval} iters={ITERS} cycles={cyc} per_call={cyc/ITERS:.1f}')


with tempfile.TemporaryDirectory() as work:
    for name in sys.argv[1:] or ['build/bin/maux-llvm/msh.bin']:
        bench(Path(name), Path(work))
