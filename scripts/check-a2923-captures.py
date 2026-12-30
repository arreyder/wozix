#!/usr/bin/env python3
"""A2-923 evidence checker: msh's line editor, history, the VT100/xterm
Home/End/Delete encodings and the LC div/mod, from the retained MAME captures.

usage: check-a2923-captures.py --out RUN_DIR [--expected expected.json]

The captures are snaps/NNNNN.txt, one decoded screen each (a2screen).  A
capture is a WINDOW, not a log: every event is matched in order, in a
capture at or after the previous event's capture, and the typed echo of a
marker must not answer for its output (rows are matched whole).

Event kinds
  row      some row equals the value exactly
  prefix   some row starts with the value
  contains some row contains the value
  display  some row equals "msh$ " + the value: the shell's own echo of the
           line it is editing (the cursor cell may decode as '?')

Checks
  1. the boot reaches msh: "[ OK ] Starting /bin/msh" then "msh$"
  2. no "WARNING: / was not unmounted cleanly" anywhere
  3. the ordered event list below (each case's edited line is on the glass
     before the line runs, and each step's output is a unique marker)
  4. no raw escape garbage on any prompt row: the sequences that were typed
     (or the CSI the kernel folds the arrows into) never appear as text
"""
import argparse
import json
import os
import re
import sys

GARBAGE = ["[A", "[B", "[C", "[D", "[H", "[F", "[1~", "[2~", "[3~", "[4~",
           "[5~", "[15~", "OP", "OF", "OH"]
DIRTY = "WARNING: / was not unmounted cleanly"

# (kind, value, what) in order.  The display rows are the edited line the
# shell echoes; the row events are the step's output.
EVENTS = [
    ("row", "[ OK ] Starting /bin/msh", "boot reaches msh"),
    ("regex", r"^(?:msh|a2e0)\$", "live prompt"),
    ("display", "echo 'CDX92Y3'", "C1 the recalled line after Up/Left/Right/X/Y"),
    ("row", "CDX92Y3", "C1 the edited line runs"),
    ("display", "echo 'CDX2Y'", "C2 after $0B up, DELETE and OPTION+H"),
    ("row", "CDX2Y", "C2 the edited line runs"),
    ("display", "echo 'CT923'Y", "C3 after ^A and ^E"),
    ("row", "CT923Y", "C3 the edited line runs"),
    ("display", "", "C4 ^U left an empty line"),
    ("row", "AFTERU", "C4 the next line runs"),
    ("display", "echo 'HM923'Z", "C5 after Home ESC[H and End ESC[F"),
    ("row", "HM923Z", "C5 the edited line runs"),
    ("display", "echo 'SS923'W", "C6 after Home ESC[1~ and End ESC[4~"),
    ("row", "SS923W", "C6 the edited line runs"),
    ("display", "echo 'SSO923'W", "C7 after Home ESC O H and End ESC O F"),
    ("row", "SSO923W", "C7 the edited line runs"),
    ("display", "echo 'DL923'", "C8 after forward Delete ESC[3~"),
    ("row", "DL923", "C8 the edited line runs"),
    ("display", "echo 'SW923'", "C9 the unknown CSI/SS3 left the line alone"),
    ("row", "SW923", "C9 the line runs"),
    ("row", "3 1 -3 -1", "C10 div/mod, both signs"),
    ("row", "123 45", "C10 div/mod, 16-bit operands"),
    ("row", "32767 -32768 15", "C10 div/mod at the 16-bit edges"),
    ("row", "RC=0", "C10 $? is 0 after them"),
    ("row", " PID S BANK PPID COMMAND", "C11 ps header"),
    ("contains", "msh", "C11 ps lists the shell"),
    ("prefix", "ProcBanks:", "C11 free"),
    ("row", "Filesystem 1K-blocks Used Available Use% Mounted-on", "C11 df header"),
    ("regex", r"^/ +16384 ", "C11 df row for / (16 MiB card)"),
    ("row", None, "C11 lsx /bin | wc -l equals the card's /bin count"),
    ("row", "System halted -- it is safe to reset.", "C12 clean halt"),
]


def load_captures(out):
    snaps = os.path.join(out, "snaps")
    names = sorted(n for n in os.listdir(snaps) if n.endswith(".txt"))
    caps = []
    for n in names:
        with open(os.path.join(snaps, n), "r", errors="replace") as fh:
            caps.append((n, fh.read().splitlines()))
    return caps


def row_matches(kind, rows, value):
    if kind == "row":
        return any(r == value for r in rows)
    if kind == "prefix":
        return any(r.startswith(value) for r in rows)
    if kind == "contains":
        return any(value in r for r in rows)
    if kind == "regex":
        return any(re.search(value, r) for r in rows)
    if kind == "display":
        # A2-1814: the prompt is msh$ on older cards, a2e0$ with /etc/profile
        for p in ("msh$ ", "a2e0$ "):
            want = p + value
            # a2screen trims trailing spaces: an empty edit line is just the prompt
            variants = [want] if want == want.rstrip() else [want, want.rstrip()]
            for r in rows:
                for w in variants:
                    if r == w:
                        return True
                    if "?" in r:
                        if r.replace("?", "", 1) == w:
                            return True
                        if len(r) == len(w) and sum(a != b for a, b in zip(r, w)) == 1:
                            return True
        return False
    raise AssertionError("unknown event kind " + kind)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", required=True)
    ap.add_argument("--expected", default=None)
    args = ap.parse_args()

    expected = {}
    if args.expected and os.path.exists(args.expected):
        with open(args.expected) as fh:
            expected = json.load(fh)

    caps = load_captures(args.out)
    fails = []
    print("check-a2923: %d captures" % len(caps))
    if not caps:
        print("BAD  no captures")
        return 1

    # 2. the boot must not report an unclean volume
    bad = [n for n, rows in caps if any(DIRTY in r for r in rows)]
    if bad:
        print("BAD  dirty-volume warning in %s" % bad[:3])
        fails.append("dirty-volume warning")
    else:
        print("ok   no dirty-volume warning")

    # 4. raw escape garbage never reaches the glass as text
    bad = []
    for n, rows in caps:
        for r in rows:
            if r.startswith(("msh$", "a2e0$")):
                for tok in GARBAGE:
                    if tok in r:
                        bad.append((n, tok, r[:60]))
    if bad:
        print("BAD  escape garbage on the glass: %s" % bad[:3])
        fails.append("escape garbage")
    else:
        print("ok   no raw escape garbage on any prompt row")

    # 3. the ordered events
    ci = 0
    for kind, value, what in EVENTS:
        if kind == "row" and value is None:
            value = str(expected.get("bin_count", -1))
            what += " (%s)" % value
        found = None
        for i in range(ci, len(caps)):
            if row_matches(kind, caps[i][1], value):
                found = i
                break
        if found is None:
            print("BAD  %-46s (no capture at or after #%d)" % (what, ci + 1))
            fails.append(what)
        else:
            print("ok   %-46s capture %s" % (what, caps[found][0]))
            ci = found

    print("check-a2923: %d checks failed" % len(fails))
    if fails:
        for f in fails:
            print("  FAILED: %s" % f)
        return 1
    print("check-a2923: PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
