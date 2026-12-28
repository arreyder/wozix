#!/usr/bin/env python3
"""check-gowin-fit.py -- A2-1881 budget gate for `make synth-gowin`.

Parses the `yosys synth_gowin ... stat` log of rtl/a2fpga_proactive.v and
fails when the mapped primitives exceed the A2-1862 A2N20v2 classic free
budget:

    LUT1-4 total  <= 25% of 12,176 free  (3,044)
    DFF* total    <= 15% of 11,523 free  (1,728)
    BSRAM total   <= 1 of 6 free GW2AR-18 blocks (46 total; line_lo_mem)

BSRAM counts every Gowin block-RAM primitive emitted by Yosys
`synth_gowin` (`BSRAM*`, `DPX9B*`, `SDPB*`, `SDPX9B*`, `SP*`, `SDP*`,
`DP*`, `pROM*`) so DPX9B/SDPB mappings never report BSRAM=0.

LUT1-4 and the dedicated MUX2_LUT5-8 primitives are reported separately
(the muxes do not consume LUT4 blocks; combining them is misleading).

usage: check-gowin-fit.py LOG
       check-gowin-fit.py LOG --lut-free N --dff-free N
                               --lut-pct P --dff-pct P --bsram-max N
exit: 0 pass, 1 over budget, 2 bad usage/unreadable log.
A log without a stat section (e.g. yosys absent, empty run) exits 0 with
an explicit SKIP line so `make synth-gowin` stays usable without yosys.
"""
import argparse
import re
import sys

DEFAULT_LUT_FREE = 12176   # A2-1862 A2N20v2 classic: 20736 - 8560 used
DEFAULT_DFF_FREE = 11523   # 15750 - 4227 used
DEFAULT_LUT_PCT = 25       # brief trigger: >25% of free LUTs
DEFAULT_DFF_PCT = 15       # brief trigger: >15% of free FFs
DEFAULT_BSRAM_MAX = 1      # line_lo_mem DPX9B/SDPB; 6 free of 46 GW2AR-18 blocks
DEVICE_BSRAM_TOTAL = 46    # GW2AR-18 total BSRAM blocks

BSRAM_NAME = re.compile(
    r"^(?:BSRAM\w*|DPX9B\w*|SDPX9B\w*|SDPB\w*|DPX9\w*|DPB\w*|"
    r"SPX9\w*|SP|SDPX9\w*|SDP|DP|pROMX9|pROM)$")
PRIM = re.compile(
    r"^\s+(LUT[1-4]|DFF\w*|MUX2_LUT[5-8]|"
    r"BSRAM\w*|DPX9B\w*|SDPX9B\w*|SDPB\w*|DPX9\w*|DPB\w*|"
    r"SPX9\w*|SP|SDPX9\w*|SDP|DP|pROMX9|pROM)\s+(\d+)\s*$")


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("log")
    ap.add_argument("--lut-free", type=int, default=DEFAULT_LUT_FREE)
    ap.add_argument("--dff-free", type=int, default=DEFAULT_DFF_FREE)
    ap.add_argument("--lut-pct", type=float, default=DEFAULT_LUT_PCT)
    ap.add_argument("--dff-pct", type=float, default=DEFAULT_DFF_PCT)
    ap.add_argument("--bsram-max", type=int, default=DEFAULT_BSRAM_MAX)
    args = ap.parse_args()

    try:
        with open(args.log, "r", errors="replace") as f:
            lines = f.readlines()
    except OSError as e:
        print("gowin-fit: cannot read %s (%s)" % (args.log, e), file=sys.stderr)
        return 2

    # yosys may print the module stat more than once (synth_gowin plus an
    # explicit `stat`, or nested passes); only the LAST '=== ... ==='
    # block counts, so duplicate blocks can never be summed (A2-1883).
    block = []
    for line in lines:
        if line.startswith("=== "):
            block = []
        else:
            block.append(line)
    counts = {}
    for line in block:
        m = PRIM.match(line)
        if m:
            name, n = m.group(1), int(m.group(2))
            counts[name] = counts.get(name, 0) + n

    lut = sum(v for k, v in counts.items() if k.startswith("LUT"))
    mux2 = sum(v for k, v in counts.items() if k.startswith("MUX2_LUT"))
    dff = sum(v for k, v in counts.items() if k.startswith("DFF"))
    bsram = sum(v for k, v in counts.items() if BSRAM_NAME.match(k))

    if lut == 0 and dff == 0 and not counts:
        print("gowin-fit: SKIP (no synth_gowin stat in %s)" % args.log)
        return 0

    lut_cap = args.lut_free * args.lut_pct / 100.0
    dff_cap = args.dff_free * args.dff_pct / 100.0
    lut_pct = 100.0 * lut / args.lut_free
    dff_pct = 100.0 * dff / args.dff_free

    print("gowin-fit: LUT1-4=%d (%.1f%% of %d free, cap %.0f%%) "
          "MUX2_LUT5-8=%d DFF*=%d (%.1f%% of %d free, cap %.0f%%) "
          "BSRAM=%d/%d (6 free of %d GW2AR-18)"
          % (lut, lut_pct, args.lut_free, args.lut_pct, mux2, dff,
             dff_pct, args.dff_free, args.dff_pct, bsram,
             args.bsram_max, DEVICE_BSRAM_TOTAL))

    fails = []
    if lut > lut_cap:
        fails.append("LUT1-4 %d > cap %d (%.1f%% > %.0f%%)" %
                     (lut, int(lut_cap), lut_pct, args.lut_pct))
    if dff > dff_cap:
        fails.append("DFF* %d > cap %d (%.1f%% > %.0f%%)" %
                     (dff, int(dff_cap), dff_pct, args.dff_pct))
    if bsram > args.bsram_max:
        fails.append("BSRAM %d > cap %d" % (bsram, args.bsram_max))

    if fails:
        for f in fails:
            print("gowin-fit: FAIL %s" % f)
        print("gowin-fit: FAIL (SYNTH-prep budget exceeded)")
        return 1
    print("gowin-fit: PASS (SYNTH-prep generic primitives within the "
          "A2N20v2 free budget)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
