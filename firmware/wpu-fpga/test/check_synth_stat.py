#!/usr/bin/env python3
"""check_synth_stat.py — Yosys `synth_gowin -family gw2a` fit gate (A2-1886).

Parses a `stat` log for the a2fpga_tap_mmio synthesis and fails when the
tap no longer fits the documented budget:

  * BSRAM (DPX9B) must be present and <= 4 blocks (the default
    RING_AW=10 ring is 4 of the 6 free GW2AR-18 blocks);
  * LUT1..LUT4 total must be <= 2000 (the measured default is 837 with
    ALU / 1396 without; 12,176 LUT4 are free);
  * DFF/DFFC/DFFCE/DFFR/DFFRE/DFFS total must be <= 1200 (the v0.1
    tap register estimate; the measured default is 446).

Usage:
  check_synth_stat.py <stat.log> [--bsram-max N] [--lut-max N] [--dff-max N]
  check_synth_stat.py --selftest        # parser/verdict selftest, no yosys

The optional bounds let a separate top (e.g. the A2-3799 flight recorder)
use an explicitly justified budget; defaults remain the #18 tap budget.

The gate is deliberately conservative: it proves the design did not
regress past the measured baseline, not that it meets timing (that is
the nextpnr step).
"""

import re
import sys

BSRAM_MAX = 4
LUT_MAX = 2000
DFF_MAX = 1200

CELL_RE = re.compile(r"^\s+([A-Z0-9_]+)\s+(\d+)\s*$")


def parse_stat(text):
    """Return (counts, error). counts maps cell name -> int."""
    counts = {}
    in_stat = False
    for line in text.splitlines():
        if "Printing statistics" in line:
            in_stat = True
            continue
        if not in_stat:
            continue
        m = CELL_RE.match(line)
        if m:
            counts[m.group(1)] = int(m.group(2))
    if not counts:
        return None, "no cell counts found in stat output"
    return counts, None


def check(counts, bsram_max=BSRAM_MAX, lut_max=LUT_MAX, dff_max=DFF_MAX):
    """Return (ok, failures, summary)."""
    failures = []
    lut = sum(counts.get("LUT%d" % n, 0) for n in (1, 2, 3, 4))
    dff = sum(v for k, v in counts.items() if k.startswith("DFF"))
    bsram = counts.get("DPX9B", 0)
    if bsram == 0:
        failures.append("BSRAM not inferred (DPX9B missing)")
    elif bsram > bsram_max:
        failures.append("BSRAM %d > %d" % (bsram, bsram_max))
    if lut > lut_max:
        failures.append("LUT total %d > %d" % (lut, lut_max))
    if dff > dff_max:
        failures.append("DFF total %d > %d" % (dff, dff_max))
    summary = "bsram=%d/%d lut=%d/%d dff=%d/%d" % (
        bsram, bsram_max, lut, lut_max, dff, dff_max)
    return (not failures), failures, summary


SELFTEST_CASES = [
    # (name, stat text, expected_ok)
    ("measured-baseline", """
   5. Printing statistics.

   Number of cells:                455
     ALU                           250
     DFF                           134
     DFFC                           15
     DFFCE                         145
     DFFR                            1
     DFFRE                         151
     DPX9B                           4
     LUT1                          367
     LUT2                           95
     LUT3                          154
     LUT4                          221
""", True),
    ("ring11-bsram-fail", """
   5. Printing statistics.
     DPX9B                           8
     LUT4                          225
     DFF                           135
""", False),
    ("lut-over-budget", """
   5. Printing statistics.
     DPX9B                           4
     LUT4                         2500
     DFF                           200
""", False),
    ("dff-over-budget", """
   5. Printing statistics.
     DPX9B                           4
     LUT4                          800
     DFF                          1300
""", False),
    ("no-bsram-inference", """
   5. Printing statistics.
     LUT4                         62000
     DFFE                         62464
""", False),
]


def selftest():
    failures = 0
    for name, text, expected_ok in SELFTEST_CASES:
        counts, err = parse_stat(text)
        if err is not None:
            print("FAIL selftest %s: %s" % (name, err))
            failures += 1
            continue
        ok, reasons, summary = check(counts)
        if ok != expected_ok:
            print("FAIL selftest %s: ok=%s want %s (%s) %s" % (
                name, ok, expected_ok, summary, "; ".join(reasons)))
            failures += 1
        else:
            print("selftest %-20s %s" % (name, "PASS" if ok else "reject"))
    if failures:
        print("check_synth_stat: SELFTEST FAIL (%d)" % failures)
        return 1
    print("check_synth_stat: SELFTEST PASS (%d cases)" % len(SELFTEST_CASES))
    return 0


def main(argv):
    if len(argv) == 2 and argv[1] == "--selftest":
        return selftest()
    args = argv[1:]
    bsram_max = BSRAM_MAX
    lut_max = LUT_MAX
    dff_max = DFF_MAX
    path = None
    i = 0
    while i < len(args):
        a = args[i]
        if a in ("--bsram-max", "--lut-max", "--dff-max"):
            if i + 1 >= len(args):
                sys.stderr.write("check_synth_stat: %s needs a value\n" % a)
                return 2
            try:
                v = int(args[i + 1])
            except ValueError:
                sys.stderr.write("check_synth_stat: bad %s value\n" % a)
                return 2
            if a == "--bsram-max":
                bsram_max = v
            elif a == "--lut-max":
                lut_max = v
            else:
                dff_max = v
            i += 2
        elif path is None:
            path = a
            i += 1
        else:
            sys.stderr.write("usage: check_synth_stat.py <stat.log> "
                             "[--bsram-max N] [--lut-max N] [--dff-max N] | --selftest\n")
            return 2
    if path is None:
        sys.stderr.write("usage: check_synth_stat.py <stat.log> "
                         "[--bsram-max N] [--lut-max N] [--dff-max N] | --selftest\n")
        return 2
    try:
        with open(path, "r", errors="replace") as f:
            text = f.read()
    except OSError as e:
        sys.stderr.write("check_synth_stat: cannot read %s: %s\n" % (path, e))
        return 2
    counts, err = parse_stat(text)
    if err is not None:
        sys.stderr.write("check_synth_stat: %s\n" % err)
        return 2
    ok, reasons, summary = check(counts, bsram_max, lut_max, dff_max)
    if ok:
        print("synth-gate: PASS (%s)" % summary)
        return 0
    print("synth-gate: FAIL (%s): %s" % (summary, "; ".join(reasons)))
    return 1


if __name__ == "__main__":
    sys.exit(main(sys.argv))
