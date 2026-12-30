#!/usr/bin/env python3
"""A2-2195 HOST tests for perf-ratchet audit + automatic ceiling ratchet.

Covers:
  * no stale 130 s du /bin ceiling and bounded XFAIL/objective contract shape;
  * kind/unit/name-prefix, numeric-type, xfail-recorded and ratchet objective
    floor rules in the canonical scorer;
  * scorer self-tests remain green after a full all-contract qualified ratchet
    (quoting/scoring no longer hardcodes stale baselines/ceilings);
  * scripts/perf-ratchet-auto.py proposal/apply/downward-only/fail-closed CLI,
    batch atomicity, deterministic output, measurement-doc validation and
    --from-scoreboard extraction;
  * Rust ROCK contract parser/static consistency (compile/run separately).

HOST only: no MAME, no Docker, no serial device, no network. All mutations
happen in a private TemporaryDirectory; the repo contract file is read-only.
"""
import ast
import copy
import importlib.util
import io
import json
import math
import os
import re
import subprocess
import sys
import tempfile
from contextlib import redirect_stdout
from datetime import datetime, timedelta, timezone
from decimal import Decimal, ROUND_FLOOR
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SCORER_PATH = ROOT / "scripts" / "os-dogfood-score.py"
HELPER_PATH = ROOT / "scripts" / "perf-ratchet-auto.py"
CONTRACTS_PATH = ROOT / "scripts" / "perf-contracts.json"
LATENCY_SCRIPT = ROOT / "scripts" / "os-dogfood-latency.msh"
PERF_RS = ROOT / "tests" / "ephyra" / "src" / "perf.rs"
PERF_SLICE_RS = ROOT / "tests" / "ephyra" / "tests" / "perf_slice.rs"

sys.dont_write_bytecode = True


def _load(name, path):
    spec = importlib.util.spec_from_file_location(name, str(path))
    mod = importlib.util.module_from_spec(spec)
    sys.modules[spec.name] = mod
    spec.loader.exec_module(mod)
    return mod


SCORER = _load("a2_2195_scorer", SCORER_PATH)
HELPER = _load("a2_2195_helper", HELPER_PATH)
DOC = SCORER.load_contracts()
DU = "dogfood:du /bin"
W3 = "dogfood:ls -al /"
RAM = "rock:perf-copyin-ram-600"
ROM = "rock:perf-copyin-rom-600"

checks = []


def ck(cond, what):
    checks.append((bool(cond), what))


def stable_doc():
    """Normalized copy of the live contract table with room for ratchet tests."""
    d = copy.deepcopy(DOC)
    SCORER.find_contract(d, DU).update(
        objective=75.0, baseline=110.5, tolerance_pct=10.0, ceiling=121.55)
    SCORER.find_contract(d, RAM).update(
        objective=7800, baseline=8303, tolerance_pct=8.2, ceiling=8984)
    errs = SCORER.validate_contract_doc(d) + SCORER.validate_windows_binding(d)
    assert not errs, errs
    return d


STABLE = stable_doc()


def write_json(path, obj):
    path.write_text(json.dumps(obj, indent=2, sort_keys=True) + "\n",
                    encoding="utf-8")


def md(measurements, *, qualified=True, qualified_by="A2-2195-audit",
       evidence="host auto ratchet test", extra=None):
    d = {
        "schema": "a2-perf-measurements-v1",
        "qualified": qualified,
        "qualified_by": qualified_by,
        "evidence": evidence,
        "measurements": [{"name": n, "measured": v}
                         for n, v in measurements],
    }
    if extra:
        d.update(extra)
    return d


def run_cli(args, timeout=120, env=None):
    return subprocess.run(
        [sys.executable, "-I", "-B", str(HELPER_PATH), *args],
        cwd=str(ROOT), text=True, capture_output=True, timeout=timeout,
        env=env)


def midpoint_for(contract):
    obj = SCORER._decimal(contract["objective"], "objective")
    base = SCORER._decimal(contract["baseline"], "baseline")
    mid = (obj + base) / 2
    if contract["unit"] == "cycles":
        val = int(mid.to_integral_value(rounding=ROUND_FLOOR))
        while SCORER._decimal(val, "m") <= obj:
            val += 1
    else:
        q = mid.quantize(Decimal("0.01"), rounding=ROUND_FLOOR)
        while q <= obj:
            q += Decimal("0.01")
        val = float(q)
    assert SCORER._decimal(val, "m") > obj
    assert SCORER._decimal(val, "m") < base
    return val


def ratchet_all(doc):
    d = copy.deepcopy(doc)
    for c in list(d["contracts"]):
        val = midpoint_for(c)
        SCORER.ratchet_contract(d, c["name"], val, qualified=True, apply=True,
                                evidence="ratchet-safety-test")
    return d


def scoreboard_for(doc, *, du_real=100.0, status_overrides=None,
                   drop=None, duplicate=None, mutate=None):
    status_overrides = status_overrides or {}
    rows = []
    for c in doc["contracts"]:
        if c["kind"] != "dogfood-latency":
            continue
        if c["name"] == drop:
            continue
        real = du_real if c["name"] == DU else c["baseline"]
        # A2-2254: emit the scorer-recomputed verdict, as a real
        # scoreboard would (e.g. ls -al / at baseline is XFAIL).
        status = SCORER.latency_verdict(c, 0, None, real)[0]
        row = {
            "contract_name": c["name"],
            "rc": 0,
            "status": status_overrides.get(c["name"], status),
            "guest_real_s": real,
        }
        rows.append(row)
        if c["name"] == duplicate:
            rows.append(copy.deepcopy(row))
    sb = {"perf_contract_schema": SCORER.CONTRACT_SCHEMA, "latency": rows}
    if mutate:
        mutate(sb)
    return sb


def main():
    with tempfile.TemporaryDirectory(prefix="a2-2195-auto.") as td:
        tmp = Path(td)

        # ---- Canonical contract audit --------------------------------- --
        ck(not SCORER.validate_contract_doc(DOC)
           and not SCORER.validate_windows_binding(DOC),
           "canonical perf-contracts.json validates (schema + windows/xfail)")
        ck(len(DOC["contracts"]) == 24
           and sum(1 for c in DOC["contracts"]
                   if c["kind"] == "dogfood-latency") == 16
           and sum(1 for c in DOC["contracts"]
                   if c["kind"] == "rock-perf-guardrail") == 8,
           "24 contracts: 16 dogfood latency + 8 ROCK cycle guardrails")
        ck(all(c["ceiling"] == SCORER.compute_ceiling(
            c["baseline"], c["tolerance_pct"], c["unit"])
            and 0 < c["tolerance_pct"] <= DOC["max_tolerance_pct"] <= 25.0
            and c["objective"] < c["baseline"] < c["ceiling"]
            for c in DOC["contracts"]),
           "all ceilings derive from bounded tolerance and ordered 3 values")
        du = SCORER.find_contract(DOC, DU)
        ck(du["objective"] == 75.0 and du["tolerance_pct"] == 10.0
           and du["baseline"] <= 110.5 and du["ceiling"] <= 121.55
           and du["ceiling"] < 130.0 and du["ceiling"] != 130.0
           and du["ceiling"] == SCORER.compute_ceiling(
               du["baseline"], du["tolerance_pct"], "s"),
           "du /bin has no stale 130 s ceiling; derived bound <=121.55 s")
        windows = list(SCORER.WINDOWS) + [SCORER.CALIBRATION]
        ck(not any(abs(w[4] - 130.0) < 1e-9 for w in windows)
           and any(w[2] == "du /bin" and w[4] == 75.0 for w in windows),
           "latency windows carry objective 75 s for du, never hard 130 s")
        w3 = SCORER.find_contract(DOC, W3)
        ck(w3["objective"] == 9.0 and w3["tolerance_pct"] == 10.0
           and w3["baseline"] <= 16.6 and w3["ceiling"] <= 18.26
           and w3["ceiling"] == SCORER.compute_ceiling(
               w3["baseline"], w3["tolerance_pct"], "s")
           and w3["xfail_issue"] == "A2-2085"
           and w3["recorded_real_s"] > 0 and w3["recorded_emu_s"] > 0,
           "ls -al / XFAIL is bounded by shared 3 values + recorded baselines")
        ck(SCORER.XFAIL_CEILINGS.get("ls -al /", {}).get("issue") == "A2-2085"
           and "ceiling" not in SCORER.XFAIL_CEILINGS.get("ls -al /", {})
           and not any("ceiling" in v for v in SCORER.XFAIL_CEILINGS.values()),
           "legacy XFAIL metadata carries issue/baselines only, no ceiling")
        ram = SCORER.find_contract(DOC, RAM)
        rom = SCORER.find_contract(DOC, ROM)
        ck(ram["objective"] == 7800 and ram["baseline"] <= 8303
           and ram["ceiling"] <= 8984
           and rom["objective"] == 10800 and rom["baseline"] <= 11391
           and rom["ceiling"] <= 12200
           and ram["ceiling"] == SCORER.compute_ceiling(
               ram["baseline"], ram["tolerance_pct"], "cycles")
           and rom["ceiling"] == SCORER.compute_ceiling(
               rom["baseline"], rom["tolerance_pct"], "cycles"),
           "ROCK anchors retain downward-only bounded cycle contracts")

        # ---- Scorer validation / verdict hardening --------------------- --
        for c in DOC["contracts"]:
            obj = c["objective"]
            base = c["baseline"]
            ceil = c["ceiling"]
            step = 0.01 if c["unit"] == "s" else 1.0
            is_xfail = bool(c.get("xfail_issue"))
            good = SCORER.latency_verdict(c, 0, None, obj)
            at_base = SCORER.latency_verdict(c, 0, None, base)
            at_ceil = SCORER.latency_verdict(c, 0, None, ceil)
            above = SCORER.latency_verdict(c, 0, None, ceil + step)
            rc_bad = SCORER.latency_verdict(c, 124, None, None)
            ok = (good[:2] == ("PASS", True)
                  and at_base[0] == ("XFAIL" if is_xfail else "PASS")
                  and at_base[1] is False
                  and at_ceil[0] == ("FAIL" if is_xfail else "PASS")
                  and at_ceil[1] is False
                  and above[0] == "FAIL"
                  and rc_bad[0] == "FAIL")
            if not ok:
                ck(False, "verdict boundaries for %s: %r %r %r %r %r"
                   % (c["name"], good, at_base, at_ceil, above, rc_bad))
                break
        else:
            ck(True, "all 24 contracts: objective PASS, baseline/ceiling "
                     "unconcealed XFAIL rules, above ceiling/nonzero rc FAIL")

        def bad_contract(mutator, name=DU):
            d = copy.deepcopy(DOC)
            mutator(SCORER.find_contract(d, name))
            return bool(SCORER.validate_contract_doc(d))

        ck(bad_contract(lambda c: c.__setitem__("kind", "bogus")),
           "unknown kind rejected")
        ck(bad_contract(lambda c: c.__setitem__("unit", "cycles")),
           "dogfood kind with cycles unit rejected")
        ck(bad_contract(lambda c: c.__setitem__("unit", "s"), RAM),
           "rock kind with seconds unit rejected")
        ck(bad_contract(lambda c: c.__setitem__("name", "rock:du /bin")),
           "kind/name prefix mismatch rejected")
        ck(bad_contract(lambda c: c.__setitem__("baseline", "110.5")),
           "string numeric value rejected")
        ck(bad_contract(lambda c: c.__setitem__("baseline", True)),
           "bool numeric value rejected")
        ck(bad_contract(lambda c: c.__setitem__("recorded_real_s", -1.0), W3)
           and bad_contract(lambda c: c.__setitem__("recorded_emu_s", 0.0), W3),
           "non-positive xfail recorded baseline rejected")
        ck(bad_contract(lambda c: c.update(
               xfail_issue="A2-0000", recorded_real_s=1.0, recorded_emu_s=1.0),
               RAM),
           "xfail on ROCK guardrail contract rejected")
        ck(bool(SCORER.validate_windows_binding([]))
           and bool(SCORER.validate_windows_binding("not-an-object")),
           "non-object contract document rejected by cross-check safely")
        ck(bad_contract(lambda c: c.__setitem__("ceiling", 130.0)),
           "stale 130 s du ceiling mutation rejected")
        ck(bad_contract(lambda c: c.__setitem__("tolerance_pct", 30.0)),
           "unbounded 30% tolerance mutation rejected")
        d = SCORER.load_contracts()
        refused = False
        try:
            SCORER.ratchet_contract(d, DU, 70.0, qualified=True, apply=True)
        except SCORER.ContractError as exc:
            refused = "aspirational objective" in str(exc)
        ck(refused and SCORER.find_contract(d, DU)["baseline"] == du["baseline"],
           "scorer ratchet at/below objective refused unchanged")

        lat_text = LATENCY_SCRIPT.read_text(encoding="utf-8")
        ck("4.0 s ceiling" not in lat_text
           and "objective 9.0 s" in lat_text
           and "scripts/perf-contracts.json" in lat_text
           and "A2-2085" in lat_text
           and "ceiling 18.26 s" not in lat_text,
           "latency script comment no longer pins a stale/hardcoded ceiling")

        # ---- Scorer self-test is ratchet-safe -------------------------- --
        ratcheted = ratchet_all(STABLE)
        ck(all(SCORER.find_contract(ratcheted, c["name"])["baseline"]
               < SCORER.find_contract(STABLE, c["name"])["baseline"]
               and SCORER.find_contract(ratcheted, c["name"])["ceiling"]
               < SCORER.find_contract(STABLE, c["name"])["ceiling"]
               and SCORER.find_contract(ratcheted, c["name"])["objective"]
               == SCORER.find_contract(STABLE, c["name"])["objective"]
               for c in STABLE["contracts"]),
           "all 24 contracts ratchet downward with objectives fixed")
        rpath = tmp / "ratcheted-contracts.json"
        SCORER.write_contracts_atomic(rpath, ratcheted)
        ck(not SCORER.validate_contract_doc(SCORER.load_contracts(rpath)),
           "fully ratcheted contract copy validates")
        old_contracts = SCORER.CONTRACTS_PATH
        buf = io.StringIO()
        try:
            SCORER.CONTRACTS_PATH = rpath
            with redirect_stdout(buf):
                st_rc = SCORER.self_test()
        finally:
            SCORER.CONTRACTS_PATH = old_contracts
        st_out = buf.getvalue()
        # A2-2400: do not pin exact fixture/contract check counts.  A2-2380
        # added fixture rows without updating an older "186 mutations"
        # expectation, leaving this suite red (197 actual) because it was
        # not wired into --host-only.  Assert non-empty zero-failure output
        # and minimum coverage instead so future fixture growth is safe.
        mut = re.search(r"fixture self-test: (\d+) mutations, 0 failures",
                        st_out)
        con = re.search(r"CONTRACT-TEST PASS \((\d+) checks\)", st_out)
        ck(st_rc == 0
           and mut is not None and int(mut.group(1)) >= 158
           and con is not None and int(con.group(1)) >= 56
           and "os-dogfood-score: SELF-TEST PASS (" in st_out,
           "scorer legacy/fixture/contract self-tests pass on fully ratcheted "
           "contracts (ratchet-safe, count-drift-safe)")

        # ---- Helper static/hygiene checks ------------------------------ --
        helper_src = HELPER_PATH.read_text(encoding="utf-8")
        compile(helper_src, str(HELPER_PATH), "exec")
        tree = ast.parse(helper_src)
        allowed_imports = {
            "argparse", "copy", "importlib", "importlib.util", "json", "math",
            "sys", "decimal", "pathlib",
        }
        forbidden_imports = {"socket", "ssl", "urllib", "http", "asyncio",
                             "multiprocessing", "requests", "subprocess"}
        imports = set()
        for node in ast.walk(tree):
            if isinstance(node, ast.Import):
                for alias in node.names:
                    imports.add(alias.name)
            elif isinstance(node, ast.ImportFrom) and node.module:
                imports.add(node.module)
        ck(imports <= allowed_imports and not (imports & forbidden_imports)
           and "__import__" not in helper_src
           and "eval(" not in helper_src and "exec(" not in helper_src,
           "perf-ratchet-auto.py compiles, stdlib-only, no network/dynamic-eval")
        ck("SCORER.ratchet_contract(" in helper_src
           and "SCORER.write_contracts_atomic(" in helper_src
           and "SCORER.load_contracts(" in helper_src
           and "SCORER.qualification_stamp(" in helper_src,
           "auto helper delegates schema/ratchet/atomic-write/provenance to "
           "canonical scorer")

        perf_rs = PERF_RS.read_text(encoding="utf-8")
        perf_slice_rs = PERF_SLICE_RS.read_text(encoding="utf-8")
        ck('include_str!("../../../scripts/perf-contracts.json")' in perf_rs
           and "pub fn parse_perf_contracts(json: &str)" in perf_rs
           and "unknown kind" in perf_rs
           and "does not match kind" in perf_rs
           and "xfail recorded baselines must be finite and > 0" in perf_rs
           and "xfail_issue is only supported for dogfood-latency" in perf_rs
           and "perf contract table is empty" in perf_rs
           and "aspirational objective" in perf_rs
           and "ceiling > fitted" in perf_rs
           and "is_ascii_digit" in perf_rs
           and "xfail_issue must be a non-empty string" in perf_rs
           and "seconds measurement must have <= 2 decimals" in perf_rs,
           "ROCK perf.rs mirrors kind/unit/prefix/xfail/objective and "
           "A2-2468 ASCII-timestamp/blank-XFAIL/seconds guards")
        ck("fn perf_contracts_three_values_and_ratchet" in perf_slice_rs
           and "parse_perf_contracts(PERF_CONTRACTS_JSON)" in perf_slice_rs
           and "mutate_contracts_json" in perf_slice_rs
           and "ram.ceiling > ram.baseline && ram.ceiling <= 8984.0"
           in perf_slice_rs
           and "ratchet_perf_contract(&before, cand, false, true).is_err()"
           in perf_slice_rs
           and "ratchet refused:" not in perf_slice_rs
           and "let mut unstamped = ram.clone();" in perf_slice_rs
           and "unstamped.recorded_utc = None;" in perf_slice_rs
           and "unstamped.recorded_sha = None;" in perf_slice_rs
           and "must not exceed measured frontier" in perf_slice_rs
           and "assert_eq!(c.baseline, baseline" not in perf_slice_rs,
           "ROCK perf_slice.rs is ratchet-safe (frontier <= bound, stripped "
           "provenance control), and covers malformed JSON")

        # ---- Auto helper: proposal/apply/unchanged/idempotent ---------- --
        cpath = tmp / "contracts.json"
        SCORER.write_contracts_atomic(cpath, STABLE)
        original = cpath.read_bytes()
        mpath = tmp / "measure.json"
        write_json(mpath, md([(DU, 100.0), (RAM, 8000),
                              ("dogfood:uptime", 3.1)]))
        r1 = run_cli(["--contracts", str(cpath), "--measurements", str(mpath),
                      "--qualified"])
        r2 = run_cli(["--contracts", str(cpath), "--measurements", str(mpath),
                      "--qualified"])
        ck(r1.returncode == 0 and r1.stdout == r2.stdout
           and "PROPOSED dogfood:du /bin baseline 110.5 -> 100.0 "
               "ceiling 121.55 -> 110.0 objective 75.0" in r1.stdout
           and "PROPOSED rock:perf-copyin-ram-600 baseline 8303 -> 8000 "
               "ceiling 8984 -> 8656 objective 7800" in r1.stdout
           and "UNCHANGED dogfood:uptime at baseline 3.1" in r1.stdout
           and "proposal only" in r1.stdout
           and cpath.read_bytes() == original,
           "proposal mode is deterministic, reports all statuses, writes nothing")

        noqual = run_cli(["--contracts", str(cpath), "--measurements",
                          str(mpath), "--ratchet-apply"])
        ck(noqual.returncode == 2 and "REFUSED" in noqual.stderr
           and "qualified" in noqual.stderr
           and cpath.read_bytes() == original,
           "known-bad apply without --qualified refused unchanged")

        badq = tmp / "unqualified-doc.json"
        write_json(badq, md([(DU, 100.0)], qualified=False))
        r = run_cli(["--contracts", str(cpath), "--measurements", str(badq),
                     "--qualified", "--ratchet-apply"])
        ck(r.returncode == 2 and "REFUSED" in r.stderr
           and cpath.read_bytes() == original,
           "known-bad measurement document qualified=false refused unchanged")

        head_sha = SCORER.qualification_stamp()[1]
        apply_started = datetime.now(timezone.utc).replace(microsecond=0)
        applied = run_cli(["--contracts", str(cpath), "--measurements",
                           str(mpath), "--qualified", "--ratchet-apply"])
        after_bytes = cpath.read_bytes()
        after_doc = SCORER.load_contracts(cpath)
        du_a = SCORER.find_contract(after_doc, DU)
        ram_a = SCORER.find_contract(after_doc, RAM)
        ck(applied.returncode == 0
           and "APPLIED dogfood:du /bin" in applied.stdout
           and "APPLIED rock:perf-copyin-ram-600" in applied.stdout
           and "applied 2 ratchet(s)" in applied.stdout
           and after_bytes != original
           and du_a["baseline"] == 100.0 and du_a["ceiling"] == 110.0
           and du_a["objective"] == 75.0
           and du_a["source"].endswith(
               "qualified ratchet: auto-ratchet A2-2195-audit: "
               "host auto ratchet test")
           and ram_a["baseline"] == 8000.0 and ram_a["ceiling"] == 8656.0
           and ram_a["objective"] == 7800.0
           and SCORER.find_contract(after_doc, "dogfood:uptime")
           == SCORER.find_contract(STABLE, "dogfood:uptime")
           and not SCORER.validate_contract_doc(after_doc)
           and not SCORER.validate_windows_binding(after_doc),
           "qualified --ratchet-apply atomically ratchets both improved "
           "contracts, leaves others untouched, validates output")
        apply_finished = datetime.now(timezone.utc) + timedelta(seconds=2)
        prov_ok = (du_a.get("recorded_sha") == head_sha
                   and ram_a.get("recorded_sha") == head_sha
                   and apply_started <= SCORER.parse_recorded_utc(
                       du_a.get("recorded_utc"))
                   <= apply_finished
                   and apply_started <= SCORER.parse_recorded_utc(
                       ram_a.get("recorded_utc"))
                   <= apply_finished
                   and SCORER.baseline_freshness_warnings(
                       {**after_doc, "contracts": [du_a, ram_a]},
                       now=datetime.now(timezone.utc)) == [])
        ck(prov_ok,
           "auto-ratchet stamps fresh HEAD/timestamp provenance on every "
           "applied contract")

        again = run_cli(["--contracts", str(cpath), "--measurements",
                         str(mpath), "--qualified", "--ratchet-apply"])
        ck(again.returncode == 0 and "NO CHANGES" in again.stdout
           and cpath.read_bytes() == after_bytes,
           "re-applying already-ratcheted measurements is a byte-noop")

        # ---- All 24 contracts in one batch + deterministic JSON -------- --
        allpath = tmp / "all-contracts.json"
        SCORER.write_contracts_atomic(allpath, STABLE)
        all_before = allpath.read_bytes()
        all_meas = [(c["name"], midpoint_for(c)) for c in STABLE["contracts"]]
        all_mpath = tmp / "all-measure.json"
        write_json(all_mpath, md(all_meas))
        pjson1 = run_cli(["--contracts", str(allpath), "--measurements",
                          str(all_mpath), "--qualified", "--json"])
        pjson2 = run_cli(["--contracts", str(allpath), "--measurements",
                          str(all_mpath), "--qualified", "--json"])
        ck(pjson1.returncode == 0 and pjson1.stdout == pjson2.stdout
           and allpath.read_bytes() == all_before,
           "24-contract JSON proposal is deterministic and write-free")
        ajson = run_cli(["--contracts", str(allpath), "--measurements",
                         str(all_mpath), "--qualified", "--ratchet-apply",
                         "--json"])
        ares = json.loads(ajson.stdout)
        final_all = SCORER.load_contracts(allpath)
        ck(ajson.returncode == 0 and ares["schema"]
           == "a2-perf-ratchet-auto-result/1"
           and ares["applied"] is True and ares["changed"] is True
           and ares["refused"] is False and len(ares["results"]) == 24
           and all(r["status"] == "APPLIED" for r in ares["results"])
           and all(r["new_baseline"] < r["old_baseline"]
                   and r["new_ceiling"] < r["old_ceiling"]
                   and r["objective"] ==
                   SCORER.find_contract(STABLE, r["name"])["objective"]
                   for r in ares["results"])
           and not SCORER.validate_contract_doc(final_all)
           and not SCORER.validate_windows_binding(final_all),
           "all 24 contracts ratchet atomically downward in one JSON batch")
        final_head = SCORER.qualification_stamp()[1]
        ck(all(c.get("recorded_sha") == final_head
               and SCORER.parse_recorded_utc(c.get("recorded_utc"))
               for c in final_all["contracts"])
           and SCORER.baseline_freshness_warnings(
               final_all, now=datetime.now(timezone.utc)) == [],
           "all 24 batch-applied contracts carry fresh HEAD provenance")

        # ---- Fail-closed measurement document matrix ------------------- --
        good_doc = md([(DU, 100.0)])
        ck(not HELPER.validate_measurement_doc(good_doc),
           "known-good measurement doc validates")
        bad_docs = [
            ("wrong schema", {**good_doc, "schema": "wrong-v1"}),
            ("missing qualified_by",
             {k: v for k, v in good_doc.items() if k != "qualified_by"}),
            ("missing evidence",
             {k: v for k, v in good_doc.items() if k != "evidence"}),
            ("empty qualified_by", {**good_doc, "qualified_by": "  "}),
            ("empty evidence", {**good_doc, "evidence": ""}),
            ("qualified false", {**good_doc, "qualified": False}),
            ("qualified string", {**good_doc, "qualified": "true"}),
            ("empty measurements", {**good_doc, "measurements": []}),
            ("unknown top field", {**good_doc, "extra": 1}),
            ("extra measurement field",
             {**good_doc, "measurements": [
                 {"name": DU, "measured": 100.0, "status": "PASS"}]}),
            ("duplicate measurement name",
             {**good_doc, "measurements": [
                 {"name": DU, "measured": 100.0},
                 {"name": DU, "measured": 101.0}]}),
            ("string measured", {**good_doc, "measurements": [
                {"name": DU, "measured": "100.0"}]}),
            ("bool measured", {**good_doc, "measurements": [
                {"name": DU, "measured": True}]}),
            ("nan measured", {**good_doc, "measurements": [
                {"name": DU, "measured": float("nan")}]}),
            ("missing measurements field",
             {k: v for k, v in good_doc.items() if k != "measurements"}),
        ]
        for label, bad in bad_docs:
            ck(bool(HELPER.validate_measurement_doc(bad)),
               "known-bad measurement doc rejected: %s" % label)

        # ---- Refusal atomicity on disk -------------------------------- --
        refpath = tmp / "refuse-contracts.json"
        SCORER.write_contracts_atomic(refpath, STABLE)
        ref_original = refpath.read_bytes()

        def refuse(label, measurements, expect_substr="", extra_args=None,
                   raw=None):
            p = tmp / ("refuse-%s.json" % label.replace(" ", "-"))
            if raw is not None:
                p.write_text(raw, encoding="utf-8")
            else:
                write_json(p, md(measurements))
            args = ["--contracts", str(refpath), "--measurements", str(p),
                    "--qualified", "--ratchet-apply"]
            if extra_args:
                args += extra_args
            r = run_cli(args)
            ok = (r.returncode == 2 and "REFUSED" in r.stderr
                  and (not expect_substr or expect_substr in r.stderr)
                  and refpath.read_bytes() == ref_original)
            ck(ok, "known-bad batch refused unchanged: %s (rc=%s, %s)"
               % (label, r.returncode, r.stderr.strip()[:120]))

        refuse("regression", [(DU, 100.0), (RAM, 9000.0)], "regression")
        refuse("objective reached", [(DU, 100.0), (W3, 8.0)],
               "aspirational objective")
        refuse("du at objective", [(DU, 70.0)], "aspirational objective")
        refuse("unknown contract", [(DU, 100.0), ("dogfood:not-real", 1.0)],
               "unknown perf contract")
        refuse("duplicate measurement", [(DU, 100.0), (DU, 101.0)],
               "duplicate measurement")
        refuse("fractional cycles", [(DU, 100.0), (RAM, 8000.5)],
               "integral cycle count")
        refuse("seconds precision", [(DU, 100.005)], "2 decimal places")
        refuse("nonpositive measured", [(DU, 0.0)], "must be > 0")
        # Raw malformed files / CLI errors.
        p = tmp / "malformed.json"
        p.write_text("{not json", encoding="utf-8")
        r = run_cli(["--contracts", str(refpath), "--measurements", str(p),
                     "--qualified", "--ratchet-apply"])
        ck(r.returncode == 2 and "REFUSED" in r.stderr
           and refpath.read_bytes() == ref_original,
           "malformed JSON measurement file refused unchanged")
        r = run_cli(["--contracts", str(refpath), "--measurements", str(p),
                     "--qualified", "--json"])
        jfail = json.loads(r.stdout)
        ck(r.returncode == 2 and jfail["refused"] is True
           and jfail["applied"] is False
           and jfail["errors"]
           and "invalid JSON" in jfail["errors"][0]
           and refpath.read_bytes() == ref_original,
           "--json load refusal emits deterministic refused result object")
        r = run_cli(["--contracts", str(refpath), "--measurements",
                     str(tmp / "does-not-exist.json"), "--qualified"])
        ck(r.returncode == 2 and "REFUSED" in r.stderr
           and refpath.read_bytes() == ref_original,
           "missing measurement file refused unchanged")
        r = run_cli(["--contracts", str(tmp / "no-contracts.json"),
                     "--measurements", str(mpath), "--qualified"])
        ck(r.returncode == 2 and "REFUSED" in r.stderr,
           "missing contract file refused")
        badc = tmp / "bad-contracts.json"
        badc.write_text("{broken", encoding="utf-8")
        r = run_cli(["--contracts", str(badc), "--measurements", str(mpath),
                     "--qualified"])
        ck(r.returncode == 2 and "REFUSED" in r.stderr,
           "malformed contract JSON refused")
        listc = tmp / "list-contracts.json"
        listc.write_text("[]\n", encoding="utf-8")
        r = run_cli(["--contracts", str(listc), "--measurements", str(mpath),
                     "--qualified"])
        ck(r.returncode == 2 and "REFUSED" in r.stderr
           and "must be a JSON object" in r.stderr,
           "non-object contracts JSON refused without traceback")
        r = run_cli(["--contracts", str(refpath),
                     "--measurements", str(mpath),
                     "--from-scoreboard", str(mpath), "--qualified"])
        ck(r.returncode == 2 and refpath.read_bytes() == ref_original,
           "mutually exclusive measurement sources rejected")
        r = run_cli(["--contracts", str(refpath), "--measurements",
                     str(mpath), "--qualified", "--qualified-by", "Someone"])
        ck(r.returncode == 2 and "only valid with --from-scoreboard" in r.stderr
           and refpath.read_bytes() == ref_original,
           "--qualified-by rejected in measurements mode")
        # Batch JSON refusal includes diagnostics + SKIPPED/REFUSED statuses.
        p = tmp / "refuse-batch.json"
        write_json(p, md([(DU, 100.0), (RAM, 9000.0)]))
        r = run_cli(["--contracts", str(refpath), "--measurements", str(p),
                     "--qualified", "--ratchet-apply", "--json"])
        rb = json.loads(r.stdout)
        statuses = {x["name"]: x["status"] for x in rb["results"]}
        ck(r.returncode == 2 and rb["refused"] is True
           and rb["applied"] is False and rb["changed"] is False
           and statuses.get(DU) == "SKIPPED"
           and statuses.get(RAM) == "REFUSED"
           and any("regression" in e for e in rb["errors"])
           and refpath.read_bytes() == ref_original,
           "refused batch JSON reports SKIPPED/REFUSED and writes nothing")

        # ---- --from-scoreboard extraction ----------------------------- --
        sbpath = tmp / "scoreboard.json"
        sb_cpath = tmp / "sb-contracts.json"
        SCORER.write_contracts_atomic(sb_cpath, STABLE)
        write_json(sbpath, scoreboard_for(STABLE))
        sb_orig = sb_cpath.read_bytes()
        for label, args in [
            ("missing --qualified", ["--from-scoreboard", str(sbpath),
                                     "--qualified-by", "X", "--evidence", "Y"]),
            ("missing qualified-by", ["--from-scoreboard", str(sbpath),
                                      "--evidence", "Y", "--qualified"]),
            ("missing evidence", ["--from-scoreboard", str(sbpath),
                                  "--qualified-by", "X", "--qualified"]),
        ]:
            r = run_cli(["--contracts", str(sb_cpath)] + args
                        + ["--ratchet-apply"])
            ck(r.returncode == 2 and sb_cpath.read_bytes() == sb_orig,
               "scoreboard mode refused unchanged: %s" % label)
        r = run_cli(["--contracts", str(sb_cpath), "--from-scoreboard",
                     str(sbpath), "--qualified", "--qualified-by",
                     "Agent-7-audit", "--evidence", "A2-2195 scoreboard test"])
        ck(r.returncode == 0
           and "PROPOSED dogfood:du /bin baseline 110.5 -> 100.0" in r.stdout
           and "proposal only" in r.stdout
           and sb_cpath.read_bytes() == sb_orig,
           "clean scoreboard proposes only the improved dogfood contract")
        sb_started = datetime.now(timezone.utc).replace(microsecond=0)
        r = run_cli(["--contracts", str(sb_cpath), "--from-scoreboard",
                     str(sbpath), "--qualified", "--qualified-by",
                     "Agent-7-audit", "--evidence", "A2-2195 scoreboard test",
                     "--ratchet-apply", "--json"])
        sb_res = json.loads(r.stdout)
        sb_doc = SCORER.load_contracts(sb_cpath)
        sb_du = SCORER.find_contract(sb_doc, DU)
        ck(r.returncode == 0 and sb_res["applied"] is True
           and sb_res["qualified_by"] == "Agent-7-audit"
           and sum(1 for x in sb_res["results"] if x["status"] == "APPLIED") == 1
           and len(sb_res["results"]) == 16
           and sb_du["baseline"] == 100.0 and sb_du["ceiling"] == 110.0
           and sb_du["source"].endswith(
               "qualified ratchet: auto-ratchet Agent-7-audit: "
               "A2-2195 scoreboard test")
           and SCORER.find_contract(sb_doc, RAM)
           == SCORER.find_contract(STABLE, RAM)
           and not SCORER.validate_contract_doc(sb_doc)
           and not SCORER.validate_windows_binding(sb_doc),
           "scoreboard direct apply ratchets only dogfood improvements")
        ck(sb_du.get("recorded_sha") == final_head
           and sb_started <= SCORER.parse_recorded_utc(
               sb_du.get("recorded_utc"))
           <= datetime.now(timezone.utc) + timedelta(seconds=2)
           and SCORER.find_contract(sb_doc, RAM)
           == SCORER.find_contract(STABLE, RAM),
           "scoreboard apply stamps fresh provenance on the ratcheted row "
           "only")
        sb_after = sb_cpath.read_bytes()

        def refuse_sb(label, mutate=None, raw=None):
            p = tmp / ("sb-bad-%s.json" % label.replace(" ", "-"))
            if raw is not None:
                p.write_text(raw, encoding="utf-8")
            else:
                write_json(p, scoreboard_for(STABLE, mutate=mutate))
            r = run_cli(["--contracts", str(sb_cpath), "--from-scoreboard",
                         str(p), "--qualified", "--qualified-by", "X",
                         "--evidence", "Y", "--ratchet-apply"])
            ck(r.returncode == 2 and "REFUSED" in r.stderr
               and sb_cpath.read_bytes() == sb_after,
               "known-bad scoreboard refused unchanged: %s" % label)

        refuse_sb("fail row", mutate=lambda s: s["latency"][0].__setitem__(
            "status", "FAIL"))
        refuse_sb("skip row", mutate=lambda s: s["latency"][0].__setitem__(
            "status", "SKIP"))
        refuse_sb("nonzero rc", mutate=lambda s: s["latency"][0].__setitem__(
            "rc", 124))
        refuse_sb("boolean rc", mutate=lambda s: s["latency"][0].__setitem__(
            "rc", False))
        refuse_sb("float rc", mutate=lambda s: s["latency"][0].__setitem__(
            "rc", 0.0))
        refuse_sb("zero real", mutate=lambda s: s["latency"][0].__setitem__(
            "guest_real_s", 0.0))
        refuse_sb("missing row", mutate=lambda s: s["latency"].pop())
        refuse_sb("duplicate row", mutate=lambda s: s["latency"].append(
            copy.deepcopy(s["latency"][0])))
        refuse_sb("unknown contract", mutate=lambda s: s["latency"][0].__setitem__(
            "contract_name", "dogfood:not-real"))
        refuse_sb("wrong schema", mutate=lambda s: s.__setitem__(
            "perf_contract_schema", "old-v0"))
        refuse_sb("malformed scoreboard", raw="{broken")

        def _w3row(s):
            return next(r for r in s["latency"]
                        if r["contract_name"] == W3)

        def _forge_xfail_past_baseline(s):
            r = _w3row(s)
            r["guest_real_s"] = float(SCORER.find_contract(
                STABLE, W3)["baseline"]) + 0.5
            r["status"] = "XFAIL"
        refuse_sb("forged XFAIL past baseline", mutate=_forge_xfail_past_baseline)

        def _forge_pass_past_ceiling(s):
            r = _w3row(s)
            r["guest_real_s"] = float(SCORER.find_contract(
                STABLE, W3)["ceiling"]) + 0.5
            r["status"] = "PASS"
        refuse_sb("forged PASS past ceiling", mutate=_forge_pass_past_ceiling)

        # ---- A2-2400/A2-2431 fail-closed provenance --------------------- --
        stamp_doc = copy.deepcopy(STABLE)
        stamp_res = HELPER.auto_ratchet(
            stamp_doc, md([(DU, 100.0)]), qualified=True, apply=True,
            recorded_utc="2026-12-20T00:00:00Z", recorded_sha="b" * 40)
        stamp_du = SCORER.find_contract(stamp_doc, DU)
        ck(stamp_res["applied"] is True
           and stamp_du["baseline"] == 100.0
           and stamp_du.get("recorded_utc") == "2026-12-20T00:00:00Z"
           and stamp_du.get("recorded_sha") == "b" * 40,
           "batch apply accepts an explicit complete fresh provenance pair")
        for label, kwargs in [
            ("utc only", {"recorded_utc": "2026-12-20T00:00:00Z"}),
            ("sha only", {"recorded_sha": "a" * 40}),
        ]:
            half_doc = copy.deepcopy(STABLE)
            res = HELPER.auto_ratchet(
                half_doc, md([(DU, 100.0)]), qualified=True, apply=True,
                **kwargs)
            ck(res["refused"] is True and res["applied"] is False
               and half_doc == STABLE
               and any("recorded_utc and recorded_sha" in e
                       for e in res["errors"]),
               "known-bad batch refuses half-supplied provenance unchanged: %s"
               % label)
        for label, kwargs in [
            ("bad utc", {"recorded_utc": "2026-13-01T00:00:00Z",
                         "recorded_sha": "a" * 40}),
            ("bad sha", {"recorded_utc": "2026-12-20T00:00:00Z",
                         "recorded_sha": "deadbeef"}),
        ]:
            bad_doc = copy.deepcopy(STABLE)
            res = HELPER.auto_ratchet(
                bad_doc, md([(DU, 100.0)]), qualified=True, apply=True,
                **kwargs)
            ck(res["refused"] is True and res["applied"] is False
               and bad_doc == STABLE,
               "known-bad batch refuses invalid supplied provenance unchanged: %s"
               % label)
        nobin = tmp / "nobin"
        nobin.mkdir()
        noenv = dict(os.environ)
        noenv["PATH"] = str(nobin)
        nopath_cpath = tmp / "nopath-contracts.json"
        SCORER.write_contracts_atomic(nopath_cpath, STABLE)
        nopath_orig = nopath_cpath.read_bytes()
        r = run_cli(["--contracts", str(nopath_cpath),
                     "--measurements", str(mpath), "--qualified",
                     "--ratchet-apply"], env=noenv)
        ck(r.returncode == 2 and "REFUSED" in r.stderr
           and ("provenance" in r.stderr or "git HEAD" in r.stderr)
           and nopath_cpath.read_bytes() == nopath_orig,
           "apply mode fails closed unchanged when git HEAD cannot be "
           "resolved for provenance")

        # ---- Final summary --------------------------------------------- --
    bad = sum(1 for ok, _ in checks if not ok)
    for ok, what in checks:
        if not ok:
            print("FAIL %s" % what)
    print("test-perf-ratchet-auto-host: PASS=%d FAIL=%d"
          % (len(checks) - bad, bad))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
