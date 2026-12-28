#!/usr/bin/env python3
"""A2-2976 focused HOST tests: wraptime benchmark integrity + ratchet logic.

Pure host tests, 0 MAME boots, 0 Docker, no real card build required.  Uses a
small deterministic fake sim (in a repo-local build/ temp dir, removed on
exit) to exercise prompt event timing, paired cycle counts, alternating A/B
schedules, cold/warm separation, raw sample preservation, A/B staging
attestation, and the explicit-metric ratchet.

Usage: python3 -I -B scripts/test-wraptime-benchmark-host.py
"""
import contextlib
import copy
import hashlib
import importlib.util
import io
import json
import math
import os
import stat
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
BENCH_PATH = ROOT / "scripts" / "bench-wraptime-integrity.py"
RATCHET_PATH = ROOT / "scripts" / "wraptime-ratchet.json"
CONTRACTS_PATH = ROOT / "scripts" / "perf-contracts.json"


def load_module(name, path):
    sys.dont_write_bytecode = True
    spec = importlib.util.spec_from_file_location(name, str(path))
    mod = importlib.util.module_from_spec(spec)
    sys.modules[spec.name] = mod
    spec.loader.exec_module(mod)
    return mod


def write_exec(path, text):
    path.write_text(text, encoding="utf-8")
    path.chmod(path.stat().st_mode | stat.S_IXUSR | stat.S_IXGRP | stat.S_IXOTH)


FAKE_SIM = r'''#!/usr/bin/env python3
import os
import sys
import time

args = sys.argv[1:]
if "--bench-prompts" in args:
    n = int(args[args.index("--bench-prompts") + 1])
else:
    n = 0
if "--bench-prompt" not in args:
    n = 0
if "--bench-on-prompt" not in args:
    n = 0
base = 1000000
span = 500000
if n <= 1:
    print("STATE cols=80 cycles=999999")
    sys.exit(0)
# Inter-prompt pacing (normal mode): the bench reader stamps one arrival
# time per pipe read() chunk, so consecutive prompt lines must arrive in
# separate chunks for elapsed_ns to measure real arrival separation.
# 6 ms (the old spacing) is inside a single CI scheduling hiccup of the
# reader, so two prompts coalesced into one chunk and elapsed collapsed
# to 0 (WP #1473 flake). 50 ms gives the reader an order of magnitude of
# headroom over that window while staying well under the test ratchet
# ceiling derived from the 0.10 s baseline. Each line is flushed before
# the wait, so the reader's select() wakes on this line alone.
PACE_S = 0.05
# Negative-control mode: emit the whole session in ONE write with no
# pacing, so every prompt line coalesces into a single reader chunk.
COALESCE = os.environ.get("A2_WRAPTIME_FAKE_COALESCE") == "1"
lines = []
for i in range(1, n + 1):
    lines.append("EVENT prompt %d cycles=%d" % (i, base + (i - 1) * span))
samples = n - 1
for row in range(min(24, samples + 2)):
    if row == 0:
        lines.append("SCREEN  0|a2e0$ time -p true")
    elif row <= samples:
        lines.append("SCREEN %2d|real %.2f" % (row, 0.50 + 0.01 * row))
    else:
        lines.append("SCREEN %2d|user 0.00" % row)
lines.append("STATE cols=80 cycles=%d typed=0/0" % (base + n * span))
if COALESCE:
    os.write(1, ("\n".join(lines) + "\n").encode("latin-1"))
else:
    for idx, line in enumerate(lines):
        print(line)
        sys.stdout.flush()
        # Pace only between prompt lines: SCREEN/STATE lines follow the
        # last prompt immediately and are never timed pairwise.
        if idx < n - 1:
            time.sleep(PACE_S)
'''

FAKE_A2MINIX = r'''#!/usr/bin/env python3
import sys

args = sys.argv[1:]
if args and args[0] == "cat":
    sys.stdout.buffer.write(b"BASE-TIME-BYTES")
elif args and args[0] == "put":
    with open(args[1], "rb") as f:
        data = f.read()
    with open(args[2], "rb") as f:
        src = f.read()
    # Preserve the boot-sector fixture bytes; replace only the file body.
    with open(args[1], "wb") as f:
        f.write(data[:512] + src)
else:
    sys.exit(2)
'''


def main():
    checks = []

    def ck(cond, what):
        checks.append((bool(cond), what))

    bench = load_module("a2_bench_wraptime_integrity", BENCH_PATH)
    ck(set(bench.METRIC_SEMANTICS) == {
        "internal_command_time_s", "external_prompt_to_prompt_s",
        "external_prompt_to_prompt_cycles"},
       "three named metrics are present")
    ck("60 Hz" in bench.METRIC_SEMANTICS["internal_command_time_s"]
       and "command-only" in bench.METRIC_SEMANTICS["internal_command_time_s"],
       "internal metric explicitly documents retained command-only semantics")
    ck("monotonic" in bench.METRIC_SEMANTICS["external_prompt_to_prompt_s"]
       and "wrapper" in bench.METRIC_SEMANTICS["external_prompt_to_prompt_s"],
       "external metric explicitly documents host monotonic wrapper-inclusive "
       "prompt-to-prompt semantics")
    ck("fixed" in bench.METRIC_SEMANTICS["external_prompt_to_prompt_cycles"],
       "paired cycle metric documents fixed boundary")
    ck(bench.schedule_order(0) == ("A", "B")
       and bench.schedule_order(1) == ("B", "A")
       and bench.schedule_order(2) == ("A", "B"),
       "A/B schedule alternates order each round")
    ck(bench.compute_ceiling(100.0, 10.0, "s") == 110.0
       and bench.compute_ceiling(0.51, 10.0, "s") == 0.57
       and bench.compute_ceiling(93, 10.0, "cycles") == 103,
       "ceiling computation matches bounded contract rounding")
    bad_ceil = []
    for args in ((0, 10.0, "s"), (10, 0, "s"), (10, 26, "s"),
                 (10, 10, "bad")):
        try:
            bench.compute_ceiling(*args)
            bad_ceil.append(False)
        except bench.BenchmarkError:
            bad_ceil.append(True)
    ck(all(bad_ceil), "known-bad ceilings/tolerances are rejected")

    build = ROOT / "build"
    build.mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="a2-2976-test-", dir=str(build)) as td:
        td = Path(td)
        sim = td / "fake-sim.py"
        write_exec(sim, FAKE_SIM)
        a2minix = td / "fake-a2minix.py"
        write_exec(a2minix, FAKE_A2MINIX)
        sp = td / "sp.bin"
        sp.write_bytes(b"SP" * 128)
        card = td / "base.hdv"
        card.write_bytes(b"\x01" * 1024)
        out = td / "report.json"
        ratchet_doc = {
            "schema": bench.RATCHET_SCHEMA,
            "metric": "external_prompt_to_prompt_s",
            "metric_semantics": "independent host monotonic external "
                                "prompt-to-prompt including wrapper",
            "paired_metric": "external_prompt_to_prompt_cycles",
            "paired_metric_semantics": "paired deterministic sim cycles at "
                                       "the fixed prompt boundary",
            "retained_metric": "internal_command_time_s",
            "retained_metric_semantics": "retained A2-2926 command-only "
                                         "guest time -p real",
            "candidate_variant": "B",
            "cold": {
                "external_host_s": {
                    "baseline": 0.10, "tolerance_pct": 25.0,
                    "ceiling": bench.compute_ceiling(0.10, 25.0, "s")},
                "paired_cycles": {
                    "baseline": 500000, "tolerance_pct": 10.0,
                    "ceiling": bench.compute_ceiling(500000, 10.0, "cycles")},
            },
            "warm": {
                "external_host_s": {
                    "baseline": 0.10, "tolerance_pct": 25.0,
                    "ceiling": bench.compute_ceiling(0.10, 25.0, "s")},
                "paired_cycles": {
                    "baseline": 500000, "tolerance_pct": 10.0,
                    "ceiling": bench.compute_ceiling(500000, 10.0, "cycles")},
            },
            "qualified_by": "A2-2976",
            "recorded_utc": "2026-12-21T06:30:00Z",
            "recorded_base_sha": "32b286890ce025e680b35d91b39e2d10824fde07",
        }
        rpath = td / "ratchet.json"
        rpath.write_text(json.dumps(ratchet_doc), encoding="utf-8")
        rc = bench.main([
            "--sim", str(sim), "--sp", str(sp), "--card", str(card),
            "--a2minix", str(a2minix), "--rounds", "2",
            "--warm-samples", "2", "--work-dir", str(td),
            "--out", str(out), "--ratchet-file", str(rpath),
            "--check-ratchet"])
        report = json.loads(out.read_text(encoding="utf-8"))
        ck(rc == 0, "fake-sim benchmark + ratchet pass exits 0")
        ck(report["schema"] == bench.SCHEMA
           and report["ratchet_result"]["ok"] is True,
           "report schema and ratchet result are recorded")
        ck(set(report["metric_semantics"]) == set(bench.METRIC_SEMANTICS)
           and report["attestation"]["identical_args"] is True
           and report["attestation"]["identical_sink"] is True
           and report["attestation"]["identical_fixtures"] is True
           and report["attestation"]["identical_non_target_binaries"] is True
           and report["attestation"]["raw_samples_preserved"] is True
           and report["attestation"]["cold_warm_separate"] is True
           and report["attestation"]["warm_excludes_leading_warmup"] is True,
           "explicit metric semantics and integrity attestations are present")
        cold = report["cold"]
        warm = report["warm"]
        ck(len(cold) == 4 and len(warm) == 8,
           "cold and warm sample counts are separate and balanced")
        ck(all(s["cache_state"] == "cold" for s in cold)
           and all(s["cache_state"] == "warm" for s in warm),
           "cold/warm arrays never mix cache states")
        ck(all(s["external_prompt_to_prompt_cycles"] == 500000
               for s in cold + warm),
           "paired deterministic cycle deltas use the fixed prompt boundary")
        ck(all(s["host_monotonic_elapsed_ns"] > 0
               and s["external_prompt_to_prompt_s"] > 0
               for s in cold + warm),
           "external host monotonic samples are positive and raw ns preserved")
        ck(all(math.isclose(
            s["internal_command_time_s"],
            0.50 + 0.01 * (s["sample_in_session"] if s["cache_state"] == "cold"
                          else s["sample_in_session"] + 1))
               for s in cold + warm),
           "internal command-only time -p real is retained per measured sample "
           "(warm excludes its leading warmup command)")
        ck(all(s["prompt_start_index"] == (
                s["sample_in_session"] if s["cache_state"] == "cold"
                else s["sample_in_session"] + 1)
               and s["prompt_end_index"] == s["prompt_start_index"] + 1
               for s in cold + warm),
           "prompt boundary indices bracket each measured command")
        ck(report["schedule"][0]["order"] == ["A", "B"]
           and report["schedule"][1]["order"] == ["B", "A"],
           "recorded schedule alternates A/B order")
        # A/B alternation in observed order indices: round1 A before B,
        # round2 B before A.
        cold_a = [s["order_index"] for s in cold if s["variant"] == "A"]
        cold_b = [s["order_index"] for s in cold if s["variant"] == "B"]
        ck(len(cold_a) == 2 and len(cold_b) == 2
           and cold_a[0] < cold_b[0] and cold_b[1] < cold_a[1],
           "observed cold A/B runs alternate order across rounds")
        ck(len(report["sessions"]) == 8
           and all("EVENT prompt" in sess["raw_output"]
                   and "SCREEN" in sess["raw_output"]
                   for sess in report["sessions"]),
           "raw session outputs are preserved verbatim")
        ck(report["attestation"]["a_card_sha256"]
           == report["attestation"]["b_card_sha256"],
           "same binary A/B run uses byte-identical card fixture")

        # A/B staging: only /bin/time differs, base card remains the fixture.
        at = td / "time-a.bin"
        bt = td / "time-b.bin"
        at.write_bytes(b"A" * 1024)
        bt.write_bytes(b"B" * 1024)
        out_ab = td / "report-ab.json"
        rc_ab = bench.main([
            "--sim", str(sim), "--sp", str(sp), "--card", str(card),
            "--a-time", str(at), "--b-time", str(bt),
            "--a2minix", str(a2minix), "--rounds", "1",
            "--warm-samples", "1", "--work-dir", str(td),
            "--out", str(out_ab)])
        rep_ab = json.loads(out_ab.read_text(encoding="utf-8"))
        att = rep_ab["attestation"]
        ck(rc_ab == 0
           and att["a_target_binary_sha256"] == hashlib.sha256(at.read_bytes()).hexdigest()
           and att["b_target_binary_sha256"] == hashlib.sha256(bt.read_bytes()).hexdigest()
           and att["base_card_sha256"] == hashlib.sha256(card.read_bytes()).hexdigest()
           and att["a_card_sha256"] != att["b_card_sha256"]
           and att["identical_non_target_binaries"] is True
           and all(s["fixture_card_sha256"] == (
               att["a_card_sha256"] if s["variant"] == "A"
               else att["b_card_sha256"]) for s in rep_ab["cold"]),
           "A/B staging attests identical base fixture with only target binary differing")

        # Ratchet negative cases and validation.
        rr = bench.check_ratchet(repo := report, ratchet_doc)
        ck(rr["ok"] is True
           and rr["cases"]["cold"]["external_host_pass"] is True,
           "known-good report passes ratchet")
        bad = copy.deepcopy(ratchet_doc)
        bad["cold"]["external_host_s"]["ceiling"] = 0.000001
        bad["warm"]["external_host_s"]["ceiling"] = 0.000001
        br = bench.check_ratchet(report, bad)
        ck(br["ok"] is False
           and any("host external median" in e for e in br["errors"]),
           "known-bad host external regression fails ratchet")
        bad2 = copy.deepcopy(ratchet_doc)
        bad2["cold"]["paired_cycles"]["ceiling"] = 100
        bad2["warm"]["paired_cycles"]["ceiling"] = 100
        br2 = bench.check_ratchet(report, bad2)
        ck(br2["ok"] is False
           and any("paired cycles median" in e for e in br2["errors"]),
           "known-bad paired cycle regression fails ratchet")
        bad_rep = copy.deepcopy(report)
        bad_sample = next(s for s in bad_rep["cold"] if s["variant"] == "B")
        bad_sample["internal_command_time_s"] = -1
        br3 = bench.check_ratchet(bad_rep, ratchet_doc)
        ck(br3["ok"] is False,
           "known-bad retained internal metric fails ratchet")
        for mut, what in (
                (lambda d: d.__setitem__("schema", "bad"),
                 "wrong ratchet schema"),
                (lambda d: d.__setitem__("metric", "wraptime_s"),
                 "wrong ratchet metric"),
                (lambda d: d.__setitem__("paired_metric", "cycles"),
                 "wrong ratchet paired metric"),
                (lambda d: d.__setitem__("retained_metric", "other"),
                 "wrong retained metric"),
                (lambda d: d["cold"]["external_host_s"].__setitem__(
                    "tolerance_pct", 30.0),
                 "tolerance above bounded cap"),
                (lambda d: d["cold"]["external_host_s"].__setitem__(
                    "ceiling", 999.0),
                 "ceiling not derived from baseline+tolerance"),
                (lambda d: d["warm"]["paired_cycles"].__setitem__(
                    "baseline", 0),
                 "non-positive baseline"),
                (lambda d: d.__setitem__("metric_semantics", "short"),
                 "missing explicit metric semantics")):
            d = copy.deepcopy(ratchet_doc)
            mut(d)
            try:
                bench.validate_ratchet(d)
                ok = False
            except bench.BenchmarkError:
                ok = True
            ck(ok, "known-bad ratchet rejected: %s" % what)
        # CLI ratchet failure returns non-zero.
        bad_cli = copy.deepcopy(ratchet_doc)
        bad_cli["cold"]["paired_cycles"]["baseline"] = 1
        bad_cli["cold"]["paired_cycles"]["ceiling"] = 2
        bad_cli["warm"]["paired_cycles"]["baseline"] = 1
        bad_cli["warm"]["paired_cycles"]["ceiling"] = 2
        brp = td / "bad-ratchet.json"
        brp.write_text(json.dumps(bad_cli), encoding="utf-8")
        with contextlib.redirect_stdout(io.StringIO()), \
                contextlib.redirect_stderr(io.StringIO()):
            rc_bad = bench.main([
                "--sim", str(sim), "--sp", str(sp), "--card", str(card),
                "--a2minix", str(a2minix), "--rounds", "1",
                "--warm-samples", "1", "--work-dir", str(td),
                "--ratchet-file", str(brp), "--check-ratchet"])
        ck(rc_bad == 1, "CLI --check-ratchet returns 1 on regression")

        # Missing prompt event fails closed.
        bad_sim = td / "bad-sim.py"
        write_exec(bad_sim, "#!/usr/bin/env python3\nprint('STATE cycles=1')\n")
        with contextlib.redirect_stdout(io.StringIO()), \
                contextlib.redirect_stderr(io.StringIO()):
            rc_missing = bench.main([
                "--sim", str(bad_sim), "--sp", str(sp), "--card", str(card),
                "--a2minix", str(a2minix), "--rounds", "1",
                "--warm-samples", "1", "--work-dir", str(td)])
        ck(rc_missing == 1, "missing prompt events fail closed with rc 1")

        # Negative control (A2-4091): a fake sim that emits the whole
        # session in one unpaced write coalesces every prompt line into
        # a single reader chunk. With one arrival stamp per chunk, the
        # coalesced prompt pairs must report elapsed_ns == 0 -- never a
        # disguised positive value -- so the > 0 guard above (check 14
        # in the main run) still catches coalesced/buffered output.
        out_neg = td / "report-coalesced.json"
        os.environ["A2_WRAPTIME_FAKE_COALESCE"] = "1"
        try:
            with contextlib.redirect_stdout(io.StringIO()), \
                    contextlib.redirect_stderr(io.StringIO()):
                rc_neg = bench.main([
                    "--sim", str(sim), "--sp", str(sp), "--card", str(card),
                    "--a2minix", str(a2minix), "--rounds", "1",
                    "--warm-samples", "2", "--work-dir", str(td),
                    "--out", str(out_neg)])
        finally:
            os.environ.pop("A2_WRAPTIME_FAKE_COALESCE", None)
        rep_neg = json.loads(out_neg.read_text(encoding="utf-8"))
        neg_samples = rep_neg["cold"] + rep_neg["warm"]
        ck(rc_neg == 0 and len(neg_samples) == 6
           and all(s["host_monotonic_elapsed_ns"] == 0
                   and s["external_prompt_to_prompt_s"] == 0
                   for s in neg_samples),
           "negative control: single-write coalesced chunk reports zero "
           "(not positive) elapsed for coalesced prompt pairs")

    # Shipped ratchet + explicit wraptime contract semantics.
    rdoc = bench.load_ratchet(RATCHET_PATH)
    ck(rdoc["metric"] == "external_prompt_to_prompt_s"
       and rdoc["paired_metric"] == "external_prompt_to_prompt_cycles"
       and rdoc["retained_metric"] == "internal_command_time_s"
       and "monotonic" in rdoc["metric_semantics"]
       and "wrapper" in rdoc["metric_semantics"],
       "shipped ratchet has explicit external/paired/retained semantics")
    ck(all(rdoc[state]["external_host_s"]["baseline"] > 0
           and rdoc[state]["paired_cycles"]["baseline"] > 0
           for state in ("cold", "warm")),
       "shipped ratchet has positive cold/warm baselines")
    contracts = json.loads(CONTRACTS_PATH.read_text(encoding="utf-8"))
    w = next(c for c in contracts["contracts"]
             if c["name"] == "dogfood:wraptime")
    ck(w.get("metric") == "internal_command_time_s"
       and "command-only" in w.get("metric_semantics", "")
       and "60 Hz" in w.get("metric_semantics", "")
       and w["objective"] < w["baseline"] < w["ceiling"]
       and w["ceiling"] == bench.compute_ceiling(
           w["baseline"], w["tolerance_pct"], "s"),
       "dogfood:wraptime contract has explicit retained internal metric "
       "semantics and valid rebaseline")
    ck("wraptime" in w.get("source", "")
       and "internal" in w.get("source", "").lower(),
       "contract source names legacy wraptime label with internal semantics")

    passed = sum(1 for ok, _ in checks if ok)
    failed = len(checks) - passed
    for idx, (ok, what) in enumerate(checks, 1):
        print("  %s %2d. %s" % ("PASS" if ok else "FAIL", idx, what))
    print("test-wraptime-benchmark-host: %d/%d passed, %d failed" %
          (passed, len(checks), failed))
    return 0 if failed == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
