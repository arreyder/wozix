#!/usr/bin/env python3
"""check_par_fmax.py — nextpnr seed-sweep timing margin gate (A2-1891).

Reads one or more nextpnr-himbaechel logs (one per seed) and fails when
the minimum achieved Fmax drops below the required margin over the
54 MHz `clk_logic` constraint (default: 2x = 108 MHz).

Usage:
  check_par_fmax.py --min-mhz 108 <seed1.log> <seed2.log> ...
  check_par_fmax.py --selftest

Exit: 0 pass, 1 margin fail, 2 usage/parse error.

NON-DEPLOYABLE-PROBE: the logs come from the standalone LFSR probe top
(rtl/tap_pnr_top.v), not from the integrated a2fpga_core card design.
The result is an open-source-fit estimate, never a card bitstream.
"""

import re
import statistics
import sys

FMAX_RE = re.compile(r"Max frequency for clock '[^']+': ([0-9.]+) MHz")


def fmax_of(text):
    vals = FMAX_RE.findall(text)
    return float(vals[-1]) if vals else None


def evaluate(values, min_mhz):
    if not values:
        return False, "no Fmax values parsed"
    lo = min(values)
    ok = lo >= min_mhz
    return ok, "min=%.2f median=%.2f max=%.2f (need >= %.1f MHz)" % (
        lo, statistics.median(values), max(values), min_mhz)


SELFTEST_LOGS = [
    ("ok", ["Max frequency for clock 'u_tap.clk': 139.16 MHz (PASS at 54.00 MHz)",
            "Max frequency for clock 'u_tap.clk': 157.80 MHz (PASS at 54.00 MHz)"], True),
    ("below-margin", ["Max frequency for clock 'u_tap.clk': 101.50 MHz (FAIL at 54.00 MHz)"],
     False),
    ("no-value", ["Info: no timing here"], False),
]


def selftest():
    failures = 0
    for name, lines, expected_ok in SELFTEST_LOGS:
        vals = [v for v in (fmax_of(line) for line in lines) if v is not None]
        ok, summary = evaluate(vals, 108.0)
        if ok != expected_ok:
            print("FAIL selftest %s: ok=%s want %s (%s)" % (name, ok, expected_ok, summary))
            failures += 1
        else:
            print("selftest %-14s %s" % (name, "PASS" if ok else "reject"))
    if failures:
        print("check_par_fmax: SELFTEST FAIL (%d)" % failures)
        return 1
    print("check_par_fmax: SELFTEST PASS (%d cases)" % len(SELFTEST_LOGS))
    return 0


def main(argv):
    if len(argv) == 2 and argv[1] == "--selftest":
        return selftest()
    min_mhz = 108.0
    logs = []
    i = 1
    while i < len(argv):
        if argv[i] == "--min-mhz" and i + 1 < len(argv):
            min_mhz = float(argv[i + 1])
            i += 2
        else:
            logs.append(argv[i])
            i += 1
    if not logs:
        sys.stderr.write("usage: check_par_fmax.py [--min-mhz N] <logs...> | --selftest\n")
        return 2
    values = []
    for path in logs:
        try:
            with open(path, "r", errors="replace") as f:
                v = fmax_of(f.read())
        except OSError as e:
            sys.stderr.write("check_par_fmax: cannot read %s: %s\n" % (path, e))
            return 2
        if v is None:
            sys.stderr.write("check_par_fmax: no Fmax in %s\n" % path)
            return 2
        values.append(v)
    ok, summary = evaluate(values, min_mhz)
    if ok:
        print("par-gate: PASS (%d seeds: %s)" % (len(values), summary))
        print("par-gate: NON-DEPLOYABLE-PROBE (standalone LFSR probe; not full-card a2fpga_core timing; never flash)")
        return 0
    print("par-gate: FAIL (%d seeds: %s)" % (len(values), summary))
    print("par-gate: NON-DEPLOYABLE-PROBE (standalone LFSR probe; not full-card a2fpga_core timing; never flash)")
    return 1


if __name__ == "__main__":
    sys.exit(main(sys.argv))
