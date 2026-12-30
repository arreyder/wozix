#!/usr/bin/env python3
"""A2-2203 HOST tests for the workstation tail-latency canonical projection.

The A2-2185 harness in ``tools/a2tail.py`` reports p50/p95/p99 latency for
interactive, HTTP and FS workloads across 1..4 users, but its legacy contract
table used a private schema (``a2-tail-contracts-v1``).  This suite verifies
the A2-2203 delta: a separate ``a2-perf-contracts-v1`` table in
``tests/perf/workstation-tail-contracts.json`` covering all 36 latency cells,
validated and ceiling-checked through ``scripts/os-dogfood-score.py``
(``validate_contract_doc`` / ``compute_ceiling``), with no overlap with the
A2-2195 ratchet table or A2-2193.

HOST only: no MAME, Docker, serial device, network, or guest files.  All
mutations happen in memory or a private TemporaryDirectory; the repo files
are read-only.
"""
import ast
import contextlib
import copy
import importlib.util
import io
import json
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
TOOL_PATH = ROOT / "tools" / "a2tail.py"
SCORER_PATH = ROOT / "scripts" / "os-dogfood-score.py"
SCENARIO_PATH = ROOT / "tests" / "perf" / "workstation-tail-latency.json"
CANONICAL_PATH = ROOT / "tests" / "perf" / "workstation-tail-contracts.json"

sys.dont_write_bytecode = True


def _load(name, path):
    spec = importlib.util.spec_from_file_location(name, str(path))
    mod = importlib.util.module_from_spec(spec)
    sys.modules[spec.name] = mod
    spec.loader.exec_module(mod)
    return mod


a2tail = _load("a2_2203_a2tail", TOOL_PATH)
SCORER = _load("a2_2203_scorer", SCORER_PATH)
SCENARIO_DOC = json.loads(SCENARIO_PATH.read_text(encoding="utf-8"))
CANONICAL_DOC = json.loads(CANONICAL_PATH.read_text(encoding="utf-8"))
CANONICAL = a2tail.validate_canonical_contracts(
    CANONICAL_DOC, scenario_name=SCENARIO_DOC["name"], quantum_hz=60)
GOOD_SIM = a2tail.simulate_scenario(SCENARIO_DOC)

checks = []


def ck(cond, what):
    checks.append((bool(cond), what))


def expect_tail_error(fn, what):
    try:
        fn()
    except a2tail.TailError:
        ck(True, what)
    except Exception as exc:  # noqa: BLE001 - report wrong exception type
        ck(False, "%s (got %s: %s)" % (what, type(exc).__name__, exc))
    else:
        ck(False, "%s (accepted invalid input)" % what)


def mutated(fn):
    doc = copy.deepcopy(CANONICAL_DOC)
    fn(doc)
    return doc


def build_samples(sim):
    runs = []
    for run in sim["runs"]:
        users = run["users"]
        metrics = run["metrics"]
        window_s = run["window_s"]
        samples = []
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
        "scenario": SCENARIO_DOC["name"],
        "target": "A2-2203 canonical HOST fixture",
        "complete": True,
        "runs": runs,
    }


# ---------------------------------------------------------------------------
# Canonical schema reuse and closed coverage

ck(CANONICAL_DOC["schema"] == "a2-perf-contracts-v1",
   "canonical table declares schema a2-perf-contracts-v1")
ck(CANONICAL_DOC["max_tolerance_pct"] == 25.0,
   "canonical table max_tolerance_pct is 25.0")
ck(CANONICAL_DOC["model_quantum_hz"] == 60,
   "canonical table documents 60 Hz cycle timebase")
ck(CANONICAL_DOC["scenario"] == SCENARIO_DOC["name"],
   "canonical table binds shipped scenario name")
ck(len(CANONICAL_DOC["contracts"]) == 36,
   "canonical table has 36 latency contracts")
ck(len(a2tail.validate_canonical_contracts(
    CANONICAL_DOC, scenario_name=SCENARIO_DOC["name"], quantum_hz=60)) == 36,
   "a2tail canonical validator returns all 36 contracts")
ck(SCORER.validate_contract_doc(CANONICAL_DOC) == [],
   "scripts/os-dogfood-score.py validate_contract_doc accepts canonical table")
ck(Path(a2tail._load_canonical_scorer().__file__).resolve() ==
   SCORER_PATH.resolve(),
   "a2tail loads the repository os-dogfood scorer as validation authority")
ck(a2tail.CANONICAL_SCORER_PATH.resolve() == SCORER_PATH.resolve(),
   "a2tail canonical scorer path points at scripts/os-dogfood-score.py")

required = {"name", "kind", "unit", "objective", "baseline", "tolerance_pct",
            "ceiling", "qualified", "qualified_by", "source", "direction",
            "workload", "metric", "users"}
combos = set()
canonical_ok = True
for raw in CANONICAL_DOC["contracts"]:
    if not required.issubset(raw):
        canonical_ok = False
        continue
    name = raw["name"]
    workload = raw["workload"]
    metric = raw["metric"]
    users = raw["users"]
    combos.add((workload, metric, users))
    if raw["kind"] != "rock-perf-guardrail":
        canonical_ok = False
    if raw["unit"] != "cycles":
        canonical_ok = False
    if not name.startswith("rock:"):
        canonical_ok = False
    if raw["direction"] != "lower":
        canonical_ok = False
    if raw["qualified"] is not True:
        canonical_ok = False
    if not raw["qualified_by"] or not raw["source"]:
        canonical_ok = False
    if raw["tolerance_pct"] != 10.0 or raw["tolerance_pct"] > 25.0:
        canonical_ok = False
    for field in ("objective", "baseline", "ceiling"):
        val = raw[field]
        if isinstance(val, bool) or not isinstance(val, int) or val <= 0:
            canonical_ok = False
    if not (isinstance(raw["objective"], int) and
            isinstance(raw["baseline"], int) and
            isinstance(raw["ceiling"], int) and
            raw["objective"] < raw["baseline"] < raw["ceiling"]):
        canonical_ok = False
    if raw["ceiling"] != SCORER.compute_ceiling(
            raw["baseline"], raw["tolerance_pct"], "cycles"):
        canonical_ok = False
    expected_name = "rock:workstation-tail.%s.%s.%duser" % (
        workload, metric, users)
    if name != expected_name:
        canonical_ok = False
    if "xfail_issue" in raw or "recorded_real_s" in raw or "recorded_emu_s" in raw:
        canonical_ok = False
ck(canonical_ok, "all canonical contracts use canonical fields, rock/cycles "
                 "closure, integer ticks and scorer-derived ceilings")
ck(combos == {(w, m, u) for w in ("interactive", "http", "fs")
              for m in ("p50_s", "p95_s", "p99_s") for u in (1, 2, 3, 4)},
   "canonical contracts cover p50/p95/p99 x interactive/http/fs x 1..4 users")
ck(all(c.direction == "lower" and c.kind == "rock-perf-guardrail" and
       c.unit == "cycles" for c in CANONICAL),
   "parsed canonical Contract records preserve lower/rock/cycles semantics")

# ---------------------------------------------------------------------------
# Known-good and known-bad scoring

ck(GOOD_SIM["verdict"] == "PASS" and GOOD_SIM["passed"] is True,
   "known-good model passes legacy + canonical gates")
ck(GOOD_SIM["counts"] == {"PASS": 4, "FAIL": 0, "SKIP": 0},
   "known-good model keeps four PASS runs")
ck(GOOD_SIM["canonical_contracts_schema"] == "a2-perf-contracts-v1",
   "known-good result reports canonical schema")
ck(GOOD_SIM["canonical_contracts_defined"] == 36,
   "known-good result reports 36 defined canonical contracts")
ck(GOOD_SIM["canonical_counts"] == {"PASS": 36, "FAIL": 0, "SKIP": 0},
   "known-good result passes all 36 canonical contracts")
ck(all(len(run["canonical_contracts"]) == 9 for run in GOOD_SIM["runs"]),
   "each user-count run evaluates 9 canonical latency cells")
ck(all(all(row["status"] == "PASS" for row in run["canonical_contracts"])
       for run in GOOD_SIM["runs"]),
   "all canonical rows PASS on known-good model")
ck(all(row.get("cycles_per_second") == 60 and
       "measured_cycles" in row and "measured_s" in row and
       "ceiling_s" in row and "baseline_s" in row and "objective_s" in row
       for run in GOOD_SIM["runs"] for row in run["canonical_contracts"]),
   "canonical rows expose cycle + second conversions")
ck(any(not row["objective_met"]
       for run in GOOD_SIM["runs"] for row in run["canonical_contracts"]),
   "known-good baseline rows report objective misses without failing")

same = a2tail.simulate_scenario(SCENARIO_DOC)
ck(json.dumps(GOOD_SIM, sort_keys=True) == json.dumps(same, sort_keys=True),
   "canonical-augmented simulation remains byte deterministic")

bad_model = copy.deepcopy(SCENARIO_DOC)
bad_model["model"]["interactive"]["base_service_s"] = 0.17
bad_model["model"]["interactive"]["jitter_s"] = 0.05
bad_model_result = a2tail.simulate_scenario(bad_model)
ck(bad_model_result["verdict"] == "FAIL" and
   bad_model_result["passed"] is False,
   "known-bad slower interactive model fails overall verdict")
ck(bad_model_result["canonical_counts"]["FAIL"] > 0,
   "known-bad slower interactive model fails canonical contracts")
ck(any("enforced ceiling" in row["reason"]
       for run in bad_model_result["runs"]
       for row in run["canonical_contracts"]
       if row["status"] == "FAIL"),
   "canonical failure reason names enforced ceiling")

good_samples = build_samples(GOOD_SIM)
good_sample_result = a2tail.evaluate_samples(SCENARIO_DOC, good_samples)
ck(good_sample_result["verdict"] == "PASS" and
   good_sample_result["canonical_counts"] == {"PASS": 36, "FAIL": 0, "SKIP": 0},
   "known-good samples pass all 36 canonical contracts")

canonical_only_bad = copy.deepcopy(good_samples)
for run in canonical_only_bad["runs"]:
    for rec in run["samples"]:
        if rec["workload"] == "http":
            rec["latency_s"] = 0.2
canonical_only_result = a2tail.evaluate_samples(SCENARIO_DOC,
                                                canonical_only_bad)
ck(canonical_only_result["verdict"] == "FAIL",
   "known-bad HTTP p50 regression fails canonical verdict")
ck(canonical_only_result["canonical_counts"]["FAIL"] > 0,
   "known-bad HTTP p50 regression produces canonical FAIL rows")
# A2-2361: shipped scenario table now carries all 36 latency cells, so
# the legacy contracts alone also catch the HTTP p50 regression.
ck(any(row["metric"] == "p50_s" and row["status"] == "FAIL"
       for run in canonical_only_result["runs"]
       for row in run["contracts"]),
   "legacy A2-2185 contracts now catch the HTTP p50 regression (A2-2361)")
ck(any(row["metric"] == "p50_s" and row["status"] == "FAIL"
       for run in canonical_only_result["runs"]
       for row in run["canonical_contracts"]),
   "canonical p50 row catches the HTTP p50 regression")

# SKIP != PASS with canonical rows present.
skipped_doc = {
    "schema": a2tail.SAMPLES_SCHEMA, "scenario": SCENARIO_DOC["name"],
    "target": "skip fixture", "complete": False,
    "skip_reason": "MAME not available", "runs": [],
}
skipped_result = a2tail.evaluate_samples(SCENARIO_DOC, skipped_doc)
ck(skipped_result["verdict"] == "SKIP" and skipped_result["passed"] is False,
   "incomplete sample document remains SKIP")
ck(skipped_result["canonical_counts"]["PASS"] == 0,
   "SKIP result never counts canonical contracts as PASS")
ck(skipped_result["counts"] == {"PASS": 0, "FAIL": 0, "SKIP": 4},
   "SKIP result counts all four user runs as SKIP")

skipped_workload = copy.deepcopy(good_samples)
skipped_workload["runs"][3]["skipped_workloads"] = ["fs"]
skipped_wl_result = a2tail.evaluate_samples(SCENARIO_DOC, skipped_workload)
ck(skipped_wl_result["verdict"] == "SKIP" and
   skipped_wl_result["passed"] is False,
   "skipped FS workload yields SKIP overall")
fs_rows = [row for row in skipped_wl_result["runs"][3]["canonical_contracts"]
           if row["workload"] == "fs"]
ck(len(fs_rows) == 3 and all(row["status"] == "SKIP" for row in fs_rows),
   "skipped FS workload marks canonical fs rows SKIP, never PASS")
ck(skipped_wl_result["canonical_counts"]["SKIP"] >= 3,
   "skipped FS workload counts canonical SKIP rows")

failed_sample = copy.deepcopy(good_samples)
failed_sample["runs"][0]["samples"][0]["ok"] = False
failed_result = a2tail.evaluate_samples(SCENARIO_DOC, failed_sample)
ck(failed_result["verdict"] == "FAIL",
   "ok=false sample remains FAIL (not SKIP/PASS)")

# ---------------------------------------------------------------------------
# Fail-closed mutation rejection

expect_tail_error(lambda: a2tail.validate_canonical_contracts([]),
                  "non-object canonical document rejected")
expect_tail_error(lambda: a2tail.validate_canonical_contracts(None),
                  "null canonical document rejected")
expect_tail_error(
    lambda: a2tail.validate_canonical_contracts(
        mutated(lambda d: d.__setitem__("schema", "a2-tail-contracts-v1"))),
    "wrong canonical schema rejected")
expect_tail_error(
    lambda: a2tail.validate_canonical_contracts(
        mutated(lambda d: d.__setitem__("max_tolerance_pct", 30.0))),
    "max_tolerance_pct > 25 rejected")
expect_tail_error(
    lambda: a2tail.validate_canonical_contracts(
        mutated(lambda d: d.__setitem__("model_quantum_hz", 30))),
    "non-60 model_quantum_hz rejected")
expect_tail_error(
    lambda: a2tail.validate_canonical_contracts(
        mutated(lambda d: d.__setitem__("model_quantum_hz", True))),
    "bool model_quantum_hz rejected")
expect_tail_error(
    lambda: a2tail.validate_canonical_contracts(
        mutated(lambda d: d.__setitem__("scenario", "other")),
        scenario_name=SCENARIO_DOC["name"]),
    "scenario mismatch rejected")
expect_tail_error(
    lambda: a2tail.validate_canonical_contracts(
        CANONICAL_DOC, scenario_name=SCENARIO_DOC["name"], quantum_hz=30),
    "quantum_hz mismatch rejected")
expect_tail_error(
    lambda: a2tail.validate_canonical_contracts(
        mutated(lambda d: d.__setitem__("contracts", []))),
    "empty canonical contract list rejected")
expect_tail_error(
    lambda: a2tail.validate_canonical_contracts(
        mutated(lambda d: d["contracts"].pop())),
    "missing canonical latency cell rejected")
expect_tail_error(
    lambda: a2tail.validate_canonical_contracts(
        mutated(lambda d: d["contracts"][1].__setitem__(
            "name", d["contracts"][0]["name"]))),
    "duplicate canonical contract name rejected")
expect_tail_error(
    lambda: a2tail.validate_canonical_contracts(
        mutated(lambda d: d["contracts"][0].__setitem__(
            "kind", "dogfood-latency"))),
    "wrong canonical kind rejected")
expect_tail_error(
    lambda: a2tail.validate_canonical_contracts(
        mutated(lambda d: d["contracts"][0].__setitem__("unit", "s"))),
    "wrong canonical unit rejected")
expect_tail_error(
    lambda: a2tail.validate_canonical_contracts(
        mutated(lambda d: d["contracts"][0].__setitem__(
            "name", "dogfood:workstation-tail"))),
    "non-rock name prefix rejected")
expect_tail_error(
    lambda: a2tail.validate_canonical_contracts(
        mutated(lambda d: d["contracts"][0].__setitem__(
            "name", "rock:wrong-name"))),
    "non-canonical tail name rejected")
expect_tail_error(
    lambda: a2tail.validate_canonical_contracts(
        mutated(lambda d: d["contracts"][0].__setitem__(
            "direction", "higher"))),
    "higher-is-better canonical tail contract rejected")
expect_tail_error(
    lambda: a2tail.validate_canonical_contracts(
        mutated(lambda d: d["contracts"][0].__setitem__(
            "workload", "bogus"))),
    "unknown canonical workload rejected")
expect_tail_error(
    lambda: a2tail.validate_canonical_contracts(
        mutated(lambda d: d["contracts"][0].__setitem__(
            "metric", "max_s"))),
    "non-p50/p95/p99 canonical metric rejected")
expect_tail_error(
    lambda: a2tail.validate_canonical_contracts(
        mutated(lambda d: d["contracts"][0].__setitem__("users", 5))),
    "users outside 1..4 rejected")
expect_tail_error(
    lambda: a2tail.validate_canonical_contracts(
        mutated(lambda d: d["contracts"][0].__setitem__("users", True))),
    "bool users rejected")
expect_tail_error(
    lambda: a2tail.validate_canonical_contracts(
        mutated(lambda d: d["contracts"][0].__setitem__(
            "baseline", True))),
    "bool baseline rejected")
expect_tail_error(
    lambda: a2tail.validate_canonical_contracts(
        mutated(lambda d: d["contracts"][0].__setitem__(
            "baseline", 7.0))),
    "float baseline rejected")
expect_tail_error(
    lambda: a2tail.validate_canonical_contracts(
        mutated(lambda d: d["contracts"][0].__setitem__("objective", 7))),
    "objective == baseline rejected")
expect_tail_error(
    lambda: a2tail.validate_canonical_contracts(
        mutated(lambda d: d["contracts"][0].__setitem__(
            "ceiling", d["contracts"][0]["ceiling"] + 1))),
    "non-derived canonical ceiling rejected")
expect_tail_error(
    lambda: a2tail.validate_canonical_contracts(
        mutated(lambda d: d["contracts"][0].__setitem__(
            "tolerance_pct", 26.0))),
    "canonical tolerance > 25 rejected")
expect_tail_error(
    lambda: a2tail.validate_canonical_contracts(
        mutated(lambda d: d["contracts"][0].__setitem__(
            "qualified", False))),
    "unqualified canonical contract rejected")
expect_tail_error(
    lambda: a2tail.validate_canonical_contracts(
        mutated(lambda d: d["contracts"][0].__setitem__(
            "qualified_by", ""))),
    "empty qualified_by rejected")
expect_tail_error(
    lambda: a2tail.validate_canonical_contracts(
        mutated(lambda d: d["contracts"][0].__setitem__("source", ""))),
    "empty canonical source rejected")
expect_tail_error(
    lambda: a2tail.validate_canonical_contracts(
        mutated(lambda d: d["contracts"][0].update(
            {"xfail_issue": "A2-TEST", "recorded_real_s": 1.0,
             "recorded_emu_s": 1.0}))),
    "xfail fields rejected in canonical tail table")
expect_tail_error(
    lambda: a2tail.validate_canonical_contracts(
        mutated(lambda d: d["contracts"][0].__setitem__(
            "recorded_real_s", 1.0))),
    "unbacked recorded fields rejected")
expect_tail_error(
    lambda: a2tail.load_canonical_contracts("/nonexistent/tail-contracts.json"),
    "missing canonical contract file rejected")
with tempfile.TemporaryDirectory(prefix="a2tail-canon-") as td:
    bad_json = Path(td) / "bad.json"
    bad_json.write_text("{not json", encoding="utf-8")
    expect_tail_error(lambda: a2tail.load_canonical_contracts(bad_json),
                      "malformed canonical contract JSON rejected")
    bad_utf8 = Path(td) / "bad-utf8.json"
    bad_utf8.write_bytes(b"\xff\xfe\x00")
    expect_tail_error(lambda: a2tail.load_canonical_contracts(bad_utf8),
                      "non-UTF8 canonical contract file rejected")
    bad_doc = Path(td) / "bad-doc.json"
    bad_doc.write_text(json.dumps(mutated(
        lambda d: d.__setitem__("schema", "wrong"))), encoding="utf-8")
    expect_tail_error(lambda: a2tail.load_canonical_contracts(bad_doc),
                      "invalid canonical contract document rejected")
    good_copy = Path(td) / "good.json"
    good_copy.write_text(json.dumps(CANONICAL_DOC), encoding="utf-8")
    ck(len(a2tail.load_canonical_contracts(
        good_copy, scenario_name=SCENARIO_DOC["name"], quantum_hz=60)) == 36,
       "custom canonical contract path loads all 36 contracts")

# ---------------------------------------------------------------------------
# CLI and hygiene

out, err = io.StringIO(), io.StringIO()
with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
    rc = a2tail.main(["--validate"])
validation_out = json.loads(out.getvalue()) if rc == 0 else {}
ck(rc == 0 and validation_out.get("valid") is True and
   validation_out.get("contracts") == 48 and
   validation_out.get("canonical_contracts") == 36 and
   validation_out.get("canonical_schema") == "a2-perf-contracts-v1",
   "CLI --validate reports legacy 48 + canonical 36 contracts")

out1, out2 = io.StringIO(), io.StringIO()
with contextlib.redirect_stdout(out1):
    rc1 = a2tail.main(["--sim"])
with contextlib.redirect_stdout(out2):
    rc2 = a2tail.main(["--sim"])
sim_out = json.loads(out1.getvalue()) if rc1 == 0 else {}
ck(rc1 == 0 and rc2 == 0 and out1.getvalue() == out2.getvalue(),
   "CLI --sim is deterministic with canonical evaluation")
ck(sim_out.get("canonical_counts") == {"PASS": 36, "FAIL": 0, "SKIP": 0},
   "CLI --sim output includes canonical_counts 36 PASS")

out, err = io.StringIO(), io.StringIO()
with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
    rc = a2tail.main(["--self-test"])
ck(rc == 0 and "a2tail: SELF-TEST PASS" in out.getvalue() and
   "canonical" in out.getvalue(),
   "CLI --self-test passes and reports canonical checks")

with tempfile.TemporaryDirectory(prefix="a2tail-canoncli-") as td:
    bad_file = Path(td) / "bad.json"
    bad_file.write_text("{}", encoding="utf-8")
    out, err = io.StringIO(), io.StringIO()
    with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
        rc = a2tail.main(["--validate", "--canonical-contracts", str(bad_file)])
    ck(rc == 2 and err.getvalue().startswith("a2tail:"),
       "CLI invalid --canonical-contracts exits 2 with a2tail error")

tree = ast.parse(TOOL_PATH.read_text(encoding="utf-8"))
imports = set()
for node in ast.walk(tree):
    if isinstance(node, ast.Import):
        imports.update(alias.name.split(".")[0] for alias in node.names)
    elif isinstance(node, ast.ImportFrom) and node.module:
        imports.add(node.module.split(".")[0])
forbidden = {"socket", "ssl", "urllib", "http", "asyncio", "multiprocessing",
             "requests", "subprocess"}
ck(imports.isdisjoint(forbidden),
   "a2tail imports no socket/network/subprocess modules")
ck("importlib" in imports,
   "a2tail uses stdlib importlib to reuse os-dogfood scorer")
source_text = TOOL_PATH.read_text(encoding="utf-8")
ck("validate_contract_doc" in source_text and
   "compute_ceiling" in source_text and
   "a2-perf-contracts-v1" in source_text,
   "a2tail source references canonical scorer validation and schema")
ck("__import__" not in source_text and "eval(" not in source_text and
   "exec(" not in source_text,
   "a2tail avoids dynamic import/eval/exec strings")

failed = [what for ok, what in checks if not ok]
for ok, what in checks:
    if not ok:
        print("FAIL: " + what)
print("test-a2tail-canonical-host: PASS=%d FAIL=%d" %
      (len(checks) - len(failed), len(failed)))
sys.exit(1 if failed else 0)
