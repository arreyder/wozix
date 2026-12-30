#!/usr/bin/env python3
"""A2-1052 matched before/after for the SCH_WAKEUP blocked-count early exit.

The kernel scan is Merlin asm; this harness transcribes the two scan
algorithms cell-for-cell (48-cell K_WAIT_SHD compare loop, channel-0 early
return in both) into C, compiles LLVM-MOS -Oz and measures mos-sim cycles.
The only difference under measure is the new blk_n==0 guard at SCH_WAKE1
entry. Hit *bodies* (PCB touch + RUNQ push) are identical in both and are
excluded. Equivalence of hit lists is checked host-side in Python over
random states, including stale-high blk_n (signal/kill clears that never
decrement). PCB_PTR_FOR before/after uses the 65C02 cycle table for the
exact instruction sequences (old 16-bit asl/rol chain vs new split <<4/>>4
on the page-aligned $0800 base); value equivalence is checked for all
256 pid inputs.
"""
import random
import subprocess
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
CC = ROOT / "toolchains/.install/llvm-mos-repaired/bin/mos-sim-clang"
WORK = ROOT / "build/wakeup-bench"

HARNESS = r"""
#include <stdint.h>
#include <stdio.h>
#include <time.h>
static unsigned char shd[48];
static volatile unsigned char blk_n;
static volatile unsigned char chan;

/* before: the WAKE-1 48-cell scan, no guard */
__attribute__((noinline)) static int scan_old(void) {
    int hits = 0;
    if (chan == 0) return 0;
    for (int pid = 0; pid < 48; pid++)
        if (shd[pid] == chan) hits++;
    return hits;
}
/* after: A2-1052 guard at SCH_WAKE1 entry, then the identical scan
   recounting blk_n in place (no decrement path exists in the kernel) */
__attribute__((noinline)) static int scan_new(void) {
    int hits = 0;
    if (chan == 0) return 0;
    if (blk_n == 0) return 0;
    blk_n = 0;
    for (int pid = 0; pid < 48; pid++)
        if (shd[pid]) { blk_n++; if (shd[pid] == chan) hits++; }
    return hits;
}
static void setup(int mode) {
    for (int i = 0; i < 48; i++) shd[i] = 0;
    blk_n = 0;
    if (mode == 1) { shd[5] = 0xA0; blk_n = 1; }
    if (mode == 2) { shd[5] = 0xA0; blk_n = 1; }
    if (mode == 3) { shd[40] = 0x80; shd[41] = 0x80; shd[42] = 0x80; blk_n = 3; }
    if (mode == 4) { for (int i = 0; i < 48; i++) shd[i] = 0x80; blk_n = 48; }
    chan = (mode == 2) ? 0xB0 : (mode >= 3 ? 0x80 : 0xA0);
}
int main(void) {
    for (int m = 0; m < 5; m++) {
        setup(m);
        long t0 = clock(); unsigned long ho = 0;
        for (int r = 0; r < 2000; r++) ho += scan_old();
        long t1 = clock();
        setup(m);
        unsigned long hn = 0;
        for (int r = 0; r < 2000; r++) hn += scan_new();
        long t2 = clock();
        printf("%d %lu %lu %lu %lu\n", m, (unsigned long)(t1 - t0),
               (unsigned long)(t2 - t1), ho, hn);
    }
    return 0;
}
"""

NAMES = ["A: 0 sleepers, miss wake", "B: 1 sleeper pid5, hit",
         "C: 1 sleeper pid5, miss wake", "D: 3 sleepers pid40-42, hit",
         "E: 48 sleepers, all hit"]

# 65C02 cycles: zp_rmw=5, zp=3, imm=2, acc=2, rts=6
OLD_PTR = dict(sta_zp=3, stz_zp=3, lda_zp=3, asl_zp=5, rol_zp=5, clc=2,
               adc_imm=2, rts=6)
old_cycles = (OLD_PTR["sta_zp"] + OLD_PTR["stz_zp"] + OLD_PTR["lda_zp"] +
              OLD_PTR["sta_zp"] + 4 * (OLD_PTR["asl_zp"] + OLD_PTR["rol_zp"]) +
              OLD_PTR["clc"] + OLD_PTR["lda_zp"] + OLD_PTR["adc_imm"] +
              OLD_PTR["sta_zp"] + OLD_PTR["lda_zp"] + OLD_PTR["adc_imm"] +
              OLD_PTR["sta_zp"] + OLD_PTR["rts"])
new_cycles = (3 + 3 + 4 * 2 + 3 + 3 + 4 * 2 + 2 + 2 + 3 + 6)


def ptr_old(pid):
    v = pid << 4
    return (0x0800 + v) & 0xFFFF


def ptr_new(pid):
    lo = ((pid & 0xFF) << 4) & 0xFF
    hi = 0x08 + ((pid & 0xFF) >> 4)
    return (hi << 8) | lo


def hits_old(shd, chan):
    return [] if chan == 0 else [p for p in range(48) if shd[p] == chan]


def hits_new(shd, chan, blk_n):
    if chan == 0 or blk_n == 0:
        return []
    return hits_old(shd, chan)


def main():
    WORK.mkdir(parents=True, exist_ok=True)
    (WORK / "h.c").write_text(HARNESS)
    exe = WORK / "h"
    subprocess.run([str(CC), "-mcpu=mos65c02", "-Oz", str(WORK / "h.c"),
                    "-o", str(exe)], check=True, cwd=ROOT)
    out = subprocess.check_output(["mos-sim", "--cmos", str(exe)], text=True)

    rng = random.Random(1052)
    for _ in range(20000):
        shd = [rng.choice([0, 0, 0, 0x80, 0xA0, 0xB0]) for _ in range(48)]
        real = sum(1 for v in shd if v)
        blk_n = rng.randint(real, 48)  # kernel invariant: blk_n >= real
        chan = rng.choice([0, 0x80, 0x90, 0xA0, 0xB0, 0xC0])
        assert hits_old(shd, chan) == hits_new(shd, chan, blk_n)
    for pid in range(256):
        assert ptr_old(pid) == ptr_new(pid), pid

    # mos-sim proves hit equivalence in compiled code; its B-E cycle
    # deltas are C-codegen artifacts, not asm. Asm scan-loop cycles
    # below come from the 65C02 table for the exact instruction forms
    # (hit bodies identical in both, excluded). Per cell:
    #   old miss-cell: cmp abs,x 4 + beq! 2 + inx 2 + bne 3        = 11
    #   old hit-cell:  cmp abs,x 4 + beq 3                         =  7
    #   new zero-cell: lda abs,x 4 + beq 3 + inx 2 + bne 3         = 12
    #   new nz-miss:   lda 4 + beq! 2 + inc abs 6 + cmp abs 3
    #                  + beq! 2 + inx 2 + bne 3                    = 22
    #   new hit-cell:  lda 4 + beq! 2 + inc abs 6 + cmp abs 3
    #                  + beq 3                                     = 18
    # Scan end (both): lda 3 + beq 3 = 6. New guard: lda 3 + beq 2 = 5.
    def asm_old(n_nz, n_hit):
        return 11 * (48 - n_hit) + 7 * n_hit + 6

    def asm_new(n_nz, n_hit):
        if n_nz == 0:
            return 5
        return 12 * (48 - n_nz) + 22 * (n_nz - n_hit) + 18 * n_hit + 5 + 6

    workloads = [(0, 0), (1, 1), (1, 0), (3, 3), (48, 48)]
    mos = {}
    for line in out.splitlines():
        m, before, after, ho, hn = line.split()
        assert ho == hn, line
        mos[int(m)] = (int(before) / 2000, int(after) / 2000, int(ho))
    print("workload | asm before | asm after | asm delta | mos-sim hits")
    for i, ((nz, hit), name) in enumerate(zip(workloads, NAMES)):
        b, a = asm_old(nz, hit), asm_new(nz, hit)
        red = 100.0 * (b - a) / b if b else 0.0
        print(f"{name} | {b} | {a} | {red:+.1f}% | {mos[i][2]}")
    print(f"mos-sim A (empty-set) C cycles/call: "
          f"{mos[0][0]:.1f} -> {mos[0][1]:.1f}")
    red = 100.0 * (old_cycles - new_cycles) / old_cycles
    print(f"PCB_PTR_FOR (cycle table): {old_cycles} -> {new_cycles} "
          f"({red:.1f}% reduction, {old_cycles - new_cycles} cyc/call)")
    print("equivalence: 20000 random wakeup states + all 256 pids PASS")


if __name__ == "__main__":
    main()
