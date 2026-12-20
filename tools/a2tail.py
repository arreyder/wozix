#!/usr/bin/env python3
"""a2tail -- workstation concurrency tail-latency harness (A2-2185/A2-2203/A2-2208/A2-2239).

Host-only harness and deterministic discrete-event model for interactive
responsiveness under concurrent load: HTTP requests + background filesystem
traversal + 1..4 interactive users.  It reports p50/p95/p99 latency and
throughput per workload and gates them with three-value contracts
(objective / qualified baseline / enforced regression bound) aligned with
the A2-2179 perf-contract conventions.  A2-2203 adds the canonical
``a2-perf-contracts-v1`` latency projection (all p50/p95/p99 cells across
interactive, HTTP and FS workloads for 1..4 users), validated through the
``scripts/os-dogfood-score.py`` contract validator and ceiling arithmetic.
A2-2239 adds per-user HTTP and FS throughput floors for users 1..3 so every
workload has explicit throughput thresholds at 1..4 users.

Two input modes share one evaluator:

* ``--sim`` (default) runs the deterministic 60 Hz tick model described by
  ``tests/perf/workstation-tail-latency.json``.  Same scenario + seed always
  produces byte-identical JSON; this is the CI mode (no sockets, no MAME).
* ``--samples FILE`` ingests measured ``a2-tail-samples-v1`` JSON collected
  by the MAME/ROCK scenario in the same scenario spec.  Missing or skipped
  required runs/workloads yield ``SKIP`` (exit 3), never ``PASS`` (exit 0).

An optional scenario ``interactive_forms`` matrix (A2-2208) rotates typed
command probes (e.g. ``ls -al /``, ``ls -a /``, ``ls -l /``, ``ls -d /``,
``ls -C /``, ``ls -R /etc``, ``du -s /bin``, ``wc -l /etc/motd``) through
the same concurrent scheduler.  Per-form p50/p95/p99/max/mean and throughput
are emitted in ``form_metrics`` and gated by explicit three-value form
contracts (``form: "<command>"``) at users=4; measured interactive samples
carry ``"form"`` and a missing form is SKIP, never PASS.

Let ``N`` be the interactive user count and ``W`` the observed window in
seconds.  Latency metrics are seconds (nearest-rank percentiles over all
probes/requests/traversals in the window); throughput is operations/second
(plus bytes/s or entries/s where meaningful).  All emissions are pure.

Run tests:  python3 -I -B tools/test-a2tail.py
"""
from __future__ import annotations

import argparse
import importlib.util
import json
import math
import random
import sys
from collections import deque
from dataclasses import dataclass
from pathlib import Path
from typing import Any

__all__ = [
    "TailError", "SCENARIO_SCHEMA", "SAMPLES_SCHEMA", "RESULT_SCHEMA",
    "CONTRACTS_SCHEMA", "MAME_ROCK_SPEC_SCHEMA", "REQUIRED_WORKLOADS",
    "REQUIRED_METRICS", "CANONICAL_CONTRACTS_SCHEMA",
    "CANONICAL_CONTRACTS_PATH", "CANONICAL_SCORER_PATH",
    "default_canonical_contracts_path", "load_canonical_contracts",
    "validate_canonical_contracts", "load_scenario", "validate_scenario",
    "validate_contracts", "compute_ceiling", "compute_floor",
    "simulate_scenario", "evaluate_samples", "evaluate_result",
    "percentile", "self_test",
]

SCENARIO_SCHEMA = "a2-tail-scenario-v1"
SAMPLES_SCHEMA = "a2-tail-samples-v1"
RESULT_SCHEMA = "a2-tail-result-v1"
CONTRACTS_SCHEMA = "a2-tail-contracts-v1"
MAME_ROCK_SPEC_SCHEMA = "a2-tail-mame-rock-spec-v1"
CANONICAL_CONTRACTS_SCHEMA = "a2-perf-contracts-v1"
CANONICAL_CONTRACT_KIND = "rock-perf-guardrail"
CANONICAL_CONTRACT_UNIT = "cycles"
CANONICAL_CONTRACT_PREFIX = "rock:"
CANONICAL_SCORER_PATH = (Path(__file__).resolve().parents[1] /
                         "scripts" / "os-dogfood-score.py")
REQUIRED_WORKLOADS = ("fs", "http", "interactive")
SCHED_PRIORITY = ("interactive", "http", "fs")
REQUIRED_METRICS = ("p50_s", "p95_s", "p99_s")
FORM_METRICS = ("p50_s", "p95_s", "p99_s", "max_s", "mean_s")
VALID_USERS = (1, 2, 3, 4)
MAX_TOLERANCE_PCT = 25.0
MAX_FORMS = 32
DEFAULT_QUANTUM_HZ = 60
DEFAULT_DRAIN_LIMIT_S = 10.0
MAX_EVENTS_PER_RUN = 200000
ABS_TOL = 1e-9

EXIT_PASS = 0
EXIT_FAIL = 1
EXIT_ERROR = 2
EXIT_SKIP = 3

_CANONICAL_SCORER = None


def default_canonical_contracts_path() -> Path:
    return (Path(__file__).resolve().parents[1] / "tests" / "perf" /
            "workstation-tail-contracts.json")


CANONICAL_CONTRACTS_PATH = default_canonical_contracts_path()


class TailError(ValueError):
    """Invalid scenario, contract, result, or sample document."""


@dataclass(frozen=True)
class Contract:
    name: str
    kind: str
    unit: str
    direction: str
    workload: str
    metric: str
    users: int
    objective: float
    baseline: float
    tolerance_pct: float
    bound: float  # ceiling for lower-is-better; floor for higher-is-better
    qualified: bool
    qualified_by: str
    source: str
    xfail_issue: str | None = None
    form: str | None = None


# ---------------------------------------------------------------------------
# numeric / contract helpers (A2-2179-compatible three-value conventions)

def _number(value: Any, what: str) -> float:
    if isinstance(value, bool) or not isinstance(value, (int, float)):
        raise TailError("%s: expected a finite number, got %r" % (what, value))
    number = float(value)
    if not math.isfinite(number):
        raise TailError("%s: expected a finite number, got %r" % (what, value))
    return number


def _positive(value: Any, what: str) -> float:
    number = _number(value, what)
    if number <= 0:
        raise TailError("%s: expected > 0, got %r" % (what, value))
    return number


def _nonneg(value: Any, what: str) -> float:
    number = _number(value, what)
    if number < 0:
        raise TailError("%s: expected >= 0, got %r" % (what, value))
    return number


def _integer(value: Any, what: str, lo: int, hi: int | None = None) -> int:
    if isinstance(value, bool) or not isinstance(value, int):
        raise TailError("%s: expected an integer, got %r" % (what, value))
    if value < lo or (hi is not None and value > hi):
        limit = "%d..%s" % (lo, hi if hi is not None else "")
        raise TailError("%s: %d out of range %s" % (what, value, limit))
    return value


def compute_ceiling(baseline: float, tolerance_pct: float, unit: str = "s") -> float:
    """Derive an upper regression ceiling (A2-2179 convention).

    Seconds round up to 0.01 s so the stored ceiling is never below
    baseline * (1 + tolerance).  Integer-like units round up to an integer.
    """
    base = _positive(baseline, "baseline")
    tol = _number(tolerance_pct, "tolerance_pct")
    if tol <= 0 or tol > MAX_TOLERANCE_PCT:
        raise TailError("tolerance_pct must be in (0, %s]" % MAX_TOLERANCE_PCT)
    raw = base * (100.0 + tol) / 100.0
    if unit == "s":
        return math.ceil(round(raw * 100.0, 9)) / 100.0
    return float(math.ceil(raw - ABS_TOL))


def compute_floor(baseline: float, tolerance_pct: float, unit: str = "ops/s") -> float:
    """Derive a lower regression floor for higher-is-better throughput.

    Throughput units round down to 0.01 ops/s so the stored floor is never
    above baseline * (1 - tolerance).
    """
    base = _positive(baseline, "baseline")
    tol = _number(tolerance_pct, "tolerance_pct")
    if tol <= 0 or tol > MAX_TOLERANCE_PCT:
        raise TailError("tolerance_pct must be in (0, %s]" % MAX_TOLERANCE_PCT)
    raw = base * (100.0 - tol) / 100.0
    if unit == "s":
        return math.floor(round(raw * 100.0, 9)) / 100.0
    return math.floor(round(raw * 100.0, 9)) / 100.0


def validate_contracts(doc: Any, where: str = "contracts",
                       form_names: list[str] | None = None) -> list:
    """Validate and return normalized contracts from a contract document.

    When the scenario declares interactive command forms, ``form_names`` is the
    closed set of allowed form selectors; a form contract must name one of them.
    """
    if not isinstance(doc, dict):
        raise TailError("%s: expected an object" % where)
    if doc.get("schema") != CONTRACTS_SCHEMA:
        raise TailError("%s.schema: expected %r, got %r" %
                        (where, CONTRACTS_SCHEMA, doc.get("schema")))
    max_tol = _number(doc.get("max_tolerance_pct"), where + ".max_tolerance_pct")
    if max_tol <= 0 or max_tol > MAX_TOLERANCE_PCT:
        raise TailError("%s.max_tolerance_pct: must be in (0, %s]" %
                        (where, MAX_TOLERANCE_PCT))
    raw_contracts = doc.get("contracts")
    if not isinstance(raw_contracts, list) or not raw_contracts:
        raise TailError("%s.contracts: expected a non-empty list" % where)
    contracts = []
    names = set()
    coverage = set()
    throughput_seen = False
    for index, raw in enumerate(raw_contracts):
        what = "%s.contracts[%d]" % (where, index)
        if not isinstance(raw, dict):
            raise TailError("%s: expected an object" % what)
        name = raw.get("name")
        if not isinstance(name, str) or not name:
            raise TailError("%s.name: expected a non-empty string" % what)
        if name in names:
            raise TailError("%s.name: duplicate contract %s" % (where, name))
        names.add(name)
        kind = raw.get("kind")
        if kind not in ("workstation-tail-latency", "workstation-throughput"):
            raise TailError("%s.kind: expected workstation-tail-latency or "
                            "workstation-throughput" % what)
        direction = raw.get("direction")
        if direction not in ("lower", "higher"):
            raise TailError("%s.direction: expected lower or higher" % what)
        if kind == "workstation-tail-latency" and direction != "lower":
            raise TailError("%s: latency contracts must be lower-is-better" % what)
        if kind == "workstation-throughput" and direction != "higher":
            raise TailError("%s: throughput contracts must be higher-is-better" % what)
        workload = raw.get("workload")
        if workload not in REQUIRED_WORKLOADS:
            raise TailError("%s.workload: expected one of %s" %
                            (what, ", ".join(REQUIRED_WORKLOADS)))
        metric = raw.get("metric")
        allowed = {
            "interactive": ("p50_s", "p95_s", "p99_s", "max_s", "mean_s",
                            "throughput_ops_s"),
            "http": ("p50_s", "p95_s", "p99_s", "max_s", "mean_s",
                     "throughput_ops_s", "throughput_bytes_s"),
            "fs": ("p50_s", "p95_s", "p99_s", "max_s", "mean_s",
                   "throughput_ops_s", "throughput_entries_s"),
        }[workload]
        if metric not in allowed:
            raise TailError("%s.metric: %r is not a %s metric (allowed: %s)" %
                            (what, metric, workload, ", ".join(allowed)))
        if direction == "lower" and not metric.endswith("_s"):
            raise TailError("%s.metric: lower-bound contracts need a latency "
                            "metric in seconds" % what)
        if direction == "higher" and not metric.startswith("throughput_"):
            raise TailError("%s.metric: higher-bound contracts need a "
                            "throughput metric" % what)
        form = raw.get("form")
        if form is not None:
            if not isinstance(form, str) or not form:
                raise TailError("%s.form: expected a non-empty string" % what)
            if workload != "interactive":
                raise TailError("%s.form: only interactive workload contracts "
                                "may select a form" % what)
            if direction != "lower" or kind != "workstation-tail-latency":
                raise TailError("%s.form: form contracts must be lower-bound "
                                "latency contracts" % what)
            if metric not in FORM_METRICS:
                raise TailError("%s.form: form metric must be one of %s" %
                                (what, ", ".join(FORM_METRICS)))
            if form_names is None:
                raise TailError("%s.form: scenario declares no interactive_forms" %
                                what)
            if form not in form_names:
                raise TailError("%s.form: unknown interactive form %r" % (what, form))
        users = _integer(raw.get("users"), what + ".users", 1, 4)
        unit = raw.get("unit")
        if direction == "lower" and unit != "s":
            raise TailError("%s.unit: latency contracts use 's'" % what)
        if direction == "higher" and unit not in ("ops/s", "req/s", "entries/s"):
            raise TailError("%s.unit: throughput contracts use ops/s, req/s "
                            "or entries/s" % what)
        objective = _positive(raw.get("objective"), what + ".objective")
        baseline = _positive(raw.get("baseline"), what + ".baseline")
        tolerance = _number(raw.get("tolerance_pct"), what + ".tolerance_pct")
        if tolerance <= 0 or tolerance > max_tol:
            raise TailError("%s.tolerance_pct: must be in (0, %s]" %
                            (what, max_tol))
        qualified = raw.get("qualified")
        if qualified is not True:
            raise TailError("%s.qualified: gated contracts must be qualified" % what)
        qualified_by = raw.get("qualified_by")
        source = raw.get("source")
        if not isinstance(qualified_by, str) or not qualified_by:
            raise TailError("%s.qualified_by: expected non-empty string" % what)
        if not isinstance(source, str) or not source:
            raise TailError("%s.source: expected non-empty string" % what)
        xfail = raw.get("xfail_issue")
        if xfail is not None and (not isinstance(xfail, str) or not xfail):
            raise TailError("%s.xfail_issue: expected non-empty string" % what)

        if direction == "lower":
            if not objective < baseline:
                raise TailError("%s: objective %s must be < baseline %s" %
                                (what, objective, baseline))
            bound = _positive(raw.get("ceiling"), what + ".ceiling")
            want = compute_ceiling(baseline, tolerance, "s")
            if abs(bound - want) > 1e-9:
                raise TailError("%s.ceiling: %s != baseline+tolerance %s" %
                                (what, bound, want))
            if not baseline < bound:
                raise TailError("%s: baseline %s must be < ceiling %s" %
                                (what, baseline, bound))
            if "floor" in raw:
                raise TailError("%s: lower-bound contract must not set floor" % what)
            if xfail is not None and not baseline > objective:
                raise TailError("%s: xfail contract needs baseline > objective" % what)
        else:
            if not objective > baseline:
                raise TailError("%s: objective %s must be > baseline %s" %
                                (what, objective, baseline))
            bound = _positive(raw.get("floor"), what + ".floor")
            want = compute_floor(baseline, tolerance, unit)
            if abs(bound - want) > 1e-9:
                raise TailError("%s.floor: %s != baseline-tolerance %s" %
                                (what, bound, want))
            if not baseline > bound:
                raise TailError("%s: baseline %s must be > floor %s" %
                                (what, baseline, bound))
            if "ceiling" in raw:
                raise TailError("%s: higher-bound contract must not set ceiling" % what)
            if xfail is not None:
                raise TailError("%s: throughput contract cannot be xfail" % what)
        contracts.append(Contract(
            name=name, kind=kind, unit=unit, direction=direction,
            workload=workload, metric=metric, users=users,
            objective=objective, baseline=baseline, tolerance_pct=tolerance,
            bound=bound, qualified=qualified, qualified_by=qualified_by,
            source=source, xfail_issue=xfail, form=form))
        if direction == "lower" and workload == "interactive" and metric in REQUIRED_METRICS:
            coverage.add((users, metric))
        if direction == "higher":
            throughput_seen = True
    for users in VALID_USERS:
        for metric in REQUIRED_METRICS:
            if (users, metric) not in coverage:
                raise TailError("%s: missing required interactive %s contract "
                                "for users=%d" % (where, metric, users))
    if not throughput_seen:
        raise TailError("%s: at least one throughput contract is required" % where)
    return contracts


# ---------------------------------------------------------------------------
# canonical a2-perf-contracts-v1 latency projection (A2-2203)

def _load_canonical_scorer():
    """Load scripts/os-dogfood-score.py lazily without writing __pycache__."""
    global _CANONICAL_SCORER
    if _CANONICAL_SCORER is None:
        prev_bytecode = sys.dont_write_bytecode
        try:
            sys.dont_write_bytecode = True
            spec = importlib.util.spec_from_file_location(
                "a2_dogfood_score_canonical", CANONICAL_SCORER_PATH)
            if spec is None or spec.loader is None:
                raise TailError("cannot load canonical scorer %s" %
                                CANONICAL_SCORER_PATH)
            scorer = importlib.util.module_from_spec(spec)
            sys.modules[spec.name] = scorer
            spec.loader.exec_module(scorer)
        except TailError:
            raise
        except Exception as exc:
            raise TailError("cannot load canonical scorer %s: %s" %
                            (CANONICAL_SCORER_PATH, exc)) from exc
        finally:
            sys.dont_write_bytecode = prev_bytecode
        for attr in ("validate_contract_doc", "compute_ceiling"):
            if not callable(getattr(scorer, attr, None)):
                raise TailError("canonical scorer %s missing %s" %
                                (CANONICAL_SCORER_PATH, attr))
        _CANONICAL_SCORER = scorer
    return _CANONICAL_SCORER


def validate_canonical_contracts(doc: Any, scenario_name: str | None = None,
                                 quantum_hz: int | None = None) -> list:
    """Validate the separate canonical ``a2-perf-contracts-v1`` table.

    Reuses ``scripts/os-dogfood-score.py`` ``validate_contract_doc`` and
    ``compute_ceiling`` as the schema/ceiling authority.  Latency metrics
    are expressed as 60 Hz model cycles (1 cycle = 1/60 s) using the
    canonical ``rock-perf-guardrail``/``cycles`` variant and ``rock:`` name
    prefix so the same document validates unchanged on trunk and with the
    A2-2195 kind/unit/prefix closure.  The shared ``perf-contracts.json``
    and ratchet code are not modified.
    """
    if not isinstance(doc, dict):
        raise TailError("canonical contracts: expected an object")
    scorer = _load_canonical_scorer()
    try:
        errors = list(scorer.validate_contract_doc(doc))
    except Exception as exc:
        raise TailError("canonical contracts: scorer validation failed: %s" %
                        exc) from exc
    if errors:
        raise TailError("canonical contracts: " +
                        "; ".join(str(err) for err in errors))
    if doc.get("schema") != CANONICAL_CONTRACTS_SCHEMA:
        raise TailError("canonical contracts.schema: expected %r" %
                        CANONICAL_CONTRACTS_SCHEMA)
    hz = doc.get("model_quantum_hz")
    if isinstance(hz, bool) or not isinstance(hz, int) or hz != DEFAULT_QUANTUM_HZ:
        raise TailError("canonical contracts.model_quantum_hz: expected %d" %
                        DEFAULT_QUANTUM_HZ)
    if quantum_hz is not None:
        expected_hz = _integer(quantum_hz, "quantum_hz", 1)
        if expected_hz != hz:
            raise TailError("canonical contracts.model_quantum_hz %d != "
                            "scenario quantum_hz %d" % (hz, expected_hz))
    scenario = doc.get("scenario")
    if not isinstance(scenario, str) or not scenario:
        raise TailError("canonical contracts.scenario: expected non-empty string")
    if scenario_name is not None and scenario != scenario_name:
        raise TailError("canonical contracts.scenario: %r != scenario %r" %
                        (scenario, scenario_name))
    raw_contracts = doc.get("contracts")
    if not isinstance(raw_contracts, list) or not raw_contracts:
        raise TailError("canonical contracts.contracts: expected non-empty list")
    expected_combos = set()
    for workload in REQUIRED_WORKLOADS:
        for metric in REQUIRED_METRICS:
            for users in VALID_USERS:
                expected_combos.add((workload, metric, users))
    contracts = []
    seen_combos = set()
    names = set()
    for index, raw in enumerate(raw_contracts):
        what = "canonical contracts.contracts[%d]" % index
        if not isinstance(raw, dict):
            raise TailError("%s: expected an object" % what)
        name = raw.get("name")
        if not isinstance(name, str) or not name.startswith(CANONICAL_CONTRACT_PREFIX):
            raise TailError("%s.name: must start with %r" %
                            (what, CANONICAL_CONTRACT_PREFIX))
        if name in names:
            raise TailError("%s.name: duplicate contract %s" % (what, name))
        names.add(name)
        kind = raw.get("kind")
        if kind != CANONICAL_CONTRACT_KIND:
            raise TailError("%s.kind: expected %r" %
                            (what, CANONICAL_CONTRACT_KIND))
        unit = raw.get("unit")
        if unit != CANONICAL_CONTRACT_UNIT:
            raise TailError("%s.unit: expected %r" %
                            (what, CANONICAL_CONTRACT_UNIT))
        if raw.get("direction") != "lower":
            raise TailError("%s.direction: expected lower" % what)
        workload = raw.get("workload")
        if workload not in REQUIRED_WORKLOADS:
            raise TailError("%s.workload: expected one of %s" %
                            (what, ", ".join(REQUIRED_WORKLOADS)))
        metric = raw.get("metric")
        if metric not in REQUIRED_METRICS:
            raise TailError("%s.metric: expected one of %s" %
                            (what, ", ".join(REQUIRED_METRICS)))
        users = _integer(raw.get("users"), what + ".users", 1, 4)
        expected_name = "rock:workstation-tail.%s.%s.%duser" % (
            workload, metric, users)
        if name != expected_name:
            raise TailError("%s.name: expected %r" % (what, expected_name))
        combo = (workload, metric, users)
        if combo in seen_combos:
            raise TailError("%s: duplicate coverage for %s/%s/%duser" %
                            (what, workload, metric, users))
        seen_combos.add(combo)
        if (raw.get("xfail_issue") is not None or
                "recorded_real_s" in raw or "recorded_emu_s" in raw):
            raise TailError("%s: xfail fields are not allowed in tail "
                            "latency contracts" % what)
        if raw.get("qualified") is not True:
            raise TailError("%s.qualified: must be true" % what)
        qualified_by = raw.get("qualified_by")
        source = raw.get("source")
        if not isinstance(qualified_by, str) or not qualified_by:
            raise TailError("%s.qualified_by: expected non-empty string" % what)
        if not isinstance(source, str) or not source:
            raise TailError("%s.source: expected non-empty string" % what)
        for field in ("objective", "baseline", "ceiling"):
            value = raw.get(field)
            if isinstance(value, bool) or not isinstance(value, int) or value <= 0:
                raise TailError("%s.%s: expected a positive integer cycle count" %
                                (what, field))
        objective = raw["objective"]
        baseline = raw["baseline"]
        ceiling = raw["ceiling"]
        tolerance = _number(raw.get("tolerance_pct"), what + ".tolerance_pct")
        if tolerance <= 0 or tolerance > MAX_TOLERANCE_PCT:
            raise TailError("%s.tolerance_pct: must be in (0, %s]" %
                            (what, MAX_TOLERANCE_PCT))
        try:
            want_ceiling = scorer.compute_ceiling(
                baseline, tolerance, CANONICAL_CONTRACT_UNIT)
        except Exception as exc:
            raise TailError("%s: canonical ceiling error: %s" %
                            (what, exc)) from exc
        if ceiling != want_ceiling:
            raise TailError("%s.ceiling: %s != canonical compute_ceiling %s" %
                            (what, ceiling, want_ceiling))
        if not objective < baseline < ceiling:
            raise TailError("%s: expected objective < baseline < ceiling" % what)
        contracts.append(Contract(
            name=name, kind=kind, unit=unit, direction="lower",
            workload=workload, metric=metric, users=users,
            objective=float(objective), baseline=float(baseline),
            tolerance_pct=tolerance, bound=float(ceiling),
            qualified=True, qualified_by=qualified_by, source=source,
            xfail_issue=None))
    if seen_combos != expected_combos:
        missing = sorted(expected_combos - seen_combos)
        extra = sorted(seen_combos - expected_combos)
        raise TailError("canonical contracts: coverage mismatch "
                        "missing=%s extra=%s" % (missing, extra))
    return contracts


def load_canonical_contracts(path: str | Path | None = None,
                             scenario_name: str | None = None,
                             quantum_hz: int | None = None,
                             skip_scenario_mismatch: bool = False) -> list:
    p = Path(path) if path is not None else default_canonical_contracts_path()
    try:
        text = p.read_text(encoding="utf-8")
    except (OSError, UnicodeDecodeError) as exc:
        raise TailError("cannot read canonical contracts %s: %s" %
                        (p, exc)) from exc
    try:
        doc = json.loads(text)
    except json.JSONDecodeError as exc:
        raise TailError("cannot parse canonical contracts %s: %s" %
                        (p, exc)) from exc
    if (skip_scenario_mismatch and isinstance(doc, dict) and
            scenario_name is not None and doc.get("scenario") != scenario_name):
        return []
    return validate_canonical_contracts(doc, scenario_name=scenario_name,
                                        quantum_hz=quantum_hz)


# ---------------------------------------------------------------------------
# scenario validation

def _validate_workload_params(model: Any) -> None:
    if not isinstance(model, dict):
        raise TailError("scenario.model: expected an object")
    names = set(model)
    extra = names - {"interactive", "http", "fs"}
    if extra:
        raise TailError("scenario.model: unexpected keys %s" % sorted(extra))
    for name in REQUIRED_WORKLOADS:
        if not isinstance(model.get(name), dict):
            raise TailError("scenario.model.%s: expected an object" % name)
    inter = model["interactive"]
    _positive(inter.get("base_service_s"), "scenario.model.interactive.base_service_s")
    _nonneg(inter.get("jitter_s"), "scenario.model.interactive.jitter_s")
    _positive(inter.get("period_s"), "scenario.model.interactive.period_s")
    _nonneg(inter.get("phase_s"), "scenario.model.interactive.phase_s")
    _nonneg(inter.get("user_stagger_s", 0.0),
            "scenario.model.interactive.user_stagger_s")
    if not 0.25 <= float(inter["period_s"]) <= 60.0:
        raise TailError("scenario.model.interactive.period_s: expected in 0.25..60")
    http = model["http"]
    rate = _positive(http.get("arrival_rate_per_s"),
                     "scenario.model.http.arrival_rate_per_s")
    if rate > 200.0:
        raise TailError("scenario.model.http.arrival_rate_per_s: too high (>200/s)")
    _positive(http.get("base_service_s"), "scenario.model.http.base_service_s")
    _nonneg(http.get("jitter_s"), "scenario.model.http.jitter_s")
    _integer(http.get("response_bytes"), "scenario.model.http.response_bytes", 1)
    fs = model["fs"]
    frate = _positive(fs.get("traversal_rate_per_s"),
                      "scenario.model.fs.traversal_rate_per_s")
    if frate > 100.0:
        raise TailError("scenario.model.fs.traversal_rate_per_s: too high (>100/s)")
    _positive(fs.get("base_service_s"), "scenario.model.fs.base_service_s")
    _nonneg(fs.get("jitter_s"), "scenario.model.fs.jitter_s")
    _integer(fs.get("entries_per_traversal"),
             "scenario.model.fs.entries_per_traversal", 1)


def _validate_interactive_forms(forms: Any) -> list:
    """Validate the optional interactive command-form matrix (A2-2208)."""
    if not isinstance(forms, list) or not forms:
        raise TailError("scenario.interactive_forms: expected a non-empty list")
    if len(forms) > MAX_FORMS:
        raise TailError("scenario.interactive_forms: at most %d forms" % MAX_FORMS)
    out = []
    names = set()
    flags_seen = set()
    for index, raw in enumerate(forms):
        what = "scenario.interactive_forms[%d]" % index
        if not isinstance(raw, dict):
            raise TailError("%s: expected an object" % what)
        extra = set(raw) - {"name", "flags", "base_service_s", "jitter_s",
                            "note", "dogfood_contract"}
        if extra:
            raise TailError("%s: unexpected keys %s" % (what, sorted(extra)))
        name = raw.get("name")
        if not isinstance(name, str) or not name.strip():
            raise TailError("%s.name: expected non-empty command string" % what)
        if name in names:
            raise TailError("%s.name: duplicate interactive form %r" % (what, name))
        names.add(name)
        tokens = set(name.split())
        flags = raw.get("flags")
        if not isinstance(flags, list) or not flags:
            raise TailError("%s.flags: expected a non-empty list" % what)
        seen_flags = set()
        for flag in flags:
            if not isinstance(flag, str) or not flag.startswith("-") or len(flag) < 2:
                raise TailError("%s.flags: %r must be an option token" % (what, flag))
            if flag in seen_flags:
                raise TailError("%s.flags: duplicate flag %r" % (what, flag))
            if flag not in tokens:
                raise TailError("%s.flags: %r is not a token of command %r" %
                                (what, flag, name))
            seen_flags.add(flag)
            flags_seen.add(flag)
        _positive(raw.get("base_service_s"), what + ".base_service_s")
        _nonneg(raw.get("jitter_s"), what + ".jitter_s")
        note = raw.get("note")
        if note is not None and (not isinstance(note, str) or not note):
            raise TailError("%s.note: expected non-empty string" % what)
        dogfood = raw.get("dogfood_contract")
        if dogfood is not None and (not isinstance(dogfood, str) or not dogfood):
            raise TailError("%s.dogfood_contract: expected non-empty string" % what)
        out.append({
            "name": name, "flags": list(flags),
            "base_service_s": float(raw["base_service_s"]),
            "jitter_s": float(raw["jitter_s"]),
        })
    if len(out) < 2:
        raise TailError("scenario.interactive_forms: at least two forms are required")
    if len(flags_seen) < 2:
        raise TailError("scenario.interactive_forms: must exercise at least two "
                        "distinct command flags")
    return out


def _validate_mame_rock(spec: Any, scenario_users: list) -> None:
    if not isinstance(spec, dict):
        raise TailError("scenario.mame_rock: expected an object")
    if spec.get("schema") != MAME_ROCK_SPEC_SCHEMA:
        raise TailError("scenario.mame_rock.schema: expected %r" %
                        MAME_ROCK_SPEC_SCHEMA)
    if spec.get("required") is not True:
        raise TailError("scenario.mame_rock.required: must be true")
    if spec.get("samples_schema") != SAMPLES_SCHEMA:
        raise TailError("scenario.mame_rock.samples_schema: expected %r" %
                        SAMPLES_SCHEMA)
    if spec.get("required_workloads") != list(REQUIRED_WORKLOADS):
        raise TailError("scenario.mame_rock.required_workloads: expected %s" %
                        list(REQUIRED_WORKLOADS))
    if spec.get("users") != scenario_users:
        raise TailError("scenario.mame_rock.users: must match scenario.users")
    for field in ("target", "workload_source", "skip_policy"):
        if not isinstance(spec.get(field), str) or not spec.get(field):
            raise TailError("scenario.mame_rock.%s: expected non-empty string" % field)
    markers = spec.get("markers")
    required_markers = ("start", "end", "interactive_start", "interactive_end",
                        "http_start", "http_end", "fs_start", "fs_end", "skip")
    if not isinstance(markers, dict):
        raise TailError("scenario.mame_rock.markers: expected an object")
    for key in required_markers:
        if not isinstance(markers.get(key), str) or not markers.get(key):
            raise TailError("scenario.mame_rock.markers.%s: expected non-empty "
                            "string" % key)
    clock = spec.get("clock")
    if not isinstance(clock, dict):
        raise TailError("scenario.mame_rock.clock: expected an object")
    for key in ("source", "unit"):
        if not isinstance(clock.get(key), str) or not clock.get(key):
            raise TailError("scenario.mame_rock.clock.%s: expected non-empty "
                            "string" % key)
    commands = spec.get("commands")
    if not isinstance(commands, dict):
        raise TailError("scenario.mame_rock.commands: expected an object")
    for key in REQUIRED_WORKLOADS + ("skip",):
        if not isinstance(commands.get(key), str) or not commands.get(key):
            raise TailError("scenario.mame_rock.commands.%s: expected "
                            "non-empty string" % key)


def validate_scenario(doc: Any, canonical_path: str | Path | None = None) -> dict:
    """Validate a full scenario document and return normalized metadata."""
    if not isinstance(doc, dict):
        raise TailError("scenario: expected an object")
    if doc.get("schema") != SCENARIO_SCHEMA:
        raise TailError("scenario.schema: expected %r, got %r" %
                        (SCENARIO_SCHEMA, doc.get("schema")))
    name = doc.get("name")
    if not isinstance(name, str) or not name:
        raise TailError("scenario.name: expected non-empty string")
    seed = _integer(doc.get("seed"), "scenario.seed", 0)
    quantum_hz = _integer(doc.get("quantum_hz", DEFAULT_QUANTUM_HZ),
                          "scenario.quantum_hz", 1, 100000)
    if quantum_hz != DEFAULT_QUANTUM_HZ:
        raise TailError("scenario.quantum_hz: model is defined for 60 Hz ticks")
    duration = _positive(doc.get("duration_s"), "scenario.duration_s")
    warmup = _nonneg(doc.get("warmup_s"), "scenario.warmup_s")
    if not warmup < duration:
        raise TailError("scenario: warmup_s must be < duration_s")
    if duration > 3600.0:
        raise TailError("scenario.duration_s: must be <= 3600 s")
    users = doc.get("users")
    if users != list(VALID_USERS):
        raise TailError("scenario.users: expected [1, 2, 3, 4]")
    _validate_workload_params(doc.get("model"))
    forms = []
    if "interactive_forms" in doc:
        forms = _validate_interactive_forms(doc.get("interactive_forms"))
    form_names = [f["name"] for f in forms]
    contracts = validate_contracts(doc.get("contracts"), "scenario.contracts",
                                   form_names=form_names)
    if forms:
        for form in form_names:
            if not any(c.form == form and c.metric == "p95_s" and c.users == 4
                       for c in contracts):
                raise TailError("scenario.contracts: missing explicit p95_s "
                                "ceiling for interactive form %r at users=4" %
                                form)
    _validate_mame_rock(doc.get("mame_rock"), users)
    canonical_contracts = load_canonical_contracts(
        canonical_path, scenario_name=name, quantum_hz=quantum_hz,
        skip_scenario_mismatch=(canonical_path is None))
    meta = {"name": name, "seed": seed, "users": list(users),
            "duration_s": duration, "warmup_s": warmup,
            "quantum_hz": quantum_hz, "contracts": contracts,
            "canonical_schema": CANONICAL_CONTRACTS_SCHEMA,
            "canonical_contracts": canonical_contracts}
    if forms:
        meta["forms"] = [f["name"] for f in forms]
    return meta


def load_scenario(path: str | Path,
                  canonical_path: str | Path | None = None) -> dict:
    try:
        text = Path(path).read_text(encoding="utf-8")
    except OSError as exc:
        raise TailError("cannot read scenario %s: %s" % (path, exc)) from exc
    try:
        doc = json.loads(text)
    except json.JSONDecodeError as exc:
        raise TailError("cannot parse scenario %s: %s" % (path, exc)) from exc
    validate_scenario(doc, canonical_path=canonical_path)
    return doc


def default_scenario_path() -> Path:
    return Path(__file__).resolve().parents[1] / "tests" / "perf" / "workstation-tail-latency.json"


# ---------------------------------------------------------------------------
# deterministic model

def _ticks(seconds: float, hz: int) -> int:
    return max(1, int(round(seconds * hz)))


def _jitter_ticks(jitter_s: float, hz: int) -> int:
    return int(round(jitter_s * hz))


def _service_ticks(base_s: float, jitter_s: float, rng: random.Random, hz: int) -> int:
    base = _ticks(base_s, hz)
    j = _jitter_ticks(jitter_s, hz)
    if j:
        base += rng.randint(-j, j)
    return max(1, base)


def percentile(values: list, p: float) -> float:
    """Nearest-rank percentile (p in (0, 100]); raises on empty input."""
    if not values:
        raise TailError("percentile of empty sample list")
    ordered = sorted(values)
    rank = max(1, int(math.ceil(p / 100.0 * len(ordered))))
    return ordered[rank - 1]


def aggregate_samples(samples: list, bytes_key: str = "bytes",
                      entries_key: str = "entries") -> dict:
    """Compute tail latency/throughput metrics from per-sample records."""
    if not samples:
        raise TailError("cannot aggregate zero samples")
    latencies = sorted(float(s["latency_s"]) for s in samples)
    count = len(latencies)
    total_bytes = sum(int(s.get(bytes_key, 0)) for s in samples)
    total_entries = sum(int(s.get(entries_key, 0)) for s in samples)
    mean = sum(latencies) / count
    return {
        "count": count,
        "p50_s": round(percentile(latencies, 50.0), 6),
        "p95_s": round(percentile(latencies, 95.0), 6),
        "p99_s": round(percentile(latencies, 99.0), 6),
        "max_s": round(max(latencies), 6),
        "mean_s": round(mean, 6),
        "bytes": total_bytes,
        "entries": total_entries,
        "incomplete": sum(1 for s in samples if not s.get("completed", True)),
    }


def _arrivals(model: dict, users: int, seed: int, hz: int,
              duration_ticks: int, forms: list | None = None) -> dict:
    """Generate deterministic arrival lists for one user-count run."""
    events = {"interactive": [], "http": [], "fs": []}
    inter = model["interactive"]
    period = _ticks(float(inter["period_s"]), hz)
    phase = _ticks(float(inter["phase_s"]), hz)
    stagger = int(round(float(inter.get("user_stagger_s", 0.0)) * hz))
    for user in range(users):
        rng = random.Random(seed * 1000003 + users * 9176 + user * 131 + 11)
        tick = phase + user * stagger
        seq = 0
        while tick < duration_ticks:
            seq += 1
            form = forms[(user + seq - 1) % len(forms)] if forms else None
            base_s = form["base_service_s"] if form else inter["base_service_s"]
            jitter_s = form["jitter_s"] if form else inter["jitter_s"]
            ev = {
                "workload": "interactive", "user": user, "seq": seq,
                "arrival_tick": tick,
                "service_ticks": _service_ticks(
                    float(base_s), float(jitter_s), rng, hz),
                "bytes": 0, "entries": 0,
            }
            if form:
                ev["form"] = form["name"]
            events["interactive"].append(ev)
            tick += period
            if len(events["interactive"]) > MAX_EVENTS_PER_RUN:
                raise TailError("model produced too many interactive events")
    for widx, name in enumerate(("http", "fs")):
        params = model[name]
        rate = float(params["arrival_rate_per_s"] if name == "http"
                     else params["traversal_rate_per_s"])
        rng = random.Random(seed * 2000003 + users * 7919 + widx * 37 + 23)
        t = 0.0
        seq = 0
        while True:
            step = rng.expovariate(rate)
            if not math.isfinite(step) or step <= 0:
                raise TailError("model produced invalid arrival interval")
            t += step
            tick = int(t * hz)
            if tick >= duration_ticks:
                break
            seq += 1
            events[name].append({
                "workload": name, "user": None, "seq": seq,
                "arrival_tick": tick,
                "service_ticks": _service_ticks(
                    float(params["base_service_s"]),
                    float(params["jitter_s"]), rng, hz),
                "bytes": int(params["response_bytes"]) if name == "http" else 0,
                "entries": int(params["entries_per_traversal"]) if name == "fs" else 0,
            })
            if len(events[name]) > MAX_EVENTS_PER_RUN:
                raise TailError("model produced too many %s events" % name)
    return events


def _run_model(scenario: dict, users: int, seed: int) -> dict:
    hz = int(scenario.get("quantum_hz", DEFAULT_QUANTUM_HZ))
    duration_s = float(scenario["duration_s"])
    warmup_s = float(scenario["warmup_s"])
    duration_ticks = int(round(duration_s * hz))
    warm_ticks = int(round(warmup_s * hz))
    window_s = (duration_ticks - warm_ticks) / float(hz)
    if window_s <= 0:
        raise TailError("model window is empty")
    forms = scenario.get("interactive_forms") or None
    if forms:
        forms = _validate_interactive_forms(forms)
    events = _arrivals(scenario["model"], users, seed, hz, duration_ticks,
                       forms=forms)
    flat = []
    for name in REQUIRED_WORKLOADS:
        flat.extend(events[name])
    flat.sort(key=lambda e: (e["arrival_tick"], SCHED_PRIORITY.index(e["workload"]),
                             e["user"] if e["user"] is not None else -1,
                             e["seq"]))
    queues = {name: deque() for name in REQUIRED_WORKLOADS}
    idx = 0
    samples = {name: [] for name in REQUIRED_WORKLOADS}
    drain_ticks = int(round(DEFAULT_DRAIN_LIMIT_S * hz))
    cutoff = duration_ticks + drain_ticks
    pending = 0
    for now in range(cutoff):
        while idx < len(flat) and flat[idx]["arrival_tick"] <= now:
            ev = flat[idx]
            idx += 1
            job = dict(ev)
            job["rem"] = job["service_ticks"]
            queues[job["workload"]].append(job)
        job = None
        for name in SCHED_PRIORITY:
            if queues[name]:
                job = queues[name][0]
                break
        if job is not None:
            job["rem"] -= 1
            if job["rem"] == 0:
                queues[job["workload"]].popleft()
                if warm_ticks <= job["arrival_tick"] < duration_ticks:
                    rec = {
                        "workload": job["workload"],
                        "user": job["user"],
                        "seq": job["seq"],
                        "arrival_s": round(job["arrival_tick"] / float(hz), 6),
                        "latency_s": round((now + 1 - job["arrival_tick"]) /
                                           float(hz), 6),
                        "bytes": job["bytes"],
                        "entries": job["entries"],
                        "completed": True,
                    }
                    if "form" in job:
                        rec["form"] = job["form"]
                    samples[job["workload"]].append(rec)
        if now >= duration_ticks and idx >= len(flat):
            pending = sum(len(q) for q in queues.values())
            if pending == 0:
                break
    pending = sum(len(q) for q in queues.values())
    if pending:
        for name in REQUIRED_WORKLOADS:
            while queues[name]:
                job = queues[name].popleft()
                if warm_ticks <= job["arrival_tick"] < duration_ticks:
                    rec = {
                        "workload": name,
                        "user": job["user"],
                        "seq": job["seq"],
                        "arrival_s": round(job["arrival_tick"] / float(hz), 6),
                        "latency_s": round((cutoff - job["arrival_tick"]) /
                                           float(hz), 6),
                        "bytes": job["bytes"],
                        "entries": job["entries"],
                        "completed": False,
                    }
                    if "form" in job:
                        rec["form"] = job["form"]
                    samples[name].append(rec)
    metrics = {}
    for name in REQUIRED_WORKLOADS:
        recs = samples[name]
        if not recs:
            raise TailError("model produced no %s samples" % name)
        agg = aggregate_samples(recs)
        ops = agg["count"] / window_s
        metrics[name] = {
            "count": agg["count"],
            "p50_s": agg["p50_s"],
            "p95_s": agg["p95_s"],
            "p99_s": agg["p99_s"],
            "max_s": agg["max_s"],
            "mean_s": agg["mean_s"],
            "throughput_ops_s": round(ops, 4),
            "bytes": agg["bytes"],
            "throughput_bytes_s": round(agg["bytes"] / window_s, 4),
            "entries": agg["entries"],
            "throughput_entries_s": round(agg["entries"] / window_s, 4),
            "incomplete": agg["incomplete"],
        }
    form_metrics = None
    if forms:
        form_samples = {f["name"]: [] for f in forms}
        for rec in samples["interactive"]:
            form = rec.get("form")
            if form not in form_samples:
                raise TailError("model produced sample for unknown form %r" % form)
            form_samples[form].append(rec)
        form_metrics = {}
        for name in form_samples:
            recs = form_samples[name]
            if not recs:
                raise TailError("model produced no samples for interactive form %r" %
                                name)
            agg = aggregate_samples(recs)
            form_metrics[name] = {
                "count": agg["count"],
                "p50_s": agg["p50_s"],
                "p95_s": agg["p95_s"],
                "p99_s": agg["p99_s"],
                "max_s": agg["max_s"],
                "mean_s": agg["mean_s"],
                "throughput_ops_s": round(agg["count"] / window_s, 4),
                "bytes": agg["bytes"],
                "throughput_bytes_s": round(agg["bytes"] / window_s, 4),
                "entries": agg["entries"],
                "throughput_entries_s": round(agg["entries"] / window_s, 4),
                "incomplete": agg["incomplete"],
            }
    result = {
        "schema": RESULT_SCHEMA,
        "mode": "sim",
        "scenario": scenario["name"],
        "target": "deterministic-60hz-model",
        "seed": seed,
        "users": users,
        "quantum_hz": hz,
        "duration_s": duration_s,
        "warmup_s": warmup_s,
        "window_s": round(window_s, 6),
        "metrics": metrics,
        "skipped": [],
        "missing": [],
        "errors": [],
    }
    if metrics["interactive"]["count"] and users > 1:
        by_user = {str(u): 0 for u in range(users)}
        for rec in samples["interactive"]:
            by_user[str(rec["user"])] += 1
        result["interactive_samples_by_user"] = by_user
    else:
        result["interactive_samples_by_user"] = {"0": metrics["interactive"]["count"]}
    if forms:
        result["form_metrics"] = form_metrics
        result["interactive_samples_by_form"] = {
            f["name"]: len([r for r in samples["interactive"]
                            if r.get("form") == f["name"]])
            for f in forms
        }
    return result


# ---------------------------------------------------------------------------
# contract evaluation

def _metric_value(run: dict, contract: Contract) -> float:
    if contract.form is not None:
        form_metrics = run.get("form_metrics", {})
        workload_metrics = form_metrics.get(contract.form)
        if not isinstance(workload_metrics, dict):
            raise TailError("missing metrics for interactive form %s" %
                            contract.form)
        if contract.metric not in workload_metrics:
            raise TailError("missing form metric %s.%s" %
                            (contract.form, contract.metric))
        value = workload_metrics[contract.metric]
        if value is None:
            raise TailError("form metric %s.%s is null" %
                            (contract.form, contract.metric))
        return round(float(value), 6)
    metrics = run["metrics"]
    workload_metrics = metrics.get(contract.workload)
    if not isinstance(workload_metrics, dict):
        raise TailError("missing metrics for workload %s" % contract.workload)
    if contract.metric not in workload_metrics:
        raise TailError("missing metric %s.%s" % (contract.workload, contract.metric))
    value = workload_metrics[contract.metric]
    if value is None:
        raise TailError("metric %s.%s is null" % (contract.workload, contract.metric))
    return round(float(value), 6)


def _eval_contract(contract: Contract, measured: float) -> dict:
    row = {
        "name": contract.name,
        "kind": contract.kind,
        "workload": contract.workload,
        "metric": contract.metric,
        "users": contract.users,
        "unit": contract.unit,
        "direction": contract.direction,
        "objective": contract.objective,
        "baseline": contract.baseline,
        "tolerance_pct": contract.tolerance_pct,
        "measured": round(measured, 6),
    }
    if contract.form is not None:
        row["form"] = contract.form
    if contract.direction == "lower":
        row["ceiling"] = contract.bound
        row["objective_met"] = measured <= contract.objective + ABS_TOL
        if contract.xfail_issue and measured > contract.objective + ABS_TOL:
            if measured <= contract.baseline + ABS_TOL:
                row["status"] = "XFAIL"
                row["xfail_issue"] = contract.xfail_issue
                row["reason"] = ("known XFAIL %s within qualified baseline %s" %
                                 (contract.xfail_issue, contract.baseline))
            else:
                row["status"] = "FAIL"
                row["reason"] = ("deterioration past qualified baseline %s; "
                                 "XFAIL cannot conceal it" % contract.baseline)
        elif measured <= contract.bound + ABS_TOL:
            row["status"] = "PASS"
            if row["objective_met"]:
                row["reason"] = "objective met"
            else:
                row["reason"] = ("within regression ceiling %s; objective %s missed" %
                                 (contract.bound, contract.objective))
        else:
            row["status"] = "FAIL"
            row["reason"] = ("measured %s > enforced ceiling %s (baseline %s, tol %s%%)" %
                             (round(measured, 6), contract.bound,
                              contract.baseline, contract.tolerance_pct))
    else:
        row["floor"] = contract.bound
        row["objective_met"] = measured >= contract.objective - ABS_TOL
        if measured >= contract.bound - ABS_TOL:
            row["status"] = "PASS"
            if row["objective_met"]:
                row["reason"] = "objective met"
            else:
                row["reason"] = ("within regression floor %s; objective %s missed" %
                                 (contract.bound, contract.objective))
        else:
            row["status"] = "FAIL"
            row["reason"] = ("measured %s < enforced floor %s (baseline %s, tol %s%%)" %
                             (round(measured, 6), contract.bound,
                              contract.baseline, contract.tolerance_pct))
    return row


def _canonical_skip_row(contract: Contract, reason: str) -> dict:
    return {
        "name": contract.name,
        "kind": contract.kind,
        "workload": contract.workload,
        "metric": contract.metric,
        "users": contract.users,
        "unit": contract.unit,
        "cycles_per_second": DEFAULT_QUANTUM_HZ,
        "direction": contract.direction,
        "objective": contract.objective,
        "baseline": contract.baseline,
        "tolerance_pct": contract.tolerance_pct,
        "ceiling": contract.bound,
        "status": "SKIP",
        "reason": reason,
    }


def _eval_canonical_contract(contract: Contract, metric_s: float,
                             hz: int) -> dict:
    measured_cycles = round(metric_s * hz, 6)
    row = _eval_contract(contract, measured_cycles)
    row["measured_cycles"] = row["measured"]
    row["measured_s"] = round(metric_s, 6)
    row["cycles_per_second"] = hz
    row["objective_s"] = round(contract.objective / hz, 6)
    row["baseline_s"] = round(contract.baseline / hz, 6)
    row["ceiling_s"] = round(contract.bound / hz, 6)
    return row


def evaluate_result(scenario_doc: dict, mode: str, target: str,
                    raw_runs: list, skipped: list | None = None,
                    errors: list | None = None,
                    canonical_path: str | Path | None = None) -> dict:
    """Evaluate raw runs against scenario and canonical contracts."""
    validation = validate_scenario(scenario_doc, canonical_path=canonical_path)
    contracts = validation["contracts"]
    canonical_contracts = validation["canonical_contracts"]
    canonical_hz = int(validation.get("quantum_hz", DEFAULT_QUANTUM_HZ))
    seed = validation["seed"]
    runs_out = []
    skipped = list(skipped or [])
    errors = list(errors or [])
    base_runs = {run["users"]: run for run in raw_runs}
    for users in VALID_USERS:
        run = base_runs.get(users)
        if run is None:
            skipped.append("missing run for users=%d" % users)
            runs_out.append({
                "users": users,
                "verdict": "SKIP",
                "contracts": [],
                "canonical_contracts": [],
                "reasons": ["missing required run for users=%d (SKIP != PASS)" % users],
            })
            continue
        if run.get("skipped"):
            reason = run.get("skip_reason") or "scenario marked skipped"
            skipped.append("users=%d: %s" % (users, reason))
            runs_out.append({
                "users": users,
                "verdict": "SKIP",
                "contracts": [],
                "canonical_contracts": [],
                "reasons": ["skipped: %s (SKIP != PASS)" % reason],
            })
            continue
        missing = list(run.get("missing", []))
        skipped_workloads = list(run.get("skipped_workloads", []))
        if skipped_workloads:
            skipped.append("users=%d workloads=%s" %
                           (users, ",".join(sorted(skipped_workloads))))
        if missing:
            skipped.append("users=%d missing workloads=%s" %
                           (users, ",".join(sorted(missing))))
        eval_errors = list(run.get("errors", []))
        missing_interactive_user = any(str(m).startswith("interactive-user-")
                                       for m in missing)
        rows = []
        reasons = []
        incomplete = 0
        for contract in contracts:
            if contract.users != users:
                continue
            if (contract.workload in missing or
                    contract.workload in skipped_workloads or
                    (contract.workload == "interactive" and
                     missing_interactive_user)):
                rows.append({
                    "name": contract.name,
                    "kind": contract.kind,
                    "workload": contract.workload,
                    "metric": contract.metric,
                    "users": users,
                    "unit": contract.unit,
                    "direction": contract.direction,
                    "status": "SKIP",
                    "reason": ("required workload %s missing/skipped (SKIP != PASS)" %
                               contract.workload if contract.workload in missing or
                               contract.workload in skipped_workloads else
                               "missing interactive user samples (SKIP != PASS)"),
                })
                continue
            if (contract.form is not None and
                    contract.form not in run.get("form_metrics", {})):
                row = {
                    "name": contract.name,
                    "kind": contract.kind,
                    "workload": contract.workload,
                    "form": contract.form,
                    "metric": contract.metric,
                    "users": users,
                    "unit": contract.unit,
                    "direction": contract.direction,
                    "status": "SKIP",
                    "reason": "missing interactive form %s samples (SKIP != PASS)" %
                              contract.form,
                }
                rows.append(row)
                continue
            if contract.workload not in run.get("metrics", {}):
                rows.append({
                    "name": contract.name,
                    "kind": contract.kind,
                    "workload": contract.workload,
                    "metric": contract.metric,
                    "users": users,
                    "unit": contract.unit,
                    "direction": contract.direction,
                    "status": "SKIP",
                    "reason": "no metrics for %s (SKIP != PASS)" % contract.workload,
                })
                continue
            measured = _metric_value(run, contract)
            rows.append(_eval_contract(contract, measured))
        canonical_rows = []
        for contract in canonical_contracts:
            if contract.users != users:
                continue
            if (contract.workload in missing or
                    contract.workload in skipped_workloads or
                    (contract.workload == "interactive" and
                     missing_interactive_user)):
                if (contract.workload in missing or
                        contract.workload in skipped_workloads):
                    skip_reason = ("required workload %s missing/skipped "
                                   "(SKIP != PASS)" % contract.workload)
                else:
                    skip_reason = "missing interactive user samples (SKIP != PASS)"
                canonical_rows.append(_canonical_skip_row(contract, skip_reason))
                continue
            if contract.workload not in run.get("metrics", {}):
                canonical_rows.append(_canonical_skip_row(
                    contract,
                    "no metrics for %s (SKIP != PASS)" % contract.workload))
                continue
            measured_s = _metric_value(run, contract)
            canonical_rows.append(_eval_canonical_contract(
                contract, measured_s, canonical_hz))
        all_rows = rows + canonical_rows
        for row in all_rows:
            if row["status"] == "FAIL":
                reasons.append("%s: %s" % (row["name"], row.get("reason", "FAIL")))
        for wname, wm in run.get("metrics", {}).items():
            incomplete += int(wm.get("incomplete", 0))
            if int(wm.get("incomplete", 0)) > 0:
                reasons.append("%s has %d incomplete samples" %
                               (wname, wm["incomplete"]))
        for fname, fm in run.get("form_metrics", {}).items():
            incomplete += int(fm.get("incomplete", 0))
            if int(fm.get("incomplete", 0)) > 0:
                reasons.append("form %s has %d incomplete samples" %
                               (fname, fm["incomplete"]))
        reasons.extend(eval_errors)
        has_fail = (any(r["status"] == "FAIL" for r in all_rows) or
                    incomplete > 0 or bool(eval_errors))
        has_skip = (bool(missing) or bool(skipped_workloads) or
                    any(r["status"] == "SKIP" for r in all_rows))
        verdict = "FAIL" if has_fail else ("SKIP" if has_skip else "PASS")
        run_result = {
            "users": users,
            "window_s": run.get("window_s"),
            "metrics": run.get("metrics", {}),
            "interactive_samples_by_user": run.get("interactive_samples_by_user", {}),
            "contracts": rows,
            "canonical_contracts": canonical_rows,
            "reasons": reasons,
            "verdict": verdict,
        }
        if "form_metrics" in run:
            run_result["form_metrics"] = run["form_metrics"]
        if "interactive_samples_by_form" in run:
            run_result["interactive_samples_by_form"] = run["interactive_samples_by_form"]
        runs_out.append(run_result)
    counts = {"PASS": 0, "FAIL": 0, "SKIP": 0}
    canonical_counts = {"PASS": 0, "FAIL": 0, "SKIP": 0}
    for run in runs_out:
        counts[run["verdict"]] = counts.get(run["verdict"], 0) + 1
        for row in run.get("canonical_contracts", []):
            status = row.get("status")
            if status in canonical_counts:
                canonical_counts[status] += 1
    if counts["FAIL"]:
        verdict = "FAIL"
    elif counts["SKIP"] or skipped or errors:
        verdict = "SKIP"
    else:
        verdict = "PASS"
    result = {
        "schema": RESULT_SCHEMA,
        "mode": mode,
        "scenario": scenario_doc["name"],
        "target": target,
        "seed": seed,
        "runs": runs_out,
        "counts": counts,
        "canonical_contracts_schema": CANONICAL_CONTRACTS_SCHEMA,
        "canonical_contracts_defined": len(canonical_contracts),
        "canonical_counts": canonical_counts,
        "skipped": skipped,
        "errors": errors,
        "verdict": verdict,
        "passed": verdict == "PASS",
    }
    return result


def simulate_scenario(scenario_doc: dict, seed: int | None = None,
                      canonical_path: str | Path | None = None) -> dict:
    validation = validate_scenario(scenario_doc, canonical_path=canonical_path)
    use_seed = validation["seed"] if seed is None else _integer(seed, "seed", 0)
    raw_runs = []
    for users in VALID_USERS:
        raw_runs.append(_run_model(scenario_doc, users, use_seed))
    result = evaluate_result(scenario_doc, "sim", "deterministic-60hz-model",
                             raw_runs, canonical_path=canonical_path)
    result["seed"] = use_seed
    return result


# ---------------------------------------------------------------------------
# external measured samples (MAME/ROCK)

def _validate_sample_records(run: Any, what: str, users: int,
                              form_names: list[str] | None = None) -> list:
    if not isinstance(run, dict):
        raise TailError("%s: expected an object" % what)
    raw_samples = run.get("samples")
    if raw_samples is None:
        raise TailError("%s.samples: expected a list" % what)
    if not isinstance(raw_samples, list):
        raise TailError("%s.samples: expected a list" % what)
    records = []
    seqs = {}
    for index, raw in enumerate(raw_samples):
        sw = "%s.samples[%d]" % (what, index)
        if not isinstance(raw, dict):
            raise TailError("%s: expected an object" % sw)
        workload = raw.get("workload")
        if workload not in REQUIRED_WORKLOADS:
            raise TailError("%s.workload: expected one of %s" %
                            (sw, ", ".join(REQUIRED_WORKLOADS)))
        seq = _integer(raw.get("seq"), sw + ".seq", 1)
        arrival = _nonneg(raw.get("arrival_s"), sw + ".arrival_s")
        latency = _number(raw.get("latency_s"), sw + ".latency_s")
        if latency <= 0:
            raise TailError("%s.latency_s: expected > 0" % sw)
        ok = raw.get("ok", True)
        if not isinstance(ok, bool):
            raise TailError("%s.ok: expected boolean" % sw)
        user = raw.get("user")
        if workload == "interactive":
            user = _integer(user, sw + ".user", 0, users - 1)
        elif user is not None:
            raise TailError("%s.user: only interactive samples carry user" % sw)
        form = raw.get("form")
        if form is not None:
            if not isinstance(form, str) or not form:
                raise TailError("%s.form: expected non-empty string" % sw)
            if workload != "interactive":
                raise TailError("%s.form: only interactive samples carry form" % sw)
        if form_names:
            if workload == "interactive" and form is None:
                raise TailError("%s.form: interactive sample must name one of "
                                "the declared forms" % sw)
            if form is not None and form not in form_names:
                raise TailError("%s.form: unknown interactive form %r" % (sw, form))
        elif form is not None:
            raise TailError("%s.form: scenario declares no interactive_forms" % sw)
        key = (workload, user)
        prev = seqs.get(key, 0)
        if seq <= prev:
            raise TailError("%s.seq: per-workload/user sequence must increase "
                            "(%d <= %d)" % (sw, seq, prev))
        seqs[key] = seq
        bytes_n = _integer(raw.get("bytes", 0), sw + ".bytes", 0)
        entries_n = _integer(raw.get("entries", 0), sw + ".entries", 0)
        rec = {
            "workload": workload, "user": user, "seq": seq,
            "arrival_s": arrival, "latency_s": latency,
            "bytes": bytes_n, "entries": entries_n, "completed": ok,
        }
        if form is not None:
            rec["form"] = form
        records.append(rec)
    return records


def evaluate_samples(scenario_doc: dict, doc: Any,
                     canonical_path: str | Path | None = None) -> dict:
    """Evaluate a measured ``a2-tail-samples-v1`` document."""
    validation = validate_scenario(scenario_doc, canonical_path=canonical_path)
    form_names = list(validation.get("forms", []))
    if not isinstance(doc, dict):
        raise TailError("samples: expected an object")
    if doc.get("schema") != SAMPLES_SCHEMA:
        raise TailError("samples.schema: expected %r, got %r" %
                        (SAMPLES_SCHEMA, doc.get("schema")))
    if doc.get("scenario") != scenario_doc["name"]:
        raise TailError("samples.scenario: expected %r, got %r" %
                        (scenario_doc["name"], doc.get("scenario")))
    target = doc.get("target")
    if not isinstance(target, str) or not target:
        raise TailError("samples.target: expected non-empty string")
    complete = doc.get("complete", True)
    if not isinstance(complete, bool):
        raise TailError("samples.complete: expected boolean")
    raw_runs = doc.get("runs")
    if not isinstance(raw_runs, list):
        raise TailError("samples.runs: expected a list")
    skipped = []
    force_skip = False
    if not complete:
        force_skip = True
        skipped.append(doc.get("skip_reason") or "samples marked incomplete")
    raw_by_users = {}
    for index, raw in enumerate(raw_runs):
        what = "samples.runs[%d]" % index
        if not isinstance(raw, dict):
            raise TailError("%s: expected an object" % what)
        users = _integer(raw.get("users"), what + ".users", 1, 4)
        if users in raw_by_users:
            raise TailError("%s.users: duplicate run for users=%d" % (what, users))
        raw_by_users[users] = raw
    built = []
    for users in VALID_USERS:
        raw = raw_by_users.get(users)
        if raw is None:
            continue
        what = "samples.run[users=%d]" % users
        if force_skip:
            built.append({"users": users, "skipped": True,
                          "skip_reason": skipped[0]})
            continue
        skipped_flag = raw.get("skipped", False)
        if not isinstance(skipped_flag, bool):
            raise TailError("%s.skipped: expected boolean" % what)
        skip_reason = raw.get("skip_reason")
        if skip_reason is not None and (not isinstance(skip_reason, str) or not skip_reason):
            raise TailError("%s.skip_reason: expected non-empty string" % what)
        if skipped_flag:
            built.append({"users": users, "skipped": True,
                          "skip_reason": skip_reason or "run skipped by producer"})
            continue
        window_s = _positive(raw.get("window_s"), what + ".window_s")
        records = _validate_sample_records(raw, what, users, form_names)
        grouped = {name: [] for name in REQUIRED_WORKLOADS}
        form_grouped = {name: [] for name in form_names}
        failed = 0
        for rec in records:
            if not rec["completed"]:
                failed += 1
            grouped[rec["workload"]].append(rec)
            if rec["workload"] == "interactive" and rec.get("form") in form_grouped:
                form_grouped[rec["form"]].append(rec)
        skipped_workloads = []
        if raw.get("skipped_workloads") is not None:
            if not isinstance(raw["skipped_workloads"], list):
                raise TailError("%s.skipped_workloads: expected list" % what)
            for item in raw["skipped_workloads"]:
                if item not in REQUIRED_WORKLOADS:
                    raise TailError("%s.skipped_workloads: bad workload %r" %
                                    (what, item))
                if item not in skipped_workloads:
                    skipped_workloads.append(item)
        missing = [name for name in REQUIRED_WORKLOADS if not grouped[name]]
        for item in skipped_workloads:
            if item not in missing:
                missing.append(item)
        run_errors = []
        if failed:
            run_errors.append("%s has %d failed samples (ok=false)" % (what, failed))
        if "interactive" in grouped and "interactive" not in missing:
            present_users = {rec["user"] for rec in grouped["interactive"]}
            for u in range(users):
                if u not in present_users:
                    missing.append("interactive-user-%d" % u)
        for fname in form_names:
            if not form_grouped[fname]:
                missing.append("interactive-form-%s" % fname)
        metrics = {}
        for name in REQUIRED_WORKLOADS:
            recs = grouped[name]
            if not recs or name in skipped_workloads:
                continue
            agg = aggregate_samples(recs)
            ops = agg["count"] / window_s
            metrics[name] = {
                "count": agg["count"],
                "p50_s": agg["p50_s"],
                "p95_s": agg["p95_s"],
                "p99_s": agg["p99_s"],
                "max_s": agg["max_s"],
                "mean_s": agg["mean_s"],
                "throughput_ops_s": round(ops, 4),
                "bytes": agg["bytes"],
                "throughput_bytes_s": round(agg["bytes"] / window_s, 4),
                "entries": agg["entries"],
                "throughput_entries_s": round(agg["entries"] / window_s, 4),
                "incomplete": agg["incomplete"],
            }
        by_user = {str(u): 0 for u in range(users)}
        if "interactive" in grouped:
            for rec in grouped["interactive"]:
                by_user[str(rec["user"])] += 1
        run_built = {
            "users": users,
            "window_s": window_s,
            "metrics": metrics,
            "skipped_workloads": skipped_workloads,
            "missing": missing,
            "errors": run_errors,
            "interactive_samples_by_user": by_user,
        }
        if form_names:
            form_metrics = {}
            for fname in form_names:
                recs = form_grouped[fname]
                if not recs:
                    continue
                agg = aggregate_samples(recs)
                form_metrics[fname] = {
                    "count": agg["count"],
                    "p50_s": agg["p50_s"],
                    "p95_s": agg["p95_s"],
                    "p99_s": agg["p99_s"],
                    "max_s": agg["max_s"],
                    "mean_s": agg["mean_s"],
                    "throughput_ops_s": round(agg["count"] / window_s, 4),
                    "bytes": agg["bytes"],
                    "throughput_bytes_s": round(agg["bytes"] / window_s, 4),
                    "entries": agg["entries"],
                    "throughput_entries_s": round(agg["entries"] / window_s, 4),
                    "incomplete": agg["incomplete"],
                }
            run_built["form_metrics"] = form_metrics
            run_built["interactive_samples_by_form"] = {
                fname: len(form_grouped[fname]) for fname in form_names
            }
        built.append(run_built)
    return evaluate_result(scenario_doc, "samples", target, built,
                           skipped=skipped, errors=[],
                           canonical_path=canonical_path)


# ---------------------------------------------------------------------------
# self-test (known-good / known-bad)

def _selftest_checks(doc: dict, canonical_path: str | Path | None = None) -> list:
    """Return list of (ok, description) for tool-level self-test."""
    checks = []

    def ck(cond: bool, what: str) -> None:
        checks.append((bool(cond), what))

    validation = validate_scenario(doc, canonical_path=canonical_path)
    good1 = simulate_scenario(doc, canonical_path=canonical_path)
    good2 = simulate_scenario(doc, canonical_path=canonical_path)
    ck(good1 == good2, "known-good sim deterministic (same seed -> identical result)")
    ck(good1["verdict"] == "PASS" and good1["passed"] is True,
       "known-good scenario passes all three-value contracts")
    ck(len(good1["runs"]) == 4, "known-good covers 1..4 interactive users")
    for run in good1["runs"]:
        metrics = run["metrics"]
        ck(run["verdict"] == "PASS",
           "run users=%d verdict PASS" % run["users"])
        ck(all(metrics[w]["p50_s"] <= metrics[w]["p95_s"] <=
               metrics[w]["p99_s"] <= metrics[w]["max_s"]
               for w in REQUIRED_WORKLOADS),
           "users=%d p50 <= p95 <= p99 <= max for all workloads" % run["users"])
        ck(all(metrics[w]["throughput_ops_s"] > 0
               for w in REQUIRED_WORKLOADS),
           "users=%d all workloads have positive throughput" % run["users"])
    p95s = [r["metrics"]["interactive"]["p95_s"] for r in good1["runs"]]
    ck(p95s[-1] >= p95s[0],
       "interactive p95 does not fall at higher user counts (%s)" % p95s)
    ck(all(r["metrics"]["interactive"]["throughput_ops_s"] > 0
           for r in good1["runs"]),
       "interactive throughput reported for every user count")
    canonical_expected = bool(validation.get("canonical_contracts"))
    if canonical_expected:
        ck(validation.get("canonical_schema") == CANONICAL_CONTRACTS_SCHEMA,
           "canonical a2-perf-contracts-v1 table validated via os-dogfood scorer")
        ck(len(validation.get("canonical_contracts", [])) == 36,
           "canonical latency contracts cover 36 p50/p95/p99 x workload x user cells")
        ck(good1.get("canonical_counts") == {"PASS": 36, "FAIL": 0, "SKIP": 0},
           "known-good scenario passes all canonical latency contracts")

    # Known-bad: overloaded background FS/HTTP model must FAIL contracts.
    bad_doc = json.loads(json.dumps(doc))
    bad_doc["model"]["fs"]["base_service_s"] = 45.0
    bad_doc["model"]["fs"]["traversal_rate_per_s"] = 2.0
    bad_doc["model"]["http"]["arrival_rate_per_s"] = 35.0
    bad_doc["model"]["http"]["base_service_s"] = 0.3
    bad = simulate_scenario(bad_doc, canonical_path=canonical_path)
    ck(bad["verdict"] == "FAIL" and bad["passed"] is False,
       "known-bad overload model FAILs regression contracts")
    ck(any(r["verdict"] == "FAIL" for r in bad["runs"]),
       "known-bad overload has at least one FAIL run")
    if canonical_expected:
        ck(bad.get("canonical_counts", {}).get("FAIL", 0) > 0,
           "known-bad overload FAILs canonical latency contracts")

    # Known-bad: skipped/missing samples never count as PASS.
    eng = {"schema": SAMPLES_SCHEMA, "scenario": doc["name"], "target": "MAME-test"}
    skipped_doc = dict(eng, complete=False, skip_reason="MAME boot not requested",
                       runs=[])
    skipped = evaluate_samples(doc, skipped_doc, canonical_path=canonical_path)
    ck(skipped["verdict"] == "SKIP" and skipped["passed"] is False,
       "SKIP is never PASS (incomplete sample doc -> SKIP)")
    ck(skipped["counts"]["PASS"] == 0, "SKIP result has zero PASS runs")
    ck(skipped["counts"]["SKIP"] == 4, "SKIP result counts all missing runs as SKIP")
    if canonical_expected:
        ck(skipped.get("canonical_counts", {}).get("PASS", 0) == 0,
           "SKIP result has zero canonical PASS contracts")

    forms = validation.get("forms", [])
    if forms:
        ck(all("form_metrics" in run and
               set(run["form_metrics"]) == set(forms)
               for run in good1["runs"]),
           "known-good sim reports metrics for every declared interactive form")
        bad_form_doc = json.loads(json.dumps(doc))
        bad_form_doc["interactive_forms"][0]["base_service_s"] = 1.5
        bad_form_doc["interactive_forms"][0]["jitter_s"] = 0.0
        bad_form = simulate_scenario(bad_form_doc)
        form_rows = [row for run in bad_form["runs"]
                     for row in run["contracts"]
                     if row.get("form") == forms[0]]
        ck(any(row["status"] == "FAIL" and
               "enforced ceiling" in row.get("reason", "")
               for row in form_rows),
           "known-bad slow interactive form FAILs its explicit ceiling")

    return checks


def self_test(scenario_doc: dict | None = None,
              canonical_path: str | Path | None = None) -> list:
    if scenario_doc is None:
        scenario_doc = load_scenario(default_scenario_path(),
                                     canonical_path=canonical_path)
    return _selftest_checks(scenario_doc, canonical_path=canonical_path)


# ---------------------------------------------------------------------------
# CLI

def _exit_for_verdict(verdict: str) -> int:
    return {"PASS": EXIT_PASS, "FAIL": EXIT_FAIL, "SKIP": EXIT_SKIP}.get(
        verdict, EXIT_FAIL)


def main(argv: list | None = None) -> int:
    parser = argparse.ArgumentParser(
        prog="a2tail",
        description="workstation concurrency tail-latency harness (%s)" %
                    SCENARIO_SCHEMA)
    parser.add_argument("--scenario", metavar="FILE",
                        default=str(default_scenario_path()),
                        help="scenario/contract/MAME-ROCK spec JSON")
    parser.add_argument("--canonical-contracts", metavar="FILE",
                        default=None,
                        help="canonical a2-perf-contracts-v1 latency table JSON")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--sim", action="store_true",
                      help="run deterministic 60 Hz model (default)")
    mode.add_argument("--samples", metavar="FILE",
                      help="score measured a2-tail-samples-v1 JSON")
    mode.add_argument("--validate", action="store_true",
                      help="validate scenario and exit")
    mode.add_argument("--self-test", action="store_true",
                      help="run compact known-good/known-bad checks")
    parser.add_argument("--seed", type=int,
                        help="override scenario seed in --sim mode")
    args = parser.parse_args(argv)
    try:
        scenario_doc = load_scenario(args.scenario,
                                     canonical_path=args.canonical_contracts)
        if args.validate:
            v = validate_scenario(scenario_doc,
                                  canonical_path=args.canonical_contracts)
            summary = {
                "schema": SCENARIO_SCHEMA,
                "scenario": v["name"],
                "valid": True,
                "users": v["users"],
                "contracts": len(v["contracts"]),
                "mame_rock_required": True,
            }
            if v.get("canonical_contracts"):
                summary["canonical_schema"] = v["canonical_schema"]
                summary["canonical_contracts"] = len(v["canonical_contracts"])
            if v.get("forms"):
                summary["forms"] = len(v["forms"])
                summary["form_contracts"] = sum(
                    1 for c in v["contracts"] if c.form is not None)
            print(json.dumps(summary, sort_keys=True))
            return EXIT_PASS
        if args.self_test:
            checks = self_test(scenario_doc,
                               canonical_path=args.canonical_contracts)
            failed = [what for ok, what in checks if not ok]
            for ok, what in checks:
                print("  %s %s" % ("ok  " if ok else "FAIL", what))
            if failed:
                print("a2tail: SELF-TEST FAIL (%d/%d)" %
                      (len(failed), len(checks)))
                return EXIT_FAIL
            print("a2tail: SELF-TEST PASS (%d checks)" % len(checks))
            return EXIT_PASS
        if args.samples:
            try:
                raw = json.loads(Path(args.samples).read_text(encoding="utf-8"))
            except OSError as exc:
                raise TailError("cannot read samples %s: %s" %
                                (args.samples, exc)) from exc
            except json.JSONDecodeError as exc:
                raise TailError("cannot parse samples %s: %s" %
                                (args.samples, exc)) from exc
            result = evaluate_samples(scenario_doc, raw,
                                      canonical_path=args.canonical_contracts)
            print(json.dumps(result, indent=2, sort_keys=True))
            return _exit_for_verdict(result["verdict"])
        if args.seed is not None and args.seed < 0:
            raise TailError("seed must be >= 0")
        result = simulate_scenario(scenario_doc, seed=args.seed,
                                   canonical_path=args.canonical_contracts)
        print(json.dumps(result, indent=2, sort_keys=True))
        return _exit_for_verdict(result["verdict"])
    except TailError as exc:
        print("a2tail: %s" % exc, file=sys.stderr)
        return EXIT_ERROR


if __name__ == "__main__":
    sys.exit(main())
