#!/usr/bin/env python3
"""Matched before/after cycles for lsslot's CRC-16/CCITT-FALSE (A2-1050).

Extracts lss_crc_update from git HEAD ("before") and the working tree
("after"), builds both with LLVM-MOS -Oz under mos-sim, and checks the
resulting CRCs agree. The production call is a 256 B bus page.
"""
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
CC = ROOT / "toolchains/.install/llvm-mos-repaired/bin/mos-sim-clang"
WORK = ROOT / "build/lsslot-crc-bench"
HARNESS = r'''
#include <stdint.h>
#include <stdio.h>
#include <time.h>
%%FN%%
static unsigned char a[576];
volatile int len;
int main(void) {
    static const int ns[] = {64, 256, 576};
    for (int i = 0; i < 576; i++) a[i] = i * 73 + 37 + (i >> 8);
    for (int k = 0; k < 3; k++) {
        len = ns[k];
        long t0 = clock();
        unsigned r = lss_crc_update(0xFFFFu,
                                    (const volatile unsigned char *)a, len);
        long t1 = clock();
        printf("%d %lu %04x\n", ns[k], (unsigned long)(t1 - t0), r);
    }
    return 0;
}
'''


def extract(src):
    i = src.index("static inline unsigned lss_crc_update")
    return src[i:src.index("\n}\n", i) + 3]


def measure(tag, src):
    WORK.mkdir(parents=True, exist_ok=True)
    (WORK / "h.c").write_text(HARNESS.replace("%%FN%%", extract(src)))
    exe = WORK / tag
    subprocess.run([CC, "-mcpu=mos65c02", "-Oz", str(WORK / "h.c"), "-o",
                    str(exe)], check=True, cwd=ROOT)
    out = subprocess.check_output(["mos-sim", "--cmos", str(exe)], text=True)
    return {int(n): (int(c), r) for n, c, r in
            (line.split() for line in out.splitlines())}


def main():
    before = subprocess.check_output(
        ["git", "show", "HEAD:apps/maux/lsslot_core.h"], cwd=ROOT, text=True)
    after = (ROOT / "apps/maux/lsslot_core.h").read_text()
    b = measure("before", before)
    a = measure("after", after)
    failed = False
    print("| Site | B | Cycles before -> after | Reduction | CRC |")
    print("|---|---:|---:|---:|---|")
    for n in (64, 256, 576):
        if b[n][1] != a[n][1]:
            failed = True
            print(f"FAIL {n}: {b[n]} != {a[n]}")
        print(f"| lss_crc_update | {n} | {b[n][0]} -> {a[n][0]} | "
              f"{1 - a[n][0] / b[n][0]:.2%} | {b[n][1]} |")
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
