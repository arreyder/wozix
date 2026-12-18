# WPU P1 — Masked-Feature Service-Chain Predictor & A2-1631 Replay Oracle

Status: **HOST / MODEL complete (`A2-1828`, GitHub #20)** — a deterministic
trace-driven predictor/replay harness seeded from the measured A2-1631
workload corpus, with strict masked-feature enforcement (no CPU-only
inputs), a matched three-strategy comparison (reactive / memoization /
explicit-marker transition predictor) and break-even sensitivity.
**0 `os/` bytes, 0 MAME boots**; every number here is a HOST model
result, not an EMU or PHYSICAL measurement.

## 1. Scope & masked-feature contract

The harness (`scripts/wpu-predictor-masked-replay.py`) models an A2FPGA
observer + WPU card in front of the measured 65C02 workloads.  The
predictor may consume **only** physically observable inputs:

| allowed observable feature | example |
|---|---|
| `marker` | explicit guest software marker (RUN/OPEN/CLOSE/service demand) |
| `slot_submit` | WPU fast-MMIO service submission |
| `slot_readback` | slot result readback |
| `bus_read` / `bus_write` | observed watched-window bus activity |
| `service_history` | completed service-call chain |

CPU-only / unobservable features are **refused (fail closed)**:
`cpu_sync`, `cpu_pc`, `cpu_regs`, `cpu_flags`, `cpu_sp`,
`cpu_instruction_fetch`, `cpu_interrupt_latency`, `cpu_write_buffer`.
Every event is constructed through `ObservableEvent`, which validates
its kind and re-check-checks at `observe()`; the `Step` constructor used
by the corpus validates too, and unknown feature names are rejected as
well.  Negative vectors in the unit suite construct, tamper with and
inject each forbidden feature and assert the refusal.  There is no slot
CPU `SYNC` opcode-fetch pin and no PC/register snooping anywhere in the
model.

## 2. Corpus (A2-1631 grounding)

The ten replay windows are the measured A2-1631/A2-1618 tool windows
(`docs/architecture/coproc-offload-plan.md` §1).  Per-window totals are
hard-pinned in the unit suite; the A2-1631 seven-window total is
**98,884,811 cycles** (every window `rc=0`, outputs verified against a
host oracle) and the full ten-window corpus is **117,586,795 cycles**
(lsx/df/diff carry the A2-1618 totals the plan cites because the
A2-1631 wall cap stopped after `cksum`).

| window | command | measured cycles | source |
|---|---|---:|---|
| rgrep | `rgrep -c e /root/a1618-data/w64.txt` | 14,532,551 | A2-1631 w0 |
| bsort | `bsort w64.txt` | 11,188,553 | A2-1631 w1 |
| awk | `awk '/e/{n++} END{print n}' w64.txt` | 14,473,542 | A2-1631 w2 |
| tar-cf | `tar -cf w3.tar w64.txt` | 11,515,767 | A2-1631 w3 |
| tar-tf | `tar -tf w3.tar` | 10,310,340 | A2-1631 w4 |
| sha256sum | `sha256sum r512.bin r4k.bin` | 24,542,542 | A2-1631 w5 |
| cksum | `cksum r512.bin r4k.bin w64.txt` | 12,321,516 | A2-1631 w6 |
| lsx | `lsx -l /root/a1618-data` | 10,078,675 | A2-1618 w7 |
| df | `df` | 5,134,145 | A2-1618 w8 |
| diff | `diff w64.txt w64b.txt` | 3,489,164 | A2-1618 w9 |

Each window is expanded into an observable service chain using the real
fixture sizes (w64.txt 1,528 B, r512.bin 512 B, r4k.bin 4,096 B,
w3.tar 2,552 B) and the tool's documented demand structure: file reads
(VFS/SmartPort), `lc.main` bulkio copies, and the tool's hash/CRC
demands (a tar header checksum, two sha256 files, three cksum files).
The read/copy CPU budget is allocated as a share of the measured window
(the sha256sum read anchor is the **measured** `processblock` 10,089,431
= 41.1% of its window; copy uses the plan's 18.5% cross-window hotspot);
the software hash rates are 20 cyc/B (CRC32, plan §3.3) and 64 cyc/B
(sha256 model parameter, above the plan's >15 cyc/B break-even bound).
Whatever remains is guest-only work (startup, stdio, regex, qsort,
formatting) and is never offloadable.  The unit suite asserts that
`read + copy + compute + guest_only == measured` for every window.

## 3. Cost model

All costs are guest 65C02 cycles; provenance is documented in the code:

| item | cost | source |
|---|---:|---|
| slot submission | 50 | 10 fast-MMIO accesses × 5 (plan §3) |
| demand readback | 70 | wpu-e2e §3 (70–90) |
| speculative marker store | 10 | this model (observation-triggered job) |
| crc32 serve | 200 + 6·B | WPU stream (plan §3.3) |
| sha256 serve | 100 + 11.5·B | CoGS HASH transport (plan §3.4) |
| copy serve | 131 + 2.06·B | A2FPGA DMA exact engine (A2-1652) |
| shadow read serve | 200 + 6·B | WPU stream from the worker shadow |
| worker exec (crc/sha/copy/read) | 2 / 4 / 0 / 2.06 per B | model parameter, only affects readiness |

A **speculation** is charged its 10-cycle marker store when it is
created; if its demand never arrives it is a misprediction and the
10 cycles are reported as `wasted` (the worker's wasted execution is not
a guest cost; queue depth is the card's 8, and refused speculative jobs
are counted separately).

## 4. Strategies (matched, same corpus)

* **reactive** — at each demand, stream/serve synchronously through the
  slot if that beats software; no cache, no prediction.  Reads are never
  offloaded (a disk read is a disk read); `ready%` is 0 by definition.
* **memo** — cache/reuse prior service results only: a repeated read is
  served from the observer shadow at stream cost, a repeated
  `(service, content, size)` digest is served from the result cache at
  readback cost.  **Misses run in software** (no offloading) — this is
  the strict memoization baseline.
* **predictor** — explicit markers + an online bounded-history Markov
  table.  The observable chain is scoped by the `RUN` marker, contexts
  of order 1–3 are learned, and a bounded rollout (default 6 observable
  symbols, digest demands only) finds the next digest to precompute.
  When the content is already shadowed or is being streamed by a read,
  the job starts immediately; otherwise it starts at shadow onset.
  Demands are served from a completed speculation at readback cost;
  otherwise the strategy falls back to reactive/software (and reports a
  `late` wait if waiting for a pending speculation is cheapest).  No
  long-lived result cache: anticipation *is* the fast path.

`--prime N` models a **table persisted across boots**: N offline
learning passes build the chain table, then the measured replay runs
with a cold shadow/result state and the warm table.  Cold start
(no prime, single pass) is the honest first-ever-boot case.

## 5. Results (HOST / MODEL)

### 5.1 Canonical corpus — cold boot (no prime, one pass)

| strategy | net saved (cyc) | saved % | ready % | hits | misses | spec | mispredicts |
|---|---:|---:|---:|---:|---:|---:|---:|
| reactive | 4,657,859 | 3.96 % | 0 % | 0 | 21 | 0 | 0 |
| memo | 19,879,415 | 16.91 % | 38.09 % | 8 | 13 | 0 | 0 |
| predictor | 24,537,274 | 20.87 % | 38.09 % | 8 | 13 | 0 | 0 |

Cold start: no transition history, so the predictor speculates nothing and
equals the union of the other two baselines (shadow read serves + copy
DMA + reactive digest fallback).

### 5.2 Warm table, cold shadow (`--prime 1`, one pass)

| strategy | net saved (cyc) | saved % | ready % | hits | misses | late | spec | mispredicts |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| reactive | 4,657,859 | 3.96 % | 0 % | 0 | 21 | 0 | 0 | 0 |
| memo | 19,879,415 | 16.91 % | 38.09 % | 8 | 13 | 0 | 0 | 0 |
| predictor | **24,663,122** | **20.97 %** | **66.67 %** | 14 | 7 | 0 | 6 | **0** |

The predictor anticipates all six digest demands at their RUN/CLOSE
markers (`sha256sum` 2, `cksum` 3, `tar-cf` 1) and they are ready at
demand: +4.78 M cycles over the memoization baseline and 28.6 points of
ready% at zero mispredictions.

Per-workload net saved (measured → strategy), `--prime 1`:

| workload | reactive | memo | predictor |
|---|---:|---:|---:|
| rgrep | 0 | 0 | 0 |
| bsort | 0 | 3,123,427 | 3,123,427 |
| awk | 0 | 3,609,018 | 3,609,018 |
| tar-cf | 2,305,579 | 3,445,362 | 5,755,277 |
| tar-tf | 2,056,560 | 3,593,107 | 5,649,667 |
| sha256sum | 223,048 | 0 | 294,752 |
| cksum | 72,672 | 5,507,266 | 5,629,746 |
| lsx | 0 | 0 | 0 |
| df | 0 | 0 | 0 |
| diff | 0 | 601,236 | 601,236 |

### 5.3 Steady state (`--prime 2 --rounds 2`)

reactive 9,315,717 / memo 55,910,797 / predictor **65,050,758** (27.66 %
of the baseline), ready% 78.57 % vs memo 64.29 %, 12 speculations, 0
mispredictions.  On exact repeats memo wins the digest back by 10 cycles
each (its cache lookup is free); the predictor still leads overall
because it also gets copy DMA and speculative readiness.

### 5.4 Break-even sensitivity (`--sensitivity`)

* **Slot cost ×0.5 → ×4**: reactive 4.71 M → 4.39 M, memo 19.92 M →
  19.61 M, predictor 24.71 M → 24.36 M.  The ordering is unchanged:
  the wins are dominated by bulk read/copy service, which scales with
  bytes, not by setup costs.
* **Lookahead 1 → 10** (prime 1): ready% 61.9 % → 66.7 %, 6
  speculations either way — even a one-hop rollout finds the digest
  chain; the longer rollout is needed for `tar-cf`'s header checksum.
* **Chain drift** (table primed on the measured chains, then `cksum`'s
  digests drift crc32→sha256): 3 mispredictions, 30 wasted cycles,
  predictor 24.57 M (the unmet demands fall back to reactive sha256),
  i.e. the drift costs ≈96 K cycles — the wasted-work penalty is real
  but bounded by the marker store.

## 6. Findings

1. **The wallet is read/copy service, not tool arithmetic** — the
   measured plan already said this ("Even the hottest single tool
   function is 1.3%"): the reactive copy DMA is ~4.7 M cycles and the
   observer shadow serves of repeated reads are ~15 M on one pass.
2. **Cold start is genuinely zero**: with no observed history the
   transition predictor cannot beat the cache/reactive baselines — it
   speculates nothing and matches `max(reactive, memo)` behaviour on the
   first-ever pass.
3. **Anticipation pays where a single boot cannot**: with a persisted
   table (prime 1) all six digest demands are ready at demand — the
   memoization cache cannot precompute a *first-use* service, and the
   reactive path must stream + wait.  This is the measurable value of
   the explicit-marker/transition design.
4. **Mispredictions are cheap but concrete**: a wrong speculation costs
   the 10-cycle marker store and queue occupancy; the drift scenario
   shows 30 wasted cycles and a fallback for three demands.  A
   perturbation that drifts *content* instead would also cost the
   stream/exec fallback (~ms-scale in cycles).
5. **Scope matters**: before the chain was scoped by the `RUN` marker,
   the order-2 context `(OPEN(r512.bin), READ(r512.bin))` collided
   across `sha256sum` and `cksum` and fired a *wrong-service*
   speculation (sha256 into a cksum chain) — observed during bring-up;
   the unit suite's drift test exercises a wrong-service misfire of the
   same shape and pins the 10-cycle wasted-work accounting.

## 7. Reproduction

```
# unit suite ×2 (deterministic; 54 tests)
python3 -I -B scripts/test-wpu-predictor-masked-replay.py
python3 -I -B scripts/test-wpu-predictor-masked-replay.py

# canonical cold-boot comparison (human + JSON)
python3 scripts/wpu-predictor-masked-replay.py --replay
python3 scripts/wpu-predictor-masked-replay.py --replay --json

# persisted-table and steady-state views
python3 scripts/wpu-predictor-masked-replay.py --replay --prime 1
python3 scripts/wpu-predictor-masked-replay.py --replay --prime 2 --rounds 2

# break-even / lookahead / drift sensitivity
python3 scripts/wpu-predictor-masked-replay.py --sensitivity

# self-test and corpus listing
python3 scripts/wpu-predictor-masked-replay.py --self-test
python3 scripts/wpu-predictor-masked-replay.py --list
```

## 8. Limits

* **HOST / MODEL only.**  No MAME, no guest binary, no physical card;
  all cycle numbers are the documented slot model applied to measured
  window totals.  The corpus expansion (per-window read/copy shares,
  guest-only placement, fixture byte counts) is a documented model
  allocation, not a cycle-accurate trace; the unit suite pins the
  measured totals and every derived quantity.
* The result cache is unbounded (favourable to memo); `Memo(capacity=)`
  exists and eviction is unit-tested.  Queue depth is the card's 8.
* No RNG anywhere: every run is byte-identical (asserted ×2).
* Ready-at-demand counts a demand served without a guest-side stream or
  wait; `late` counts a guest wait for a pending speculation; `hits`
  includes shadow read serves for both cache-bearing strategies.
