#!/usr/bin/env python3
"""check-a2947-captures.py -- score one A2-947 a2prof capture (A2-947).

Reads a run directory written by scripts/test-a2947-mame.sh and checks the
guest transcript, the mark sequence in the MAME trace, the a2prof windows,
the host peers and the post-run integrity.  Never boots MAME: it is the
--check-only path, so a check fix costs 0 boots.

usage: check-a2947-captures.py DIR --run run1|run2 [--expect-sha SHA] [--quiet]
exit:  0 = every check passed; 1 = at least one FAIL
"""
import argparse
import json
import os
import re
import sys

MARK_ADDR = 0x037C

# What each run must show on the glass.  Anchored whole lines: a typed echo of
# the command is not the command's output (A2-905).
EXPECT = {
    "run1": {
        "lines": [r"^A2947-ALL-START$", r"^A2947-VFS-DONE$", r"^A2947-XTERM-RC=0$",
                  r"^A2947-ALL-DONE$",
                  r"^System halted -- it is safe to reset\.$"],
        "windows": [0, 1, 2, 3, 4, 5],   # a2prof numbers windows 0-based
        "marks": list(range(1, 13)),
        "mock": True,
    },
}


class Check:
    def __init__(self):
        self.ok = 0
        self.bad = []
        self.notes = []

    def check(self, cond, msg):
        if cond:
            self.ok += 1
            print("  ok   %s" % msg)
        else:
            self.bad.append(msg)
            print("  FAIL %s" % msg)
        return bool(cond)

    def note(self, msg):
        self.notes.append(msg)
        print("  note %s" % msg)


def read(path):
    try:
        with open(path, errors="replace") as fh:
            return fh.read()
    except OSError:
        return ""


def trace_marks(path):
    """The mark values the harness logged, in order."""
    out = []
    rx = re.compile(r"^@W (\d+) ([0-9A-Fa-f]+) ([0-9A-Fa-f]+)$")
    with open(path, errors="replace") as fh:
        for line in fh:
            m = rx.match(line)
            if m and int(m.group(2), 16) == MARK_ADDR:
                v = int(m.group(3), 16)
                if v:
                    out.append(v)
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("dir")
    ap.add_argument("--run", required=True, choices=sorted(EXPECT))
    ap.add_argument("--expect-sha", default="")
    ap.add_argument("--quiet", action="store_true")
    a = ap.parse_args()
    run = os.path.join(a.dir, a.run)
    c = Check()
    exp = EXPECT[a.run]

    print("check-a2947: %s" % run)

    summary = read(os.path.join(run, "summary.txt"))
    c.check(bool(summary), "summary.txt exists")
    m = re.search(r"boots=(\d+)", summary)
    c.check(m and m.group(1) == "1", "exactly one MAME boot -- %s" % (m.group(0) if m else "no boots="))
    if a.expect_sha:
        c.check("card-sha " + a.expect_sha in summary,
                "the run used the pinned card %s" % a.expect_sha[:16])

    transcript = read(os.path.join(run, "transcript.txt"))
    c.check(bool(transcript), "the guest transcript exists")
    for pat in exp["lines"]:
        c.check(re.search(pat, transcript, re.M) is not None, "guest line %s" % pat)

    post = read(os.path.join(run, "postrun.txt"))
    for want in ("fsck.minix rc 0", "a2minix fsck rc 0", "block0 identical",
                 "promoted image identical"):
        c.check(want in post, "post-run: %s" % want)

    trace = os.path.join(run, "trace")
    tbytes = os.path.getsize(trace) if os.path.exists(trace) else 0
    c.check(tbytes > 0, "the MAME trace exists (%d B)" % tbytes)
    if tbytes:
        marks = trace_marks(trace)
        c.check(marks == exp["marks"],
                "the mark sequence in the trace -- %s" % marks)
        c.check(len(marks) == len(exp["marks"]), "no extra mark writes")

    ranked = os.path.join(run, "windows", "ranked.json")
    if os.path.exists(ranked):
        with open(ranked) as fh:
            r = json.load(fh)
        got = [w["kernel"] for w in r["windows"]]
        c.check(got == exp["windows"], "a2prof windows %s -- %s" % (exp["windows"], got))
        for w in r["windows"]:
            c.check(bool(w.get("closed")), "window %d is closed (both marks seen)" % w["kernel"])
            c.check((w.get("cycles") or 0) > 0, "window %d has cycles (%s)" % (w["kernel"], w.get("cycles")))
            c.check(bool(w.get("top_flat")), "window %d has attributed functions" % w["kernel"])
        c.check(bool(r.get("bound")), "a2prof bound tool symbols to banks -- %s" % (r.get("bound") or {}))
    else:
        c.check(False, "windows/ranked.json exists (run a2947-analyze.py)")

    if exp.get("mock"):
        mock = read(os.path.join(run, "mock-x11.json"))
        try:
            mj = json.loads(mock)
        except ValueError:
            mj = {}
        checks = mj.get("checks") or {}
        c.check(bool(checks), "the mock X11 wrote its verdict")
        c.check(checks.get("typed_all") is True, "the mock typed both lines into the session")
        c.check(checks.get("marker_output_seen") is True,
                "the guest's output reached the X11 window")
        c.check(mj.get("ok") is True, "the mock X11's own verdict is PASS")
        c.check((mj.get("image_text8_total") or 0) > 0,
                "a2xterm drew text into the window (%s ImageText8)" % mj.get("image_text8_total"))
        gw = read(os.path.join(run, "netgw.log"))
        c.check("listening on" in gw, "a2netgw was listening")
        tee = read(os.path.join(run, "tee.log"))
        c.check(bool(tee.strip()), "the serial tee logged the wire")

    print("check-a2947: %d ok / %d FAIL / %d notes"
          % (c.ok, len(c.bad), len(c.notes)))
    for b in c.bad:
        print("  - %s" % b)
    return 1 if c.bad else 0


if __name__ == "__main__":
    sys.exit(main())
