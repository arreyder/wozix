# WPU Persistent Resource Handle Store — GH #102 Slices 1 & 2 (A2-4167 / A2-4180)

**Status:** Slice 1 pure-C Core-0 resource store and Slice 2 Slot-1
`wpu_rt_fast` wire bridge (`0x1C..0x22`, CAPS bit 7
`WPU_S1F_CAP_RES_HANDLES`) are HOST-qualified in
`firmware/wpu-rp2350/`. **Nothing flashed; no hardware or MAME run was
performed; 0 guest 65C02/kernel/SDK bytes changed.** Slice 1 added the
store (`include/wpu_res_store.h`, `src/wpu_res_store.c`); Slice 2 wires
it into `include/wpu_a2pico2_slot1_fast.h`, `src/wpu_rt_fast.c`,
`src/wpu_a2pico2_slot1_fast.c` and `tests/test_wpu_rt_fast.c`.

## Purpose & Arena Separation

`wpu_rt_fast.c` keeps per-`EXEC` VM scratch state in its cleared arena.
Persistent resources (for example uploaded meshes/buffers for later
`EXEC` calls) must survive that clearing without aliasing it. The store
uses only:

- caller-owned backing bytes passed to
  `wpu_res_store_init(store, pool_buf, pool_bytes, cfg)` (8-byte-aligned,
  length a nonzero multiple of 8 bytes, at most `WPU_RES_MAX_POOL_BYTES`
  = 64 KiB), and
- fixed-size metadata inside `wpu_res_store_t`
  (`16` slots, `4` owner records, counters).

No `malloc`, no POSIX/stdio, no globals, no VM-arena pointers. All APIs
are Core-0 only and single-threaded; Core 1 never calls them.

## Public Surface

Header: `firmware/wpu-rp2350/include/wpu_res_store.h`.
Source: `firmware/wpu-rp2350/src/wpu_res_store.c`.
Tests: `firmware/wpu-rp2350/tests/test_wpu_res_store.c`.

- `wpu_res_store_init` / `wpu_res_config_default` / `wpu_res_stats` /
  `wpu_res_owner_stats`
- `wpu_res_alloc` / `wpu_res_write` / `wpu_res_read` / `wpu_res_peek_ro` /
  `wpu_res_free`
- `wpu_res_begin_op` / `wpu_res_end_op` / `wpu_res_cancel_op` /
  `wpu_res_cancel_owner`
- `wpu_res_reap_owner` / `wpu_res_reset_all`

### Configurable Quotas (RP2350 Defaults)

| Limit | Default macro | Default |
|---|---|---:|
| Global handles | `WPU_RES_DEFAULT_MAX_HANDLES` | 16 (hard max 16) |
| Owner records | `WPU_RES_DEFAULT_MAX_OWNERS` | 4 (hard max 4) |
| Pool bytes / cap | `WPU_RES_DEFAULT_MAX_POOL_BYTES` | 64 KiB |
| Per-owner bytes | `WPU_RES_DEFAULT_MAX_OWNER_BYTES` | 16 KiB |
| Per-owner handles | `WPU_RES_DEFAULT_MAX_OWNER_HANDLES` | 8 |
| Single allocation | `WPU_RES_DEFAULT_MAX_ALLOC_BYTES` | 16 KiB |

`pool_cap_bytes = min(pool_bytes, cfg.max_pool_bytes)`; bytes above the
cap are scrubbed at init and never touched. `PARAM` covers NULL/zero
owner/handle/size and malformed alignment/config. `TOO_BIG` means the
requested single allocation exceeds `max_alloc_bytes`, `max_owner_bytes`,
or the effective pool cap. `FULL` means the request fits those ceilings
but current handle slots, owner records, owner bytes, or global pool
bytes are exhausted. Failures never write the caller's handle output or
mutate pool/slot/owner state.

## Opaque Generation-Tagged Handles

```
bits  0..3   slot_idx   (4 bits, 0..15)
bits  4..15  epoch      (12 bits, nonzero, reset epoch)
bits 16..31  generation (16 bits, nonzero, per-slot allocation counter)
```

`handle == 0` is reserved invalid (`PARAM`). `reset_all()` advances the
global epoch (`0xFFF -> 1`, skipping zero); each allocation advances the
slot generation (`0xFFFF -> 1`, skipping zero). A handle is accepted
only when epoch matches the store, the slot is active, the slot
generation matches, and `owner_id` matches. Stale/freed/reused/reaped/
reset handles return `STALE`; a current handle accessed by a different
owner returns `OWNER` without touching any state or bytes.

## Bounded Access & Volatile Scrub / Compaction Proof

- `wpu_res_write()` copy-in and `wpu_res_read()` copy-out both validate
  `off > size || len > size - off` in `size_t` before any copy, so
  `SIZE_MAX`/`UINT32_MAX` offset+len wrap cannot pass. `dst`/pool stay
  untouched on every error and on cancelled ops.
- `wpu_res_peek_ro()` returns `const uint8_t *` plus length only while
  the handle is valid, uncancelled, and until the next mutating call;
  errors clear pointer/length outputs.
- Allocation appends at `used_bytes` (compaction leaves zero gaps).
- Free/reap volatile-scrubs each removed payload, clears slot metadata
  (preserving only the monotonic generation), compacts live payloads
  toward offset 0 in ascending-offset order, and volatile-scrubs the
  vacated high-tail bytes. `reset_all()` volatile-scrubs the entire
  caller backing buffer (including bytes above the configured cap).
- Invariant: `pool[used_bytes .. pool_bytes)` is always zero. Therefore
  repeated alloc/free/reap cycles recover 100% of usable capacity with
  zero external fragmentation and zero freed-byte remanence. Tests
  inspect the raw backing array byte-for-byte after free, partial/full
  reap, and reset_all, plus 100 compaction cycles and an 800-iteration
  randomized multi-owner stress run (asserts `>= 500` operations and
  full-pool refill after draining).

## Operation / Cancellation State

- `begin_op(store, owner, handle)` marks one active op; a second begin
  on the same handle is `BUSY`.
- `cancel_op` cancels one active op; `cancel_owner` cancels every
  active op of an owner (returns `OWNER` if that owner owns no tracked
  resources). Cancellation marks only in-flight ops; non-op handles of
  the owner remain usable.
- While an op is active and cancelled, read/write/peek fail
  `CANCELLED` without touching data or outputs.
- `end_op` clears the op/cancellation state and returns `CANCELLED` if
  it had been cancelled, else `OK`; a second end/cancel is `BAD_STATE`.
  After clearing, the handle is usable again.
- `free` or `reap_owner` during an active op aborts the op, scrubs the
  payload, and invalidates the handle (`end_op` -> `STALE`).

## Slice 2 Wire Protocol (A2-4180, GH #102)

`wpu_a2pico2_slot1_fast.h` adds capability bit 7
`WPU_S1F_CAP_RES_HANDLES = 0x80` (bits 0..6 were already used in ABI
v1.0; older clients ignore unknown CAPS bits). `wpu_rt_fast_caps()` and
`wpu_a2pico2_slot1_fast_caps()` advertise it together with bit 5 only
when the dynamic runtime is linked (`WPU_S1F_CAPS_RUNTIME` includes
both bits). `RT_INFO` feature flags stay `0x07` for compatibility.

### Opcodes (Core-0 executed through the existing FIFO/OP/IN_LEN/STATUS plane)

All multi-byte fields are little-endian. Payloads live in the existing
4096 B staged input bank; outputs use the existing `rt_out` / FIFO
drain path (`OUT_LEN`/$E-$F) gated by `result_gen`.

| Opcode | Name | Input payload | On success |
|---:|---|---|---|
| `0x1C` | `WPU_S1F_OP_RES_ALLOC` | `[owner:u32, size:u32, kind_tag:u32]` (12 B) | `RESULT = handle` (nonzero opaque epoch+gen+slot) |
| `0x1D` | `WPU_S1F_OP_RES_WRITE` | `[owner:u32, handle:u32, offset:u32, data:N]` (12+N B, N <= 4084) | `RESULT = N` bytes written |
| `0x1E` | `WPU_S1F_OP_RES_READ` | `[owner:u32, handle:u32, offset:u32, len:u32]` (16 B) | copies `len` bytes into `rt_out`; `OUT_LEN = len`, `RESULT = len` |
| `0x1F` | `WPU_S1F_OP_RES_FREE` | `[owner:u32, handle:u32]` (8 B) | `RESULT = 0` (slot invalidated, payload scrubbed/compacted) |
| `0x20` | `WPU_S1F_OP_RES_REAP` | `[owner:u32]` (4 B) | `OUT_LEN = 8` LE `[handles:u32, bytes:u32]`; `RESULT = (handles << 16) | (bytes & 0xFFFF)` |
| `0x21` | `WPU_S1F_OP_RES_CANCEL` | `[owner:u32]` (4 B) | calls `wpu_res_cancel_owner()`; `RESULT = cancelled_count` |
| `0x22` | `WPU_S1F_OP_RES_INFO` | `[owner:u32]` (4 B; `0` = global) | `OUT_LEN = 32`, `RESULT = 32`; 8-word LE stats payload |

Opcodes `0x23..0x2F` remain reserved and fail closed `UNSUPPORTED`;
legacy gaps `0x09..0x0F` keep the frozen `NO_OP` behavior.

`RES_INFO` 32-byte payload (8 x u32 LE):

| Word | Offset | Field |
|---:|---:|---|
| 0 | +0 | `epoch` (store reset epoch) |
| 1 | +4 | `active_handles` (global) |
| 2 | +8 | `used_bytes` (global) |
| 3 | +12 | `pool_cap_bytes` (16384) |
| 4 | +16 | `active_owners` (global) |
| 5 | +20 | queried `owner_id` (0 = global query) |
| 6 | +24 | owner handles (0 when querying global/absent) |
| 7 | +28 | owner used bytes (0 when querying global/absent) |

`RES_READ` is bounded by the 4096 B `rt_out` capacity: a requested
`len > WPU_RT_MAX_OUTPUT_BYTES` fails `RES_TOO_BIG` before touching the
store. `RES_WRITE` payload bytes are bounded by the existing FIFO
staging ceiling (12 + N <= 4096; N <= 4084). An oversized staged frame
(IN_LEN > 4096) fails the existing `WPU_S1F_ERR_TOO_BIG` (3) at START
without invoking the store or mutating any handle. Malformed frame
lengths for `0x1C..0x22` fail `RES_PARAM`.

### Error Mapping (`wpu_res_status_t` -> STATUS code 23..31)

Existing runtime codes 0..22 are untouched. The nine new codes fill the
remaining 5-bit STATUS code space; on any `RES_*` error `RESULT`
carries the raw `wpu_res_status_t` value as secondary detail.

| `wpu_res_status_t` | Value | `WPU_RT_ERR_*` | Code |
|---|---:|---|---:|
| `WPU_RES_OK` | 0 | `WPU_S1F_ERR_OK` | 0 |
| `WPU_RES_ERR_PARAM` | 1 | `WPU_RT_ERR_RES_PARAM` (`WPU_S1F_RT_ERR_PARAM`/`..._RES_PARAM`) | 23 |
| `WPU_RES_ERR_TOO_BIG` | 2 | `WPU_RT_ERR_RES_TOO_BIG` | 24 |
| `WPU_RES_ERR_FULL` | 3 | `WPU_RT_ERR_RES_FULL` | 25 |
| `WPU_RES_ERR_STALE` | 4 | `WPU_RT_ERR_RES_STALE` | 26 |
| `WPU_RES_ERR_OWNER` | 5 | `WPU_RT_ERR_RES_OWNER` | 27 |
| `WPU_RES_ERR_RANGE` | 6 | `WPU_RT_ERR_RES_BOUNDS` | 28 |
| `WPU_RES_ERR_BAD_STATE` | 7 | `WPU_RT_ERR_RES_BAD_STATE` | 29 |
| `WPU_RES_ERR_BUSY` | 8 | `WPU_RT_ERR_RES_BUSY` | 30 |
| `WPU_RES_ERR_CANCELLED` | 9 | `WPU_RT_ERR_RES_CANCELLED` | 31 |

`RES_CANCEL` returns the count of newly cancelled in-flight ops (delta
of the owner's `cancelled_ops` across `wpu_res_cancel_owner()`). In the
synchronous wire model each `RES_WRITE`/`RES_READ` completes inside one
Core-0 job and does not hold an open `begin_op` across commands, so a
present owner normally reports `0`; an owner with no tracked resources
fails `RES_OWNER`. `RES_REAP` is idempotent (`0/0`) for an absent
owner.

## Core-1 Isolation, Reset/Cancel Invariants & Arena Separation

- **Core-1 untouched:** `src/wpu_a2pico2_slot1_fast.c` changes are
  limited to opcode classification (`s1f_is_rt_op` 0x10..0x22 and the
  0x23..0x2F reserved guard) and preserving the store epoch hint across
  `wpu_a2pico2_slot1_fast_reset()`. All `wpu_res_store` calls run
  strictly on Core 0 inside `wpu_rt_fast_exec()` / command dispatch;
  the Core-1 bus ISR/loop and PIO paths are unchanged (no locks, no
  callbacks on Core 1).
- **VM arena clearing preserved:** `RT_EXEC`, `RT_EXEC_BEGIN`,
  `RT_EXEC_CHUNK`, `RT_EXEC_END` keep their existing `rt_arena`
  clearing. The embedded store lives in separate
  `res_store`/`res_pool` members (8-byte aligned 16 KiB pool) and never
  aliases `rt_arena`; tests poison the arena, prove the next
  `RT_EXEC_BEGIN` zeroes the module's 8192 B window, and verify
  persistent bytes survive both one-shot and streaming VM invocations.
- **CTRL.RESET / full runtime reset:** Core-0 reset reconciliation
  (`wpu_rt_fast_on_reset()`, the runtime reset handler invoked from
  `rt_reconcile_gens()` on `CTRL.RESET`/IRQ reset) calls
  `wpu_res_reset_all()`: global epoch bumps (skipping zero), all
  slots/owners/ops clear, and every pool byte is volatile-scrubbed to
  zero. `wpu_a2pico2_slot1_fast_reset()` (full struct reset) preserves
  the prior epoch in `res_reset_epoch_hint`, zeroes the struct, and the
  next Core-0 store init adopts the successor epoch and volatile-scrubs
  the pool. Pre-reset handles fail `RES_STALE` and `RES_INFO` reports
  zero handles/bytes with the advanced epoch.
- **CTRL.CANCEL / RT_CANCEL / idle CLEAR:** abort only the in-flight
  job/session (`wpu_rt_fast_idle_cleanup()` clears load/session/output)
  and preserve published modules plus all owners' persistent handles.
  A staged `RES_WRITE` cancelled before the worker runs never executes
  (verified through the real register/FIFO interface).
- **Fail closed:** malformed frame lengths, oversize read windows,
  oversize staged writes, quota exhaustion, range overflow and
  cross-owner accesses leave active handles, bytes and modules intact.

## SRAM Footprint (Cortex-M33 `-Os`, crosscheck)

`wpu_a2pico2_slot1_fast_t` grows from **95,264 B** to **112,192 B**
(**+16,928 B**: 16,384 B pool + 544 B store metadata/epoch hint/
alignment). On RP2350B 520 KiB SRAM (532,480 B) that leaves **420,288 B**
before other statics/stack. `make -C firmware/wpu-rp2350 crosscheck`
(24 objects, 0 warnings, `-mcpu=cortex-m33 -mthumb -Os`):
`.text 25,194 -> 26,060 B (+866)`, `.rodata 1,637 -> 1,647 B (+10)`,
`.data 0 B`, `.bss 36,904 B (unchanged)` in the partial-linked
`libwpu-rp2350.o`. Stack usage (`-fstack-usage`): `wpu_rt_fast_exec`
192 B (was 104 B; includes inlined `rt_res_op`), `rt_res_ensure` 40 B,
`rt_run_vm` 1088 B unchanged max; `wpu_res_store.c` max 56 B. The
embedded pool lives in the `g_fast` `.bss` instance
(`pico/main_a2pico2_slot1.c`), not in a global.

## HOST Verification (A2-4180)

- `A2_MAKE_JOBS=4 make -C firmware/wpu-rp2350 -j4 test` (plain +
  ASan/UBSan, 0 failures, 0 warnings): `test_wpu_rt_fast: 15130 checks,
  0 failures` in both builds (14,650 existing checks preserved + 480
  new Slice-2 checks); `test_wpu_a2pico2_slot1_fast: 2226 checks, 0
  failures`; `test_wpu_res_store: 4126 checks, 0 failures`; all other
  suites unchanged and passing.
- New `tests/test_wpu_rt_fast.c` cases through the real `$C090`
  register/FIFO interface: CAPS bit 7 + `RES_INFO` global/owner stats;
  `ALLOC -> multi-chunk WRITE -> RT_EXEC/EXEC_CHUNK` arena-clear proof
  -> `READ` round-trip; stale after FREE/REAP/`CTRL.RESET`/full struct
  reset + pool scrub; cross-owner WRITE/READ/FREE `OWNER` with bytes
  untouched; quota `FULL` (handles, pool, owners), `TOO_BIG`, offset/
  length overflow `BOUNDS`, malformed frame length `PARAM`, `OUTLEN`
  4096 cap; oversize staged write fail-closed; `RES_CANCEL` +
  `RES_REAP` process-death cleanup reclaiming 100% handles/pool bytes
  and preserving unrelated owners; `CTRL.CANCEL` in-flight abort,
  `RT_CANCEL`/idle `CLEAR` preserving handles and modules.
- HOST only; no MAME, no hardware, no flashing, 0 guest 65C02/kernel/
  SDK bytes changed.

## HOST Verification (A2-4167, Slice 1)

- `A2_MAKE_JOBS=4 make -C firmware/wpu-rp2350 -j4 test` (plain +
  ASan/UBSan): all suites pass; new `test_wpu_res_store: 4126 checks,
  0 failures` in both plain and sanitizer builds.
- `make -C firmware/wpu-rp2350 crosscheck`: `24 objects compiled, 0
  warnings (-mcpu=cortex-m33 -mthumb -Os)` (full .uf2 link remains
  `WPU-PICO-SKIP` because `PICO_SDK_PATH` is unset).
- Explicit `arm-none-eabi-gcc -mcpu=cortex-m33 -mthumb -Os -std=c11
  -Wall -Wextra -Werror -pedantic -fstack-usage` compile of
  `src/wpu_res_store.c`: 0 warnings; `.text` 2602 B, `data` 0 B, `bss`
  0 B; maximum stack usage 56 B (`wpu_res_free` and
  `wpu_res_reap_owner`), next 48 B.
- No binaries, guest/kernel files, `os/maux/`, `sdk/maux/`,
  `apps/maux/` files changed; Slice 2 files were added separately by
  A2-4180.
