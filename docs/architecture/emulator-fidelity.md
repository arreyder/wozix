# MAME profile vs. the planned physical machine

Profile `emulator/mame/profiles/target` (MAME 0.285, `apple2ee`).
"Verified" below means exercised by `a2test emu`; everything else is a
documented difference, not an assumption of equivalence.

| component | physical (planned) | MAME target profile | status / difference |
|---|---|---|---|
| motherboard | IIe Rev B, enhanced ROMs (via ROMXe) | `apple2ee` (enhanced, Rev B behaviour) | verified boots ProDOS 2.4.3, maux 1.0, A2osX 0.95. Rev A board (owner's original) cannot do DHGR; MAME has no Rev A model distinction |
| CPU | 65C02 @ ~1.023 MHz | W65C02 @ 1,021,800 Hz | MAME's W65C02 accepts Rockwell + WDC opcodes; our sources assemble as `65SC02` so code that runs in MAME also runs on an NCR/GTE kit 65C02. Per-instruction timing matches the datasheet on every validated case except **ASL/LSR/ROL/ROR abs,X without a page crossing: MAME 7, datasheet/sim65 6** (all four measured; the profiler's datasheet audit found no other difference in ~1.3 M executed instructions). Benchmark-level MAME/simulator differences are explained by code/data layout, not timing (docs/profiling.md section 6) |
| system ROM | ROMXe (selectable images, RTC) | Apple enhanced CD/EF | ROMXe menu, image switching and RTC are **not emulated**. The ROMXe RTC needs its own ProDOS driver (JD Micro "ROMX Clock Driver" v0.96) |
| character ROM | enhanced character ROM (purchased) | 342-0265-a | identical if the purchased chip is the Apple enhanced set; the ROMXce text-ROM image bank 0 matches MAME exactly |
| aux memory | RAMWorks IIII 4 MiB (64 banks expected) | RAMWorks III (`rw3`) | **measured** with BANKPROBE: MAME models **128 banks (8 MiB)**, bank numbers $80-$FF alias $00-$7F. That is twice the target. maux uses fixed banks 1-15 and runs on both; any probed allocator must be tested against a 64-bank limit separately. Run BANKPROBE on the real card first |
| video out | A2FPGA HDMI + mono CRT | MAME renderer (560x192 snapshot) | screenshots come from MAME's core renderer, not an HDMI pipeline; capture-card scaling and A2FPGA colour handling are untested |
| sound / timer | A2FPGA Mockingboard firmware (slot 4) | `mockingboard` in sl4 (Sound/Speech I) | 6522 timers verified (VIA T2 cycle timing; maux timer tier). SC-01 speech ROM is a placeholder; A2FPGA has no speech chip |
| serial | Apple Super Serial Card (slot 2) | absent from `target`; present in test profiles | needs the SSC ROM dump for the card firmware. Profiles `romdump-test` (6551 -> file) and `live` (6551 -> null modem -> TCP socket to a host listener) use a zero placeholder ROM; our programs drive the 6551 directly so the firmware is never executed. The card's "Interrupts" jumper defaults Off and is latched at reset: `A2_SSC_IRQ=on` sets it through a MAME cfg file |
| floppy | Disk II controller + 2 drives (slot 6) | **absent** (`-sl6 ""`) | needs P5/P6 PROMs |
| block storage | A2retroNET (A2Pico, SmartPort) | `a2sd` AppleIISd in sl7 | a2sd is a ProDOS block device with its own firmware, not SmartPort-identical. 65,535-block images must be padded to 65,536 blocks for a2sd |
| network storage | FujiNet via SoftSP (A2Pico) | **not emulated** | TNFS path verified host-side with a Go client only |
| clock | ROMXe RTC | none | ProDOS sees no clock in MAME |
| keyboard | US IIe | 341-0132-d | MAME powers up with Caps Lock engaged; harness `A2_CAPS=off` releases it |

Headless execution: `-video none -sound none -nothrottle`, ~35-40x real
time on this host; snapshots still render via the core renderer.
## Test isolation

MCP batch, live and debugger sessions use per-run directories under
`build/mcp/`. Live sessions have their own SSC fixture, loopback listener
and named container. The live end-to-end test checks only its own
container on shutdown. The MCP audit log appends one record per write.
The debugger uses an ephemeral loopback port that MAME binds at startup.

`a2test emu`, `profile`, `coverage` and `benchmark` reserve the shared
capture tree with `build/run/a2test-mame.lock`. Run these commands one at
a time per checkout. The emulator suite still runs distinct cases in
parallel. MCP tests can run alongside each other or alongside a capture
command. Finish rebuilding shared tools and images before testing.
