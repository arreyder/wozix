#!/usr/bin/env python3
"""A2-1865 (GH16/#17): three-way microbenchmark for the WPU module path.

Measures CRC-32 over the same bounded workloads on three deliberately
separated implementation paths -- strictly labeled:

  EMU(a2emu65)   native 65C02 software vs the 65C02 $C0nX MMIO window
                 driver (scripts/bench-wpu-mmio.py; cycle counts from
                 a2emu65 --profile, deterministic x2)
  CROSS-BUILD    the RP2350 C implementation (wpu_crc32 from the firmware
                 runtime) compiled for -mcpu=cortex-m33 -mthumb -Os:
                 .text size of the function/TU; the harness also compiles
                 for the target (no on-silicon cycles are claimed -- the
                 physical Pico 2 WH is not flashed by this task)
  HOST           the same C function run natively (host x86-64 proxy for
                 the compiled code), and the dynamically loaded wpu_mod_v1
                 crc32 module executed through the real
                 wpu_proto + wpu_rp2350_bridge wire path with exact frame
                 and wire-byte accounting (firmware/wpu-runtime/test/
                 bench_bridge_3way.c)

Usage: scripts/bench-a21865-3way.py [--json OUT.json] [--work DIR]
"""
import argparse
import json
import re
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
CROSS_CC = "arm-none-eabi-gcc"
CROSS_NM = "arm-none-eabi-nm"


def run(cmd, **kw):
    return subprocess.run([str(c) for c in cmd], check=True, text=True,
                          stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                          **kw).stdout


def bin_of(name):
    return shutil.which(name)


def bench_a2emu65(work):
    """EMU path: run the A2-1650 a2emu65 A/B and keep the crc32 rows."""
    out = run([sys.executable, ROOT / "scripts/bench-wpu-mmio.py",
               "--json", work / "mmio.json", "--work", work / "mmio-work"])
    (work / "mmio.log").write_text(out)
    rows = json.loads((work / "mmio.json").read_text())["rows"]
    crc = [r for r in rows if r["case"].startswith("crc32-")]
    assert crc, "no crc32 rows in the MMIO bench"
    return {"tool": "a2emu65", "rows": crc,
            "note": "sw=65C02 software CRC-32; mmio=65C02 driving the "
                    "$C0nX window (client-side cost, not the module protocol)"}


def bench_cross(work):
    """CROSS-BUILD path: cortex-m33 build of the firmware CRC and harness."""
    src = ROOT / "firmware/wpu-runtime/src/wpu_verify.c"
    inc_rt = ROOT / "firmware/wpu-runtime/include"
    inc_rp = ROOT / "firmware/wpu-rp2350/include"
    obj = work / "wpu_verify_m33.o"
    run([CROSS_CC, "-mcpu=cortex-m33", "-mthumb", "-Os", "-std=c11",
         "-Wall", "-Wextra", "-Werror", "-ffunction-sections",
         "-fdata-sections", "-I", inc_rt, "-I", inc_rp, "-c", src,
         "-o", obj])
    size = run(["arm-none-eabi-size", "-A", obj])
    (work / "cross-size.log").write_text(size)
    text_total = sum(int(m.group(1)) for m in
                     re.finditer(r"^\.text[.A-Za-z0-9_]*\s+(\d+)", size, re.M))
    nm = run([CROSS_NM, "--print-size", "--defined-only", obj])
    (work / "cross-nm.log").write_text(nm)
    sym = {}
    for line in nm.splitlines():
        parts = line.split()
        if len(parts) == 4 and parts[3] in ("wpu_crc32", "wpu_verify",
                                            "wpu_vm_exec"):
            sym[parts[3]] = int(parts[1], 16)

    return {"tool": f"{CROSS_CC} {run([CROSS_CC, '-dumpversion']).strip()}",
            "flags": "-mcpu=cortex-m33 -mthumb -Os",
            "tu_text_bytes": text_total,
            "symbols": sym,
            "note": "exact sizes; no on-silicon cycles (hardware not "
                    "flashed by this task; the image link is make crosscheck"
                    " / make pico)"}


def bench_host_proxy(work):
    """HOST path: the compiled C function run natively over both sizes."""
    src = ROOT / "firmware/wpu-runtime/src/wpu_verify.c"
    inc_rt = ROOT / "firmware/wpu-runtime/include"
    inc_rp = ROOT / "firmware/wpu-rp2350/include"
    prog = work / "host_crc_bench.c"
    prog.write_text(r"""
#define _POSIX_C_SOURCE 199309L
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
uint32_t wpu_crc32(const uint8_t *data, size_t len);
static uint64_t ns(void) {
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}
int main(int argc, char **argv) {
    static uint8_t buf[4096];
    uint32_t len = (argc > 1) ? (uint32_t)strtoul(argv[1], NULL, 0) : 255u;
    int reps = (argc > 2) ? atoi(argv[2]) : 200000;
    volatile uint32_t sink = 0u;
    uint64_t t0, t1;
    uint32_t i;
    for (i = 0; i < len; i++) buf[i] = (uint8_t)(i * 7u + 1u);
    for (i = 0; i < 1000u; i++) sink ^= wpu_crc32(buf, len);
    t0 = ns();
    for (i = 0; i < (uint32_t)reps; i++) sink ^= wpu_crc32(buf, len);
    t1 = ns();
    printf("{\"in_len\":%u,\"reps\":%d,\"ns_per_op\":%llu,\"crc\":%u}\n",
           len, reps, (unsigned long long)((t1 - t0) / (uint64_t)reps),
           sink);
    return 0;
}
""")
    out = run(["cc", "-O2", "-std=c11", "-I", inc_rt, "-I", inc_rp,
               prog, src, "-o", work / "host_crc_bench"])
    (work / "host-build.log").write_text(out)
    rows = []
    for ln, reps in ((255, 200000), (4096, 20000)):
        o = run([work / "host_crc_bench", str(ln), str(reps)])
        (work / f"host-{ln}.log").write_text(o)
        rows.append(json.loads(o.strip().splitlines()[-1]))
    return {"tool": "cc -O2 (host x86-64)", "rows": rows,
            "note": "native proxy for the compiled C; NOT RP2350 cycles"}


def bench_module_bridge(work, reps):
    """HOST path: dynamic module through the real proto+bridge wire path."""
    run(["make", "-C", ROOT / "firmware/wpu-runtime",
         "build/wpu-bridge-bench"])
    bench = ROOT / "firmware/wpu-runtime/build/wpu-bridge-bench"
    out = run([bench, str(reps)])
    (work / "bridge-bench.log").write_text(out)
    rows = [json.loads(l) for l in out.splitlines() if l.startswith("{")]
    return {"tool": "wpu-bridge-bench (proto+bridge over SPSC rings)",
            "rows": rows,
            "note": "exact wire bytes/frames; HOST wall-clock for the "
                    "whole guest-visible path (build+push+pump+parse)"}


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--json", type=Path)
    ap.add_argument("--work", type=Path)
    ap.add_argument("--reps", type=int, default=400)
    args = ap.parse_args()
    work = args.work or ROOT / "build/a21865-3way"
    work.mkdir(parents=True, exist_ok=True)

    assert bin_of("a2emu65"), "a2emu65 not on PATH"
    assert bin_of(CROSS_CC), f"{CROSS_CC} not on PATH"
    assert bin_of("cc"), "host cc not on PATH"

    result = {
        "task": "A2-1865",
        "crc": {"emu_a2emu65": bench_a2emu65(work),
                "cross_build": bench_cross(work),
                "host_proxy": bench_host_proxy(work),
                "host_module_bridge": bench_module_bridge(work, args.reps)},
    }
    if args.json:
        args.json.write_text(json.dumps(result, indent=1) + "\n")
    print("== A2-1865 3-way microbench (CRC-32) ==")
    c = result["crc"]
    for row in c["emu_a2emu65"]["rows"]:
        print("EMU(a2emu65)  {:12s} sw={:>9} cyc/op  mmio-window={:>8} "
              "cyc/op".format(row["case"], row["sw_per"], row["mmio_per"]))
    x = c["cross_build"]
    print("CROSS-BUILD   -mcpu=cortex-m33 -mthumb -Os: TU .text={} B, "
          "wpu_crc32={} B".format(
              x["tu_text_bytes"], x["symbols"].get("wpu_crc32", "?")))
    for row in c["host_proxy"]["rows"]:
        print("HOST(proxy)   crc32 {:4d} B: {:>8} ns/op".format(
            row["in_len"], row["ns_per_op"]))
    for row in c["host_module_bridge"]["rows"]:
        if row["row"] == "module-load":
            print("HOST(module)  load: image={} B frames={} wire={} B".format(
                row["image_bytes"], row["load_frames"],
                row["load_wire_bytes"]))
        else:
            print("HOST(module)  crc32 {:4d} B: {:>8} ns/op  frames={} "
                  "wire={} B steps={} fuel={}".format(
                      row["in_len"], row["ns_per_exec"], row["exec_frames"],
                      row["exec_wire_bytes"], row["vm_steps"],
                      row["fuel_used"]))
    print("bench-a21865-3way: PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
