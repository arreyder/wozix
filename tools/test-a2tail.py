#!/usr/bin/env python3
"""Self-tests for tools/a2tail.py (A2-2185/A2-2203/A2-2208/A2-2239).

Covers schema/contract validation, deterministic 60 Hz simulation,
three-value objective/baseline/ceiling & throughput-floor gating, known-good
and known-bad models, MAME/ROCK samples ingestion, SKIP != PASS, and CLI
exit codes.  A2-2203 adds canonical ``a2-perf-contracts-v1`` latency
projection coverage (p50/p95/p99 across interactive/HTTP/FS x 1..4 users),
validated through the ``scripts/os-dogfood-score.py`` contract validator.
A2-2239 adds explicit per-user HTTP/FS throughput floors and a full
concurrent-workload threshold matrix test across 1..4 interactive users.
Runs offline with stdlib only.
"""
import ast
import copy
import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

TOOLS = Path(__file__).resolve().parent
ROOT = TOOLS.parent
sys.path.insert(0, str(TOOLS))
import a2tail  # noqa: E402

TOOL_PATH = TOOLS / "a2tail.py"
TOOL = str(TOOL_PATH)
SCENARIO_PATH = ROOT / "tests" / "perf" / "workstation-tail-latency.json"
CANONICAL_PATH = ROOT / "tests" / "perf" / "workstation-tail-contracts.json"
SCENARIO = json.loads(SCENARIO_PATH.read_text(encoding="utf-8"))
FORMS_SCENARIO_PATH = ROOT / "tests" / "perf" / "workstation-tail-forms.json"
FORMS_SCENARIO = json.loads(FORMS_SCENARIO_PATH.read_text(encoding="utf-8"))


def copy_scenario():
    return copy.deepcopy(SCENARIO)


def run_cli(*args):
    return subprocess.run([sys.executable, "-I", "-B", TOOL] + list(args),
                          capture_output=True, text=True, timeout=60)


def build_samples(doc, result):
    """Turn a passing simulation result into a passing samples document."""
    runs = []
    for run in result["runs"]:
        users = run["users"]
        metrics = run["metrics"]
        window_s = run["window_s"]
        samples = []
        # Interactive: distribute the measured count across users.
        im = metrics["interactive"]
        per_user = im["count"] // users
        for user in range(users):
            for i in range(per_user):
                samples.append({
                    "workload": "interactive", "user": user,
                    "seq": i + 1, "arrival_s": round(i * 1.0, 6),
                    "latency_s": im["p50_s"], "bytes": 0, "entries": 0,
                    "ok": True,
                })
        hm = metrics["http"]
        for i in range(hm["count"]):
            samples.append({
                "workload": "http", "seq": i + 1,
                "arrival_s": round(i * window_s / hm["count"], 6),
                "latency_s": hm["p50_s"],
                "bytes": hm["bytes"] // hm["count"]
                if hm["count"] else 0,
                "entries": 0, "ok": True,
            })
        fm = metrics["fs"]
        for i in range(fm["count"]):
            samples.append({
                "workload": "fs", "seq": i + 1,
                "arrival_s": round(i * window_s / fm["count"], 6),
                "latency_s": fm["p50_s"], "bytes": 0,
                "entries": fm["entries"] // fm["count"] if fm["count"] else 0,
                "ok": True,
            })
        runs.append({"users": users, "window_s": window_s,
                     "samples": samples})
    return {
        "schema": a2tail.SAMPLES_SCHEMA,
        "scenario": doc["name"],
        "target": "MAME 0.285 / ROCK test fixture",
        "complete": True,
        "runs": runs,
    }


class ScenarioTests(unittest.TestCase):
    def test_shipped_scenario_validates(self):
        v = a2tail.validate_scenario(SCENARIO)
        self.assertEqual(v["name"], "workstation-concurrency-tail-v1")
        self.assertEqual(v["users"], [1, 2, 3, 4])
        self.assertEqual(len(v["contracts"]), 48)
        self.assertEqual(len(v["canonical_contracts"]), 36)
        self.assertEqual(v["canonical_schema"], "a2-perf-contracts-v1")
        # A2-2361: shipped scenario now carries all 36 canonical latency
        # cells itself (plus 12 throughput contracts = 48 total).
        latency_cells = {(c.workload, c.metric, c.users) for c in v["contracts"]
                         if c.direction == "lower"}
        self.assertEqual(len(latency_cells), 36)
        self.assertEqual(latency_cells,
                         {(w, m, n) for w in ("interactive", "http", "fs")
                          for m in ("p50_s", "p95_s", "p99_s")
                          for n in (1, 2, 3, 4)})
        throughput_cells = {(c.workload, c.users) for c in v["contracts"]
                            if c.direction == "higher"}
        self.assertEqual(throughput_cells,
                         {(w, n) for w in ("interactive", "http", "fs")
                          for n in (1, 2, 3, 4)})
        self.assertEqual(SCENARIO["mame_rock"]["required"], True)
        self.assertEqual(SCENARIO["mame_rock"]["samples_schema"],
                         a2tail.SAMPLES_SCHEMA)
        for key in ("start", "end", "interactive_start", "interactive_end",
                    "http_start", "http_end", "fs_start", "fs_end", "skip"):
            self.assertTrue(SCENARIO["mame_rock"]["markers"][key])
        for key in ("interactive", "http", "fs", "skip"):
            self.assertTrue(SCENARIO["mame_rock"]["commands"][key])

    def test_scenario_mutation_rejections(self):
        cases = [
            ("schema", lambda d: d.__setitem__("schema", "wrong")),
            ("users", lambda d: d.__setitem__("users", [1, 2, 3])),
            ("seed", lambda d: d.__setitem__("seed", True)),
            ("warmup", lambda d: d.__setitem__("warmup_s", 60.0)),
            ("quantum", lambda d: d.__setitem__("quantum_hz", 30)),
            ("required", lambda d: d["mame_rock"].__setitem__("required", False)),
            ("markers", lambda d: d["mame_rock"]["markers"].pop("skip")),
            ("commands", lambda d: d["mame_rock"]["commands"].pop("http")),
            ("workloads", lambda d: d["mame_rock"].__setitem__(
                "required_workloads", ["http", "fs"])),
            ("model", lambda d: d["model"]["http"].__setitem__(
                "arrival_rate_per_s", 999.0)),
            ("model-extra", lambda d: d["model"].__setitem__("bogus", {})),
        ]
        for label, mutate in cases:
            with self.subTest(label=label):
                doc = copy_scenario()
                mutate(doc)
                with self.assertRaises(a2tail.TailError):
                    a2tail.validate_scenario(doc)

    def test_load_scenario_errors(self):
        with self.assertRaisesRegex(a2tail.TailError, "cannot read"):
            a2tail.load_scenario("/nonexistent/a2tail-scenario.json")
        with tempfile.TemporaryDirectory(prefix="a2tail-sc-") as td:
            bad = Path(td) / "bad.json"
            bad.write_text("{not json", encoding="utf-8")
            with self.assertRaisesRegex(a2tail.TailError, "cannot parse"):
                a2tail.load_scenario(bad)


class CanonicalContractTests(unittest.TestCase):
    def test_shipped_canonical_contracts_reuse_os_dogfood_schema(self):
        doc = json.loads(CANONICAL_PATH.read_text(encoding="utf-8"))
        self.assertEqual(doc["schema"], "a2-perf-contracts-v1")
        self.assertEqual(doc["max_tolerance_pct"], 25.0)
        contracts = a2tail.validate_canonical_contracts(doc)
        self.assertEqual(len(contracts), 36)
        scorer = a2tail._load_canonical_scorer()
        self.assertEqual(scorer.validate_contract_doc(doc), [])
        combos = set()
        for c in contracts:
            self.assertEqual(c.kind, "rock-perf-guardrail")
            self.assertEqual(c.unit, "cycles")
            self.assertTrue(c.name.startswith("rock:"))
            self.assertEqual(c.direction, "lower")
            self.assertTrue(c.qualified)
            self.assertIsNone(c.xfail_issue)
            self.assertLess(c.objective, c.baseline)
            self.assertLess(c.baseline, c.bound)
            self.assertEqual(c.bound,
                             scorer.compute_ceiling(c.baseline,
                                                    c.tolerance_pct, "cycles"))
            combos.add((c.workload, c.metric, c.users))
        self.assertEqual(len(combos), 36)
        self.assertEqual({w for w, _, _ in combos}, {"interactive", "http", "fs"})
        self.assertEqual({m for _, m, _ in combos}, {"p50_s", "p95_s", "p99_s"})
        self.assertEqual({u for _, _, u in combos}, {1, 2, 3, 4})

    def test_http_p50_regression_caught_by_legacy_and_canonical(self):
        sim = a2tail.simulate_scenario(SCENARIO)
        bad = build_samples(SCENARIO, sim)
        for run in bad["runs"]:
            for rec in run["samples"]:
                if rec["workload"] == "http":
                    rec["latency_s"] = 0.2
        result = a2tail.evaluate_samples(SCENARIO, bad)
        self.assertEqual(result["verdict"], "FAIL")
        self.assertGreater(result["canonical_counts"]["FAIL"], 0)
        # A2-2361: the shipped scenario table now carries all 36 latency
        # cells, so the legacy contracts alone also catch this HTTP p50
        # miss (previously only the canonical projection saw it).
        legacy_failed = [row for run in result["runs"]
                         for row in run["contracts"]
                         if row["status"] == "FAIL"]
        self.assertTrue(any(row["metric"] == "p50_s"
                            for row in legacy_failed))
        failed = [row for run in result["runs"]
                  for row in run["canonical_contracts"]
                  if row["status"] == "FAIL"]
        self.assertTrue(any(row["metric"] == "p50_s" for row in failed))
        self.assertTrue(any("enforced ceiling" in row["reason"] for row in failed))


class ContractTests(unittest.TestCase):
    def test_three_value_derivation_matches_a2_2179_conventions(self):
        self.assertEqual(a2tail.compute_ceiling(0.14, 10.0, "s"), 0.16)
        self.assertEqual(a2tail.compute_ceiling(0.25, 10.0, "s"), 0.28)
        self.assertEqual(a2tail.compute_ceiling(0.47, 10.0, "s"), 0.52)
        self.assertEqual(a2tail.compute_floor(4.56, 10.0), 4.1)
        self.assertEqual(a2tail.compute_floor(21.93, 10.0), 19.73)
        with self.assertRaises(a2tail.TailError):
            a2tail.compute_ceiling(1.0, 25.01)
        with self.assertRaises(a2tail.TailError):
            a2tail.compute_floor(1.0, 0.0)

    def test_contract_validation_rejects_bad_bounds(self):
        def mutate(fn):
            doc = copy.deepcopy(SCENARIO["contracts"])
            fn(doc["contracts"])
            return doc
        cases = [
            ("schema", mutate(lambda cs: cs[0].__setitem__("direction", "higher"))),
            ("tol-max", mutate(lambda cs: cs[0].update(
                {"tolerance_pct": 26.0}))),
            ("ceiling-wrong", mutate(lambda cs: cs[0].update(
                {"ceiling": cs[0]["ceiling"] + 0.01}))),
            ("objective-baseline", mutate(lambda cs: cs[0].update(
                {"objective": cs[0]["baseline"]}))),
            ("unqualified", mutate(lambda cs: cs[0].update(
                {"qualified": False}))),
            ("duplicate", mutate(lambda cs: cs[1].update(
                {"name": cs[0]["name"]}))),
            ("floor-wrong", mutate(lambda cs: next(
                c for c in cs if c["direction"] == "higher").update(
                    {"floor": 999.0}))),
            ("mixed-bound", mutate(lambda cs: cs[0].update({"floor": 0.1}))),
        ]
        for label, doc in cases:
            with self.subTest(label=label):
                with self.assertRaises(a2tail.TailError):
                    a2tail.validate_contracts(doc)
        # Missing p99 coverage for users=4 is rejected.
        doc = copy.deepcopy(SCENARIO["contracts"])
        doc["contracts"] = [c for c in doc["contracts"]
                            if c["name"] != "interactive.p99.4user"]
        with self.assertRaisesRegex(a2tail.TailError, "missing required"):
            a2tail.validate_contracts(doc)
        # Lower-bound latency contract may carry an xfail issue; throughput cannot.
        doc = copy.deepcopy(SCENARIO["contracts"])
        doc["contracts"][0]["xfail_issue"] = "A2-TEST"
        a2tail.validate_contracts(doc)
        doc = copy.deepcopy(SCENARIO["contracts"])
        next(c for c in doc["contracts"] if c["direction"] == "higher")["xfail_issue"] = "A2-TEST"
        with self.assertRaisesRegex(a2tail.TailError, "cannot be xfail"):
            a2tail.validate_contracts(doc)


class ModelTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.result = a2tail.simulate_scenario(SCENARIO)

    def test_known_good_simulation_and_invariants(self):
        r = self.result
        self.assertEqual(r["schema"], a2tail.RESULT_SCHEMA)
        self.assertEqual(r["mode"], "sim")
        self.assertEqual(r["verdict"], "PASS")
        self.assertEqual(r["counts"], {"PASS": 4, "FAIL": 0, "SKIP": 0})
        self.assertTrue(r["passed"])
        self.assertEqual([run["users"] for run in r["runs"]], [1, 2, 3, 4])
        p95s = []
        for run in r["runs"]:
            for wname in a2tail.REQUIRED_WORKLOADS:
                m = run["metrics"][wname]
                self.assertGreater(m["count"], 0)
                self.assertGreater(m["throughput_ops_s"], 0.0)
                self.assertEqual(m["incomplete"], 0)
                self.assertLessEqual(m["p50_s"], m["p95_s"])
                self.assertLessEqual(m["p95_s"], m["p99_s"])
                self.assertLessEqual(m["p99_s"], m["max_s"])
            self.assertEqual(run["verdict"], "PASS")
            self.assertEqual(sum(run["interactive_samples_by_user"].values()),
                             run["metrics"]["interactive"]["count"])
            self.assertEqual(len(run["interactive_samples_by_user"]), run["users"])
            p95s.append(run["metrics"]["interactive"]["p95_s"])
            for row in run["contracts"]:
                self.assertEqual(row["status"], "PASS", row)
        self.assertEqual(p95s, sorted(p95s))
        self.assertGreater(p95s[-1], p95s[0])

    def test_full_concurrent_threshold_matrix_across_1_to_4_users(self):
        contracts = a2tail.validate_scenario(SCENARIO)["contracts"]
        self.assertEqual(len(contracts), 48)
        throughput = {(c.workload, c.users): c for c in contracts
                      if c.direction == "higher"}
        self.assertEqual(len(throughput), 12)
        for workload in ("interactive", "http", "fs"):
            for users in (1, 2, 3, 4):
                t = throughput[(workload, users)]
                self.assertGreater(t.objective, t.baseline)
                self.assertGreater(t.baseline, t.bound)
                self.assertEqual(a2tail._eval_contract(t, t.bound)["status"],
                                 "PASS")
                self.assertEqual(
                    a2tail._eval_contract(t, t.bound - 0.01)["status"],
                    "FAIL")
        for run in self.result["runs"]:
            users = run["users"]
            self.assertEqual(run["verdict"], "PASS")
            canonical = {(row["workload"], row["metric"]): row
                         for row in run["canonical_contracts"]}
            self.assertEqual(len(canonical), 9)
            for workload in ("interactive", "http", "fs"):
                m = run["metrics"][workload]
                self.assertEqual(m["incomplete"], 0)
                self.assertGreater(m["throughput_ops_s"], 0.0)
                for metric in ("p50_s", "p95_s", "p99_s"):
                    row = canonical[(workload, metric)]
                    self.assertEqual(row["status"], "PASS")
                    self.assertAlmostEqual(m[metric], row["measured_s"],
                                           places=6)
                    self.assertLessEqual(m[metric], row["ceiling_s"])
                trows = [r for r in run["contracts"]
                         if r["workload"] == workload
                         and r["direction"] == "higher"]
                self.assertEqual(len(trows), 1)
                self.assertEqual(trows[0]["users"], users)
                self.assertEqual(trows[0]["status"], "PASS")
                self.assertGreaterEqual(trows[0]["measured"],
                                        trows[0]["floor"])
                for c in (t for t in contracts
                          if t.workload == workload and t.users == users):
                    row = next(r for r in run["contracts"]
                               if r["name"] == c.name)
                    self.assertEqual(row["status"], "PASS", row)
                    at = a2tail._eval_contract(c, c.bound)
                    self.assertEqual(at["status"], "PASS")
                    if c.direction == "lower":
                        over = a2tail._eval_contract(c, c.bound + 0.01)
                        self.assertEqual(over["status"], "FAIL")
                    else:
                        under = a2tail._eval_contract(c, c.bound - 0.01)
                        self.assertEqual(under["status"], "FAIL")
            self.assertGreater(run["metrics"]["http"]["throughput_bytes_s"],
                               0.0)
            self.assertGreater(
                run["metrics"]["fs"]["throughput_entries_s"], 0.0)

    def test_simulation_is_byte_deterministic(self):
        a = a2tail.simulate_scenario(SCENARIO)
        b = a2tail.simulate_scenario(SCENARIO)
        self.assertEqual(json.dumps(a, sort_keys=True),
                         json.dumps(b, sort_keys=True))
        c = a2tail.simulate_scenario(SCENARIO, seed=2186)
        self.assertNotEqual(a["runs"], c["runs"])

    def test_known_bad_overload_model_fails_contracts(self):
        bad = copy_scenario()
        bad["model"]["fs"]["base_service_s"] = 45.0
        bad["model"]["fs"]["traversal_rate_per_s"] = 2.0
        bad["model"]["http"]["arrival_rate_per_s"] = 35.0
        bad["model"]["http"]["base_service_s"] = 0.3
        result = a2tail.simulate_scenario(bad)
        self.assertEqual(result["verdict"], "FAIL")
        self.assertFalse(result["passed"])
        self.assertGreaterEqual(result["counts"]["FAIL"], 1)
        rows = [row for run in result["runs"] for row in run["contracts"]]
        self.assertTrue(any(row["status"] == "FAIL" for row in rows))

    def test_slightly_worse_model_trips_enforced_ceiling(self):
        bad = copy_scenario()
        bad["model"]["interactive"]["base_service_s"] = 0.17
        bad["model"]["interactive"]["jitter_s"] = 0.05
        result = a2tail.simulate_scenario(bad)
        self.assertEqual(result["verdict"], "FAIL")
        self.assertFalse(result["passed"])
        failed = [row for run in result["runs"] for row in run["contracts"]
                  if row["status"] == "FAIL"]
        self.assertTrue(failed)
        self.assertTrue(any("ceiling" in row["reason"] for row in failed))

    def test_boundary_pass_and_fail_with_three_values(self):
        # Shipped model passes with objective misses noted explicitly.
        rows = self.result["runs"][0]["contracts"]
        row = next(r for r in rows if r["name"] == "interactive.p95.1user")
        self.assertEqual(row["status"], "PASS")
        self.assertFalse(row["objective_met"])
        self.assertLess(row["measured"], row["ceiling"])
        # A direct lower-bound evaluation at exact ceiling passes; +0.01 fails.
        contract = next(c for c in a2tail.validate_scenario(SCENARIO)["contracts"]
                        if c.name == "interactive.p95.1user")
        at_edge = a2tail._eval_contract(contract, contract.bound)
        over = a2tail._eval_contract(contract, contract.bound + 0.01)
        self.assertEqual(at_edge["status"], "PASS")
        self.assertEqual(over["status"], "FAIL")
        self.assertIn("enforced ceiling", over["reason"])
        # Throughput floor exact passes; below floor fails.
        tcontract = next(c for c in a2tail.validate_scenario(SCENARIO)["contracts"]
                         if c.name == "interactive.throughput.4user")
        self.assertEqual(a2tail._eval_contract(tcontract, tcontract.bound)["status"],
                         "PASS")
        below = a2tail._eval_contract(tcontract, tcontract.bound - 0.01)
        self.assertEqual(below["status"], "FAIL")
        self.assertIn("enforced floor", below["reason"])

    def test_xfail_bounded_by_baseline(self):
        contract = next(c for c in a2tail.validate_scenario(SCENARIO)["contracts"]
                        if c.name == "interactive.p95.1user")
        xfail_contract = a2tail.Contract(
            name=contract.name, kind=contract.kind, unit=contract.unit,
            direction=contract.direction, workload=contract.workload,
            metric=contract.metric, users=contract.users,
            objective=contract.objective, baseline=contract.baseline,
            tolerance_pct=contract.tolerance_pct, bound=contract.bound,
            qualified=contract.qualified, qualified_by=contract.qualified_by,
            source=contract.source, xfail_issue="A2-2085")
        mid = a2tail._eval_contract(xfail_contract, contract.baseline)
        self.assertEqual(mid["status"], "XFAIL")
        over = a2tail._eval_contract(xfail_contract, contract.baseline + 0.01)
        self.assertEqual(over["status"], "FAIL")
        low = a2tail._eval_contract(xfail_contract, contract.objective)
        self.assertEqual(low["status"], "PASS")


class SampleTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.sim = a2tail.simulate_scenario(SCENARIO)
        cls.good = build_samples(SCENARIO, cls.sim)

    def test_known_good_samples_pass(self):
        result = a2tail.evaluate_samples(SCENARIO, self.good)
        self.assertEqual(result["mode"], "samples")
        self.assertEqual(result["target"], "MAME 0.285 / ROCK test fixture")
        self.assertEqual(result["verdict"], "PASS")
        self.assertTrue(result["passed"])
        self.assertEqual(result["counts"], {"PASS": 4, "FAIL": 0, "SKIP": 0})
        for run in result["runs"]:
            self.assertEqual(run["verdict"], "PASS")
            for wname in a2tail.REQUIRED_WORKLOADS:
                self.assertGreater(run["metrics"][wname]["count"], 0)

    def test_known_bad_sample_latency_fails(self):
        bad = copy.deepcopy(self.good)
        run1 = bad["runs"][0]
        # Push 10 interactive latency samples above the p95 ceiling.
        changed = 0
        for rec in run1["samples"]:
            if rec["workload"] == "interactive":
                rec["latency_s"] = 2.0
                changed += 1
                if changed == 10:
                    break
        result = a2tail.evaluate_samples(SCENARIO, bad)
        self.assertEqual(result["verdict"], "FAIL")
        self.assertFalse(result["passed"])
        self.assertEqual(result["runs"][0]["verdict"], "FAIL")
        failed = [r for r in result["runs"][0]["contracts"]
                  if r["status"] == "FAIL"]
        self.assertTrue(failed)
        self.assertIn("enforced ceiling", failed[0]["reason"])

    def test_known_bad_sample_throughput_floor_fails(self):
        bad = copy.deepcopy(self.good)
        run1 = bad["runs"][0]
        # Keep latency good but reduce sample count so throughput falls below floor.
        keep = {"interactive": 5, "http": 5, "fs": 1}
        counts = {w: 0 for w in keep}
        new_samples = []
        for rec in run1["samples"]:
            w = rec["workload"]
            if counts[w] < keep[w]:
                new_samples.append(rec)
                counts[w] += 1
        # Keep per-user coverage for interactive (one user only in users=1).
        run1["samples"] = new_samples
        result = a2tail.evaluate_samples(SCENARIO, bad)
        self.assertEqual(result["verdict"], "FAIL")
        self.assertFalse(result["passed"])
        reasons = " ".join(r["reason"] for r in result["runs"][0]["contracts"]
                           if r["status"] == "FAIL")
        self.assertIn("enforced floor", reasons)

    def test_skip_is_never_pass(self):
        # 1) complete=false with otherwise-good runs.
        incomplete = copy.deepcopy(self.good)
        incomplete["complete"] = False
        incomplete["skip_reason"] = "MAME not available in CI"
        r_inc = a2tail.evaluate_samples(SCENARIO, incomplete)
        self.assertEqual(r_inc["verdict"], "SKIP")
        self.assertFalse(r_inc["passed"])
        self.assertEqual(r_inc["counts"]["PASS"], 0)
        self.assertTrue(all(run["verdict"] == "SKIP" for run in r_inc["runs"]))

        # 2) missing required user counts.
        partial = copy.deepcopy(self.good)
        partial["runs"] = [r for r in partial["runs"] if r["users"] in (1, 2)]
        r_part = a2tail.evaluate_samples(SCENARIO, partial)
        self.assertEqual(r_part["verdict"], "SKIP")
        self.assertFalse(r_part["passed"])
        self.assertEqual(r_part["counts"]["PASS"], 2)
        self.assertEqual(r_part["counts"]["SKIP"], 2)

        # 3) an individual run marked skipped.
        skipped_run = copy.deepcopy(self.good)
        skipped_run["runs"][2] = {"users": 3, "skipped": True,
                                  "skip_reason": "3-user boot skipped"}
        r_skip = a2tail.evaluate_samples(SCENARIO, skipped_run)
        self.assertEqual(r_skip["verdict"], "SKIP")
        self.assertFalse(r_skip["passed"])
        self.assertEqual(r_skip["runs"][2]["verdict"], "SKIP")
        self.assertIn("SKIP != PASS", r_skip["runs"][2]["reasons"][0])

        # 4) required workload declared skipped (even if records remain).
        skipped_wl = copy.deepcopy(self.good)
        skipped_wl["runs"][3]["skipped_workloads"] = ["fs"]
        r_wl = a2tail.evaluate_samples(SCENARIO, skipped_wl)
        self.assertEqual(r_wl["verdict"], "SKIP")
        self.assertFalse(r_wl["passed"])
        fs_rows = [r for r in r_wl["runs"][3]["contracts"]
                   if r["workload"] == "fs"]
        self.assertTrue(fs_rows)
        self.assertTrue(all(r["status"] == "SKIP" for r in fs_rows))

        # 5) missing interactive user in a multi-user run.
        missing_user = copy.deepcopy(self.good)
        run2 = next(r for r in missing_user["runs"] if r["users"] == 2)
        run2["samples"] = [s for s in run2["samples"]
                           if not (s["workload"] == "interactive" and s["user"] == 1)]
        r_mu = a2tail.evaluate_samples(SCENARIO, missing_user)
        self.assertEqual(r_mu["verdict"], "SKIP")
        self.assertFalse(r_mu["passed"])
        self.assertEqual(r_mu["runs"][1]["verdict"], "SKIP")

    def test_failed_sample_is_fail_not_skip_or_pass(self):
        bad = copy.deepcopy(self.good)
        for rec in bad["runs"][0]["samples"]:
            if rec["workload"] == "http":
                rec["ok"] = False
                break
        result = a2tail.evaluate_samples(SCENARIO, bad)
        self.assertEqual(result["verdict"], "FAIL")
        self.assertFalse(result["passed"])
        self.assertEqual(result["runs"][0]["verdict"], "FAIL")

    def test_sample_document_validation_errors(self):
        bad_schema = copy.deepcopy(self.good)
        bad_schema["schema"] = "wrong"
        with self.assertRaisesRegex(a2tail.TailError, "samples.schema"):
            a2tail.evaluate_samples(SCENARIO, bad_schema)
        bad_scenario = copy.deepcopy(self.good)
        bad_scenario["scenario"] = "other"
        with self.assertRaisesRegex(a2tail.TailError, "samples.scenario"):
            a2tail.evaluate_samples(SCENARIO, bad_scenario)
        for label, mutate in [
            ("negative-latency", lambda d: d["runs"][0]["samples"][0].update(
                {"latency_s": -0.1})),
            ("zero-latency", lambda d: d["runs"][0]["samples"][0].update(
                {"latency_s": 0})),
            ("bool-seq", lambda d: d["runs"][0]["samples"][0].update(
                {"seq": True})),
            ("bad-workload", lambda d: d["runs"][0]["samples"][0].update(
                {"workload": "bogus"})),
            ("bad-user", lambda d: next(
                s for s in d["runs"][0]["samples"]
                if s["workload"] == "interactive").update({"user": 1})),
            ("http-user", lambda d: next(
                s for s in d["runs"][0]["samples"]
                if s["workload"] == "http").update({"user": 0})),
            ("duplicate-run", lambda d: d["runs"].append(
                copy.deepcopy(d["runs"][0]))),
            ("seq-dup", lambda d: [s for s in d["runs"][0]["samples"]
                                   if s["workload"] == "interactive" and
                                   s["user"] == 0][1].update({"seq": 1})),
        ]:
            with self.subTest(label=label):
                doc = copy.deepcopy(self.good)
                mutate(doc)
                with self.assertRaises(a2tail.TailError):
                    a2tail.evaluate_samples(SCENARIO, doc)
        # Wrong sequence order (decreasing) rejected.
        doc = copy.deepcopy(self.good)
        inter = [s for s in doc["runs"][0]["samples"]
                 if s["workload"] == "interactive" and s["user"] == 0]
        inter[1]["seq"] = inter[0]["seq"]
        with self.assertRaises(a2tail.TailError):
            a2tail.evaluate_samples(SCENARIO, doc)

    def test_skipped_workload_without_list_still_skip(self):
        # Physically absent FS samples without skipped_workloads -> SKIP, not PASS.
        doc = copy.deepcopy(self.good)
        doc["runs"][0]["samples"] = [
            s for s in doc["runs"][0]["samples"] if s["workload"] != "fs"]
        result = a2tail.evaluate_samples(SCENARIO, doc)
        self.assertEqual(result["verdict"], "SKIP")
        self.assertFalse(result["passed"])


class CliTests(unittest.TestCase):
    def test_validate_and_self_test_cli(self):
        p = run_cli("--validate")
        self.assertEqual(p.returncode, 0, p.stderr)
        doc = json.loads(p.stdout)
        self.assertTrue(doc["valid"])
        self.assertEqual(doc["contracts"], 48)
        self.assertEqual(doc["canonical_contracts"], 36)
        self.assertEqual(doc["canonical_schema"], "a2-perf-contracts-v1")
        self.assertTrue(doc["mame_rock_required"])
        p = run_cli("--self-test")
        self.assertEqual(p.returncode, 0, p.stderr)
        self.assertIn("a2tail: SELF-TEST PASS", p.stdout)
        self.assertIn("known-good", p.stdout)
        self.assertIn("known-bad", p.stdout)
        self.assertIn("SKIP is never PASS", p.stdout)

    def test_sim_cli_deterministic_and_exit_codes(self):
        a = run_cli("--sim")
        b = run_cli("--sim")
        self.assertEqual(a.returncode, 0, a.stderr)
        self.assertEqual(b.returncode, 0, b.stderr)
        self.assertEqual(a.stdout, b.stdout)
        self.assertEqual(a.stderr, "")
        data = json.loads(a.stdout)
        self.assertEqual(data["verdict"], "PASS")
        self.assertTrue(data["passed"])
        # Seed override is deterministic and changes metrics; fixed contract
        # baselines may legitimately fail for a non-baseline seed.
        c = run_cli("--sim", "--seed", "2186")
        d = run_cli("--sim", "--seed", "2186")
        self.assertEqual(c.returncode, d.returncode)
        self.assertIn(c.returncode, (0, 1), c.stderr)
        self.assertEqual(c.stdout, d.stdout)
        self.assertNotEqual(json.loads(c.stdout)["runs"], data["runs"])

    def test_known_bad_cli_fails_with_exit_1(self):
        doc = copy_scenario()
        doc["model"]["interactive"]["base_service_s"] = 0.17
        doc["model"]["interactive"]["jitter_s"] = 0.05
        with tempfile.TemporaryDirectory(prefix="a2tail-bad-") as td:
            path = Path(td) / "bad.json"
            path.write_text(json.dumps(doc), encoding="utf-8")
            p = run_cli("--scenario", str(path), "--sim")
            self.assertEqual(p.returncode, 1, p.stderr)
            data = json.loads(p.stdout)
            self.assertEqual(data["verdict"], "FAIL")
            self.assertFalse(data["passed"])

    def test_samples_cli_pass_fail_skip_and_error_codes(self):
        sim = a2tail.simulate_scenario(SCENARIO)
        good = build_samples(SCENARIO, sim)
        with tempfile.TemporaryDirectory(prefix="a2tail-samples-") as td:
            tdp = Path(td)
            good_path = tdp / "good.json"
            good_path.write_text(json.dumps(good), encoding="utf-8")
            p = run_cli("--samples", str(good_path))
            self.assertEqual(p.returncode, 0, p.stderr)
            self.assertEqual(json.loads(p.stdout)["verdict"], "PASS")

            bad = copy.deepcopy(good)
            for rec in bad["runs"][0]["samples"]:
                if rec["workload"] == "interactive":
                    rec["latency_s"] = 2.0
            bad_path = tdp / "bad.json"
            bad_path.write_text(json.dumps(bad), encoding="utf-8")
            p = run_cli("--samples", str(bad_path))
            self.assertEqual(p.returncode, 1, p.stderr)
            self.assertEqual(json.loads(p.stdout)["verdict"], "FAIL")

            skip = copy.deepcopy(good)
            skip["complete"] = False
            skip["skip_reason"] = "TAIL-SKIP no MAME target"
            skip_path = tdp / "skip.json"
            skip_path.write_text(json.dumps(skip), encoding="utf-8")
            p = run_cli("--samples", str(skip_path))
            self.assertEqual(p.returncode, 3, p.stderr)
            self.assertEqual(json.loads(p.stdout)["verdict"], "SKIP")
            self.assertFalse(json.loads(p.stdout)["passed"])

            malformed = tdp / "malformed.json"
            malformed.write_text("{not json", encoding="utf-8")
            p = run_cli("--samples", str(malformed))
            self.assertEqual(p.returncode, 2)
            self.assertTrue(p.stderr.startswith("a2tail: "))

            bad_scenario = copy_scenario()
            bad_scenario["schema"] = "nope"
            bad_scenario_path = tdp / "bad-scenario.json"
            bad_scenario_path.write_text(json.dumps(bad_scenario), encoding="utf-8")
            p = run_cli("--scenario", str(bad_scenario_path), "--sim")
            self.assertEqual(p.returncode, 2)
            self.assertTrue(p.stderr.startswith("a2tail: "))

    def test_scenario_argument_required_file_errors(self):
        with tempfile.TemporaryDirectory(prefix="a2tail-sc2-") as td:
            bad = Path(td) / "bad.json"
            bad.write_text("{not json", encoding="utf-8")
            p = run_cli("--scenario", str(bad), "--validate")
            self.assertEqual(p.returncode, 2)
            self.assertTrue(p.stderr.startswith("a2tail: "))
            p = run_cli("--scenario", "/nonexistent/a2tail.json", "--validate")
            self.assertEqual(p.returncode, 2)


class HygieneTests(unittest.TestCase):
    def test_stdlib_only_imports_and_no_network(self):
        tree = ast.parse(TOOL_PATH.read_text(encoding="utf-8"))
        imports = set()
        for node in ast.walk(tree):
            if isinstance(node, ast.Import):
                imports.update(alias.name.split(".")[0] for alias in node.names)
            elif isinstance(node, ast.ImportFrom):
                if node.module:
                    imports.add(node.module.split(".")[0])
        self.assertEqual(imports, {
            "__future__", "argparse", "importlib", "json", "math", "random",
            "sys", "collections", "dataclasses", "pathlib", "typing",
        })
        for forbidden in ("socket", "ssl", "urllib", "http", "subprocess",
                          "hashlib", "hmac", "ctypes"):
            self.assertNotIn(forbidden, imports)
        text = TOOL_PATH.read_text(encoding="utf-8")
        self.assertNotIn("__import__", text)
        self.assertNotIn("eval(", text)
        self.assertNotIn("exec(", text)

    def test_scenario_contains_mame_rock_spec_and_three_values(self):
        text = SCENARIO_PATH.read_text(encoding="utf-8")
        self.assertIn("TAIL-SKIP", text)
        self.assertIn("TAIL-INTERACTIVE-START", text)
        self.assertIn("TAIL-HTTP-START", text)
        self.assertIn("TAIL-FS-START", text)
        self.assertIn("a2-tail-mame-rock-spec-v1", text)
        for c in SCENARIO["contracts"]["contracts"]:
            self.assertTrue(c["qualified"])
            self.assertTrue(c["qualified_by"])
            self.assertTrue(c["source"])
            if c["direction"] == "lower":
                self.assertLess(c["objective"], c["baseline"])
                self.assertLess(c["baseline"], c["ceiling"])
                self.assertEqual(c["ceiling"],
                                 a2tail.compute_ceiling(c["baseline"],
                                                        c["tolerance_pct"], "s"))
            else:
                self.assertGreater(c["objective"], c["baseline"])
                self.assertGreater(c["baseline"], c["floor"])
                self.assertEqual(c["floor"],
                                 a2tail.compute_floor(c["baseline"],
                                                      c["tolerance_pct"],
                                                      c["unit"]))

    def test_default_scenario_path_resolves(self):
        self.assertEqual(Path(a2tail.default_scenario_path()), SCENARIO_PATH)



def build_form_samples(doc, result):
    """Turn a passing form-scenario simulation into form-tagged samples."""
    form_names = [f["name"] for f in doc["interactive_forms"]]
    runs = []
    for run in result["runs"]:
        users = run["users"]
        metrics = run["metrics"]
        forms = run["form_metrics"]
        window_s = run["window_s"]
        samples = []
        im = metrics["interactive"]
        for i in range(im["count"]):
            user = i % users
            form = form_names[i % len(form_names)]
            samples.append({
                "workload": "interactive", "user": user,
                "form": form, "seq": (i // users) + 1,
                "arrival_s": round(i * 1.0, 6),
                "latency_s": forms[form]["p50_s"], "bytes": 0,
                "entries": 0, "ok": True,
            })
        hm = metrics["http"]
        for i in range(hm["count"]):
            samples.append({
                "workload": "http", "seq": i + 1,
                "arrival_s": round(i * window_s / hm["count"], 6),
                "latency_s": hm["p50_s"],
                "bytes": hm["bytes"] // hm["count"] if hm["count"] else 0,
                "entries": 0, "ok": True,
            })
        fm = metrics["fs"]
        for i in range(fm["count"]):
            samples.append({
                "workload": "fs", "seq": i + 1,
                "arrival_s": round(i * window_s / fm["count"], 6),
                "latency_s": fm["p50_s"], "bytes": 0,
                "entries": fm["entries"] // fm["count"] if fm["count"] else 0,
                "ok": True,
            })
        runs.append({"users": users, "window_s": window_s,
                     "samples": samples})
    return {
        "schema": a2tail.SAMPLES_SCHEMA,
        "scenario": doc["name"],
        "target": "MAME 0.285 / ROCK forms fixture",
        "complete": True,
        "runs": runs,
    }


class InteractiveFormTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.validation = a2tail.validate_scenario(FORMS_SCENARIO)
        cls.result = a2tail.simulate_scenario(FORMS_SCENARIO)

    def test_forms_scenario_and_dogfood_conventions(self):
        v = self.validation
        self.assertEqual(FORMS_SCENARIO["name"],
                         "workstation-concurrency-tail-forms-v1")
        self.assertEqual(v["seed"], 2208)
        self.assertEqual(len(v["forms"]), 8)
        self.assertEqual(len(v["contracts"]), 31)
        forms = FORMS_SCENARIO["interactive_forms"]
        commands = [f["name"] for f in forms]
        self.assertIn("ls -al /", commands)
        flags = {flag for f in forms for flag in f["flags"]}
        for flag in ("-a", "-l", "-al", "-d", "-C", "-R", "-s"):
            self.assertIn(flag, flags)
        self.assertGreaterEqual(len({cmd.split()[0] for cmd in commands}), 3)
        # Each form has an explicit p95 ceiling at 4 users and follows the
        # canonical A2-2179 / os-dogfood-score.py three-value convention.
        canonical = json.loads(
            (ROOT / "scripts" / "perf-contracts.json").read_text(encoding="utf-8"))
        canonical_by_name = {c["name"]: c for c in canonical["contracts"]}
        for f in forms:
            rows = [c for c in v["contracts"]
                    if c.form == f["name"] and c.metric == "p95_s"
                    and c.users == 4]
            self.assertEqual(len(rows), 1, f["name"])
            c = rows[0]
            self.assertLess(c.objective, c.baseline)
            self.assertLess(c.baseline, c.bound)
            self.assertLessEqual(c.tolerance_pct, 25.0)
            self.assertEqual(c.bound,
                             a2tail.compute_ceiling(c.baseline,
                                                    c.tolerance_pct, "s"))
            if f.get("dogfood_contract"):
                self.assertIn(f["dogfood_contract"], canonical_by_name)
        mr = FORMS_SCENARIO["mame_rock"]
        self.assertEqual(mr["sampling"]["interactive_forms"], commands)
        self.assertIn("ls -al /", mr["commands"]["interactive"])
        for f in forms:
            self.assertIn(f["name"], mr["commands"]["interactive"])
            self.assertTrue(f["flags"])
            for flag in f["flags"]:
                self.assertIn(flag, f["name"].split())

    def test_form_validation_rejections(self):
        def bad(mutate):
            doc = copy.deepcopy(FORMS_SCENARIO)
            mutate(doc)
            with self.assertRaises(a2tail.TailError):
                a2tail.validate_scenario(doc)
        cases = {
            "empty-forms": lambda d: d.__setitem__("interactive_forms", []),
            "duplicate-form": lambda d: d["interactive_forms"][1].__setitem__(
                "name", d["interactive_forms"][0]["name"]),
            "flag-not-in-command": lambda d: d["interactive_forms"][0].__setitem__(
                "flags", ["-z"]),
            "non-option-flag": lambda d: d["interactive_forms"][0].__setitem__(
                "flags", ["a"]),
            "one-form": lambda d: d.__setitem__(
                "interactive_forms", d["interactive_forms"][:1]),
            "one-distinct-flag": lambda d: (
                d["interactive_forms"].__setitem__(
                    slice(None),
                    [{"name": "ls -l /", "flags": ["-l"],
                      "base_service_s": 0.1, "jitter_s": 0.01},
                     {"name": "wc -l /etc/motd", "flags": ["-l"],
                      "base_service_s": 0.1, "jitter_s": 0.01}])),
            "zero-service": lambda d: d["interactive_forms"][0].__setitem__(
                "base_service_s", 0),
            "negative-jitter": lambda d: d["interactive_forms"][0].__setitem__(
                "jitter_s", -0.01),
            "form-extra-key": lambda d: d["interactive_forms"][0].__setitem__(
                "bogus", 1),
            "missing-form-ceiling": lambda d: d["contracts"].__setitem__(
                "contracts",
                [c for c in d["contracts"]["contracts"]
                 if not (c.get("form") == "ls -al /")]),
            "unknown-form-contract": lambda d: d["contracts"]["contracts"].append(
                dict(next(c for c in d["contracts"]["contracts"]
                          if c.get("form")), name="bogus",
                     form="not-a-form", qualified=True,
                     qualified_by="test", source="test")),
        }
        for label, mutate in cases.items():
            with self.subTest(label=label):
                bad(mutate)
        # A form contract must be an interactive lower-bound latency contract.
        base_form = next(c for c in FORMS_SCENARIO["contracts"]["contracts"]
                         if c.get("form"))
        for label, change in [
            ("wrong-workload", {"workload": "http"}),
            ("wrong-metric", {"metric": "throughput_ops_s",
                              "direction": "higher", "unit": "ops/s",
                              "floor": 1.0, "objective": 2.0,
                              "baseline": 1.5}),
            ("wrong-unit", {"unit": "cycles"}),
        ]:
            with self.subTest(label=label):
                doc = copy.deepcopy(FORMS_SCENARIO["contracts"])
                c = next(x for x in doc["contracts"] if x.get("form"))
                c.update(change)
                with self.assertRaises(a2tail.TailError):
                    a2tail.validate_contracts(
                        doc, "contracts",
                        form_names=[f["name"] for f in
                                    FORMS_SCENARIO["interactive_forms"]])

    def test_form_simulation_metrics_and_contracts(self):
        r = self.result
        self.assertEqual(r["verdict"], "PASS")
        self.assertTrue(r["passed"])
        self.assertEqual(r["counts"], {"PASS": 4, "FAIL": 0, "SKIP": 0})
        form_names = [f["name"] for f in FORMS_SCENARIO["interactive_forms"]]
        for run in r["runs"]:
            self.assertEqual(set(run["form_metrics"]), set(form_names))
            self.assertEqual(set(run["interactive_samples_by_form"]),
                             set(form_names))
            self.assertEqual(sum(run["interactive_samples_by_form"].values()),
                             run["metrics"]["interactive"]["count"])
            for name, fm in run["form_metrics"].items():
                self.assertGreater(fm["count"], 0, name)
                self.assertGreater(fm["throughput_ops_s"], 0.0, name)
                self.assertEqual(fm["incomplete"], 0, name)
                self.assertLessEqual(fm["p50_s"], fm["p95_s"], name)
                self.assertLessEqual(fm["p95_s"], fm["p99_s"], name)
                self.assertLessEqual(fm["p99_s"], fm["max_s"], name)
            for row in run["contracts"]:
                self.assertEqual(row["status"], "PASS", row)
                if row["name"].startswith("form."):
                    self.assertIn(row["form"], form_names)
        # Form rows carry the selector and explicit ceiling; users 1..3 have
        # the 5 generic rows and users=4 has 16 (8 generic + 8 form ceilings).
        self.assertEqual(len(r["runs"][0]["contracts"]), 5)
        self.assertEqual(len(r["runs"][3]["contracts"]), 16)
        form_rows = [row for row in r["runs"][3]["contracts"]
                     if row.get("form")]
        self.assertEqual(len(form_rows), 8)
        self.assertTrue(all("ceiling" in row for row in form_rows))

    def test_slow_form_trips_explicit_form_ceiling(self):
        bad = copy.deepcopy(FORMS_SCENARIO)
        target = "ls -al /"
        form = next(f for f in bad["interactive_forms"]
                    if f["name"] == target)
        form["base_service_s"] = 0.9
        form["jitter_s"] = 0.0
        result = a2tail.simulate_scenario(bad)
        self.assertEqual(result["verdict"], "FAIL")
        self.assertFalse(result["passed"])
        rows = [row for run in result["runs"] for row in run["contracts"]
                if row.get("form") == target and row["status"] == "FAIL"]
        self.assertTrue(rows)
        self.assertTrue(any("enforced ceiling" in row["reason"]
                            for row in rows))

    def test_form_contract_boundary(self):
        contract = next(c for c in self.validation["contracts"]
                        if c.form == "ls -al /")
        at_edge = a2tail._eval_contract(contract, contract.bound)
        over = a2tail._eval_contract(contract, contract.bound + 0.01)
        self.assertEqual(at_edge["status"], "PASS")
        self.assertEqual(at_edge["form"], "ls -al /")
        self.assertEqual(over["status"], "FAIL")
        self.assertIn("enforced ceiling", over["reason"])

    def test_form_samples_pass_and_missing_form_is_skip(self):
        good = build_form_samples(FORMS_SCENARIO, self.result)
        result = a2tail.evaluate_samples(FORMS_SCENARIO, good)
        self.assertEqual(result["verdict"], "PASS")
        self.assertTrue(result["passed"])
        self.assertEqual(result["counts"], {"PASS": 4, "FAIL": 0, "SKIP": 0})
        for run in result["runs"]:
            self.assertEqual(len(run["form_metrics"]), 8)
            for fm in run["form_metrics"].values():
                self.assertGreater(fm["count"], 0)

        missing = copy.deepcopy(good)
        run4 = next(r for r in missing["runs"] if r["users"] == 4)
        # Relabel one form's probes so total interactive throughput stays in
        # bounds but the form's own samples are absent; the result must SKIP,
        # never PASS and never mask the missing form as a generic FAIL.
        for s in run4["samples"]:
            if s["workload"] == "interactive" and s.get("form") == "ls -al /":
                s["form"] = "ls -a /"
        r_missing = a2tail.evaluate_samples(FORMS_SCENARIO, missing)
        self.assertEqual(r_missing["verdict"], "SKIP")
        self.assertFalse(r_missing["passed"])
        self.assertEqual(r_missing["runs"][3]["verdict"], "SKIP")
        form_rows = [r for r in r_missing["runs"][3]["contracts"]
                     if r.get("form") == "ls -al /"]
        self.assertTrue(form_rows)
        self.assertTrue(all(r["status"] == "SKIP" for r in form_rows))

        # Form selection on measured interactive samples is strict.
        no_form = copy.deepcopy(good)
        rec = next(s for s in no_form["runs"][0]["samples"]
                   if s["workload"] == "interactive")
        rec.pop("form")
        with self.assertRaises(a2tail.TailError):
            a2tail.evaluate_samples(FORMS_SCENARIO, no_form)
        unknown = copy.deepcopy(good)
        rec = next(s for s in unknown["runs"][0]["samples"]
                   if s["workload"] == "interactive")
        rec["form"] = "ls --bogus /"
        with self.assertRaises(a2tail.TailError):
            a2tail.evaluate_samples(FORMS_SCENARIO, unknown)
        wrong_wl = copy.deepcopy(good)
        rec = next(s for s in wrong_wl["runs"][0]["samples"]
                   if s["workload"] == "http")
        rec["form"] = "ls -al /"
        with self.assertRaises(a2tail.TailError):
            a2tail.evaluate_samples(FORMS_SCENARIO, wrong_wl)

    def test_form_cli_validate_selftest_determinism(self):
        p = run_cli("--scenario", str(FORMS_SCENARIO_PATH), "--validate")
        self.assertEqual(p.returncode, 0, p.stderr)
        doc = json.loads(p.stdout)
        self.assertEqual(doc["forms"], 8)
        self.assertEqual(doc["form_contracts"], 8)
        self.assertEqual(doc["contracts"], 31)
        p = run_cli("--scenario", str(FORMS_SCENARIO_PATH), "--self-test")
        self.assertEqual(p.returncode, 0, p.stderr)
        self.assertIn("a2tail: SELF-TEST PASS (24 checks)", p.stdout)
        self.assertIn("known-bad slow interactive form", p.stdout)
        a = run_cli("--scenario", str(FORMS_SCENARIO_PATH), "--sim")
        b = run_cli("--scenario", str(FORMS_SCENARIO_PATH), "--sim")
        self.assertEqual(a.returncode, 0, a.stderr)
        self.assertEqual(a.stdout, b.stdout)
        data = json.loads(a.stdout)
        self.assertEqual(data["verdict"], "PASS")
        self.assertIn("form_metrics", data["runs"][0])
        self.assertEqual(set(data["runs"][0]["form_metrics"]),
                         {f["name"] for f in FORMS_SCENARIO["interactive_forms"]})
        bad = copy.deepcopy(FORMS_SCENARIO)
        next(f for f in bad["interactive_forms"]
             if f["name"] == "ls -al /")["base_service_s"] = 0.9
        with tempfile.TemporaryDirectory(prefix="a2tail-forms-") as td:
            bp = Path(td) / "bad-forms.json"
            bp.write_text(json.dumps(bad), encoding="utf-8")
            p = run_cli("--scenario", str(bp), "--sim")
            self.assertEqual(p.returncode, 1, p.stderr)
            data = json.loads(p.stdout)
            self.assertEqual(data["verdict"], "FAIL")
            self.assertFalse(data["passed"])



if __name__ == "__main__":
    unittest.main(verbosity=2)
