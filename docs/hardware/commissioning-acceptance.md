# Physical commissioning acceptance criteria (maux on the Apple IIe)

Integration lead (Agent 2), 2026-12-04. **Release acceptance authority:**
Agent 2.

**Inputs:**
- the acceptance ladder in [maux-deployment.md](maux-deployment.md) §6;
- Agent 3's checklist and `cdiag` utility
  (`qual/maux-small-tasks` `2a1eb99`,
  `docs/hardware/physical-commissioning-checklist.md`).

**Image:** the release image is the latest qualified RC. The diagnostics
image (`cdiag`, `bankprobe`, `ramtest`, `cpipeleak`, `filestress`) is
built separately by Agent 3 and never shipped in a release image.

**Rules:**
- No step is attempted without an **exclusive hardware lease** (owner
  approval).
- Every result is recorded as **physical-IIe verified**, which is never
  inferred from MAME or Apple2TS.
- **A failure stops the ladder:** return to the recovery image, record
  the failure, and do not retry with changed hardware or settings until
  the change is logged.

## Evidence levels (always stated)

| Level | Meaning |
|---|---|
| emulator-qualified | MAME 0.285 integration gate (all RCs to date) |
| secondary-emulator | Apple2TS, advisory |
| **physical-IIe verified** | observed on the owner's machine, with the evidence below |
| host-assisted | depends on a Linux service (`a2netgw`, `a2cc`, TNFS); stated separately from native results |

## Acceptance criteria per step

Each step lists its pass criterion and the evidence to keep: a CRT
photo or capture, the serial log where available, and the image
SHA-256.

| Step | Native or host-assisted | Pass criterion | Tool |
|---|---|---|---|
| 1. inventory and recovery | native | slot and switch photo; recovery image (ProDOS 2.4.3 + A2MON) boots 3/3; checksums recorded | — |
| 2. memory | native | bank count equals the card's capacity (RAMWorks IIII: record the actual banks); aliasing map recorded; `ramtest` **0 errors** on 2 full passes | `bankprobe.po`, `ramtest.po` |
| 3. CPU | native | 65C02 identified; `cdiag` CPU block PASS (RMW abs,X, BCD ADC, flags). **Record** the abs,X shift cycle count: MAME 7 vs Apple2TS 6 (E9) | `cdiag` |
| 4. boot | native | **10/10** cold boots to the maux prompt; `uname -a` reports `65c02`; no hang over 30 s | release image |
| 5. Language Card | native | `cdiag` LC block PASS: bank 1/2 isolation, retention across IRQs, per-bank `fork` isolation; `msh` overlay identity check doesn't trip (no exit 126) | `cdiag`, `msh` |
| 6. stacks | native | `cdiag` stack block PASS: canaries intact; hardware and software SP restored exactly | `cdiag` |
| 7. timer | native | tick rate **59.9 Hz ± 1%** against a wall clock over ≥ 10 min (`uptime` before and after); `polltest` timeout returns after ≥ 30 ticks, never early; `pollstress` PASS. **Record** the VIA T1 latency marker (MAME 169 vs Apple2TS 166 cycles) | `uptime`, `polltest`, `pollstress`, `cdiag` |
| 8. files | native | `filestress 5 4` + 3× concurrent `filestress 4 2` PASS (exercises 0009 buffer lending); host-side `cmp` of extracted files **byte-exact** | `filestress` |
| 9. processes and pipes | native | `cpipeleak` **20/20** at the installed RAMWorks size; `ipcbench` pingpong completes; 100× `sh -c true` with `ps` showing no leaked process | `cpipeleak`, `ipcbench` |
| 10. SDK correctness | native | `ctrunc` **29/29** for both the cc65 and LLVM-MOS builds | `ctrunc` |
| 11. serial | host-assisted (link) | `cdiag -s` decodes the 6551 non-destructively; gateway session at 9600: `nget` byte-exact; overrun counters recorded | `cdiag`, `nget` |
| 12. TCP | host-assisted | `maux-tcp-scale` scenario: 9 peers (8 X + 1 Y) echoed with EOF, gateway counters 9/8/1/0/9/9, judged on **host and peer evidence**, not the guest PASS line | `lctcp`, `a2test scale-audit` peer side |
| 13. editing | native | `vi` and `evi` sessions from `maux-dev-e2e` steps 2 and 7 produce the expected files | `vi`, `evi` |
| 14. remote compile | host-assisted (`a2cc`, trusted local network only) | `maux-dev-e2e` steps 3–9 complete: build, cache hit, invalidation, diagnostics with no partial binary, native `make`; outputs byte-exact against the emulator run | `cc`, `make` |

**Release acceptance for a physical image:**
- steps 1–10 all PASS (the native system);
- steps 11–14 recorded as host-assisted results;
- any deviation from an emulator-qualified number (timing above all) is
  logged as a **physical discrepancy**, not silently accepted.

## Known items to observe (not failures by themselves)

- **E9:** indexed shift/rotate cycle count (MAME 7, Apple2TS 6).
- **VIA timer start-to-interrupt latency** (169 vs 166 cycles).
- **Fork timer loss:** about 94 ticks per ~20 KB fork in the emulator;
  measure on hardware.
- **`SYS_SPAWN` non-preemptive loading** (~1.9 s in the RC3 fork trace)
  affects interactive latency during program loads; measure on
  hardware.
