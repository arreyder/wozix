# Data-pool allocator review (2026-11-30)

Review of kernel `SYS_POOL` (local maux patch 0004, `src/kernel/procpool.s`
in the patched tree) and SDK `bankmem.c`, done before changing either.
Evidence classes: **E** = emulator-verified (CBANK in MAME, both toolchains,
pool sizes 0/0/0/16/80), **S** = source-inferred (read, not executed).

| concern | finding | class | action |
|---|---|---|---|
| failure / exhaustion | ALLOC scans `POOL_OWNER` for 0, ERR_NOMEM when none; SDK rolls back a partial multi-bank allocation | E (whole pool allocated, next alloc fails, all back) | none |
| fragmentation | none possible: the kernel lends whole banks and the SDK maps them through a per-handle table, so they need not be adjacent | S | none |
| invalid handle | `POOL_CHK`: handle >= POOL_N or owner != caller -> ERR_INVAL | E (handle 200; library handle 99) | none |
| stale handle | a freed kernel handle has owner 0 -> refused; reused by another pid -> refused; reused by the same pid -> accepted (same as POSIX fd reuse) | E (freed raw handle refused, new) | documented |
| process termination | `PRC_FREE_BANK` -> pool release, on every reap path (exit, kill, orphan adopted and reaped by init, spawn/fork failure paths); release runs BEFORE the bank rejoins the free list, so a new process with the same pid never sees old pool banks | E (child exits holding 2 banks; concurrent child) / S (paths) | none |
| zombies | a zombie keeps its pool banks until reaped (maux has no exec-in-place, so no other release point) | S | documented |
| repeated alloc/release | | E (20 whole-pool cycles, new) | none |
| integer overflow | kernel: `addr + len` computed in 16 bits with carry -> refused; SDK: `off + len` checked in `xfer`; **`bm_copy` had no wrap check: a huge length passed validation and copied to the end of the allocation** | E (new check) | **fixed** |
| overlap | **`bm_copy` within one allocation copied forward in chunks, so dst > src overlap corrupted data** | S | **fixed: overlap refused (memcpy semantics)** |
| cross-bank boundaries | SDK splits at 190-page bank ends; kernel checks the whole range because BankCopy checks only each chunk's start page | E (2,100 bytes across a boundary; copy within one allocation, new) | none |
| zero length | BankCopy treats len 0 as no-op (`BC_ZPAGE` returns unless BankCopyZ) | E (new) / S | none |
| interrupt safety | the syscall runs with I set; `POOL_OWNER` changes only in syscall and reap context, so there are no ISR races. **But the length was uncapped: a native caller could mask interrupts ~1.9 s with one 48 KB copy** | S | **fixed: kernel cap 1 KiB (POOL_XMAX), ERR_INVAL beyond** |
| scheduler interaction | no preemption inside a syscall; between calls the scheduler interleaves processes freely | E (parent + child each write/verify 160 x 512 B interleaved, new) | none |
| concurrent processes | ownership per pid; the SDK's static parameter block is per process (fork copies it) | E | signal handlers must not call `bm_*` (static block); documented |
| bank restoration | the syscall exit path reselects the caller's bank; BankCopy restores 80STORE | E (every test continues in its own bank) | none |
| bank->bank BankCopy vs the ISR | maux's ISR reaches BankCopy only inside an MLI bracket (TTY_ED_CMIT); the pool handler makes no MLI call | S | sites added to maux's `check-kbss` allowlist with that argument |

## Interrupt-masked window per call

32 KiB, cc65 / LLVM-MOS, ticks of 60 Hz (MAME, pool 16):

| SDK chunk | write | read | syscalls |
|---|---|---|---|
| 1024 | 46 / 39 | 42 / 38 | 32 + 32 |
| 512 | 79 / 67 | 83 / 70 | 64 + 64 |

Halving the chunk nearly doubles the time: per-call fixed cost is ~8-10k
cycles (SDK offset arithmetic, the 9-byte parameter copy-in, kernel
entry/exit), larger than the 1 KiB copy itself. The cap therefore stays at
1 KiB: one call holds interrupts for at most ~22k cycles (~1.3 ticks). That
is ~21.5 ms, longer than one byte time at any rate above ~460 baud, so a
real 6551 (one receive register) overruns unless the sender
is paced; see docs/architecture/networking.md (credit-based flow).

Not measured: the per-call cost breakdown (profile it before shrinking it).
