# maux Concurrent-Writer Pipe Atomicity: Requirements & Proposed Kernel Design

**Status:** Proposed design. Implementation requires kernel coordination.

**Current guarantee:** `PIPE_BUF = 1` in [limits.h](../../sdk/maux/include/llvm/limits.h) and [POSIX.md](../../sdk/maux/POSIX.md). Keep `PIPE_BUF = 1` until a stronger kernel guarantee is implemented and empirically verified.

---

## 1. Problem Statement & Empirical Baseline

Under `maux` 1.0 (`third_party/src/maux/src/kernel/procmli3.s:79-102`), each kernel pipe has a single 256-byte ring page (`PPP_RNG_BASE`, 8 pipes total) with a usable capacity of **255 bytes** (`PIPE_BYTES` in `0..255`, because 8-bit `PIPE_BYTES` distinguishes empty `0` from full `$FF`).

In `PRC_WRITE`:
1. If `PIPE_RREFS[p] == 0`, the call fails immediately with `ERR_PIPE`.
2. It blocks on `PIPE_WR_CHAN` (`PRC_BLCK_RTRY`) **only when `PIPE_BYTES[p] == $FF`** (`room == 0`).
3. Whenever `PIPE_BYTES[p] < $FF` (`1 <= room <= 255`), it computes `N = min(min(req, 255), 255 - PIPE_BYTES[p])`, copies `N` bytes via `BankCopy`, advances `PIPE_WRP`/`PIPE_BYTES`, wakes `PIPE_RD_CHAN`, and returns `trans = N`.

Because `PRC_WRITE` commits partial room instead of waiting for `room >= req`, **any concurrent write with `len > 1` can be split and interleaved** whenever a reader drains fewer than `len` bytes before waking writers.

**Empirical MAME 0.285 reproduction** (two forked child writers writing tagged `'A'`/`'B'` records into a shared pipe pre-filled with 17 bytes while the parent drains 40 bytes per 60 Hz tick):

| Toolchain | Record size (`req`) | Total bytes | Writer transitions | Interleaved (split) runs |
|---|---:|---:|---:|---:|
| LLVM-MOS | 200 B | 2,400 / 2,400 | 11 | **11** |
| LLVM-MOS | 64 B | 1,536 / 1,536 | 18 | **10** |
| cc65 | 64 B | 1,536 / 1,536 | 2 | **2** |

With SDK blocking `write()` looping (`39e796e`), single-writer transfers of arbitrary size complete without short counts or data loss, and single-writer empty-pipe transfers of up to 255 bytes complete in one `SYS_WRITE` syscall. Against **concurrent writers**, however, only **1-byte writes** are currently guaranteed non-interleaving (`PIPE_BUF = 1`).

---

## 2. Requirements for Meaningful Concurrent-Writer Atomicity

1. **Atomic threshold `K` (`PIPE_ATOMIC_MAX`):** Any `SYS_WRITE` with `1 <= req <= K` MUST either write all `req` bytes contiguously into the pipe ring in one masked kernel body, or transfer **0 bytes** (blocking on `PIPE_WR_CHAN`, or returning `ERR_PIPE` / `ERR_INTR` without committing a partial prefix).
2. **Non-atomic large writes (`req > K`):** Requests larger than `K` retain existing streaming semantics (block only when `PIPE_BYTES == 255`; transfer `min(P_COUNT, room)` per syscall; SDK `write()` loops to completion). POSIX explicitly requires atomicity only up to `PIPE_BUF`.
3. **No deadlock with partial readers:** A reader that consumes chunks smaller than the full ring must still allow writers of size `<= K` to make progress once `room >= req`.
4. **Signal and broken-pipe responsiveness:** A writer blocked waiting for `room >= req` MUST still wake immediately with `ERR_PIPE` if the last reader closes (`PIPE_RREFS` -> 0) and with `ERR_INTR` if a signal is delivered.
5. **No kernel ABI / syscall-number changes:** Preserves `SYS_WRITE` (`$CB`) parameter block and return conventions; requires no changes to `SYS_READ` or `SYS_POLL`.
6. **Minimal kernel memory cost:** Must respect `scripts/check-kernel-budget.py` (currently `747 B` free below `PT_HOLD = $A7E8` on `0e80def` with patches `0001..0010`) and keep zero extra hot-path IRQ overhead.

---

## 3. Choosing the Atomic Threshold `K` (255-Byte Ring Trade-Off)

Because the ring holds at most 255 bytes (`PIPE_BYTES` in `0..255`), `K` must be strictly `<= 255`, and the choice of `K` directly trades message size against blocking/starvation probability:

| Candidate `K` | Max buffered bytes allowed before blocking (`255 - K`) | Fits `netd` 242 B record atomically? | Starvation risk under mixed writers | Assessment |
|---:|---:|---|---|---|
| `64` | 191 B | No | Very low | Safe for line-oriented logs/IPC headers, but too small for multi-client datagrams |
| **`128` (recommended default)** | **127 B** | No (fits <=128 B RPC frames) | **Low** (draining one 128 B chunk always opens `>= 128 B` room even if 127 B remain) | Best general-purpose balance for a 255 B ring; zero deadlock if reader drains 128 B records |
| `255` | 0 B (ring must be **completely empty**) | Yes (up to 255 B) | **High without reservation** (a single 1 B byte from another writer blocks a 255 B writer until the ring drains to 0) | Only viable with Option 2 head-of-line reservation (or single-writer-per-pipe framing) |

Note: POSIX specifies `_POSIX_PIPE_BUF = 512`, which is physically impossible on a 255-byte kernel ring without enlarging `PIPE_RNG_SIZE` (expanding 8 pipe rings from 2 KiB to 4 KiB in aux bank 0, which is a separate memory-map decision). Setting `PIPE_BUF = K` (`128`, or `255` if Agent 1/Agent 2 prioritize atomic 242 B multi-client `netd` frames with Option 2) is honest and directly reflects the hardware/kernel ring capacity.

---

## 4. Proposed Kernel Designs

### Option 1: Minimal Wait-for-Room (Recommended for `K = 128`)

In `src/kernel/procmli3.s` (`PRC_WRITE`), replace the unconditional `PIPE_BYTES == $FF` check (lines 79–87) with an atomic room check when `req <= PIPE_ATOMIC_MAX`:

```asm
PIPE_ATOMIC equ   128           ;max atomic write size (<= 255)

:want       ldx   P_PIPE
            lda   #255
            sec
            sbc   PIPE_BYTES,x  ;A = room (0..255)
            beq   :wblock       ;ring completely full: always block
            ldy   PRC_PARM+MLI_REQHI
            bne   :space        ;req >= 256: non-atomic streaming
            ldy   PRC_PARM+MLI_REQLO
            cpy   #PIPE_ATOMIC+1
            bcs   :space        ;req > PIPE_ATOMIC: non-atomic
            cmp   PRC_PARM+MLI_REQLO
            bcs   :space        ;room >= req: fits atomically!
:wblock     lda   P_PIPE
            clc
            adc   #PIPE_WR_CHAN
            jsr   PRC_BLCK_RTRY
            rts
```

**Why this works with existing `maux` mechanics:**
- **Atomicity:** Kernel syscall bodies execute under `SEI` (non-preemptible). Checking `room >= req` and performing both `BankCopy` runs + updating `PIPE_WRP`/`PIPE_BYTES` happen in one uninterrupted kernel body, so no other writer can intervene.
- **Wakeups:** `PRC_READ` (`procmli.s:467–470`) unconditionally calls `SCH_WAKEUP` on `P_PIPE + PIPE_WR_CHAN` after every read, and `PRC_CLOSE` wakes `PIPE_WR_CHAN` when `PIPE_RREFS` reaches 0. Every woken writer retries `PRC_WRITE` via `PRC_BLCK_RTRY` and re-evaluates `room >= req` (or exits with `ERR_PIPE` if readers closed).
- **Signal safety:** `PRC_BLCK_RTRY` checks pending signals before sleeping and upon wakeup; if interrupted, `PRC_WRITE` returns `ERR_INTR` with 0 bytes transferred.
- **Cost:**
  - **Code:** **+16 bytes** net in `src/kernel/procmli3.s` (replaces 8 bytes of the old `cmp #$FF` check with 24 bytes; well within Merlin's 64-char line limit).
  - **RAM / KBSS:** **0 bytes**.
  - **Hot-path overhead:** ~12 cycles per pipe `SYS_WRITE` (zero impact on `SCH_TICK`, `SCH_SWITCH`, or non-pipe syscalls).
- **Fairness limitation:** `SCH_WAKEUP` scans blocked processes in ascending PID order. If a read frees 40 bytes, a 100-byte writer must wait while an eligible 20-byte writer can consume half the available room. A sustained small-writer workload can starve a writer near the 128-byte threshold. Measure mixed record sizes and PID orderings before deciding whether to add a reservation.

### Option 2: Head-of-Line Writer Reservation (Required if `K = 255` or Strict Fairness Needed)

To prevent small writers from barging ahead of a blocked atomic writer, add an 8-byte per-pipe reservation table in `KBSS` (`PIPE_WR_RSV ds PIPE_COUNT`, `0` = unreserved, else `K_CURPID` of the first blocked atomic writer):

1. When an atomic writer (`req <= K`) finds `room < req`:
   - If `PIPE_WR_RSV[p] == 0`, store `K_CURPID` into `PIPE_WR_RSV[p]` before calling `PRC_BLCK_RTRY`.
2. When any other writer (`K_CURPID != PIPE_WR_RSV[p]`) enters `PRC_WRITE` while `PIPE_WR_RSV[p] != 0`:
   - Jump directly to `:wblock` (do not consume room needed by the reserved head-of-line writer!).
3. When the reserved writer succeeds (`room >= req`), clear `PIPE_WR_RSV[p] = 0` before returning (and wake `PIPE_WR_CHAN` if room remains, so the next waiting writer can proceed).
4. **Mandatory cleanup hooks (deadlock prevention):** Clear any `PIPE_WR_RSV[p] == K_CURPID` on:
   - `PRC_EXIT` / process termination (`SIGKILL` while blocked on `PIPE_WR_CHAN`),
   - `ERR_INTR` return from `PRC_BLCK_RTRY` (signal interrupted the reserved writer),
   - `ERR_PIPE` return (last reader closed).

**Cost of Option 2:**
- **Code:** ~65–80 bytes across `procmli3.s` + `process2.s` (`PRC_EXIT` cleanup) + `procsig.s`/retry path.
- **RAM / KBSS:** **8 bytes** (`PIPE_WR_RSV`, 1 byte per pipe).
- **Risk:** Any missed cleanup path when a reserved writer is killed or interrupted would permanently wedge writes on that pipe; requires dedicated fault-injection tests (`SIGKILL` and `SIGINT` on a reserved blocked writer).

---

## 5. Blocking & `SYS_POLL` Interaction

- `SYS_POLL` (call 30, patch `0010`) currently treats pipe write ends (`OFT_PIPE_W`) as always ready in v1. This design preserves `SYS_POLL` unchanged; if write-readiness polling is ever added in a future v2, a pipe write end would report ready when `255 - PIPE_BYTES >= PIPE_ATOMIC` (mirroring Linux/POSIX `POLLOUT` readiness for `PIPE_BUF`).
- The SDK (`sdk/maux/llvm-mos/rw.c` and `sdk/maux/cc65/maux.s`) loops on `SYS_WRITE` for `count > 255` and passes `left` directly on raw descriptors. A raw write of `count <= K` can be covered by one atomic kernel call.

Qualify the one-call assumption separately on text and binary standard
descriptors. The SDK translates output on text descriptors and may segment a
user write before it reaches the kernel. Test wrapped records, budget the
assembled code by segment, and keep the SDK guarantee at one byte until the
full user-facing path passes. A 128-byte threshold still leaves the existing
242-byte netd frame outside any pipe atomicity guarantee.

---

## 6. Verification Plan Before Raising `PIPE_BUF`

Do **not** change `PIPE_BUF` from `1` until a coordinated kernel patch from Agent 2 passes all of the following in MAME (both `cc65` and `LLVM-MOS`):

1. **Concurrent-writer atomicity stress:** 2 and 3 forked writers writing tagged records of size `K` and `K/2` into a misaligned pipe while the reader drains `< K` bytes per tick -> **0 interleaved runs** across >= 1,000 records.
2. **Large non-atomic streaming (`req > K`):** `write(fd, buf, 256)` and `write(fd, buf, 512)` still complete byte-exact with no deadlock.
3. **Broken pipe while waiting for room:** Writer blocked on `room < K` returns `-1` / `EPIPE` immediately when reader closes `fds[0]`.
4. **Signal & kill recovery:** `SIGINT` wakes a blocked atomic writer with `EINTR`, and `SIGKILL` of a blocked writer (especially under Option 2) leaves the pipe usable for surviving writers.
5. **Regression gates:** `scripts/check-kernel-budget.py`, `os/maux/build.sh check-patched` (25 PASS / 4 stock FAIL), `maux-tcp-scale`, `maux-pool-128`, `integ-ipc`, `integ-poll`, and `netbench-check` all pass with unchanged budgets and thresholds.
