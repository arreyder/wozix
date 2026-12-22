# Workstation concurrency tail-latency harness (A2-2185 / A2-2203 / A2-2208 / A2-2239 / A2-2267 / A2-2314 / A2-2340 / A2-2361 / A2-2366 / A2-2390 / A2-2413 / A2-2443 / A2-2470 / A2-2977)

Status: **HOST harness/scenario design and live/mock measurement only**. No
guest, kernel, syscall, ABI, or card bytes change; no MAME boot is required.
The deterministic harness is `tools/a2tail.py`, its suite is
`tools/test-a2tail.py` (36 test methods,
wired into `scripts/test-host-scripts.sh` and
`scripts/test-trunk-ci.sh --host-only`), the original A2-2185 scenario/
legacy-contract/MAME-ROCK spec is `tests/perf/workstation-tail-latency.json`
(29 generic contracts: 17 latency + 12 throughput), the A2-2203
canonical-schema latency table is
`tests/perf/workstation-tail-contracts.json` (host suite
`scripts/test-a2tail-canonical-host.py`, wired into
`scripts/test-host-scripts.sh` and `scripts/test-trunk-ci.sh --host-only`),
and the A2-2208 interactive command-form scenario is
`tests/perf/workstation-tail-forms.json` (23 generic + 8 per-form p95
ceilings). Trunk-first note: A2-2208 was dispatched to build a harness that
A2-2185 had already landed on `main`; this extension adds only the missing
explicit command-form probes/flags and per-form ceilings while preserving
the default scenario and its A2-2185/A2-2203 outputs. A2-2239 completes the
default legacy throughput matrix with HTTP req/s and FS entries/s floors at
1..3 users (users=4 already had them), adds a full concurrent-workload
threshold matrix test across 1..4 users, and gates both host suites in
`scripts/test-trunk-ci.sh --host-only`; the A2-2208 forms scenario remains
23 generic + 8 form contracts. A2-2340 extends the canonical live/mock
harness with CLI `--fs-ops-total` propagation and a bounded `--all-users`
matrix report (`a2-tail-live-matrix-v1`) covering concurrent HTTP + FS
traversal + 1..4 interactive users, plus deterministic matrix unit tests;
the original single-run schema `a2-tail-live-result-v1` is unchanged.
A2-2361 hardens live realism (multi-level fixture tree,
differentiated interactive/HTTP payloads, live matrix coverage) and expands
the shipped default scenario to 48 contracts (all 36 p50/p95/p99 latency
cells plus 12 throughput contracts). A2-2366 tightens the default p99 ceiling
to 1.0 s and adds pure `assess_drift` warmup/soak comparison. A2-2390
exposes bounded warmup/soak measurement on the CLI
(`--warmup-windows`/`--soak-windows`/`--drift-max-ratio`/
`--drift-max-delta-s`, schema `a2-tail-live-soak-v1`) while preserving the
default single-run JSON shape. A2-2413 adds bounded profile scoring over
the 1..4-user live/mock matrix and raw sample sets: closed-schema
`a2-tail-live-profiles-v1` ceilings/floors
(`tests/perf/workstation-tail-live-profiles.json`), deterministic
nearest-rank p50/p95/p99 + throughput scoring
(`a2-tail-live-profile-score-v1` / `a2-tail-live-sample-score-v1`), and
fail-closed missing/malformed/regressed validation wired through
`scripts/test-workstation-tail-latency-host.py`. A2-2443 closes the offline
raw-sample CLI gap in that same scoring layer: a closed
`a2-tail-live-samples-v1` workload samples document (`users`, `wall_s`, and
non-empty `interactive`/`http`/`fs` sample arrays) is bounded-JSON loaded,
validated, and scored through `--score-samples FILE --profiles FILE` with
deterministic nearest-rank p50/p95/p99 + throughput output
(`a2-tail-live-sample-score-v1`) and exit `0`/`1`/`2` semantics matching
`--score-matrix`. A2-2470 adds overflow-safe/forged-input host validation
for percentile/matrix/soak accounting and scoring CLI fail-closed edges.
A2-2977 adds a separate host-driven 0/1/2/4-user concurrency & tail-latency
harness (`scripts/bench-workstation-concurrency.py`, suite
`scripts/host-tests.d/test-workstation-concurrency-bench-host.py`) that exercises idle
telnet/serial, concurrent typing with external host monotonic
prompt-to-prompt timings, HTTP, and FS traversal under explicit cold/warm
cache-state separation, with strictly separated boot-inclusive vs interval
CPU counters, bytes/s, failure counts, and per-user fairness.

This implements the `P1-WORKSTATION-CONCURRENCY-TAIL-LATENCY` measurement
track: interactive responsiveness under concurrent HTTP requests, background
filesystem traversal, and **1..4 interactive users**, reporting
**p50/p95/p99 tail latency plus throughput** and gating regressions with the
three-value (objective / qualified baseline / enforced bound) format aligned
with A2-2179 `a2-perf-contracts-v1` and `scripts/os-dogfood-score.py`
conventions (tolerance <=25%, latency ceiling rounded up to 0.01 s,
throughput floor rounded down to 0.01). A2-2203 adds a canonical
`a2-perf-contracts-v1` latency projection covering all 36 p50/p95/p99 cells
across interactive, HTTP and FS workloads x 1..4 users, validated through the
existing `scripts/os-dogfood-score.py` contract validator and ceiling
algorithm without modifying the A2-2195 ratchet or A2-2193 files. A2-2208
adds optional interactive command-form probes and per-form explicit p95
ceilings in a separate forms scenario.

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
or hardware are opened by `tools/a2tail.py`: both the model and the sample
scorer are pure offline functions. The separate live/mock host harness is
described in section 7.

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

The shipped scenario has **29 legacy contracts** (A2-2239 adds per-user
HTTP req/s and FS entries/s floors for users 1..3; the original A2-2185
rows are unchanged): interactive p50/p95/p99 for each user count 1..4,
HTTP p95 for each user count, FS p95 at 4 users, interactive throughput at
1..4 users, HTTP req/s at 1..4 users, and FS entries/s at 1..4 users. Every
legacy contract is `qualified: true` (original A2-2185 rows use
`qualified_by: A2-2185`; the six A2-2239 throughput extensions use
`qualified_by: A2-2185/A2-2239`) and has a source note.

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
  verdict precedence exactly like legacy rows. When no canonical table is
  attached (for example the forms scenario below), `canonical_contracts`
  rows are empty and canonical counts are 0.

The default canonical table is bound to its `scenario`
(`workstation-concurrency-tail-v1`) and is attached automatically only when
the scenario name matches; the A2-2208 forms scenario uses its own embedded
contracts and skips the default canonical projection. `--canonical-contracts
FILE` overrides the table path and must match the scenario name (mismatch is
a validation error). For the default scenario, `--validate` reports both
`contracts: 29` and `canonical_contracts: 36` with
`canonical_schema: a2-perf-contracts-v1`.

Per-run and overall verdict precedence is `FAIL` > `SKIP` > `PASS`.
Overall result JSON includes `verdict`, `passed` (true only for PASS),
`counts`, legacy contract rows, canonical contract rows, and per-run metrics.

## 4. Interactive command-form ceilings (A2-2208)

The original A2-2185 scenario deliberately models generic interactive probes;
the A2-2208 forms scenario retains the 23 generic contracts from that
baseline (before A2-2239's six throughput floors) plus its own 8 form
ceilings. A2-2208 adds an optional top-level `interactive_forms` matrix to
the same harness without changing the default scenario at that step:

- Each form declares `name` (the exact shell command), `flags` (the option
  tokens it exercises, each of which must be a token of `name`), and
  `base_service_s` / `jitter_s` for the 60 Hz service model. Validation is
  fail-closed: at least two forms, at least two distinct flags across the
  matrix, unique names, no unknown keys, and every declared form must have an
  explicit `p95_s` contract at `users=4` (`form: "<command>"`).
- Interactive probes rotate deterministically through the forms using
  `(user + seq - 1) % len(forms)` while HTTP/FS load and 1..4 users run as
  before. The same scheduler, nearest-rank percentiles and throughput window
  apply to every form. Results add `form_metrics` (per-form count, p50/p95/
  p99/max/mean, throughput, incomplete) and `interactive_samples_by_form`;
  generic interactive metrics still aggregate all probes.
- Measured samples in a forms scenario must carry `"form"` on every
  interactive record (non-interactive records must not). A missing form in a
  run yields row/run/overall `SKIP` (exit 3, `passed=false`), never PASS; an
  `ok:false` sample is still `FAIL` first under `FAIL > SKIP > PASS`.
- `tests/perf/workstation-tail-forms.json` is the shipped forms scenario:
  name `workstation-concurrency-tail-forms-v1`, seed 2208, eight forms
  exercising `ls -a/-l/-al/-d/-C/-R`, `du -s`, and `wc -l` (three binaries,
  multiple flags), with 23 recalibrated generic contracts plus 8 explicit
  per-form p95 ceilings (31 total). Form names for `ls -a /`, `ls -l /`, and
  `ls -al /` reference the matching canonical `scripts/perf-contracts.json`
  `dogfood:*` commands (`du -s /bin` is the `-s` summary variant of canonical
  `dogfood:du /bin`); these model ceilings are deterministic-model evidence,
  not MAME measurements. Shipped form ceilings:

| Form | Flags | objective / baseline / ceiling (s) |
|---|---|---|
| `ls -a /` | `-a` | 0.36 / 0.45 / 0.50 |
| `ls -l /` | `-l` | 0.36 / 0.45 / 0.50 |
| `ls -al /` | `-al` | 0.33 / 0.42 / 0.47 |
| `ls -d /` | `-d` | 0.32 / 0.40 / 0.44 |
| `ls -C /` | `-C` | 0.32 / 0.40 / 0.44 |
| `ls -R /etc` | `-R` | 0.33 / 0.42 / 0.47 |
| `du -s /bin` | `-s` | 0.37 / 0.47 / 0.52 |
| `wc -l /etc/motd` | `-l` | 0.36 / 0.45 / 0.50 |

`--validate` on the forms scenario reports `forms: 8, form_contracts: 8,
contracts: 31`; `--self-test` adds two form checks (good form metrics on all
runs, slow-form explicit-ceiling FAIL) for 24 checks. Because the forms
scenario name differs from the default canonical table's scenario binding,
it does not attach the A2-2203 table by default; its 31 legacy/form contracts
are evaluated alone. Passing `--canonical-contracts` explicitly with a table
whose `scenario` does not match `workstation-concurrency-tail-forms-v1` fails
closed (exit 2). The MAME/ROCK spec's interactive command and sampling
metadata name the same forms so a future capture can attach `"form"` to each
probe.

## 5. MAME/ROCK-capable scenario spec and sample ingestion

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

## 6. CLI, self-tests, and wiring

```sh
python3 -I -B tools/a2tail.py --validate
python3 -I -B tools/a2tail.py --sim                 # default CI mode (29 contracts)
python3 -I -B tools/a2tail.py --sim --seed 2185
python3 -I -B tools/a2tail.py --scenario tests/perf/workstation-tail-forms.json --sim
python3 -I -B tools/a2tail.py --scenario tests/perf/workstation-tail-forms.json --validate
python3 -I -B tools/a2tail.py --samples FILE        # measured MAME/ROCK JSON
python3 -I -B tools/a2tail.py --self-test
python3 -I -B tools/a2tail.py --validate --canonical-contracts FILE
python3 -I -B tools/test-a2tail.py
python3 -I -B scripts/test-a2tail-canonical-host.py
```

Exit codes: `0` PASS, `1` FAIL, `2` validation/usage error, `3` SKIP.
`--sim` emits sorted deterministic JSON and never touches sockets,
subprocesses, hardware, or the guest tree. `--self-test` runs 27 checks on
the default scenario (22 base + 5 canonical checks) and 24 on the forms
scenario (22 base + 2 form checks; the forms scenario does not attach the
default canonical table): known-good deterministic pass/invariants,
canonical 36/36 pass and canonical FAIL/SKIP behavior on the default
scenario, known-bad overload FAIL, SKIP-never-PASS, form metrics, and
slow-form explicit-ceiling FAIL. `tools/test-a2tail.py` adds 36 test methods
covering scenario/contract mutation rejection, three-value derivation,
boundary pass/fail, XFAIL bounds, model determinism/invariants, the full
1..4-user concurrent-workload p50/p95/p99 + throughput threshold matrix and
exact ceiling/floor boundary pass/fail for every legacy contract, known-bad
overload/latency mutation, canonical schema/36-cell coverage, a canonical-only
HTTP p50 regression the legacy 29 contracts miss, sample scoring
PASS/FAIL/SKIP/error, failed samples, missing runs/workloads/users, form
validation/rotation/ceilings, form-tagged samples and missing-form SKIP,
canonical dogfood command-flag conventions, and AST import/hygiene checks
(stdlib-only, no network/subprocess imports).
`scripts/test-a2tail-canonical-host.py` adds **81 checks** covering canonical
schema reuse through the real os-dogfood scorer, all 36 cells/ceilings,
fail-closed mutation rejection, known-good/known-bad model and sample
fixtures, canonical SKIP semantics, deterministic CLI modes and import
hygiene.

`scripts/test-host-scripts.sh` adds stages running
`python3 -I -B "$REPO_ROOT/tools/test-a2tail.py"` and
`python3 -I -B "$REPO_ROOT/scripts/test-a2tail-canonical-host.py"`;
A2-2239 wires the same two suites into
`scripts/test-trunk-ci.sh --host-only` (both were previously reachable only
through the full-mode `test-host-scripts.sh` stage). No `SKIP` outcome from
a required check is counted as `PASS`.

## 7. Live host harness, deterministic mock, and bounded warmup/soak (A2-2267 / A2-2314 / A2-2361 / A2-2366 / A2-2390)

`tools/a2tail-live.py` complements the offline 60 Hz model with a real
wall-clock host workload, a deterministic self-test mode, and bounded
warmup/soak drift measurement using the same nearest-rank percentile method
and per-workload report shape:

```sh
python3 -I -B tools/a2tail-live.py --users 2 --ops-per-user 5 --json
python3 -I -B tools/a2tail-live.py --mock --json
python3 -I -B tools/a2tail-live.py --mock --users 1 --ops-per-user 3 \
    --p99-ceiling-s 0 --json
python3 -I -B tools/a2tail-live.py --mock --all-users --ops-per-user 3 --json
python3 -I -B tools/a2tail-live.py --mock --users 2 --ops-per-user 2 \
    --fs-ops-total 5 --json
python3 -I -B tools/a2tail-live.py --mock --ops-per-user 2 \
    --warmup-windows 1 --soak-windows 2 --json
python3 -I -B tools/a2tail-live.py --mock --ops-per-user 2 \
    --warmup-windows 1 --soak-windows 2 --drift-max-ratio 10 \
    --drift-max-delta-s 0.5 --json
python3 -I -B tools/test-a2tail-live.py        # 32 live/mock/soak tests
python3 -I -B scripts/test-tail-latency.py    # 18 mock/schema/soak/error tests
python3 -I -B scripts/test-tail-latency-matrix.py  # 13 matrix/hygiene tests
python3 -I -B scripts/test-workstation-tail-concurrency-host.py  # A2-2470 regressions
```

- **Live mode** (default) runs 1..4 interactive-user threads issuing loopback
  HTTP GETs to a private `ThreadingHTTPServer` on `127.0.0.1` (ephemeral
  port) while a background thread traverses a temporary multi-level fixture
  tree (~80 files by default, A2-2361); `/interactive` serves a tiny probe
  and `/http` a 4,608-byte bulk response. It reports wall-clock
  `interactive`/`http`/`fs` p50/p95/p99/max/mean and throughput plus observed
  peak inflight concurrency. Live timing values naturally vary; JSON
  keys/ordering and schema are stable, with a fail-closed 1.0 s default p99
  ceiling (A2-2366).
- **Mock mode** (`--mock`) is a pure deterministic self-test fixture: no
  sockets, threads, wall clock, or temporary files. It emits byte-identical
  `--json` output for the same arguments, covers 1..4 users and all three
  workloads, and fails closed on an impossible `--p99-ceiling-s` (for
  example `0`) or invalid arguments.
- **JSON schema** `a2-tail-live-result-v1`: sorted `json.dumps` output with
  `schema`, `mode` (`live`/`mock`), `users`, `ops_per_user`, `fs_ops_total`,
  `wall_s`, `p99_ceiling_s`, `peak_inflight`, `concurrency_observed`,
  `expected_counts`, `errors`, `workloads` (each with `count`, `p50_s`,
  `p95_s`, `p99_s`, `max_s`, `mean_s`, `throughput_ops_s`), `total_samples`,
  `total_throughput_ops_s`, `pass`, and `failures`. Exit codes are `0` PASS,
  `1` FAIL (ceiling/error/count/concurrency failures), and `2` clean
  validation/usage error (`a2tail-live: ...` stderr, no traceback).
- **Bounds**: `users` 1..4, `ops_per_user` 1..1000, `fs_ops_total` 1..10000,
  `p99_ceiling_s` finite 0..3600; validation runs before server/temp/thread
  creation. Live workers are daemon threads with bounded join timeouts and
  per-operation exceptions recorded in `errors`/`failures` rather than
  crashing the report.
- **Tests and wiring**: `tools/test-a2tail-live.py` (A2-2267/A2-2361/
  A2-2366/A2-2390, 32 tests covering live 1..4-user/HTTP/FS aggregation,
  fixture/handler realism, default ceiling, drift pure helper, and bounded
  warmup/soak/mock CLI), `scripts/test-tail-latency.py` (A2-2314/A2-2390,
  18 tests covering percentile math, workload aggregation, schema,
  byte-identical mock JSON, no-I/O mock/soak purity, live aggregation, and
  bounded errors), and `scripts/test-tail-latency-matrix.py` (A2-2340, 13
  deterministic tests covering matrix schema/validation/failure propagation,
  exact summary projection, CLI `--all-users`/`--fs-ops-total`, byte-identical
  mock JSON, no-I/O purity, live dispatch forwarding and doc/wiring hygiene)
  all run in `scripts/test-host-scripts.sh` and
  `scripts/test-trunk-ci.sh --host-only`. The live suite uses loopback
  `127.0.0.1` only; no guest/MAME/Docker/serial.
- **A2-2340 matrix and FS bound**: `--fs-ops-total N` exposes the existing
  bounded FS traversal quota on the CLI (1..10000; default `users * ops`);
  `--all-users` runs users 1,2,3,4 in order and emits schema
  `a2-tail-live-matrix-v1` with `users`, `ops_per_user`, `p99_ceiling_s`,
  per-user full `runs`, consolidated `summary` rows
  (`users`/`pass`/`workloads` with `p50_s`/`p95_s`/`p99_s`/`throughput_ops_s`),
  `total_samples`, overall `pass` and prefixed `failures`. `--all-users`
  cannot be combined with `--users`; any failing row makes the matrix fail
  (exit 1), and malformed/bounded arguments remain clean exit 2. Single-run
  `a2-tail-live-result-v1` keys and behavior are preserved.
- **A2-2390 bounded warmup/soak**: supplying any of `--warmup-windows`,
  `--soak-windows`, `--drift-max-ratio` or `--drift-max-delta-s` selects
  schema `a2-tail-live-soak-v1` (default single-run output is unchanged).
  Bounds: warmup 0..5, measured soak windows 1..10, and warmup+soak <= 10;
  drift ratio finite 0..1000 (default 10.0) and delta finite 0..3600 s
  (default 0.5 s). Warmup windows are executed and discarded (their sample
  count is recorded in `warmup_samples_discarded` but excluded from
  `total_samples`), each measured window emits the full unchanged
  `a2-tail-live-result-v1` report in `runs`, and `drift` compares the first
  vs last measured window's p99 using `assess_drift`. Any failing window or
  drift failure fails the soak report with prefixed `window=`/`drift`
  failures; `--all-users` cannot be combined with soak options; malformed
  options exit 2 cleanly before any server/temp/thread work. In `--mock`
  mode soak JSON is byte-identical and performs no I/O, threads, or clock
  reads.

## 8. Profile ceiling/floor and raw-sample scoring (A2-2413 / A2-2443)

`tests/perf/workstation-tail-live-profiles.json` (`a2-tail-live-profiles-v1`)
defines closed per-user profiles for users **1..4** and workloads
**interactive / http / fs**: each workload carries `p50_ceiling_s`,
`p95_ceiling_s`, `p99_ceiling_s` (ordered `p50 <= p95 <= p99`) and a
`throughput_floor_ops_s`. Thresholds are derived from the deterministic
`--mock --all-users --ops-per-user 20` fixture (wall_s=1.0): latency ceilings
are 2x the mock baseline rounded up to 0.01 s and throughput floors are 25%
of the mock baseline; they are host-only structural guards, not guest/MAME
qualification targets.

`tools/a2tail-live.py` adds pure scoring APIs and a bounded CLI mode:

```sh
python3 -I -B tools/a2tail-live.py --mock --all-users --ops-per-user 20 --json > matrix.json
python3 -I -B tools/a2tail-live.py --score-matrix matrix.json \
    --profiles tests/perf/workstation-tail-live-profiles.json --json
python3 -I -B tools/a2tail-live.py --score-samples samples.json \
    --profiles tests/perf/workstation-tail-live-profiles.json --json
python3 -I -B tools/test-a2tail-live.py
python3 -I -B scripts/test-workstation-tail-latency-host.py
```

- `validate_profiles(doc)` / `load_profiles(path)`: strict UTF-8 JSON with
  duplicate-key and non-finite-constant rejection, 64 KiB bound, exact top /
  profile / workload / limit keys, users must be `[1,2,3,4]` in order, finite
  positive bounds, and ordered latency ceilings. `load_matrix_file(path)`
  bounds matrix JSON to 4 MiB; `score_matrix(matrix, profiles)` deeply
  validates the matrix schema, 4 runs, 4 summary rows, workload stats,
  percentile ordering, count/total consistency and summary-vs-run equality
  before comparing every p50/p95/p99 and throughput cell (48 checks).
- `score_profile_samples(users, samples, wall_s, profiles)`: validates raw
  per-workload latency lists (exact workload set, non-empty finite non-negative
  samples, bounded total <=100000, finite non-negative walls), computes the
  same deterministic nearest-rank p50/p95/p99 + throughput summary and applies
  the user profile limits (12 checks). Missing, malformed, inconsistent or
  regressed samples fail closed; a matrix with `pass=false` can never score
  `pass=true` and its failures are prefixed `matrix:`.
- `--score-matrix FILE --profiles FILE [--json]` scores a saved matrix report
  and returns exit `0` PASS, `1` profile regression/matrix failure, or `2`
  clean validation/usage error (`a2tail-live: ...` on stderr, no traceback);
  measurement options cannot be combined with scoring. `--score-matrix` and
  `--profiles` require each other, and scoring performs no sockets, threads,
  clock reads or temporary-file I/O.
- **A2-2443 raw sample documents:** `validate_sample_document(doc)` accepts
  only the closed `a2-tail-live-samples-v1` object with exact keys
  `schema`, `users` (1..4), `wall_s` (finite >= 0), and `workloads` holding
  exactly `interactive`/`http`/`fs` non-empty finite non-negative sample
  arrays (total <=100000, booleans rejected); `load_samples_file(path)`
  reads strict UTF-8 JSON up to 4 MiB with duplicate-key and
  non-finite-constant rejection; `score_sample_document(doc, profiles)`
  validates and delegates to `score_profile_samples` for deterministic
  nearest-rank p50/p95/p99 + throughput scoring. `--score-samples FILE
  --profiles FILE [--json]` exposes this offline path (profile scoring
  result schema `a2-tail-live-sample-score-v1`, same exit `0`/`1`/`2`
  contract, mutually exclusive with `--score-matrix` and measurement
  options, no sockets/threads/clock reads/temporary-file I/O during
  scoring).
- `scripts/test-workstation-tail-latency-host.py` is the dedicated HOST unit
  suite (deterministic percentile/sample math, profile validation mutations,
  matrix consistency/malformed/regression cases, boundary pass/fail, CLI
  exit codes, purity and source/doc/wiring hygiene) and is wired into both
  `scripts/test-trunk-ci.sh --host-only` and `scripts/test-host-scripts.sh`.

## 9. A2-2470 host concurrency and tail-accounting hardening

A2-2470 adds deterministic host regression coverage and fixes fail-closed
edge bugs in `tools/a2tail-live.py` and the `latency_verdict` host predicate
in `scripts/os-dogfood-score.py` (0 guest bytes, off `main`):

- `_finite_number` provides overflow-safe finite validation for JSON and
  API inputs, rejecting huge integers without `math.isfinite(int)`
  `OverflowError` and keeping scoring CLI failures on clean exit 2.
- `percentile`/`summarize` reject negative, boolean, non-finite and
  huge-int samples; tiny positive `wall_s` cannot yield infinite
  throughput, and huge finite sample values use a scaled mean fallback.
  `build_report` rejects unknown workload keys and passed reports with
  peak inflight 0 while preserving failed-report sample accounting.
- Closed window validation (`_validate_result_report`) enforces the
  `expected_counts` formula, exact schema/stats keys,
  `concurrency_observed` consistency, pass/error/failure invariants,
  total-sample consistency, positive passed throughput and exact passed
  workload counts for soak windows and matrix runs; `score_matrix` also
  rechecks expected counts, concurrency, peak and passed throughput.
- Raw sample scoring rounds `wall_s` before computing throughput so tiny
  wall times fail floors with finite JSON; bounded JSON loading translates
  deep JSON nesting `RecursionError` into a clean validation error; scoring
  mode rejects explicit default measurement options (`--ops-per-user 20`,
  `--p99-ceiling-s 1.0`).
- `os-dogfood-score.py:latency_verdict` rejects huge integer/non-finite
  real values and overflowing contract bounds as `FAIL` instead of raising.
- New deterministic suite `scripts/test-workstation-tail-concurrency-host.py`
  covers percentile bounds/overflow, summary/report invariants, 1..4-user
  interactive/HTTP/FS matrix construction and forged-run rejection, profile
  ceiling boundaries, soak/drift validation, overflow-safe latency verdicts,
  clean scoring CLI huge-int/deep-JSON/tiny-wall failures and wiring/doc
  hygiene; it is wired into `scripts/test-host-scripts.sh` and
  `scripts/test-trunk-ci.sh --host-only`.

## 10. A2-2977 0/1/2/4-user concurrency & tail-latency harness

`scripts/bench-workstation-concurrency.py` is a HOST-only orchestration and
parser tool (0 guest/kernel/ABI bytes, 0 MAME/Docker/serial devices) with
three modes:

- `--mock` (default): deterministic offline matrix for users `0,1,2,4` x
  cache states `cold,warm`, emitting byte-identical JSON through the same
  parser/scorer as real traces. No clock, socket, thread, subprocess, or
  filesystem I/O occurs in mock mode.
- `--trace FILE`: validates and scores a closed
  `a2-workstation-concurrency-trace-v1` document (one run per selected
  cache-state/user pair). Prompt-to-prompt samples are derived only from
  external host monotonic nanosecond timestamps (`host_monotonic_ns`);
  guest cycle fields or non-monotonic/duplicate prompt timestamps are
  rejected fail-closed. CPU data is one of `iotop` (raw `iotop -b` rows),
  `snapshots` (cumulative SYS_KSTAT samples), or `host_process_cpu`.
  Evidence is labelled honestly: `EMU_TRACE` is emitted only when the
  closed top-level `provenance` object validates schema
  `a2-trace-provenance-v1` with non-empty `emulator`, 64-lowercase-hex
  `card_image_sha256`, and 40-lowercase-hex `candidate_sha`; an
  unprovenanced synthetic trace is `TRACE_UNATTESTED`, and a
  `mock-deterministic` target is `MOCK` (and cannot claim emulator
  provenance); malformed/extra provenance fails closed with exit 2.
  The validated provenance object is emitted verbatim as the report's
  top-level `provenance` field (null for `MOCK`/`TRACE_UNATTESTED`/
  `HOST_LIVE` reports) and shown in the human summary, so an `EMU_TRACE`
  report is tied to the exact emulator, card image and candidate its
  producer declared. Those fields are self-declared by the trace
  producer: validation is shape/format only and is not checked against
  a card file or git.
- `--live`: bounded real HOST driver for the selected users, **warm
  cache state only**: requesting `cold` fails closed (exit 2). A live
  "cold" run cannot be made honest by labelling: the FS fixture is
  written immediately before it is traversed, so its files are already
  in the host page cache, and the typing/HTTP workloads have no
  cold/warm distinction at all. No eviction is attempted (an
  `fsync` + `posix_fadvise(DONTNEED)` eviction would cover only
  regular-file page cache on non-tmpfs filesystems, not tmpfs pages
  or dentry/inode caches). Use `--mock`/`--trace` for producer-labelled
  cold/warm separation. The driver runs:
  loopback telnet TCP + PTY serial/local-VC prompt sessions, loopback HTTP
  GETs, and a repo-local FS fixture under
  `build/bench-workstation-concurrency/` (never `/tmp`), cleaned on exit.
  Host prompt-to-prompt latencies use `time.monotonic_ns()` externally.
  After the load window, both idle channels get a bounded round-trip
  liveness probe; timeout, EOF, OSError, killed/dropped sessions, and any
  unsolicited bytes count failures and fail the run. Session bytes are
  counted on the client side only (`send_line` TX + `read_until_prompt`
  RX); server echo writes and `_write_raw` are never counted again, so
  typing bytes/s and bytes_jain_index have no double counting.

Report schema `a2-workstation-concurrency-bench-v1` records top-level
`provenance` (validated `a2-trace-provenance-v1` object for `EMU_TRACE`
reports, null otherwise) and `evidence_class` (`MOCK` for mock/built-in mock trace, `TRACE_UNATTESTED`
for unprovenanced `--trace`, `EMU_TRACE` only for provenance-validated
`--trace`, `HOST_LIVE` for `--live`), and per `(cache_state, users)` run,
topology (one idle telnet channel, one idle serial channel, active typing
transports) and five workloads: `idle_telnet`, `idle_serial`, `typing`,
`http`, `fs`. Every workload reports window/bytes/bytes_s/failures/pass;
HTTP/FS add nearest-rank p50/p95/p99/max/mean seconds, ops/s and (FS)
entries/s; typing reports per-user p50/p95/p99/max/mean, bytes/s, failures
and a `fairness` object (`max_min_p50_ratio`, `max_min_p99_ratio`, Jain
latency/sample indices, failure users, and a `fair` verdict with
`limit_ratio` 4.0). Users=0 has no typing sessions
(`fairness.applicable=false`) but still measures idle telnet/serial, HTTP
and FS.

CPU counters are kept strictly distinct in every run:
`cpu.boot_inclusive` (`scope="boot_inclusive"`,
`included_in_interval_metrics=false`) carries the first `iotop -b` row or
first cumulative snapshot; `cpu.interval` (`scope="interval"`,
`excludes_boot_inclusive=true`) carries only row 1+ weighted values or
snapshot last-minus-first deltas (plus host process CPU interval deltas in
`--live`). Cold and warm runs are never pooled: each run is tagged with its
`cache_state`, top-level `cache_state_separation` records
`separated=true, pooled=false`, and `by_cache_state` keeps separate
per-state summaries. CLI exits `0` PASS, `1` valid measurement with
failures/fairness regressions, `2` usage/malformed/incomplete trace error.

`scripts/host-tests.d/test-workstation-concurrency-bench-host.py` is a
standalone host-only drop-in (`# a2-host-only: yes`) auto-discovered by
`scripts/run-host-dropins.sh`; it does not edit `scripts/test-host-scripts.sh`
or `scripts/test-trunk-ci.sh`. It covers nearest-rank percentiles, strict
JSON/duplicate/NaN/depth/size rejection, the full mock matrix, exact
external host prompt timing, evidence-class/provenance validation for
`EMU_TRACE` vs `TRACE_UNATTESTED`/`MOCK`, `iotop` boot-row vs interval-row
parsing, snapshot delta separation, failure/fairness/CLI fail-closed edges,
cold/warm matrix validation, client-side-only session byte accounting,
bounded idle-channel liveness probes with dead/unsolicited negative
controls, a bounded live 0/1/4-user warm smoke plus fail-closed
rejection of `--live` cold (repo-local scratch
cleanup, zero `/tmp` scratch), exact `EMU_TRACE` provenance values in
the JSON report and human summary, and docs/hygiene/AST checks.

## Proven / Tested / Trusted / Out of Scope

- **Proven (HOST):** deterministic 60 Hz tick model and scenario/contract
  definitions produce repeatable per-user p50/p95/p99 latencies and
  throughput for interactive + HTTP + background FS workloads; 29 default
  legacy three-value contracts (including per-user HTTP req/s and FS
  entries/s floors for 1..4 users) plus the 8 per-form p95 ceilings in the
  forms scenario (23 generic + 8 form contracts) enforce
  objective/baseline/ceiling (latency) and objective/baseline/floor
  (throughput) with tolerance <=25%; the A2-2203 canonical
  `a2-perf-contracts-v1` table adds all 36 p50/p95/p99 x workload x user
  cells with scorer-derived integer cycle ceilings on the default scenario;
  fail-closed validation, canonical scorer reuse, scenario-bound canonical
  attachment, and `SKIP` never counted as `PASS`; known-good and known-bad
  model/sample self-tests (default and forms) are wired into host-scripts,
  and both default host suites are gated in `scripts/test-trunk-ci.sh
  --host-only`. A2-2267/A2-2314 add the live loopback HTTP + background FS +
  1..4-user host harness (`tools/a2tail-live.py`) with stable schema
  `a2-tail-live-result-v1`, byte-identical deterministic `--mock --json`
  self-test output, bounded argument validation and error aggregation; both
  the live suite and the 18-test mock/schema/soak/bounded-error suite are
  wired into `scripts/test-trunk-ci.sh --host-only` and
  `scripts/test-host-scripts.sh`. A2-2340 adds CLI `--fs-ops-total`
  propagation and the bounded `--all-users` matrix report
  (`a2-tail-live-matrix-v1`, users 1..4, consolidated p50/p95/p99 +
  throughput summary, fail-closed validation and failure propagation), plus
  deterministic matrix suite `scripts/test-tail-latency-matrix.py` wired
  into the same two gate scripts. A2-2361 hardens the live fixture/HTTP
  differentiation and completes the 48-contract shipped scenario; A2-2366
  tightens the default p99 ceiling to 1.0 s; A2-2390 exposes bounded
  warmup/soak windows with `a2-tail-live-soak-v1`, `assess_drift`
  first-vs-last p99 comparison, exact warmup discard accounting, and
  fail-closed validation/drift/window failure propagation. A2-2413 adds
  closed profile ceiling/floor scoring over the 1..4-user matrix and raw
  samples, deterministic nearest-rank p50/p95/p99 + throughput checks,
  fail-closed missing/malformed/regressed handling, bounded `--score-matrix`
  CLI mode, and the wired `scripts/test-workstation-tail-latency-host.py`
  suite; A2-2443 adds the closed `a2-tail-live-samples-v1` raw workload
  samples document loader/validator and deterministic `--score-samples`
  scoring CLI in the same host-only-wired suite; A2-2470 adds host-side
  overflow-safe finite validation, unknown-workload/negative-sample
  rejection, peak-0 rejection, expected_counts/concurrency/pass invariants
  for matrix and soak windows, explicit-default scoring option rejection,
  deep-JSON clean failure handling, and latency-verdict huge-value FAIL
  handling without changing guest or contract semantics. A2-2977 adds a
  separate HOST-only 0/1/2/4-user x cold/warm orchestration/parser harness
  (`scripts/bench-workstation-concurrency.py`,
  `a2-workstation-concurrency-bench-v1`): idle telnet/serial, concurrent
  typing with external host monotonic prompt-to-prompt p50/p95/p99 per
  user, HTTP, FS traversal, bytes/s, failure counts, fairness, explicit
  cold/warm separation, and strictly separated boot-inclusive vs interval
  CPU counters; deterministic `--mock`, closed `--trace` parser with
  validated provenance-gated `EMU_TRACE` (else `TRACE_UNATTESTED`/`MOCK`),
  and bounded `--live` loopback TCP/PTY/HTTP/repo-FS host driver with
  post-load idle-channel liveness probes and client-side-only byte
  accounting; host-only drop-in suite under `scripts/host-tests.d/`
  auto-discovered via `scripts/run-host-dropins.sh`.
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
  missing run, skipped run, skipped workload, missing interactive user,
  missing form) never PASS and canonical SKIP rows never PASS, form-flag/
  name/contract validation, form-tagged sample scoring, slow-form ceiling
  failures, full 1..4-user threshold matrix and exact floor/ceiling boundary
  pass/fail for every legacy contract, CLI exit codes 0/1/2/3, `--self-test`
  27/27 default and 24/24 forms checks, AST stdlib-only import/no-network
  proof, twice deterministic suites (36 tool tests + 81 canonical host
  checks), host-scripts and trunk host-only wiring, tmp-guards, diff-check;
  live/mock harness tests cover exact nearest-rank values, all 1..4-user
  workload aggregation/throughput math, byte-identical `--mock --json` and
  no-I/O mock purity, schema key/type checks, live loopback aggregation,
  clean exit-2 bounded errors (including NaN/inf/out-of-range), validation
  before server/temp creation, and injected live op-error reporting;
  A2-2340 matrix tests cover all four user counts, exact summary projection,
  custom FS quotas, byte-identical mock CLI JSON, fail propagation, invalid
  matrix structure rejection, no-I/O mock purity, live dispatch arguments
  and bounded CLI errors. A2-2390 warmup/soak tests cover deterministic
  mock soak byte-identity, exact per-window projection, discarded warmup
  sample accounting, bounded live two-window soak, drift failure and
  generous-bound pass, window-failure propagation, no-I/O soak purity,
  validation-before-I/O, and clean CLI exit-2 bounded errors. A2-2413 tests
  profile schema/key/bounds mutations, JSON duplicate/non-finite/oversized
  rejection, all 1..4-user x interactive/http/fs ceiling/floor boundary
  checks, p50/p95/p99/throughput regressions, matrix pass-failure
  propagation, missing/inconsistent/malformed report rejection, raw-sample
  percentile and regression cases, CLI exit 0/1/2 behavior, no-I/O purity,
  and doc/wiring hygiene; A2-2443 adds closed raw-sample document
  validation/loading mutations, exact metric equality with the raw API,
  regression/fail-closed cases, and deterministic `--score-samples` CLI
  exit 0/1/2 coverage in the same host-only-wired suite; A2-2470 adds
  deterministic coverage of huge-int JSON/API rejection, negative/unknown
  samples, percentile/summary overflow, forged matrix/soak expected
  counts/concurrency/total/pass windows, ceiling boundaries, drift ratio
  overflow, clean CLI deep-nesting/tiny-wall/huge-finite-sample handling,
  os-dogfood latency-verdict overflow FAIL, and wiring/doc/AST hygiene.
  A2-2977 tests cover exact mock matrix/cold-warm separation, external host
  prompt-to-prompt derivation and rejection of guest/malformed clocks,
  provenance-gated evidence classes (attested `EMU_TRACE`, synthetic
  `TRACE_UNATTESTED`, mock `MOCK`, malformed provenance exit 2),
  `iotop` boot-row vs interval-row and cumulative snapshot boot-vs-interval
  CPU separation, failure/fairness/bytes-s accounting, exact client-side
  session byte totals, bounded idle-channel probes (positive, unsolicited
  bytes, killed telnet/PTY negative controls failing the run), JSON/CLI
  fail-closed edges, bounded live 0/1/4-user warm-only loopback/PTY/HTTP/FS
  runs, plus fail-closed rejection of --live cold, with repo-local
  scratch cleanup, and drop-in/doc/AST hygiene.
- **Trusted:** the 60 Hz model is an intentional abstraction of Wozix
  scheduling and HTTP/FS service, not a cycle-exact guest simulator; the
  shipped baseline metrics are model outputs, not MAME/EMU/PHYSICAL
  measurements. A future MAME/ROCK adapter must emit `a2-tail-samples-v1`
  with the specified markers and emulated-seconds timebase to turn the
  scenario into real evidence. The canonical table uses the existing
  os-dogfood scorer validator/ceiling authority; it does not change
  `scripts/perf-contracts.json`, A2-2195 ratchet helpers, or A2-2193 files.
  Live host timing is representative only of host loopback/FS scheduler
  behavior with a fail-closed 1.0 s default p99 ceiling (A2-2366); warmup/soak
  windows remain bounded host measurements, not guest timing, and `--mock`
  values are synthetic deterministic fixtures, not measurements. A2-2413
  profile thresholds are host-only structural guards derived from the
  deterministic mock fixture, not guest/MAME timing. A2-2977 `--mock` is a
  synthetic deterministic fixture; `--trace` only proves its closed input
  schema/parser/scoring and fail-closed rules, and no external EMU trace was
  captured by the HOST task; `EMU_TRACE` is emitted only when the unattested
  document supplies the full closed provenance schema (`emulator`,
  `card_image_sha256`, `candidate_sha`), while unprovenanced input stays
  `TRACE_UNATTESTED`/`MOCK`; `--live` measures host loopback TCP/PTY/HTTP/FS
  and host process CPU, not Apple II guest timing or guest CPU. Prompt
  locations are external host monotonic prompt boundaries, not guest cycle
  counts; a real EMU/MAME adapter must supply `host_monotonic_ns`, real
  `iotop`/KSTAT snapshots, and matching provenance. The harness does not
  modify A2-2179/A2-2195/A2-2193 contracts or ratchets.
- **Out of Scope:** booting MAME or ROCK in this HOST task; physical
  hardware/serial/network measurements; guest/kernel/ABI changes or
  builds; changing A2-2179's `scripts/os-dogfood-score.py` or
  `scripts/perf-contracts.json`; changing A2-2195 ratchet or A2-2193
  artifacts; A2-2470 changes no contract thresholds or guest behavior and
  only hardens finite/overflow handling in the host `latency_verdict`
  predicate; capturing the MAME/ROCK command-form samples that would replace
  the deterministic form baselines; tuning the model parameters against real
  MAME traces; source-level profiling; merging/folding/pushing (branch staged
  for non-author verify+fold).
