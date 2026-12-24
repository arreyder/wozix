#!/usr/bin/env python3
"""A2-3586 apples-to-apples net 65C02 guest-cycle comparison.

Columns (guest cycles only, accelerator/fabric time excluded):
  native   -- measured a2emu65 byte-sliced CRC-32, 52.6 cyc/B (A2-3558;
              range 52.1-52.6 over w64/r512/r4k fixtures).
  framed   -- explicit buffer-transfer offload over the A2-3558 framed
              client shape: 334-342 cyc/B measured/modelled there; this
              bench uses the committed midpoint 338 cyc/B + 376 fixed
              (the calibrated base_fixed from A2-3558 anchors).
  fifo     -- explicit fast-FIFO transfer: the A2-3558 frame model's
              data-copy term (21 cyc/B, anchored) + same 376 fixed,
              CRC-16 framing removed. Still pays a copy per byte.
  zerocopy -- A2FPGA passive observation: bytes are already on the bus
              for the CPU's own stores, so the guest pays only ARM
              setup, status polling and the guarded result readback.
              Fixed cost does not grow with buffer size (<=16 KiB).

Zero-copy fixed-cost derivation (65C02 cycles, conservative):
  ARM setup: 5 register writes (base lo/hi, len lo/hi, ctrl) plus
    index writes = 10 side-port accesses x 18 cyc = 180
  Poll: 2 status reads (doubled-guard read) x 20 = 40
  Readback: 2 passes of (status+epoch+written+moved + crc4 + sum4 +
    xor1 + nl4 + zero4 + hi4 = 29 accesses) x 18 = 1044
  Total fixed = 1264 cycles. The buffer writes themselves are the
  CPU's own work in every column and are not charged to any of them.

This is a HOST model (labelled Trusted in the A2-3586 report): the
per-access constants are estimates for a side-port register loop,
not a2emu65-measured guest code. The native and framed anchors are
measured (A2-3558). Deterministic: no randomness, no wall clock.
"""
import json
import sys

NATIVE_CYC_PER_BYTE = 52.6
FRAMED_CYC_PER_BYTE = 338.0   # midpoint of measured 334-342 (A2-3558)
FIXED_FRAMED = 376            # A2-3558 calibrated base_fixed
FIFO_CYC_PER_BYTE = 21.0      # A2-3558 anchored data-copy term
ZEROCOPY_FIXED = 1264         # derived above; independent of n <= 16 KiB
SIZES = [64, 512, 1024, 4096, 16384]


def row(n):
    native = round(NATIVE_CYC_PER_BYTE * n)
    framed = round(FRAMED_CYC_PER_BYTE * n) + FIXED_FRAMED
    fifo = round(FIFO_CYC_PER_BYTE * n) + FIXED_FRAMED
    zero = ZEROCOPY_FIXED
    return {
        "bytes": n,
        "native_crc32_cycles": native,
        "framed_offload_cycles": framed,
        "fast_fifo_cycles": fifo,
        "zerocopy_passive_cycles": zero,
        "saved_vs_native": native - zero,
        "saved_vs_framed": framed - zero,
        "saved_vs_fifo": fifo - zero,
    }


def main():
    rows = [row(n) for n in SIZES]
    # sanity: zero-copy wins at every size including 64 B, and savings
    # grow monotonically with buffer size against every column.
    for r in rows:
        assert r["saved_vs_native"] > 0, r
        assert r["saved_vs_framed"] > 0, r
        assert r["saved_vs_fifo"] > 0, r
    for a, b in zip(rows, rows[1:]):
        assert b["saved_vs_native"] > a["saved_vs_native"]
        assert b["saved_vs_framed"] > a["saved_vs_framed"]
    # break-even vs native: smallest n with 52.6*n > fixed
    breakeven = int(ZEROCOPY_FIXED / NATIVE_CYC_PER_BYTE) + 1
    out = {
        "task": "A2-3586",
        "model": "host deterministic cycle model; native/framed anchors measured in A2-3558",
        "native_cyc_per_byte": NATIVE_CYC_PER_BYTE,
        "framed_cyc_per_byte": FRAMED_CYC_PER_BYTE,
        "fifo_cyc_per_byte": FIFO_CYC_PER_BYTE,
        "fixed_framed_fifo_cycles": FIXED_FRAMED,
        "zerocopy_fixed_cycles": ZEROCOPY_FIXED,
        "breakeven_bytes_vs_native": breakeven,
        "rows": rows,
    }
    print("%6s %12s %12s %12s %12s %12s %12s" %
          ("bytes", "native", "framed", "fifo", "zerocopy",
           "save_native", "save_framed"))
    for r in rows:
        print("%6d %12d %12d %12d %12d %12d %12d" %
              (r["bytes"], r["native_crc32_cycles"],
               r["framed_offload_cycles"], r["fast_fifo_cycles"],
               r["zerocopy_passive_cycles"], r["saved_vs_native"],
               r["saved_vs_framed"]))
    print("breakeven_vs_native_bytes=%d" % breakeven)
    if "--json" in sys.argv:
        print(json.dumps(out, indent=2, sort_keys=True))
    print("bench_zero_copy_cycles: PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
