#!/usr/bin/env python3
# a2-host-only: yes
"""A2-4047: RamFactor 8M host mock, 512-byte block driver prototype and
65C02 cycle benchmark (HOST only, 0 resident kernel bytes, 0 MAME runs).

1. Builds and runs tests/host/test_rf8m_blk.c plain (-O0 -Werror) and with
   ASan/UBSan; all model, boundary, wrap, read-only, extent, IRQ/re-seek and
   zero-duplicate-I/O checks must pass.
2. Assembles sdk/maux/drivers/ramfactor/rf8m_blk_fast.s with ca65/ld65 and
   runs tools/rf8m_cycle_bench.c on cycle-accurate vrEmu6502 against the
   exact mock at $C0F0-$C0F3; checks exact data/access counts, all shapes,
   sequential vs random equality, and reports cycles with setup separated
   from transfer and useful KiB/s at 1.023 MHz.
"""
import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
RESULT_RE = re.compile(
    r"^RESULT shape=(\w+) dir=(read|write) pat=(\w+) bytes=(\d+) "
    r"chunks=(\d+) total_cycles=(\d+) setup_cycles=(\d+) "
    r"seek_only_cycles=(\d+) transfer_cycles=(\d+) "
    r"transfer_cycles_per_512b=([0-9.]+) throughput_kib_s=([0-9.]+)$", re.M)


def run(cmd, cwd=None, timeout=180):
    r = subprocess.run([str(c) for c in cmd], cwd=cwd, capture_output=True,
                       text=True, timeout=timeout)
    if r.returncode != 0:
        sys.stderr.write("FAILED: " + " ".join(str(c) for c in cmd) + "\n")
        sys.stderr.write((r.stdout + r.stderr)[-4000:] + "\n")
        raise SystemExit(1)
    return r.stdout


def find_tool(name, worktree_tool=None):
    if worktree_tool and Path(worktree_tool).is_file():
        return str(worktree_tool)
    p = shutil.which(name)
    if p:
        return p
    raise SystemExit(f"A2-4047: required tool not found: {name}")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--cc", default=os.environ.get("CC", "cc"))
    args = ap.parse_args()
    checks = 0

    def check(ok, what, detail=""):
        nonlocal checks
        checks += 1
        if ok:
            print(f"PASS  {what}")
        else:
            print(f"FAIL  {what}" + (f"  [{detail}]" if detail else ""))
            raise SystemExit(1)

    tc = ROOT / "toolchains/.install/cc65/bin"
    ca65 = find_tool("ca65", tc / "ca65")
    ld65 = find_tool("ld65", tc / "ld65")

    with tempfile.TemporaryDirectory(prefix="a2-4047-") as td:
        tmp = Path(td)
        src = ROOT / "tests/host/test_rf8m_blk.c"
        drv = ROOT / "sdk/maux/drivers/ramfactor/rf8m_blk.c"
        inc = ROOT / "sdk/maux/drivers/ramfactor"
        mock = ROOT / "tools/rf8m_mock.c"

        # --- plain and ASan/UBSan unit tests ---
        plain = tmp / "test_rf8m_blk"
        run([args.cc, "-std=c99", "-Wall", "-Wextra", "-Werror", "-O0",
             "-I", inc, "-I", ROOT / "tools", "-o", plain, src, drv, mock])
        out = run([plain], timeout=120)
        check("test_rf8m_blk: PASS" in out,
              "plain HOST unit test passes", out[-300:])
        print([l for l in out.splitlines() if l.endswith("checks)")][-1])

        asan = tmp / "test_rf8m_blk_asan"
        run([args.cc, "-std=c99", "-Wall", "-Wextra", "-Werror", "-O1", "-g",
             "-fsanitize=address,undefined", "-fno-omit-frame-pointer",
             "-I", inc, "-I", ROOT / "tools", "-o", asan, src, drv, mock])
        out_asan = run([asan], timeout=120)
        check("test_rf8m_blk: PASS" in out_asan,
              "ASan/UBSan HOST unit test passes with no leaks",
              out_asan[-300:])
        print([l for l in out_asan.splitlines()
               if l.endswith("checks)")][-1])

        # --- assemble 65C02 fast loops and run cycle benchmark ---
        obj = tmp / "rf8m_fast.o"
        binf = tmp / "rf8m_fast.bin"
        lbl = tmp / "rf8m_fast.lbl"
        run([ca65, "--cpu", "65C02", "-o", obj,
             ROOT / "sdk/maux/drivers/ramfactor/rf8m_blk_fast.s"])
        run([ld65, "-C", ROOT / "tools/rf8m_bench.cfg", "-o", binf,
             "-Ln", lbl, obj])
        check(binf.is_file() and 0 < binf.stat().st_size < 0x1000,
              f"65C02 fast-loop image assembled ({binf.stat().st_size} B)")

        bench = tmp / "rf8m_cycle_bench"
        run([args.cc, "-std=c99", "-Wall", "-Wextra", "-Werror", "-O2",
             "-I", ROOT / "tools", "-o", bench,
             ROOT / "tools/rf8m_cycle_bench.c", mock,
             ROOT / "tools/vendor/vrEmu6502/src/vrEmu6502.c"])
        bout = run([bench, "--bin", binf, "--lbl", lbl], timeout=120)
        check("rf8m_cycle_bench: PASS" in bout,
              "vrEmu6502 cycle benchmark passes", bout[-500:])
        ok_lines = [l for l in bout.splitlines() if l.startswith("OK   ")]
        check(len(ok_lines) == 12,
              "all 3 shapes x 2 directions execute exact 256 B chunks and "
              "partial lengths with one DATA access per byte",
              "\n".join(ok_lines))
        check(sum("partial lengths 1/3/4/7/8/13/64/255" in l
                  for l in ok_lines) == 6,
              "all 6 transfer routines exercised at partial lengths "
              "1/3/4/7/8/13/64/255", "\n".join(ok_lines))
        results = {}
        for m in RESULT_RE.finditer(bout):
            shape, direction, pat, bytes_s = m.group(1), m.group(2), m.group(3), m.group(4)
            results[(shape, direction, pat, int(bytes_s))] = {
                "total": int(m.group(6)),
                "setup": int(m.group(7)),
                "seek": int(m.group(8)),
                "transfer": int(m.group(9)),
                "per512": float(m.group(10)),
                "kibps": float(m.group(11)),
            }
        check(len(results) == 48,
              "48 benchmark rows (3 shapes x 2 dirs x seq/rand x 4 sizes)",
              str(len(results)))

        # Shape ordering: unroll8 < unroll4 < simple on transfer cycles.
        for direction in ("read", "write"):
            for pat in ("seq", "rand"):
                for size in (512, 4096, 16384, 65536):
                    cs = results[("simple", direction, pat, size)]["transfer"]
                    c4 = results[("unroll4", direction, pat, size)]["transfer"]
                    c8 = results[("unroll8", direction, pat, size)]["transfer"]
                    check(c8 < c4 < cs,
                          f"{direction} {pat} {size} B: "
                          f"unroll8 {c8} < unroll4 {c4} < simple {cs} transfer cycles")

        # Random order must not change cycles (no dependence on address).
        for shape in ("simple", "unroll4", "unroll8"):
            for direction in ("read", "write"):
                for size in (512, 4096, 16384, 65536):
                    a = results[(shape, direction, "seq", size)]
                    b = results[(shape, direction, "rand", size)]
                    check(a["total"] == b["total"],
                          f"{shape} {direction} {size} B: seq==rand cycles")

        # SmartPort A2-3763 cold-read ledger baseline (~15.6 KiB/s).
        best_read = results[("unroll8", "read", "seq", 65536)]["kibps"]
        best_write = results[("unroll8", "write", "seq", 65536)]["kibps"]
        check(best_read > 15.6 and best_write > 15.6,
              f"unroll8 64 KiB random-access RAM throughput exceeds 15.6 KiB/s "
              f"(read {best_read:.3f}, write {best_write:.3f} KiB/s)")

        print("SUMMARY 512 B / 64 KiB (seq; transfer cycles per 512 B block, "
              "excluding seek setup; throughput uses total cycles):")
        for shape in ("simple", "unroll4", "unroll8"):
            for direction in ("read", "write"):
                r5 = results[(shape, direction, "seq", 512)]
                r64 = results[(shape, direction, "seq", 65536)]
                print(f"  {shape:7s} {direction:5s} "
                      f"512B_total={r5['total']} "
                      f"512B_transfer={r5['transfer']} "
                      f"64K_total={r64['total']} "
                      f"64K_per512={r64['per512']:.0f} "
                      f"64K_kib_s={r64['kibps']:.3f}")

    print(f"test-a2-A2-4047-ramfactor-b: PASS ({checks} checks)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
