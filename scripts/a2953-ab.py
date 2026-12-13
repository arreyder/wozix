#!/usr/bin/env python3
"""a2953-ab.py -- the matched A/B delta table for two a2prof runs (A2-953).

Reads two windows/ranked.json files written by scripts/a2947-analyze.py (one
per card: the A2-947 baseline and the A2-953 candidate), lines their shared
windows up by index and reports, per window:

  cycles, instructions, interrupts, IRQ-masked cycles and the longest masked
  run; the slot-7 SmartPort entry's cycles and call count; the Bank-59 VFS
  bank's cycles; and the tool's own bank cycles.

The verdict is deliberately narrow and mechanical, so it cannot be talked
into a PASS: every shared window must be present and closed in BOTH runs,
and the candidate's total across those windows must not be worse than the
baseline by more than --tol (default 2%).  The hot-path deltas are reported
either way; they are evidence for the reader, not a hidden second gate.

usage: a2953-ab.py BASELINE.json CANDIDATE.json [--tol 0.02] [--json OUT]
       [--quiet]
exit:  0 = PASS, 1 = FAIL, 2 = usage or an unreadable report
"""
import argparse
import json
import sys

SMARTPORT_PREFIX = "c8.slot7:"
VFS_ROLE = "vfs-b59"


def load(path):
    with open(path) as fh:
        return json.load(fh)


def by_index(doc):
    return {w["kernel"]: w for w in doc.get("windows") or []}


def vfs_bank(w):
    for bank, val in (w.get("roles") or {}).items():
        role = val[0] if isinstance(val, (list, tuple)) else val
        if role == VFS_ROLE:
            return bank
    return None


def smartport(w):
    """(cycles, calls) for the slot-7 SmartPort driver's own entries."""
    cyc = calls = 0
    for f in w.get("top_flat") or []:
        if str(f.get("name", "")).startswith(SMARTPORT_PREFIX):
            cyc += f.get("flat_cycles") or 0
            calls += f.get("calls") or 0
    return cyc, calls


def tool_bank(w):
    """(bank, cycles) for the window's tool, as the analyzer bound it."""
    b = w.get("bank")
    if not b:
        return None, 0
    return b, (w.get("by_context") or {}).get(b, 0)


def delta(a, b):
    if not a:
        return None
    return 100.0 * (b - a) / a


def pct(v):
    return "-" if v is None else "%+.2f%%" % v


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("baseline")
    ap.add_argument("candidate")
    ap.add_argument("--tol", type=float, default=0.02,
                    help="how much slower the candidate may be and still pass")
    ap.add_argument("--json", default="", help="write the delta table as JSON")
    ap.add_argument("--quiet", action="store_true")
    a = ap.parse_args()

    try:
        A = load(a.baseline)
        B = load(a.candidate)
    except (OSError, ValueError) as e:
        print("a2953-ab: %s" % e, file=sys.stderr)
        return 2

    wa, wb = by_index(A), by_index(B)
    shared = sorted(set(wa) & set(wb))
    rows = []
    reasons = []
    if not shared:
        print("a2953-ab: the two reports share no windows", file=sys.stderr)
        return 2
    # a matched A/B needs every baseline window in the candidate: the
    # analyzer slices whatever the trace holds, so a missing window means the
    # guest never reached that mark -- a mismatch, not a speedup
    for k in sorted(set(wa) - set(wb)):
        reasons.append("window %d (%s) is in the baseline but not the candidate"
                       % (k, wa[k].get("name")))
    for k in shared:
        x, y = wa[k], wb[k]
        sa, ca = smartport(x)
        sb, cb = smartport(y)
        va, vc = vfs_bank(x), vfs_bank(y)
        ta, tcy = tool_bank(x)
        tb, tcy2 = tool_bank(y)
        rows.append({
            "kernel": k, "name": y.get("name") or x.get("name"),
            "cycles_a": x.get("cycles"), "cycles_b": y.get("cycles"),
            "cycles_pct": delta(x.get("cycles"), y.get("cycles")),
            "span_a": x.get("span_cycles"), "span_b": y.get("span_cycles"),
            "insns_a": x.get("instructions"), "insns_b": y.get("instructions"),
            "irq_a": x.get("interrupts"), "irq_b": y.get("interrupts"),
            "irqmask_a": x.get("interrupt_masked_cycles"),
            "irqmask_b": y.get("interrupt_masked_cycles"),
            "irqmask_max_a": x.get("max_interrupt_masked_run_cycles"),
            "irqmask_max_b": y.get("max_interrupt_masked_run_cycles"),
            "smartport_a": sa, "smartport_b": sb,
            "smartport_pct": delta(sa, sb),
            "smartport_calls_a": ca, "smartport_calls_b": cb,
            "vfs_a": (x.get("by_context") or {}).get(va, 0) if va else 0,
            "vfs_b": (y.get("by_context") or {}).get(vc, 0) if vc else 0,
            "vfs_bank_a": va, "vfs_bank_b": vc,
            "tool_a": ta, "tool_b": tb, "tool_cycles_a": tcy, "tool_cycles_b": tcy2,
            "closed_a": bool(x.get("closed")), "closed_b": bool(y.get("closed")),
        })
        if not (x.get("closed") and y.get("closed")):
            reasons.append("window %d is not closed in both runs" % k)
        if x.get("cycles") and y.get("cycles") and not (0.5 < y["cycles"] / x["cycles"] < 2.0):
            reasons.append("window %d differs by more than 2x -- not a matched A/B" % k)
    for r in rows:
        r["vfs_pct"] = delta(r["vfs_a"], r["vfs_b"])

    tot_a = sum(r["cycles_a"] or 0 for r in rows)
    tot_b = sum(r["cycles_b"] or 0 for r in rows)
    tot_pct = delta(tot_a, tot_b)
    if tot_a and tot_b > tot_a * (1.0 + a.tol):
        reasons.append("total %s -> %s (%s) is worse than the %.1f%% tolerance"
                       % (tot_a, tot_b, pct(tot_pct), a.tol * 100))

    extra = sorted(set(wb) - set(wa))
    out = {"baseline": a.baseline, "candidate": a.candidate, "tol": a.tol,
           "shared_windows": shared, "extra_windows": extra, "rows": rows,
           "total_a": tot_a, "total_b": tot_b, "total_pct": tot_pct,
           "verdict": "FAIL" if reasons else "PASS", "reasons": reasons}
    if a.json:
        with open(a.json, "w") as fh:
            json.dump(out, fh, indent=1)

    if not a.quiet:
        print("a2953-ab: baseline %s" % A.get("variant") or "")
        print("| w | window | cycles A | cycles B | delta | SmartPort A/B (calls) | Bank-59 A/B | IRQ-masked A/B | max run A/B |")
        print("|---|---|---|---|---|---|---|---|---|")
        for r in rows:
            print("| %d | %s | %s | %s | %s | %s / %s (%s/%s) | %s / %s | %s / %s | %s / %s |"
                  % (r["kernel"], r["name"], r["cycles_a"], r["cycles_b"],
                     pct(r["cycles_pct"]), r["smartport_a"], r["smartport_b"],
                     r["smartport_calls_a"], r["smartport_calls_b"],
                     r["vfs_a"], r["vfs_b"], r["irqmask_a"], r["irqmask_b"],
                     r["irqmask_max_a"], r["irqmask_max_b"]))
        print("")
        print("total %s -> %s (%s) over %d shared windows"
              % (tot_a, tot_b, pct(tot_pct), len(rows)))
        if extra:
            print("  note: the candidate has %d extra window(s) %s (not compared)"
                  % (len(extra), extra))
        for r in reasons:
            print("  reason: %s" % r)
        print("a2953-ab: %s" % out["verdict"])
    return 0 if out["verdict"] == "PASS" else 1


if __name__ == "__main__":
    sys.exit(main())
