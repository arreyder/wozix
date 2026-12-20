#!/usr/bin/env python3
"""check-a2bench12-realinit.py -- A2BENCH 1.2 (A2-2018/A2-2050) end-to-end host gate.

Runs the REAL resident a2bench.res (built from os/maux/a2pxe/bench.c) in a2emu65 and calls the
linked screen_setup() symbol under the exact chain-boot-from-Wozix conditions that produced the
stray '|' on the Commands row:

  * RamWorks bank $C073 left on bank 3 by the previous payload,
  * RAMWRT ($C005) left on Main,
  * 80STORE/$C001 and 80COL/$C00D set, PAGE2/$C055 display latched.

Assertions after screen_setup() (A2-2015 section 2 design):
  * Aux bank 0 $0400-$07FF is all $A0 (the even/display column clear really landed),
  * Main $0400-$07FF is all $A0,
  * Aux bank 3 is untouched ($5A) -- so $C073=0 confined the clear to bank 0,
  * CPU writes are back on Main at the halt.

Unlike check-a2bench12-screenemu.py (a transcription of the proposed sequence), this gate links
against the committed binary, so it fails on the unfixed source too.
"""
import os
import re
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
RES = os.path.join(ROOT, "build/a2pxe/a2bench.res")
MAP = os.path.join(ROOT, "build/a2pxe/a2bench.map")
CAP_AUX = 8

STUB = r"""
        .setcpu "65C02"
        .global start
start:
        ; Chain-boot-from-Wozix leftovers: a previous payload left the RamWorks
        ; bank on 3, RAMWRT on Main, 80STORE/80COL on, PAGE2 latched.
        lda #$03
        sta $C073
        stz $C004                   ; RAMWRT: CPU writes Main
        stz $C001                   ; 80STORE on
        stz $C00D                   ; 80COL on
        stz $C055                   ; PAGE2 display latched
        lda #8
        sta CAPS_ADDR              ; caps |= CAP_AUX (Aux RAM present)
        stz ENH_ADDR               ; enhanced = 0 (skip ALTCHARON)
        jsr SETUP_ADDR             ; screen_setup()
hang:   bra hang
"""
LINKER = """
MEMORY { RAM: start=$0300,size=$0500,type=rw; }
SEGMENTS { CODE: load=RAM,type=rw; }
"""


def run(cmd):
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode != 0:
        print(r.stdout, r.stderr)
        raise SystemExit("FAIL: %s" % " ".join(cmd))
    return r.stdout


def symbol(name):
    with open(MAP) as fh:
        text = fh.read()
    m = re.search(r"^\s+([0-9a-fA-F]{4,6})\s+[0-9a-fA-F]{4,6}\s+\S+\s+\d+\s+%s\s*$" % re.escape(name),
                  text, re.M)
    if not m:
        raise SystemExit("FAIL: symbol %s not in %s" % (name, MAP))
    return int(m.group(1), 16)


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
        print("check-a2bench12-realinit: SKIP (cc65 or a2emu65 not found)")
        return 0
    if not (os.path.exists(RES) and os.path.exists(MAP)):
        print("check-a2bench12-realinit: SKIP (build first: make $PWD/build/a2pxe/a2bench.bin)")
        return 0
    setup, caps, enh = symbol("screen_setup"), symbol("caps"), symbol("enhanced")
    with tempfile.TemporaryDirectory() as tmp:
        src = os.path.join(tmp, "stub.s")
        obj = os.path.join(tmp, "stub.o")
        binf = os.path.join(tmp, "stub.bin")
        cfg = os.path.join(tmp, "link.cfg")
        open(src, "w").write(STUB.replace("SETUP_ADDR", "$%04X" % setup)
                                 .replace("CAPS_ADDR", "$%04X" % caps)
                                 .replace("ENH_ADDR", "$%04X" % enh))
        open(cfg, "w").write(LINKER)
        run([CA65, "-o", obj, src])
        run([LD65, "-C", cfg, "-o", binf, obj])
        junk_main = os.path.join(tmp, "main.bin")
        junk_aux0 = os.path.join(tmp, "aux0.bin")
        junk_aux3 = os.path.join(tmp, "aux3.bin")
        open(junk_main, "wb").write(bytes([0xFF]) * 0x400)
        open(junk_aux0, "wb").write(bytes([0x7C]) * 0x400)   # '|' leftovers from Wozix
        open(junk_aux3, "wb").write(bytes([0x5A]) * 0x400)
        out = run([EMU,
                   "--load", "main:0x0400:%s" % junk_main,
                   "--load", "aux0:0x0400:%s" % junk_aux0,
                   "--load", "aux3:0x0400:%s" % junk_aux3,
                   "--load", "main:0x8000:%s" % RES,
                   "--load", "main:0x0300:%s" % binf,
                   "--pc", "0x0300", "--max-cycles", "2000000",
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
        print("check-a2bench12-realinit: screen_setup=$%04X caps=$%04X main=%s aux0=%s aux3_untouched=%s writes_back_on_main=%s"
              % (setup, caps, ok_main, ok_aux0, ok_aux3, ok_w))
        ok = ok_main and ok_aux0 and ok_aux3 and ok_w
        print("check-a2bench12-realinit: %s" % ("PASS" if ok else "FAIL"))
        return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
