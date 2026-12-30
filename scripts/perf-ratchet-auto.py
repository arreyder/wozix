#!/usr/bin/env python3
"""A2-2195: automatic downward-only ceiling ratchet helper (HOST, 0 boots).

This is the batch/automatic companion to the single-contract ``--ratchet``
CLI in ``scripts/os-dogfood-score.py``.  It reads an independently qualified
measurement document (or a clean dogfood ``scoreboard.json``), finds every
contract with a strictly improved qualified measurement, and either proposes
or atomically applies all downward baseline/ceiling ratchets in one pass.
It reuses ``scripts/os-dogfood-score.py`` as the sole contract/schema and
ratchet authority; no crypto/schema logic is duplicated here.

Input measurement document schema ``a2-perf-measurements-v1``:

    {
      "schema": "a2-perf-measurements-v1",
      "qualified": true,
      "qualified_by": "A2-XXXX or independent verifier",
      "evidence": "path or description",
      "measurements": [
        {"name": "dogfood:du /bin", "measured": 100.0},
        {"name": "rock:perf-copyin-ram-600", "measured": 8000}
      ]
    }

``--from-scoreboard FILE`` instead derives the dogfood measurements from a
scorer ``scoreboard.json``; it requires ``--qualified-by`` and ``--evidence``
on the CLI and rejects any incomplete/failed/unrun scoreboard.  Both modes
require the explicit ``--qualified`` assertion, and nothing is written unless
``--ratchet-apply`` is also passed.

Fail-closed batch semantics:
  * unknown/invalid/duplicate measurements or malformed contract file refuse
    the whole batch;
  * a measurement equal to the current baseline is reported UNCHANGED and is
    not an error;
  * a measurement above the baseline is a regression and refuses the batch;
  * a measurement at or below the aspirational objective requires an explicit
    objective update first (objectives are never auto-changed);
  * any canonical ratchet refusal refuses the batch and writes nothing;
  * when all checks pass and ``--ratchet-apply`` is given, the updated
    contract document is validated, every applied contract is stamped with
    fresh recorded_utc/recorded_sha provenance from the canonical scorer's
    qualification_stamp(), and the document is written atomically once
    (A2-2400: unresolved git HEAD or invalid provenance refuses the batch
    unchanged instead of writing stale provenance).

Exit codes: 0 success (proposal/applied/no changes), 2 refused/usage/read
error.  All known-bad cases leave the contract file byte-identical.
"""
import argparse
import copy
import importlib.util
import json
import math
import sys
from decimal import Decimal
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SCORER_PATH = ROOT / "scripts" / "os-dogfood-score.py"
MEASUREMENTS_SCHEMA = "a2-perf-measurements-v1"
RESULT_SCHEMA = "a2-perf-ratchet-auto-result/1"


class AutoRatchetError(ValueError):
    """Malformed measurement input or refused automatic ratchet batch."""


def _load_scorer():
    sys.dont_write_bytecode = True
    spec = importlib.util.spec_from_file_location("a2_os_dogfood_score",
                                                  str(SCORER_PATH))
    mod = importlib.util.module_from_spec(spec)
    sys.modules[spec.name] = mod
    spec.loader.exec_module(mod)
    return mod


SCORER = _load_scorer()


def _nonempty_str(value, what):
    if not isinstance(value, str) or not value.strip():
        raise AutoRatchetError("%s must be a non-empty string" % what)
    return value


def _finite_number(value, what):
    if isinstance(value, bool) or not isinstance(value, (int, float)):
        raise AutoRatchetError("%s must be a JSON number" % what)
    if not math.isfinite(value):
        raise AutoRatchetError("%s must be finite" % what)
    return value


def validate_measurement_doc(doc):
    """Return a list of closed-schema validation errors."""
    errors = []
    if not isinstance(doc, dict):
        return ["measurement document must be a JSON object"]
    allowed = {"schema", "qualified", "qualified_by", "evidence",
               "measurements"}
    unknown = sorted(set(doc) - allowed)
    if unknown:
        errors.append("unknown top-level field(s): %s" % ", ".join(unknown))
    for key in sorted(allowed - set(doc)):
        errors.append("missing %s" % key)
    if doc.get("schema") != MEASUREMENTS_SCHEMA:
        errors.append("schema: %r != %r"
                      % (doc.get("schema"), MEASUREMENTS_SCHEMA))
    if doc.get("qualified") is not True:
        errors.append("qualified must be true (JSON boolean)")
    for key in ("qualified_by", "evidence"):
        if not isinstance(doc.get(key), str) or not doc.get(key, "").strip():
            errors.append("%s must be a non-empty string" % key)
    ms = doc.get("measurements")
    if not isinstance(ms, list) or not ms:
        errors.append("measurements must be a non-empty list")
        return errors
    seen = set()
    for idx, item in enumerate(ms):
        where = "measurements[%d]" % idx
        if not isinstance(item, dict):
            errors.append("%s must be an object" % where)
            continue
        keys = set(item)
        if keys - {"name", "measured"}:
            errors.append("%s unknown field(s): %s"
                          % (where, ", ".join(sorted(keys - {"name", "measured"}))))
        if "name" not in item or "measured" not in item:
            errors.append("%s requires name and measured" % where)
            continue
        name = item.get("name")
        if not isinstance(name, str) or not name.strip():
            errors.append("%s.name must be a non-empty string" % where)
        elif name in seen:
            errors.append("duplicate measurement for %s" % name)
        else:
            seen.add(name)
        try:
            _finite_number(item.get("measured"), where + ".measured")
        except AutoRatchetError as exc:
            errors.append(str(exc))
    return errors


def load_measurement_doc(path):
    p = Path(path)
    try:
        raw = p.read_text(encoding="utf-8")
        doc = json.loads(raw)
    except OSError as exc:
        raise AutoRatchetError("cannot read %s: %s" % (p, exc))
    except (json.JSONDecodeError, UnicodeDecodeError) as exc:
        raise AutoRatchetError("invalid JSON in %s: %s" % (p, exc))
    errors = validate_measurement_doc(doc)
    if errors:
        raise AutoRatchetError("invalid measurement document: "
                               + "; ".join(errors))
    return doc


def measurements_from_scoreboard(path, contracts_doc, qualified_by, evidence):
    """Derive all dogfood measurements from a clean scorer scoreboard."""
    qualified_by = _nonempty_str(qualified_by, "qualified_by")
    evidence = _nonempty_str(evidence, "evidence")
    p = Path(path)
    try:
        doc = json.loads(p.read_text(encoding="utf-8"))
    except OSError as exc:
        raise AutoRatchetError("cannot read scoreboard %s: %s" % (p, exc))
    except (json.JSONDecodeError, UnicodeDecodeError) as exc:
        raise AutoRatchetError("invalid JSON in scoreboard %s: %s" % (p, exc))
    if not isinstance(doc, dict):
        raise AutoRatchetError("scoreboard must be a JSON object")
    if doc.get("perf_contract_schema") != SCORER.CONTRACT_SCHEMA:
        raise AutoRatchetError(
            "scoreboard perf_contract_schema %r != %r"
            % (doc.get("perf_contract_schema"), SCORER.CONTRACT_SCHEMA))
    rows = doc.get("latency")
    if not isinstance(rows, list) or not rows:
        raise AutoRatchetError("scoreboard latency rows missing/empty")
    expected = [c["name"] for c in contracts_doc["contracts"]
                if c.get("kind") == "dogfood-latency"]
    expected_set = set(expected)
    by_name = {}
    for idx, row in enumerate(rows):
        where = "latency[%d]" % idx
        if not isinstance(row, dict):
            raise AutoRatchetError("%s must be an object" % where)
        name = row.get("contract_name")
        if not isinstance(name, str) or name not in expected_set:
            raise AutoRatchetError("%s unknown dogfood contract %r"
                                   % (where, name))
        if name in by_name:
            raise AutoRatchetError("duplicate scoreboard row for %s" % name)
        # A2-2468: only a genuine JSON integer 0 is a clean rc.  Python's
        # equality would otherwise accept False/0.0 as a clean run.
        rc = row.get("rc")
        if isinstance(rc, bool) or not isinstance(rc, int) or rc != 0:
            raise AutoRatchetError("%s rc=%r is not a clean run"
                                   % (name, rc))
        if row.get("status") not in ("PASS", "XFAIL"):
            raise AutoRatchetError("%s status %r is not PASS/XFAIL"
                                   % (name, row.get("status")))
        real = row.get("guest_real_s")
        try:
            _finite_number(real, name + ".guest_real_s")
        except AutoRatchetError as exc:
            raise AutoRatchetError(str(exc))
        if real <= 0:
            raise AutoRatchetError("%s guest_real_s must be > 0" % name)
        # A2-2254: never trust the recorded status string.  Recompute the
        # verdict against the current contract so a stale or forged
        # scoreboard cannot use XFAIL (or PASS) to conceal a measurement
        # that deteriorated past the qualified baseline/ceiling.
        contract = next(c for c in contracts_doc["contracts"]
                        if c["name"] == name)
        want_status = SCORER.latency_verdict(contract, row.get("rc"),
                                             None, real)[0]
        if row.get("status") != want_status:
            raise AutoRatchetError(
                "%s status %r is not the recomputed verdict %r for "
                "guest_real_s=%r against baseline=%r ceiling=%r"
                % (name, row.get("status"), want_status, real,
                   contract["baseline"], contract["ceiling"]))
        by_name[name] = real
    missing = sorted(expected_set - set(by_name))
    if missing:
        raise AutoRatchetError("scoreboard missing dogfood contract(s): %s"
                               % ", ".join(missing))
    md = {
        "schema": MEASUREMENTS_SCHEMA,
        "qualified": True,
        "qualified_by": qualified_by,
        "evidence": evidence,
        "measurements": [{"name": name, "measured": by_name[name]}
                         for name in expected],
    }
    errors = validate_measurement_doc(md)
    if errors:
        raise AutoRatchetError("derived measurements invalid: "
                               + "; ".join(errors))
    return md


def _measurement_value(contract, measured):
    try:
        m = SCORER._decimal(measured, "measured")
    except SCORER.ContractError as exc:
        raise AutoRatchetError(str(exc))
    if m <= 0:
        raise AutoRatchetError("measured value must be > 0")
    if contract["unit"] == "cycles":
        if m != m.to_integral_value():
            raise AutoRatchetError(
                "measured value %s must be an integral cycle count" % measured)
        return int(m)
    if m != m.quantize(Decimal("0.01")):
        raise AutoRatchetError(
            "measured value %s must have <= 2 decimal places"
            % measured)
    return float(m)


def _refused_result(errors, qualified, results=None):
    results = results or []
    for r in results:
        if r.get("status") == "PROPOSED":
            r["status"] = "SKIPPED"
            r["reason"] = "batch refused; nothing applied"
    return {
        "schema": RESULT_SCHEMA,
        "qualified": bool(qualified),
        "refused": True,
        "applied": False,
        "changed": False,
        "results": results,
        "errors": list(errors),
    }


def auto_ratchet(doc, measurement_doc, *, qualified=False, apply=False,
                 extra_evidence="", recorded_utc=None, recorded_sha=None):
    """Plan/apply all eligible downward ratchets for a measurement document.

    Returns a deterministic result dict.  ``doc`` is mutated only when the
    batch is valid, ``qualified`` is true, ``apply`` is true, and at least
    one contract ratchets downward; otherwise the caller's ``doc`` is left
    byte-for-byte unchanged.  A2-2400/A2-2431: when applying, every
    ratcheted contract gets fresh recorded_utc/recorded_sha provenance
    (derived from the canonical scorer's qualification_stamp when neither
    is supplied); a half-supplied provenance pair or an unresolvable git
    HEAD refuses the whole batch instead of writing mixed, stale or
    half-stamped provenance.
    """
    if not isinstance(doc, dict):
        return _refused_result(["invalid perf contracts: document must be an object"],
                               qualified)
    errors = list(SCORER.validate_contract_doc(doc)) \
        + list(SCORER.validate_windows_binding(doc))
    if errors:
        return _refused_result(["invalid perf contracts: " + "; ".join(errors)],
                               qualified)
    errors = validate_measurement_doc(measurement_doc)
    if errors:
        return _refused_result(["invalid measurement document: "
                                + "; ".join(errors)], qualified)
    if not qualified:
        return _refused_result(["ratchet refused: explicit --qualified is required"],
                               False)
    if extra_evidence is not None and not isinstance(extra_evidence, str):
        return _refused_result(["extra evidence must be a string"], qualified)

    stamp_utc = stamp_sha = None
    if apply:
        # A2-2431: reject a half-supplied pair instead of silently filling
        # the missing half from HEAD; supply both or neither.
        if (recorded_utc is None) != (recorded_sha is None):
            return _refused_result(
                ["ratchet provenance refused: recorded_utc and recorded_sha "
                 "must be supplied together"], qualified)
        if recorded_utc is None:
            try:
                default_utc, default_sha = SCORER.qualification_stamp()
            except SCORER.ContractError as exc:
                return _refused_result(
                    ["ratchet provenance refused: %s" % exc], qualified)
            recorded_utc, recorded_sha = default_utc, default_sha
        try:
            SCORER.parse_recorded_utc(recorded_utc, "recorded_utc")
            SCORER.validate_recorded_sha(recorded_sha, "recorded_sha")
        except SCORER.ContractError as exc:
            return _refused_result(
                ["ratchet provenance refused: %s" % exc], qualified)
        stamp_utc, stamp_sha = recorded_utc, recorded_sha

    contract_by_name = {c["name"]: c for c in doc["contracts"]}
    normalized = {}
    errors = []
    for item in measurement_doc["measurements"]:
        name = item["name"]
        contract = contract_by_name.get(name)
        if contract is None:
            errors.append("unknown perf contract: %s" % name)
            continue
        try:
            normalized[name] = _measurement_value(contract,
                                                  item["measured"])
        except AutoRatchetError as exc:
            errors.append("%s: %s" % (name, exc))
    if errors:
        return _refused_result(errors, qualified)

    qual_by = _nonempty_str(measurement_doc["qualified_by"], "qualified_by")
    ev = _nonempty_str(measurement_doc["evidence"], "evidence")
    if extra_evidence:
        ev = "%s; %s" % (ev, extra_evidence)
    ratchet_evidence = "auto-ratchet %s: %s" % (qual_by, ev)

    work = copy.deepcopy(doc)
    results = []
    errors = []
    for contract in work["contracts"]:
        name = contract["name"]
        if name not in normalized:
            continue
        measured_val = normalized[name]
        m = Decimal(str(measured_val))
        old_base = contract["baseline"]
        old_ceil = contract["ceiling"]
        objective = contract["objective"]
        entry = {
            "name": name,
            "measured": measured_val,
            "status": "UNCHANGED",
            "old_baseline": old_base,
            "new_baseline": old_base,
            "old_ceiling": old_ceil,
            "new_ceiling": old_ceil,
            "objective": objective,
            "reason": "",
        }
        base_d = Decimal(str(old_base))
        obj_d = Decimal(str(objective))
        if m == base_d:
            entry["reason"] = "equal to current qualified baseline"
            results.append(entry)
            continue
        if m > base_d:
            msg = ("%s: measured %s > qualified baseline %s; "
                   "regression cannot ratchet ceilings up"
                   % (name, measured_val, old_base))
            entry["status"] = "REFUSED"
            entry["reason"] = msg
            results.append(entry)
            errors.append(msg)
            continue
        if m <= obj_d:
            msg = ("%s: measured %s is at/below aspirational objective %s; "
                   "lower the objective explicitly before ratcheting"
                   % (name, measured_val, objective))
            entry["status"] = "REFUSED"
            entry["reason"] = msg
            results.append(entry)
            errors.append(msg)
            continue
        try:
            res = SCORER.ratchet_contract(
                work, name, measured_val, qualified=True, apply=True,
                evidence=ratchet_evidence,
                recorded_utc=stamp_utc, recorded_sha=stamp_sha)
        except SCORER.ContractError as exc:
            msg = "%s: %s" % (name, exc)
            entry["status"] = "REFUSED"
            entry["reason"] = msg
            results.append(entry)
            errors.append(msg)
            continue
        entry["status"] = "PROPOSED"
        entry["new_baseline"] = res["new_baseline"]
        entry["new_ceiling"] = res["new_ceiling"]
        entry["reason"] = "qualified improvement"
        results.append(entry)

    if errors:
        return _refused_result(errors, qualified, results)
    errors = list(SCORER.validate_contract_doc(work)) \
        + list(SCORER.validate_windows_binding(work))
    if errors:
        return _refused_result(["ratchet produced invalid contracts: "
                                + "; ".join(errors)], qualified, results)
    changed = any(r["status"] == "PROPOSED" for r in results)
    applied = bool(apply and changed)
    if applied:
        for r in results:
            if r["status"] == "PROPOSED":
                r["status"] = "APPLIED"
        doc["contracts"] = copy.deepcopy(work["contracts"])
    return {
        "schema": RESULT_SCHEMA,
        "qualified": True,
        "qualified_by": qual_by,
        "refused": False,
        "applied": applied,
        "changed": changed,
        "results": results,
        "errors": [],
    }


def _emit(result, as_json):
    if as_json:
        print(json.dumps(result, sort_keys=True, separators=(",", ":")))
    else:
        for r in result["results"]:
            st = r["status"]
            if st in ("PROPOSED", "APPLIED"):
                print("perf-ratchet-auto: %s %s baseline %s -> %s "
                      "ceiling %s -> %s objective %s"
                      % (st, r["name"], r["old_baseline"],
                         r["new_baseline"], r["old_ceiling"],
                         r["new_ceiling"], r["objective"]))
            elif st == "UNCHANGED":
                print("perf-ratchet-auto: UNCHANGED %s at baseline %s"
                      % (r["name"], r["old_baseline"]))
            else:
                print("perf-ratchet-auto: %s %s: %s"
                      % (st, r["name"], r["reason"]))
        for err in result["errors"]:
            print("perf-ratchet-auto: REFUSED %s" % err, file=sys.stderr)


def main(argv=None):
    ap = argparse.ArgumentParser(
        description="Automatic downward-only perf ceiling ratchet (HOST)")
    ap.add_argument("--contracts", default=None,
                    help="contract JSON (default: scripts/perf-contracts.json)")
    src = ap.add_mutually_exclusive_group(required=True)
    src.add_argument("--measurements", metavar="FILE",
                     help="qualified measurement document "
                          "(schema a2-perf-measurements-v1)")
    src.add_argument("--from-scoreboard", metavar="FILE",
                     help="derive dogfood measurements from a clean "
                          "scoreboard.json")
    ap.add_argument("--qualified", action="store_true",
                    help="explicit independent-qualification assertion "
                         "(required in both modes)")
    ap.add_argument("--ratchet-apply", action="store_true",
                    help="write all downward ratchets atomically (default: "
                         "proposal only)")
    ap.add_argument("--qualified-by", default=None,
                    help="qualifier name for --from-scoreboard mode")
    ap.add_argument("--evidence", default=None,
                    help="qualification evidence (required in scoreboard "
                         "mode; optional extra evidence in measurements mode)")
    ap.add_argument("--json", action="store_true",
                    help="emit deterministic JSON result")
    args = ap.parse_args(argv)

    contract_path = Path(args.contracts) if args.contracts \
        else SCORER.CONTRACTS_PATH

    def fail(msg):
        _emit(_refused_result([msg], args.qualified), args.json)
        return 2

    try:
        doc = SCORER.load_contracts(contract_path)
    except SCORER.ContractError as exc:
        return fail(str(exc))

    try:
        if args.from_scoreboard:
            md = measurements_from_scoreboard(
                args.from_scoreboard, doc, args.qualified_by, args.evidence)
            extra_evidence = ""
        else:
            if args.qualified_by is not None:
                raise AutoRatchetError(
                    "--qualified-by is only valid with --from-scoreboard")
            md = load_measurement_doc(args.measurements)
            extra_evidence = args.evidence or ""
    except AutoRatchetError as exc:
        return fail(str(exc))

    result = auto_ratchet(doc, md, qualified=args.qualified,
                          apply=args.ratchet_apply,
                          extra_evidence=extra_evidence)
    if result["refused"]:
        _emit(result, args.json)
        return 2
    if result["applied"]:
        try:
            SCORER.write_contracts_atomic(contract_path, doc)
        except OSError as exc:
            failed = dict(result)
            failed.update(refused=True, applied=False, changed=False,
                          errors=["cannot write %s: %s"
                                  % (contract_path, exc)])
            failed["results"] = [dict(r) for r in result["results"]]
            for r in failed["results"]:
                if r.get("status") == "APPLIED":
                    r["status"] = "SKIPPED"
                    r["reason"] = "write failed; nothing applied"
            _emit(failed, args.json)
            return 2
    _emit(result, args.json)
    if result["applied"]:
        if not args.json:
            print("perf-ratchet-auto: applied %d ratchet(s) to %s"
                  % (sum(1 for r in result["results"]
                         if r["status"] == "APPLIED"), contract_path))
    elif result["changed"]:
        if not args.json:
            print("perf-ratchet-auto: proposal only; "
                  "pass --qualified --ratchet-apply to write")
    else:
        if not args.json:
            print("perf-ratchet-auto: NO CHANGES (%d measurement(s), "
                  "0 improvements)" % len(result["results"]))
    return 0


if __name__ == "__main__":
    sys.exit(main())
