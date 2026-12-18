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

## 7. Scaling sweep (A2-1667)

`make -C firmware/wpu-e2e bench` sweeps the matched workload across
sizes; the predictive mode is measured on three access shapes while the
software and reactive baselines run the full buffer:

| size | SW cycles | reactive | predictive | strided pred. | hazard pred. | pred hits | strided classified |
|---:|---:|---:|---:|---:|---:|---:|---:|
| 256 B | 101,494 | 11,353 | 10,361 | 1,713 | 10,367 | 0 | 23 |
| 512 B | 203,525 | 22,629 | 20,613 | 3,313 | 20,619 | 0 | 55 |
| 1 KiB | 406,223 | 45,181 | 41,117 | 6,513 | 41,123 | 1 | 119 |
| 4 KiB | 1,622,876 | 180,493 | 164,141 | 25,725 | 164,147 | 7 | 503 |
| 16 KiB | 6,483,629 | 721,741 | 656,237 | 102,573 | 656,243 | 7 | 2,039 |

Affine slopes (cycles/byte + fixed) over the sweep: **software
395.72 + 190**, **reactive 44.05 + 77**, **predictive 40.05 + 109**.
Break-even predictive vs software ≈ **0 B** (it wins at every measured
size), predictive vs reactive **N\* = 8.0 B** — the predictive path only
needs the scan the application was doing anyway. Strided scans classify
per element (no block lookahead), so their guest cost is the scan alone
(1,713 cycles at 256 B ≈ 6.7 cycles/byte at stride 8); the hazard shape
stays within ~6 cycles of the clean run (recompute is host-side) and
leaves `stale = 0`. The worker queue depth (8) caps how far ahead the
16 KiB run can speculate, which is why the hit count saturates at 7.

## 8. Adversarial coherence fuzzing (A2-1667)

`make -C firmware/wpu-e2e fuzz` runs a seeded (0xA21667) deterministic
suite of **12,000 sequences / 11,239,604 events**: sequential and
jumped reads, watched and unwatched writes, `$C073` bank switches, IRQ
vector fetches, MMIO resets and worker pumps, followed by a clean scan
and up to three block-aligned demands per sequence:

```
fuzz: sequences=12000 events=11239604 demands=24075 hits=1859
      misses=22216 serve_mismatches=0 verify_fails=0
```

Every served digest was additionally compared against
`wpu_pred_digest_sw()` of the **current** memory (24,075 demands,
1,859 served from the precomputed cache, 22,216 recomputed) — zero
stale serves under any interleaving. The summary is byte-identical
across runs (×2 plain + ASan/UBSan).

## 9. Portable client (`wpu_e2e_client`)

`include/wpu_e2e_client.h` + `src/wpu_e2e_client.c` give Wozix userland
a zero-heap, freestanding-safe helper:

```c
wpu_e2e_client_t c;
wpu_e2e_client_init(&c, &io);              /* probe + WOZIX override */
wpu_e2e_client_crc32(&c, addr, len, &crc); /* HW demand or SW loop */
wpu_e2e_client_crc32_buf(&c, p, len, &crc);
```

* The window op is `A0/A1 = addr, B0/B1 = len, CTRL = 0x80|0x0A`, then
  poll `STATUS.READY`; `R0..R3` is the standard IEEE reflected CRC32
  (identical to the software loop and the worker).
* Bypass: `WOZIX_NO_OFFLOAD=1` / `WOZIX_OFFLOAD=0` (exact) or an absent
  card select the software path with no window traffic; a bounded poll
  budget (`WPU_E2E_CLIENT_POLL_LIMIT`, 4096) times out into software.
* Telemetry: `hw_used`, `last_cached` (CTRL readback bit 6),
  `last_polls`, `last_status`.
* Verified by 76 host checks (probe/absent/bypass, HW-vs-SW equality
  over seven sizes, timeout fallback, bad args, recovery) and compiles
  clean with `mos-maux-clang -Oz -Wall -Wextra -Werror` for 65C02 as
  well as host `cc` (plain + ASan/UBSan).

## 10. Native Wozix CLI (`/bin/wpupred`, A2-1670)

`apps/maux/wpupred.c` (plus `apps/maux/wpupred_core.h` and the portable
`firmware/wpu-e2e/src/wpu_e2e_client.c` linked into the same image) is
the first native Wozix consumer of the end-to-end offload:

```
usage: wpupred [-h|--help] [--no-offload] [--bench [size]] [file...]

  -h, --help      this help (exit 0)
  --no-offload    force the 65C02 software path (also WOZIX_NO_OFFLOAD=1)
  --bench [size]  CRC32 a synthetic buffer (default 4096, max 8192)
  file...         CRC32 each file (standard IEEE CRC32)

Output: "<crc32>  <path>  <name>" with path hw, hw-cached or sw.
```

* Window = slot 5 `$C0D0-$C0DF` (`-DWPUPRED_WINDOW` overrides). A file
  that fits the 4 KiB staging buffer goes through the client (window
  demand when ready); a longer file streams through a running CRC32
  state in software, so every file yields the standard reflected CRC32
  regardless of path. `--bench` fills the deterministic pattern
  (seed `0xA21670`) and reports size, path, CRC, polls, cache bit and
  card presence.
* Build: **13,351 B**, `__heap_start = 0x4F93`, `__stack = 0xBF00` —
  **28,525 B** of soft-stack room; 0-warning `mos-maux-clang -Os
  -Wall -Wextra -Werror`; `check-tool-stack.py` PASS (127 tools).
* Host suite `scripts/test-wpupred.sh` — 59 checks plain + ASan/UBSan:
  CLI parsing (help, bench size bounds, bad flags, too many files), the
  bench pattern, whole- and multi-chunk files, hardware-vs-software
  equality (identity vector `123456789` -> `0xCBF43926`), and the
  bypass / absent-card / poll-timeout fallbacks.

## 11. RamWorks multi-bank coherence (A2-1670)

`firmware/wpu-e2e/test/test_wpu_e2e_multibank.c` (`make -C
firmware/wpu-e2e multibank`) drives banks 0..3 through tracked `$C073`
writes and 512-byte sequential scans, with an independent
`wpu_pred_digest_sw()` oracle of the current bank memory:

* the cache is **bank-tagged**: a bank-1 demand never hits a bank-0
  entry, even while bank 0 is selected (same address, different bank);
* a watched write in bank B changes only bank B's current value; a
  demand for bank A still matches A's untouched memory after B's write;
* a `$C073` switch invalidates every prediction (epoch bump), and the
  next demand recomputes correctly;
* `$C073` values mask to `WPU_PRED_MAX_BANKS` (bank 7 -> bank 3), and
  the masked bank's data is what a demand returns;
* interleaved scans across all four banks keep each bank's digest
  distinct: **63 checks, `serve_mismatches == 0`**, reproducible x2
  plain + ASan/UBSan.

## 12. Multi-window chained CRC32 (A2-1685)

The window demand is now *seeded*: op **0x0B** carries the running digest
in R0..R3 (written by the guest before the CTRL strobe) and returns the
new running digest in R0..R3. On the wire it is
`crc32(seed, buf, len)` with the zlib convention (0 = fresh), so a
stream of windows chains into one IEEE CRC32 without the guest ever
doing CRC math:

* `wpu_e2e_client_crc32_seeded()` / `..._buf_seeded()` use the window
  when ready (op 0x0B) and otherwise the seeded software recurrence
  `seed ^ 0xFFFFFFFF -> byte loop -> ^ 0xFFFFFFFF`;
* the simulator device answers op 0x0B by combining the coherent
  per-window digests from the predictor cache
  (`wpu_snoop_crc32_combine`) starting from the guest's seed, so a
  precomputed window serves the chained demand and a miss recomputes
  from current memory;
* the worker policy is the same one `wpu_e2e_bridge_crc32()` uses;
  `test_wpu_e2e_bridge.c` now proves eight 4 KiB windows chained with
  at least seven served from prefetch and `serve_mismatches == 0`.

The matched 65C02 A/B (`make -C firmware/wpu-e2e bench`, vrEmu6502 +
a2emu65 cross-check, reproducible x2 plain + ASan/UBSan) scans each
4 KiB window (which makes the observer speculate the NEXT window) and
demands its seeded digest:

| size | software cycles | multi-window cycles | speedup | hits | misses | stale | oracle |
|---:|---:|---:|---:|---:|---:|---:|:--|
| 4 KiB | 1,622,876 | 164,217 | 9.883x | 0 | 1 | 0 | match |
| 8 KiB | 3,243,127 | 328,402 | 9.875x | 1 | 1 | 0 | match |
| 16 KiB | 6,483,629 | 660,867 | 9.811x | 3 | 1 | 0 | match |
| 32 KiB | 12,962,432 | 1,317,607 | 9.838x | 7 | 1 | 0 | match |

The first window of a stream is always the one miss (only NEXT blocks
are speculated); every later window is served from the precomputed
digest, and every value equals `wpu_pred_digest_sw()` of current memory.
The a2emu65 cross-check runs the software image on both engines and
agrees exactly (1 KiB: 406,223 = 406,223 cycles).

`/bin/wpupred` now streams files and `--bench` buffers in these 4 KiB
windows: the guest touches a window (cheap app-side reads that drive
the observer) and then demands its seeded digest with the running seed.
Build: **14,453 B**, `__heap_start = 0x83E0` -> **15,136 B** of
soft-stack room; 0-warning `mos-maux-clang -Os -Wall -Wextra -Werror`;
89 host checks (multi-window files up to 40 KB, chained-seed parity
against the one-shot IEEE CRC32, bypass/absent/timeout fallbacks).

## 13. Evidence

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
