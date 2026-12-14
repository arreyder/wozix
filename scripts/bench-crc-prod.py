#!/usr/bin/env python3
"""Matched before/after cycles for the production CRC sites (A2-1019/A2-1027).

Builds the real sources, not transcriptions: "before" comes from git at
BASE, "after" from the working tree. Both use the pinned LLVM-MOS -Oz (the
netd/pppnetd compiler) and run under mos-sim. Every result is checked
against a host CRC.
"""
import subprocess
import sys
from binascii import crc_hqx
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
CC = ROOT / "toolchains/.install/llvm-mos-repaired/bin/mos-sim-clang"
WORK = ROOT / "build/crc-prod-bench"
NETD = "os/maux/netd/"
BASE = "d63fa0a2577b8062a57e124112d780532f37a899"
SIZES = (1, 64, 256, 576)

HARNESS = """#include <stdint.h>
#include <stdio.h>
#include <time.h>
#ifdef SLIP
#include "slip_crc.h"
#define CALL(p, n) slip_crc16(p, n)
#else
extern uint16_t ppp_fcs16(uint16_t, const unsigned char *, int);
#define CALL(p, n) ppp_fcs16(0xffff, p, n)
#endif
static unsigned char a[576];
volatile int len;
int main(void) {
    static const int ns[] = {%s};
    for (int i = 0; i < 576; i++) a[i] = i * 73 + 37 + (i >> 8);
    for (int k = 0; k < %d; k++) {
        len = ns[k];
        long t0 = clock();
        uint16_t r = CALL(a, len);
        long t1 = clock();
        printf("%%d %%lu %%04x\\n", ns[k], (unsigned long)(t1 - t0), r);
    }
    return 0;
}
""" % (", ".join(map(str, SIZES)), len(SIZES))


def fcs(data):
    f = 0xFFFF
    for b in data:
        f ^= b
        for _ in range(8):
            f = (f >> 1) ^ 0x8408 if f & 1 else f >> 1
    return f


def measure(tag, source, flags):
    exe = WORK / tag
    subprocess.run([CC, "-mcpu=mos65c02", "-Oz", *flags, WORK / "h.c", source,
                    "-o", exe], check=True, cwd=ROOT)
    out = subprocess.check_output(["mos-sim", "--cmos", exe], text=True)
    return {int(n): (int(c), int(r, 16)) for n, c, r in map(str.split, out.splitlines())}


def main():
    WORK.mkdir(parents=True, exist_ok=True)
    (WORK / "h.c").write_text(HARNESS)
    data = bytes((i * 73 + 37 + (i >> 8)) & 255 for i in range(576))
    sites = (("ppp_fcs16", "checksum65.s", [], fcs),
             ("slip_crc16", "slip_crc.c", ["-DSLIP", "-I", NETD],
              lambda d: crc_hqx(d, 0xFFFF)))
    failed = False
    print("| Site | B | Cycles before -> after | Reduction |")
    print("|---|---:|---:|---:|")
    for site, name, flags, oracle in sites:
        old = WORK / ("before-" + name)
        old.write_bytes(subprocess.check_output(["git", "show", f"{BASE}:{NETD}{name}"], cwd=ROOT))
        before = measure(site + "-before", old, flags)
        after = measure(site + "-after", ROOT / NETD / name, flags)
        for n in SIZES:
            (bc, br), (ac, ar) = before[n], after[n]
            if not br == ar == oracle(data[:n]):
                failed = True
                print(f"FAIL {site} {n}: {br:04x} {ar:04x} != {oracle(data[:n]):04x}")
            print(f"| {site} | {n} | {bc} -> {ac} | {1 - ac / bc:.2%} |")
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
