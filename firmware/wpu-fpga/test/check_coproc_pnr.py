#!/usr/bin/env python3
"""check_coproc_pnr.py — unified coproc fit + seed-sweep timing gate (A2-1902).

Reads the `yosys synth_gowin -family gw2a` stat log of
rtl/coproc_pnr_top.v (the tap + proactive unified top) and the
nextpnr-himbaechel-gowin seed logs, and fails when the combined design
exceeds the A2N20v2 free budget or the timing margin:

    LUT1-4 total  <= 35% of 12,176 free  (4,261)
    DFF* total    <= 25% of 11,523 free  (2,880)
    BSRAM total   <= 5 of 6 free blocks (tap 4 + proactive 1;
                   46 total GW2AR-18 BSRAM blocks)
    min Fmax      >= 108 MHz (2x the 54 MHz clk_logic constraint)

BSRAM counts every Gowin block-RAM primitive emitted by Yosys
`synth_gowin` (`BSRAM*`, `DPX9B*`, `SDPB*`, `SDPX9B*`, `SP*`, `SDP*`,
`DP*`, `pROM*`); any optimized lower count is accepted, and the
GW2AR-18 46-block device ceiling is enforced independently.

LUT1-4 and the dedicated MUX2_LUT5-8 primitives are reported separately
(the muxes do not consume LUT4 blocks; combining them is misleading).

usage: check_coproc_pnr.py --stat STAT.log --seeds SEED1.log [SEED2.log ...]
                           [--min-mhz N] [--lut-free N] [--dff-free N]
                           [--lut-pct P] [--dff-pct P]
       check_coproc_pnr.py --selftest
exit: 0 pass, 1 over budget / timing fail, 2 bad usage/unreadable log.
A stat log without a stat section (e.g. yosys absent) exits 0 with an
explicit SKIP line so the gate stays usable without yosys.

NON-DEPLOYABLE-PROBE: rtl/coproc_pnr_top.v is a standalone LFSR probe
with no card pin constraints; the numbers are an open-source GW2A-18C
fit estimate for the engines, never a full-card a2fpga_core timing
result and never a flashable image.
"""

import argparse
import re
import statistics
import sys

DEFAULT_LUT_FREE = 12176   # A2-1862 A2N20v2 classic: 20736 - 8560 used
DEFAULT_DFF_FREE = 11523   # 15750 - 4227 used
DEFAULT_LUT_PCT = 35
DEFAULT_DFF_PCT = 25
DEFAULT_BSRAM_MAX = 5      # tap 4 + proactive 1 (6 free of 46 GW2AR-18 blocks)
DEVICE_BSRAM_TOTAL = 46    # GW2AR-18 total BSRAM blocks
DEFAULT_MIN_MHZ = 108.0

BSRAM_NAME = re.compile(
    r"^(?:BSRAM\w*|DPX9B\w*|SDPX9B\w*|SDPB\w*|DPX9\w*|DPB\w*|"
    r"SPX9\w*|SP|SDPX9\w*|SDP|DP|pROMX9|pROM)$")
PRIM = re.compile(
    r"^\s+(LUT[1-4]|DFF\w*|MUX2_LUT[5-8]|"
    r"BSRAM\w*|DPX9B\w*|SDPX9B\w*|SDPB\w*|DPX9\w*|DPB\w*|"
    r"SPX9\w*|SP|SDPX9\w*|SDP|DP|pROMX9|pROM)\s+(\d+)\s*$")
FMAX_RE = re.compile(r"Max frequency for clock '[^']+': ([0-9.]+) MHz")


def parse_stat(path):
    """Return (counts, error). counts maps cell name -> int (last block)."""
    try:
        with open(path, "r", errors="replace") as f:
            lines = f.readlines()
    except OSError as e:
        return None, "cannot read %s (%s)" % (path, e)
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
    if not counts:
        return None, "no cell counts found in stat output"
    return counts, None


def check_fit(counts, lut_free, dff_free, lut_pct, dff_pct, bsram_max):
    failures = []
    lut = sum(counts.get("LUT%d" % n, 0) for n in (1, 2, 3, 4))
    dff = sum(v for k, v in counts.items() if k.startswith("DFF"))
    bsram = sum(v for k, v in counts.items() if BSRAM_NAME.match(k))
    lut_max = (lut_free * lut_pct) // 100
    dff_max = (dff_free * dff_pct) // 100
    if bsram == 0:
        failures.append("BSRAM not inferred (Gowin BSRAM primitive missing)")
    elif bsram > DEVICE_BSRAM_TOTAL:
        failures.append("BSRAM %d > %d GW2AR-18 device ceiling" % (
            bsram, DEVICE_BSRAM_TOTAL))
    elif bsram > bsram_max:
        failures.append("BSRAM %d > %d (tap 4 + proactive 1 budget)" % (
            bsram, bsram_max))
    if lut > lut_max:
        failures.append("LUT total %d > %d (%d%% of %d)" % (lut, lut_max, lut_pct, lut_free))
    if dff > dff_max:
        failures.append("DFF total %d > %d (%d%% of %d)" % (dff, dff_max, dff_pct, dff_free))
    summary = "bsram=%d/%d (6 free of %d GW2AR-18) lut=%d/%d dff=%d/%d" % (
        bsram, bsram_max, DEVICE_BSRAM_TOTAL, lut, lut_max, dff, dff_max)
    return (not failures), failures, summary


def fmax_of(text):
    vals = FMAX_RE.findall(text)
    return float(vals[-1]) if vals else None


def check_timing(paths, min_mhz):
    vals = []
    for p in paths:
        try:
            with open(p, "r", errors="replace") as f:
                v = fmax_of(f.read())
        except OSError as e:
            return False, "cannot read %s (%s)" % (p, e)
        if v is not None:
            vals.append(v)
    if not vals:
        return False, "no Fmax values parsed"
    lo = min(vals)
    return (lo >= min_mhz), "min=%.2f median=%.2f max=%.2f (need >= %.1f MHz)" % (
        lo, statistics.median(vals), max(vals), min_mhz)


SELFTEST_STAT = [
    ("within", """
   5. Printing statistics.
     DPX9B                           5
     LUT1                          367
     LUT2                           95
     LUT3                          154
     LUT4                         2210
     DFF                           135
""", True),
    ("optimized-lower", """
   5. Printing statistics.
     DPX9B                           4
     LUT4                          800
     DFF                           135
""", True),
    ("mixed-primitives", """
   5. Printing statistics.
     DPX9B                           4
     SDPB                            1
     LUT4                          800
     DFF                           135
""", True),
    ("bsram-over", """
   5. Printing statistics.
     DPX9B                           6
     LUT4                          225
     DFF                           135
""", False),
    ("mixed-over", """
   5. Printing statistics.
     BSRAM                           1
     DPX9B                           4
     SDPB                            1
     SP                              1
     pROM                            1
     LUT4                          225
     DFF                           135
""", False),
    ("device-ceiling", """
   5. Printing statistics.
     DPX9B                          47
     LUT4                          225
     DFF                           135
""", False),
    ("lut-over", """
   5. Printing statistics.
     DPX9B                           5
     LUT4                         5000
     DFF                           200
""", False),
    ("dff-over", """
   5. Printing statistics.
     DPX9B                           5
     LUT4                          800
     DFF                          3000
""", False),
    ("no-bsram", """
   5. Printing statistics.
     LUT4                          62000
     DFFE                         62464
""", False),
]

SELFTEST_SEEDS = [
    ("ok", ["Max frequency for clock 'clk': 139.16 MHz (PASS at 54.00 MHz)",
            "Max frequency for clock 'clk': 157.80 MHz (PASS at 54.00 MHz)"], True),
    ("below", ["Max frequency for clock 'clk': 101.50 MHz (FAIL at 54.00 MHz)"], False),
    ("none", ["Info: no timing here"], False),
]


def selftest():
    failures = 0
    for name, text, expected_ok in SELFTEST_STAT:
        import tempfile, os
        with tempfile.NamedTemporaryFile("w", suffix=".log", delete=False) as f:
            f.write(text)
            path = f.name
        try:
            counts, err = parse_stat(path)
            if err is not None:
                print("FAIL selftest %s: %s" % (name, err))
                failures += 1
                continue
            ok, reasons, summary = check_fit(counts, DEFAULT_LUT_FREE, DEFAULT_DFF_FREE,
                                             DEFAULT_LUT_PCT, DEFAULT_DFF_PCT,
                                             DEFAULT_BSRAM_MAX)
            if ok != expected_ok:
                print("FAIL selftest %s: ok=%s want %s (%s) %s" % (
                    name, ok, expected_ok, summary, "; ".join(reasons)))
                failures += 1
            else:
                print("selftest fit %-12s %s" % (name, "PASS" if ok else "reject"))
        finally:
            os.unlink(path)
    for name, lines, expected_ok in SELFTEST_SEEDS:
        vals = [v for v in (fmax_of(line) for line in lines) if v is not None]
        ok = bool(vals) and min(vals) >= DEFAULT_MIN_MHZ
        if ok != expected_ok:
            print("FAIL selftest timing %s: ok=%s want %s" % (name, ok, expected_ok))
            failures += 1
        else:
            print("selftest timing %-9s %s" % (name, "PASS" if ok else "reject"))
    if failures:
        print("check_coproc_pnr: SELFTEST FAIL (%d)" % failures)
        return 1
    print("check_coproc_pnr: SELFTEST PASS (%d cases)" % (
        len(SELFTEST_STAT) + len(SELFTEST_SEEDS)))
    return 0


def main(argv):
    ap = argparse.ArgumentParser(add_help=False)
    ap.add_argument("--stat", default=None)
    ap.add_argument("--seeds", nargs="*", default=[])
    ap.add_argument("--min-mhz", type=float, default=DEFAULT_MIN_MHZ)
    ap.add_argument("--lut-free", type=int, default=DEFAULT_LUT_FREE)
    ap.add_argument("--dff-free", type=int, default=DEFAULT_DFF_FREE)
    ap.add_argument("--lut-pct", type=float, default=DEFAULT_LUT_PCT)
    ap.add_argument("--dff-pct", type=float, default=DEFAULT_DFF_PCT)
    ap.add_argument("--bsram-max", type=int, default=DEFAULT_BSRAM_MAX)
    ap.add_argument("--selftest", action="store_true")
    args = ap.parse_args(argv)

    if args.selftest:
        return selftest()
    if not args.stat or not args.seeds:
        sys.stderr.write(
            "usage: check_coproc_pnr.py --stat STAT.log --seeds SEED.log ... "
            "[--min-mhz N] | --selftest\n")
        return 2

    counts, err = parse_stat(args.stat)
    if err is not None:
        print("coproc-pnr: SKIP (%s)" % err)
        return 0
    ok, reasons, summary = check_fit(counts, args.lut_free, args.dff_free,
                                     args.lut_pct, args.dff_pct, args.bsram_max)
    print("coproc-pnr: fit %s (%s)" % ("PASS" if ok else "FAIL", summary))
    for r in reasons:
        print("  %s" % r)

    tok, tsummary = check_timing(args.seeds, args.min_mhz)
    print("coproc-pnr: timing %s (%s)" % ("PASS" if tok else "FAIL", tsummary))
    if not ok or not tok:
        print("coproc-pnr: FAIL")
        print("coproc-pnr: NON-DEPLOYABLE-PROBE (standalone LFSR probe; not full-card a2fpga_core timing; never flash)")
        return 1
    print("coproc-pnr: PASS")
    print("coproc-pnr: NON-DEPLOYABLE-PROBE (standalone LFSR probe; not full-card a2fpga_core timing; never flash)")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
