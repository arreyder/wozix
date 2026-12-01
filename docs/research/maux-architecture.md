# maux architecture assessment (2026-12-01)

Branch `arch/maux-architecture`, worktree `../apple2-lab-arch`, started at
`f0ef921` (local `main` `cee138d` plus `exp/ssc-highspeed`). Research
only: nothing here changes Agent 1's or Agent 3's code. Every claim
carries its evidence class:

- **[M]** measured in this study (emulator or sim65; reproducible
  commands in [Reproduce](#reproduce));
- **[P]** physical measurement from earlier milestones;
- **[S]** read from source at the revision below;
- **[D]** a maux document's claim, not re-checked;
- **[E]** estimate, with how it was derived.

**Revisions reviewed:**
- **maux:** v1.0 `599db10`, plus this repository's patches 0001–0007
  (identical on `main`, `f0ef921` and Agent 3's branch).
- **Agent 3:** patch 0008 and the SDK and userland at `feat/maux-unix`
  `b199700`, read from git objects only.
- **Toolchains:** cc65 `2fa92f9`, LLVM-MOS v23.4.0, merlin32 1.1.10,
  ACME 0.97 r266, MAME 0.285.

maux's own documents are partly stale. SCHED.md still calls the
Mockingboard tier "presence only", but `timer.s` programs the 6522's
timer 1 at `$4295`, about 59.9 Hz [S]. Where they disagree, source is
treated as authoritative.

## 1. What maux is

A Unix-like kernel for the enhanced IIe, in about 30,000 lines of
merlin32 assembly (`src/kernel`), with liba (an assembly C-less libc)
and about 90 native utilities [S]:

- **Process = bank:** one RAMWorks 64 KiB auxiliary bank per process.
  ALTZP gives each bank its own zero page and stack, so writing `$C073`
  swaps address space, ZP and stack at once [S].
- **Kernel footprint per bank:** only page `$FFxx`, the syscall and IRQ
  stubs plus vectors. The kernel lives in main RAM, main LC RAM and aux
  bank 0 (the "annex": PCBs, pipe rings, cwd table, consoles) [S].
- **Filesystem:** ProDOS 8 MLI, resident, called by the kernel under a
  lock. File syscall numbers are the MLI numbers with MLI parameter
  lists [S].
- **No protection:** any process can write `$C073`, the soft switches
  or `SEI` [S][D]. Bank-per-process gives isolation for correctness,
  not security.

## 2. Capability matrix

Columns:
- **Native:** done by the maux kernel or userland on the 6502.
- **Delegated:** done by ProDOS, the emulator or a host service.
- **Evidence:** the strongest layer that has shown it working.

| Area | Native | Delegated | Evidence | Gaps and notes |
|---|---|---|---|---|
| Process creation | `spawn` (bank alloc, `$FFxx` stamp, image load, argv, fd actions) [S]; `fork` = full bank clone at ~39 cycles/byte [D] | image bytes from ProDOS or the sticky cache bank | emulator: `maux-procs-patched` passes, 35 processes [M] | spawn of a 7.7 KB image is ~403 k cycles, 75% BankCopy [D]; `exec*` in the SDK is spawn+wait [S] |
| Context switch | save SP to PCB, write `$C073`, flip ALTZP/RAMRD/RAMWRT, RTI [S] | — | emulator [M] | timer IRQ median 482 cycles, p99 2,534 [M]; SCHED.md's 157/769 figures are stale |
| Scheduling | round robin, 4-tick quantum, lowest-priority idle [S]; wakeups at syscall exit (0007) [S] | — | emulator [M] | no priorities or nice; no per-process CPU accounting before 0008 |
| Timer | Mockingboard 6522 T1 (~59.9 Hz) or AppleMouse VBL, else cooperative [S] | — | emulator: 59.92 IRQ/s [M] | slots fixed: Mockingboard at 4, mouse at 4/5 [S]; ticks merge when masked > 16.7 ms (0.06% of arrivals [M]) |
| Interrupts | one IRQ door per bank; kernel bodies run masked except around MLI calls [S] | ProDOS drivers run with interrupts enabled around `jsr MLI` [S] | emulator [M] | **15.6% of workload cycles masked; max 22,088 cycles** [M] |
| System calls | 28 process calls via `JSR $FF00` plus 16 MLI file calls [S] | file calls are ProDOS | emulator | one-byte `write` = 2,032 cycles; 45% is copying the 8-byte parameter list across banks [D] |
| File descriptors | per-process fd table, 16 OFT entries, I/O buffers lent LRU [S] | refnums are ProDOS's | emulator | no `ioctl`; device control by dedicated calls (TTYMODE, TTYGEO) |
| Pipes | 8 pipes × 256-byte rings in the annex [S] | — | emulator: pipeline in this study [M] | 92–128 cycles/byte [D]; 8-pipe ceiling |
| Signals | held signals fetched at syscall boundaries; DFL/IGN/CATCH; job control [S][D] | — | emulator (maux gates) [D] | no asynchronous delivery |
| Filesystems and mounts | path canonicalization, cwd per process, `/dev`, pseudo-root, loop images installed as ProDOS drivers [S] | ProDOS 8 is the filesystem; one MLI call machine-wide | emulator | ProDOS 32 MB volume limit, 64-char paths, no permissions; second SmartPort unit had no driver under ProDOS 2.5 [D] |
| Block devices | loop devices via the ProDOS driver contract [S] | SmartPort/ProDOS drivers | emulator | adding a block backend means writing a ProDOS-shaped driver (§6) |
| Terminal | VT102 console, virtual consoles, cooked/raw modes [S] | — | emulator | physical displays unverified [D] |
| Serial | `/dev/ttya0`, 256-byte ring, polled each tick; patch 0005 interrupt receive [S] | — | emulator only; never run on a real 6551 [D] | stock polling saves ≤60 bytes/s on a one-byte 6551 (§5) |
| Sockets | none in the kernel; `SYS_NET` (28) = serial lock, avail, flush, stats [S] | TCP, HTTP, TLS on the Linux gateway (`a2netgw`); SDK `net.h` does the protocol in user space | emulator: HTTPS, TCP, 8 streams [D] | one connection per process, not an fd; 10–58 B/s; echo p95 851–882 ms [D] |
| Native TCP/IP | none in maux | Agent 1's IPv4/TCP runs in A2MON (diskless, NMOS) | physical: TCP, HTTP, two connections [P] | not a maux component yet |
| Non-blocking I/O, readiness | `WJ_NOHANG` for wait only [S]; `net_poll` in the SDK | — | — | no `select`/`poll`, `O_NONBLOCK` or readiness on fds |
| Memory beyond one bank | `SYS_POOL` (0004): whole banks lent, range- and owner-checked, reclaimed at exit [S] | — | emulator: 8–128-bank matrix [D] | byte-level allocation in the SDK (`bankmem.h`) |
| Accounting | `SYS_PSTAT` per PCB slot [S]; Agent 3's `SYS_KSTAT` (0008) adds ticks, idle/kernel ticks, switches, syscalls, MLI and pipe counts, banks, per-PID CPU [S] | — | 0008 builds with 0001–0007 [M] | gate results in §8 |
| C toolchain | — | cc65 and LLVM-MOS cross SDK (`sdk/maux`) | emulator: POSIX layer, sbase ports [D] | native C compiler: none |
| Self-hosting | `make` + `nas` + `ld` rebuild maux natively [D] | host tools stage media | emulator [D] | — |
| CPU | 65C02 required: ~820 65C02-only instructions in the kernel, ~4,400 in utilities [M] | — | — | **cannot run on the stock NMOS 6502** |
| Physical hardware | — | — | **none**: SUPPORT.md lists no physical run [D] | the owner's machine would be the first |

## 3. Memory and bank switching

### 3.1 Ownership map, as built [S]

| Space | Range | Owner and use |
|---|---|---|
| main ZP | `$00–$FF` | kernel; budgeted slices `$D0–$DF` process calls, `$E0–$EE` scheduler, `$F3–$FC` entry/exit; ProDOS `$3A–$4E` |
| main stack | `$0100–$01FF` | kernel (floor `$0180`, 128-byte budget) |
| main `$0200–$03FF` | | kernel globals; reset-chain page |
| main `$0400–$07FF`, `$2000–$5FFF` | | display pages (text, hi-res), reserved |
| main `$0800–$1FFF`, `$6000–$BEFF` | | kernel code and BSS (serial ring, bounce buffer, path buffers, wait shadows), ProDOS I/O buffers |
| main `$BF00` | | ProDOS global page |
| main LC | `$D000–$FFFF` | ProDOS plus LC-resident kernel (copyin/copyout are fetch-immune to RAMRD there) |
| aux bank 0 (annex) | | PCB array (48 × 16 B), cwd table (3 KiB), signal table, pipe rings (8 × 264 B), virtual-console stores, 80-column aux half, DHR aux pages |
| aux bank 1 | | the shell |
| aux banks 2..N | | one process each: free list from a boot probe, ≤ 46 entries (≤ 47 processes) |
| aux banks past the free list | | `SYS_POOL` data pool, lent whole (≤ 80) |
| every process bank | `$0000–$01FF` | private ZP and stack; liba owns ZP `$E0–$FF` |
| | `$0200–$07FF` | argv block (`ARG_MAX` 1,280 B) |
| | `$0800–$BEFF` | text, data and heap (46,848 B) |
| | `$BF00` | optional MLI compatibility overlay |
| | LC `$D000–$FEFF` | 15.75 KiB per process, both `$D000` banks |
| | `$FF00–$FFFF` | kernel stubs and vectors, stamped at creation |
| I/O | `$C000–$CFFF` | always main; never process memory |

### 3.2 Physical versus addressable memory

- **Physical:** a RAMWorks IIII 4 MiB should present 64 banks. That
  is expected from its size; the real card's bank count and aliasing
  are unverified until `bankprobe.po` runs on it.
- **Allocation:** 1 annex bank, 1 shell bank, ≤ 46 process banks, and
  the rest (16 on 64 banks) in the pool. Main RAM stays the kernel's.
- **Addressable by one process:** about 62 KiB (46,848 B below
  `$BF00`, 15.75 KiB of LC RAM, 1.5 KiB low), **regardless of card
  size**. A program cannot address more than one bank: `$C073` switches
  the whole 48 KiB at once, code and stack included. ADR-0017 records
  why mapping pool banks into a process was rejected.
- **Larger data:** goes through `SYS_POOL` READ/WRITE/COPY (kernel
  BankCopy) or SDK helpers. Executables larger than ~46 KiB need
  overlays: the program loads code from a file or the pool into its
  own bank, as the shell's LC overlay already does [D].

### 3.3 Cross-bank copy costs

| Operation | Cycles/byte | Source |
|---|---:|---|
| BankCopy, main ↔ bank (one window) | ~18–20 | [D] |
| BankCopy, bank ↔ bank (bounce through main) | 39.07 | [D], hardware-inherent with one `$C073` |
| pipe transfer | 92–128 | [D] |
| 512-byte MLI read into a process | 64–76 (includes the device) | [D] |
| VirtIO-65 FIFO → any bank (no bounce: I/O space is always main) | 12–15 | [M], sim65 |

Opportunities:
- **Device to process bank directly.** Data from a card at
  `$C0nX`/`$C800` can be stored straight into a process bank in one
  pass, because I/O reads are unaffected by RAMRD/`$C073`. Today's path
  is device → ProDOS buffer in main → BankCopy → process.
- **System-call argument copying.** It is 45% of a one-byte write
  [D]. Registers or a stack-passed parameter list, as ARCHITECTURE.md's
  original option (ii)/(iii), would remove most of it for the
  hottest calls.
- **Copy-free pipes.** Lending a pool bank's page instead of copying
  would cut pipe costs, but needs page ownership tracking; deferred.

### 3.4 Bank-switch frequency [M]

186 `$C073` writes per second during the workload; 165 per second
during boot. Each write strobes the paddle timers. That's harmless for
maux but noted for joystick use [D].

### 3.5 What protection is realistic

With no MMU and no privileged mode, nothing stops a deliberate write to
`$C073` or `SEI`. What can be provided to cooperative programs:

1. **Default isolation by construction:** separate banks, ZP and stacks
   (exists).
2. **Kernel argument validation:** range checks on every user pointer
   (exists for copyin/copyout and `SYS_POOL`), refusal of `$C000–$CFFF`.
3. **Owner checks on kernel objects:** pool handles by PID, pipe and
   fd ownership (exists for the pool).
4. **Canaries:** a stack-floor canary and an `$FFxx` stub checksum,
   verified at context switch or on a slow tick; detects, not prevents.
   Cost estimate [E]: ~30 cycles per check of one byte and one page
   address.
5. **Hardware assistance from a peripheral** (future): an FPGA or
   RP2350 card that watches the bus could flag writes to protected
   ranges (A2FPGA sees the whole bus; A2Pico does not, see §6). It can
   only report or reset, not prevent the write.

Claims of "process protection" beyond 1–3 should not be made.

## 4. Memory ownership and integration safety

The combined A2MON image showed how independently written subsystems
collide: overlapping buffers, and zero-page pointers shared by intent
in one place and by accident elsewhere. Agent 1 fixed the combined
image with a dedicated checker (`scripts/check-ssc-native-layout.py`).
maux already has the right kind of mechanism: `check_kbss`, the kernel
ledger (KLEDGER) and `check_modules` budget every kernel symbol and
fail on drift.

Rules proposed for maux work in this repository:

1. **One owner per range, written once.** Every new kernel buffer,
   zero-page byte or table goes into maux's `inc/mm.*.equ` and the
   KLEDGER table **in the same patch**. A patch that adds storage
   without updating the ledger fails `check-kledger`.
2. **Zero page by address space.** Kernel ZP (main) and process ZP
   (each bank) are different memories. A checker must know which space
   a symbol lives in before calling two symbols at `$EC` a conflict.
   liba's `$E0–$FF` and the kernel's slices are the only claims; new
   drivers borrow from the kernel slices by name, never by literal.
3. **Interrupt-time state.** Anything an ISR touches is main RAM (or
   main LC) and declared volatile in its header, with the masking rule
   that protects it. ISRs must not assume a bank: save and restore
   `$C073` through the kernel's `curbank` shadow.
4. **Device buffers.** Packet, block and compression scratch buffers
   belong to their driver. They live in pool banks or the annex, are
   reached through BankCopy or the device window, and are never shared
   with another driver's scratch.
5. **Temporary mappings.** A routine that writes `$C073`, RAMRD,
   RAMWRT or ALTZP restores the kernel's canonical state before it
   returns or enables interrupts. That is already maux's discipline
   (SCHED.md §5); keep it explicit in every new driver.
6. **Automated checks before merge:**
   - `check-all-host` on the exact patch stack being merged;
   - a symbol overlap check per address space;
   - the existing guards for A2MON images.

§8 shows why rule 6 matters: the combined 0001–0008 stack fails gates
that each patch passed alone.

Reentrancy and interrupt-safety facts [S][D]:
- the MLI is non-reentrant and serialized by a kernel lock;
- kernel bodies are non-preemptible and run masked except around MLI
  calls;
- wakeups are deferred to syscall exit (0007);
- BankCopy masks for at most one 254-byte window (~4.6 k cycles).

A device ISR may therefore only append to a ring and set a wake flag.
Everything else runs at syscall exit or in process context.

## 5. Asynchronous I/O and scheduling

### 5.1 Measured constraints

Run `benchmarks/arch/irq-trace.sh` and `irqscan.py` (MAME 0.285, patched
maux, Mockingboard timer). The workload was boot, then
`ls /bin | sort | wc -l`, `ls -l /bin > /tmp/l`, `wc /tmp/l` and `ps`.
All figures are [M].

| Metric | Boot (5.5 s) | Workload (24.8 s) |
|---|---:|---:|
| cycles with I flag set | 65.7% | 15.6% |
| masked intervals | 975 | 2,625 |
| masked interval p50 / p99 / max (cycles) | 364 / 9,222 / 688,973 | 482 / 9,584 / 22,088 |
| intervals longer than one character at 115200 / 19200 / 9600 | 722 / 352 / 327 | 2,397 / 1,080 / 702 |
| P(an arrival waits > 89 / 532 / 1,064 / 16,700 cycles) | 64% / 60% / 57% / 17% | 14.7% / 11.1% / 9.2% / 0.06% |
| timer IRQs | 35.2/s (timer starts mid-boot) | 59.92/s |
| IRQ handler p50 / p99 / max (cycles) | 364 / 839 / 1,412 | 482 / 2,534 / 2,537 |
| CPU in IRQ handlers | 1.35% | 3.57% |
| `$C073` writes | 165/s | 186/s |

The longest workload masks start in kernel paths after
GET_FILE_INFO and CLOSE MLI calls and end at `EXIT_TAIL`: the kernel
body between an MLI return and syscall exit runs masked.

**Consequences:**
1. **No unpaced multi-byte receive.** With a one-byte receive register
   (the 6551), an interrupt-driven receiver loses a byte whenever
   service is later than one character time. Under this light workload
   that happens to 9.2% of random arrivals at 9600. This is why patch
   0005 grants one byte per credit, and why four credits overran in 9
   of 11 cases [D].
2. **The one-credit protocol is latency-bound on real adapters.** Each
   byte costs an Apple→host→Apple round trip: ≥ 16 ms with the FT232R's
   default latency timer, ~2.2 ms at 1 ms [P]. Modelled ceiling: ≤ ~60
   B/s and ≤ ~400 B/s respectively [E], before host and scheduler
   delays. MAME measured 10–58 B/s with an instant host [D].
3. **Stock maux serial loses data physically.** The tick-polled
   `/dev/ttya0` saves at most ~60 received bytes per second from a
   6551. A 9600 login session would drop most input [E, from the
   documented poll rate].
4. **Per-character interrupts at 115200 are impossible** (one character
   every 88.6 cycles, against a 482-cycle median handler). At 19200
   they cost an estimated 150–250 cycles per byte, 28–47% of the CPU,
   and still lose bytes to masking.

### 5.2 What follows for device design

The fix for points 1–3 is **buffering on the device side**, not a
faster kernel:
- **A2Pico SSC firmware or a VirtIO-65 serial device:** a FIFO in card
  RAM. The original 6551 cannot be given one.
- **Uthernet II's W5100:** 16 KB buffer, TCP offload or MACRAW raw
  frames.
- **Uthernet's CS8900A:** buffers whole frames.

With a buffered device, the scheduler can service I/O in bursts at
syscall exit or on the tick. Masked intervals then only add latency,
not loss.

Kernel work that still pays off, in order:
1. **Unmask between an MLI return and syscall exit** where the kernel
   holds no inconsistent bank state. This would cut the 9–22 k-cycle
   intervals that dominate the tail. It needs the maux owner's
   reasoning on each path.
2. **A bank-agnostic fast ISR.** Save RAMRD/RAMWRT/ALTZP (readable at
   `$C013`/`$C014`/`$C016`) and restore `$C073` from `curbank`, so
   BankCopy windows need not mask. [E] about 60–80 extra cycles per
   interrupt.
3. **Shorter BankCopy windows while a serial device is active**: a
   chunk size chosen at run time.

### 5.3 Scheduling for responsiveness

- **Keep the timer tick for fairness; do I/O work at syscall exit**
  (0007's model).
- **Prefer receiver-paced bursts over interrupts per byte:**
  - the kernel grants a credit for N bytes;
  - the device delivers them into its buffer;
  - one interrupt or tick wakes the reader, which drains the batch.

  My SSC work measured 64 cycles per byte for a polled burst at 115200
  [P]. A process doing that blocks the scheduler for the burst, so
  burst length bounds interactive latency: 247 bytes ≈ 16 k cycles ≈
  16 ms, one tick.
- **Wait queues:** keep maux's wait channels (`SCHED_SLEEP`/`WAKEUP`),
  one channel per device queue. Completion wakes its channel at
  syscall exit.
- **Timeouts:** the tick already serves sleep deadlines (`SYS_SLPUNTIL`).
  Device requests should carry a deadline in ticks, checked on the
  tick.
- **Cancellation and process exit:** must complete or cancel every
  outstanding request. 0006 does this for the SSC lock. The VirtIO-65
  prototype shows the general rule: every request completes exactly
  once, with `StCancelled` or `StReset` if it never ran (§6).
- **Polling is not idle time.** A process spinning on a status register
  owns the CPU; account it as process time, and prefer sleeping on a
  channel woken by the tick or IRQ.

## 6. Device and driver interfaces

The proposal is in [virtio65.md](virtio65.md); the principles are
summarized here.

1. **Applications use Unix objects only:**
   - file descriptors with `read`/`write`;
   - one device-control call (an `ioctl`-like `SYS_DEVCTL`, op + small
     parameter block);
   - sockets as fds (a kernel file kind, as networking.md already
     anticipates);
   - mounts.

   Backends are selected by the kernel, not by recompiling
   applications.
2. **Two kernel driver shapes**, both small tables of entry points with
   no object model:
   - **Character/stream driver** (`open`, `close`, `read`, `write`,
     `ctl`, `poll`, `isr`): console, serial, entropy, sockets, timers,
     accelerators.
   - **Block driver:** keep **the ProDOS driver contract** (`$42`
     command, `$43` unit, `$44/45` buffer, `$46/47` block), because
     ProDOS remains the filesystem. Loop devices already use it.
     New block backends (VirtIO-65 block, network block, compressed
     volumes) become ProDOS-shaped units, and maux sees them through
     the MLI unchanged.
3. **Readiness:** add `poll`/`select` over fds (a readiness bitmap per
   driver, sleeping on the drivers' channels). Without it, interactive
   network programs must spin. networking.md lists this as the gap
   blocking interactive terminals.
4. **Registration:** a static table built at boot from probes, as
   timers and the SSC are probed today. Dynamic loading is not worth
   its memory.
5. **Offloaded versus native:**
   - Sockets: native TCP/IP and an offloaded socket service implement
     the same socket file kind.
   - Storage: native ProDOS on a local block device and a remote block
     service are both block units.
   - Decompression: the bounded ZX02 decoder and a card's decoder serve
     the same `SYS_DEVCTL` operation.

## 7. Observability

Agent 3's 0008 already measures:
- ticks, idle ticks and kernel ticks;
- context switches and syscalls;
- MLI reads/writes, pipe reads/writes, spawns and forks;
- bank, pool, OFT and pipe occupancy;
- per-PID CPU ticks.

That covers `ps`, `top`, `free`, `uptime` and most of `vmstat`.

Missing counters, with their modelled cost:
- **Interrupt-masked time.** Read the 6522 T1 counter at each mask
  and unmask: ~40 cycles × ~106 intervals/s ≈ 0.4% of the CPU [E];
  build-time option.
- **Cross-bank bytes.** One 16-bit add per BankCopy call (~10 cycles
  per call, not per byte) [E].
- **I/O wait time.** Ticks spent blocked on device channels, per
  process.
- **Per-device counters:** bytes, requests, errors, queue high-water
  marks, overruns. Patch 0005's `NETOP_STATS` is the pattern.
- **Network counters:** retransmits, socket memory. These belong to
  Agent 1's stack and should be exported through the same call.

Counters stay unsigned and saturating or wrap-documented. Tools report
only measured counters and print `n/a` where a counter does not exist;
nothing is inferred.

The emulator trace analysis (`irqscan.py`) and MAME profiling remain
the ground truth for costs. Hardware tracing (game-port probe, passive
FPGA bus capture) stays on the roadmap.

## 8. Combined patch stack: 0001–0008

Patches 0001–0007 (main) and 0008 (Agent 3) apply cleanly to
`599db10` and build. The flat kernel image is 33,726 bytes, against
32,766 without 0008 [M]. maux's `check-all-host` on the combined
stack:
- **4 known failures**, documented in `os/maux/README.md`:
  `check-host-sweep`, `check-dialect`, `check-stagebin`,
  `check-e2e-host`;
- **4 additional failures:**
  - `check-modules`: 11 lines over real Merlin's 64-character limit
    and one EQU forward reference in an immediate operand, which real
    Merlin-8 refuses;
  - `check-kledger`: KLEDGER table stale;
  - `check-teeth-patterns`;
  - `check-nas-selfmake-image`.

**Control run** on 0001–0007 alone, same tree and host: only the 4
known failures [M]. **All four additional failures come from patch
0008**, each with a small, specific cause in the gate logs:

| Gate | Cause | Effect |
|---|---|---|
| `check-nas-selfmake-image` | `prockstat.s` uses `LZ_HELD`, an equate local to `lazyfree.s`, across modules; maux's REL linker cannot export equates | **breaks maux's native self-hosting build** |
| `check-modules` | 11 new lines over 64 characters, and one EQU forward reference in an immediate operand | real Merlin-8 refuses the unit; the dual-assembly path regresses |
| `check-kledger` | `docs/KLEDGER-TABLE.md` not regenerated (32,385 → 32,767 listing lines) | the kernel memory ledger no longer matches the kernel |
| `check-teeth-patterns` | 0008's edit to `process2.s` breaks `teeth_fdact.py`'s exact-text anchor for `jsr PRC_FDACTIONS` | one of maux's mutation tests can no longer prove the fd-action gate has teeth |

These are reported for Agent 3; nothing here changes 0008. Each is a
small fix: move `LZ_HELD` to an equ file, wrap the lines, regenerate
the ledger, update the anchor. **0008 should not merge until
`check-all-host` on the exact 0001–0008 stack is back to the 4 known
failures** (rule 6, §4).

## Reproduce

```sh
os/maux/build.sh patched                      # 0001-0007 play image
benchmarks/arch/irq-trace.sh                  # ~4 min, ~480 MB trace in build/arch/irq
python3 -I benchmarks/arch/irqscan.py build/arch/irq/trace \
  --listing third_party/src/maux-patched/build/MAUXPLAY.SYSTEM_Output.txt \
  --split 5620000 --json build/arch/irq/irqscan.json
benchmarks/arch/vio65/run.sh                  # sim65 driver primitives
go test -run CostReport -v ./internal/vio65   # transport cost model
```

Measured result files are in `benchmarks/results/arch/`.
