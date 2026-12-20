#!/usr/bin/env python3
"""A2-2179 HOST self-tests: three-value perf contracts, downward ratchet helper,
XFAIL baseline guard, and SKIP != PASS required-check enforcement.

Deterministic, 0 MAME boots, 0 Docker, no network, no /tmp scratch (the
temporary fixture lives under build/tmp and is removed on exit).  Exercises
known-good and known-bad cases for both scripts/os-dogfood-score.py and the
ROCK perf contract table in tests/ephyra/src/perf.rs.

Usage: python3 -I -B scripts/test-perf-ratchet-host.py
"""
import contextlib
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
from datetime import datetime, timedelta, timezone
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SCORER = ROOT / "scripts/os-dogfood-score.py"
CONTRACTS = ROOT / "scripts/perf-contracts.json"
PERF_RS = ROOT / "tests/ephyra/src/perf.rs"
PERF_SLICE = ROOT / "tests/ephyra/tests/perf_slice.rs"
CAMPAIGN_CHECK = ROOT / "tests/ephyra/scripts/check-campaign-manifest.py"
MATRIX = ROOT / "scripts/test-command-option-matrix-host.py"
FAILFAST = ROOT / "scripts/test-harness-failfast-host.sh"


def load_module(name, path):
    sys.dont_write_bytecode = True
    spec = importlib.util.spec_from_file_location(name, str(path))
    mod = importlib.util.module_from_spec(spec)
    sys.modules[spec.name] = mod
    spec.loader.exec_module(mod)
    return mod


def run(cmd, timeout=30, env=None):
    return subprocess.run(cmd, cwd=str(ROOT), capture_output=True, text=True,
                          timeout=timeout, env=env)


def main():
    checks = []

    def ck(cond, what):
        checks.append((bool(cond), what))

    scorer = load_module("a2_os_dogfood_score", SCORER)
    try:
        doc = scorer.load_contracts()
        loaded = True
    except Exception as exc:  # pragma: no cover - known-good assertion
        doc = None
        loaded = False
        print("  FAIL contract load: %s" % exc)
    ck(loaded, "known-good scripts/perf-contracts.json loads")
    if doc is None:
        return 1
    ck(not scorer.validate_contract_doc(doc)
       and not scorer.validate_windows_binding(doc),
       "known-good contract document and scorer window binding validate")

    contracts = doc["contracts"]
    dogfood = [c for c in contracts if c["kind"] == "dogfood-latency"]
    rock = [c for c in contracts if c["kind"] == "rock-perf-guardrail"]
    labels = {w[2] for w in list(scorer.WINDOWS) + [scorer.CALIBRATION]}
    ck({c["name"][len("dogfood:"):] for c in dogfood} == labels
       and len(dogfood) == 16,
       "all 16 dogfood workloads are bound to contracts")
    ck({c["name"] for c in rock} == {
        "rock:perf-copyin-ram-0", "rock:perf-copyin-ram-1",
        "rock:perf-copyin-ram-25", "rock:perf-copyin-ram-100",
        "rock:perf-copyin-ram-255", "rock:perf-copyin-ram-256",
        "rock:perf-copyin-ram-600", "rock:perf-copyin-rom-600"},
       "all ROCK perf guardrail workloads are present")
    ck(all(c["objective"] < c["baseline"] < c["ceiling"]
           and c["ceiling"] == scorer.compute_ceiling(
               c["baseline"], c["tolerance_pct"], c["unit"])
           and 0 < c["tolerance_pct"] <= doc["max_tolerance_pct"] <= 25.0
           for c in contracts),
       "every contract has distinct objective/baseline/ceiling and bounded tolerance")
    ck(0 < doc["max_tolerance_pct"] <= 10.0
       and all(c["tolerance_pct"] <= doc["max_tolerance_pct"]
               for c in contracts),
       "all 24 shipped contracts respect the <=10% tolerance cap")
    du = scorer.find_contract(doc, "dogfood:du /bin")
    ck(du["objective"] == 75.0 and du["tolerance_pct"] == 10.0
       and du["baseline"] <= 110.5 and du["ceiling"] <= 121.55
       and du["ceiling"] < 130.0
       and du["ceiling"] == scorer.compute_ceiling(
           du["baseline"], du["tolerance_pct"], "s"),
       "du /bin ceiling derived downward from <=121.55 s (never stale 130 s)")
    w3 = scorer.find_contract(doc, "dogfood:ls -al /")
    ck(w3["xfail_issue"] == "A2-2085" and w3["objective"] == 9.0
       and w3["tolerance_pct"] == 10.0 and w3["baseline"] <= 16.6
       and w3["ceiling"] <= 18.26
       and w3["ceiling"] == scorer.compute_ceiling(
           w3["baseline"], w3["tolerance_pct"], "s")
       and w3["recorded_real_s"] > 0 and w3["recorded_emu_s"] > 0,
       "ls -al / xfail contract records objective/baseline/ceiling bounds")
    ram = scorer.find_contract(doc, "rock:perf-copyin-ram-600")
    rom = scorer.find_contract(doc, "rock:perf-copyin-rom-600")
    ck(ram["objective"] == 7800 and ram["baseline"] <= 8303
       and ram["ceiling"] <= 8984
       and rom["objective"] == 10800 and rom["baseline"] <= 11391
       and rom["ceiling"] <= 12200
       and ram["ceiling"] == scorer.compute_ceiling(
           ram["baseline"], ram["tolerance_pct"], "cycles")
       and rom["ceiling"] == scorer.compute_ceiling(
           rom["baseline"], rom["tolerance_pct"], "cycles"),
       "ROCK anchor contracts track downward-only bounded ceilings")

    # Known-bad contract mutations are rejected.
    def bad(mutator, name="dogfood:du /bin"):
        d = copy.deepcopy(doc)
        mutator(scorer.find_contract(d, name))
        return scorer.validate_contract_doc(d)

    ck(bad(lambda c: c.__setitem__("tolerance_pct", 30.0)),
       "known-bad tolerance above shipped 10% max is rejected")
    ck(bad(lambda c: c.__setitem__("ceiling", 130.0)),
       "known-bad stale 130 s ceiling is rejected")
    ck(bad(lambda c: (c.__setitem__("baseline", 118.18),
                      c.__setitem__("ceiling", 130.0))),
       "known-bad re-derived stale 130 s ceiling via raised baseline "
       "is rejected by the validator (A2-2494)")
    ck(bad(lambda c: c.__setitem__("objective", c["baseline"])),
       "known-bad objective >= baseline is rejected")
    ck(bad(lambda c: c.__setitem__("baseline", c["ceiling"])),
       "known-bad baseline >= ceiling is rejected")
    ck(bad(lambda c: c.__setitem__("qualified", False)),
       "known-bad unqualified baseline is rejected")
    ck(bad(lambda c: c.__setitem__("unit", "parsecs")),
       "known-bad unit is rejected")
    ck(bad(lambda c: c.pop("recorded_real_s"), "dogfood:ls -al /"),
       "known-bad xfail without recorded baseline is rejected")
    def half_utc(c):
        c["recorded_utc"] = "2026-12-20T00:00:00Z"
        c.pop("recorded_sha", None)

    def half_sha(c):
        c["recorded_sha"] = "c" * 40
        c.pop("recorded_utc", None)

    ck(bad(half_utc),
       "known-bad half-stamped provenance (utc only) is rejected")
    ck(bad(half_sha),
       "known-bad half-stamped provenance (sha only) is rejected")

    # Verdict boundaries and SKIP != PASS in the scorer itself (dynamic so a
    # future qualified auto-ratchet never makes this host test stale).
    du_base = float(du["baseline"])
    du_ceil = float(du["ceiling"])
    w3_obj = float(w3["objective"])
    w3_base = float(w3["baseline"])
    w3_ceil = float(w3["ceiling"])
    ck(scorer.latency_verdict(du, 0, None, du_base)[:2] == ("PASS", False),
       "known-good baseline within ceiling is PASS with objective miss")
    ck(scorer.latency_verdict(du, 0, None, du_ceil)[0] == "PASS",
       "known-good value on derived ceiling is PASS")
    ck(scorer.latency_verdict(du, 0, None, du_ceil + 0.01)[0] == "FAIL",
       "known-bad value above ceiling is FAIL")
    ck(scorer.latency_verdict(w3, 0, None, w3_obj + 0.01)[0] == "XFAIL"
       and scorer.latency_verdict(w3, 0, None, w3_base)[0] == "XFAIL",
       "known-gap XFAIL allowed only through qualified baseline")
    ck(scorer.latency_verdict(w3, 0, None, w3_base + 0.01)[0] == "FAIL"
       and scorer.latency_verdict(w3, 0, None, w3_ceil)[0] == "FAIL",
       "known-bad XFAIL cannot conceal deterioration past baseline")
    invalid_reals = (float("nan"), float("inf"), float("-inf"), -0.01, "fast")
    ck(all(scorer.latency_verdict(du, 0, None, v)[0] == "FAIL"
           for v in invalid_reals)
       and all(scorer.latency_verdict(w3, 0, None, v)[0] == "FAIL"
               for v in invalid_reals),
       "known-bad non-finite/negative/non-numeric real is FAIL for PASS and XFAIL")
    parsed = scorer.parse_time_field("real ...\nreal nan\nreal 1.25\n", "real")
    ck(len(parsed) == 3 and parsed[0] is None
       and isinstance(parsed[1], float) and math.isnan(parsed[1])
       and parsed[2] == 1.25,
       "malformed latency value parses positionally as None")
    ck(scorer.parse_time_field("real 1_0\nreal 1.25\n", "real")
       == [None, 1.25],
       "known-bad underscore numeric token parses as None, not 10.0")
    groups = ["real %d\nuser 0.1\nsys 0.0\n" % (i + 1) for i in range(16)]
    recs, rerr = scorer.parse_time_records("".join(groups))
    ck(rerr is None
       and [r["real"] for r in recs] == [float(i + 1) for i in range(16)],
       "known-good time -p records align to all 16 workloads")
    groups_missing = list(groups)
    groups_missing[4] = "user 0.1\nsys 0.0\n"
    recs, rerr = scorer.parse_time_records("".join(groups_missing))
    ck(rerr is None and recs[4]["real"] is None
       and recs[4]["user"] == 0.1
       and all(recs[i]["real"] == float(i + 1)
               for i in range(16) if i != 4),
       "known-bad missing middle real line fails only its slot, no shift")
    recs, rerr = scorer.parse_time_records(
        "".join(groups[:4] + groups[5:]))
    ck(rerr is not None and all(r["real"] is None for r in recs),
       "known-bad missing whole timing triplet fails ambiguous structure closed")
    recs, rerr = scorer.parse_time_records("".join(groups) + "real 99.0\n")
    ck(rerr is not None and all(r["real"] is None for r in recs),
       "known-bad extra recognized timing field fails structure closed")
    try:
        scorer.parse_recorded_utc("٢٠٢٦-12-01T00:00:00Z")
        unicode_utc_rejected = False
    except scorer.ContractError:
        unicode_utc_rejected = True
    ck(unicode_utc_rejected,
       "known-bad Unicode-digit provenance timestamp is rejected")
    missing_rows = [
        {"status": "XFAIL", "ceiling_hook": {}},
        {"status": "XFAIL"},
        {"status": "XFAIL", "ceiling_hook": {"issue": "   "}},
    ]
    ck(scorer.unallowed_xfail_issues(missing_rows, ["unknown", "", "   "])
       == ["unknown"]
       and scorer.unallowed_xfail_issues(
           [{"status": "XFAIL", "ceiling_hook": {"issue": "UNKNOWN"}}],
           ["UNKNOWN"]) == [],
       "known-bad missing/blank XFAIL issue is never allowlisted")
    # A2-2339: strict gate is explicit per XFAIL issue.
    xrow = [{"status": "XFAIL",
             "ceiling_hook": {"issue": w3["xfail_issue"]}}]
    ck(scorer.unallowed_xfail_issues(xrow, []) == [w3["xfail_issue"]]
       and scorer.unallowed_xfail_issues(xrow, [w3["xfail_issue"]]) == []
       and scorer.unallowed_xfail_issues(xrow, ["A2-9999"])
       == [w3["xfail_issue"]]
       and scorer.unallowed_xfail_issues(
           [{"status": "PASS", "ceiling_hook": {"issue": w3["xfail_issue"]}}],
           []) == []
       and scorer.unallowed_xfail_issues(
           [{"status": "FAIL", "ceiling_hook": {"issue": w3["xfail_issue"]}}],
           [w3["xfail_issue"]]) == [],
       "known-good/bad unallowed_xfail_issues: unlisted fails strict, "
       "exact issue allowed, PASS/FAIL rows never XFAIL-concealed")
    sc = scorer.Score()
    sc.add(1, "required skip probe", "SKIP", "not run")
    ck(sc.rows[-1][2] == "FAIL" and "SKIP != PASS" in sc.rows[-1][3],
       "required SKIP scores FAIL, never PASS")
    sc_opt = scorer.Score()
    sc_opt.add(1, "optional skip probe", "SKIP", "not run", required=False)
    ck(sc_opt.rows[-1][2] == "SKIP"
       and sc_opt.counts().get("PASS") is None,
       "optional SKIP is recorded as SKIP, not PASS")

    # CLI --check-contracts known-good.
    r = run([sys.executable, "-I", "-B", str(SCORER), "--check-contracts"])
    ck(r.returncode == 0 and "perf-contracts: PASS 24 contracts" in r.stdout
       and "max_tolerance=10.0%" in r.stdout,
       "CLI --check-contracts accepts known-good table")

    # A2-2376: shipped baselines carry recorded provenance and are fresh;
    # stripping it must fail --require-fresh-baselines (never silent PASS).
    ck(scorer.baseline_freshness_warnings(doc) == [],
       "shipped contracts carry fresh recorded_utc/recorded_sha provenance")
    r = run([sys.executable, "-I", "-B", str(SCORER), "--check-contracts",
             "--require-fresh-baselines"])
    ck(r.returncode == 0 and "STALE" not in r.stderr,
       "CLI --require-fresh-baselines accepts shipped table")
    stripped = copy.deepcopy(doc)
    for c in stripped["contracts"]:
        c.pop("recorded_sha", None)
        c.pop("recorded_utc", None)
    ck(len(scorer.baseline_freshness_warnings(stripped))
       == len(stripped["contracts"]),
       "missing provenance is flagged per contract (A2-2376)")

    # CLI ratchet: proposal vs explicit apply, only down after qualified gain.
    tmp_root = ROOT / "build/tmp"
    tmp_root.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="a22179-ratchet-host-",
                                     dir=str(tmp_root)) as td:
        tdir = Path(td)
        cpath = tdir / "contracts.json"
        # Reset the target contract to its initial stable values in this
        # temp copy so the CLI expectations stay valid after any future
        # qualified auto-ratchet of the repo contract file.
        base_doc = copy.deepcopy(doc)
        scorer.find_contract(base_doc, "dogfood:du /bin").update(
            objective=75.0, baseline=110.5, tolerance_pct=10.0, ceiling=121.55)
        cpath.write_text(json.dumps(base_doc, indent=2) + "\n", encoding="utf-8")
        original = cpath.read_bytes()
        direct_doc = copy.deepcopy(base_doc)
        scorer.ratchet_contract(direct_doc, "du /bin", 100.0,
                                qualified=True, apply=True)
        direct_du = scorer.find_contract(direct_doc, "dogfood:du /bin")
        ck(direct_du["baseline"] == 100.0
           and "recorded_utc" not in direct_du
           and "recorded_sha" not in direct_du
           and not scorer.validate_contract_doc(direct_doc),
           "in-process applied ratchet without fresh pair clears stale provenance")

        r = run([sys.executable, "-I", "-B", str(SCORER), "--contracts",
                 str(cpath), "--ratchet", "du /bin", "--measured", "100",
                 "--qualified"])
        ck(r.returncode == 0 and "PROPOSED" in r.stdout
           and cpath.read_bytes() == original,
           "CLI ratchet proposal without --ratchet-apply writes nothing")

        r = run([sys.executable, "-I", "-B", str(SCORER), "--contracts",
                 str(cpath), "--ratchet", "du /bin", "--measured", "100",
                 "--ratchet-apply"])
        ck(r.returncode == 2 and "REFUSED" in r.stderr
           and cpath.read_bytes() == original,
           "CLI known-bad ratchet --ratchet-apply without --qualified refused")

        head_sha = scorer.qualification_stamp()[1]
        apply_started = datetime.now(timezone.utc).replace(microsecond=0)
        r = run([sys.executable, "-I", "-B", str(SCORER), "--contracts",
                 str(cpath), "--ratchet", "du /bin", "--measured", "100",
                 "--qualified", "--ratchet-apply", "--evidence", "host-selftest"])
        ck(r.returncode == 0 and "APPLIED" in r.stdout
           and "baseline 110.5 -> 100.0 ceiling 121.55 -> 110.0" in r.stdout,
           "CLI qualified improvement ratchets du /bin ceiling down")
        mutated = scorer.load_contracts(cpath)
        du_new = scorer.find_contract(mutated, "dogfood:du /bin")
        ck(du_new["baseline"] == 100.0 and du_new["ceiling"] == 110.0
           and du_new["objective"] == 75.0
           and "qualified ratchet: host-selftest" in du_new["source"],
           "CLI ratchet persisted lower baseline/ceiling with objective fixed")
        apply_finished = datetime.now(timezone.utc) + timedelta(seconds=2)
        ck(du_new.get("recorded_sha") == head_sha
           and apply_started <= scorer.parse_recorded_utc(
               du_new.get("recorded_utc")) <= apply_finished
           and scorer.baseline_freshness_warnings(
               {"contracts": [du_new]},
               now=datetime.now(timezone.utc)) == [],
           "CLI applied ratchet stamps fresh HEAD/timestamp provenance")
        after_apply = cpath.read_bytes()
        r = run([sys.executable, "-I", "-B", str(SCORER), "--contracts",
                 str(cpath), "--ratchet", "du /bin", "--measured", "110.0",
                 "--qualified", "--ratchet-apply"])
        ck(r.returncode == 2 and "REFUSED" in r.stderr
           and cpath.read_bytes() == after_apply,
           "CLI known-bad regression/equal measurement cannot move ceiling up")
        r = run([sys.executable, "-I", "-B", str(SCORER), "--contracts",
                 str(cpath), "--ratchet", "du /bin", "--measured", "100",
                 "--qualified", "--ratchet-apply"])
        ck(r.returncode == 2 and cpath.read_bytes() == after_apply,
           "CLI known-bad repeat at current baseline refused")

        # ROCK contract ratchet via same explicit CLI helper.
        rpath = tdir / "rock.json"
        rock_doc = copy.deepcopy(doc)
        scorer.find_contract(rock_doc, "rock:perf-copyin-ram-600").update(
            objective=7800, baseline=8303, tolerance_pct=8.2, ceiling=8984)
        rpath.write_text(json.dumps(rock_doc, indent=2) + "\n", encoding="utf-8")
        r = run([sys.executable, "-I", "-B", str(SCORER), "--contracts",
                 str(rpath), "--ratchet", "rock:perf-copyin-ram-600",
                 "--measured", "8000", "--qualified", "--ratchet-apply"])
        ck(r.returncode == 0 and "baseline 8303 -> 8000 ceiling 8984 -> 8656"
           in r.stdout,
           "CLI qualified improvement ratchets ROCK RAM cycle ceiling down")
        rock_mutated = scorer.load_contracts(rpath)
        ram_new = scorer.find_contract(rock_mutated, "rock:perf-copyin-ram-600")
        ck(ram_new["baseline"] == 8000 and ram_new["ceiling"] == 8656
           and ram_new["objective"] == 7800
           and ram_new.get("recorded_sha") == head_sha
           and scorer.parse_recorded_utc(ram_new.get("recorded_utc")),
           "ROCK ratchet preserves objective, stamps provenance, validates "
           "new ceiling")
        rock_after = rpath.read_bytes()
        r = run([sys.executable, "-I", "-B", str(SCORER), "--contracts",
                 str(rpath), "--ratchet", "rock:perf-copyin-ram-600",
                 "--measured", "9000", "--qualified", "--ratchet-apply"])
        ck(r.returncode == 2 and rpath.read_bytes() == rock_after,
           "ROCK regression measurement refused without touching repo file")

        # A2-2400: apply mode fails closed when git HEAD cannot be resolved
        # for fresh provenance, rather than writing a half-stamped contract.
        nobin = tdir / "nobin"
        nobin.mkdir()
        noenv = dict(os.environ)
        noenv["PATH"] = str(nobin)
        nopath = tdir / "nopath.json"
        nopath.write_text(json.dumps(base_doc, indent=2) + "\n",
                          encoding="utf-8")
        nopath_orig = nopath.read_bytes()
        r = run([sys.executable, "-I", "-B", str(SCORER), "--contracts",
                 str(nopath), "--ratchet", "du /bin", "--measured", "100",
                 "--qualified", "--ratchet-apply"], env=noenv)
        ck(r.returncode == 2 and "REFUSED" in r.stderr
           and "provenance" in r.stderr
           and nopath.read_bytes() == nopath_orig,
           "CLI --ratchet-apply fails closed unchanged when git HEAD "
           "provenance is unavailable")

        # Known-bad document rejected through the CLI contract checker.
        bad_path = tdir / "bad.json"
        bad_doc = copy.deepcopy(doc)
        scorer.find_contract(bad_doc, "dogfood:du /bin")["tolerance_pct"] = 30.0
        bad_path.write_text(json.dumps(bad_doc), encoding="utf-8")
        r = run([sys.executable, "-I", "-B", str(SCORER), "--contracts",
                 str(bad_path), "--check-contracts"])
        ck(r.returncode == 1 and "perf-contracts: FAIL" in r.stderr,
           "CLI --check-contracts rejects known-bad tolerance above shipped cap")

        # ROCK campaign manifest: a required slice SKIP is not PASS.
        campaign = load_module("a2_check_campaign_manifest", CAMPAIGN_CHECK)
        mf = tdir / "manifest-skip.json"
        skip_manifest = campaign._synthetic_manifest()
        skip_manifest["slices"][0]["status"] = "SKIP"
        mf.write_text(json.dumps(skip_manifest), encoding="utf-8")
        buf = io.StringIO()
        with contextlib.redirect_stdout(buf):
            rc = campaign.check(mf)
        ck(rc == 1 and "SKIP is not PASS" in buf.getvalue(),
           "ROCK campaign manifest rejects required slice SKIP")
        mf_ok = tdir / "manifest-ok.json"
        mf_ok.write_text(json.dumps(campaign._synthetic_manifest()),
                         encoding="utf-8")
        buf_ok = io.StringIO()
        with contextlib.redirect_stdout(buf_ok):
            rc_ok = campaign.check(mf_ok)
        ck(rc_ok == 0 and "PASS" in buf_ok.getvalue(),
           "ROCK campaign manifest accepts known-good full manifest")

        # Command option matrix: SKIP on required command group exits nonzero.
        matrix = load_module("a2_command_option_matrix", MATRIX)
        m_good = matrix.Matrix()
        m_good.add("ls", "-l", "PASS", "ok")
        buf_g = io.StringIO()
        with contextlib.redirect_stdout(buf_g):
            rc_good = m_good.report()
        ck(rc_good == 0, "matrix report accepts known-good PASS row")
        m_skip = matrix.Matrix()
        m_skip.add("sort", "(all)", "SKIP", "build/ports/sbase/src unavailable")
        buf_s = io.StringIO()
        with contextlib.redirect_stdout(buf_s):
            rc_skip = m_skip.report()
        ck(rc_skip == 1 and "required checks reported SKIP" in buf_s.getvalue(),
           "matrix report rejects required-group SKIP (not PASS)")

    # Static ROCK contract wiring: shared JSON + Rust parser/guardrail/ratchet.
    perf_rs = PERF_RS.read_text(encoding="utf-8")
    perf_slice = PERF_SLICE.read_text(encoding="utf-8")
    ck('include_str!("../../../scripts/perf-contracts.json")' in perf_rs
       and "pub fn perf_contracts()" in perf_rs
       and "pub fn parse_perf_contracts(json: &str)" in perf_rs
       and "pub fn ratchet_perf_contract(" in perf_rs
       and "pub fn perf_contract_for_case(" in perf_rs
       and "perf_contract_for_case(&cc)" in perf_rs
       and "ceiling > fitted" in perf_rs,
       "ROCK perf.rs includes shared JSON and enforces ratcheted anchor ceiling")
    ck("fn perf_contracts_three_values_and_ratchet" in perf_slice
       and "ram.ceiling > ram.baseline && ram.ceiling <= 8984.0" in perf_slice
       and "rom.ceiling > rom.baseline && rom.ceiling <= 12200.0" in perf_slice
       and "ratchet_perf_contract(&before, cand, false, true).is_err()"
       in perf_slice
       and "parse_perf_contracts(&mutate_contracts_json" in perf_slice,
       "ROCK perf_slice.rs covers three values, anchors, ratchet, validation")
    ck("pub fn ratchet_perf_contract_stamped(" in perf_rs
       and "recorded_utc.is_some() != c.recorded_sha.is_some()" in perf_rs
       and "must equal qualified baseline" in perf_rs
       and "ratchet_perf_contract_stamped(" in perf_slice
       and "applied.recorded_utc.is_none()" in perf_slice,
       "ROCK perf.rs rejects half provenance/stale EMU and provides stamped ratchet")
    ck("is_ascii_digit" in perf_rs
       and "xfail_issue must be a non-empty string" in perf_rs
       and "seconds measurement must have <= 2 decimals" in perf_rs
       and "2026-+1-01T00:00:00Z" in perf_slice
       and "100.005" in perf_slice,
       "ROCK perf.rs mirrors strict ASCII timestamps, blank XFAIL, and "
       "seconds-precision ratchet guards")

    # Required live OFT checks must not accept their own SKIP text as pass.
    failfast = FAILFAST.read_text(encoding="utf-8")
    for token in ("check-oft-abi", "check-ptmp-clobber", "check-oft-tags"):
        pattern = re.compile(r'case "\$out" in .*%s.*got=1' % re.escape(token))
        matches = pattern.findall(failfast)
        ck(bool(matches) and all('SKIP' not in m for m in matches),
           "harness failfast live %s requires PASS, not SKIP" % token)

    bad_count = 0
    for ok, what in checks:
        if ok:
            print("  ok   %s" % what)
        else:
            bad_count += 1
            print("  FAIL %s" % what)
    passed = len(checks) - bad_count
    print("test-perf-ratchet-host: PASS=%d FAIL=%d" % (passed, bad_count))
    return 1 if bad_count else 0


if __name__ == "__main__":
    sys.exit(main())
