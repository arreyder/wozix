#!/usr/bin/env python3
"""Fast pure-Python 65C02 micro-simulator for HOST-side kernel/stub unit tests.

Executes small 65C02 binary snippets (e.g. CSEG_NODEV +3 inline MLI skip,
df.s multi-byte sbc math, FRAME_P,x page-1 stack-wrap) in <0.1 s without MAME.

Usage:
  a2sim65 --load 0x4000:snippet.bin --pc 0x4000 --sp 0x05 --max-steps 500 --dump 0x0300:16
"""

import argparse
from pathlib import Path
import sys


class CPU65C02:
    def __init__(self):
        self.mem = bytearray(65536)
        self.a = 0
        self.x = 0
        self.y = 0
        self.sp = 0xFF
        self.pc = 0
        self.p = 0x24  # U=1, I=1
        self.steps = 0
        self.halted = False
        self.halt_reason = ""

    def set_nz(self, v):
        v &= 0xFF
        self.p = (self.p & ~0x82) | (0x80 if (v & 0x80) else 0) | (0x02 if v == 0 else 0)
        return v

    def push(self, v):
        self.mem[0x0100 | self.sp] = v & 0xFF
        self.sp = (self.sp - 1) & 0xFF

    def pull(self):
        self.sp = (self.sp + 1) & 0xFF
        return self.mem[0x0100 | self.sp]

    def rd16(self, addr):
        return self.mem[addr & 0xFFFF] | (self.mem[(addr + 1) & 0xFFFF] << 8)

    def fetch(self):
        v = self.mem[self.pc]
        self.pc = (self.pc + 1) & 0xFFFF
        return v

    def fetch16(self):
        lo = self.fetch()
        hi = self.fetch()
        return lo | (hi << 8)

    def branch(self, cond):
        rel = self.fetch()
        if cond:
            if rel & 0x80:
                rel -= 256
            self.pc = (self.pc + rel) & 0xFFFF

    def adc(self, v):
        c = 1 if (self.p & 0x01) else 0
        s = self.a + v + c
        ov = (~(self.a ^ v) & (self.a ^ s) & 0x80) != 0
        self.p = (self.p & ~0x41) | (0x01 if s > 0xFF else 0) | (0x40 if ov else 0)
        self.a = self.set_nz(s)

    def sbc(self, v):
        self.adc(v ^ 0xFF)

    def cmp_reg(self, reg, v):
        diff = reg - v
        self.p = (self.p & ~0x01) | (0x01 if reg >= v else 0)
        self.set_nz(diff)

    def step(self):
        op = self.fetch()
        self.steps += 1
        # Core 6502 + 65C02 opcodes for kernel/math/stub testing
        if op == 0x00:  # BRK
            self.halted = True; self.halt_reason = "BRK"; return
        elif op == 0xEA:  # NOP
            return
        elif op == 0x18: self.p &= ~0x01  # CLC
        elif op == 0x38: self.p |= 0x01   # SEC
        elif op == 0x58: self.p &= ~0x04  # CLI
        elif op == 0x78: self.p |= 0x04   # SEI
        elif op == 0xB8: self.p &= ~0x40  # CLV
        elif op == 0xD8: self.p &= ~0x08  # CLD
        elif op == 0xF8: self.p |= 0x08   # SED
        elif op == 0x48: self.push(self.a)  # PHA
        elif op == 0x68: self.a = self.set_nz(self.pull())  # PLA
        elif op == 0x08: self.push(self.p | 0x30)  # PHP
        elif op == 0x28: self.p = (self.pull() & ~0x10) | 0x20  # PLP
        elif op == 0xDA: self.push(self.x)  # PHX (65C02)
        elif op == 0xFA: self.x = self.set_nz(self.pull())  # PLX
        elif op == 0x5A: self.push(self.y)  # PHY
        elif op == 0x7A: self.y = self.set_nz(self.pull())  # PLY
        elif op == 0xAA: self.x = self.set_nz(self.a)  # TAX
        elif op == 0x8A: self.a = self.set_nz(self.x)  # TXA
        elif op == 0xA8: self.y = self.set_nz(self.a)  # TAY
        elif op == 0x98: self.a = self.set_nz(self.y)  # TYA
        elif op == 0xBA: self.x = self.set_nz(self.sp)  # TSX
        elif op == 0x9A: self.sp = self.x  # TXS
        elif op == 0xE8: self.x = self.set_nz(self.x + 1)  # INX
        elif op == 0xCA: self.x = self.set_nz(self.x - 1)  # DEX
        elif op == 0xC8: self.y = self.set_nz(self.y + 1)  # INY
        elif op == 0x88: self.y = self.set_nz(self.y - 1)  # DEY
        elif op == 0x1A: self.a = self.set_nz(self.a + 1)  # INC A
        elif op == 0x3A: self.a = self.set_nz(self.a - 1)  # DEC A
        # Loads
        elif op == 0xA9: self.a = self.set_nz(self.fetch())
        elif op == 0xA5: self.a = self.set_nz(self.mem[self.fetch()])
        elif op == 0xB5: self.a = self.set_nz(self.mem[(self.fetch() + self.x) & 0xFF])
        elif op == 0xAD: self.a = self.set_nz(self.mem[self.fetch16()])
        elif op == 0xBD: self.a = self.set_nz(self.mem[(self.fetch16() + self.x) & 0xFFFF])
        elif op == 0xB9: self.a = self.set_nz(self.mem[(self.fetch16() + self.y) & 0xFFFF])
        elif op == 0xB1:
            zp = self.fetch(); base = self.mem[zp] | (self.mem[(zp + 1) & 0xFF] << 8)
            self.a = self.set_nz(self.mem[(base + self.y) & 0xFFFF])
        elif op == 0xA2: self.x = self.set_nz(self.fetch())
        elif op == 0xA6: self.x = self.set_nz(self.mem[self.fetch()])
        elif op == 0xAE: self.x = self.set_nz(self.mem[self.fetch16()])
        elif op == 0xA0: self.y = self.set_nz(self.fetch())
        elif op == 0xA4: self.y = self.set_nz(self.mem[self.fetch()])
        elif op == 0xAC: self.y = self.set_nz(self.mem[self.fetch16()])
        # Stores
        elif op == 0x85: self.mem[self.fetch()] = self.a
        elif op == 0x95: self.mem[(self.fetch() + self.x) & 0xFF] = self.a
        elif op == 0x8D: self.mem[self.fetch16()] = self.a
        elif op == 0x9D: self.mem[(self.fetch16() + self.x) & 0xFFFF] = self.a
        elif op == 0x99: self.mem[(self.fetch16() + self.y) & 0xFFFF] = self.a
        elif op == 0x91:
            zp = self.fetch(); base = self.mem[zp] | (self.mem[(zp + 1) & 0xFF] << 8)
            self.mem[(base + self.y) & 0xFFFF] = self.a
        elif op == 0x86: self.mem[self.fetch()] = self.x
        elif op == 0x8E: self.mem[self.fetch16()] = self.x
        elif op == 0x84: self.mem[self.fetch()] = self.y
        elif op == 0x8C: self.mem[self.fetch16()] = self.y
        elif op == 0x64: self.mem[self.fetch()] = 0  # STZ zp
        elif op == 0x9C: self.mem[self.fetch16()] = 0  # STZ abs
        # ALU
        elif op == 0x69: self.adc(self.fetch())
        elif op == 0x65: self.adc(self.mem[self.fetch()])
        elif op == 0x75: self.adc(self.mem[(self.fetch() + self.x) & 0xFF])
        elif op == 0x6D: self.adc(self.mem[self.fetch16()])
        elif op == 0x7D: self.adc(self.mem[(self.fetch16() + self.x) & 0xFFFF])
        elif op == 0xE9: self.sbc(self.fetch())
        elif op == 0xE5: self.sbc(self.mem[self.fetch()])
        elif op == 0xF5: self.sbc(self.mem[(self.fetch() + self.x) & 0xFF])
        elif op == 0xED: self.sbc(self.mem[self.fetch16()])
        elif op == 0xFD: self.sbc(self.mem[(self.fetch16() + self.x) & 0xFFFF])
        elif op == 0x29: self.a = self.set_nz(self.a & self.fetch())
        elif op == 0x09: self.a = self.set_nz(self.a | self.fetch())
        elif op == 0x49: self.a = self.set_nz(self.a ^ self.fetch())
        elif op == 0xC9: self.cmp_reg(self.a, self.fetch())
        elif op == 0xC5: self.cmp_reg(self.a, self.mem[self.fetch()])
        elif op == 0xCD: self.cmp_reg(self.a, self.mem[self.fetch16()])
        elif op == 0xE0: self.cmp_reg(self.x, self.fetch())
        elif op == 0xC0: self.cmp_reg(self.y, self.fetch())
        # Branches
        elif op == 0x80: self.branch(True)  # BRA (65C02)
        elif op == 0x10: self.branch((self.p & 0x80) == 0)  # BPL
        elif op == 0x30: self.branch((self.p & 0x80) != 0)  # BMI
        elif op == 0x50: self.branch((self.p & 0x40) == 0)  # BVC
        elif op == 0x70: self.branch((self.p & 0x40) != 0)  # BVS
        elif op == 0x90: self.branch((self.p & 0x01) == 0)  # BCC
        elif op == 0xB0: self.branch((self.p & 0x01) != 0)  # BCS
        elif op == 0xD0: self.branch((self.p & 0x02) == 0)  # BNE
        elif op == 0xF0: self.branch((self.p & 0x02) != 0)  # BEQ
        # Control flow
        elif op == 0x4C: self.pc = self.fetch16()  # JMP abs
        elif op == 0x20:  # JSR abs
            target = self.fetch16()
            ret = (self.pc - 1) & 0xFFFF
            self.push(ret >> 8)
            self.push(ret & 0xFF)
            self.pc = target
        elif op == 0x60:  # RTS
            lo = self.pull(); hi = self.pull()
            ret = ((hi << 8) | lo) + 1
            if ret == 0x10000:
                self.halted = True; self.halt_reason = "RTS_SENTINEL"; return
            self.pc = ret & 0xFFFF
        elif op == 0x40:  # RTI
            self.p = (self.pull() & ~0x10) | 0x20
            lo = self.pull(); hi = self.pull()
            self.pc = (hi << 8) | lo
        else:
            self.halted = True
            self.halt_reason = f"UNIMPL_OP_${op:02X}_AT_${(self.pc - 1) & 0xFFFF:04X}"


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--load", action="append", default=[], help="addr:file (e.g. 0x4000:foo.bin)")
    ap.add_argument("--pc", required=True, help="entry PC (hex)")
    ap.add_argument("--sp", default="0xFD", help="initial SP (default 0xFD with $FFFF RTS sentinel)")
    ap.add_argument("--a", default="0x00"); ap.add_argument("--x", default="0x00"); ap.add_argument("--y", default="0x00")
    ap.add_argument("--max-steps", type=int, default=10000)
    ap.add_argument("--dump", action="append", default=[], help="addr:len to hex dump on exit")
    args = ap.parse_args()

    cpu = CPU65C02()
    # Plant $FFFF sentinel at $01FE/$01FF so top-level RTS halts cleanly
    cpu.mem[0x01FE] = 0xFF
    cpu.mem[0x01FF] = 0xFF
    cpu.pc = int(args.pc, 0) & 0xFFFF
    cpu.sp = int(args.sp, 0) & 0xFF
    cpu.a = int(args.a, 0) & 0xFF
    cpu.x = int(args.x, 0) & 0xFF
    cpu.y = int(args.y, 0) & 0xFF

    for spec in args.load:
        addr_s, fpath = spec.split(":", 1)
        addr = int(addr_s, 0)
        blob = Path(fpath).read_bytes()
        cpu.mem[addr:addr + len(blob)] = blob

    while not cpu.halted and cpu.steps < args.max_steps:
        cpu.step()

    reason = cpu.halt_reason or "MAX_STEPS"
    print(f"HALT={reason} steps={cpu.steps} PC=${cpu.pc:04X} A=${cpu.a:02X} X=${cpu.x:02X} Y=${cpu.y:02X} SP=${cpu.sp:02X} P=${cpu.p:02X}")
    for spec in args.dump:
        addr_s, n_s = spec.split(":", 1)
        addr, n = int(addr_s, 0), int(n_s, 0)
        hx = " ".join(f"{cpu.mem[(addr + i) & 0xFFFF]:02X}" for i in range(n))
        print(f"${addr:04X}: {hx}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
