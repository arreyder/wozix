#!/usr/bin/env python3
"""A2-4277: executable a2emu65 proof of the single-page DHGR softswitch,
single-$C073 bounce, mid-bracket IRQ, bank-canary and console-restore contract.

What this runs (host only, zero MAME/Docker):

  1. A 65C02 program enters DHGR Page 1 on the //e model:
        LOWSCR -> CLR80STORE -> HIRES -> SET80COL -> SETAN3 -> TXTCLR -> MIXCLR
     and records every readable status bit ($C018/$C01A-$C01D/$C01F).
  2. Aux-0 $2000-$3FFF write bracket (Main/LC code, SEI masked):
        $C073=0 -> SET80STORE -> PAGE2ON -> write/read $2200,x
        -> PAGE2OFF -> CLR80STORE -> restore $C073=7
     `--irq-latch-at` asserts a level IRQ at the midpoint of that bracket
     (while I=1); the program proves the IRQ is still pending before CLI,
     then delivered immediately after CLI with the Page-1 DHGR state intact.
     The handler also executes the exact patch-0064 sanitize sequence.
  3. Main $2000-$3FFF write bracket (80STORE=1, PAGE2=0, HIRES=1, $C073=7,
     RAMWRT=aux) proves Main routing ignores RAMWRT and the selected RamWorks
     bank while Aux-7 $2300 remains untouched.
  4. Two-pass Main-RAM bounce contract:
        pass 1 (LC routine at $E000, RAMRD=aux/$C073=7): aux7 $1000 -> Main $0800
        pass 2a (SEI, Main): Main bounce $0800 -> Main video $2400
        pass 2b (SEI, 80STORE+PAGE2+HIRES+$C073=0): Main bounce -> Aux-0 $2400
     Aux-0 canaries $1F00-$1FFF and $4000-$40FF, Main canaries, owner aux7
     canaries and relocated CBANK aux5 canaries are all checked byte-for-byte.
  5. Patch-0064 clean path (80STORE=0, PAGE2=1: BIT sees off, writes nothing,
     PAGE2 survives) and leaked path (80STORE=1: LOWSCR then CLR80STORE).
  6. A background-console store write to relocated CBANK aux5 $8000/$9000
     while DHGR is displayed, then:
        - clean exit/release restore (PAGE2OFF before CLR80STORE, AN3 high,
          TXTSET, MIXEDOFF, HIRESOFF, saved COL80 width, $C073 restored), and
        - SIGINT/SIGKILL-style dirty state (80STORE=1, PAGE2=1, HIRES=1,
          COL80=1, AN3 low, graphics/mixed, RAMWRT=aux, $C073=0) followed by
          the same kernel GFX_REAP restore, proving exact canonical text state
          and PAGE1 display lock (DISPLAY_PAGE2 = PAGE2 && !80STORE).
  7. Both initial console widths (40 and 80 columns) are exercised; final
     `--dump-switch-state` confirms exact restore.

Usage:
    scripts/test-dhgr-softswitch-a2emu65.py [--keep] [--emu PATH]

By default this uses tools/a2emu65 and rebuilds it with `make -C tools a2emu65`
if it is missing or older than tools/a2emu65.c (honoring A2_MAKE_JOBS).
"""

import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

# Apple //e softswitch addresses
CLR80STORE = 0xC000
SET80STORE = 0xC001
RAMRDMAIN = 0xC002
RAMRDAUX = 0xC003
RAMWRTMAIN = 0xC004
RAMWRTAUX = 0xC005
ALTZPMAIN = 0xC008
ALTZPAUX = 0xC009
COL80OFF = 0xC00C
COL80ON = 0xC00D
TEXTMODEOFF = 0xC050
TEXTMODEON = 0xC051
MIXEDOFF = 0xC052
MIXEDON = 0xC053
PAGE2OFF = 0xC054
PAGE2ON = 0xC055
HIRESOFF = 0xC056
HIRESON = 0xC057
AN3DHGR = 0xC05E
AN3HGR = 0xC05F
BANKSEL = 0xC073

RD80STORE = 0xC018
RDTEXT = 0xC01A
RDMIX = 0xC01B
RDPAGE2 = 0xC01C
RDHIRES = 0xC01D
RDCOL80 = 0xC01F

# Main memory layout (all below $0400 so 80STORE never remaps it)
RESULT = 0x0300          # 0x98-byte result/mailbox window
IRQ_COUNT = 0x0380
IRQ_SNAP = 0x0381        # 6 bytes: RD80STORE,PAGE2,HIRES,TEXT,MIX,COL80
IRQ_BEFORE = 0x0387
IRQ_AFTER = 0x0388
SAVED_COL80 = 0x0390
MARK = 0x03E0            # 16 stage markers $03E0-$03EF
WANT_COL80 = 0x03F0      # --load input byte 0/1
HALT_ACTIVE = 0x03F1     # --load input byte 0/1 (halt right after activation)
HALT_PC = 0x03F8

AUX_PAT = bytes([0xA1, 0xA2, 0xA3, 0xA4, 0xA5, 0xA6, 0xA7, 0xA8])
MAIN_PAT = bytes([0xB1, 0xB2, 0xB3, 0xB4, 0xB5, 0xB6, 0xB7, 0xB8])
BG_PAT = bytes([0xC1, 0xC2, 0xC3, 0xC4, 0xC5, 0xC6, 0xC7, 0xC8])
BG_PAT2 = bytes([0xD1, 0xD2, 0xD3, 0xD4, 0xD5, 0xD6, 0xD7, 0xD8])
BOUNCE_PAT = bytes([(0x21 + 5 * i) & 0xFF for i in range(40)])

CBANK_TEST = 5           # 9-bank example: banks-4 = 5 (Option C KEXT bank)


class Asm:
    """Tiny deterministic 65C02 emitter with labels and relative branches."""

    def __init__(self, origin):
        self.origin = origin
        self.code = bytearray()
        self.labels = {}
        self.fixups = []

    def here(self):
        return self.origin + len(self.code)

    def label(self, name):
        if name in self.labels:
            raise ValueError("duplicate label %s" % name)
        self.labels[name] = self.here()

    def emit(self, *vals):
        for v in vals:
            self.code.append(v & 0xFF)

    def emit_bytes(self, data):
        self.code.extend(data)

    def b(self, opcode, target):
        self.fixups.append((len(self.code), opcode, target))
        self.emit(opcode, 0)

    # instructions
    def sei(self): self.emit(0x78)
    def cli(self): self.emit(0x58)
    def cld(self): self.emit(0xD8)
    def nop(self): self.emit(0xEA)
    def pha(self): self.emit(0x48)
    def pla(self): self.emit(0x68)
    def php(self): self.emit(0x08)
    def plp(self): self.emit(0x28)
    def rti(self): self.emit(0x40)
    def rts(self): self.emit(0x60)
    def txs(self): self.emit(0x9A)
    def tax(self): self.emit(0xAA)
    def txa(self): self.emit(0x8A)
    def inx(self): self.emit(0xE8)
    def iny(self): self.emit(0xC8)
    def dex(self): self.emit(0xCA)
    def dey(self): self.emit(0x88)
    def bne(self, t): self.b(0xD0, t)
    def beq(self, t): self.b(0xF0, t)
    def bpl(self, t): self.b(0x10, t)
    def bmi(self, t): self.b(0x30, t)
    def bra(self, t): self.b(0x80, t)
    def lda_imm(self, v): self.emit(0xA9, v)
    def ldx_imm(self, v): self.emit(0xA2, v)
    def ldy_imm(self, v): self.emit(0xA0, v)
    def cpx_imm(self, v): self.emit(0xE0, v)
    def cpy_imm(self, v): self.emit(0xC0, v)
    def lda_abs(self, a): self.emit(0xAD, a, a >> 8)
    def lda_abs_x(self, a): self.emit(0xBD, a, a >> 8)
    def lda_abs_y(self, a): self.emit(0xB9, a, a >> 8)
    def lda_zp_y(self, zp): self.emit(0xB1, zp)
    def sta_abs(self, a): self.emit(0x8D, a, a >> 8)
    def sta_abs_x(self, a): self.emit(0x9D, a, a >> 8)
    def sta_abs_y(self, a): self.emit(0x99, a, a >> 8)
    def sta_zp_y(self, zp): self.emit(0x91, zp)
    def stz_abs(self, a): self.emit(0x9C, a, a >> 8)
    def bit_abs(self, a): self.emit(0x2C, a, a >> 8)
    def jmp(self, a): self.emit(0x4C, a, a >> 8)
    def jsr(self, a): self.emit(0x20, a, a >> 8)
    def inc_abs(self, a): self.emit(0xEE, a, a >> 8)

    def assemble(self):
        for pos, opcode, target in self.fixups:
            if target not in self.labels:
                raise ValueError("undefined label %s" % target)
            delta = self.labels[target] - (self.origin + pos + 2)
            if not -128 <= delta <= 127:
                raise ValueError("branch out of range to %s (%d)" % (target, delta))
            self.code[pos + 1] = delta & 0xFF
        return bytes(self.code)


def mark(a, n):
    a.stz_abs(MARK + n)


def snap_status(a, base):
    for i, addr in enumerate((RD80STORE, RDPAGE2, RDHIRES, RDTEXT, RDMIX, RDCOL80)):
        a.lda_abs(addr)
        a.sta_abs(base + i)


def emit_activation(a):
    """Canonical Page-1 single-page DHGR display mode, under SEI."""
    a.stz_abs(PAGE2OFF)
    a.stz_abs(CLR80STORE)
    a.stz_abs(HIRESON)
    a.stz_abs(COL80ON)
    a.stz_abs(AN3DHGR)
    a.stz_abs(TEXTMODEOFF)
    a.stz_abs(MIXEDOFF)


def emit_restore(a, tag):
    """GFX_REAP / release sequence: canonical text console restore under SEI."""
    a.sei()
    a.stz_abs(RAMRDMAIN)
    a.stz_abs(RAMWRTMAIN)
    a.stz_abs(ALTZPMAIN)
    a.stz_abs(PAGE2OFF)   # LOWSCR before CLR80STORE: no Page-2 snap
    a.stz_abs(CLR80STORE)
    a.stz_abs(AN3HGR)     # ordinary AN3 high
    a.stz_abs(TEXTMODEON)
    a.stz_abs(MIXEDOFF)
    a.stz_abs(HIRESOFF)
    a.lda_abs(SAVED_COL80)
    a.beq(tag + "_40")
    a.stz_abs(COL80ON)
    a.bra(tag + "_done")
    a.label(tag + "_40")
    a.stz_abs(COL80OFF)
    a.label(tag + "_done")
    a.lda_imm(7)          # caller/kernel bank restored, never leave $C073=0
    a.sta_abs(BANKSEL)


def emit_patch0064(a, tag):
    """Exact patch-0064 KERN_ENTRY sanitize: BIT $C018; BPL ok; LOWSCR; CLR80STORE."""
    a.php()
    a.bit_abs(RD80STORE)
    a.bpl(tag + "_ok")
    a.sta_abs(PAGE2OFF)
    a.sta_abs(CLR80STORE)
    a.label(tag + "_ok")
    a.plp()


def build_main():
    a = Asm(0x4000)
    a.label("start")
    a.sei()
    a.cld()
    a.ldx_imm(0xF0)
    a.txs()
    a.stz_abs(IRQ_COUNT)
    # canonical text console steady state
    a.stz_abs(CLR80STORE)
    a.stz_abs(PAGE2OFF)
    a.stz_abs(HIRESOFF)
    a.stz_abs(TEXTMODEON)
    a.stz_abs(MIXEDOFF)
    a.stz_abs(AN3HGR)
    a.stz_abs(RAMRDMAIN)
    a.stz_abs(RAMWRTMAIN)
    a.stz_abs(ALTZPMAIN)
    a.stz_abs(BANKSEL)
    # configured console width
    a.lda_abs(WANT_COL80)
    a.beq("col40")
    a.stz_abs(COL80ON)
    a.bra("width_done")
    a.label("col40")
    a.stz_abs(COL80OFF)
    a.label("width_done")
    a.lda_abs(RDCOL80)
    a.sta_abs(SAVED_COL80)

    # ---- activation: DHGR Page 1 ----
    a.sei()
    emit_activation(a)
    snap_status(a, RESULT)
    mark(a, 0)
    a.lda_abs(HALT_ACTIVE)
    a.beq("go_on")
    a.jmp(HALT_PC)
    a.label("go_on")

    # ---- Aux-0 bracket with pending IRQ ----
    mark(a, 1)
    a.sei()
    a.stz_abs(BANKSEL)             # $C073 = 0 (displayed aux bank)
    a.stz_abs(SET80STORE)
    a.stz_abs(PAGE2ON)
    snap_status(a, RESULT + 0x06)
    a.ldx_imm(0)
    a.label("aux_wr_lp")
    a.lda_abs_x(a.labels.get("aux_pat", 0) or 0)  # patched below
    aux_wr_lda = len(a.code) - 3
    a.sta_abs_x(0x2200)
    a.inx()
    a.cpx_imm(8)
    a.bne("aux_wr_lp")
    a.ldx_imm(0)
    a.label("aux_rd_lp")
    a.lda_abs_x(0x2200)
    a.sta_abs_x(RESULT + 0x10)
    a.inx()
    a.cpx_imm(8)
    a.bne("aux_rd_lp")
    a.stz_abs(PAGE2OFF)            # LOWSCR before CLR80STORE
    a.stz_abs(CLR80STORE)
    a.lda_imm(7)                   # owner/caller bank restored
    a.sta_abs(BANKSEL)
    a.lda_abs(IRQ_COUNT)
    a.sta_abs(IRQ_BEFORE)          # must still be 0: IRQ held pending by SEI
    mark(a, 2)
    a.cli()
    a.nop()
    a.nop()
    a.nop()
    a.nop()
    a.lda_abs(IRQ_COUNT)
    a.sta_abs(IRQ_AFTER)           # now 1: delivered after bracket + CLI

    # ---- Main $2000-$3FFF bracket (PAGE2=0, selected bank irrelevant) ----
    mark(a, 3)
    a.sei()
    a.lda_imm(7)
    a.sta_abs(BANKSEL)             # prove Main routing ignores $C073
    a.stz_abs(SET80STORE)
    a.stz_abs(PAGE2OFF)
    snap_status(a, RESULT + 0x18)
    a.stz_abs(RAMWRTAUX)           # prove Main aperture ignores RAMWRT=aux
    a.ldx_imm(0)
    a.label("main_wr_lp")
    a.lda_abs_x(a.labels.get("main_pat", 0) or 0)
    main_wr_lda = len(a.code) - 3
    a.sta_abs_x(0x2300)
    a.inx()
    a.cpx_imm(8)
    a.bne("main_wr_lp")
    a.stz_abs(RAMWRTMAIN)          # restore Main writes before result mailbox
    a.ldx_imm(0)
    a.label("main_rd_lp")
    a.lda_abs_x(0x2300)
    a.sta_abs_x(RESULT + 0x20)
    a.inx()
    a.cpx_imm(8)
    a.bne("main_rd_lp")
    a.stz_abs(CLR80STORE)
    a.lda_imm(7)
    a.sta_abs(BANKSEL)
    mark(a, 4)
    a.cli()
    a.nop()

    # ---- two-pass Main-RAM bounce: aux7 $1000 -> Main $0800 -> Main/Aux0 $2400 ----
    mark(a, 5)
    a.sei()
    a.lda_imm(7)
    a.sta_abs(BANKSEL)
    a.stz_abs(CLR80STORE)
    a.stz_abs(PAGE2OFF)
    a.stz_abs(RAMRDMAIN)
    a.stz_abs(RAMWRTMAIN)
    a.stz_abs(ALTZPMAIN)
    a.jsr(0xE000)                  # LC pass 1: RAMRD=aux7 -> Main $0800
    # pass 2a: Main bounce -> Main video $2400 (80STORE off)
    a.stz_abs(CLR80STORE)
    a.stz_abs(PAGE2OFF)
    a.stz_abs(RAMWRTMAIN)
    a.ldx_imm(0)
    a.label("b_main_lp")
    a.lda_abs_x(0x0800)
    a.sta_abs_x(0x2400)
    a.inx()
    a.cpx_imm(40)
    a.bne("b_main_lp")
    # pass 2b: Main bounce -> Aux-0 $2400 via 80STORE+PAGE2+HIRES+$C073=0
    a.stz_abs(BANKSEL)
    a.stz_abs(SET80STORE)
    a.stz_abs(PAGE2ON)
    a.ldx_imm(0)
    a.label("b_aux_lp")
    a.lda_abs_x(0x0800)            # $0800 is outside 80STORE apertures -> Main
    a.sta_abs_x(0x2400)            # -> selected aux bank 0
    a.inx()
    a.cpx_imm(40)
    a.bne("b_aux_lp")
    a.stz_abs(PAGE2OFF)
    a.stz_abs(CLR80STORE)
    a.lda_imm(7)
    a.sta_abs(BANKSEL)
    mark(a, 6)
    a.cli()
    a.nop()

    # ---- patch-0064 clean vs leaked path (isolated sanitize contract) ----
    mark(a, 7)
    a.sei()
    a.stz_abs(CLR80STORE)
    a.stz_abs(PAGE2ON)             # 80STORE=0, PAGE2=1: clean path must keep it
    emit_patch0064(a, "p64clean")
    a.lda_abs(RD80STORE)
    a.sta_abs(RESULT + 0x40)
    a.lda_abs(RDPAGE2)
    a.sta_abs(RESULT + 0x41)
    a.stz_abs(SET80STORE)          # leaked bracket state: 80STORE=1 + PAGE2=1
    a.stz_abs(PAGE2ON)
    emit_patch0064(a, "p64dirty")
    a.lda_abs(RD80STORE)
    a.sta_abs(RESULT + 0x42)
    a.lda_abs(RDPAGE2)
    a.sta_abs(RESULT + 0x43)
    snap_status(a, RESULT + 0x44)  # DHGR state preserved by clean BIT branch
    a.stz_abs(PAGE2OFF)
    a.stz_abs(CLR80STORE)
    mark(a, 8)
    a.cli()
    a.nop()

    # ---- background console store write to relocated CBANK (aux5) ----
    mark(a, 9)
    a.sei()
    a.lda_imm(CBANK_TEST)
    a.sta_abs(BANKSEL)
    a.stz_abs(RAMWRTAUX)
    a.ldx_imm(0)
    a.label("bg_lp1")
    a.lda_abs_x(a.labels.get("bg_pat", 0) or 0)
    bg1_lda = len(a.code) - 3
    a.sta_abs_x(0x8000)            # CBANK VCS_C0 relocated slot
    a.inx()
    a.cpx_imm(8)
    a.bne("bg_lp1")
    a.ldx_imm(0)
    a.label("bg_lp2")
    a.lda_abs_x(a.labels.get("bg_pat2", 0) or 0)
    bg2_lda = len(a.code) - 3
    a.sta_abs_x(0x9000)            # CBANK VCS_C1 relocated slot
    a.inx()
    a.cpx_imm(8)
    a.bne("bg_lp2")
    a.stz_abs(RAMWRTMAIN)
    a.lda_imm(7)
    a.sta_abs(BANKSEL)
    mark(a, 10)
    a.cli()
    a.nop()

    # ---- clean console restore (normal exit) ----
    mark(a, 11)
    emit_restore(a, "restore_clean")
    mark(a, 12)
    a.cli()
    a.nop()
    a.nop()

    # ---- SIMULATED SIGINT/SIGKILL DIRTY STATE + kernel GFX_REAP restore ----
    mark(a, 13)
    a.sei()
    a.stz_abs(BANKSEL)             # killed while $C073=0
    a.stz_abs(RAMWRTAUX)           # leaked RAMWRT=aux
    a.stz_abs(HIRESON)
    a.stz_abs(COL80ON)
    a.stz_abs(AN3DHGR)
    a.stz_abs(TEXTMODEOFF)
    a.stz_abs(MIXEDOFF)
    a.stz_abs(SET80STORE)
    a.stz_abs(PAGE2ON)             # leaked 80STORE=1 + PAGE2=1 (Page 1 locked)
    mark(a, 14)
    emit_restore(a, "restore_reap")
    snap_status(a, RESULT + 0x30)
    mark(a, 15)
    # ---- read-triggered $C050-$C057 switches (EMU-01) ----
    a.sei()
    a.bit_abs(TEXTMODEOFF)         # read $C050 -> TEXT off
    a.lda_abs(RDTEXT)
    a.sta_abs(RESULT + 0x50)
    a.bit_abs(TEXTMODEON)          # read $C051 -> TEXT on
    a.lda_abs(RDTEXT)
    a.sta_abs(RESULT + 0x51)
    a.bit_abs(MIXEDON)             # read $C053 -> MIX on
    a.lda_abs(RDMIX)
    a.sta_abs(RESULT + 0x52)
    a.bit_abs(MIXEDOFF)            # read $C052 -> MIX off
    a.lda_abs(RDMIX)
    a.sta_abs(RESULT + 0x53)
    a.bit_abs(PAGE2ON)             # read $C055 -> PAGE2 on
    a.lda_abs(RDPAGE2)
    a.sta_abs(RESULT + 0x54)
    a.bit_abs(PAGE2OFF)            # read $C054 -> PAGE2 off
    a.lda_abs(RDPAGE2)
    a.sta_abs(RESULT + 0x55)
    a.bit_abs(HIRESON)             # read $C057 -> HIRES on
    a.lda_abs(RDHIRES)
    a.sta_abs(RESULT + 0x56)
    a.bit_abs(HIRESOFF)            # read $C056 -> HIRES off
    a.lda_abs(RDHIRES)
    a.sta_abs(RESULT + 0x57)
    a.bit_abs(SET80STORE)          # read of write-only $C001 must not trigger
    a.lda_abs(RD80STORE)
    a.sta_abs(RESULT + 0x58)
    a.cli()
    a.nop()
    a.jmp(HALT_PC)
    a.label("halt")

    # data tables after code (labels resolved at assemble)
    for name, data in (("aux_pat", AUX_PAT), ("main_pat", MAIN_PAT),
                       ("bg_pat", BG_PAT), ("bg_pat2", BG_PAT2)):
        while len(a.code) & 1:
            a.emit(0xEA)
        a.label(name)
        a.emit_bytes(data)

    # Patch the three data-table operands now that labels exist.
    for off, name in ((aux_wr_lda, "aux_pat"),
                      (main_wr_lda, "main_pat"),
                      (bg1_lda, "bg_pat"),
                      (bg2_lda, "bg_pat2")):
        addr = a.labels[name]
        a.code[off + 1] = addr & 0xFF
        a.code[off + 2] = addr >> 8
    return a.assemble(), a.labels


def build_handler():
    a = Asm(0x5000)
    a.pha()
    a.inc_abs(IRQ_COUNT)
    snap_status(a, IRQ_SNAP)
    emit_patch0064(a, "handler")
    a.pla()
    a.rti()
    return a.assemble()


def build_pass1():
    """LC-resident pass 1: aux[7] $1000-$1027 -> Main $0800-$0827.

    Executes at $E000 (LC high, unaffected by RAMRD), under --lc-ram.
    """
    a = Asm(0xE000)
    a.stz_abs(RAMRDAUX)            # fetch stays in LC; data reads aux bank 7
    a.stz_abs(RAMWRTMAIN)          # bounce stores land in Main
    a.ldx_imm(0)
    a.label("lp")
    a.lda_abs_x(0x1000)
    a.sta_abs_x(0x0800)
    a.inx()
    a.cpx_imm(40)
    a.bne("lp")
    a.stz_abs(RAMRDMAIN)
    a.rts()
    return a.assemble()


def pattern(seed, n):
    return bytes((seed + i * 7) & 0xFF for i in range(n))


def seed_files(tmp):
    """Create --load files for canaries, sentinels and source patterns."""
    files = {}

    def blob(name, data):
        path = os.path.join(tmp, name)
        with open(path, "wb") as f:
            f.write(data)
        files[name] = path

    # Main/Aux0/aux7/aux5 seeds and canaries
    blob("main_1f00.bin", pattern(0x11, 0x100))
    blob("main_6000.bin", pattern(0x12, 0x100))
    blob("main_2200.bin", bytes([0xE1]) * 0x10)
    blob("main_2300.bin", bytes([0xE2]) * 0x10)
    blob("main_2400.bin", bytes([0xE3]) * 0x40)
    blob("aux0_1f00.bin", pattern(0x21, 0x100))
    blob("aux0_2200.bin", bytes([0xD1]) * 0x10)
    blob("aux0_2300.bin", bytes([0xD2]) * 0x10)
    blob("aux0_2400.bin", bytes([0xD3]) * 0x40)
    blob("aux0_4000.bin", pattern(0x22, 0x100))
    blob("aux7_0f00.bin", pattern(0x31, 0x100) + BOUNCE_PAT + pattern(0x32, 0x200 - 0x100 - len(BOUNCE_PAT)))
    blob("aux7_1f00.bin", pattern(0x33, 0x100))
    blob("aux7_2000.bin", pattern(0x34, 0x100))
    blob("aux7_2300.bin", pattern(0x36, 0x10))
    blob("aux7_4000.bin", pattern(0x35, 0x100))
    blob("aux5_8000.bin", bytes([0xEE]) * 8 + pattern(0x41, 0x108))
    blob("aux5_9000.bin", bytes([0xDD]) * 8 + pattern(0x42, 0x108))
    return files


def run_emu(emu, tmp, files, want_col80, halt_active=0, latch_at=None,
            trace=False):
    code, _ = build_main()
    handler = build_handler()
    pass1 = build_pass1()
    blob = lambda name, data: write_blob(tmp, name, data)
    main_path = blob("main_%d_%d.bin" % (want_col80, halt_active), code)
    handler_path = blob("handler.bin", handler)
    pass1_path = blob("pass1.bin", pass1)
    vec_path = blob("vec.bin", bytes([0x00, 0x50]))  # $5000 little-endian
    want_path = blob("want_%d.bin" % want_col80, bytes([want_col80]))
    halt_path = blob("haltact_%d.bin" % halt_active, bytes([halt_active]))

    args = [emu, "--lc-ram", "--video-mmu",
            "--load", "main:0x4000:" + main_path,
            "--load", "main:0x5000:" + handler_path,
            "--load", "lchi:0xE000:" + pass1_path,
            "--load", "lchi:0xFFFE:" + vec_path,
            "--load", "rom:0xFFFE:" + vec_path,
            "--load", "main:0x03F0:" + want_path,
            "--load", "main:0x03F1:" + halt_path,
            "--pc", "0x4000", "--halt-pc", "0x%04X" % HALT_PC,
            "--max-cycles", "400000", "--dump-switch-state"]
    if trace:
        args += ["--trace"]
    if latch_at is not None:
        args += ["--irq-latch-at", str(latch_at)]
    for region, addr, name in (
            ("main", 0x1F00, "main_1f00.bin"),
            ("main", 0x6000, "main_6000.bin"),
            ("main", 0x2200, "main_2200.bin"),
            ("main", 0x2300, "main_2300.bin"),
            ("main", 0x2400, "main_2400.bin"),
            ("aux0", 0x1F00, "aux0_1f00.bin"),
            ("aux0", 0x2200, "aux0_2200.bin"),
            ("aux0", 0x2300, "aux0_2300.bin"),
            ("aux0", 0x2400, "aux0_2400.bin"),
            ("aux0", 0x4000, "aux0_4000.bin"),
            ("aux7", 0x0F00, "aux7_0f00.bin"),
            ("aux7", 0x1F00, "aux7_1f00.bin"),
            ("aux7", 0x2000, "aux7_2000.bin"),
            ("aux7", 0x2300, "aux7_2300.bin"),
            ("aux7", 0x4000, "aux7_4000.bin"),
            ("aux5", 0x8000, "aux5_8000.bin"),
            ("aux5", 0x9000, "aux5_9000.bin")):
        args += ["--load", "%s:0x%04X:%s" % (region, addr, files[name])]
    # dump list <= 16
    dumps = [
        ("main", 0x0300, 0x98),
        ("main", 0x1F00, 0x100),
        ("main", 0x6000, 0x100),
        ("main", 0x2200, 0x110),
        ("main", 0x2400, 0x40),
        ("aux0", 0x1F00, 0x100),
        ("aux0", 0x2200, 0x110),
        ("aux0", 0x2400, 0x40),
        ("aux0", 0x4000, 0x100),
        ("aux5", 0x8000, 0x110),
        ("aux5", 0x9000, 0x110),
        ("aux7", 0x0F00, 0x200),
        ("aux7", 0x1F00, 0x100),
        ("aux7", 0x2000, 0x100),
        ("aux7", 0x2300, 0x10),
        ("aux7", 0x4000, 0x100),
    ]
    for region, addr, n in dumps:
        args += ["--dump", "%s:0x%04X:0x%X" % (region, addr, n)]
    r = subprocess.run(args, capture_output=True, text=True)
    if r.returncode != 0:
        raise AssertionError("a2emu65 failed rc=%d\n%s\n%s" %
                             (r.returncode, r.stdout[-2000:], r.stderr[-2000:]))
    return r.stdout


def write_blob(tmp, name, data):
    path = os.path.join(tmp, name)
    with open(path, "wb") as f:
        f.write(data)
    return path


def parse_output(out):
    halt = None
    switches = {}
    dumps = {}
    trace = []
    for line in out.splitlines():
        m = re.match(r"^HALT=(\S+) cycles=(\d+) PC=\$([0-9A-Fa-f]{4})", line)
        if m:
            halt = {"reason": m.group(1), "cycles": int(m.group(2)),
                    "pc": int(m.group(3), 16)}
            continue
        if line.startswith("VIDEO_MMU="):
            for tok in line.split():
                k, v = tok.split("=", 1)
                if v.startswith("$"):
                    switches[k] = int(v[1:], 16)
                else:
                    switches[k] = int(v)
            continue
        m = re.match(r"^([a-z0-9]+):\$([0-9A-Fa-f]{4}):((?: [0-9A-Fa-f]{2})+)",
                     line)
        if m:
            dumps[(m.group(1), int(m.group(2), 16))] = bytes.fromhex(m.group(3))
            continue
        m = re.match(r"^\s*(\d+)\s+\$([0-9A-Fa-f]{4})\s+(.{18})", line)
        if m:
            trace.append((int(m.group(1)), int(m.group(2), 16),
                          m.group(3).strip().lower()))
    if halt is None:
        raise AssertionError("no HALT line:\n" + out[-2000:])
    return halt, switches, dumps, trace


def trace_find(trace, text, start=0, end=None):
    if end is None:
        end = len(trace)
    for i in range(start, end):
        if trace[i][2] == text:
            return i
    return -1


def trace_window(trace, marker):
    start = trace_find(trace, "stz $%04x" % (MARK + marker))
    if start < 0:
        raise AssertionError("missing marker %d" % marker)
    return start


def verify_trace(trace):
    # Activation ordering: PAGE2OFF < CLR80STORE < HIRES < COL80 < AN3 <
    # TXTCLR < MIXCLR
    names = ["stz $c057", "stz $c00d", "stz $c05e", "stz $c050", "stz $c052"]
    pos = []
    cur = 0
    for name in names:
        i = trace_find(trace, name, cur)
        if i < 0:
            raise AssertionError("activation missing %s" % name)
        pos.append(i)
        cur = i + 1
    if pos != sorted(pos):
        raise AssertionError("activation sequence out of order: %s" % pos)
    act_hires = trace_find(trace, "stz $c057")
    act_p2 = -1
    act_clr = -1
    for i in range(act_hires - 1, -1, -1):
        if trace[i][2] == "stz $c000" and act_clr < 0:
            act_clr = i
        elif trace[i][2] == "stz $c054" and act_p2 < 0:
            act_p2 = i
        if act_p2 >= 0 and act_clr >= 0:
            break
    if act_p2 < 0 or act_clr < 0 or not (act_p2 < act_clr < act_hires):
        raise AssertionError("activation PAGE2OFF/CLR80STORE order broken")

    # Aux-0 bracket: SEI before SET80STORE; SET80STORE < PAGE2ON < PAGE2OFF <
    # CLR80STORE; no CLI between markers 1 and 2.
    s1, e1 = trace_window(trace, 1), trace_window(trace, 2)
    if trace_find(trace, "cli", s1, e1) >= 0:
        raise AssertionError("CLI inside aux bracket window")
    if trace_find(trace, "sei", s1, e1) < 0:
        raise AssertionError("aux bracket lacks SEI")
    aux_set = trace_find(trace, "stz $c001", s1, e1)
    aux_p2on = trace_find(trace, "stz $c055", s1, e1)
    aux_p2off = trace_find(trace, "stz $c054", aux_p2on, e1)
    aux_clr80 = trace_find(trace, "stz $c000", aux_p2off, e1)
    if min(aux_set, aux_p2on, aux_p2off, aux_clr80) < 0 or not (
            aux_set < aux_p2on < aux_p2off < aux_clr80):
        raise AssertionError("aux bracket switch order broken")

    # Mid-bracket latch cycle: midpoint of SET80STORE -> PAGE2OFF
    entry_cycle = trace[aux_set][0]
    exit_cycle = trace[aux_p2off][0]
    if exit_cycle - entry_cycle < 20:
        raise AssertionError("aux bracket too short for midpoint IRQ")
    latch_cycle = (entry_cycle + exit_cycle) // 2

    # Main bracket: $C001 < $C054 < RAMWRT aux < RAMWRT main < $C000,
    # no $C055, no CLI.
    s3, e3 = trace_window(trace, 3), trace_window(trace, 4)
    if trace_find(trace, "cli", s3, e3) >= 0:
        raise AssertionError("CLI inside main bracket window")
    if trace_find(trace, "stz $c055", s3, e3) >= 0:
        raise AssertionError("PAGE2ON inside Main bracket")
    m_set = trace_find(trace, "stz $c001", s3, e3)
    m_p2off = trace_find(trace, "stz $c054", s3, e3)
    m_waux = trace_find(trace, "stz $c005", m_p2off, e3)
    m_wmain = trace_find(trace, "stz $c004", m_waux, e3)
    m_clr = trace_find(trace, "stz $c000", m_wmain, e3)
    if min(m_set, m_p2off, m_waux, m_wmain, m_clr) < 0 or not (
            m_set < m_p2off < m_waux < m_wmain < m_clr):
        raise AssertionError("Main bracket switch/RAMWRT order broken")

    # Bounce window: pass1 JSR, then 80STORE+PAGE2(aux) bracket and clean exit.
    s5, e5 = trace_window(trace, 5), trace_window(trace, 6)
    if trace_find(trace, "jsr $e000", s5, e5) < 0:
        raise AssertionError("bounce pass1 LC JSR missing")
    if trace_find(trace, "cli", s5, e5) >= 0:
        raise AssertionError("CLI inside bounce window")
    b_set = trace_find(trace, "stz $c001", s5, e5)
    b_p2on = trace_find(trace, "stz $c055", b_set, e5)
    b_p2off = trace_find(trace, "stz $c054", b_p2on, e5)
    b_clr = trace_find(trace, "stz $c000", b_p2off, e5)
    if min(b_set, b_p2on, b_p2off, b_clr) < 0 or not (
            b_set < b_p2on < b_p2off < b_clr):
        raise AssertionError("bounce aux bracket order broken")

    # patch-0064: clean window has BIT but no STA $C054/$C000; dirty window does.
    s7, e7 = trace_window(trace, 7), trace_window(trace, 8)
    first_bit = trace_find(trace, "bit $c018", s7, e7)
    if first_bit < 0:
        raise AssertionError("patch-0064 clean BIT missing")
    second_bit = trace_find(trace, "bit $c018", first_bit + 1, e7)
    if second_bit < 0:
        raise AssertionError("patch-0064 dirty BIT missing")
    clean_c54 = trace_find(trace, "sta $c054", first_bit + 1, second_bit)
    if clean_c54 >= 0:
        raise AssertionError("patch-0064 clean path wrote PAGE2OFF")
    clean_c00 = trace_find(trace, "sta $c000", first_bit + 1, second_bit)
    if clean_c00 >= 0:
        raise AssertionError("patch-0064 clean path wrote CLR80STORE")
    dirty_c54 = trace_find(trace, "sta $c054", second_bit, e7)
    dirty_c00 = trace_find(trace, "sta $c000", dirty_c54, e7) if dirty_c54 >= 0 else -1
    if dirty_c54 < 0 or dirty_c00 < 0 or dirty_c54 > dirty_c00:
        raise AssertionError("patch-0064 dirty path order broken")

    # Background CBANK write: $C073=5, RAMWRT aux, restore main.
    s9, e9 = trace_window(trace, 9), trace_window(trace, 10)
    if trace_find(trace, "lda #$05", s9, e9) < 0:
        raise AssertionError("CBANK=5 load missing")
    if trace_find(trace, "stz $c005", s9, e9) < 0:
        raise AssertionError("RAMWRT aux missing")
    if trace_find(trace, "stz $c004", s9, e9) < 0:
        raise AssertionError("RAMWRT main restore missing")

    # Clean restore ordering: LOWSCR before CLR80STORE, then AN3 high, TXT,
    # MIX off, HIRES off.
    s11, e11 = trace_window(trace, 11), trace_window(trace, 12)
    if trace_find(trace, "cli", s11, e11) >= 0:
        raise AssertionError("CLI inside clean restore")
    r_p2 = trace_find(trace, "stz $c054", s11, e11)
    r_80 = trace_find(trace, "stz $c000", r_p2, e11)
    r_an3 = trace_find(trace, "stz $c05f", r_80, e11)
    r_txt = trace_find(trace, "stz $c051", r_an3, e11)
    r_mix = trace_find(trace, "stz $c052", r_txt, e11)
    r_hi = trace_find(trace, "stz $c056", r_mix, e11)
    if min(r_p2, r_80, r_an3, r_txt, r_mix, r_hi) < 0 or not (
            r_p2 < r_80 < r_an3 < r_txt < r_mix < r_hi):
        raise AssertionError("clean restore switch order broken")
    if trace_find(trace, "stz $c00c", r_hi, e11) < 0 and \
       trace_find(trace, "stz $c00d", r_hi, e11) < 0:
        raise AssertionError("clean restore did not restore console width")

    # Dirty reaper restore: same safe order from leaked 80STORE/PAGE2 state.
    s14, e14 = trace_window(trace, 14), trace_window(trace, 15)
    if trace_find(trace, "cli", s14, e14) >= 0:
        raise AssertionError("CLI inside reaper restore")
    d_p2 = trace_find(trace, "stz $c054", s14, e14)
    d_80 = trace_find(trace, "stz $c000", d_p2, e14)
    d_an3 = trace_find(trace, "stz $c05f", d_80, e14)
    d_txt = trace_find(trace, "stz $c051", d_an3, e14)
    d_mix = trace_find(trace, "stz $c052", d_txt, e14)
    d_hi = trace_find(trace, "stz $c056", d_mix, e14)
    if min(d_p2, d_80, d_an3, d_txt, d_mix, d_hi) < 0 or not (
            d_p2 < d_80 < d_an3 < d_txt < d_mix < d_hi):
        raise AssertionError("dirty reaper restore switch order broken")
    return latch_cycle


def expect(cond, msg, failures):
    if not cond:
        failures.append(msg)


def check_results(out, saved_width, latch_cycle, failures):
    halt, switches, dumps, _ = parse_output(out)
    expect(halt["reason"] == "HALT_PC", "halt reason %s" % halt["reason"], failures)
    expect(halt["pc"] == HALT_PC, "halt PC $%04X" % halt["pc"], failures)
    main = dumps[("main", 0x0300)]

    def m(off):
        return main[off]

    # activation readback
    act = list(main[0x00:0x06])
    expect(act == [0x00, 0x00, 0x80, 0x00, 0x00, 0x80],
           "activation status %s" % act, failures)
    # aux bracket readback
    brk = list(main[0x06:0x0C])
    expect(brk == [0x80, 0x80, 0x80, 0x00, 0x00, 0x80],
           "aux bracket status %s" % brk, failures)
    expect(main[0x10:0x18] == AUX_PAT,
           "aux readback %s" % main[0x10:0x18].hex(), failures)
    # main bracket readback
    mb = list(main[0x18:0x1E])
    expect(mb == [0x80, 0x00, 0x80, 0x00, 0x00, 0x80],
           "main bracket status %s" % mb, failures)
    expect(main[0x20:0x28] == MAIN_PAT,
           "main readback %s" % main[0x20:0x28].hex(), failures)
    # read-triggered $C050-$C057 + write-only $C001 check
    trig = list(main[0x50:0x59])
    expect(trig == [0x00, 0x80, 0x80, 0x00, 0x80, 0x00, 0x80, 0x00, 0x00],
           "read-triggered switch status %s" % trig, failures)
    # final restore readback
    fin = list(main[0x30:0x36])
    expect(fin == [0x00, 0x00, 0x00, 0x80, 0x00, saved_width],
           "final restore status %s want saved=$%02X" % (fin, saved_width),
           failures)
    # patch-0064 results
    expect(list(main[0x40:0x44]) == [0x00, 0x80, 0x00, 0x00],
           "patch-0064 results %s" % list(main[0x40:0x44]), failures)
    expect(list(main[0x44:0x4A]) == [0x00, 0x00, 0x80, 0x00, 0x00, 0x80],
           "patch-0064 active state %s" % list(main[0x44:0x4A]), failures)
    # IRQ proof
    expect(m(IRQ_COUNT - RESULT) == 1,
           "IRQ count %d" % m(IRQ_COUNT - RESULT), failures)
    expect(m(IRQ_BEFORE - RESULT) == 0,
           "IRQ delivered before CLI/bracket exit (%d)" %
           m(IRQ_BEFORE - RESULT), failures)
    expect(m(IRQ_AFTER - RESULT) == 1,
           "IRQ not delivered after CLI (%d)" % m(IRQ_AFTER - RESULT), failures)
    expect(list(main[IRQ_SNAP - RESULT:IRQ_SNAP - RESULT + 6]) ==
           [0x00, 0x00, 0x80, 0x00, 0x00, 0x80],
           "IRQ handler switch snapshot %s" %
           list(main[IRQ_SNAP - RESULT:IRQ_SNAP - RESULT + 6]), failures)
    expect(m(SAVED_COL80 - RESULT) == saved_width,
           "saved console width %02X want %02X" %
           (m(SAVED_COL80 - RESULT), saved_width), failures)

    # Bank canaries + data
    def d(region, addr, n):
        for (reg, start), data in dumps.items():
            if reg == region and start <= addr and addr + n <= start + len(data):
                off = addr - start
                return data[off:off + n]
        raise KeyError((region, addr, n))

    """_ = d  # keep the local helper visible for static checkers"""

    expect(d("main", 0x1F00, 0x100) == pattern(0x11, 0x100),
           "main $1F00 canary corrupted", failures)
    expect(d("main", 0x6000, 0x100) == pattern(0x12, 0x100),
           "main $6000 canary corrupted", failures)
    expect(d("aux0", 0x1F00, 0x100) == pattern(0x21, 0x100),
           "aux0 $1F00-$1FFF canary corrupted", failures)
    expect(d("aux0", 0x4000, 0x100) == pattern(0x22, 0x100),
           "aux0 $4000-$40FF canary corrupted", failures)
    # aux bracket: Aux0 $2200 changed, Main $2200 untouched
    expect(d("main", 0x2200, 0x10) == bytes([0xE1]) * 0x10,
           "Main $2200-$220F corrupted by aux bracket", failures)
    a22 = d("aux0", 0x2200, 0x10)
    expect(a22[:8] == AUX_PAT and a22[8:] == bytes([0xD1]) * 8,
           "Aux0 $2200 block unexpected", failures)
    # main bracket: Main $2300 changed, Aux0 $2300 untouched
    m23 = d("main", 0x2300, 0x10)
    expect(m23[:8] == MAIN_PAT and m23[8:] == bytes([0xE2]) * 8,
           "Main $2300 block unexpected", failures)
    expect(d("aux0", 0x2300, 0x10) == bytes([0xD2]) * 0x10,
           "Aux0 $2300-$230F corrupted by Main bracket", failures)
    # bounce: both Main and Aux0 $2400 receive owner-bank source pattern
    m24 = d("main", 0x2400, 0x40)
    a24 = d("aux0", 0x2400, 0x40)
    expect(m24[:len(BOUNCE_PAT)] == BOUNCE_PAT and
           m24[len(BOUNCE_PAT):] == bytes([0xE3]) * (0x40 - len(BOUNCE_PAT)),
           "Main $2400 bounce/tail mismatch", failures)
    expect(a24[:len(BOUNCE_PAT)] == BOUNCE_PAT and
           a24[len(BOUNCE_PAT):] == bytes([0xD3]) * (0x40 - len(BOUNCE_PAT)),
           "Aux0 $2400 bounce/tail mismatch", failures)
    # owner bank aux7 data/canaries
    a7 = d("aux7", 0x0F00, 0x200)
    expect(a7[:0x100] == pattern(0x31, 0x100),
           "aux7 $0F00 canary corrupted", failures)
    expect(a7[0x100:0x128] == BOUNCE_PAT,
           "aux7 source $1000 corrupted", failures)
    expect(a7[0x128:] == pattern(0x32, 0x200 - 0x100 - len(BOUNCE_PAT)),
           "aux7 $1040 canary corrupted", failures)
    expect(d("aux7", 0x1F00, 0x100) == pattern(0x33, 0x100),
           "aux7 $1F00 canary corrupted", failures)
    expect(d("aux7", 0x2000, 0x100) == pattern(0x34, 0x100),
           "aux7 $2000 canary corrupted", failures)
    expect(d("aux7", 0x2300, 0x10) == pattern(0x36, 0x10),
           "aux7 $2300 corrupted by Main bracket", failures)
    expect(d("aux7", 0x4000, 0x100) == pattern(0x35, 0x100),
           "aux7 $4000 canary corrupted", failures)
    # CBANK aux5 relocated VCS_C0/C1 slots + canaries
    c0 = d("aux5", 0x8000, 0x110)
    expect(c0[:8] == BG_PAT, "aux5 CBANK VCS_C0 write mismatch", failures)
    expect(c0[8:0x108] == pattern(0x41, 0x100),
           "aux5 $8008 canary corrupted", failures)
    c1 = d("aux5", 0x9000, 0x110)
    expect(c1[:8] == BG_PAT2, "aux5 CBANK VCS_C1 write mismatch", failures)
    expect(c1[8:0x108] == pattern(0x42, 0x100),
           "aux5 $9008 canary corrupted", failures)

    # final switch state dump
    want_sw = {
        "VIDEO_MMU": 1, "80STORE": 0, "PAGE2": 0, "DISPLAY_PAGE2": 0,
        "HIRES": 0, "TEXT": 1, "MIX": 0,
        "COL80": 1 if saved_width else 0,
        "AN3HIGH": 1, "RAMRD": 0, "RAMWRT": 0, "ALTZP": 0,
        "BANKSEL": 0x07,
    }
    for k, v in want_sw.items():
        expect(switches.get(k) == v,
               "final switch %s=%s want %s" %
               (k, switches.get(k), v), failures)
    return switches


def check_active_halt(out, failures):
    halt, switches, _, _ = parse_output(out)
    expect(halt["reason"] == "HALT_PC", "active halt reason %s" %
           halt["reason"], failures)
    want_sw = {
        "VIDEO_MMU": 1, "80STORE": 0, "PAGE2": 0, "DISPLAY_PAGE2": 0,
        "HIRES": 1, "TEXT": 0, "MIX": 0, "COL80": 1,
        "AN3HIGH": 0, "RAMRD": 0, "RAMWRT": 0, "ALTZP": 0,
        "BANKSEL": 0x00,
    }
    for k, v in want_sw.items():
        expect(switches.get(k) == v,
               "active switch %s=%s want %s" %
               (k, switches.get(k), v), failures)


def run_mini(emu, tmp, tag, code, extra_loads=(), extra_args=()):
    path = write_blob(tmp, "mini_%s.bin" % tag, code)
    args = [emu, "--video-mmu",
            "--load", "main:0x4000:" + path,
            "--pc", "0x4000", "--halt-pc", "0x%04X" % HALT_PC,
            "--max-cycles", "2000", "--dump-switch-state"]
    for region, addr, name, data in extra_loads:
        p = write_blob(tmp, name, data)
        args += ["--load", "%s:0x%04X:%s" % (region, addr, p)]
    args += list(extra_args)
    r = subprocess.run(args, capture_output=True, text=True)
    if r.returncode != 0:
        raise AssertionError("a2emu65 mini %s failed rc=%d\n%s\n%s" %
                             (tag, r.returncode, r.stdout[-1000:],
                              r.stderr[-1000:]))
    return r.stdout


def mini_code(ops=()):
    a = Asm(0x4000)
    a.sei()
    for kind, addr in ops:
        if kind == "bit":
            a.bit_abs(addr)
    a.jmp(HALT_PC)
    return a.assemble()


def check_read_triggers(emu, tmp, failures):
    for tag, ops, want_an3 in (
            ("reset", (), 1),
            ("read_c05e", (("bit", AN3DHGR),), 0),
            ("read_c05e_c05f", (("bit", AN3DHGR), ("bit", AN3HGR)), 1)):
        out = run_mini(emu, tmp, tag, mini_code(ops))
        halt, sw, _, _ = parse_output(out)
        expect(halt["reason"] == "HALT_PC",
               "mini %s halt reason %s" % (tag, halt["reason"]), failures)
        expect(sw.get("AN3HIGH") == want_an3,
               "mini %s AN3HIGH=%s want %s" %
               (tag, sw.get("AN3HIGH"), want_an3), failures)


def check_dynamic_irq_vector(emu, tmp, failures):
    a = Asm(0x4000)
    a.sei()
    a.lda_imm(0x00)
    a.sta_abs(0xFFFE)              # overwrite cached LC vector with $6000
    a.lda_imm(0x60)
    a.sta_abs(0xFFFF)
    a.cli()
    a.nop()
    a.nop()
    a.nop()
    a.nop()
    a.jmp(HALT_PC)
    h = Asm(0x6000)
    h.inc_abs(RESULT)
    h.rti()
    old_vec = bytes([0x00, 0x50])
    out = run_mini(emu, tmp, "dynvec", a.assemble(),
                   extra_loads=(("main", 0x6000, "mini_handler.bin", h.assemble()),
                                ("lchi", 0xFFFE, "mini_vec.bin", old_vec),
                                ("rom", 0xFFFE, "mini_vec_rom.bin", old_vec)),
                   extra_args=("--lc-ram", "--irq-latch-at", "1",
                               "--dump", "main:0x0300:1"))
    halt, _, dumps, _ = parse_output(out)
    expect(halt["reason"] == "HALT_PC",
           "dynamic IRQ vector halt reason %s" % halt["reason"], failures)
    count = dumps.get(("main", 0x0300), b"?")[0]
    expect(count == 1, "dynamic IRQ vector handler count %d" % count,
           failures)


def resolve_emu(emu_arg):
    """Return the emulator path, rebuilding tools/a2emu65 when stale."""
    build_cmd = "make -C tools a2emu65"
    if emu_arg:
        if not os.path.isfile(emu_arg):
            raise SystemExit(
                "test-dhgr-softswitch: --emu '%s' not found "
                "(build with: %s)" % (emu_arg, build_cmd))
        return emu_arg
    tools_dir = os.path.join(ROOT, "tools")
    emu = os.path.join(tools_dir, "a2emu65")
    sources = [
        os.path.join(tools_dir, "a2emu65.c"),
        os.path.join(tools_dir, "Makefile"),
        os.path.join(tools_dir, "vendor", "vrEmu6502", "src", "vrEmu6502.c"),
        os.path.join(tools_dir, "vendor", "vrEmu6502", "src", "vrEmu6502.h"),
    ]
    stale = not os.path.isfile(emu)
    if not stale:
        emu_mtime = os.path.getmtime(emu)
        stale = any(os.path.isfile(src) and os.path.getmtime(src) > emu_mtime
                    for src in sources)
    if not stale:
        return emu
    cmd = ["make"]
    jobs = os.environ.get("A2_MAKE_JOBS", "").strip()
    if jobs:
        cmd.extend(["-j" + jobs])
    cmd.extend(["-C", tools_dir, "a2emu65"])
    print("test-dhgr-softswitch: building tools/a2emu65 (%s)" %
          " ".join(cmd), file=sys.stderr)
    try:
        r = subprocess.run(cmd, capture_output=True, text=True)
    except OSError as e:
        raise SystemExit(
            "test-dhgr-softswitch: cannot run %s: %s "
            "(build with: %s)" % (cmd[0], e, build_cmd))
    if r.returncode != 0 or not os.path.isfile(emu):
        detail = (r.stdout + "\n" + r.stderr).strip()
        raise SystemExit(
            "test-dhgr-softswitch: failed to build tools/a2emu65 "
            "(rc=%d; build with: %s)\n%s" %
            (r.returncode, build_cmd, detail))
    return emu


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--emu", default=None)
    ap.add_argument("--keep", action="store_true")
    args = ap.parse_args()
    emu = resolve_emu(args.emu)
    failures = []
    tmp = tempfile.mkdtemp(prefix="a2-4277-dhgr-")
    try:
        files = seed_files(tmp)
        for want_col80 in (0, 1):
            saved_width = 0x80 if want_col80 else 0x00
            # baseline trace (no IRQ) to verify ordering and choose latch point
            base_out = run_emu(emu, tmp, files, want_col80, trace=True)
            base_halt, _, _, trace = parse_output(base_out)
            if base_halt["reason"] != "HALT_PC":
                raise AssertionError("baseline did not halt: %s" % base_out[-1000:])
            latch_cycle = verify_trace(trace)
            # result run with latched IRQ at midpoint of aux bracket
            out = run_emu(emu, tmp, files, want_col80, latch_at=latch_cycle)
            sw = check_results(out, saved_width, latch_cycle, failures)
            print("check-dhgr-softswitch: initial_col80=%d latch_at=%d "
                  "trace_cycles=%d final=BANKSEL $%02X" %
                  (want_col80, latch_cycle, base_halt["cycles"],
                   sw.get("BANKSEL", 0)))
        # active display state (halt right after activation; no canary checks)
        act_out = run_emu(emu, tmp, files, 1, halt_active=1)
        check_active_halt(act_out, failures)
        check_read_triggers(emu, tmp, failures)
        check_dynamic_irq_vector(emu, tmp, failures)
        if failures:
            for f in failures:
                print("  BAD:", f)
            print("check-dhgr-softswitch: FAIL (%d checks)" % len(failures))
            return 1
        print("check-dhgr-softswitch: PASS (40/80-col variants, Aux0/Main "
              "writes, mid-bracket IRQ, 2-pass bounce, canaries, "
              "patch-0064, console restore, read-triggered switches, "
              "dynamic IRQ vector)")
        return 0
    finally:
        if args.keep:
            print("kept:", tmp)
        else:
            shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
