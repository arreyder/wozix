# WPU P2 — End-to-End Predictive Offload (GitHub #21)

Status: **HOST vertical slice complete (`A2-1665`)** — A2FPGA passive
observer → RP2350 predictive worker → native 65C02 workload replay, with
a matched SW/reactive/predictive cycle table, hazard proofs (0 stale
serves) and the physical bring-up plan. 0 kernel/guest bytes,
0 MAME boots.

## 1. Dataflow

```
 guest 65C02 bus cycles
        │  (tap: addr, data, rw, IRQ, delta cycles)
        ▼
 A2FPGA observer            firmware/wpu-fpga: a2f_capture ring
   (a2fpga_trace format)      records = a2f_event_t (8-byte wire form)
        │  drain (observer_idle)
        ▼
 wpu_e2e_bridge             firmware/wpu-e2e: hint + coherence contract
   bank/lRU tracking           tracks $C073, filters vectors, epochs
        │  wpu_snoop_feed
        ▼
 RP2350 snoop classifier    firmware/wpu-rp2350: wpu_snoop
   SEQ/STRIDED/MMIO/burst      sustained stride-1 reads → next-block hint
        │  wpu_predict_enqueue (hint packet)
        ▼
 RP2350 worker              wpu_predict queue (8) + coherent cache (8)
   per-block digests           CRC32-local, FNV-1a, mul32(first word)
        │  wpu_predict_pump
        ▼
 demand                     wpu_predict_digest: hit (epoch+bank+addr+len
   via MMIO op 10              match) or recompute from current memory
        │  wpu_snoop_crc32_combine (adaptive: >=512 B affine combine)
        ▼
 guest MMIO readback        WPU window R0..R3, STATUS.READY
```

The bridge is the only new piece; both ends already existed (A2-1659
snoop classifier + A2-1657 predictor; A2-1559/A2-1660 capture core).

## 2. Hint packet & coherence contract

```
HINT = { generation, bank, addr, len, kind }
  generation : predictor epoch at emit time (global coherence counter)
  bank       : RamWorks bank selected by the last observed $C073 write
  addr/len   : the next block the classifier wants precomputed
  kind       : SEQ_BLOCK | STRIDED
```

* A result is served **only** on an exact `(generation, bank, addr, len)`
  match; anything else recomputes from current memory. A stale serve is
  impossible by construction.
* **Invalidations** (epoch bump + all queued/completed speculative work
  dropped): any write inside the watched window, any `$C073` write /
  bank switch, any IRQ vector fetch (`$FFFE/$FFFF` or the observed IRQ
  flag), any MMIO reset. The bridge exposes
  `wpu_e2e_bridge_invalidate()` for explicit drops.
* The observer must watch the operand window **plus** `$C073` and the
  IRQ vectors; dropped events degrade to misses, never to stale data.
* `serve_mismatches` is an always-on detector: every digest handed out
  is compared against `wpu_pred_digest_sw()` of the current bytes
  (must stay 0 across all suites).
* `WOZIX_NO_OFFLOAD=1` / `WOZIX_OFFLOAD=0` (exact values) force the
  software path through `wpu_e2e_offload_enabled()`.

## 3. Measured end-to-end replay (1 KiB workload)

`make -C firmware/wpu-e2e bench` runs a native 65C02 workload (scan the
buffer counting `$5A` matches, then checksum it) on vrEmu6502:

| mode | mechanism | cycles | speedup |
|---|---|---:|---:|
| a software | match scan + inline bitwise CRC32 | 406,223 | 1.00× |
| b reactive | scan + per-byte MMIO CRC feed + final | 45,181 | 8.99× |
| c predictive | scan (observer feeds the worker) + MMIO demand | **41,117** | **9.88×** |
| c + write hazard | watched byte overwritten before the demand | 41,123 | — |
| c + `$C073` bank hazard | bank 0 scan → switch → bank 1 scan + demand | 82,163 | — |
| c + IRQ preemption | 60 Hz-style ticks mid-scan | 42,139 | — |

All six runs produce the **identical** CRC32 `8C45F906` and match count;
`stale=0` (serve_mismatches 0) with 2 blocks served from the precomputed
cache, 6 recomputed (first-block lookahead + hazard runs). The
predictive path beats the reactive feed by ~9 % because the worker
computes from memory: the guest pays only the demand MMIO write/poll/
read (~70 cycles), not a per-byte feed store.

Latency breakdown for one demand (512 B block, host model):
observer record → classifier ≈ tens of FPGA/worker cycles (hidden under
the guest's scan); worker digest ≈ 512 bytes at the RP2350's memory
rate; guest-visible demand = 4 register stores + poll loop (~15
cycles/iteration) + 4 result loads ≈ 70–90 cycles, versus a 512-byte
reactive feed at ≈ 40 cycles/byte-store ≈ 20,000 cycles.

## 4. Resource budget

| resource | cost |
|---|---|
| 65C02 flat kernel bytes | **0** (new code is host/firmware-side) |
| A2FPGA fabric | tap/filter already budgeted by the A2-1559 trace core (2,500 LUT); the bridge adds no RTL yet |
| RP2350 SRAM (bridge + worker) | predictor queue 8×~20 B + cache 8×~20 B + snoop/bridge state ≈ **<1 KiB**, static (zero malloc) |
| host cycle cost | deterministic model; the bench runs in <1 s |

## 5. Failure & fallback modes

* **Cache miss** → recompute from current memory (bounded by block size);
  the guest still gets the right answer.
* **Invalidation/hazard** → speculative entries are dropped; the next
  demand misses and recomputes (proved: write, bank and IRQ cases).
* **Observer loss/backpressure** → hints drop (`hints_dropped_full`);
  classification resets; correctness unaffected.
* **No card / override** → `wpu_e2e_offload_enabled()` selects the
  pure-software mode (the mode-a program).
* **Worker wedged** → the demand path is synchronous recompute on the
  guest's side of the model; on target the driver polls with a timeout
  and falls back to the software routine.

## 6. Physical bring-up plan

1. **A2FPGA**: enable the capture filter for the operand window
   (`$0200-$BFFF` sub-range used by the workload), `$C073`, and
   `$FFFE/$FFFF`; route the drained hint FIFO over the card's
   observer-to-worker link (A2Pico2 slot 5).
2. **RP2350**: port `wpu_snoop`/`wpu_predict` onto the firmware build
   (they are portable C, already host-tested); add the MMIO demand op
   (10) to `wpu_firmware.c` mapping to `wpu_predict_digest` +
   `wpu_snoop_crc32_combine`.
3. **Bench**: measure the real observer→worker latency and validate the
   512 B combine threshold (`WPU_SNOOP_COMBINE_MIN_BYTES`) against the
   RP2350's actual GF(2) operator cost; flash Drive 4 and A/B
   `WOZIX_NO_OFFLOAD=1 cksum` vs the predictive path.
4. **Gates**: keep `serve_mismatches == 0` as the release invariant; any
   drive-4 regression must reproduce with `make -C firmware/wpu-e2e test`
   plus the hazard bench.

## 7. Evidence

* `firmware/wpu-e2e/include/wpu_e2e_bridge.h`, `src/wpu_e2e_bridge.c` —
  the bridge + hint/coherence contract.
* `firmware/wpu-e2e/test/test_wpu_e2e_bridge.c` — 129 checks (policy,
  classification, capture drain, hazards, chained CRC, backpressure).
* `firmware/wpu-e2e/test/bench_wpu_e2e_ab.c` + `run_wpu_e2e_bench.sh` —
  the 3-mode replay, hazard runs, cycle table, reproducible ×2 plain +
  ASan/UBSan.
* Imported RP2350 worker (verbatim from `782dfb45`, A2-1661):
  `wpu_predict`, `wpu_snoop`, `wpu_mmio`, `wpu_uov_svc`, `uov_verify`
  + their host tests (61/75/44 checks) and the A2-1661 vrEmu6502 snoop
  test (24 checks).
