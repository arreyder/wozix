#!/usr/bin/env python3
"""Matched before/after cycles for the production CRC sites (A2-1019/27/30).

Builds the real sources, not transcriptions: "before" comes from git at the
commit each site last changed from, "after" from the working tree. netd and
pppnetd use LLVM-MOS -Oz, libmaux -Os; all run under mos-sim. Every result is
checked against a host CRC.
"""
import subprocess
import sys
from binascii import crc_hqx
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
CC = ROOT / "toolchains/.install/llvm-mos-repaired/bin/mos-sim-clang"
WORK = ROOT / "build/crc-prod-bench"
NETD = "os/maux/netd/"
BASE = "d63fa0a2577b8062a57e124112d780532f37a899"      # bit loops
FOLD = "99e165f2b7195d02f53bec2f3d8ec4080fc5eba2"      # C byte folds
SIZES = (1, 64, 256, 576)
NET_SIZES = (12, 64, 140, 204)          # crc16() takes an unsigned char length

HARNESS = """#include <stdint.h>
#include <stdio.h>
#include <time.h>
#if defined(NET)
extern unsigned maux__crc16(const unsigned char *, unsigned char);
#define CALL(p, n) maux__crc16(p, n)
#elif defined(SLIP)
#include "slip_crc.h"
#define CALL(p, n) slip_crc16(p, n)
#else
extern uint16_t ppp_fcs16(uint16_t, const unsigned char *, int);
#define CALL(p, n) ppp_fcs16(0xffff, p, n)
#endif
static unsigned char a[576];
volatile int len;
int main(void) {
    static const int ns[] = {SIZES};
    for (int i = 0; i < 576; i++) a[i] = i * 73 + 37 + (i >> 8);
    for (int k = 0; k < (int)(sizeof ns / sizeof *ns); k++) {
        len = ns[k];
        long t0 = clock();
        uint16_t r = CALL(a, len);
        long t1 = clock();
        printf("%d %lu %04x\\n", ns[k], (unsigned long)(t1 - t0), r);
    }
    return 0;
}
"""


def fcs(data):
    f = 0xFFFF
    for b in data:
        f ^= b
        for _ in range(8):
            f = (f >> 1) ^ 0x8408 if f & 1 else f >> 1
    return f


def git(commit, path):
    return subprocess.check_output(["git", "show", f"{commit}:{path}"],
                                   cwd=ROOT, text=True)


def measure(tag, source, sizes, flags):
    exe = WORK / tag
    subprocess.run([CC, "-mcpu=mos65c02", "-DSIZES=" + ",".join(map(str, sizes)),
                    *flags, WORK / "h.c", source,
                    "-o", exe], check=True, cwd=ROOT)
    out = subprocess.check_output(["mos-sim", "--cmos", exe], text=True)
    return {int(n): (int(c), int(r, 16)) for n, c, r in map(str.split, out.splitlines())}


def main():
    WORK.mkdir(parents=True, exist_ok=True)
    (WORK / "h.c").write_text(HARNESS)
    data = bytes((i * 73 + 37 + (i >> 8)) & 255 for i in range(576))
    ccitt = lambda d: crc_hqx(d, 0xFFFF)
    net = git(FOLD, "sdk/maux/common/net.c")
    net = net[net.index("static unsigned crc16("):]
    net_c = net[:net.index("\n}\n") + 3].replace("static unsigned crc16",
                                                 "unsigned maux__crc16")
    (WORK / "net-before.c").write_text(net_c)
    (WORK / "ppp-before.s").write_text(git(BASE, NETD + "checksum65.s"))
    (WORK / "slip-before.c").write_text(git(FOLD, NETD + "slip_crc.c"))
    slip = ["-DSLIP", "-I", NETD, "-Oz"]
    sites = (("ppp_fcs16", WORK / "ppp-before.s", ROOT / (NETD + "checksum65.s"),
              SIZES, ["-Oz"], ["-Oz"], fcs),
             ("slip_crc16", WORK / "slip-before.c", ROOT / (NETD + "checksum65.s"),
              SIZES, slip, slip, ccitt),
             ("net crc16", WORK / "net-before.c", ROOT / "sdk/maux/llvm-mos/crc16.s",
              NET_SIZES, ["-DNET", "-Os"], ["-DNET", "-Os"], ccitt))
    failed = False
    print("| Site | B | Cycles before -> after | Reduction |")
    print("|---|---:|---:|---:|")
    for site, old, new, sizes, old_flags, new_flags, oracle in sites:
        tag = site.replace(" ", "-")
        before = measure(tag + "-before", old, sizes, old_flags)
        after = measure(tag + "-after", new, sizes, new_flags)
        for n in sizes:
            (bc, br), (ac, ar) = before[n], after[n]
            if not br == ar == oracle(data[:n]):
                failed = True
                print(f"FAIL {site} {n}: {br:04x} {ar:04x} != {oracle(data[:n]):04x}")
            print(f"| {site} | {n} | {bc} -> {ac} | {1 - ac / bc:.2%} |")
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
