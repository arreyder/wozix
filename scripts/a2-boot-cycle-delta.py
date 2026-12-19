#!/usr/bin/env python3
"""a2-boot-cycle-delta.py -- retune serial `--ssc-in` boot anchors (CB-02).

When a boot-time change (a new service, an rc.conf addition, more boot
chatter) lengthens or shortens the path to the shell prompt (`msh$` on older
cards, `a2e0$` with A2-1814's /etc/profile), the
cycle-absolute `--ssc-in '+<N>'` anchors in
scripts/check-direct-workstation.py miss their windows.  The retune
recipe (A2-1361/A2-1402):

  1. run the sim to the prompt on baseline and candidate trees:
       sim.c --until 'a2e0$'  (log carries a final `STATE cycles=<N>`)
  2. python3 scripts/a2-boot-cycle-delta.py BASELINE.log CANDIDATE.log
  3. add the reported delta to the FIRST `--ssc-in '+<N>'` anchor (later
     relative anchors keep their spacing).

Exit 0 = delta computed; 2 = a log is missing/unreadable or has no
usable `STATE cycles=` line (named in the message).  The LAST STATE
line in a log is the final state at the --until stop.

usage: a2-boot-cycle-delta.py [--first-anchor CYCLES] BASELINE CANDIDATE
       a2-boot-cycle-delta.py --self-test
"""
import argparse
import json
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

STATE_CYCLES_RE = re.compile(r"\bSTATE\b.*?\bcycles=(\S+)")
INT_RE = re.compile(r"^\d+$")


class BootCycleError(ValueError):
    pass


def last_state_cycles(path):
    """Final `STATE cycles=<N>` value in a sim log; BootCycleError with a
    clear message when the file is unreadable, has no STATE line, or the
    cycles token is malformed."""
    try:
        lines = Path(path).read_text(encoding="utf-8", errors="replace").splitlines()
    except OSError as e:
        raise BootCycleError(f"cannot read log {path}: {e.strerror or e}")
    found = None
    for lineno, line in enumerate(lines, 1):
        m = STATE_CYCLES_RE.search(line)
        if not m:
            continue
        if not INT_RE.match(m.group(1)):
            raise BootCycleError(
                f"{path}:{lineno}: malformed STATE cycles value "
                f"{m.group(1)!r} (want a non-negative integer)")
        found = int(m.group(1))
    if found is None:
        raise BootCycleError(
            f"{path}: no STATE cycles= line found "
            "(was this log produced with --until 'a2e0$'/'msh$'?)")
    return found


def delta_between(baseline_path, candidate_path):
    base = last_state_cycles(baseline_path)
    cand = last_state_cycles(candidate_path)
    return base, cand, cand - base


def format_report(baseline_path, candidate_path, first_anchor=None):
    base, cand, delta = delta_between(baseline_path, candidate_path)
    sign = "+" if delta >= 0 else "-"
    lines = [
        f"baseline:  {base} cycles ({baseline_path})",
        f"candidate: {cand} cycles ({candidate_path})",
        f"delta:     {sign}{abs(delta)} cycles (candidate - baseline)",
    ]
    if first_anchor is not None:
        lines.append(
            f"first --ssc-in anchor: +{first_anchor} -> +{first_anchor + delta}"
            " (apply this shift in check-direct-workstation.py)")
    else:
        lines.append(
            "suggested --ssc-in first-anchor shift: "
            f"{sign}{abs(delta)} (add to the first '+<N>' anchor; "
            "pass --first-anchor N to print the shifted value)")
    return "\n".join(lines) + "\n", delta


def self_test():
    ok = True

    def check(label, cond, detail=""):
        nonlocal ok
        print("  self-test %s: %s %s" % (label, "PASS" if cond else "FAIL", detail))
        ok = ok and cond

    with tempfile.TemporaryDirectory(prefix="a2-bootdelta-test-") as td:
        td = Path(td)
        (td / "base.log").write_text(
            "boot chatter\nSTATE pc=0800 cycles=999999\n"
            "STATE pc=0900 cycles=1000000 A=00\nmsh$ \n")
        (td / "cand.log").write_text("STATE cycles=1000250\n")
        base, cand, delta = delta_between(td / "base.log", td / "cand.log")
        check("last STATE line wins, delta=+250",
              (base, cand, delta) == (1000000, 1000250, 250))
        report, _ = format_report(td / "base.log", td / "cand.log",
                                  first_anchor=86200000)
        check("first-anchor shift printed",
              "+86200000 -> +86200250" in report)
        # CLI end-to-end + JSON shape.
        r = subprocess.run([sys.executable, os.path.abspath(__file__),
                            str(td / "base.log"), str(td / "cand.log"),
                            "--first-anchor", "86200000", "--json"],
                           capture_output=True, text=True)
        payload = json.loads(r.stdout) if r.returncode == 0 else {}
        check("CLI --json delta",
              r.returncode == 0 and payload.get("delta") == 250
              and payload.get("suggested_first_anchor") == 86200250,
              r.stderr.strip()[:80])
        # Missing STATE line: non-zero, named file.
        (td / "nostate.log").write_text("no state here\n")
        try:
            last_state_cycles(td / "nostate.log")
            check("missing STATE refused", False)
        except BootCycleError as e:
            check("missing STATE refused", "no STATE cycles=" in str(e)
                  and "nostate.log" in str(e))
        # Malformed cycles token: non-zero, line named.
        (td / "bad.log").write_text("STATE cycles=abc\n")
        try:
            last_state_cycles(td / "bad.log")
            check("malformed cycles refused", False)
        except BootCycleError as e:
            check("malformed cycles refused", "malformed" in str(e)
                  and "bad.log:1" in str(e))
        # CLI exits non-zero on the malformed log.
        r = subprocess.run([sys.executable, os.path.abspath(__file__),
                            str(td / "base.log"), str(td / "bad.log")],
                           capture_output=True, text=True)
        check("CLI exits 2 on malformed log", r.returncode == 2
              and "malformed" in r.stderr)
    print("a2-boot-cycle-delta: SELF-TEST %s" % ("PASS" if ok else "FAIL"))
    return 0 if ok else 1


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("baseline", nargs="?", type=Path)
    ap.add_argument("candidate", nargs="?", type=Path)
    ap.add_argument("--first-anchor", type=int, default=None,
                    help="current first --ssc-in '+<N>' anchor value; "
                         "prints the shifted anchor")
    ap.add_argument("--json", action="store_true", help="emit JSON only")
    ap.add_argument("--self-test", action="store_true",
                    help="run the synthetic log controls and exit")
    args = ap.parse_args(argv)
    if args.self_test:
        return self_test()
    if not args.baseline or not args.candidate:
        ap.error("BASELINE and CANDIDATE sim logs are required (or --self-test)")
    try:
        report, delta = format_report(args.baseline, args.candidate,
                                      args.first_anchor)
    except BootCycleError as e:
        print(f"a2-boot-cycle-delta: {e}", file=sys.stderr)
        return 2
    if args.json:
        base, cand, _ = delta_between(args.baseline, args.candidate)
        payload = {"baseline_cycles": base, "candidate_cycles": cand,
                   "delta": delta,
                   "suggested_first_anchor": (
                       args.first_anchor + delta if args.first_anchor is not None
                       else None)}
        sys.stdout.write(json.dumps(payload, sort_keys=True) + "\n")
    else:
        sys.stdout.write(report)
    return 0


if __name__ == "__main__":
    sys.exit(main())
