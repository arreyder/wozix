#!/usr/bin/env python3
"""Cycles of the two copies behind a maux pipe transfer (A2-1030).

A pipe read or write is BankCopy through a Main bounce buffer: COPYIN_ENTRY
(process aux -> Main, in the Language Card) then COPYOUT_ENTRY (Main -> aux).
This runs both routines as built (run scripts/build-direct-minix-image.sh
first) under a2emu65, from JSR to RTS, and checks the bytes that arrive.
"""
import json
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
OBJ = ROOT / "build/direct/obj"
KERNEL = ROOT / "build/direct/maux/build/MAUXPLAY.SYSTEM"   # loads at $2000
WORK = ROOT / "build/pipe-bench"
PROC, MAIN = 0x4000, 0xB000


def symbol(name):
    for line in (OBJ / "direct.lbl").read_text().splitlines():
        _, addr, label = line.split()
        if label == "." + name:
            return int(addr, 16)
    sys.exit(f"{name} not in direct.lbl")


def run(target, length, source, dest):
    """Cycles for one call, driver included, and the bytes at dest."""
    drv = bytearray([0x78, 0xA2, 0xFF, 0x9A, 0x2C, 0x8B, 0xC0, 0x2C, 0x8B, 0xC0])
    for zp, value in ((0xF7, PROC & 255), (0xF8, PROC >> 8), (0xF9, MAIN & 255),
                      (0xFA, MAIN >> 8), (0xFB, length)):
        drv += bytes([0xA9, value, 0x85, zp])
    drv += bytes([0x20, target & 255, target >> 8, 0x4C, 0x00, 0x09])
    (WORK / "drv.bin").write_bytes(drv)
    data = bytes((i * 73 + 37) & 255 for i in range(256))
    (WORK / "data.bin").write_bytes(data)
    (WORK / "rts.bin").write_bytes(b"\x60")
    out = subprocess.check_output(
        ["a2emu65", "--lc-ram",
         "--load", f"main:0x2000:{KERNEL}",
         "--load", f"lchi:0xE000:{OBJ / 'copyin.lc'}",
         "--load", f"main:0x0F00:{WORK / 'rts.bin'}",
         "--load", f"main:0x300:{WORK / 'drv.bin'}",
         "--load", f"{source[0]}:{source[1]:#x}:{WORK / 'data.bin'}",
         "--pc", "0x300", "--halt-pc", "0x900", "--max-cycles", "100000",
         "--profile", str(WORK / "prof.json"),
         "--dump", f"{dest[0]}:{dest[1]:#x}:{max(length, 1)}"], text=True)
    cycles = json.loads((WORK / "prof.json").read_text())["cycles"]
    line = [x for x in out.splitlines() if x.lower().startswith(f"{dest[0]}:$")]
    got = bytes.fromhex("".join(x.split(":", 2)[2] for x in line).replace(" ", ""))
    assert got[:length] == data[:length], (hex(target), length, got[:8].hex())
    return cycles


def main():
    WORK.mkdir(parents=True, exist_ok=True)
    sites = (("COPYIN (aux->Main)", 0xE000, ("aux0", PROC), ("main", MAIN)),
             ("COPYOUT (Main->aux)", symbol("COPYOUT_ENTRY"), ("main", MAIN), ("aux0", PROC)))
    print("| Routine | B | Cycles | Cycles/B |")
    print("|---|---:|---:|---:|")
    for name, target, source, dest in sites:
        empty = run(0x0F00, 0, source, dest)       # the driver and one RTS
        for n in (1, 31, 64, 128, 254):
            cycles = run(target, n, source, dest) - empty + 6
            print(f"| {name} | {n} | {cycles} | {cycles / n:.2f} |")


if __name__ == "__main__":
    main()
