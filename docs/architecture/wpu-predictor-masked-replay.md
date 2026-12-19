# WPU P1 — Masked-Feature Service-Chain Predictor & A2-1631 Replay Oracle

Status: **HOST / MODEL complete (`A2-1828`, GitHub #20; extended by
`A2-1864`, `A2-1869` and `A2-1873`)** — a deterministic trace-driven predictor/replay
harness seeded from the measured A2-1631 workload corpus, with strict
masked-feature enforcement (no CPU-only inputs), a matched three-strategy
comparison (reactive / memoization / explicit-marker transition predictor),
break-even sensitivity, the `A2-1864` extension (independent held-out
workload trace families with zero train/test leakage, multi-stage chains
with context-sensitive memoization, top-K candidate preparation with
confidence gating, explicit hints vs transparent bus-only observation, and
a correctness-independent result-validation contract), and the `A2-1869`
extension: a fixed-memory C99 predictor/validator with bit-for-bit parity,
a strictly masked `slot_submit` projection of the measured corpus, and a
exact RAM/eviction/contention sweep.  `A2-1873` adds the `pinned-lru`
eviction policy, a bursty queue-contention family with admission control, a
freestanding Cortex-M33 `CROSS-BUILD` check and the masked `.a2tr`
passive-bus ingestion bridge (section 10).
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

### 5.5 Held-out workload trace families (A2-1864)

The measured A2-1631 corpus stays the *training* trace.  Three deterministic
**held-out** model families are never part of it, and each is built twice
with **disjoint content ids** (a `train` split and an `eval` split) while the
abstract *roles* are shared, so generalization can be primed on train and
measured on eval with **zero train/test leakage**:

| family | chain | stages |
|---|---|---|
| `http-get` | per request: read request body (1,528 B) -> sha256 etag -> response body write -> copy to socket buffer (512 B) | 2 |
| `vfs-walk` | read directory (512 B) -> per file (512/4,096/1,528 B): read -> crc32 -> copy to buffer | 2 |
| `svc-mix` | per job (1,024 B): read -> **one** digest whose service alternates by occurrence; the *ambiguity probe* for confidence/top-K | 1 |

Every family emits observable `slot_submit` steps (a service submission is a
slot I/O op write, visible on the A2-1827 physical layer), so transparent
observation mode has a well-defined input.  `train`/`eval` differ only in
content ids: `*-T*` vs `*-E*`.  The unit suite asserts the id sets are
disjoint, the roles are shared, and no held-out scope is a measured corpus
tool.

Held-out eval split, primed on the family train split unless stated
(the `concrete` abstraction keeps the ids and is the leakage-free control):

| family | source / mode / abstraction | specs | ready % | accepted | mispredicts | net saved | saved % |
|---|---|---:|---:|---:|---:|---:|---:|
| http-get | family train / hints / role | 6 | 66.67 | 6 | 0 | 316,467 | 43.46 |
| http-get | family train / **observation** / role | 6 | 66.67 | 6 | 0 | 316,467 | 43.46 |
| http-get | family train / hints / concrete | 1 | 0 | 0 | 1 | 241,308 | 33.14 |
| http-get | other family train / hints / role | 4 | 44.44 | 4 | 0 | 291,417 | 40.02 |
| http-get | A2-1631 measured corpus / hints / role | 4 | 44.44 | 4 | 0 | 291,417 | 40.02 |
| http-get | none (cold, online learning only) | 4 | 44.44 | 4 | 0 | 291,417 | 40.02 |
| vfs-walk | family train / hints / role | 6 | 60.00 | 6 | 0 | 214,811 | 30.73 |
| vfs-walk | family train / observation / role | 6 | 60.00 | 6 | 0 | 214,811 | 30.73 |
| vfs-walk | family train / hints / concrete | 1 | 0 | 0 | 1 | 151,840 | 21.72 |
| vfs-walk | other family / corpus / none | 0 | 0 | 0 | 0 | 151,850 | 21.73 |
| svc-mix | family train / hints / role | 5 | 0 | 0 | 2 | 141,052 | 27.67 |
| svc-mix | none (cold) / hints / role | 3 | 0 | 0 | 2 | 122,752 | 24.08 |

The controls are the point: priming on a source that shares neither content
nor scope (the other family's train split, or the measured corpus) produces
exactly the cold, online-learning-only result -- **there is no free transfer**.
What transfers is the *role-abstracted* chain pattern: the same transition
table learned on `*-T*` ids anticipates the `*-E*` chain, while concrete ids
never match (one stale speculation, zero accepted).

### 5.6 Multi-stage chains and context-sensitive memoization

A result identity is `(service, content, size, context)` where `context` is
the upstream stage identity (`result_key()`); the measured corpus carries
`context=None` and keeps its historical 3-tuple keys.  The memoization
strategy keys its result cache on the same identity, so the same
`(service, content, size)` computed for two different stages is two
results -- a repeat within the same context still hits, a cross-context
lookalike is a miss (unit-tested).  Held-out chains exercise this across two
stages (`http-get` etag -> response, `vfs-walk` digest -> buffer copy); all
six demands in each eval split are anticipated and accepted with the role
abstraction.

### 5.7 Explicit hints vs transparent bus-only observation

`--mode observation` gives the predictor **only** physically observable bus
and slot-I/O events (`bus_read`, `bus_write`, `slot_submit`,
`slot_readback`); the semantic `marker` hints (RUN/OPEN/CLOSE/DEMAND) are
invisible.  CPU-only features are still refused fail-closed in both modes
(A2-1827: no PC/register/opcode-fetch snooping).  On the held-out chains the
two modes reach the same readiness because every anticipated stage depends
on freshly observed input, so the worker starts at input visibility either
way; the hints only fire earlier.  The measured A2-1631 trace cannot be
replayed in observation mode as captured: its digest demands were recorded
as explicit markers and it models no `slot_submit` step, so a bus-only
observer has no symbol for the service at all -- the held-out families add
the submit events precisely to make the comparison well-defined.

### 5.8 Confidence gating and top-K candidate preparation (`svc-mix`)

`svc-mix` makes the transition genuinely ambiguous: after the shared
`READ(mix-job)` context the follower is crc32 with p = 2/3 and sha256 with
p = 1/3 (train), while eval alternates sha256, crc32, sha256.  A threshold
above 1/3 can only pick the majority; top-K preparation keeps both alive.

| mode | K | theta | specs | ready % | accepted | mispredicts | wasted | net saved |
|---|---:|---:|---:|---:|---:|---:|---:|
| hints | 1 | 0.90 | 4 | 0 | 0 | 1 | 10 | 141,062 |
| hints | 1 | 0.60 | 5 | 0 | 0 | 2 | 20 | 141,052 |
| hints | 1 | 0.30 | 6 | 0 | 0 | 3 | 30 | 141,042 |
| hints | 2 | 0.30 | 6 | 33.33 | 2 | 3 | 30 | **147,186** |
| observation | 1 | 0.30 | 4 | 16.67 | 1 | 3 | 30 | 126,838 |
| observation | 2 | 0.30 | 6 | 50.00 | 3 | 3 | 30 | **151,282** |
| observation | 1 | 0.90 | 1 | 0 | 0 | 1 | 10 | 110,846 |

Lowering theta alone only spends more marker stores on the majority service;
K >= 2 is what converts the minority stage into a hit (up to all three jobs
in observation mode).  On the deterministic `http-get`/`vfs-walk` chains K
and theta change nothing: every context has a single follower, so there is
nothing for the extra candidates to prepare -- the trade-off is real but
regime-dependent.

### 5.9 Correctness-independent validation contract

Acceptance is **not** gated by confidence.  Every completed anticipation is
checked at demand time against the demand's own identity, owner and input
generation:

* **identity** -- `(service, content, size, context)` must equal the demand
  (a wrong content, size or stage context is refused);
* **ownership** -- the result's producer must be the service's expected
  owner (`crc32`/`read` -> `wpu0`, `sha256` -> `cogs0`, `copy` -> `dma0`);
* **generation / freshness** -- the input generation recorded **when the
  worker started consuming** must equal the generation at demand time: a
  watched-window write between start and demand supersedes the result.

A failed check is charged as a misprediction (the marker store is already
paid) and the demand falls back to the ordinary software/reactive path, so
the guest never observes a wrong-owner, stale or wrong-identity value.  The
study runs the held-out HTTP eval with a deliberately eager predictor
(`topk=4`, `theta=0.0`: every candidate is speculated) and poisons each
ticket class at creation:

| adversary | specs | accepted | identity ref. | owner ref. | generation ref. | net saved |
|---|---:|---:|---:|---:|---:|---:|
| none | 6 | 6 | 0 | 0 | 0 | 316,467 |
| wrong owner | 6 | **0** | 0 | 6 | 0 | 241,258 |
| wrong identity | 8 | **0** | 0 | 0 | 0 | 241,238 |
| stale generation | 6 | **0** | 0 | 0 | 6 | 241,258 |
| all | 6 | **0** | 0 | 6 | 0 | 241,258 |

A wrong-identity ticket's key never matches, so it is flushed as an
unmatched misprediction rather than counted as an identity refusal; the
identity branch is pinned directly by `validate_ticket()` unit vectors and
by the context tests.  The real (non-poisoned) staleness path is exercised
by a synthetic chain that writes the input after the read: the anticipation
is refused with a generation mismatch and the guest falls back.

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
6. **Generalization requires abstraction, and the controls prove it**: a
   transition table keyed on concrete content ids does not transfer to new
   ids (1 stale anticipation, 0 accepted); the same table keyed on the
   chain's *roles* anticipates the full eval chain (6/6 accepted, 0
   mispredicts) while priming on a disjoint family or the measured corpus
   does exactly nothing above online learning.  Held-out evaluation without
   a leakage-free control table would have measured nothing.
7. **A stage identity is part of the result**: keying memoization on
   `(service, content, size)` alone reuses a digest computed for a different
   upstream stage; `context` makes the cross-stage lookalike a miss and the
   same-stage repeat a hit.
8. **Confidence gates and candidate breadth are different levers**: theta
   decides *whether* to prepare the ranked candidates, top-K decides *how
   many*.  On ambiguous chains, lowering theta alone only buys more majority
   mispredictions; K >= 2 is what recovers the minority stage.  On
   deterministic chains neither lever has anything to work with.
9. **Validation must not trust the predictor**: with `theta=0.0` and
   `topk=4` every candidate is speculated, yet all six poisoned ticket
   classes (wrong owner / wrong identity / stale generation) are refused at
   demand time and the guest falls back — correctness is independent of how
   confident the predictor was, and the refusal classes are counted
   separately.

## 7. Reproduction

```
# unit suite ×2 (deterministic; 100 tests)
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

# A2-1864 held-out generalization, confidence/top-K sweep and the
# validation contract (text + deterministic JSON)
python3 scripts/wpu-predictor-masked-replay.py --held-out
python3 scripts/wpu-predictor-masked-replay.py --held-out --json

# A2-1869 fixed-memory C99 predictor/validator: parity matrix + traces
python3 scripts/wpu-predictor-masked-replay.py --parity --parity-out build/a21869-parity
make -C tools/wpu-predictor
./tools/wpu-predictor/build/wpu_predictor --parity build/a21869-parity
./tools/wpu-predictor/build/wpu_predictor --footprint
./tools/wpu-predictor/build/wpu_predictor --sweep build/a21869-parity/traces
# differential + plain/ASan-x2 battery (bit-for-bit replay parity)
python3 -I -B scripts/test-a21869-parity.py

# A2-1873: Cortex-M33 freestanding crosscheck (SKIPs without the toolchain)
make -C tools/wpu-predictor crosscheck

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
* No RNG anywhere: every run is byte-identical (asserted ×2; the held-out
  JSON output is byte-compared).
* Ready-at-demand counts a demand served without a guest-side stream or
  wait; `late` counts a guest wait for a pending speculation; `hits`
  includes shadow read serves for both cache-bearing strategies.
* The held-out families are *documented synthetic model traces* (A2-1864),
  not measured windows: they exist to measure generalization, ambiguity and
  validation, not to claim guest cycles.  `svc-mix`'s service alternation is
  deliberately ambiguous at the shared context — that is its purpose.
* Observation mode is only defined for traces that model the slot
  submission as an observable event; the A2-1631 capture does not, so the
  hints/observation head-to-head is measured on the held-out families.

## 9. Fixed-memory C99 predictor & validator (A2-1869)

`tools/wpu-predictor/` is a static-allocation C99 port of the predictor, the
demand-time validator and the held-out workload families
(`wpu_predictor.[ch]`, `wpu_predictor_main.c`, `test_wpu_predictor.c`,
`Makefile`, `README.md`).  It consumes no dynamic memory, has no pointer
members in its state tables and performs no hardware I/O; every cost and
feature rule is the A2-1864 reference's.  The port was developed against a
differential harness, and the harness is part of the deliverable:

```
python3 scripts/wpu-predictor-masked-replay.py --parity --parity-out build/a21869-parity
./tools/wpu-predictor/build/wpu_predictor --parity build/a21869-parity
cmp build/a21869-parity/parity-py.txt <(./tools/wpu-predictor/build/wpu_predictor --parity build/a21869-parity)
```

### 9.1 Parity matrix (HOST / MODEL, 43 runs, byte-identical)

The reference writes `runs.txt`, the projected measured traces and
`parity-py.txt`; the C tool reads the same matrix/traces and prints the same
canonical lines.  The matrix covers:

* all three held-out families x hints/observation x concrete/role
  (12 runs);
* capacity 16/32/64 x eviction none/lru/decay on `http-get` (9 runs);
* top-K 1..4 x `theta_q8` 77/153/230 on `svc-mix` (12 runs);
* the adversarial classes none/wrong-owner/wrong-identity/stale/all at
  `theta_q8=0` and topk 4 on `http-get` (5 runs);
* the cancellation model at `cancel=6` (1 run);
* the projected measured corpus in both input modes, one pass and a
  two-round steady state (4 runs).

**Result: 43/43 lines byte-identical, x2 with the plain `-O2 -Werror` build
and x2 with an ASan/UBSan `-fno-sanitize-recover=all` build.**  The C99
unit + deterministic-fuzz suite (masking, symbol identity, table
insert/evict for all three policies, fixed-point ranking, queue bound,
validation classes, end-to-end held-out runs, real staleness, 3,000 random
adversarial replays) reports **20,503 checks / 0 failures** on every run.
Two real defects were caught by the differential and fixed: a role-marker
binding that read the bind table with the marker id instead of the role id,
and a matched-ticket swap-removal that later read the wrong queue slot for
the `late` wait (both produced plausible but non-identical cycle totals).

### 9.2 Measured-corpus `slot_submit` projection

The A2-1631 capture recorded service demands as explicit software markers
and modelled no physical submission, so its bus-only replay is undefined.
`project_slot_submits()` (reference) inserts, immediately before every
non-read demand, the observable fast-MMIO op write for that service
(kind `slot_submit`, carrying service/content/size; zero cycles — the
service cost stays on the demand step).  The semantic markers stay
marker-only: hints mode sees both, observation mode only the submit.  The
projection is a pure function (deterministic) and consumes no CPU-only
feature; the C tool reads the resulting trace files.

### 9.3 Static RAM footprint (exact `sizeof`, HOST MODEL)

`wpu_predictor --footprint` (x86-64 gcc; the state contains no pointers or
`long`, so Cortex-M33 sizes match modulo ABI padding):

| item | bytes |
|---|---:|
| `wp_sym` (one symbol) | 8 |
| `wp_dist` (one context's distribution) | 82 |
| `wp_entry` (one context entry) | 116 |
| `wp_spec` (one queue slot) | 56 |
| `wp_step` (one trace step) | 32 |
| `wp_state`, capacity 16 / 32 / 64 | 5,088 / 6,944 / 10,656 |
| interned string pool (tool-side, separate) | 15,360 |

The predictor state at the maximum 64-context capacity is **10,656 B**
= 2.0% of the RP2350's 520 KiB SRAM (MODEL: that ratio is arithmetic, not a
synthesis or board measurement); the table itself is 7,424 B.  The string
pool is a tool-side constant that a real firmware would size to its
vocabulary.

### 9.4 Capacity, eviction, top-K and cancellation sweep (`--sweep`)

216 held-out rows (family x mode x capacity x eviction x top-K x
cancellation) plus 8 projected-measured rows.  Selected MODEL results
(`theta_q8=153`; `net` in cycles):

| family / mode | cap | eviction | topk | specs | accepted | mispredicts | net saved |
|---|---:|---|---:|---:|---:|---:|---:|
| http-get / hints | 16 | none | 1 | 3 | 3 | 0 | 312,789,840 |
| http-get / hints | 32 | none | 1 | 6 | 6 | 0 | 316,467,000 |
| http-get / hints | 64 | none | 1 | 6 | 6 | 0 | 316,467,000 |
| http-get / observation | 16 | none | 1 | 6 | 6 | 0 | 316,467,000 |
| vfs-walk / hints | 16 | none | 1 | 1 | 1 | 0 | 156,185,840 |
| vfs-walk / hints | 64 | none | 1 | 6 | 6 | 0 | 214,811,000 |
| vfs-walk / hints | 64 | lru | 1 | 0 | 0 | 0 | 151,849,840 |
| vfs-walk / observation | 64 | none | 1 | 6 | 6 | 0 | 214,811,000 |
| svc-mix / hints | 64 | none | 1 | 5 | 0 | 2 | 141,052,000 |
| svc-mix / observation | 64 | none | 1 | 3 | 0 | 2 | 117,220,000 |

Findings (all MODEL):

* **Capacity is the first budget decision.** `http-get` needs a 32-entry
  table for all six anticipations (16 entries still get 3/6 =
  312.8 M vs 316.5 M net); `vfs-walk` needs the full 64 (16 entries keep
  only 1/6).
* **LRU is not automatically safe.** With a hard 64-entry cap the online
  table exceeds capacity on `vfs-walk`, and LRU eviction churns exactly the
  contexts the prime pass needs, dropping all anticipation
  (0 specs, 151.8 M net); eviction `none` (drop-new) keeps the oldest —
  primed — contexts and preserves 6/6.  Decay shows the same regressions
  where the table overflows.
* **Cancellation is real but small in this trace set.** `cancel=6` costs
  6 cycles per misprediction: 36 cycles for the six measured-corpus
  mispredicts, 48 for the eight at topk=4.
* **No queue contention under 4 candidates.** Refusals are 0 in every
  sweep row; the eight-slot queue bound is exercised by the fuzz suite
  instead (queue-full refusals are counted, not charged).
* On the projected measured corpus, hints mode is suppressed by LRU
  churn (0 specs), while observation mode reaches 14-16 specs / 7 accepted
  / 6-8 mispredicts (24.67 G net of 92.9 G baseline).

`net` figures are sums of model cycle costs and carry the corpus's own
traffic scale (tens of millions of cycles); the parity harness pins them
against the reference, not against a guest measurement.

## 10. Phase 3: `pinned-lru`, queue contention, Cortex-M33 cross-build & `.a2tr` ingestion (A2-1873)

All HOST / MODEL except the explicitly labelled `CROSS-BUILD` toolchain
check.  The reference and the C99 tool implement every rule below
identically; the 60-line differential matrix (58 replay runs + 2 `.a2tr`
decode summaries) is byte-identical across x2 plain and x2 ASan/UBSan
builds, and the C99 unit/fuzz suite reports 20,940 checks / 0 failures.

### 10.1 `pinned-lru` eviction

A context is **pinned** when it is learned during an offline priming pass,
or when its best follower holds `PIN_Q8 = 205/256` (about 0.8) of its
observed transitions (the flag is monotone).  `pinned-lru` evicts the
least-recently-touched **unpinned** context and, when every context is
pinned, drops the new one instead of churning a protected entry.  This is
the A2-1869 finding's fix: at a hard 64-entry cap, plain LRU churned
`vfs-walk`'s primed contexts and dropped anticipation from 6/6 to 0/6.

| workload / mode | cap | none | lru | decay | pinned-lru |
|---|---:|---:|---:|---:|---:|
| vfs-walk / hints | 64 | 6/6, 214.8 M | 0/6, 151.8 M | 0/6, 151.8 M | **6/6, 214.8 M** |
| vfs-walk / hints | 16 | 1/6, 156.2 M | 0/6, 151.8 M | 0/6, 151.8 M | **1/6, 156.2 M** |
| vfs-walk / observation | 16 | 4/6, 199.0 M | 0/6, 151.8 M | 0/6, 151.8 M | **4/6, 199.0 M** |
| http-get / hints | 16 | 3/6, 312.8 M | 0/6, 241.3 M | 0/6, 241.3 M | **3/6, 312.8 M** |
| http-get / hints | 64 | 6/6, 316.5 M | 6/6, 316.5 M | 6/6, 316.5 M | 6/6, 316.5 M |

(`accepted/6` and net cycles; `theta_q8=153`, K=1.  `accepted` counts the
digest/copy anticipations of the six-demand eval split.)

### 10.2 Bursty contention family and admission control

`burst-mix` is the fourth held-out family: two bursts of twelve jobs, each
a scan phase (open + read + submit per file, no demands between) followed
by a drain phase (demand + close).  Every scan read anticipates its
digest, so the eight-slot queue fills deterministically; `sha256` holds
4/12 of the shared follow-up context, which is why K=2/`theta_q8=77` adds
a second candidate.  Sweep rows (cap 64, eviction none, `theta_q8=153`,
cancel 0; `refused` = queue-full refusals, `replaced` = oldest-ticket
cancellations under replace admission):

| mode | admission | K | specs | accepted | mispredicts | refused | replaced | net |
|---|---|---:|---:|---:|---:|---:|---:|---:|
| hints | refuse | 1 | 16 | 7 | 8 | 55 | 0 | 652,368,000 |
| hints | replace | 1 | 38 | 5 | 28 | 0 | 23 | 660,840,000 |
| hints | refuse | 4 | 16 | 7 | 8 | 55 | 0 | 652,368,000 |
| hints | replace | 4 | 38 | 5 | 28 | 0 | 23 | 660,840,000 |
| observation | refuse | 1 | 14 | 10 | 4 | 20 | 0 | 671,320,000 |
| observation | replace | 1 | 24 | 10 | 14 | 0 | 11 | 671,220,000 |

Replace admission converts refusals into cancellations (each charged the
speculative marker store, plus `cancel_cycles` when modelled); on this
fanout it is net-positive in hints mode and net-negative in observation
mode, where it discards fresher tickets.  `cancel=6` charges 6 cycles per
cancelled ticket (48 cycles for the eight hints-mode mispredictions).

### 10.3 Cortex-M33 freestanding cross-build (`CROSS-BUILD`)

`make -C tools/wpu-predictor crosscheck` compiles `wpu_predictor.c` with
`arm-none-eabi-gcc -ffreestanding -Os -mcpu=cortex-m33 -mthumb
-fno-exceptions -fstack-usage -Wall -Wextra -Werror -DWP_FREESTANDING`
(SKIPs cleanly without the toolchain):

| item | bytes |
|---|---:|
| `.text` | 8,096 |
| `.rodata` (+ `.rodata.str1.1`) | 256 (+319) |
| `.data` / `.bss` | 0 / 0 |
| libc/malloc imports (`nm -u`) | **none** (freestanding shims provide `memcpy`/`memset`/`memmove`/`strcmp`/`strlen`) |
| compiler-runtime imports | ARM EABI soft-float helpers (`__aeabi_d*`), resolved by libgcc |
| linked `-nostdlib -lgcc` ELF | text 10,420, undefined symbols **none** |

Worst-case per-function stack (`-fstack-usage`): 584 B in the `build_burst`
workload builder, 232 B in `wp_ranked_symbols` (the predictor core's worst),
208 B in `wp_observe`; well under a 1 KiB task budget.  None of these are
hardware measurements; they are toolchain artifacts of the host build.

### 10.4 `.a2tr` ingestion contract (raw-pin dialect)

`wp_read_a2tr()`/`read_a2tr()` decode v0.1 files: a 48-byte little-endian
header (magic `A2TR`, version 1, header 48, record 8, reserved 0, then
capacity/total/recorded/dropped/trigger fields) followed by 8-byte records
`[delta u32][address u16][data u8][flags u8]`.  The R/W bit is the **raw
slot pin** per A2-1827: high = READ, low = WRITE.  Masking is strict:

* `SYNC` (opcode fetch, emu-oracle-only) and `MARKER` (host-synthesized)
  records are counted as masked and never reach the predictor;
* a record outside the watched window (default `$C000-$C0FF`) is counted
  and dropped;
* a reserved or unknown flag bit, bad magic/version/geometry or a truncated
  payload fails the whole file closed.

Emitted steps are bus events `(READ|WRITE, a2tr:ADDR)` with the record's
delta as their cycle advance, so the predictor's observation mode consumes
the passive bus timeline directly.  Decoding is deterministic and mirrored
byte-for-byte in both implementations; each fixture also prints an FNV-1a 64
digest over `(kind, address, data)` per step (two fixtures are part of the
parity matrix, including the polarity and masking edge cases).

## 11. Phase 4: held-out evaluation on generated `.a2tr` captures (A2-1876)

### 11.1 Capture protocol and generation

The Phase-3 `.a2tr` bridge gained a **bus-only service protocol** so that a
passive capture can drive the whole predictor path (submit + demand) with no
hand-edited records.  All records stay raw-pin passive bus cycles
(A2-1827: high = READ, low = WRITE); a submission is a 7-byte descriptor
write burst and the matching demand is the 7-byte readback burst:

```
descriptor (writes $C0C0..$C0C6): [op][addr_lo][addr_hi][hash_lo][hash_hi][size_lo][size_hi]
readback  (reads  $C0C8..$C0CE): the same seven fields
op: 1 = crc32, 2 = sha256, 3 = copy
```

The **addr** field is the role-stable content address (used for learning,
shared between the train and eval captures of a family) and the **hash**
field is the concrete content identity (used by the validator).  The
decoder therefore emits role-abstracted steps whose concrete content is the
hash; a descriptor submission starts the speculative worker immediately
(the op is fully observable at submission), so the later readback either
matches a ready ticket or is refused.  A SYNC record per dispatch marker
and a MARKER record per guest tail exercise masking; periodic out-of-window
records exercise the window filter.  Records outside the two protocol
windows keep the Phase-3 semantics, so the A2-1873 fixtures and their
digests are unchanged.

`scripts/a21876-phase4.py --gen DIR` (backed by
`phase4_captures()` in the reference so `--parity` writes identical bytes)
generates the six held-out captures — `train/`eval-`vfs-walk`,
`http-get`, `burst-mix` — deterministically: running it twice produces
byte-identical files and manifests, no record is hand-edited, and the
train/eval captures of a family are disjoint files with disjoint concrete
hashes (strict prime/eval split).

### 11.2 Held-out tables (MODEL, `theta_q8=153`, K=1, capacity 64)

Capture summary: vfs-walk 16 steps / 2 masked / 1 dropped / 448,971 cycles;
http-get 18 / 2 / 1 / 478,137; burst-mix 72 / 2 / 7 / 1,718,128.

| family | eviction | admission | specs | accepted | mispredicts | refused | replaced | net |
|---|---|---|---:|---:|---:|---:|---:|---:|
| vfs-walk | any | any | 6 | 3 | 3 | 0 | 0 | 164,973 |
| http-get | any | any | 2 | 0 | 2 | 0 | 0 | 241,298 |
| burst-mix | none/lru/decay/pinned-lru | refuse | 13 | 8 | 5 | 12 | 0 | 654,446 |
| burst-mix | none/lru/decay/pinned-lru | replace | 27 | 10 | 17 | 0 | 14 | 671,190 |

Eviction policy does not change these captures' results (the tables stay
small); admission control does, and only on the burst capture.  The
http-get capture anticipates only two transitions at this confidence
threshold — the capture path is stricter than the model path (the
readback demand follows its descriptor directly), which is reported rather
than tuned away.

### 11.3 RTL-sim reference and parity

The A2-1871 passive-tap testbench (`tb_a2fpga_passive_tap.v`, run read-only
with `iverilog` in a temporary directory) reports **PASS**, confirming the
raw-pin polarity (`a2_rw = 1` = READ) and the tap's capture semantics that
this dialect follows.  The Phase-4 captures are part of the differential
matrix: 76 replay runs + 5 `.a2tr` decode summaries (2 fixtures + 3 eval
captures) are byte-identical across ×2 plain and ×2 ASan/UBSan builds, and
the C99 unit/fuzz suite still reports 20,940 checks / 0 failures.

## 12. Firmware port: GH20 predictor in the WPU slot_submit path (A2-1879)

`firmware/wpu-rp2350/wpu_gh20_predict.[ch]` integrates the tool core behind
`-DWPU_GH20_PREDICT=1` (with the flag off the files are empty translation
units, so firmware source lists can include them unconditionally).  The port
owns no memory: the caller supplies a `wpu_gh20_t` (interned-string pool +
`wp_state` + baseline counters) and feeds it three event classes that mirror
the A2-1876 capture protocol:

* `wpu_gh20_note_bus(addr, data, is_read, delta)` — a watched-window
  passive bus cycle;
* `wpu_gh20_note_submit(op, addr, hash, size, delta)` — a slot op
  submission descriptor (op 1/2/3 = crc32/sha256/copy);
* `wpu_gh20_note_demand(op, addr, hash, size, delta)` — the matching result
  readback, returning 1 only when a ready, validated anticipation served it.

`wpu_gh20_set_prime(1)` runs the offline learning pass (pinned contexts, no
speculation or charging) exactly like the reference's `prime()`; the replay
pass uses the extracted `wp_replay_step()` core function, so the port and
the tool cannot drift (both call the same per-step engine, and `wp_prime`
now uses `wp_prime_step()`).

### 12.1 Host verification against the reference

`scripts/test-a21879-fw-predictor.sh` generates the A2-1876 captures, writes
the Python reference decisions into `build/a21879-golden.h` and runs the
port test plain ×2 and ASan/UBSan ×2.  Each of six configuration rows
(three families × the pinned-lru/`refuse`/`replace` combinations, plus a
plain-lru control) is checked against the reference golden **and** against
an in-binary `wp_prime` + `wp_run_workload` cross-check.  **12 checks /
0 failures per run** (4 runs), all six rows decision-identical:
vfs-walk 6 specs / 3 accepted / net 164,973; http-get 2 / 0 / 241,298;
burst-mix refuse 13 / 8 / 654,446; replace 27 / 10 / 671,190.

### 12.2 Cortex-M33 cross-build delta (CROSS-BUILD)

Freestanding `-Os -mcpu=cortex-m33 -mthumb -fstack-usage
-DWP_FREESTANDING -DWPU_GH20_PREDICT=1`:

| object | .text | .bss | max stack |
|---|---:|---:|---:|
| tool core (`wpu_predictor.c`, flag on or off) | 8,727 | 0 | 584 B (`build_burst`) |
| firmware port (`wpu_gh20_predict.c`) | **970** | **0** | **120 B** (`wpu_gh20_note_demand`) |

The port object imports **no libc/malloc symbols**.  Budget: capacity-32
state is 6,952 B and the caller-owned pool 15,360 B (capacity-64 state
10,664 B); even the worst combination is ~26 KiB, far inside the RP2350's
520 KiB SRAM, so the task's stop condition (cap-32 state must fit) does not
trigger.
