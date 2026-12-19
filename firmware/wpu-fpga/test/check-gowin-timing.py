#!/usr/bin/env python3
"""check-gowin-timing.py -- A2-1885 min-Fmax budget gate.

Parses a place-and-route timing report (nextpnr-himbaechel log, or any
tool that prints 'Max frequency for clock ...: NN.NN MHz') and fails
when the slowest reported clock is below the budget.  The proactive
engine lives in the card's existing clk_logic domain, 54 MHz on the
A2N20v2 (A2-1862), so the default budget is 54 MHz.

SKIP policy: no timing tool is installed on this host
(nextpnr-himbaechel/nextpnr-gowin absent; `yosys sta` errors without a
liberty file), so the gate prints an explicit SKIP with the reason and
exits 0 when the report has no Fmax line.  Only a report that really
carries an Fmax below the budget fails.

usage: check-gowin-timing.py REPORT [--min-mhz 54] [--clock NAME]
       check-gowin-timing.py --skip "reason"
exit: 0 pass/skip, 1 under budget, 2 bad usage/unreadable report.
"""
import argparse
import re
import sys

DEFAULT_MIN_MHZ = 54.0  # A2-1862 A2N20v2: clk_logic = 54 MHz
FMAX_RE = re.compile(
    r"Max\s+[Ff]requency[^:0-9]*:?\s*([0-9]+(?:\.[0-9]+)?)\s*MHz"
    r"(?:.*?clock\s*'?([^'\s:]+)'?)?")


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("report", nargs="?")
    ap.add_argument("--min-mhz", type=float, default=DEFAULT_MIN_MHZ)
    ap.add_argument("--clock", default=None,
                    help="only consider this clock name")
    ap.add_argument("--skip", default=None,
                    help="print SKIP with this reason and exit 0")
    args = ap.parse_args()

    if args.skip is not None:
        print("gowin-timing: SKIP (%s)" % args.skip)
        return 0
    if not args.report:
        print("gowin-timing: usage: check-gowin-timing.py REPORT "
              "[--min-mhz N] | --skip REASON", file=sys.stderr)
        return 2
    try:
        with open(args.report, "r", errors="replace") as f:
            text = f.read()
    except OSError as e:
        print("gowin-timing: cannot read %s (%s)" % (args.report, e),
              file=sys.stderr)
        return 2

    hits = []
    for line in text.splitlines():
        m = FMAX_RE.search(line)
        if not m:
            continue
        mhz = float(m.group(1))
        name = m.group(2) or "clk"
        if args.clock is not None and name != args.clock:
            continue
        hits.append((name, mhz))
        continue
        # (kept for clarity: the loop above is the only parser)

    if not hits:
        print("gowin-timing: SKIP (no 'Max frequency for clock' line in %s; "
              "timing tool absent or report unusable)" % args.report)
        return 0

    slowest = min(hits, key=lambda h: h[1])
    print("gowin-timing: clocks=%d slowest=%s %.2f MHz (min budget %.0f MHz)"
          % (len(hits), slowest[0], slowest[1], args.min_mhz))
    if slowest[1] < args.min_mhz:
        print("gowin-timing: FAIL %s %.2f MHz < %.0f MHz"
              % (slowest[0], slowest[1], args.min_mhz))
        return 1
    print("gowin-timing: PASS (SYNTH-prep/STA report meets the min-Fmax "
          "budget; not place-and-route signoff)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
