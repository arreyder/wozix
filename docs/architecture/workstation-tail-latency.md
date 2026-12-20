# Workstation concurrency tail-latency harness (A2-2185 / A2-2203)

Status: **HOST harness/scenario design only**. No guest, kernel, syscall, ABI,
or card bytes change; no MAME boot is required. The executable harness is
`tools/a2tail.py`, its suite is `tools/test-a2tail.py` (28 test methods,
wired into `scripts/test-host-scripts.sh`), the scenario/legacy-contract/
MAME-ROCK spec is `tests/perf/workstation-tail-latency.json`, and the A2-2203
canonical-schema latency table is `tests/perf/workstation-tail-contracts.json`
(host suite `scripts/test-a2tail-canonical-host.py`, wired into
`scripts/test-host-scripts.sh`).

This implements the `P1-WORKSTATION-CONCURRENCY-TAIL-LATENCY` measurement
track: interactive responsiveness under concurrent HTTP requests, background
filesystem traversal, and **1..4 interactive users**, reporting
**p50/p95/p99 tail latency plus throughput** and gating regressions with the
three-value (objective / qualified baseline / enforced bound) format aligned
with A2-2179 `a2-perf-contracts-v1`. A2-2203 adds a canonical
`a2-perf-contracts-v1` latency projection covering all 36 p50/p95/p99 cells
across interactive, HTTP and FS workloads x 1..4 users, validated through the
existing `scripts/os-dogfood-score.py` contract validator and ceiling
algorithm without modifying the A2-2195 ratchet or A2-2193 files.

## 1. What is measured

Each scenario run has an observed window `W = duration_s - warmup_s`
(58.0 s at the shipped 60 s / 2 s warmup) and three required workloads:

| Workload | Load shape | Reported latency samples | Throughput |
|---|---|---|---|
| `interactive` | 1..4 users, one probe per user per second (58 samples/user in the shipped window), staggered 0.02 s | per-probe completion latency | `throughput_ops_s` (probes/s), per-user sample counts |
| `http` | host-loopback HTTP GET load at 5 req/s, 512-byte responses | per-request completion latency | `throughput_ops_s` (req/s), `throughput_bytes_s` |
| `fs` | background `du /bin`-class traversal, ~212 entries per traversal, 0.12 traversals/s | per-traversal completion latency | `throughput_ops_s` (jobs/s), `throughput_entries_s` |

Latency metrics are seconds, rounded to 6 decimals, using **nearest-rank
percentiles** (`p50_s`, `p95_s`, `p99_s`, plus `max_s`, `mean_s`) over all
samples of that workload in the window. Throughput is completed samples
divided by `W` (and bytes or entries divided by `W`). Counts, bytes, entries,
incomplete-sample count, and per-user interactive sample counts are also
emitted in `a2-tail-result-v1` JSON. No sockets, HTTP server, guest, MAME,
or hardware are opened by the harness: both the model and the sample scorer
are pure offline functions.

## 2. Deterministic model / CI mode

`--sim` (the default) runs a deterministic 60 Hz (`quantum_hz: 60`) tick
discrete-event model. Every arrival, service quantum and completion is
integer tick based, driven by fixed integer-seed `random.Random` streams;
same scenario + seed always yields byte-identical JSON.

- Arrivals: interactive users arrive at integer ticks with staggered phase;
  HTTP and FS arrivals use seeded exponential inter-arrival times. Service
  demands are rounded to ticks with bounded seeded jitter.
- Scheduler: one shared server; at each tick the highest-priority queued job
  runs for one tick, with preemption at tick boundaries: `interactive` >
  `http` > `fs`, FIFO within a class. This models a 60 Hz guest slice under
  background FS/HTTP load without claiming cycle-exact 65C02 timing.
- Window: warmup is 2 s; samples are collected for arrivals in
  `[warmup, duration)`. After `duration` the model drains queues for up to
  10 s; any still-incomplete window job is recorded with `completed: false`
  and forces the run verdict `FAIL`.

Shipped seed `2185` baseline (`workstation-concurrency-tail-v1`):

| Users | interactive p50 / p95 / p99 / max (s) | interactive ops/s | HTTP p50 / p95 (s) | HTTP req/s | FS p95 (s) | FS entries/s |
|---:|---|---:|---|---:|---:|---:|
| 1 | 0.116667 / 0.133333 / 0.133333 / 0.133333 | 1.0 | 0.083333 / 0.250000 | 5.0690 | 3.366667 | 14.6207 |
| 2 | 0.133333 / 0.250000 / 0.250000 / 0.250000 | 2.0 | 0.100000 / 0.333333 | 5.8448 | 5.716667 | 18.2759 |
| 3 | 0.216667 / 0.350000 / 0.366667 / 0.366667 | 3.0 | 0.133333 / 0.450000 | 4.6207 | 7.750000 | 25.5862 |
| 4 | 0.250000 / 0.450000 / 0.466667 / 0.483333 | 4.0 | 0.283333 / 0.666667 | 4.5690 | 8.583333 | 21.9310 |

These numbers are model outputs, not physical or MAME measurements. They
show the intended shape: interactive tail latency rises with concurrent
users and background HTTP/FS traffic while interactive throughput scales
1..4 probes/s.

## 3. Three-value contracts (A2-2179-aligned + A2-2203 canonical projection)

The legacy scenario block `contracts.schema` is `a2-tail-contracts-v1`,
using the A2-2179 `objective` / `baseline` / enforced-bound conventions and
`max_tolerance_pct: 25.0` (retained for throughput floors and backward
compatibility with A2-2185):

- **Lower-is-better latency contracts** (`kind: workstation-tail-latency`,
  `unit: s`, `direction: lower`): `objective < baseline < ceiling`, where
  `ceiling = ceil_to_0.01(baseline * (1 + tolerance_pct/100))` and
  `0 < tolerance_pct <= 25`. A measured latency `<= ceiling` passes; above
  ceiling is `FAIL`. `objective_met` records whether the aspirational
  objective was reached even when the regression gate passes. An optional
  `xfail_issue` only excuses `objective < measured <= baseline`; any
  measurement above the qualified baseline is a hard `FAIL` (XFAIL cannot
  conceal deterioration), matching A2-2179.
- **Higher-is-better throughput contracts** (`kind: workstation-throughput`,
  `unit: ops/s | req/s | entries/s`, `direction: higher`): `floor` is the
  enforced bound, `floor = floor_to_0.01(baseline * (1 - tolerance_pct/100))`
  with `objective > baseline > floor`. Throughput `>= floor` passes; below
  floor is `FAIL`; `objective_met` records whether the aspirational target
  was reached.
- **Validation is fail-closed** (exit 2): schema/id mismatch, wrong
  direction/unit/metric pairing, objective/baseline ordering violation,
  wrong derived ceiling/floor, tolerance over 25%, unqualified contract,
  duplicate names, missing interactive p50/p95/p99 coverage for any of
  1..4 users, and missing throughput coverage all fail. Scenario
  validation also requires `users == [1,2,3,4]`, 60 Hz, warmup < duration,
  positive model parameters, and a complete `mame_rock` spec.

The shipped scenario has **23 legacy contracts**: interactive p50/p95/p99
for each user count 1..4, HTTP p95 for each user count, interactive
throughput at 1..4 users, HTTP req/s at 4 users, FS p95 at 4 users, and FS
entries/s at 4 users. Every legacy contract is `qualified: true` with
`qualified_by: A2-2185` and a source note.

### 3.1 Canonical `a2-perf-contracts-v1` latency projection (A2-2203)

`tests/perf/workstation-tail-contracts.json` is a separate canonical
`a2-perf-contracts-v1` table (`max_tolerance_pct: 25.0`, 36 lower-is-better
latency contracts): every combination of `p50_s`/`p95_s`/`p99_s`, workloads
`interactive`/`http`/`fs`, and users `1..4`. Each contract has the canonical
required fields (`name`, `kind`, `unit`, `objective`, `baseline`,
`tolerance_pct`, `ceiling`, `qualified`, `qualified_by`, `source`) plus
scenario mapping fields (`workload`, `metric`, `users`, `direction`):

- Baselines are exact 60 Hz model ticks for seed 2185:
  `baseline = round(metric_s * 60)`, `objective = floor(3 * baseline / 4)`
  (25% aspirational target), `tolerance_pct = 10.0`, and
  `ceiling = scripts/os-dogfood-score.py compute_ceiling(baseline, 10, "cycles")`.
  One cycle is one 60 Hz model tick (`1 cycle = 1/60 s`), so all 36 baseline
  rows are exact integers from the model without rounding loss.
- `kind` is `rock-perf-guardrail`, `unit` is `cycles`, and names start with
  `rock:workstation-tail.`. This is the canonical schema's lower-is-better
  cycle variant; it validates unchanged on trunk and with A2-2195's
  kind/unit/name-prefix closure without touching `scripts/perf-contracts.json`,
  `scripts/os-dogfood-score.py`, or the ratchet helpers. These are host-model
  latency contracts, not ROCK guest anchors; the ROCK `include_str!` table is
  unchanged and only `a2tail.py` evaluates this separate file.
- Validation reuses the canonical scorer directly: `a2tail.py` lazily loads
  `scripts/os-dogfood-score.py` (stdlib `importlib`, no `__pycache__` writes)
  and calls `validate_contract_doc` plus `compute_ceiling`. Tail-only closed
  checks then enforce exact 36-cell coverage, names, integer cycle values,
  scenario/quantum binding, and no XFAIL fields. `load_contracts` /
  `--check-contracts` remain dogfood-window-bound by design, so they are not
  used to load this separate table; no shared contract or ratchet file changes.
- Scoring converts metrics with
  `measured_cycles = round(metric_s * quantum_hz, 6)` and enforces
  `measured_cycles <= ceiling` with objective-miss reporting and no XFAIL.
  Each run emits `canonical_contracts` rows with cycle and second conversions
  (`measured_cycles`, `measured_s`, `baseline_s`, `objective_s`, `ceiling_s`);
  result JSON adds `canonical_contracts_schema`
  (`a2-perf-contracts-v1`), `canonical_contracts_defined` (36), and
  `canonical_counts`. Canonical `FAIL`/`SKIP` rows participate in run/overall
  verdict precedence exactly like legacy rows.

`--canonical-contracts FILE` overrides the table path. `--validate` reports
both `contracts: 23` and `canonical_contracts: 36` with
`canonical_schema: a2-perf-contracts-v1`.

Per-run and overall verdict precedence is `FAIL` > `SKIP` > `PASS`.
Overall result JSON includes `verdict`, `passed` (true only for PASS),
`counts`, legacy contract rows, canonical contract rows, and per-run metrics.

## 4. MAME/ROCK-capable scenario spec and sample ingestion

The same scenario JSON contains `mame_rock` with schema
`a2-tail-mame-rock-spec-v1` and `required: true`. It defines concrete
markers and load commands so a future MAME/ROCK runner can collect real
samples without changing the scorer:

- markers: `TAIL-START`, `TAIL-END`, `TAIL-INTERACTIVE-START/END`,
  `TAIL-HTTP-START/END`, `TAIL-FS-START/END`, and `TAIL-SKIP`;
- clock: MAME Lua/TAS markers or ROCK trace emulated seconds (host
  monotonic clock only for capture timestamps);
- sampling: 60 s / 2 s warmup, required runs `[1,2,3,4]`,
  ~1 probe/s/user interactive, 5 HTTP req/s, 0.12 FS traversals/s;
- commands: per-user guest shell probe (`time -p true`/echo round-trip),
  loopback HTTP GET loop, background `du /bin` traversal, and `TAIL-SKIP`
  for unavailable target/workload;
- `skip_policy`: any `TAIL-SKIP`, `complete=false`, skipped run/workload,
  missing required user count (1..4), or missing required workload yields
  `SKIP` (exit 3, `passed=false`); **SKIP must never count as PASS**, and
  strict CI must fail on SKIP.

Measured input uses schema `a2-tail-samples-v1`:

```json
{
  "schema": "a2-tail-samples-v1",
  "scenario": "workstation-concurrency-tail-v1",
  "target": "MAME 0.285 / ROCK",
  "complete": true,
  "runs": [
    {"users": 1, "window_s": 58.0,
     "samples": [
       {"workload": "interactive", "user": 0, "seq": 1,
        "arrival_s": 0.0, "latency_s": 0.12, "bytes": 0, "entries": 0,
        "ok": true},
       {"workload": "http", "seq": 1, "arrival_s": 0.0,
        "latency_s": 0.20, "bytes": 512, "entries": 0, "ok": true},
       {"workload": "fs", "seq": 1, "arrival_s": 0.0,
        "latency_s": 1.80, "bytes": 0, "entries": 212, "ok": true}
     ]}
  ]
}
```

`--samples FILE` validates the document strictly (finite non-negative
arrival, positive latency, monotonic per-workload/user `seq`, valid
interactive `user` in `0..users-1`, boolean `ok`, no duplicate user runs)
and computes the identical metrics/contract rows in `mode: "samples"`.
Rules:

- Missing required run (users 1..4), missing required workload, missing
  interactive user sample, `complete: false`, `skipped: true`, or
  `skipped_workloads` => run/overall `SKIP` (exit 3, never PASS). Even
  partial `PASS` rows are counted separately and the overall verdict is
  `SKIP`.
- A sample with `ok: false` is a runtime failure => `FAIL` (exit 1), not
  SKIP/PASS.
- Malformed JSON/schema/bounds => exit 2 with `a2tail: <reason>` on stderr.
- The full `a2tail-samples-v1` document is emitted as a template by a
  future MAME/ROCK adapter; this task does not boot MAME or claim `EMU` or
  `PHYSICAL` qualification.

## 5. CLI, self-tests, and wiring

```sh
python3 -I -B tools/a2tail.py --validate
python3 -I -B tools/a2tail.py --sim                 # default CI mode
python3 -I -B tools/a2tail.py --sim --seed 2185
python3 -I -B tools/a2tail.py --samples FILE        # measured MAME/ROCK JSON
python3 -I -B tools/a2tail.py --self-test
python3 -I -B tools/a2tail.py --validate --canonical-contracts FILE
python3 -I -B tools/test-a2tail.py
python3 -I -B scripts/test-a2tail-canonical-host.py
```

Exit codes: `0` PASS, `1` FAIL, `2` validation/usage error, `3` SKIP.
`--sim` emits sorted deterministic JSON and never touches sockets,
subprocesses, hardware, or the guest tree. `--self-test` runs 27 compact
checks (known-good deterministic pass/invariants, 36/36 canonical pass,
known-bad overload FAIL including canonical FAIL, SKIP-never-PASS including
zero canonical PASS rows). `tools/test-a2tail.py` adds 28 test methods
covering scenario/contract mutation rejection, three-value derivation,
boundary pass/fail, XFAIL bounds, model determinism/invariants, known-bad
overload/latency mutation, canonical schema/36-cell coverage, a canonical-only
HTTP p50 regression the legacy 23 contracts miss, sample scoring
PASS/FAIL/SKIP/error, failed samples, missing runs/workloads/users, and AST
import/hygiene checks (stdlib-only, no network/subprocess imports).
`scripts/test-a2tail-canonical-host.py` adds **81 checks** covering canonical
schema reuse through the real os-dogfood scorer, all 36 cells/ceilings,
fail-closed mutation rejection, known-good/known-bad model and sample
fixtures, canonical SKIP semantics, deterministic CLI modes and import
hygiene.

`scripts/test-host-scripts.sh` adds stages running
`python3 -I -B "$REPO_ROOT/tools/test-a2tail.py"` and
`python3 -I -B "$REPO_ROOT/scripts/test-a2tail-canonical-host.py"`; no `SKIP`
outcome from a required check is counted as `PASS`.

## Proven / Tested / Trusted / Out of Scope

- **Proven (HOST):** deterministic 60 Hz tick model and scenario/contract
  definitions produce repeatable per-user p50/p95/p99 latencies and
  throughput for interactive + HTTP + background FS workloads; 23 legacy
  three-value contracts enforce objective/baseline/ceiling (latency) and
  objective/baseline/floor (throughput), and the A2-2203 canonical
  `a2-perf-contracts-v1` table adds all 36 p50/p95/p99 x workload x user
  cells with scorer-derived integer cycle ceilings; fail-closed validation,
  canonical scorer reuse, and `SKIP` never counted as `PASS`; known-good and
  known-bad model/sample self-tests are wired into host-scripts.
- **Tested:** scenario/contract/sample validation failures (schema,
  ordering, derived bound mismatch, tolerance >25%, duplicate names,
  missing coverage/users/fields/sequences, boolean rejection), canonical
  schema/coverage/name/kind/unit/bool/ceiling/xfail mutation rejections and
  real `os-dogfood-score.py` `validate_contract_doc`/`compute_ceiling` reuse,
  byte-identical sim runs, seed override determinism, model invariants
  (`p50<=p95<=p99<=max`, positive throughput, incomplete=0 at baseline),
  p95 growth with user count, known-bad overload and slower interactive
  models FAIL legacy and canonical gates with ceiling reasons, canonical-only
  HTTP p50 regression caught when legacy contracts pass, throughput-floor
  failures, failed `ok:false` samples FAIL, SKIP variants (complete=false,
  missing run, skipped run, skipped workload, missing interactive user) never
  PASS and canonical SKIP rows never PASS, CLI exit codes 0/1/2/3,
  `--self-test` 27/27 checks, AST stdlib-only import/no-network proof, twice
  deterministic suites (28 tool tests + 81 canonical host checks),
  host-scripts wiring, tmp-guards, diff-check.
- **Trusted:** the 60 Hz model is an intentional abstraction of Wozix
  scheduling and HTTP/FS service, not a cycle-exact guest simulator; the
  shipped baseline metrics are model outputs, not MAME/EMU/PHYSICAL
  measurements. A future MAME/ROCK adapter must emit `a2-tail-samples-v1`
  with the specified markers and emulated-seconds timebase to turn the
  scenario into real evidence. The canonical table uses the existing
  os-dogfood scorer validator/ceiling authority; it does not change
  `scripts/perf-contracts.json`, A2-2195 ratchet helpers, or A2-2193 files.
- **Out of Scope:** booting MAME or ROCK in this HOST task; physical
  hardware/serial/network measurements; guest/kernel/ABI changes or
  builds; changing A2-2179's `scripts/os-dogfood-score.py` or
  `scripts/perf-contracts.json`; changing A2-2195 ratchet or A2-2193
  artifacts; tuning the model parameters against real MAME traces;
  source-level profiling; merging/folding/pushing (branch staged for
  non-author verify+fold).
