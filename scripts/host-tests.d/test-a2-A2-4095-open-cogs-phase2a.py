#!/usr/bin/env python3
# a2-host-only: yes
"""A2-4095 (gh#61 + gh#86): Open CoGS Phase 2A portable client SDK.

1. Builds sdk/open-cogs client + the REAL firmware/open-cogs Phase 1C
   cogs_proto.c/cogs_bus_model.c with host C (-std=c11 for the firmware's
   _Static_assert; client core separately with strict -std=c99), runs the
   golden transcript + adversarial fault suite plain and under ASan/UBSan,
   and compares the transcript byte-for-byte with test/golden_phase2a.txt.
2. When the pinned llvm-mos toolchain is present, cross-compiles the
   standalone 65C02 probe and checks its size bound; when a2emu65 is
   present, runs it against static slot-6 register images (Open, absent,
   legacy) and checks the $0300 oracle and that the probe never writes.
Uses only a temp dir (no build/ tree). Exit 0 iff everything passes.
"""
import os
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
SDK = os.path.join(ROOT, "sdk", "open-cogs")
FW = os.path.join(ROOT, "firmware", "open-cogs")
CC = os.environ.get("CC", "cc")
WARN = ["-Wall", "-Wextra", "-Werror", "-fstrict-aliasing", "-Wstrict-aliasing=2"]
SAN = ["-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-fno-omit-frame-pointer"]
PROBE_MAX_BYTES = 2048  # loaded image bound for the standalone probe


def run(cmd, **kw):
    print("+", " ".join(cmd), flush=True)
    return subprocess.run(cmd, check=True, timeout=300, **kw)


def host(tmp):
    inc = ["-I" + os.path.join(SDK, "include"), "-I" + os.path.join(FW, "include")]
    core = os.path.join(SDK, "src", "opencogs_client.c")
    run([CC, "-std=c99", "-pedantic"] + WARN + ["-O2", "-I" + os.path.join(SDK, "include"),
         "-c", core, "-o", os.path.join(tmp, "core99.o")])
    srcs = [core, os.path.join(SDK, "test", "test_opencogs_client.c"),
            os.path.join(FW, "src", "cogs_proto.c"), os.path.join(FW, "src", "cogs_bus_model.c")]
    golden = open(os.path.join(SDK, "test", "golden_phase2a.txt")).read()
    for name, extra in (("plain", ["-O2"]), ("asan", ["-O1"] + SAN)):
        exe = os.path.join(tmp, "t_" + name)
        run([CC, "-std=c11"] + WARN + extra + inc + ["-o", exe] + srcs)
        out = subprocess.run([exe], capture_output=True, text=True, timeout=120,
                             env=dict(os.environ, ASAN_OPTIONS="detect_leaks=1"))
        sys.stdout.write(out.stdout[-400:])
        if out.returncode != 0:
            sys.stderr.write(out.stderr[-4000:])
            raise SystemExit(f"FAIL host {name}: rc={out.returncode}")
        tr = "".join(l + "\n" for l in out.stdout.splitlines() if l.startswith("T "))
        if tr != golden:
            raise SystemExit(f"FAIL host {name}: transcript differs from golden")
        print(f"PASS host {name} (golden transcript match)")


def guest(tmp):
    clang = os.path.join(ROOT, "toolchains", ".install", "llvm-mos", "bin", "mos-apple2-clang")
    if not os.access(clang, os.X_OK):
        print("SKIP 65C02: mos-apple2-clang not present")
        return
    exe = os.path.join(tmp, "probe65")
    run([clang, "-Os"] + WARN + ["-I" + os.path.join(SDK, "include"),
         os.path.join(SDK, "examples", "opencogs_probe65.c"),
         os.path.join(SDK, "src", "opencogs_client.c"), "-o", exe])
    size = os.path.getsize(exe)
    print(f"65C02 probe image: {size} bytes")
    if size > PROBE_MAX_BYTES:
        raise SystemExit(f"FAIL 65C02 probe {size} > {PROBE_MAX_BYTES}")
    emu = shutil.which("a2emu65")
    if emu is None:
        print("SKIP EMU: a2emu65 not present")
        return
    rom = os.path.join(tmp, "rts.bin")
    open(rom, "wb").write(bytes([0x60]) * 0x3000)  # monitor calls -> RTS
    cases = {  # name: (ID, VERSION, STATUS, expected $0300..$0304)
        "open": (0xA2, 0x86, 0x00, [0x00, 0x86, 0x03, 0xFC, 0xA5]),
        "absent": (0xFF, 0xFF, 0xFF, [0xFE, 0x00, 0x00, 0xF7, 0xA5]),
        "legacy": (0xA2, 0x05, 0x40, [0xFD, 0x05, 0x00, 0xF7, 0xA5]),
    }
    for name, (idb, ver, st, want) in cases.items():
        page = bytearray(16)
        page[1], page[5], page[6], page[10] = st, idb, ver, 3
        pf = os.path.join(tmp, name + ".bin")
        open(pf, "wb").write(page)
        out = subprocess.run([emu, "--load", f"rom:0xD000:{rom}", "--load", f"main:0x2000:{exe}",
                              "--load", f"main:0xC0E0:{pf}", "--pc", "0x2000",
                              "--max-cycles", "300000", "--dump", "main:0x300:5",
                              "--dump", "main:0xC0E0:16"],
                             capture_output=True, text=True, timeout=30).stdout
        lines = {l.split(":")[1]: l for l in out.splitlines() if l.startswith("main:")}
        got = [int(x, 16) for x in lines["$0300"].split(": ")[1].split()]
        reg = bytes(int(x, 16) for x in lines["$C0E0"].split(": ")[1].split())
        print(f"EMU {name}: {out.splitlines()[0]} oracle={bytes(got).hex()}")
        if got != want:
            raise SystemExit(f"FAIL EMU {name}: {bytes(got).hex()} != {bytes(want).hex()}")
        if name != "open" and reg != bytes(page):
            raise SystemExit(f"FAIL EMU {name}: probe wrote to slot registers")
    print("PASS EMU 65C02 probe (open/absent/legacy)")


def main():
    with tempfile.TemporaryDirectory(prefix="a2-4095-") as tmp:
        host(tmp)
        guest(tmp)
    print("PASS A2-4095 open-cogs phase2a")


if __name__ == "__main__":
    main()
