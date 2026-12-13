#!/usr/bin/env python3
"""Compare linked LC msh.bin variants on a cold parse/free loop in a2emu65.

Pass one or more .bin paths, each with its adjacent .bin.elf. The harness
enters parse_scmd/free_scmd directly, without shell startup or syscalls.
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
WORDS = 'echo alpha beta gamma delta epsilon zeta eta theta iota kappa lambda'.split()


def harness(symbols, live):
    # rc2:3 and rc4:5 are pointer arguments. SCmd.words starts at $600,
    # followed by nw at offset 48. Check each word, including its NUL.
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
        lda #{live}
        sta $700
        beq start
seed:   lda #32
        ldx #0
        jsr ${symbols['malloc']:04x}
        lda $02
        ora $03
        beq bad
        dec $700
        bne seed
start:  lda #20
        sta $701
loop:   lda #<cmd
        sta $02
        lda #>cmd
        sta $03
        stz $04
        lda #6
        sta $05
        jsr ${symbols['parse_scmd']:04x}
        cmp #0
        bne bad
        lda $630
        cmp #{len(WORDS)}
        bne bad
        ldx #0
        ldy #0
word:   lda $600,x
        sta $02
        inx
        lda $600,x
        sta $03
        inx
byte:   lda ($02)
        cmp expected,y
        bne bad
        iny
        inc $02
        bne :+
        inc $03
:       cmp #0
        bne byte
        cpx #{2*len(WORDS)}
        bne word
        stz $02
        lda #6
        sta $03
        jsr ${symbols['free_scmd']:04x}
        dec $701
        bne loop
        tsx
        cpx #255
        bne bad
        lda #$aa
        sta $702
bad:    jmp $780
cmd:    .byte "{' '.join(WORDS)}",0
expected: .byte {','.join('"%s",0' % word for word in WORDS)}
"""


def bench(path, tmp):
    data = path.read_bytes()
    nm = subprocess.check_output([NM, str(path)+'.elf'], text=True)
    sym = {k: int(v, 16) for v, k in re.findall(r'^(\w+) \w (\w+)$', nm, re.M)}
    split = sym['__maux_lc_lma'] - 0x800
    if split + sym['__maux_lc_size'] != len(data):
        sys.exit('LC size mismatch')
    (tmp/'main').write_bytes(data[:split])
    (tmp/'lo').write_bytes(data[split:split+4096])
    (tmp/'hi').write_bytes(data[split+4096:])
    (tmp/'h.cfg').write_text('MEMORY { M: start=$0300,size=$0300,file=%O; }\n'
                             'SEGMENTS { CODE: load=M,type=ro; }\n')
    print(path, len(data), hashlib.sha256(data).hexdigest())
    for live in (0, 24, 64):
        (tmp/'h.s').write_text(harness(sym, live))
        subprocess.run([TC/'ca65', '-o', tmp/'h.o', tmp/'h.s'], check=True)
        subprocess.run([TC/'ld65', '-C', tmp/'h.cfg', '-o', tmp/'h.bin', tmp/'h.o'], check=True)
        frontier = sym['msh_heap_cur']
        out = subprocess.check_output([os.getenv('A2EMU65', '../tools/a2emu65'),
            '--load', f'main:0x800:{tmp}/main', '--load', f'lcb1:0xd000:{tmp}/lo',
            '--load', f'lchi:0xe000:{tmp}/hi', '--load', f'main:0x300:{tmp}/h.bin',
            '--pc', '0x300', '--halt-pc', '0x780', '--max-cycles', '50000000',
            '--dump', 'main:0x700:3', '--dump', 'main:0:2',
            '--dump', f'main:{frontier}:2'], text=True)
        m = re.search(r'HALT=HALT_PC cycles=(\d+)', out)
        if not m or 'main:$0700: 00 00 AA' not in out or 'main:$0000: 00 BF' not in out:
            sys.exit(out)
        raw = out.split(f'main:${frontier:04X}: ')[1].splitlines()[0]
        span = int.from_bytes(bytes.fromhex(raw), 'little') - sym['__heap_start']
        print(f'  live={live} rounds=20 words={len(WORDS)} cycles={m[1]} heap_span={span}')


with tempfile.TemporaryDirectory() as work:
    for name in sys.argv[1:] or ['build/bin/maux-llvm/msh.bin']:
        bench(Path(name), Path(work))
