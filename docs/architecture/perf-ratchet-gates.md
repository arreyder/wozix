# Performance ratchet gates (A2-2195)

Status: host-side policy + tooling. Companion to
`docs/architecture/maux-optimization-playbook.md` and the A2-2179 contract
layer in `scripts/os-dogfood-score.py` / `scripts/perf-contracts.json`.

## Scope and authority

Performance guardrails use one shared machine-readable contract table,
`scripts/perf-contracts.json` (`a2-perf-contracts-v1`), consumed by both:

- the HOST dogfood scorer / CLI (`scripts/os-dogfood-score.py`), and
- the ROCK guest perf tests (`tests/ephyra/src/perf.rs`, `perf_slice.rs`).

Every contract carries **three ordered values** plus provenance:

- `objective`: aspirational target; a miss is reported but not a failure
  while the measurement is within the enforced ceiling;
- `baseline`: independently qualified current measurement; XFAIL rows are
  permitted only up to this value, never beyond it;
- `ceiling`: derived from `baseline * (1 + tolerance_pct / 100)` with
  `0 < tolerance_pct <= max_tolerance_pct <= 25` (rounded up for seconds,
  integral cycles for ROCK).

`ratchet` moves `baseline` and the derived `ceiling` **down only**; the
`objective` is never changed automatically.

## Audit hardening delivered by A2-2195

The follow-up audit closed these gaps in the existing A2-2179 ratchet layer:

1. **Kind/unit/name prefix closure**: Python `validate_contract_doc` and
   Rust `parse_perf_contracts()` both accept only
   `dogfood-latency -> unit s, prefix dogfood:` and
   `rock-perf-guardrail -> unit cycles, prefix rock:`. Unknown kinds, a
   mismatched unit (for example dogfood cycles) or a wrong prefix are
   rejected before any scoring/ratchet decision.
2. **Strict JSON numbers**: `_decimal` rejects booleans, strings and
   non-finite values; Rust serde rejects non-numeric JSON by construction.
3. **XFAIL hygiene**: `xfail_issue` is accepted only for
   `dogfood-latency` contracts, and `recorded_real_s`/`recorded_emu_s` must
   be present, finite and strictly positive whenever it is set; extra
   recorded fields without an issue are rejected. The legacy
   `XFAIL_CEILINGS` table carries issue/baselines only, never a ceiling.
4. **Objective floor on ratchet**: `ratchet_contract` and
   `ratchet_perf_contract` refuse a measurement at or below the current
   objective. Reaching the objective requires a separately reviewed change
   that lowers the objective explicitly first; a ratchet cannot quietly
   turn an objective into a baseline.
5. **Rust/Python ceiling parity at tiny scales**: the Rust `contract_ceiling`
   epsilon skip for sub-epsilon values keeps ceil behaviour aligned with
   Python `Decimal` `ROUND_CEILING` instead of rounding tiny positive values
   down to zero.
6. **Ratchet-safe self-tests**: the scorer's legacy wrapper fixture,
   three-value hook checks, XFAIL boundary checks and ROCK anchors now
   derive expectations from the live contract table (with downward-only
   bounds). A full all-contract qualified ratchet still passes
   `os-dogfood-score.py --self-test`; this is asserted by
   `scripts/test-perf-ratchet-auto-host.py`. `scripts/os-dogfood-latency.msh`
   no longer quotes a stale `du /bin` 130 s gate or a hardcoded `ls -al /`
   ceiling in its comment.
7. **Automatic downward ratchet helper**: `scripts/perf-ratchet-auto.py`
   consumes an independently qualified measurement document and applies all
   eligible downward contract ratchets in one atomic batch (see below).

## Automatic ratchet workflow

`scripts/perf-ratchet-auto.py` reuses `os-dogfood-score.py` as the sole
schema/ratchet/atomic-write authority; it adds only batch orchestration and
measurement-document ingestion.

### Input: qualified measurement document

Schema `a2-perf-measurements-v1`:

```json
{
  "schema": "a2-perf-measurements-v1",
  "qualified": true,
  "qualified_by": "independent verifier / ticket id",
  "evidence": "tracked evidence path",
  "measurements": [
    {"name": "dogfood:du /bin", "measured": 100.0},
    {"name": "rock:perf-copyin-ram-600", "measured": 8000}
  ]
}
```

Rules:

- `schema`, `qualified: true`, non-empty `qualified_by` and `evidence` are
  mandatory; unknown top-level or per-measurement fields are rejected.
- Measurement names must exist in the contract table and be unique.
- Numbers must be finite JSON numbers. Cycle contracts require an integral
  value; seconds contracts allow at most two decimal places.
- A value equal to the current baseline is `UNCHANGED` (not an error).
- A value above the current baseline is a regression and refuses the batch.
- A value at or below the current objective is refused until the objective
  is lowered explicitly in a separate reviewed change.

### Scoreboard shortcut

`--from-scoreboard FILE` derives all 16 dogfood measurements from a clean
scorer `scoreboard.json` (`perf_contract_schema == a2-perf-contracts-v1`).
It requires `--qualified-by` and `--evidence` on the CLI and rejects any
missing/duplicate/unknown contract row, non-zero `rc`, or status other
than `PASS`/`XFAIL` (so `SKIP`/`FAIL` never counts as a qualified
measurement). ROCK cycle contracts still require an explicit measurements
document or direct `scripts/os-dogfood-score.py --ratchet` invocation.

### CLI and guarantees

```
python3 -I -B scripts/perf-ratchet-auto.py \
  --measurements FILE [--qualified] [--ratchet-apply] [--json]
python3 -I -B scripts/perf-ratchet-auto.py \
  --from-scoreboard FILE --qualified-by WHO --evidence PATH \
  [--qualified] [--ratchet-apply] [--json]
```

- `--contracts` defaults to the repository contract table;
  overrides the path for tests/review copies.
- `--qualified` is an explicit independent assertion and is required in
  both modes; the document's own `qualified: true` is not sufficient alone.
- Without `--ratchet-apply`, the helper is proposal-only and never writes.
- With `--ratchet-apply`, all eligible contracts are validated in a work
  copy; if **any** measurement or canonical ratchet refusal occurs, the
  whole batch is refused and the contract file stays byte-identical. Only
  a fully valid batch is written once via the scorer's atomic writer.
  Every applied contract is stamped with fresh `recorded_utc`/`recorded_sha`
  provenance (current UTC + repository HEAD resolved from the script's own
  checkout; `SCORER.qualification_stamp()`); if HEAD cannot be resolved the
  whole apply batch is refused unchanged (A2-2400).
- Exit codes: `0` success (proposal, apply, or no changes); `2` refused /
  usage / read error. `--json` emits a deterministic result object
  (`a2-perf-ratchet-auto-result/1`) with per-contract `PROPOSED`,
  `APPLIED`, `UNCHANGED`, `SKIPPED` or `REFUSED` statuses and diagnostics.
- The helper never changes objectives, never raises a ceiling, never
  modifies tolerances, and performs no network/boot/guest operations.

### Qualification and review protocol

1. An independent verifier qualifies a measurement from tracked evidence
   (`qualified_by` names the verifier/ticket; do not self-qualify the same
   experiment output).
2. Run the helper in proposal mode and inspect the downward deltas.
3. Re-run with `--qualified --ratchet-apply` (or `--json`) only after the
   qualification is recorded; commit the contract change together with the
   evidence reference.
4. Re-run the host gates: `os-dogfood-score.py --self-test`,
   `test-perf-ratchet-host.py`, `test-perf-ratchet-auto-host.py`, and the
   ROCK `perf_slice` cargo test on a host with the pinned toolchain.
5. Never auto-ratchet from CI or from an unqualified local run; never
   lower an objective as part of a ratchet change.

## Test coverage

`scripts/test-perf-ratchet-auto-host.py` (HOST only, private tmp dir, no
MAME/Docker/serial/network) covers 96 checks:

- contract invariants, no stale 130 s `du /bin` ceiling, <=10% tolerance
  cap, bounded XFAIL and downward-only ROCK anchors;
- scorer kind/unit/prefix, numeric-type, XFAIL-recorded and objective-floor
  validation failures, invalid/non-finite latency values, missing XFAIL
  issue allowlist refusal, half-provenance rejection, and verdict
  boundaries across all 24 contracts;
- scorer legacy/fixture/contract self-tests passing on a fully ratcheted
  contract copy (ratchet-safe and fixture-count-drift-safe assertions);
- helper proposal/apply/idempotence/determinism, all-24 batch atomicity,
  fresh provenance stamping on every applied contract, fail-closed git-HEAD
  provenance refusal, malformed measurement documents, batch refusal JSON
  with `SKIPPED` vs `REFUSED` statuses, and `--from-scoreboard`
  happy/refusal paths;
- Rust `perf.rs`/`perf_slice.rs` static consistency for malformed JSON
  validation and ratchet-safety.

Rust compile/run of `perf_slice` is host-dependent and is run as a separate
gate when the pinned cargo toolchain is available; it is not required by
the Python host self-test. No guest binaries are changed by this policy.

## Baseline provenance stamps (A2-2376)

Every shipped contract now carries `recorded_sha`/`recorded_utc`: the
main-ancestry qualification commit that recorded that baseline value
(per `qualified_by`: A2-1949 `56a4fd0a` for the A2-1928/A2-1949 dogfood
group and `du /bin`, A2-2092 `3714239d` for `ls -al /`, A2-2139
`1195bd28` for `ls -a /`/`ls -l /`, A2-1945 `f045500c` for the original
`wraptime` row (A2-2976 explicitly rebaselined that legacy row as the
internal command-only metric and moved its provenance to A2-2926
`d745ad0a`; see below),
A2-2179 `e7401571` for the `len=600` ROCK anchors, A2-2343 `d6167e76`
for the remaining ROCK anchors; timestamps are those commits' UTC
committer times). The stamps are provenance of the recorded baseline,
not a re-measurement: no baseline value changed. `--check-contracts`
reports zero freshness warnings on the shipped table, and
`scripts/test-host-scripts.sh` now enforces
`--check-contracts --require-fresh-baselines`, so a future
stripped/stale provenance fails the host gate instead of passing with
warnings only. Applied ratchets stamp fresh provenance automatically
(`--ratchet --qualified --ratchet-apply` and the batch helper's
`--qualified --ratchet-apply`); failure to resolve a 40-hex HEAD fails
closed without writing (A2-2400).

## Host-only gate wiring and A2-2400 hardening

A2-2400 audited the P0 contract: all 24 shipped workloads still carry
distinct objective < baseline < ceiling values, ceilings derive only from
the bounded tolerance, the stale 130 s `du /bin` hard gate is gone
(ceiling 121.55 s), and XFAIL (`ls -al /`, A2-2085) is capped at the
qualified baseline (above baseline is always FAIL; `--strict` requires an
explicit `--allow-xfail` issue).  A2-2400 closed the remaining host-gate
and provenance gaps:

- **Batch ratchet provenance:** `scripts/perf-ratchet-auto.py --ratchet-apply`
  previously changed baselines/ceilings while leaving the old
  `recorded_utc`/`recorded_sha` provenance untouched (misleading freshness).
  Applied batches now delegate to `qualification_stamp()` and stamp every
  ratcheted contract with current UTC + repository HEAD; unresolved HEAD
  or invalid/half provenance refuses the whole batch byte-identically.
  `ratchet_contract()` refuses a half-supplied provenance pair.
- **Fail-closed single CLI provenance:** `os-dogfood-score.py --ratchet
  --ratchet-apply` no longer treats `git rev-parse HEAD` as best-effort;
  it resolves HEAD from its own repository root and refuses unchanged if
  unavailable.
- **`--host-only` wiring:** `scripts/test-trunk-ci.sh --host-only` now
  runs `os-dogfood-score.py --check-contracts --require-fresh-baselines`,
  `test-perf-ratchet-host.py`, and `test-perf-ratchet-auto-host.py`
  directly instead of only reaching them through `test-host-scripts.sh`
  in `--full`.
- **Drift-safe self-test assertion:** `test-perf-ratchet-auto-host.py`
  hardcoded `186 mutations` while the scorer fixture had grown to 197
  (`A2-2380`), leaving the suite red (`PASS=84 FAIL=1`) because it was
  absent from `--host-only`.  It now asserts non-empty, zero-failure
  scorer output with minimum coverage bounds rather than pinning counts;
  the suite is green and host coverage reports 56 checks in
  `test-perf-ratchet-host.py` and 94 in `test-perf-ratchet-auto-host.py`
  (scorer self-test CONTRACT-TEST PASS 64 checks, fixture 197 mutations
  0 failures).
- **ROCK provenance test fix:** `tests/ephyra/tests/perf_slice.rs` still
  assumed the live `rock:perf-copyin-ram-600` anchor had no
  `recorded_utc`/`recorded_sha` and failed after A2-2376 stamped every
  contract.  The missing-provenance control now strips provenance from a
  cloned contract (`unstamped`) and the static consistency check guards
  against reintroducing the live-anchor assumption.  The RAM frontier
  assertions now check `baseline <= measured frontier` (downward-only)
  instead of pinning exact stale baselines, so future qualified ROCK
  ratchets keep the suite green; `cargo test --locked --offline --test
  perf_slice` passes 10/10.

## A2-2431 hardening

A2-2431 re-attested the P0 three-value contract layer at base `9208446c`
and closed the remaining silent-provenance and malformed-value gaps:

- **Complete provenance pair:** `validate_contract_doc` and Rust
  `parse_perf_contracts()` reject a contract carrying only `recorded_utc`
  or only `recorded_sha`; absence remains valid for legacy rows but is
  flagged by freshness warnings. The Rust parser also enforces
  `recorded_emu_s == baseline` for XFAIL rows, matching the Python
  windows/XFAIL binding.
- **No stale ratchet provenance:** applied in-process ratchets without a
  fresh pair (`os-dogfood-score.py:ratchet_contract`, Rust
  `ratchet_perf_contract`) clear old `recorded_utc`/`recorded_sha` rather
  than carrying the previous baseline's qualification stamp. Both CLIs
  still stamp fresh HEAD/time provenance; the batch helper
  (`perf-ratchet-auto.py`) now refuses a half-supplied pair instead of
  mixing a caller stamp with a HEAD/time default. Rust adds
  `ratchet_perf_contract_stamped()` for fresh paired provenance in one
  call.
- **XFAIL and invalid-value guards:** a missing/blank XFAIL issue is never
  excused by `--allow-xfail` (even `unknown`); `latency_verdict` rejects
  non-finite, negative or non-numeric guest real values as FAIL for both
  normal and XFAIL contracts; malformed latency lines parse positionally
  as `None` instead of aborting the scoreboard with `ValueError`.
- **Tests:** `test-perf-ratchet-host.py` 56 checks, `test-perf-ratchet-auto-host.py`
  94 checks, scorer `CONTRACT-TEST PASS (64 checks)`, and ROCK
  `cargo test --locked --offline --manifest-path tests/ephyra/Cargo.toml
  --test perf_slice` 10/10. The 24 shipped contracts remain 16 dogfood +
  8 ROCK with distinct objective < baseline < ceiling, <=10% tolerance,
  fresh provenance, and no stale 130 s `du /bin` ceiling.

## A2-2468 hardening

A2-2468 re-audited the P0 layer at base `04291b1c` (A2-2179/A2-2254/
A2-2339/A2-2343/A2-2376/A2-2400/A2-2431 commits all ancestors; 24
contracts still distinct/ordered, `du /bin` ceiling 121.55 s, XFAIL
capped at baseline) and closed the remaining alignment/input-parity gaps:

- **Aligned `time -p` records:** `os-dogfood-score.py:parse_time_records()`
  maps `real`/`user`/`sys` lines to 16 fixed workload slots by field name.
  A missing or malformed middle `real` line fails only its workload instead
  of shifting later workloads onto a neighbor's timing (which could
  silently replace a slow measurement with a faster command's value).
  Missing whole triplets, extra recognized fields, or scrambled counts are
  ambiguous and fail all Pillar 4 rows closed; unrecognized stderr lines
  are ignored. Numeric tokens reject Python underscore syntax; provenance
  timestamps require ASCII digits.
- **Scoreboard rc strictness:** `perf-ratchet-auto.py --from-scoreboard`
  accepts only a JSON integer `rc == 0`; booleans (`false`) and floats
  (`0.0`), which Python equality previously treated as zero, are refused.
- **Rust/Python parity guards:** `parse_utc_days()` requires ASCII digits,
  rejects signs/whitespace, year 0, and leap-second `60`; the parser
  rejects blank `xfail_issue`; `ratchet_perf_contract()` rejects seconds
  measurements with more than 2 decimal places, matching
  `ratchet_contract()`.
- **Tests/docs:** `test-perf-ratchet-host.py` 63 checks,
  `test-perf-ratchet-auto-host.py` 96 checks, scorer CONTRACT-TEST 64
  checks, fixture 198 mutations / 0 failures, and ROCK `perf_slice` 10/10
  via cargo. All 24 shipped contracts remain unchanged.

## A2-2494: stale 130 s du gate pinned in the validators

The shipped `dogfood:du /bin` ceiling (121.55 s, from the A2-1949 qualified
baseline 110.5 s + 10% tolerance) already replaced the stale 130 s gate, but
that bound was enforced only by shipped-document self-test assertions. An
adversarial audit found that a contract doc raising the du baseline to
118.18 s with a consistent ceiling of 130.0 s passed `validate_contract_doc`
(and the ROCK Rust parser), re-deriving the stale gate by manual edit.

Both validators now pin `dogfood:du /bin`: baseline must not exceed the last
qualified baseline (110.5 s; ratchets only move down from it) and ceiling
must stay below 130 s. The scorer self-test, `test-perf-ratchet-host.py`,
and ROCK `perf_slice` each carry a known-bad re-derived-130 s case. No
shipped contract values changed; 0 guest bytes.

## A2-2976: explicit wraptime metrics and benchmark integrity

The legacy `dogfood:wraptime` contract name is kept because the dogfood
scoreboard binds W15 `wraptime` to `dogfood:wraptime`, but its metric is now
explicit: `internal_command_time_s` is the guest `/bin/time -p true` POSIX
`real` value (kernel 60 Hz tick delta, command-only; excludes msh dispatch,
wrapper startup/formatting and prompt output).  The A2-2926 qualification
measured 0.51 s; the rebaselined contract is objective 0.40 s, baseline
0.51 s, 10% tolerance, ceiling 0.57 s, with `metric` and `metric_semantics`
fields and explicit source provenance.  The scoreboard latency rows expose
both fields.

The 0.55 s `wraptime` ratchet was not an external prompt-to-prompt timer: it
gated only that internal command-only value.  A2-2976 adds a separate,
explicit ratchet (`scripts/wraptime-ratchet.json`) measured by
`scripts/bench-wraptime-integrity.py` on the full-system sim.c harness
(HOST, 0 MAME boots):

- `external_prompt_to_prompt_s` -- independent host monotonic
  `time.monotonic_ns()` from one clean shell prompt event to the next after
  `time -p true`; includes shell dispatch, `/bin/time` wrapper startup,
  `/bin/true` spawn, output formatting and prompt rendering.
- `external_prompt_to_prompt_cycles` -- paired deterministic sim.c CPU cycle
  delta between the same fixed prompt-to-prompt boundary.
- `internal_command_time_s` -- retained A2-2926 command-only metric, stored
  per raw sample alongside the external metrics.

The harness enforces identical base-card fixture, sim binary, SP ROM,
arguments (`time -p true`), console sink and session construction; A/B
runs alternate order (`A,B` / `B,A`) per round; cold (exactly one command
in a fresh session) and warm (one fresh session with one leading warmup
command excluded, then up to four measured sequential commands) are
separate series; every raw host-ns/cycle/internal sample and raw sim
output is preserved in the JSON report.  `sim.c` gained default-off
`--bench-prompt`, `--bench-on-prompt` and `--bench-prompts` options for
clean prompt-boundary events (exact clean bottom-row prompt transition).
`scripts/test-wraptime-benchmark-host.py` exercises the timing/ratchet
logic with a fake sim (0 boots) and is wired into both host gates.

The A2-2976 qualification (5 alternating A/B rounds, 10 cold and 40 warm
samples, candidate B, base card `d8fe1e93...`, current main `/bin/time`
`ee446d97...`) measured an unloaded-host cold median 0.04964 s / 2430000
cycles / internal 0.38 s and warm median 0.02354 s / 1170000 cycles /
internal 0.11 s.  A different run while other lab builds saturated the
shared host measured 0.08178 s / 0.04274 s host medians (cycles and
internal unchanged) and correctly tripped the initial tighter ceiling;
the external host clock includes shared-host scheduling by definition. The
shipped ratchet therefore uses conservative rounded baselines cold 0.09 s
(25% tolerance, ceiling 0.12 s) and warm 0.05 s (ceiling 0.07 s), while the
deterministic pair baselines stay 2430000 cycles (10%, ceiling 2673000)
and 1170000 cycles (10%, ceiling 1287000); paired A/B cycles are identical
sample-for-sample.
