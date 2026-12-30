# History of Wozix
<!--
SPDX-License-Identifier: CC-BY-4.0
-->

Wozix is an experimental, Unix-like, multitasking operating system for the Enhanced Apple //e, built on the `maux` kernel. This document is a curated public history: the engineering story, architectural discoveries, failed experiments, measurements, and a clear disclosure of how the public history was extracted from a larger private engineering record.

Dates below are in 2026 and use the historical engineering record. They describe when work happened, not a release schedule or a promise of future dates.

## 1. Starting point: `maux` on real Apple II hardware

Work began on **29 November 2026** with a reproducible build of upstream `maux` v1.0 (Matt Jenkins and contributors, MIT; pinned commit `599db109a251b7e774198aaeadbb632b77592975`, released 2 November 2026) and a boot test under MAME 0.285 with an Enhanced Apple //e profile. The immediate practical facts were:

- `maux` is an early-Unix design where each 64 KiB RamWorks bank can hold a process; ALTZP gives each bank its own zero page and stack.
- It has no memory protection by design: isolation is for correctness, not security. Any process can flip Apple II soft switches.
- Upstream v1.0 fixed the process free list at 15 processes and had no networking stack or native C compiler; it reached the filesystem through ProDOS MLI.
- The public upstream release `MANIFEST.json` names a commit (`497b85b`) absent from the flattened six-commit public repository. The public tag `v1.0` (`599db10`) still reproduces the release image bytes; this caveat is retained for honesty in [LINEAGE.md](LINEAGE.md).

Within two days the project had built its own **RAMWorks bank probe** (MAME's RamWorks III model reported 128 banks; physical RAMWorks cards were probed more carefully), verified **4 MiB** operation on a real card, and brought up physical serial commissioning on a stock Apple //e: bidirectional Applesoft serial at low speed, then **115200-baud Super Serial Card transport** qualified on real hardware. Native NMOS TCP, HTTP, and bounded IPv4 datagrams followed as early checkpoints. The early physical work established a rule that still holds: host models and emulators are useful, but physical hardware is its own evidence class.

## 2. Discovering what the 65C02 actually needed

### Per-process banks and a scheduler that survives contention

Upstream `maux` was extended with a non-destructive boot-time bank probe, a larger process ceiling, and per-process RAMWorks banks. A bank-count matrix covered 8- to 128-bank expansions; a one-boot 4 MiB (64-bank) qualification followed on the physical card. This exposed a practical operating-system choice: with no MMU, every process gets a bank for correctness, while kernel-side critical sections and bank-copy helpers must remain interrupt-safe and deterministic.

Several scheduler ideas were tested and **rejected** after measurement rather than kept because they looked plausible:

- Early scheduler drafts were withdrawn after a net benchmark showed no useful win.
- Scheduler experiment 3, age-bounded wake priority, was rejected.
- A flat scheduler state column, a 6-byte free-PID bitmap, and other state-shuffling variants were rejected on source audit before commit; a blocked-sleeper bitmap was retained where it proved useful.

### The LLVM-MOS size-optimization surprise

On **1 December 2026**, a size-optimized (`-Os`/`-Oz`) LLVM-MOS build dropped an incoming-argument compare and reused flags from a prior callee-saved byte — a real compiler miscompile in the tested shape. It was reproduced in simulators and MAME, isolated to a narrow condition, and repaired locally with a small CmpZero patch; stock optimization levels `-O0` through `-O3` and cc65 passed the same tested shape. The lesson: always have a host/emulator oracle that is independent of the optimization level, and never assume a compiler's flag reuse is sound on a 65C02.

Separate upstream C-library discrepancies were also reproduced against pristine toolchains (stdio `ungetc` EOF handling, flush-after-error hazards, cc65 `fputs` not setting `ferror`, repeated `fgetc` at EOF, and an upstream `maux` pipe-allocation leak on error paths). Local workarounds were kept; nothing was submitted upstream without separate owner authorization.

### Boot without ProDOS: `a2boot` and the direct Minix boot

The ProDOS dependency was a practical and licensing obstacle. On **11 December 2026** the direct-boot path reached a major milestone:

- **`a2boot` Phase A** built the two-stage bootloader (stage 1 437 B and stage 2 8,686 B; 9,123 B total).
- **Phase B** booted a ProDOS-free `maux` kernel under `a2boot`, reaching `msh` login, `HOME`/`PATH`, `statfs`, `link`, and an `[ OK ]` boot summary.
- The A2K1 container carried the production kernel in ten linked segments; the direct Minix v2 filesystem lived in the top RamWorks banks, later with a dedicated KEXT bank on cards with 9+ banks.
- A direct-boot workstation card followed, containing native tools, classic tools, manual pages, and a serial/X11-oriented remote terminal prototype.

The direct path uses the kernel's `$BF00` compatibility trap redirected to glue, a Minix v2 VFS in RAMWorks banks, 512 B SmartPort callbacks, a 4 KiB LRU zone cache, and no heap allocator. A direct kernel is not automatically smaller or simpler than the ProDOS path; it is a series of hard memory budgets. Keeping the flat kernel, LSEG/LSEG2, KSEG, Bank-1 Language Card island, copy-in page, VFS bank, and KEXT bank inside their address windows is an ongoing engineering constraint, verified by host ABI gates.

## 3. Networking: from serial plumbing to chip sockets

On **12-13 December 2026**, the project added W5100 micro-driver support and configuration tools, the A2CoGS micro-driver (`/lib/drv/cogs.drv`) and controller tool, direct kernel socket descriptors, and `httpd` on chip sockets with the serial gateway as a fallback.

The architectural discovery was that on a 1.023 MHz 65C02, the fastest network path is often not a 6502 TCP stack. The machine can use:

- **W5100 hardware TCP/UDP/IP sockets** on an Uthernet II card, driven by a small micro-driver and kernel socket descriptors (`ksock`), with a serial gateway fallback for HTTP(S) and allow-listed TCP;
- **A2CoGS Slot-6 offload**, an RP2350/W5500 bridge whose register/FIFO interface lets the card process TLS, HTTP/JSON, hashing, and other work near the data, exchanging compact results over the slow Apple II bus;
- **serial gateway frames** over the Super Serial Card with explicit flow control and per-process connection identity, so a host can provide TCP, HTTP(S), DNS, and TLS while the Apple remains interactive.

Physical baselines recorded W5100 UDP bursts and concurrent socket clients; the A2CoGS path was measured at roughly 11.5 cycles/byte for the driver path, while the card's FIFO ceiling on the physical 1 MHz bus was only about 12-15 KiB/s. This is why moving bulk bytes to the card rarely wins by itself; compact results and local processing matter. Serial knowledge also accumulated through failed experiments: an emulator reply window greater than one failed on the 6551 model, and millisecond interrupt-disabled Ethernet bursts could drop serial bytes at 115200 baud, so bounded interrupt-enabled windows became the rule.

## 4. Naming, branding, and the public introduction

The **Wozix** name and Rocky the raccoon mascot appeared on **14 December 2026**; user-facing branding landed on 16 December, `uname` adopted the `Wozix` sysname, and `/boot/wozix128` became an auto-select path. The existing public repository was created on 14 December 2026 and received its two introduction commits on 29-30 December 2026: the README, original winged-WZ/Rocky artwork (`assets/wozix-rocky.png`), December retrospective, and reference hardware description. Those two public commits and their files are preserved verbatim; the curated history described below is a separate extraction. The project's licensing and branding policy is recorded in [LICENSING.md](LICENSING.md) and [BRANDING.md](BRANDING.md): Wozix software is MIT-licensed, original Wozix documentation is CC-BY-4.0, and the Rocky artwork/logos/wordmarks are excluded from both licenses and mapped to `LicenseRef-Wozix-Branding`.

## 5. Practical speed, rejected optimizations, and benchmarks

The **19-23 December** usability work produced the project's best-known **physical** before/after numbers. They came from different builds rather than isolated single-patch tests, and are reproduced in [PERFORMANCE.md](PERFORMANCE.md) with that caveat:

| Physical shell/boot measurement | Before | After |
|---|---:|---:|
| Cold boot to remote login ready | 85.24 s | 72.77 s |
| `ls /` cold | 8.86 s | 3.41 s |
| `ls -al /` | 14.53 s | 5.16 s |
| `du /bin` | 20.25 s | 6.65 s |

The 23 December test exercised serial, network, and two additional shells — four concurrent shells, not four simultaneous network logins. That distinction was recorded instead of smoothing it over.

Other wins and dead ends from the optimization record:

- **Kept:** a shared spawn path (`maux_spawn`) replaced fork-plus-exec, cutting a remote-terminal startup stall from about 1.33 s to 25 ms; batched TUI updates reduced a remote terminal start from 1,572 to 224 wire bytes and cut cycle counts by about 93.9%; a sequence-number pair table cut roughly 15.5M to 7.27M cycles; hexdump row batching cut roughly 18.3M to 5.5M cycles; native `sbase` ports passed GNU differential tests; a 16x literal unroll of a fixed 256 B bank-stamp routine cut 3,655 to 2,935 cycles (about 19.5%) for +105 bytes.
- **Rejected:** an 8x SmartPort/pipe unroll and an 8x W5100 ring unroll; the latter cost +166 B, overlapped CoGS at `$F000`, made 64 B bursts 1.31-1.47% slower, and helped 128-256 B bursts only 1.28-2.23%. An operand-unrolled bulk-in copy modeled 7-12% below the 15% bar and a later x8 Bank-1-island retry made every measured command slower. Stride-64/stride-16 zero-page fills were below or dominated by stride-32. A two-copy RamWorks VFS cache cost 14,035 cycles per bounced block versus 7,071 for the direct Bank-59 copy — 6,964 extra cycles against roughly 5,440 available at 96 KB/s — and was rejected.
- **Userland dead ends:** a manual uptime formatter was 42% slower than SDK `snprintf`; custom quicksort/mergesort `bsort` variants were 26.6% and 42.3% slower; a forced-inline `vmstat` formatter was 29.2% slower; `base64` buffering alone saved only 2.2% against a 15% threshold; a 16-bit `du` fast path gained 2.0%; unchecked hexdump/chunked-read changes gained 0.9%; post-decode `getline` handling was rejected because CR line boundaries are semantic. Rejections were kept in the record so later workers did not rediscover them.
- **Shared memory alone is not faster:** bank switching, LCD/Language Card mapping, and soft-switch side effects make cycle accounting subtle. Direct kernel FD lookup moved from 221 cycles to 60-62 cycles with indexed auxiliary-bank columns; a negative-entry `resolved[]` path cache saved 32.1% of cycles and 70.7% of reads at a cost of 18 bytes; an indexed eight-store Bank-59 clear saved about 80% of cycles for 64-1,024 B clears and freed 72 bytes.

## 6. Late December: WPU offload, WozGL, and the CRT problem

The **17-26 December** work built a work-processing unit (WPU) path in FPGA RTL and RP2350 firmware: passive A2FPGA bus-trace capture/replay, a streaming reducer with configurable 1/2/4 lanes, a flight-recorder profiler with a pre-event crash ring, an armed A2Pico2 Slot-1 mailbox/FIFO path, and a standard pre-flash qualification/safety packet. A physical Slot-1 qualification baseline was published from real hardware. A key physical result was hashing offload: a warm 64 KiB `sha256sum` fell from 178.60 s to 15.98 s (11.18x, including file reading; cold 179.36 s to 17.08 s), and CRC-32 fell from 93.36 s to 14.56 s, with 40/40 bit-exact matrix checks. The surprise was that once hashing became fast, **76-80% of marginal streaming time was Minix v2 I/O**; moving data became the next bottleneck. A later linked-image audit corrected an earlier optimistic RP2350 graphics-arena headroom claim from about 81.8 KB to 56,016 B (still 15,056 B above the 40,960 B floor), and showed that a second 20,480 B wire buffer would drop below the floor. Both the initial claim and the correction remain part of the record.

On **28-29 December**, WozGL and the `wozcube` prototype turned the graphics goal into code. WozGL is an **experimental fixed-point drawing facade — explicitly not an OpenGL implementation** — that sends small geometry requests to a CPU reference or coprocessor. It gained 16-color mixed-mode Lo-Res and Double Lo-Res backends, a fixed-point geometry engine with four meshes, and host oracle tests. A spinning low-resolution torus ran on real hardware as recorded in the public retrospective. The reminder attached to that demo: emulator transfer timings are not physical frame rates.

Native HGR/DHGR work exposed the central late-December architectural discovery. The direct flat kernel had **no free gaps** in main RAM `$2000-$5FFF` (both hires pages were 100% kernel code/data), and Double Hi-Res also needs Aux Bank 0 `$2000-$3FFF`, where the virtual-console stores lived. The path forward became **Option C**: relocate the flat kernel into banked RAM, reserve a dedicated KEXT bank on 9+ bank cards, move `VCS_C0..C3` to KEXT `$8000-$BFFF` before any console store is used, bracket every `80STORE`/`PAGE2`/`$C073` switch in interrupt-disabled kernel code, and fail closed for DHGR on 4-8 bank systems. The first step landed on 29 December with the Option C PR1 dedicated KEXT bank and a 4-byte `bra`-tail headroom reclaim; a WozGPU portable C99 rendering core, dual N-2 destination shadows for dirty-span updates, and A2Pico2 HAL/CMake integration followed. Native HGR presentation and a CPU-reference WozGL wireframe landed; DHGR under live Wozix and a physical CRT demo remain work in progress, as stated in the public retrospective.

## 7. Curated Public History Extraction Disclosure

The historical engineering repository was private and contained 2,553 commits on the extraction source ref, including private lab coordination, CI configuration, evidence, benchmark results, host paths, hardware identifiers, and third-party material that cannot be published. The public history is therefore a **curated extraction**, not a byte-for-byte mirror of that private history.

The extraction is deterministic and was built from an immutable bundle with fixed path rules, fixed epochs/time zones, sorted Git trees, no wall-clock input, and no network access:

- **2,553** original commits were evaluated; **2,444** sanitized commits were retained; **109** commits became empty after path/scrub filtering and were dropped. A mapping from every original commit to its retained sanitized commit (or dropped status/ancestor) is retained in the release-engineering records for audit.
- The curated public tree contains **3,555** kept paths; **3,490** blobs were scrubbed during extraction, and excluded paths include GPL/proprietary test programs, upstream MAME patches, ROM/disk images, private CI/coordination/evidence/benchmark-result files, historical compiler/build artifacts, and fetched toolchains.
- Commit and tag metadata was sanitized: private email/domain identities were normalized to placeholder invalid domains, the maintainer identity was normalized, private host/IP/serial and internal-task references were scrubbed, tags/signatures were stripped, and messages were rewritten where needed.
- **Rewritten commits are sanitized replay commits, not the original signed Git objects.** No retained commit is claimed to be byte-identical to its original private counterpart, and no original signature is carried forward.
- The two existing public commits (`1a31ef90...` and `f8e011a7...`) and their files — README, `assets/wozix-rocky.png`, and `docs/retrospective-2026-12.md` — are preserved separately and are not overwritten or imported by the extraction. Publication must union the existing public baseline with the extracted tree non-destructively.

This disclosure is part of the public record. Wozix discloses AI-assisted development transparently; it grants licenses only for rights it actually holds, does not manufacture authorship claims, does not represent AI agents as legal copyright holders, and does not assert that every generated line is independently copyrightable. Authentic commit metadata is preserved subject to privacy and publication gates (see [DEVELOPMENT.md](DEVELOPMENT.md) and [LICENSING.md](LICENSING.md)). Milestone dates and stories above are curated from the engineering chronology and the public retrospective; where the private record had internal task labels or host details, those details are omitted rather than invented. A successful curated history is one that lets a reader see what was tried, what failed, and why the remaining design is credible.

## 8. Where to read next

- [LINEAGE.md](LINEAGE.md) — exact source and binary lineage from `maux`, with counting definitions.
- [ARCHITECTURE.md](ARCHITECTURE.md) — direct boot, memory map, VFS, networking, and graphics.
- [PERFORMANCE.md](PERFORMANCE.md) — evidence-labelled before/after numbers and their limits.
- [DEVELOPMENT.md](DEVELOPMENT.md) — AI-assisted methodology, human hardware validation, and current experimental status.
