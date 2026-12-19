# `wpu-predictor` — fixed-memory C99 predictor & demand-time validator (A2-1869)

Static-allocation C99 implementation of the A2-1864 masked-feature
service-chain predictor and validator (GitHub `#20` phases 2-3).  It is a
faithful port of `scripts/wpu-predictor-masked-replay.py` for the held-out
families (including the A2-1873 bursty contention family), the adversarial
ticket classes, the capacity/eviction sweep (`none`/`lru`/`decay`/
`pinned-lru`), queue admission control (`refuse`/`replace`), the `.a2tr`
passive-bus ingestion bridge and the projected measured corpus;
`scripts/test-a21869-parity.py` proves **bit-for-bit parity** (76 replay
runs + 5 `.a2tr` decode summaries, plain and ASan/UBSan builds).  A2-1876
adds the bus-only descriptor/readback protocol decode and the deterministic
held-out captures (`scripts/a21876-phase4.py --gen DIR`).

**HOST / MODEL only.**  This is an offline model of an RP2350/FPGA-side
observer + predictor.  It performs no hardware I/O, no DMA, no unsolicited
Apple II memory writes, and no dynamic allocation (`malloc` is never
called).  All cycle numbers are model results, never `PHYSICAL`.

## Build & run

```sh
make                     # build/wpu_predictor, build/test_wpu_predictor
make test                # C99 unit + deterministic fuzz suite
build/wpu_predictor --footprint          # exact sizeof()/state-byte report
build/wpu_predictor --sweep DIR/traces   # RAM/eviction/topk/cancel sweep
build/wpu_predictor --parity DIR         # read DIR/runs.txt + traces/
python3 -I -B scripts/test-a21869-parity.py   # differential + sanitizers
make crosscheck          # Cortex-M33 freestanding check (SKIP w/o toolchain)
```

`--parity DIR` reads the run matrix and projected corpus traces written by
`python3 scripts/wpu-predictor-masked-replay.py --parity --parity-out DIR`
and prints one line per run in the same canonical format the reference
prints to `DIR/parity-py.txt`.

## Design

* **Feature masking.** Every event passes `wp_feature_observable()`; the
  only visible kinds are the marker/bus/`slot_submit` classes, and
  `WP_K_FORBIDDEN` (plus any unknown kind) fails closed.  Observation mode
  additionally drops all explicit `marker` hints (transparent bus-only tap,
  A2-1827 physical layer).
* **Transition table.** One flat array of context entries
  (`wp_entry tbl[64]`), orders 1..3, exact Python-compatible symbol
  ordering, `theta_q8` fixed-point confidence
  (`count*256/total >= theta_q8`), top-K first-hop candidates with the
  reference rollout.
* **Roles.** Role-abstracted symbols use a `'\x01'`-prefixed interned id;
  the concrete content binding is a small role→content table.
* **Validation.** `wp_validate_ticket()` checks identity
  (`service,content,size,context`), ownership (`crc32/read→wpu0`,
  `sha256→cogs0`, `copy→dma0`) and input generation/freshness (recorded at
  worker start) at demand time.  Refusals are charged as mispredictions and
  the demand falls back; confidence never bypasses validation.
* **Costs.** Exactly the A2-1864 model: submit 50, readback 70, speculative
  marker 10, per-service serve/exec rates, and an optional
  `cancel_cycles` abort cost charged for validation refusals and flushed
  speculations.

## Static memory (MODEL: x86-64 gcc `sizeof`; no pointers in the tables)

| item | bytes |
|---|---:|
| `wp_sym` | 8 |
| `wp_dist` | 82 |
| `wp_entry` (one context) | 116 |
| `wp_spec` (queue slot) | 56 |
| `wp_step` (trace step) | 32 |
| `wp_state` at capacity 16 / 32 / 64 | 5,096 / 6,952 / 10,664 |
| interned string pool (tool-side) | 15,360 |

The predictor state contains no pointers and no dynamic allocation, so the
Cortex-M33 sizes match modulo ABI padding.
