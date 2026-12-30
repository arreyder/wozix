# WPU P2 — Validated Predictive Service-Chain Coordinator (A2-3867)

Status: **HOST / MODEL reference complete (`A2-3867`, refs `gh#16`/`gh#17`)**
— a fixed-memory service-chain layer that turns the A2-1869/A2-1879 GH20
predictor's anticipation tickets into **actual validated CRC-32/SHA-256
results** executed by the real Slot-1 fast-plane C model, with independent
demand-time identity/owner/generation/readiness checks and fail-closed
recompute.  **0 `os/` bytes, 0 shipped binaries changed, 0 MAME boots, no
card flashing, no `/dev/ttyUSB0`**; every number below is a HOST model
result, not an EMU, CROSS-BUILD or PHYSICAL measurement.

## 1. Gap addressed

The A2-1869 predictor core and A2-1879/A2-1888 GH20 firmware port produce
anticipation **tickets** and decide whether a demand is answered from a
ready ticket.  They do not produce service bytes, and the port's start gate
only starts a newly predicted ticket when the triggering event has the same
content id (or a shadow match).  A multi-stage chain on distinct buffers
therefore predicts the next service but leaves its ticket unstarted until
demand, while the A2-3706 Slot-1 streaming path proves the real fast-plane
model computes exact digests in 512-byte streaming chunks.

This change adds the missing bridge (`wpu_predict_chain.[ch]`) without
editing any frozen predictor/port file:

1. feed only masked observable events (`submit` descriptors, watched-window
   bus cycles, demand readbacks and explicit content-write generations)
   into `wpu_gh20_t`;
2. on ticket admission for a registered content buffer, start the pending
   GH20 ticket using the model's worker-execution time (CRC-32 2 cyc/B,
   SHA-256 4 cyc/B) and precompute its result through the actual
   `wpu_a2pico2_slot1_fast` register model (INIT/UPDATE/FINAL streaming,
   512 B chunks, works past the 4 KiB staged cap);
3. at demand, validate **identity, owner, generation and readiness** against
   both the live predictor ticket and the prepared result.  A valid hit
   returns the precomputed bytes; any mismatch or missing condition fails
   closed and recomputes from the current buffer.

The frozen A2-1869 core (`tools/wpu-predictor/wpu_predictor.c`) and the
A2-1879/A2-1888 port (`firmware/wpu-rp2350/wpu_gh20_predict.[ch]`,
`wpu_firmware.c`) are untouched.  The coordinator's `predictor_disagreements`
counter asserts that its independent serve/no-serve decision matches the
GH20 core's `accepted` decision on every supported demand in the test
matrix (0 disagreements).

## 2. Module and API

Files:

| file | role |
|---|---|
| `firmware/wpu-rp2350/wpu_predict_chain.h` | public static context/API, fail-closed return codes |
| `firmware/wpu-rp2350/wpu_predict_chain.c` | pending-ticket sync, fast-plane service execution, validation and stats |
| `firmware/wpu-rp2350/test/wpu_predict_chain_host_test.c` | 254-check host unit/differential suite + oracle emission |
| `scripts/host-tests.d/test-a2-3867-wpu-predict-service-chain.py` | HOST drop-in: plain x2 + ASan/UBSan x2, Python zlib/hashlib oracle |

Context is caller-owned and fully static (`WPC_MAX_CONTENTS=8`,
`WPC_MAX_SPECS=WP_QUEUE_DEPTH=8`, no heap).  `wpc_init()` uses the same
production GH20 settings as the firmware glue (capacity 32, pinned-LRU,
refuse-on-full).  Event flow:

```text
wpc_bind_content(hash, bytes, len)
    -> wpc_submit(op, role, hash, size, delta)  // GH20 observe/speculate
         -> start pending ticket (GH20 exec time) + compute real result
    -> wpc_note_bus(addr, data, is_read, delta) // masked bus observation
    -> wpc_note_content_write(hash)             // generation bump + invalidate
    -> wpc_demand(op, role, hash, size, delta)  // validate -> serve or recompute
    -> wpc_flush() / wpc_reset_stats()
```

Supported services are `WPU_GH20_OP_CRC32` and `WPU_GH20_OP_SHA256`.
`WPU_GH20_OP_COPY` returns `WPC_ERR_UNSUPPORTED` fail-closed without
touching predictor demand state.  Missing content returns
`WPC_ERR_NO_CONTENT`; size `0`, above the registered buffer, or above
`INT16_MAX` (the predictor's `wp_spec.size` width) returns `WPC_ERR_SIZE`
before touching predictor state.

### 2.1 Validation contract

A demand is served from prepared bytes only when all of the following hold:

- a non-rejected pending GH20 ticket matches `(service, content, context,
  size)`;
- the ticket owner equals `wp_owner_of(service)` and the prepared result
  owner equals the ticket owner;
- ticket generation, prepared generation and the content mirror generation
  all equal the live predictor generation (`gh20.st.gen[content_pool]`)
  for that content;
- the ticket has started and `ticket.end <= model_time + demand_delta` (plus
  prepared `ready_at <= model_time + demand_delta`), so a direct
  `submit -> demand` transition whose elapsed `delta` covers the worker
  execution time is ready;
- prepared identity fields and result length (`4` for CRC-32, `32` for
  SHA-256) match before any `memcpy`.

Any failure increments the specific rejection counter (`stale_rejects`,
`owner_rejects`, `identity_misses`, `prep_missing`, `not_ready`), discards
the prepared entry as wasted, computes the real result reactively from the
current buffer, and forwards the demand to GH20.  Wrong-owner or stale
tickets never start or publish speculative results.  The pending-ticket
sync prepares and runs the real backend service before mutating a ticket's
`has_start`/`start`/`end` or publishing a prepared slot, so a backend
failure leaves the GH20 ticket unstarted and falls back via
`prep_missing`.  When a validated result is served, the demand event is
presented to GH20 at the same `model_time + demand_delta` demand clock
(the elapsed delta is restored afterward so GH20's readback charge is not
double-counted), keeping `predictor_disagreements` a strict
`served != GH20 accepted` check.

## 3. Host evidence (A2-3867)

Command:

```sh
python3 -I -B scripts/host-tests.d/test-a2-3867-wpu-predict-service-chain.py
```

Result: **PASS** — plain `-O2` x2 and ASan/UBSan x2 (`-std=c11 -Wall
-Wextra -Werror -pedantic`, `-DWPU_GH20_PREDICT=1`), byte-identical output
across all four runs, **254 checks / 0 failures**, **34 independent oracle
vectors** (32 `ORACLE` data-derived results + 2 known `"123456789"`
vectors) checked with Python `zlib.crc32` / `hashlib.sha256`.

Host default-context footprint (64-entry predictor core, reported by the
test): `wpu_predict_chain_t` = **35,448 B** (`gh20` 26,056 B, `fast` 8,608
B, content/spec tables remainder); this is a HOST model footprint, not a
target `WP_MAX_CAPACITY=32`/`WP_STR_LEN=16` CROSS-BUILD claim.

### 3.1 Clean service-chain serving

Warm-submit training, then a measured 4-stage chain on distinct buffers:
`CRC32(256 B) -> SHA256(128 B) -> CRC32(512 B) -> SHA256(64 B)`, with
3,000-cycle submits and 1,000-cycle demands:

| stage | service / bytes | served from prepared result | backend runs |
|---|---|---:|---:|
| 0 | CRC32 / 256 | no (first demand in chain) | reactive 1 |
| 1 | SHA256 / 128 | yes | prepared 1 |
| 2 | CRC32 / 512 | yes | prepared 1 |
| 3 | SHA256 / 64 | yes | prepared 1 |

Measured stats: `prepared=3 served=3 recomputed=1 early_starts=3
wasted=0 disagreements=0 predictor_specs=3 predictor_accepted=3`.
Every output digest matches both a clean-coordinator reactive run and the
independent Python oracle.

### 3.2 Streaming matrix

The fast-plane service path is exercised for lengths
`1, 55, 56, 63, 64, 65, 511, 512, 513, 4096, 4097` bytes for both CRC-32
and SHA-256 through the 512-byte INIT/UPDATE/FINAL stream, with digests
checked against Python `zlib`/`hashlib`; SHA-256 also cross-checks the
in-tree one-shot `wpu_s1f_sha256`.  Lengths above 4 KiB (4,097 B) confirm
multi-chunk streaming past the staged input cap.

### 3.3 Hazard matrix (all fail closed, exact recomputed bytes)

| hazard | expected coordinator behavior | C test assertion |
|---|---|---|
| content write after prep | invalidate prepared result, bump generation; demand recomputes new bytes | `wasted_prep >= 1`, `stale_rejects >= 1`, GH20 `ref_generation` rises, `disagreements == 0` |
| wrong-owner ticket (`WP_ADV_WRONG_OWNER`) | never start/prepare; demand rejects owner and recomputes | `prepared == 0`, `owner_rejects == 1`, GH20 `ref_owner` rises |
| identity miss (other content hash) | no matching ticket; reactive recompute | `identity_misses == 1`, `disagreements == 0` |
| size miss (128 vs pending 256) | no matching ticket; reactive recompute of prefix | `identity_misses == 2` total, exact digest |
| not-ready ticket (4,096 B SHA-256, 10 cycles after submit) | ticket exists and prepared, but `end > t + delta`; recompute | `not_ready == 1`, `wasted_prep >= 1`, `disagreements == 0` |
| direct submit→demand boundary (256 B SHA-256, 1,024-cycle exec) | `delta=1013` not ready; `delta=1024` serves prepared bytes and GH20 accepts | early `not_ready == 1`, GH20 accepted unchanged; ready `served == 1`, GH20 accepted +1, `disagreements == 0` |
| live generation drift / corrupt prepared length | read live `gen[]`; reject stale mirror and wrong result length before copy | `stale_rejects == 1`, `identity_misses == 1`, exact reactive bytes |
| failed backend preparation | do not mutate `has_start`/`start`/`end` or publish prep | ticket `has_start == 0`, `early_starts == 0`, `prep_missing == 1` |
| oversize request (`32,768 B` on a `32,768 B` buffer) | reject before int16 narrowing/predictor | `WPC_ERR_SIZE`, `gh20.specs == 0`, `gh20.demands == 0` |
| flush after prep | drop ticket/prepared result; demand recomputes | `wasted_prep >= 1`, `npending == 0`, `identity_misses >= 1` |
| COPY demand | fail closed; predictor demand state untouched | `WPC_ERR_UNSUPPORTED`, `unsupported == 1`, `gh20.demands == 0` |
| missing content / oversize size | reject before predictor | `no_content == 2` (`NO_CONTENT` + `SIZE`) |

## 4. Scope, limits and non-goals

- **HOST / MODEL only.**  Results come from the deterministic Slot-1
  fast-plane register model and host Python oracles.  No MAME run, no
  Docker, no RP2350 silicon, no Apple II bus timing, no flash, no serial
  device.
- **No guest/kernel/firmware image change.**  No `os/` or shipped 65C02
  binary changes, so shipped-binary and Bar-1 size/stack manifests are not
  applicable.  The new module is not added to CMake/Makefile firmware source
  lists (the CMake OFF/ON image inputs are unchanged); wiring it into the
  `WPU_GH20_PREDICT` firmware path is the next bench/integration step.
- **No hardcoded 65C02 kernel addresses.**  The only address-space value is
  the model's content-hash/role event id; the coordinator never reads or
  fabricates guest memory.
- **Generation contract.**  In-place caller buffer mutation must be
  announced with `wpc_note_content_write(hash)`; an unannounced mutation is
  outside the hardware-generation contract and is not claimed safe.
- **Supported services.**  COPY remains fail-closed until an actual
  A2FPGA DMA backend is coupled; CRC-32/SHA-256 use the real Slot-1
  fast-plane model.
- **No cycle-savings claim beyond the frozen GH20 model.**  The coordinator
  reuses GH20's existing cost/execution times and reports actual
  prepared/served/recomputed counts, not a new hardware speedup number.

## 5. Rejected alternatives

- **Modify the pinned A2-1869 core to start distinct-content tickets.**
  Rejected: it would invalidate the A2-1869/A2-1879/A2-1888 differential
  pins for a host-only feature.  The coordinator overlays start/prepare
  outside the frozen core and checks agreement instead.
- **Serve on predictor confidence or ticket presence alone.**  Rejected:
  confidence is not a correctness oracle; owner/generation/readiness are
  checked independently and any miss recomputes.
- **Reuse the predictor's result without actual bytes.**  Rejected: the
  point of this task is to connect tickets to real CRC-32/SHA-256 bytes
  produced by the Slot-1 streaming backend and verify them against external
  oracles.
- **CPU-PC/register-based hints.**  Rejected: only masked observable
  submit/bus/demand events and explicit write generations are consumed;
  unobservable CPU features stay excluded as in A2-1828/A2-1864/A2-1869.

## 6. References

- `docs/architecture/wpu-predictor-masked-replay.md` — A2-1828/1864/1869/1873
  model, cost table and ticket-validation contract.
- `docs/architecture/gh20-predictor-closeout.md` — A2-1879/A2-1888 firmware
  port and evidence boundaries.
- `docs/architecture/slot1-wpu-streaming-ownership.md` — Slot-1 streaming
  ownership and 512-byte chunk path.
- `firmware/wpu-rp2350/wpu_a2pico2_slot1_fast.h` — real fast-plane
  register/streaming model used as the service backend.
