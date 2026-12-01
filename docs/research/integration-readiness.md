# Integration readiness: three workstreams into one physical maux (2026-12-01)

**Workstreams:**
- **Agent 1:** physical hardware, native TCP/IP. `main` `cee138d`,
  `integration/ssc-native-tcp` `f0ef921`.
- **Agent 3:** shell, libc/SDK, utilities, accounting.
  `feat/maux-unix` `b199700`, based on `76d0bac`.
- **This branch:** transport, compression and architecture.
  `exp/ssc-highspeed` (merged into `f0ef921`) and
  `arch/maux-architecture`.

Recommendations here are provisional until both active agents reach
integration checkpoints.

## 1. Shared surfaces

| Surface | Touched by | Conflict type |
|---|---|---|
| maux patch series (`third_party/patches/maux/NNNN-*`) | Agent 1 (0005–0007), Agent 3 (0008), future sockets and drivers | patch numbering and order; every later patch rebases on all earlier ones |
| maux syscall dispatch table (`kdisp.s`, `K_DISP_COUNT`) | 0004 (27), 0005 (28), 0008 (29); sockets and drivers next | **number collisions**: the table is linear and contiguous |
| maux flat kernel image budget (main RAM) | 0005–0008 | 0008 dropped an MLI I/O buffer (6 → 5) to fit; further kernel growth competes for the same bytes |
| maux ZP slices, KBSS, annex layout | every kernel patch | ledger drift (`check-kledger`) |
| `sdk/maux` (headers, `net.h`, POSIX layer) | Agent 1 (`net.h`), Agent 3 (POSIX, regex, KSTAT tools) | API shape of sockets versus `net.h`; header conflicts |
| `Makefile`, `cmd/a2test` cases, `tests/` | all | textual merge conflicts; shared emulator case names |
| SSC ownership | A2MON (Agent 1, physical), maux `/dev/ttya0` and the gateway (0005), future `netd` | exclusive modes; slot 3 versus slot 2 |
| Machine profiles (`machines/*.json`, MAME profiles) | Agent 1, Agent 3, deployment | slot allocation (all 7 slots planned) |
| Docs (STATUS, BACKLOG, HANDOFF, ADRs) | all | concurrent edits to the same tables |

## 2. Risk register

Severity reflects the impact on the acceptance target (physical maux
with logins, networking and monitoring) if the risk is ignored.

| # | Risk | Evidence | Severity | Owner | Mitigation |
|---|---|---|---|---|---|
| R1 | maux can't run on the current machine (NMOS) | ~820 65C02-only kernel instructions [M] | blocker | owner (hardware) | 65C02 + enhanced ROM first; keep NMOS work in A2MON |
| R2 | No RAMWorks: no process banks | free list needs ≥ 3 banks [S] | blocker | owner | RAMWorks IIII; run `bankprobe`/`ramtest` before maux |
| R3 | Serial receive loses bytes under maux (one-byte 6551, 9.2% late at 9600) | [M] irqscan; stock polling ≤ 60 B/s | **high** for logins and networking | architecture + Agent 1 | buffered link devices (Uthernet, A2Pico FIFO, VirtIO-65); keep one-credit pacing on the 6551 |
| R4 | One-credit gateway throughput on a real FT232R | 16 ms or 2.2 ms per byte round trip [P] | high for usability | Agent 1 | measure in deployment stage 4; batch credits only with buffered hardware |
| R5 | Patch 0008 breaks four maux gates, including native self-hosting | [M] 0001–0007 control clean | high (silent regression if merged) | Agent 3 | fix before merge: `LZ_HELD` to an equ file, wrap lines, regenerate KLEDGER, update the teeth anchor |
| R6 | Syscall number collisions between agents | linear table; 0008 took 29 [S] | medium | coordination | reserve ranges now (§4) |
| R7 | Kernel main-memory budget exhausted | 0008 removed an I/O buffer to fit [S] | medium | maux integrators | new subsystems as processes (e.g. `netd`) or in pool banks; ledger gate on every patch |
| R8 | SSC in slot 3 is invisible to maux | signature scan reads `$C3xx`, which is internal 80-column ROM [S] | medium | owner + Agent 1 | move the SSC to slot 2 when maux is booted; A2MON doesn't need the ROM |
| R9 | No slot for the Uthernet or a VirtIO-65 card | owner plan uses all 7 slots [S] | medium | owner | ROM-less card in slot 3; consolidate storage (deployment §3) |
| R10 | A2MON 115200 engine timing on a 65C02 | cycle-counted on NMOS [P] | medium | Agent 1 | requalify standalone images after the CPU change |
| R11 | Native TCP stack's ZP and dialect assumptions don't carry into maux | ca65 code with A2MON ZP contracts [S] | medium | Agent 1 | rebuild as an SDK program (`netd`), not kernel merlin32 code |
| R12 | Two socket APIs (`net.h` versus native) | [S] | medium | Agent 1 + Agent 3 | converge on a socket file kind before more clients are written |
| R13 | Mockingboard timer depends on A2FPGA's virtual slot-4 decoding | source-derived [V] | medium | owner | stage 3 check; AppleMouse is the fallback tier |
| R14 | maux docs stale against source (SCHED.md timer, cycle figures) | [S] vs [D] | low | everyone | cite source and fresh measurements |
| R15 | 4 MiB card aliasing unknown | MAME rw3 ≠ IIII [D] | low (probe handles aliasing) | owner | `bankprobe` on the card |
| R16 | MAME 6551 model hides sticky flags and overruns | physical findings [P] | medium for any new serial code | everyone | physical qualification per sy6551-physical-findings.md |
| R17 | Peripheral-side file writes bypass ProDOS caches | design [E] | low today | future | publish-then-mount rule (maux-services §2) |

## 3. Integration milestones

Each milestone is small, testable alone and gated, and is qualified
before the next starts. Physical items need the hardware lease.

| # | Milestone | Gate |
|---|---|---|
| I1 | **Patch-stack hygiene.** 0001–0008 with `check-all-host` back to the 4 known failures; syscall ranges reserved | `check-all-host`, existing MAME maux cases |
| I2 | **Agent 3's userland on `main`'s kernel.** SDK, shell, utilities and KSTAT tools rebased onto `cee138d`+; Unix acceptance suite in MAME | `tests/unix/acceptance.json`, difftests |
| I3 | **Stage-1/2 hardware:** 65C02, RAMWorks IIII, A2retroNET; maux play image boots | first physical maux row (deployment stage 2) |
| I4 | **Preemption:** A2FPGA Mockingboard tick measured against wall time | KSTAT ticks versus host clock |
| I5 | **Serial under maux, physically:** SSC slot 2, IRQ on, one credit; overrun and throughput numbers | `nget`/`anc` byte-exact; counters |
| I6 | **Readiness and socket file kind** in the kernel (`poll`, socket fds), with the gateway backend first | MAME: interactive client + `ps`/`top` in a second console |
| I7 | **Buffered link device:** Uthernet (identified chip) or an A2Pico FIFO channel | link counters; zero overruns under load |
| I8 | **`netd`:** Agent 1's TCP/IP as a maux process behind the socket file kind | MAME, then physical: two remote logins plus a pipeline observed with `top` |
| I9 | **Remote compile and development services** over sockets | `cc hello.c` round trip; atomic publish |

**Interfaces to stabilize first,** because everything later depends on
them:
1. the maux syscall numbering policy and patch order (I1);
2. the KSTAT record layout, since tools and future counters build on it;
3. the socket file kind and `poll` semantics (I6), which unify
   `net.h` and the native stack;
4. the character and block driver shapes (maux-architecture §6) and
   the link-driver interface (maux-services §1).

## 4. Decisions

**Needed now** (no hardware required):
1. **Syscall ranges.** Proposal:
   - 27–31 for existing apple2-lab calls (POOL, NET, KSTAT, two
     spare);
   - 32–39 for networking (Agent 1);
   - 40–47 for devices and drivers (architecture);
   - 48+ for userland support (Agent 3).
2. **Merge rule:** a maux patch merges only when `check-all-host` on
   the exact resulting stack shows the 4 known failures and nothing
   else.
3. **Native TCP/IP goes in as a process (`netd`), not kernel code.**
4. **SSC moves to slot 2 for maux; slot 4 stays empty.**
5. **First hardware purchase priority:** the 65C02 path.

**Can wait for hardware:**
- Uthernet driver design (chip unknown);
- VirtIO-65 card firmware;
- whether the Rev B board is required;
- block cache placement (above or below the MLI);
- the 32 MiB release volume;
- V3/DMA (don't design for it yet).
