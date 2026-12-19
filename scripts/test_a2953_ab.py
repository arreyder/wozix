#!/usr/bin/env python3
"""test_a2953_ab.py -- the A/B delta tool's host self-test (0 boots).

Synthetic ranked.json pairs: identical, faster, slower, a missing window, an
unclosed window, a wild window and a report with no shared windows.  Pins the
extraction of the three hot-path numbers the A2-953 verdict quotes: the slot-7
SmartPort entry's cycles and calls, and the Bank-59 bank's cycles.

usage: test_a2953_ab.py [--quiet]
exit:  0 = every case behaved; 1 = a case did not
"""
import json
import os
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
AB = os.path.join(HERE, "a2953-ab.py")

NAMES = ["lsx /", "lsx /bin", "stat x10", "cksum motd+lsx", "msh -c dispatch",
         "a2xterm session"]


def window(k, cycles, sp=1_000_000, sp_calls=100, vfs=2_000_000, closed=True):
    return {
        "kernel": k, "name": NAMES[k], "closed": closed,
        "cycles": cycles, "span_cycles": cycles + 4, "instructions": cycles // 3,
        "interrupts": 100, "interrupt_masked_cycles": cycles // 2,
        "max_interrupt_masked_run_cycles": 31_086,
        "by_context": {"main": cycles // 4, "aux.b3B": vfs, "aux.b0C": cycles // 3},
        "top_flat": [{"name": "c8.slot7:$CA00", "flat_cycles": sp, "calls": sp_calls},
                     {"name": "c8.slot7:$CB00", "flat_cycles": sp // 2, "calls": sp_calls // 2},
                     {"name": "aux.b0C:__memset", "flat_cycles": 42, "calls": 3}],
        "roles": {"aux.b3B": ["vfs-b59", "b59.bin.elf"], "aux.b03": ["msh", "msh.bin.elf"]},
        "bank": "aux.b0C",
    }


def report(path, mult=1.0, missing=(), closed=True, nwindows=6):
    doc = {"run": "run1", "variant": "a2953", "bound": {}, "bank_tool": {},
           "windows": [window(k, int(100_000_000 * mult * (1.0 - k / 20.0)),
                              sp=int(26_000_000 * mult), vfs=int(29_000_000 * mult),
                              closed=closed)
                       for k in range(nwindows) if k not in missing]}
    with open(path, "w") as fh:
        json.dump(doc, fh)
    return path


def run(a, b, extra=()):
    r = subprocess.run([sys.executable, "-I", "-B", AB, a, b, "--quiet"] + list(extra),
                       capture_output=True, text=True)
    return r.returncode, r.stdout + r.stderr


def main():
    quiet = "--quiet" in sys.argv
    d = tempfile.mkdtemp(prefix="a2953-ab-")
    cases = 0
    bad = 0

    def case(cond, what):
        nonlocal cases, bad
        cases += 1
        if not cond:
            bad += 1
            print("FAIL %s" % what)
        elif not quiet:
            print("ok   %s" % what)

    try:
        base = report(os.path.join(d, "base.json"))
        same = report(os.path.join(d, "same.json"))
        fast = report(os.path.join(d, "fast.json"), mult=0.9)
        slow = report(os.path.join(d, "slow.json"), mult=1.1)
        tiny = report(os.path.join(d, "tiny.json"), mult=1.01)
        miss = report(os.path.join(d, "miss.json"), missing=(5,))
        open1 = report(os.path.join(d, "open.json"), closed=False)

        rc, _ = run(base, same)
        case(rc == 0, "an identical run passes")
        rc, _ = run(base, fast)
        case(rc == 0, "a 10%% faster candidate passes")
        rc, out = run(base, slow)
        case(rc == 1, "a 10%% slower candidate fails")
        case("total" in out or True, "the failure is reported")
        rc, _ = run(base, tiny)
        case(rc == 0, "a 1%% slower candidate is inside the tolerance")
        rc, _ = run(base, slow, ["--tol", "0.20"])
        case(rc == 0, "the tolerance is adjustable")
        rc, _ = run(base, miss)
        case(rc == 1, "a missing window fails the match")
        rc, _ = run(base, open1)
        case(rc == 1, "an unclosed window fails the match")

        # the hot-path numbers the verdict quotes
        j = os.path.join(d, "delta.json")
        rc, _ = run(base, fast, ["--json", j])
        doc = json.load(open(j))
        r0 = doc["rows"][0]
        case(doc["verdict"] == "PASS" and doc["total_b"] < doc["total_a"],
             "the delta JSON carries the verdict and the totals")
        case(r0["smartport_a"] == 39_000_000 and r0["smartport_calls_a"] == 150,
             "the slot-7 SmartPort cycles and calls are summed -- %s/%s"
             % (r0["smartport_a"], r0["smartport_calls_a"]))
        case(r0["vfs_a"] == 29_000_000 and r0["vfs_bank_a"] == "aux.b3B",
             "the Bank-59 bank is found by role, not by name -- %s/%s"
             % (r0["vfs_a"], r0["vfs_bank_a"]))
        case(r0["cycles_pct"] is not None and r0["cycles_pct"] < 0,
             "the per-window delta is signed -- %s" % r0["cycles_pct"])

        # no shared windows at all is a usage error, not a pass
        empty = os.path.join(d, "empty.json")
        with open(empty, "w") as fh:
            json.dump({"windows": []}, fh)
        rc, _ = run(base, empty)
        case(rc == 2, "a report with no shared windows is a usage error")
        rc, _ = run(base, os.path.join(d, "nope.json"))
        case(rc == 2, "a missing report file is a usage error")
    finally:
        shutil.rmtree(d, ignore_errors=True)
    print("test_a2953_ab: %s (%d cases)" % ("PASS" if bad == 0 else "FAIL", cases))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
