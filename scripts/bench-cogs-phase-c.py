#!/usr/bin/env python3
"""P1-ISSUE14 Phase C physical-bench proof harness (HOST-only by default).

The physical proof mixes three traffic classes on one Apple //e:

  * A2CoGS HTTPS (slot 6): >=30 cert-verified transactions, plus
    untrusted / expired / wrong-host rejections that must NOT succeed;
  * W5100 TCP (slot 3): ping + HTTP while the CoGS traffic is in flight;
  * the guest shell: command latency while both cards are busy.

The owner (or Agent 6) runs that bench and captures one JSON-line record
per transaction in a tee/log.  This harness owns everything after the
capture: it parses the log, classifies each cert verdict, computes
p50/p95 per class and overall, and renders a machine-readable JSON summary
plus a Markdown table.  It never touches /dev/ttyUSB0, Docker or MAME.

  scripts/bench-cogs-phase-c.py --self-test
      Offline unit checks (parser, classifier, percentiles, renderer,
      verdict, mock determinism).  0 I/O beyond a temp dir.

  scripts/bench-cogs-phase-c.py --mock [--out DIR] [--seed N]
      Generate the same >=30-record workload deterministically and run it
      through the full pipeline.  No network, no card, no device.

  scripts/bench-cogs-phase-c.py --input LOG [--out DIR]
      Score a captured physical run.  Exit 0 only when every record
      matches its expected verdict and the latency budgets hold.

Record (one JSON object per line; unknown keys are ignored):
  {"kind": "https_valid|https_bad_cert|https_expired|https_wrong_host|
           w5100_ping|w5100_http|shell",
   "status": "ok|error", "cert": "verified|rejected|absent",
   "reason": "<rejection reason>", "http": 200, "bytes": 1234,
   "ms": 412.5, "peer": "cogs|w5100|shell", "detail": "..."}
"""
import argparse
import json
import os
import random
import sys

KINDS = ("https_valid", "https_bad_cert", "https_expired", "https_wrong_host",
         "w5100_ping", "w5100_http", "shell")
# Expected outcome per kind: (status, cert, allowed reasons or None).
EXPECT = {
    "https_valid":      ("ok", "verified", None),
    "https_bad_cert":   ("error", "rejected", ("untrusted", "self-signed")),
    "https_expired":    ("error", "rejected", ("expired",)),
    "https_wrong_host": ("error", "rejected", ("hostname", "wrong-host")),
    "w5100_ping":       ("ok", None, None),
    "w5100_http":       ("ok", None, None),
    "shell":            ("ok", None, None),
}
CERT_KINDS = ("https_valid", "https_bad_cert", "https_expired",
              "https_wrong_host")
# A2-1429: the unified Step B callers, each verified once per owned run.  A
# caller record is {"kind":"step_b","caller":<name>,"status":"ok"|"fallback",
# "rc":<exit>,"detail":...}; "fallback" is the accepted card-less/ENODEV
# outcome for the card paths, so a MAME or headless run judges cleanly.
STEP_B_CALLERS = ("cogsfetch", "httpget", "sha256sum", "rand", "timesync",
                  "host")
# Latency budgets (ms): the physical p95 must stay under these.
BUDGET_MS = {"https_valid": 2500.0, "w5100_ping": 50.0, "w5100_http": 2500.0,
             "shell": 1200.0}
MIN_TRANSACTIONS = 30
MIN_VALID = 30


def parse_records(text):
    """Parse JSON-line records, skipping comments/blank lines and lines that
    are not objects.  Malformed JSON raises ValueError (the run is invalid)."""
    out = []
    for n, line in enumerate(text.splitlines(), 1):
        s = line.strip()
        if not s or s.startswith("#"):
            continue
        try:
            rec = json.loads(s)
        except json.JSONDecodeError as e:
            raise ValueError("line %d: %s" % (n, e))
        if not isinstance(rec, dict):
            raise ValueError("line %d: not an object" % n)
        out.append(rec)
    return out


def classify(rec):
    """Return (ok, reason) for one record against its kind's contract."""
    kind = rec.get("kind")
    if kind not in EXPECT:
        return False, "unknown kind %r" % (kind,)
    want_status, want_cert, reasons = EXPECT[kind]
    if rec.get("status") != want_status:
        return False, "status %r != %r" % (rec.get("status"), want_status)
    if want_cert is not None and rec.get("cert") != want_cert:
        return False, "cert %r != %r" % (rec.get("cert"), want_cert)
    if reasons is not None and rec.get("reason") not in reasons:
        return False, "reason %r not in %s" % (rec.get("reason"), list(reasons))
    if want_status == "ok":
        ms = rec.get("ms")
        if not isinstance(ms, (int, float)) or ms <= 0:
            return False, "ok record without a positive ms"
        if kind in BUDGET_MS and ms > BUDGET_MS[kind]:
            return False, "%.1f ms over the %.0f ms budget" % (ms, BUDGET_MS[kind])
    return True, ""


def percentile(values, p):
    """Linear-interpolated percentile (numpy-free, deterministic)."""
    if not values:
        return None
    xs = sorted(float(v) for v in values)
    if len(xs) == 1:
        return xs[0]
    pos = (len(xs) - 1) * (p / 100.0)
    lo = int(pos)
    hi = min(lo + 1, len(xs) - 1)
    return xs[lo] + (xs[hi] - xs[lo]) * (pos - lo)


def summarize_step_b(records):
    """Verify the six unified Step B callers (A2-1429)."""
    seen = {}
    bad = []
    for rec in records:
        if rec.get("kind") != "step_b":
            continue
        caller = rec.get("caller")
        if caller not in STEP_B_CALLERS:
            bad.append("unknown Step B caller %r" % (caller,))
            continue
        if rec.get("status") not in ("ok", "fallback"):
            bad.append("%s: status %r" % (caller, rec.get("status")))
            continue
        if not isinstance(rec.get("rc"), int):
            bad.append("%s: rc missing" % caller)
            continue
        if rec["status"] == "ok" and rec["rc"] != 0:
            bad.append("%s: ok with rc %d" % (caller, rec["rc"]))
        if rec["status"] == "fallback" and rec["rc"] == 0:
            bad.append("%s: fallback with rc 0" % caller)
        seen[caller] = rec
    missing = [c for c in STEP_B_CALLERS if c not in seen]
    return {
        "callers": {c: {"status": seen[c]["status"], "rc": seen[c]["rc"]}
                    for c in STEP_B_CALLERS if c in seen},
        "missing": missing,
        "bad": bad,
        "ok": not missing and not bad,
    }

def summarize(records, require_step_b=False):
    """Score records into the machine-readable result (dict, sort_keys)."""
    violations = []
    by_kind = {}
    for rec in records:
        if rec.get("kind") == "step_b":
            continue                    # scored by summarize_step_b()
        kind = rec.get("kind")
        ok, why = classify(rec)
        by_kind.setdefault(kind, []).append(rec)
        if not ok:
            violations.append({"kind": kind, "why": why,
                               "detail": str(rec.get("detail", ""))})
    kind_rows = {}
    all_ms = []
    for kind in KINDS:
        recs = by_kind.get(kind, [])
        ok_ms = [r["ms"] for r in recs
                 if isinstance(r.get("ms"), (int, float)) and r["ms"] > 0]
        all_ms.extend(ok_ms)
        kind_rows[kind] = {
            "count": len(recs),
            "ok": sum(1 for r in recs if classify(r)[0]),
            "p50_ms": percentile(ok_ms, 50),
            "p95_ms": percentile(ok_ms, 95),
        }
    total = len(records)
    valid = len(by_kind.get("https_valid", []))
    if total < MIN_TRANSACTIONS:
        violations.append({"kind": "workload",
                           "why": "%d records < %d required" % (total, MIN_TRANSACTIONS)})
    if valid < MIN_VALID:
        violations.append({"kind": "workload",
                           "why": "%d valid HTTPS < %d required" % (valid, MIN_VALID)})
    step_b = summarize_step_b(records) if require_step_b else None
    if step_b is not None:
        for c in step_b["missing"]:
            violations.append({"kind": "step_b",
                               "why": "caller %s not verified" % c})
        for bad in step_b["bad"]:
            violations.append({"kind": "step_b", "why": bad})
    budget = {}
    for kind, cap in BUDGET_MS.items():
        p95 = kind_rows[kind]["p95_ms"]
        if p95 is not None:
            budget[kind] = {"p95_ms": p95, "cap_ms": cap,
                            "ok": p95 <= cap}
            if p95 > cap:
                violations.append({"kind": kind,
                                   "why": "p95 %.1f ms > %.0f ms cap" % (p95, cap)})
    out = {
        "kind": "phase-c",
        "records": total,
        "https_valid": valid,
        "verdict": "PASS" if not violations else "FAIL",
        "p50_ms": percentile(all_ms, 50),
        "p95_ms": percentile(all_ms, 95),
        "by_kind": kind_rows,
        "budget": budget,
        "violations": violations,
    }
    if step_b is not None:
        out["step_b"] = step_b
    return out


def render_markdown(summary):
    lines = ["# P1-ISSUE14 Phase C bench summary", "",
             "Verdict: **%s** (%d transactions, %d valid HTTPS)" %
             (summary["verdict"], summary["records"], summary["https_valid"]),
             "",
             "| class | n | ok | p50 ms | p95 ms | budget ms |",
             "|---|---|---|---|---|---|"]
    for kind in KINDS:
        row = summary["by_kind"][kind]
        cap = BUDGET_MS.get(kind)
        lines.append("| %s | %d | %d | %s | %s | %s |" % (
            kind, row["count"], row["ok"],
            "-" if row["p50_ms"] is None else "%.1f" % row["p50_ms"],
            "-" if row["p95_ms"] is None else "%.1f" % row["p95_ms"],
            "-" if cap is None else "%.0f" % cap))
    if "step_b" in summary:
        sb = summary["step_b"]
        lines += ["", "| Step B caller | status | rc |", "|---|---|---|"]
        for c in STEP_B_CALLERS:
            row = sb["callers"].get(c)
            if row:
                lines.append("| %s | %s | %d |" % (c, row["status"], row["rc"]))
            else:
                lines.append("| %s | MISSING | - |" % c)
    lines.append("| **all** | %d | - | %s | %s | - |" % (
        summary["records"],
        "-" if summary["p50_ms"] is None else "%.1f" % summary["p50_ms"],
        "-" if summary["p95_ms"] is None else "%.1f" % summary["p95_ms"]))
    if summary["violations"]:
        lines += ["", "Violations:"]
        for v in summary["violations"]:
            lines.append("- %s: %s" % (v["kind"], v["why"]))
    else:
        lines += ["", "No violations."]
    return "\n".join(lines) + "\n"


def mock_records(seed=20261217):
    """Deterministic 34-record workload covering every class."""
    rng = random.Random(seed)
    recs = []

    def add(kind, ms, **kw):
        rec = {"kind": kind, "ms": round(ms, 1)}
        rec.update(kw)
        recs.append(rec)

    for i in range(30):
        add("https_valid", rng.uniform(380, 900), status="ok", cert="verified",
            http=200, bytes=8192 + i * 512, peer="cogs",
            detail="GET /valid/%d" % i)
    for i, reason in enumerate(("untrusted", "self-signed", "untrusted", "self-signed")):
        add("https_bad_cert", rng.uniform(60, 140), status="error",
            cert="rejected", reason=reason, peer="cogs",
            detail="GET /bad/%d" % i)
    for i in range(4):
        add("https_expired", rng.uniform(60, 140), status="error",
            cert="rejected", reason="expired", peer="cogs",
            detail="GET /expired/%d" % i)
    for i in range(4):
        add("https_wrong_host", rng.uniform(60, 140), status="error",
            cert="rejected", reason="hostname", peer="cogs",
            detail="GET /wronghost/%d" % i)
    for i in range(4):
        add("w5100_ping", rng.uniform(0.6, 2.2), status="ok", peer="w5100",
            detail="ping %d" % i)
    for i in range(3):
        add("w5100_http", rng.uniform(300, 900), status="ok", http=200,
            bytes=2048 + i * 256, peer="w5100", detail="GET /w5100/%d" % i)
    for i in range(3):
        add("shell", rng.uniform(120, 420), status="ok", peer="shell",
            detail="lsslot %d" % i)
    # A2-1429: one record per unified Step B caller; on a card-less run the
    # card paths report the accepted fallback instead of a success.
    for caller in STEP_B_CALLERS:
        card = caller in ("cogsfetch", "httpget", "timesync")
        recs.append({"kind": "step_b", "caller": caller,
                     "status": "fallback" if card else "ok",
                     "rc": 1 if card else 0, "ms": round(rng.uniform(5, 90), 1),
                     "detail": "%s: %s" % (caller,
                                           "ENODEV fallback" if card else "ok")})
    return recs


def self_test():
    checks = 0
    fails = 0

    def check(cond, what):
        nonlocal checks, fails
        checks += 1
        if not cond:
            fails += 1
            print("FAIL: " + what)

    # 1. parser
    recs = parse_records('\n# comment\n{"kind":"shell","status":"ok","ms":12}\n\n')
    check(len(recs) == 1 and recs[0]["kind"] == "shell", "parser skips comments/blank")
    try:
        parse_records("{not json}")
        check(False, "malformed JSON is fatal")
    except ValueError:
        check(True, "malformed JSON is fatal")
    check(parse_records('{"a":1}\n{"b":2}\n')[1]["b"] == 2, "multi-line parse")

    # 2. classifier, one good and one bad record per class
    good = mock_records()
    check(all(classify(r)[0] for r in good if r.get("kind") != "step_b"),
          "every Phase C mock record classifies")
    for kind in CERT_KINDS:
        rec = next(r for r in good if r["kind"] == kind)
        bad = dict(rec)
        bad["cert"] = "verified" if rec["cert"] != "verified" else "rejected"
        check(not classify(bad)[0], "%s cert verdict is checked" % kind)
    shell = next(r for r in good if r["kind"] == "shell")
    over = dict(shell, ms=BUDGET_MS["shell"] + 1)
    check(not classify(over)[0], "shell latency budget is enforced")

    # 3. percentiles
    check(percentile([], 50) is None, "empty percentile")
    check(percentile([5], 95) == 5.0, "single percentile")
    check(percentile([1, 2, 3, 4], 50) == 2.5, "p50 interpolation")
    check(abs(percentile([1, 2, 3, 4], 95) - 3.85) < 1e-9, "p95 interpolation")

    # 4. summarizer + renderer determinism and verdict
    s1 = summarize(good)
    s2 = summarize(good)
    check(json.dumps(s1, sort_keys=True) == json.dumps(s2, sort_keys=True),
          "summarize is deterministic")
    check(s1["verdict"] == "PASS" and s1["records"] == 58 and s1["https_valid"] == 30,
          "mock is PASS with 58 records / 30 valid")
    check(render_markdown(s1) == render_markdown(s2), "renderer is deterministic")
    check("| https_valid | 30 | 30 |" in render_markdown(s1), "table has the valid row")
    badset = good + [{"kind": "https_valid", "status": "error",
                      "cert": "rejected", "ms": 100}]
    sbad = summarize(badset)
    check(sbad["verdict"] == "FAIL" and len(sbad["violations"]) == 1,
          "a rejected valid record fails the run")
    check("Violations:" in render_markdown(sbad), "FAIL table lists violations")

    # 5. Step B caller coverage (A2-1429)
    sb = summarize_step_b(good)
    check(sb["ok"] and not sb["missing"] and not sb["bad"],
          "step-b: all six callers are verified")
    short = [r for r in good if r.get("caller") != "host"]
    sb2 = summarize_step_b(short)
    check(not sb2["ok"] and sb2["missing"] == ["host"],
          "step-b: a missing caller fails the phase")
    sb3 = summarize_step_b(short + [{"kind": "step_b", "caller": "host",
                                     "status": "ok", "rc": 1}])
    check(not sb3["ok"], "step-b: ok with a non-zero rc is a violation")
    s3 = summarize(good, require_step_b=True)
    check(s3["verdict"] == "PASS" and "step_b" in s3 and
          "Step B caller" in render_markdown(s3), "step-b: renderer has the table")
    check(summarize(good)["verdict"] == "PASS" and "step_b" not in summarize(good),
          "step-b: optional for a plain Phase C run")

    # 6. mock determinism and workload floor
    check(json.dumps(mock_records(), sort_keys=True) ==
          json.dumps(mock_records(), sort_keys=True), "mock records deterministic")
    check(json.dumps(mock_records(1), sort_keys=True) !=
          json.dumps(mock_records(2), sort_keys=True), "seed changes the workload")
    check(len(mock_records()) >= MIN_TRANSACTIONS, "mock meets the workload floor")

    print("bench-cogs-phase-c: SELF-TEST %s (%d checks, %d failed)" %
          ("PASS" if not fails else "FAIL", checks, fails))
    return 0 if not fails else 1


def emit(summary, out):
    """Write phase-c.json + phase-c.md under out (atomic), return the bytes."""
    js = json.dumps(summary, indent=2, sort_keys=True) + "\n"
    md = render_markdown(summary)
    if out:
        os.makedirs(out, exist_ok=True)
        for name, body in (("phase-c.json", js), ("phase-c.md", md)):
            path = os.path.join(out, name)
            tmp = path + ".tmp"
            with open(tmp, "w", encoding="utf-8") as f:
                f.write(body)
            os.replace(tmp, path)
    else:
        sys.stdout.write(js)
        sys.stdout.write("---\n")
        sys.stdout.write(md)
    return js, md


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--self-test", action="store_true")
    ap.add_argument("--mock", action="store_true",
                    help="generate the >=30-record workload on HOST")
    ap.add_argument("--step-b", action="store_true",
                    help="require the six unified Step B callers in an --input run")
    ap.add_argument("--input", metavar="LOG",
                    help="score a captured physical bench log (JSON lines)")
    ap.add_argument("--out", metavar="DIR",
                    help="write phase-c.json + phase-c.md (atomic) instead of stdout")
    ap.add_argument("--seed", type=int, default=20261217)
    a = ap.parse_args(argv)
    if a.self_test:
        return self_test()
    if a.mock and a.input:
        ap.error("--mock and --input are mutually exclusive")
    if not (a.mock or a.input):
        ap.error("choose --self-test, --mock or --input LOG")
    try:
        records = mock_records(a.seed) if a.mock else parse_records(
            open(a.input, encoding="utf-8", errors="replace").read())
    except (OSError, ValueError) as e:
        print("bench-cogs-phase-c: %s" % e, file=sys.stderr)
        return 2
    summary = summarize(records, require_step_b=a.mock or a.step_b)
    js, _ = emit(summary, a.out)
    print("bench-cogs-phase-c: %s (%d records, %d valid HTTPS, p50 %s ms, p95 %s ms)" %
          (summary["verdict"], summary["records"], summary["https_valid"],
           "%.1f" % summary["p50_ms"] if summary["p50_ms"] is not None else "-",
           "%.1f" % summary["p95_ms"] if summary["p95_ms"] is not None else "-"))
    return 0 if summary["verdict"] == "PASS" else 1


if __name__ == "__main__":
    raise SystemExit(main())
