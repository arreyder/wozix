#!/usr/bin/env python3
"""A2-2015: a2emu65 gate for the proposed A2BENCH 1.2 clean screen init.

Assembles the exact clear sequence proposed for bench.c (see
docs/architecture/a2bench-12-fast-flash.md section 2) with ca65 and runs
it in a2emu65 against pre-seeded junk in Main $0400, Aux bank 0 $0400 and
Aux bank 3 $0400 (a non-zero RamWorks bank left over from Wozix).

Asserts: Aux bank 0 and Main $0400-$07FF are all $A0 afterwards, Aux bank
3 is untouched (the $C073=0 reset confines the clear to bank 0), and CPU
writes are back on Main (W=M) when the routine halts.

Usage: scripts/check-a2bench12-screenemu.py  (SKIP exit 0 without cc65/a2emu65)
"""
import os
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CC65BIN = os.path.join(ROOT, "toolchains/.install/cc65/bin")
CA65 = os.path.join(CC65BIN, "ca65")
LD65 = os.path.join(CC65BIN, "ld65")
EMU = os.environ.get("A2EMU65") or "~/wozix/tools/a2emu65"
if not os.path.exists(EMU):
    EMU = shutil.which("a2emu65") or EMU

# The exact proposed sequence (bench.c gets the C form in the design doc;
# the write-only clear must set RAMWRT, not RAMRD, or instruction fetch
# from >= $0200 is redirected to Aux -- see bench_crt.S's stack trampoline).
ASSEMBLY = r"""
        .setcpu "65C02"
        .global start
start:
        ldy #$00
        stz $C073
        stz $C001
        stz $C055
        sta $C005
        lda #$00
        sta $10
        lda #$04
        sta $11
        ldx #$04
        lda #$A0
auxloop:
        sta ($10),y
        iny
        bne auxloop
        inc $11
        inx
        cpx #$08
        bne auxloop
        stz $C004
        stz $C054
        lda #$00
        sta $10
        lda #$04
        sta $11
        ldx #$04
        ldy #$00
        lda #$A0
mainloop:
        sta ($10),y
        iny
        bne mainloop
        inc $11
        inx
        cpx #$08
        bne mainloop
hang:   bra hang
"""
LINKER = """
MEMORY { RAM: start=$0800,size=$F800,type=rw; }
SEGMENTS { CODE: load=RAM,type=rw; }
"""


def run(cmd, **kw):
    r = subprocess.run(cmd, capture_output=True, text=True, **kw)
    if r.returncode != 0:
        print(r.stdout, r.stderr)
        raise SystemExit("FAIL: %s" % " ".join(cmd))
    return r.stdout


def parse_dump(out, region):
    for line in out.splitlines():
        if line.startswith(region + ":"):
            vals = []
            for tok in line.split(":", 1)[1].split():
                try:
                    vals.append(int(tok, 16))
                except ValueError:
                    pass
            return vals
    return []


def main():
    if not (os.path.exists(CA65) and os.path.exists(LD65) and os.path.exists(EMU)):
        print("check-a2bench12-screenemu: SKIP (cc65 or a2emu65 not found)")
        return 0
    with tempfile.TemporaryDirectory() as tmp:
        src = os.path.join(tmp, "probe.s")
        obj = os.path.join(tmp, "probe.o")
        binf = os.path.join(tmp, "probe.bin")
        cfg = os.path.join(tmp, "link.cfg")
        open(src, "w").write(ASSEMBLY)
        open(cfg, "w").write(LINKER)
        run([CA65, "-o", obj, src])
        run([LD65, "-C", cfg, "-o", binf, obj])
        junk_main = os.path.join(tmp, "main.bin")
        junk_aux0 = os.path.join(tmp, "aux0.bin")
        junk_aux3 = os.path.join(tmp, "aux3.bin")
        open(junk_main, "wb").write(bytes([0xFF]) * 0x400)
        open(junk_aux0, "wb").write(bytes([0x7C]) * 0x400)   # '|' leftovers
        open(junk_aux3, "wb").write(bytes([0x5A]) * 0x400)
        out = run([EMU,
                   "--load", "main:0x0400:%s" % junk_main,
                   "--load", "aux0:0x0400:%s" % junk_aux0,
                   "--load", "aux3:0x0400:%s" % junk_aux3,
                   "--load", "main:0x0800:%s" % binf,
                   "--pc", "0x0800", "--max-cycles", "200000",
                   "--dump", "main:0x0400:1024",
                   "--dump", "aux0:0x0400:1024",
                   "--dump", "aux3:0x0400:1024"])
        main_page = parse_dump(out, "main")
        aux0_page = parse_dump(out, "aux0")
        aux3_page = parse_dump(out, "aux3")
        ok_main = len(main_page) == 1024 and all(b == 0xA0 for b in main_page)
        ok_aux0 = len(aux0_page) == 1024 and all(b == 0xA0 for b in aux0_page)
        ok_aux3 = len(aux3_page) == 1024 and all(b == 0x5A for b in aux3_page)
        ok_w = " W=M " in out.splitlines()[0] if out.splitlines() else False
        print("check-a2bench12-screenemu: main=%s aux0=%s aux3_untouched=%s writes_back_on_main=%s"
              % (ok_main, ok_aux0, ok_aux3, ok_w))
        ok = ok_main and ok_aux0 and ok_aux3 and ok_w
        print("check-a2bench12-screenemu: %s" % ("PASS" if ok else "FAIL"))
        return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
