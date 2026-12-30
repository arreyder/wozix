# Slot-1 WPU Streaming Ownership, Arbitration & Cancellation RFC

- **Status:** Proposed (A2-3687, 2026-12-25). Design gate for Wozix SDK /
  `sha256sum` / `crc32` streaming integration on the Slot-1 fast plane
  (`firmware/wpu-rp2350`, A2-3684 ops 3–8, CAPS `0x1F`).
- **Scope:** guest userland arbitration only. **0 kernel bytes.** No firmware
  change is required by this RFC; the double-buffering question is analysed
  separately in §9 with a No-Go recommendation.

## 1. The problem

The fast-plane register window (`$C090-$C09F`) and the firmware's two streaming
contexts (SHA-256, CRC-32, Core 0) are single global resources. Any two
processes issuing register writes concurrently will interleave FIFO bytes into
the same input bank and corrupt each other's streams. The SDK integration
must therefore guarantee, for every failure mode:

1. at most one owner streams at a time;
2. ownership is released on *every* exit path, including `SIGKILL`;
3. a reclaimed stream can never deliver the previous owner's digest;
4. any contention/timeout/death degrades to bit-identical 65C02 software
   with zero user-visible failure.

## 2. Audit of existing primitives (what actually exists)

| Primitive | State | Evidence |
|---|---|---|
| In-process txn gate `s_txn_open` | Exists, **process-local only** (`static int` in `sdk/maux/common/wpu_offload.c`). Two processes each hold their own copy — it cannot arbitrate cross-process. Kept as the inner gate. | `wpu_offload.c` `mmio_begin`/`wpu_offload_txn_begin` |
| `WPU_OFFLOAD_CONTENTION` status | Exists in the `_st` API; today only the in-process gate produces it. | `sdk/maux/include/wpu.h` |
| Lease file precedent | CoGS leases `/var/run/cogs.lck` via `open(O_CREAT\|O_EXCL)` create-or-`EBUSY`, then **closes the fd immediately** and breaks leases by unconditional `unlink` (`cogs_port_break_lease`). Adequate for CoGS because the holder re-validates the card each session; for WPU streaming the create-and-close form has no liveness signal (stale file after crash is indistinguishable from a live owner). This RFC strengthens it (§3). | `sdk/maux/common/cogs_port.c`, `cogs_port.h:27` |
| `/var/run` on tmpfs | Exists on the workstation card; file creation works (mkdir does not — A2-1492, why the CoGS lease is a file). | `cogs_port.c` comment; card check "clean /var/run" |
| FD close on process death | **Kernel-guaranteed, including `SIGKILL`:** direct patch 0056 closes all of a killed victim's fds before the parent reaps; sockets are "given back when its last descriptor closes, at `exit` included"; killed processes' pipe ends close at once. FD teardown is a kernel action, not process cooperation. | `os/maux/direct/README.md` lines 64, 212–213, 852; patch `0056` |
| `kill(pid,0)` liveness | `kill()` exists; SDK wrapper maps invalid pid (`<=0`, `>255`) and kernel `INVAL` to `ESRCH`. `kill` between users is root-only (patch 0006), so for foreign-owned leases liveness must not depend on signal permission. | `sdk/maux/common/posixproc.c:186`, README patch 0006 |
| `SYS_KSTAT` liveness | Op 2 (`maux_kstat_mask`) returns the live-slot bitmask in one call, no permission semantics; op 1 gives per-PID state. This is the permission-free liveness test. | `sdk/maux/include/kstat.h` ops 1–2 |
| `getpid()` | Exists. | `sdk/maux/include/unistd.h` |
| `signal()`/`SIGINT` | Catchable handlers exist. `SIGKILL` (9) is defined and uncatchable by construction (`signal()` refuses it). | `sdk/maux/include/signal.h`, `posixproc.c` |
| `flock`/`fcntl` locks | **Do not exist** in the SDK. Nothing to build on. | grep of `sdk/maux/include` |
| Firmware stream invalidation | `CTRL.RESET` and applied `GPIO_RESET` aborts already bump `reset_gen` and clear the Core-1 shadow (`s1f_apply_abort` → `s1f_clear_control`: `stream_op=0`); Core-0 contexts tagged with a stale `reset_gen` can never finalize. `RESULT`/`OUT_LEN` are cleared on CLEAR/RESET/START paths. | `wpu_a2pico2_slot1_fast.c` (A2-3684) |
| Software fallbacks | `wpu_sha256_sw` (SDK streaming core, `wpu_svc.c`), `apps/bench/sha/sha_opt.c` (optimized production block function; LLVM-MOS build is the production SDK compiler path), `wpu_crc32_update_sw` (bitwise; table variant measured in §8), `maux_offload_enabled()` honours `WOZIX_NO_OFFLOAD=1`. | `wpu_svc.c`, `wpu_offload.c`, `apps/bench/sha/` |

## 3. Design: fd-held lease + liveness-verified reclaim (0 kernel bytes)

One lease file for the whole fast plane: **`/var/run/wpu-stream.lck`**
(sibling of `/var/run/cogs.lck`). It covers one-shot transactions *and*
streams, because the shared resource is the register window itself, not only
the streaming contexts: two processes' FIFO writes into one bank corrupt
either mode. (Firmware-side, a one-shot during another's stream is safe —
independent contexts, A2-3684 interleave tests — but guest-side register
interleaving is not safe at any granularity.)

**Implementation status (A2-3706 / PR #112):** this PR leases the streaming
contexts only. No existing guest one-shot `_st` path reaches the Slot-1
fast-plane window: the legacy `_st` MMIO path binds only the framed
`WPU_PROFILE_MMIO_V1` ABI and refuses the fast plane as `NOT_MMIO` before
any register write. Extending this lease to a future fast-plane one-shot
`_st` entry point is deferred and tracked by GitHub issue `gh#16`; when
added it must acquire the same lease before its first FIFO/OP/START write.

### Acquire (streaming now; future one-shot `_st` paths)

```
take the sibling O_EXCL reclaim lock <lease>.rlk on EVERY acquire (fresh
and reclaim alike; busy/live/unreadable/EMPTY .rlk -> CONTENTION, because
an empty .rlk may be a live creator between create and pid write);
hold it across lease create, pid write and path readback:
fd = open(lease, O_RDWR|O_CREAT|O_EXCL, 0644)
if fd >= 0:  write(fd, "<pid>\n", ...); read the path back and require our pid;
             keep fd open for the whole hold; release .rlk
else EEXIST: under .rlk: read lease pid (unreadable = CONTENTION, never stale;
             empty = stale here only because every creator holds .rlk across
             create+write, so empty under .rlk means the creator died);
             if live (kstat mask bit is authoritative when callable, else
                      kill(pid,0) with ERR_SRCH = dead and EPERM/INVAL = live):
                 release lock; CONTENTION
             else: unlink(lease); create+write+readback as above; release lock;
                   CTRL.RESET before the first START
a dead-pid or stale-self .rlk is broken (orphan recovery); an empty .rlk
is never broken (LEASE-07) — degrade to software until it is removed.
```

- The fd is **held open**, unlike the CoGS lease. That is the load-bearing
  difference: the kernel closes it at process teardown on *every* death path
  (§2), and the file content (owner pid) plus the kstat live-mask give any
  contender a race-free liveness test.
- Contention is reported immediately as `WPU_OFFLOAD_CONTENTION` (existing
  `_st` status) and the caller runs software (§6). No spinning on the lease:
  contention is expected to be rare (one Slot-1 card, mostly one `sha256sum`
  at a time) and spinning would burn the very CPU the fallback saves.
- The existing in-process `s_txn_open` gate remains the inner lock
  (same-process re-entry, fork children start with their own copy and must
  acquire the lease themselves — a forked child of a streaming parent sees
  `EEXIST` with a live parent pid and correctly falls back to software;
  stream contexts in user memory are per-process and never shared).

### Release

- Normal: `FINAL` completes → close fd → unlink lease. Order: close first,
  then unlink, so a dying owner's unlink cannot delete a successor's lease
  (classic unlink race: `A` unlinks after `B` recreated → `B`'s file gone
  while `B` holds an fd to an unlinked inode and `C` creates a second live
  lease). The safe order used by the CoGS service is unlink-on-release with
  the fd already closed; successors re-check content pid after acquiring
  (the pid they read back must still be theirs before first `START`).
- Every SDK error path (`TIMEOUT`, `NO_STREAM`, length errors) goes through
  the same release helper. There is exactly one release function.

### Reclaim (stale lease)

A contender that finds the lease pid not live (kstat mask clear when op-2
is callable, otherwise `kill(pid,0)` with kernel `ERR_SRCH` = dead and
`EPERM`/`ERR_INVAL` = live) may break it:

0. **Serialize every acquire under an `O_EXCL` sibling lock**
   `<lease>.rlk`, held across lease create, pid write and readback for
   fresh acquires too (not only reclaim). Under that lock re-read the
   lease pid and re-check liveness; an unreadable lease is `CONTENTION`,
   never stale. An empty lease (owner killed between create and pid
   write) is stale only under this lock, because every creator holds
   `.rlk` across create+write. Unlink and re-create with the
   pid-readback check while still holding the lock. A busy, live,
   unreadable or **empty** `.rlk` is `CONTENTION` (LEASE-07: an empty
   `.rlk` may be a live creator between create and pid write); only a
   dead-pid or stale-self `.rlk` is broken. Falling back to software is
   safe; a check-then-unlink race could let two live processes stream at
   once and return a wrong digest.
1. After acquiring, the pid read back from the lease path must be ours
   before the first `START` (otherwise release and fall back to software).
2. **Before the first `START`, issue `CTRL.RESET`.** This is what makes
   reclaim safe against the previous owner's hardware state:
   `s1f_apply_abort` bumps `reset_gen` (every Core-0 stream context is
   instantly invalid), clears the Core-1 shadow (`stream_op=0`, so a stray
   `UPDATE`/`FINAL` gets `ERR_NO_STREAM`), and CLEAR/RESET paths zero
   `RESULT`/`OUT_LEN`. The new owner's first op must therefore be `INIT`,
   and the only digest it can ever read back is its own.
3. PID reuse: pids are `uint8_t` slots on Wozix; a dead pid can be recycled
   by a new process, making a stale lease look live. Consequence is benign:
   the new process falls back to software until that pid dies or releases.
   The converse (live owner misdetected dead) cannot happen via the kstat
   mask, which reads current PCB state. A boot-epoch nonce in the lease
   content (e.g. pid + `maux_tick` seconds) further narrows the reuse
   window; specified as advisory, not load-bearing.

### Idle/abandoned streams

No idle-lease timer in v1. A live-but-idle owner (process stopped with
`SIGSTOP`, or a long-running stream with slow input) keeps its lease; rivals
fall back to software, which is always correct. Timer-based expiry would
need a heartbeat + a firmware-visible epoch to be safe (expiring a live but
slow owner's lease mid-stream would corrupt *its* digest — the RESET in
reclaim step 2 would destroy its context, and its next `UPDATE` would get
`ERR_NO_STREAM`, which the SDK then handles by software-restart per §6; so
even expiry is safe, merely wasteful). If a future hardware epoch token is
added (e.g. a read-only `RESET_GEN` register in a spare CAPS-adjacent slot),
expiry can be reconsidered; not required for correctness.

## 4. Failure-mode release matrix

| # | Failure | Firmware state after | Lease | Guest-visible result |
|---|---|---|---|---|
| 1 | Normal `FINAL` | Stream closed (`active=0`, shadow cleared), digest published | Released by SDK after drain | Digest via HW |
| 2 | `exit()` / return from `main` | Stream context remains in firmware, shadow still set | **Kernel closes lease fd at teardown; pid dies** → next contender reclaims per §3 (RESET → shadow cleared, `reset_gen` bumped) | Next owner unaffected; dead owner's digest unreachable (no process exists to read it, and RESET+INIT gate any later read) |
| 3 | `SIGINT` (catchable) | Same as #2 unless handler runs | Handler (if installed by the tool) sets a stop flag; SDK poll loop sees it, issues `CTRL.RESET`, releases, exits. Without a handler, default termination = #2. | Tool exits; no wedge |
| 4 | **`SIGKILL`** | Same as #2 — teardown is kernel-side (patch 0056: fds closed before reap), so the uncatchability of SIGKILL is irrelevant to lease release | Pid dead → reclaimable by liveness test | **Cannot wedge:** worst case is one stale lease file, broken by the first contender via §3 step 2 |
| 5 | `CTRL.RESET` by owner | `generation` bump + `apply_abort`: shadow cleared, `reset_gen` bumped, `RESULT`/`OUT_LEN` cleared | Owner releases after its own RESET | Its next `UPDATE`/`FINAL` → `ERR_NO_STREAM` → §6 |
| 6 | `GPIO_RESET` (bus reset) | ISR `irq_abort` bumps generation + `abort_pending`; next poll/write applies it exactly like #5 | Owner sees `ERR`/no `DONE`, RESETs (idempotent), releases | `ERR_NO_STREAM` or timeout path → §6 |
| 7 | Poll timeout (firmware wedged) | Unknown; owner asserts `CTRL.RESET` (bounded: RESET is a single register write, always accepted) | Released after RESET | §5 timeout contract → software |
| 8 | Rival `CTRL.RESET` (only possible after reclaim) | Prior stream invalidated by `reset_gen` | Prior owner's next op → `ERR_NO_STREAM` | Prior owner restarts in software (§6); it can never read the rival's digest because its `FINAL` is refused and `RESULT` was cleared |

The wedge-proof for SIGKILL (#4) rests on three independent legs, any one of
which suffices: (a) kernel fd teardown removes the lease's liveness claim;
(b) liveness is testable without cooperation (`SYS_KSTAT` op-2 mask);
(c) even a live-looking stale lease is broken safely because reclaim begins
with `CTRL.RESET`, whose firmware semantics (shadow clear + `reset_gen`
bump + result clear) make the old stream unfinalizable and its digest
unreadable by anyone.

## 5. Bounded poll timeout

The existing MMIO path spins `WPU_MMIO_MAX_SPINS` (60000) reads. For the
fast plane the SDK binds the spin to a per-op budget derived from the
physical bring-up measurements already encoded in the simulator
(`PHYS_POLL_LOOP_CYCLES=27`, SHA ≤1024 B ≈ 21 polls, SHA 4096 B ≈ 72 polls,
CRC worst 27 polls): budget = `max(4 × modeled_polls(len), 512)` STATUS
reads, then:

1. write `CTRL.RESET` (always accepted; single store);
2. release the lease;
3. report `WPU_OFFLOAD_TIMEOUT` from the `_st` entry point.

File-streaming callers (`sha256sum`, `crc32`) then restart the computation
in software from offset 0 (§6) — the input is a file, re-readable by
construction. Buffer-API callers that cannot re-read get the honest
`_st` status and keep their buffers; the non-`_st` wrappers keep today's
contract (correct result, software route) for callers that retained input.
No path returns a partial or stale digest as if it were the answer.

## 6. Transparent fallback contract (normative)

For every streaming entry point in the SDK integration
(`wpu_sha256_*` / `wpu_crc32_*` fast-plane forms and the `sha256sum`/`crc32`
tools built on them):

| Condition | Route | User-visible result |
|---|---|---|
| Lease contention (live owner) | Software streaming core over the same input (file re-read or retained buffer) | Exact digest, no error |
| `ERR_NO_STREAM` mid-stream (reset raced us) | Discard HW partial state; restart entire computation in software | Exact digest, no error |
| Poll timeout | `CTRL.RESET`, release, restart in software | Exact digest; `_st` form additionally reports `WPU_OFFLOAD_TIMEOUT` |
| `WOZIX_NO_OFFLOAD=1` / offload disabled | Software from the first byte | Exact digest |
| No CAPS stream bit / no WPU proven (`SYS_KSTAT`) | Software | Exact digest |
| `ERR_TOO_BIG`/`ERR_LENGTH` (caller bug) | **Not** a fallback case: surface the error exactly as the software API would | Error, as today |

Software cores: SHA-256 = `wpu_sha256_sw` streaming core (production
`sha_opt` block function where the build selects it — see §8 for measured
costs); CRC-32 = table-driven core. Both are already byte-identical to the
hardware results (differential-tested in A2-3684 host + guest suites). The
fallback must never be *slower-path-visible*: no partial HW digest is ever
mixed with a SW restart.

## 7. Kernel-byte budget

**Proposal: 0 kernel bytes.** Everything above uses existing syscalls:
`open(O_EXCL)`, `read`/`write`, `close`, `unlink`, `kill(pid,0)`,
`SYS_KSTAT` op 2, and the firmware's existing `CTRL.RESET` semantics.
Alternatives considered and rejected:

- *Kernel lease syscall* (e.g. a `SYS_KSTAT` op returning an owner token):
  saves the liveness dance but spends kernel text + a new ABI surface to
  replace ~40 lines of userland. Bank-59 headroom is reserved for Native
  VFS (plain build: heap at `$B499`, 1847 B below `$BBD0` after A2-3678;
  `--tmpfs` `$B486`, 1866 B) and a new syscall would also need a direct +
  play kernel patch pair. Not justified.
- *Firmware epoch register*: a read-only generation register would let the
  SDK detect a foreign RESET without issuing its own. Nice-to-have; the
  reclaim RESET already provides the safety property. Deferred to a
  future firmware revision if the CAPS space is ever revisited.

## 8. Benchmarks (EMU — vrEmu6502, exact-head guest)

Harness: `firmware/wpu-rp2350/bench/wpu_slot1_strbench.s` +
`tests/test_wpu_slot1_strbench.py` (A2-3687), run under
`tests/wpu_slot1_sim.c` (vrEmu6502 + the real fast-plane model, modeled
latencies from physical bring-up polls: SHA ≤1024 B = 21 polls × 27 cycles,
SHA 4096 B = 72 polls, CRC worst = 27 polls). Payload built in-guest
(16 KiB pattern, first N bytes used); payload-build baseline subtracted
(705,121 cycles both totals — the guest always builds 16 KiB). Every digest
verified against hashlib/binascii. **All numbers below are EMU/HOST
(vrEmu6502-derived), not physical.**

| kind | total | chunk | EMU cycles | ms @1.023 MHz | cyc/B | feed | ctrl | poll | drain | loop |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| sw-crc32-table (guest asm) | 4096 | - | 633,547 | 619.3 | 154.7 | - | - | - | - | - |
| sw-crc32-table (guest asm) | 16384 | - | 2,145,355 | 2097.1 | 130.9 | - | - | - | - | - |
| sw-sha256 (cc65 -Oirs sha_opt, in-guest) | 4096 | - | 85,632,461 | 83707 | 20906 | - | - | - | - | - |
| sw-sha256 (cc65 -Oirs sha_opt, in-guest) | 16384 | - | 338,572,685 | 330961 | 20665 | - | - | - | - | - |
| hw-sha256-stream | 4096 | 256 | 79,903 | 78.1 | 19.5 | 67,488 | 432 | 9,264 | 1,219 | 1,456 |
| hw-sha256-stream | 4096 | 512 | 74,151 | 72.5 | 18.1 | 67,312 | 216 | 4,632 | 1,219 | 728 |
| hw-sha256-stream | 4096 | 1024 | 71,275 | 69.7 | 17.4 | 67,224 | 108 | 2,316 | 1,219 | 364 |
| hw-sha256-stream | 4096 | 2048 | 70,739 | 69.1 | 17.3 | 67,180 | 54 | 2,060 | 1,219 | 182 |
| hw-sha256-stream | 4096 | 4096 | 71,113 | 69.5 | 17.4 | 67,158 | 27 | 1,954 | 1,219 | 711 |
| hw-crc32-stream | 4096 | 256 | 81,333 | 79.5 | 19.9 | 67,488 | 432 | 11,728 | 183 | 1,456 |
| hw-crc32-stream | 4096 | 512 | 74,349 | 72.7 | 18.2 | 67,312 | 216 | 5,864 | 183 | 728 |
| hw-crc32-stream | 4096 | 1024 | 70,857 | 69.3 | 17.3 | 67,224 | 108 | 2,932 | 183 | 364 |
| hw-crc32-stream | 4096 | 2048 | 69,111 | 67.6 | 16.9 | 67,180 | 54 | 1,466 | 183 | 182 |
| hw-crc32-stream | 4096 | 4096 | 69,012 | 67.5 | 16.8 | 67,158 | 27 | 733 | 183 | 865 |
| hw-sha256-stream | 16384 | 256 | 315,823 | 308.7 | 19.3 | 269,952 | 1,728 | 37,056 | 1,219 | 5,824 |
| hw-sha256-stream | 16384 | 512 | 292,815 | 286.2 | 17.9 | 269,248 | 864 | 18,528 | 1,219 | 2,912 |
| hw-sha256-stream | 16384 | 1024 | 281,311 | 275.0 | 17.2 | 268,896 | 432 | 9,264 | 1,219 | 1,456 |
| hw-sha256-stream | 16384 | 2048 | 279,167 | 272.9 | 17.0 | 268,720 | 216 | 8,240 | 1,219 | 728 |
| hw-sha256-stream | 16384 | 4096 | 278,183 | 271.9 | 17.0 | 268,632 | 108 | 7,816 | 1,219 | 364 |
| hw-crc32-stream | 16384 | 256 | 324,645 | 317.3 | 19.8 | 269,952 | 1,728 | 46,912 | 183 | 5,824 |
| hw-crc32-stream | 16384 | 512 | 296,709 | 290.0 | 18.1 | 269,248 | 864 | 23,456 | 183 | 2,912 |
| hw-crc32-stream | 16384 | 1024 | 282,741 | 276.4 | 17.3 | 268,896 | 432 | 11,728 | 183 | 1,456 |
| hw-crc32-stream | 16384 | 2048 | 275,757 | 269.6 | 16.8 | 268,720 | 216 | 5,864 | 183 | 728 |
| hw-crc32-stream | 16384 | 4096 | 272,265 | 266.1 | 16.6 | 268,632 | 108 | 2,932 | 183 | 364 |

Reading the table:

- **Feed dominates.** The ×8-unrolled guest feed loop costs ≈16.4 cyc/B
  (67,312 cycles / 4096 B) regardless of chunk size. `ctrl` is ≤27 cycles
  per chunk (54 cycles/chunk: OP+LEN+START writes). Per-chunk fixed
  overhead (`ctrl` + loop bookkeeping) is <1% at ≥512 B.
- **Poll is the only chunk-size-sensitive term.** SHA poll/chunk ≈579
  cycles at ≤1024 B (the modeled ≥1024 B latency floor of 21 polls × 27),
  decaying per-chunk as feed time grows past modeled compute. CRC poll is
  the flat worst-case model (27 polls/chunk ≈733 cycles).
- **Chunk size 512 B (filesystem-native) is within 4% of 4096 B** for both
  algorithms at both totals (SHA 16 KiB: 292,815 vs 278,183; CRC: 296,709
  vs 272,265). 512 B is the right default for file streaming; 256 B costs
  +8–14% in poll overhead and buys nothing.
- **Software comparison.** Table CRC-32 (guest asm, incl. 16-bit
  pointer/count bookkeeping per byte): 131–155 cyc/B — HW streaming is
  ~7–8× faster end-to-end. SHA-256: cc65 `-Oirs` `sha_opt` in-guest
  measures 1,337,694 cycles/block (85.6M/64 blocks at 4 KiB), matching the
  standalone shabench cc65 figure (1,317,500/block) to 1.5% — harness
  cross-validated. The **production** SDK compiler is LLVM-MOS:
  `scripts/shabench.sh` (fresh run, mos-sim) measures `sha_opt` at
  **133,183 cycles/block** (`llvm-mos -Os`), i.e. 8.52M cycles per 4 KiB /
  34.1M per 16 KiB. Against production software, HW streaming SHA-256 is
  ≈115× faster at 4 KiB (74K vs 8.52M cycles); against cc65 it is ≈1150×.
  Either way the guest-side feed loop, not compute, is the HW path's cost.

**To be verified PHYSICAL on `a2e0` after PR #106 merges** (explicitly not
claimed here): per-chunk poll counts on real RP2350B silicon at
512 B/4096 B for both algorithms; feed-loop cost over the real bus
(bridge wait states may move the 16.4 cyc/B figure); end-to-end
`sha256sum`/`crc32` wall time on Minix + tmpfs files at 512 B read blocks;
lease contention behavior under two concurrent guest processes.

## 9. Double-buffering analysis (Core-0 compute ∥ Core-1 FIFO fill)

### 9.1 What exists today

The firmware already ping-pongs two 4096 B input banks
(`in_buf[2][4096]`). `s1f_begin` captures `stage_bank` into the job and flips
`stage_bank` for the next fill, so while Core 0 computes on bank *k*, the
guest *could* stage bank *1−k*. Today it cannot:

- `WPU_S1F_REG_FIFO` writes are dropped while `computing`
  (`wpu_a2pico2_slot1_fast.c`, "input locked while BUSY (A2-3628)");
- `OP`/`LENLO`/`LENHI` writes are ignored while `computing`;
- `START` while `BUSY` is ignored; `CLEAR` while `BUSY` is ignored.

So the guest pays, per chunk: feed → start → **poll until DONE** → feed next.
The poll segment (§8) is the only time double-buffering could recover, and
only the part where compute outlasts the *next* chunk's feed+ctrl.

### 9.2 Exact savings ceiling (from §8 measurements)

Savings per chunk ≤ poll_wait(chunk), and in practice ≤ poll_wait − 0
because feed of chunk *N+1* (≥8,414 cycles at 512 B) dwarfs modeled compute
(≤1,944 cycles at 4096 B, 567 at ≤1024 B). At realistic chunk sizes:

| chunk | SHA poll/chunk (EMU) | SHA ceiling @16 KiB | CRC poll/chunk (EMU) | CRC ceiling @16 KiB |
|---:|---:|---:|---:|---:|
| 256 B | 579 cyc (0.57 ms) | 37,056 cy = 11.7% of net | 733 cyc | 46,912 cy = 14.5% |
| **512 B** | **579 cyc (0.57 ms)** | **18,528 cy = 6.3%** | **733 cyc** | **23,456 cy = 7.9%** |
| 1024 B | 579 cyc | 9,264 cy = 3.3% | 733 cyc | 11,728 cy = 4.1% |
| 4096 B | 1,954 cyc | 7,816 cy = 2.8% | 733 cyc | 2,932 cy = 1.1% |

These EMU poll figures use modeled latencies calibrated from physical
bring-up poll counts; on silicon the SHA compute for 512 B is ≈0.2 ms of
the ≈8.2 ms feed time (task-stated 4 KiB compute ≈1.5 ms ⇒ 512 B ≈0.19 ms),
so the *physical* ceiling at 512 B is ≈2.3% for SHA and ≈0% for CRC
(sub-microsecond-scale block updates). Either way: **>92% of streaming
time is guest FIFO feed**, which double-buffering does not touch.

### 9.3 State-machine and safety impact of allowing staged fill during BUSY

Permitting FIFO staging during compute is not a one-line guard removal:

1. **Queued-job latch.** `OP`/`LEN` writes during BUSY are currently
   discarded; staging chunk *N+1* needs them captured for a job that
   `START` cannot yet accept. Firmware must latch a queued (op,len,bank)
   triple, and `s1f_begin` semantics fork into "start now" vs "queue".
2. **DONE/BUSY publication.** Today `fast_poll` publishes `DONE` once and
   clears `computing`. With a queued job, poll must either pulse `DONE`
   and immediately re-raise `BUSY` for *N+1* (guest poll loops that sample
   `DONE` then read `OUT_LEN`/`RESULT` race the next job's completion —
   the drain of chunk *N*'s digest must finish before *N+1* publishes),
   or introduce a `STAGING_READY`/`QUEUED` STATUS bit (bits `0x0F` low
   nibble is the error code; `0x10` is free — one bit exists) and keep
   `DONE` sticky until drained. Either changes the guest-visible protocol
   that A2-3684 just froze and that external callers may already poll.
3. **`ERR_OVERFLOW` isolation.** Today an overflow `s1f_fail` publishes
   `ERR` and clears control state. During overlapped staging, an overflow
   on the *staged* bank must not destroy the *computing* bank's pending
   result — `s1f_fail` as written would. Error publication needs
   per-bank/per-phase separation.
4. **RESET/abort.** `CTRL.RESET` and `GPIO_RESET` must drop the queued job
   *and* stop the computing one: `reset_gen` bump already invalidates
   Core-0 stream contexts, and the queue latch must clear in
   `s1f_apply_abort`/`s1f_clear_control`. Doable, but every path
   (irq_abort mid-staging, RESET between DONE and queued pickup, guest
   `CLEAR` during BUSY) gains a new corner to test.
5. **Stream abort semantics.** An overlapped `UPDATE` queued behind a
   computing `UPDATE` whose stream is then RESET-aborted must never be
   absorbed into a *new* stream started by a reclaiming owner. The
   `reset_gen` tag covers Core-0 contexts, but the queue latch would also
   need generation tagging — more state, more proofs.
6. **Core-1 hot loop.** The read path (`fast_read`, 59 instructions,
   unchanged by A2-3684) would not grow: `STATUS` remains a register read.
   `fast_write` FIFO path loses the `computing` branch (~2 instructions)
   but gains queue-latch writes on OP/LEN-during-BUSY. The cost is not
   instructions; it is protocol complexity in exactly the code paths
   A2-3628/A2-3659 hardened.

### 9.4 Recommendation: **NO-GO** for firmware double-buffering now

At the filesystem-native 512 B chunk size, the total recoverable overhead
is ≤6.3% (SHA) / ≤7.9% (CRC) by EMU modeled latency, and ≈2.3% / ≈0% by
physical compute estimates — against a protocol change to DONE/START
semantics, a queued-job state machine, per-bank error isolation, and a
fresh abort-corner-case test matrix, on top of an ABI frozen one task ago.
The streaming path is already >94% guest FIFO-feed bound at every
supported chunk size; the guest is the bottleneck, not the overlap. The
zero-copy win remains **A2FPGA passive bus snooping** (observe the guest's
ordinary filesystem reads; no FIFO feed at all), which makes this entire
question moot. Revisit double-buffering only if a future guest feed
mechanism (e.g. a wide FIFO burst mode) drops feed cost enough that
compute/poll exceeds ~15% of chunk time — at which point the ceiling
arithmetic above should be re-run with physical numbers from `a2e0`.

## 10. SDK integration checklist (for the follow-up task, not this RFC)

1. Lease acquire/release (§3) in the fast-plane SDK layer; `_st` forms map
   contention/timeout exactly as §6; classic wrappers unchanged.
2. Stream ctx gains an `on_device` flag + lease fd (cf. `wpu_cksum_ctx`);
   `init` acquires, `final` releases on *all* paths (single release helper).
3. Poll budget per §5 (`max(4×modeled, 512)` STATUS reads), RESET on
   expiry, software restart for file-backed streams.
4. `sha256sum`/`crc32` tools read in 512 B blocks (§8: within 4% of 4096 B,
   matches ProDOS/Minix block size, keeps guest buffers small).
5. Host + guest tests: two-process contention (second process falls back,
   digests equal), SIGKILL-owner reclaim (lease broken, digest correct),
   timeout injection (firmware model with latency forced past budget →
   RESET + SW restart, digest correct).
6. Physical verification list in §8 executed on `a2e0` after PR #106 merges.
