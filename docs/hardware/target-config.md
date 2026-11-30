# Planned physical configuration and commissioning checklist

Everything here is **planned, not verified**. Hardware had not arrived on
2026-11-29.

## Proposed slot map

| slot | card | why this slot | verify on arrival |
|---|---|---|---|
| aux | RAMWorks IIII, 4 MiB | only place it fits | bank count via probe (64 banks of 64K expected), no aliasing; maux runs with banks 0-15 |
| 1 | (free) | maux's interactive runner uses slot 1 for an SSC; keep free for flexibility | |
| 2 | Apple Super Serial Card | conventional serial slot; ROMDUMP, A2MON and maux default; Pascal-signature scan finds it anywhere | DIP switches (baud), jumper block orientation (terminal for null modem), **interrupt enable** (needed by resident A2MONR; MAME models it as an "Interrupts" jumper, default Off) |
| 3 | (empty) | internal 80-column firmware ($C300) stays active | |
| 4 | (empty: A2FPGA's virtual Mockingboard answers here) | Mockingboard software and maux's timer probe expect $C400 | that the VIA really answers at $C4xx with the card in slot 7 (below) |
| 5 | A2Pico + SoftSP (FujiNet) | SmartPort in a lower-priority slot than the boot device | SmartPort unit numbering with two SmartPort cards |
| 6 | Disk II controller, 2 drives | conventional; ProDOS/DOS expect slot 6 | P5/P6 PROM dump |
| 7 | A2FPGA Multicard (Mockingboard firmware for slot 4) | owner's plan: physically in slot 7, virtual Mockingboard at $C4xx | see "A2FPGA in slot 7" below; HDMI capture compatibility |
| (5 or 1) | A2Pico + A2retroNET (local SmartPort) | was planned for 7; moves if A2FPGA takes slot 7 -- autostart scans slots 7 down, so the boot device should be the highest SmartPort | 32 MB (65,535-block) volume acceptance; boot order with A2FPGA in 7 |
| CD/EF sockets | ROMXe | system ROM + RTC | which image is active; ProDOS clock driver (JD Micro v0.96) |
| video ROM | enhanced character ROM | | compare against `342-0265-a` with a chip reader |
| CPU | 65C02 | | **identify the part**: NCR/GTE-class (no Rockwell bit ops) vs. WDC W65C02S (bit ops + WAI/STP). Our code assumes the 65SC02 baseline either way |

## Rev A vs Rev B motherboard

The original 820-0064-A (Rev A) board cannot display double hi-res (widely
documented; Apple offered Rev B swaps; the exact circuit difference is not
re-verified here) and shipped with the unenhanced ROM set. The Rev B board is the development
target; keep the Rev A board as-is (reversible changes only).
Verify on the Rev B board: DHGR (`build/disks/dhgr.po`) and 80-column text
(`text80.po`) before trusting video tests.

## Component by component, both boards

Bring each part up alone on a known-good minimum (board, CPU, enhanced
ROMs, monitor, keyboard, one boot device), add one card at a time, and
repeat steps 1, 3 and 4 below after each addition. Run the same images on
the Rev A board (unmodified; reversible changes only) and record both:
the board revision is the only variable.

| diagnostic | image / tool | what it shows | status |
|---|---|---|---|
| CPU identity and behaviour | `bench-*.po` header (`cpu_probe`), proftest timing blocks | 65C02 variant; cycle counts vs MAME/sim (E9) | images exist; hardware not run |
| ROM configuration | `romdump.po` over the SSC | CD/EF and slot ROMs, SHA-256 vs known sets | done in MAME |
| aux banks, aliasing | `bankprobe.po` | count, aliasing pattern | done in MAME |
| full aux RAM | `ramtest.po` | stuck bits, address and decode faults | done in MAME (+ fault check) |
| serial, interrupts | `a2mon.po`, `a2monr.po` (SSC IRQ switch on) | 6551, IRQ delivery under ProDOS | done in MAME |
| crash recovery | `a2monr.po` FAULT/RESUME steps | remote recovery without reset | done in MAME (docs/architecture/fault-recovery.md) |
| Mockingboard timers | maux boot (its timer tier probe) | VIA latch echo, 60 Hz tick | via maux in MAME; standalone slot scan **not written yet** |
| 40/80 columns, DHGR | `text80.po`, `dhgr.po` | video paths; DHGR colour bars checked against ii-pix | done in MAME |
| sustained operation | `a2mon soak` **not written yet** | hours of PEEK/POKE/CALL with CRC, counters | planned |

## A2FPGA in slot 7 with its Mockingboard at slot 4

The A2FPGA sees the whole bus, so its firmware can answer $C4xx (slot 4's
I/O and ROM space) while sitting in slot 7. Slot 4's own /DEVSEL and /IOSEL
lines are not wired to slot 7, so this relies on the card decoding
addresses itself -- source-derived, **unverified**. Check: with slot 4
empty, boot maux (its Mockingboard timer tier must be found: maux's boot
log / `uname` shows the timer mode) and a Mockingboard demo; then
confirm nothing else answers at $C4xx with the A2FPGA removed (floating
bus). A standalone VIA slot scan with an IRQ-rate count is the next
diagnostic to write (BACKLOG N10).

## DHGR on the Rev A board: the A2FPGA hypothesis

Rev A boards are widely documented as unable to produce double hi-res on
their own video output (not re-verified here). The
A2FPGA's source appears to track the soft switches itself and keep shadow
copies of main and aux video memory, rendering HDMI independently -- a
**hypothesis from reading source, not a hardware result**. Test, on the
Rev A board with the A2FPGA fitted: run `dhgr.po` and compare (a) the
composite output (expected: not correct DHGR) with (b) the A2FPGA's HDMI
capture decoded by `internal/screen` against the same ii-pix palette the
`dhgr` emu case uses (expected if the hypothesis holds: all 16 bars
correct). Repeat on Rev B as the control. Needs H5 (capture calibration)
first.

## Commissioning order (each step has an image or tool ready)

1. Rev B board, enhanced ROMs (ROMXe), 65C02, RAMWorks, monitor: boot
   `hello-asm.po` / `text80.po` / `dhgr.po` from Disk II or A2retroNET
   (write them with ADTPro or the A2retroNET's SD card).
2. SSC + FTDI: `docs/hardware/rom-dump.md`; capture the SSC, Disk II P5,
   CD/EF dumps; chip-read video, keyboard and P6 PROMs. Then MAME gains the
   SSC and Disk II.
3. A2MON over the SSC: boot `a2mon.po`, then `build/tools/a2mon -port /dev/ttyUSB0 selftest`;
   then `a2monr.po` with the SSC interrupt switch on and
   `a2mon -port /dev/ttyUSB0 -resident selftest`. This is the first
   real-6551 run of this code (and enables the MCP `physical` target).
4. `bankprobe.po`: count the RAMWorks IIII's banks (expected 64) and see
   how bank numbers alias -- this decides whether the maux probe patch's
   alias reasoning holds on the real card. Then `ramtest.po`: every byte
   of $0200-$BFFF in every distinct bank but 0, two complementary
   patterns, all banks written before any is read (catches stuck bits,
   address faults and cross-bank decode faults). Expect roughly 15-20
   minutes for 64 banks (estimated from MAME: 7 banks finish within 240 s
   emulated). Screen: `RAMTEST $003F BANKS, $000000 ERRORS` on a good
   4 MiB card (63 banks: bank 0 is not tested); the mailbox at $0308 holds the first failure (bank,
   address, expected, got, pass). Emulator-verified, including a
   fault-injection build (`--asm-define FAULTCHECK`, which claims 15 banks
   on an 8-bank model and must report the aliases: it did, first error
   bank 1 $0200 expected $03 got $0B = bank 9's pattern).
5. `bench-cc65.po` / `bench-llvm.po` on real hardware: compare VIA cycle
   counts with the emulator report (expected to agree to ~0.1%).
6. A2FPGA HDMI -> UVC capture: `v4l2-ctl --list-formats-ext`, then a
   single-frame ffmpeg grab; calibrate scaling to recover the 560x192 grid
   so `internal/screen` can decode text from real captures.
7. maux on real hardware (first physical data point for maux's support
   matrix), then A2osX.
8. FujiNet + SoftSP: mount a published TNFS image read-only, boot it.

## Safety rules for physical work

* Never automate firmware flashing (ROMXe, A2FPGA, A2Pico, FujiNet).
* Power off before reseating cards; no hot-plugging.
* Do not power-cycle while a ProDOS write is in progress (future: monitor
  reports MLI-busy).
* Keep a RECOVERY image on local storage that boots without the network.
