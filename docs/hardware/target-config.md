# Planned physical configuration and commissioning checklist

Everything here is **planned, not verified**. Hardware had not arrived on
2026-11-29.

## Slot map (owner's plan, 2026-11-30) -- `machines/owner-iie.json`

| slot | card | notes (from each card's own docs; none verified here) |
|---|---|---|
| aux | RamWorks IIII, 4 MiB | 64 banks expected: 47 processes + a 16-bank data pool (ADR-0016/0017) |
| 1 | A2Pico softSP (FujiNet) | softSP's README: SmartPort devices through the **Disk II controller in slot 6**; recommends slot 7 for autostart; slot 1 untested |
| 2 | Super Serial Card | A2MON, maux serial, the network gateway |
| 3 | internal 80-column firmware | |
| 4 | physically EMPTY: A2FPGA's virtual Mockingboard | A2FPGA wiki: "no other card may be physically present in Slot 4" |
| 5 | A2Pico A2retroNET (primary storage) | SmartPort; boots by `PR#5`; its boot delay's `N` continues the slot search |
| 6 | Disk II controller | required by softSP |
| 7 | A2FPGA (HDMI, Mockingboard emulation) | any slot on a IIe, 7 recommended; does not pass INT/DMA daisy chains |

`internal/machine` checks a profile against these rules (`go test
./internal/machine` checks both profiles). For this plan it reports no
rule violations and three warnings: softSP outside slot 7 is untested;
A2FPGA breaks the daisy chains; and **autostart reaches the Disk II
(slot 6) first, which with no floppy waits forever, so A2retroNET (5) and
softSP (1) boot only by `PR#n`**. The owner accepted
`PR#5` for initial commissioning and wants unattended boot from slot 5
as the long-term configuration. ROMXe boot-slot behavior still needs
verification.
`machines/mame-target.json` describes what the emulator cases run.

## Serial performance commissioning matrix

Use `PR#5` to boot the patched maux play image from A2retroNET. Start with
the SSC IRQ switch enabled, a single reply credit and the SDK and gateway's
fixed 9600 baud, 8N1. Record board revision, 65C02 marking, SSC revision,
VIA implementation, adapter, cable and storage firmware for every run.
Reserve the SSC for the gateway. Use video capture or the local console
for shell and diagnostics during the transfers.

| Run | Record |
| --- | --- |
| Idle timer and serial loopback at 9600, one credit | Tick count over host elapsed time, binary payload checksum, byte goodput in each direction, overruns and drops |
| Sustained duplex, slow peer, then eight clients | Checksum per stream, goodput and fairness, elapsed time, cumulative SSC counters and gateway queue high-water marks |
| Sequential read/write and RAM/disk sorting on a scratch A2retroNET volume | Workload overlap, sleep-to-return and echo round-trip distributions, file checksums and timer progress |
| Kill and restart the gateway, then reconnect USB serial | Pending operation's error, time to first successful subsequent transfer, final active connection count, whether USB reconnect changes the device identity |
| Baud sweep after 9600 qualification | Use matched terminal/card settings and a diagnostic pair. Repeat idle, stress and mixed-I/O runs at each supported rate. The current native SDK and `a2netgw -serial` expose only 9600 baud |

`anc -v` reports transferred bytes, maux ticks, request frames and
cumulative SSC counters. `lntperf probe` produces 300 one-tick sleep
samples, and `lntperf MODE PORT BYTES CLIENTS 1 ROUNDS [LOAD]` drives the
local TCP fixture through an allowlisted gateway. Mode 0 uploads, 1
downloads, 2 echoes a binary stream and 3 sends one-byte echo requests.
Use a scratch volume for the workload files. Record host stopwatch times
alongside guest ticks because the tick counter can miss masked events.
Physical oscillator measurements and bus/IRQ capture are still open.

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
