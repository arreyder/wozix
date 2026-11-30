# MAME profile vs. the planned physical machine

Profile `emulator/mame/profiles/target` (MAME 0.285, `apple2ee`).
"Verified" below means exercised by `a2test emu`; everything else is a
documented difference, not an assumption of equivalence.

| component | physical (planned) | MAME target profile | status / difference |
|---|---|---|---|
| motherboard | IIe Rev B, enhanced ROMs (via ROMXe) | `apple2ee` (enhanced, Rev B behaviour) | verified boots ProDOS 2.4.3, maux 1.0, A2osX 0.95. Rev A board (owner's original) cannot do DHGR; MAME has no Rev A model distinction |
| CPU | 65C02 @ ~1.023 MHz | W65C02 @ 1,021,800 Hz | MAME's W65C02 accepts Rockwell + WDC opcodes; our sources assemble as `65SC02` so code that runs in MAME also runs on an NCR/GTE kit 65C02. Simulator vs. MAME cycle counts agree within ~0.1% on the VIA-timed kernels |
| system ROM | ROMXe (selectable images, RTC) | Apple enhanced CD/EF | ROMXe menu, image switching and RTC are **not emulated**. The ROMXe RTC needs its own ProDOS driver (JD Micro "ROMX Clock Driver" v0.96) |
| character ROM | enhanced character ROM (purchased) | 342-0265-a | identical if the purchased chip is the Apple enhanced set; the ROMXce text-ROM image bank 0 matches MAME exactly |
| aux memory | RAMWorks IIII 4 MiB | RAMWorks III (`rw3`) | MAME's rw3 bank count and aliasing vs. a 4 MiB IIII are **unverified**; maux uses fixed banks 1-15 (1 MiB) and runs on both. Bank-probe experiments must be repeated on hardware |
| video out | A2FPGA HDMI + mono CRT | MAME renderer (560x192 snapshot) | screenshots come from MAME's core renderer, not an HDMI pipeline; capture-card scaling and A2FPGA colour handling are untested |
| sound / timer | A2FPGA Mockingboard firmware (slot 4) | `mockingboard` in sl4 (Sound/Speech I) | 6522 timers verified (VIA T2 cycle timing; maux timer tier). SC-01 speech ROM is a placeholder; A2FPGA has no speech chip |
| serial | Apple Super Serial Card (slot 2) | **absent** (`-sl2 ""`) | needs the SSC ROM dump. Test-only profile `romdump-test` uses a zero placeholder ROM with the 6551 wired to a file |
| floppy | Disk II controller + 2 drives (slot 6) | **absent** (`-sl6 ""`) | needs P5/P6 PROMs |
| block storage | A2retroNET (A2Pico, SmartPort) | `a2sd` AppleIISd in sl7 | a2sd is a ProDOS block device with its own firmware, not SmartPort-identical. 65,535-block images must be padded to 65,536 blocks for a2sd |
| network storage | FujiNet via SoftSP (A2Pico) | **not emulated** | TNFS path verified host-side with a Go client only |
| clock | ROMXe RTC | none | ProDOS sees no clock in MAME |
| keyboard | US IIe | 341-0132-d | MAME powers up with Caps Lock engaged; harness `A2_CAPS=off` releases it |

Headless execution: `-video none -sound none -nothrottle`, ~35-40x real
time on this host; snapshots still render via the core renderer.
