# WPU Persistent Resource Handle Store — GH #102 Slice 1 (A2-4167)

**Status:** Slice 1 HOST-qualified pure-C Core-0 resource store in
`firmware/wpu-rp2350/`. **Nothing flashed; no hardware or MAME run was
performed; 0 guest 65C02/kernel bytes changed.** This slice deliberately
does **not** wire Slot-1 opcodes or change `src/wpu_rt_fast.c` /
`include/wpu_a2pico2_slot1_fast.h`; that is Slice 2 once this store lands.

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

## Core-1 Isolation & Slice 2 Boundary

This slice adds no Slot-1 protocol opcodes, no `CAPS` bit, and no
Core-1 code. `src/wpu_rt_fast.c` and `include/wpu_a2pico2_slot1_fast.h`
are untouched by the strict file-disjoint guard; Slice 2 can wire a
Core-0 resource opcode bridge with a statically allocated
`wpu_res_store_t` and backing pool while leaving the Core-1 bus/ISR/PIO
path unchanged. The module uses only `<string.h>` and is compiled with
`-std=c11 -O2 -Wall -Wextra -Werror -pedantic` on HOST and Cortex-M33
(`-mcpu=cortex-m33 -mthumb -Os`) with zero warnings.

## HOST Verification (A2-4167)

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
  `apps/maux/`, or `wpu_rt_fast.*` files changed.
