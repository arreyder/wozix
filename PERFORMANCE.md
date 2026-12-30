# Performance
<!--
SPDX-License-Identifier: CC-BY-4.0
-->

This page records Wozix performance measurements with strict evidence labels. **A modeled cycle ceiling is not physical frame rate. An emulator timing is not physical hardware throughput.** Numbers below are historical snapshots from named builds or models; they are not promises for future builds, and different builds were not always controlled single-patch comparisons.

## 1. Evidence classes

| Label | Meaning | What it can prove | What it cannot prove |
|---|---|---|---|
| **PHYSICAL** | Timed on the real Enhanced Apple //e reference hardware, with the hardware/firmware/build noted | End-to-end behavior and wall/cycle cost on that physical machine and configuration | Universal speed across cards, cables, or future software; isolated patch causality when builds differ |
| **EMU** | Measured under MAME 0.285 or another emulator model (e.g., Apple IIe/RamWorks/Mockingboard profile) | System-level behavior under the emulator's device models; fast regression checks | Physical bus/card timing, physical display frame rate, real card firmware quirks, exact real hardware latency |
| **SIM/HOST** | Cycle-accurate host 65C02 models (`a2emu65`, `sim65`, `mos-sim`), host microbenchmarks, host differential tests | Deterministic instruction/cycle costs in the modeled state, output equivalence, host algorithm costs | Full-machine end-to-end physical behavior; video scanner/soft-switch effects that the model omits |
| **MODEL/SYNTH** | Analytic cycle/resource model, static analysis, synthesis/area estimates, or projected budgets | Design comparisons under stated assumptions; feasibility bounds | Measured physical throughput/frame rate; exact linked image size when a real build is available |

## 2. PHYSICAL — shell and boot usability (December 19-23)

These are the public retrospective's physical measurements. They came from **different builds** across the usability work, not isolated tests of one patch; treat them as end-to-end progress on the same reference hardware, not as a per-change speedup.

| Physical measurement | Before | After | Change |
|---|---:|---:|---:|
| Cold boot to remote login readiness | 85.24 s | 72.77 s | 14.6% faster |
| `ls /` (cold) | 8.86 s | 3.41 s | 61.5% faster |
| `ls -al /` | 14.53 s | 5.16 s | 64.5% faster |
| `du /bin` | 20.25 s | 6.65 s | 67.2% faster |

**Concurrency caveat:** the 23 December run exercised serial plus network plus two additional shells — **four concurrent shells** — not four simultaneous network logins. This distinction is part of the published retrospective and is retained here.

## 3. PHYSICAL — WPU hashing offload

On the physical reference machine with an A2Pico2 Slot-1 WPU path, using 512 B chunks and a 64 KiB workload (timings include file reading):

| Physical workload | Software (65C02) | WPU offload | Speedup / result |
|---|---:|---:|---|
| `sha256sum` warm 64 KiB | 178.60 s | 15.98 s | 11.18x |
| `sha256sum` cold 64 KiB | 179.36 s | 17.08 s | 10.50x |
| CRC-32 warm 64 KiB | 93.36 s | 14.56 s | 6.41x |
| SHA-256/CRC-32 matrix across Minix2/tmpfs and software/WPU | — | — | 40/40 bit-exact |

**Interpretation boundary:** after hashing became fast, **76-80% of marginal WPU streaming time was Minix v2 I/O**, not hashing compute. The next bottleneck is moving data from storage through the filesystem to the WPU/Apple bus. This is a physical baseline from a specific firmware/build; it is not a claim about all WPU workloads or the later graphics core.

## 4. PHYSICAL — networking and coprocessor baselines

Recorded on physical reference configurations:

- **W5100/Uthernet II:** roughly **94.2 KB/s** UDP burst in the recorded physical playbook baseline.
- **A2CoGS stock firmware 1.51:** **11.5 cycles/byte** for the CoGS driver path in the recorded physical playbook baseline.
- **Physical CoGS/W5100 baseline:** stock CoGS firmware 1.51 and Uthernet II sockets; recorded **6/6 HTTP 200** responses, three-client concurrency, and roughly **82-83% idle CPU** under that baseline workload.

These are baseline snapshots with specific card firmware and test recipes. They do not establish internet-facing security, universal throughput, or W5100/CoGS equivalence across drivers. On the physical 1 MHz bus, streaming bulk data through a coprocessor FIFO is constrained (roughly 12-15 KiB/s recorded for the stock CoGS FIFO ceiling); compact results and local card-side processing are the design response.

## 5. EMU — emulator qualification numbers

The following were measured in emulator qualification (MAME 0.285 Apple IIe/RamWorks/Mockingboard profiles unless noted) and are **EMU** evidence:

| Emulated comparison | Serial gateway path | Direct chip-socket path | Emulated result |
|---|---:|---:|---|
| Raw throughput (KB/s, pair of directions) | 7.3 / 7.9 | 48.2 / 47.8 | **6.5x** raw throughput |
| `httpd` throughput (KB/s) | 0.40 | 6.66 | **~17x** faster |

Additional emulator-qualified facts often referenced during development include RamWorks `rw3` reporting 128 banks and MAME's slot-7 `a2sd` block device. Neither is a physical measurement: MAME's `a2sd` timing differs from the physical Slot-5 A2Pico2 SmartPort card, and emulator socket/transfer timings must not be quoted as physical frame rates or physical network throughput. Where a physical result is wanted, use the PHYSICAL rows above or run a new physical baseline.

## 6. SIM/HOST — cycle-accurate host and microbenchmark results

These are deterministic host/cycle-model results (SIM/HOST), useful for comparing code shapes under the modeled state; they are not end-to-end physical measurements.

| Host/cycle-model experiment | Result | Boundary / note |
|---|---:|---|
| Remote terminal startup batching (`a2xterm`) | 1,572 -> 224 wire bytes; 1,027,728 -> 62,382 cycles (-93.9%) | Host protocol model / cycle emulator; keyboard query 3,680 -> 0 bytes |
| TUI dirty-row cache | Wire bytes cut 63.1% / 60.5% | Host model; depends on update pattern |
| `net.c` table CRC | ~64k -> 15.5k cycles | Host cycle model |
| `seq` pair table + incremental digits | ~15.5M -> 7.27M cycles | Host microbenchmark |
| `hexdump` row batching | ~18.3M -> 5.5M cycles | Host microbenchmark |
| `PRC_STMP_BANK` 16x literal unroll | 3,655 -> 2,935 cycles (19.5% fewer); 14.28 -> 11.46 cycles/byte; +105 B | Host cycle model, fixed 256 B copy |
| FD lookup with indexed aux-bank columns | 221 -> 60-62 cycles | Host/emulated direct kernel; LC RAM mapped |
| Negative-entry `resolved[]` path cache | -32.1% cycles / -70.7% reads at +18 B | Host/emulated VFS model |
| Eight-store indexed Bank-59 zero clear | 79.7-81.1% fewer cycles for 64-1,024 B; freed 72 B | Host/emulated cycle comparison; interrupt gap preserved |
| `maux_spawn` startup stall reduction | 1.33 s -> 25 ms longest IRQ-masked stall | Host/emulated scheduling measurement; physical shell measurements are separate |

`a2emu65` models RAMRD, RAMWRT, ALTZP, `$C073`, and Language Card banks; it does **not** model 80STORE, PAGE2, HIRES, AN3, or the video scanner. Cycle results are exact only for the modeled state; behavior depending on omitted soft switches is **Trusted** from hardware/emulator tests, not proven by the host run. Host results must not be presented as physical frame rates.

## 7. MODEL/SYNTH — projected/modeled results and corrections

- **WozGPU span encoding model:** a page-grouped (`PG`) beat-scanline baseline in modeled cycle comparisons at **19,450 vs 32,869 mean cycles** over four scenes (about **41% lower mean cycles**), and on the wire-torus scene **12,811 vs 18,191 cycles**, bit-exact. This is a modeled cycle comparison, not a measured physical frame rate; it informed the HGR dirty-span encoder default (`merge_gap = 4`).
- **RP2350 graphics SRAM budget:** an early synthesized/estimated headroom claim was about **81.8 KB**; a later linked-image audit measured **56,016 B** headroom (15,056 B above the 40,960 B floor) and showed a second 20,480 B wire buffer would leave 35,536 B, below the floor. The corrected measurement supersedes the earlier estimate for planning; both remain in the engineering history as a reminder to verify synthesized estimates against linked images.
- **Rejected-model lessons:** an operand-unrolled bulk copy modeled 7-12% below a 15% performance threshold and was not kept; a retried x8 Bank-1-island version made every measured command slower. An 8x W5100 ring unroll modeled only 1.28-2.23% gain on 128-256 B bursts (while making 64 B bursts 1.31-1.47% slower, costing +166 B, and overlapping CoGS at `$F000`) and was rejected. A two-copy RamWorks VFS cache model showed 14,035 cycles versus 7,071 cycles direct (6,964 extra vs roughly 5,440 available at 96 KB/s), so it was rejected. These are examples of rejecting plausible ideas before production claims.

## 8. Interpreting and reproducing performance claims

1. **Always carry the evidence label.** PHYSICAL, EMU, SIM/HOST, and MODEL/SYNTH answer different questions.
2. **Record build, hardware, card/firmware, workload, chunk size, cache state, and whether file reading is included.** Warm vs cold and 512 B chunks matter (for example, WPU hashing includes file read; the split between I/O and hash changed after offload).
3. **Do not compare a physical `ls` time against an emulated cycle count without naming the difference.** Different builds and device models are not a single controlled experiment.
4. **Do not present model projections as measured physical ceilings.** WozGL/DHGR work explicitly separates modeled transfer/cycle behavior from physical CRT frame rate; native HGR/DHGR under live Wozix remains in progress.
5. **Keep failed experiments in the record.** Rejected optimizations and dead ends are documented in [HISTORY.md](HISTORY.md) so effort is not repeated and negative results remain honest.
