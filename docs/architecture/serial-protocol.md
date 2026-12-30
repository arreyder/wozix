# A2MON: management monitor over the SSC

Status: **v1 implemented and emulator-verified, with the diskless build verified on a stock IIe** (`firmware/a2mon/a2mon.s`,
host `internal/a2mon`, CLI `cmd/a2mon`). The section "v1 as built" is
normative; the rest of this page records the fuller design, parts of which
(STATUS uptime was dropped) are still future work; resident fault reporting is built (FAULT/RESUME, 2026-11-30). RAMWORKS is built as `$07` AUX.

## v1 as built

| item | v1 |
|---|---|
| frame | `$7E` + escaped `SEQ CMD LEN PAYLOAD[LEN] CRC16LE`; `$7E`->`$7D $5E`, `$7D`->`$7D $5D`; raw `$7E` always restarts |
| CRC | CRC-16/CCITT-FALSE (poly $1021, init $FFFF) over SEQ..PAYLOAD |
| length | 1 byte, payload <= 250 (PEEK <= 249 bytes per request; the client chunks) |
| reply | same SEQ, `CMD|$80`, payload = status byte + data |
| retries | same SEQ replays the cached reply without re-execution. Diskless also checks the request CRC so a new host may reuse a sequence number for a different request |
| link | 9600 8N1, no flow control, 6551 driven directly (SSC firmware unused) |
| commands | `$01` HELLO, `$02` PEEK addr len flags, `$03` POKE addr flags data, `$04` CALL addr A X Y P, `$05` STATUS, `$06` ECHO, `$07` AUX op bank addr len [data], `$08` MLI call parmlist, `$09` BOOT slot, `$0A` FAULT, `$0B` RESUME mode [addr] and `$0C` EXIT (AUX, MLI and BOOT: ProDOS foreground only. FAULT and RESUME: resident only. EXIT: diskless only) |
| status | 0 ok, 1 bad length, 2 range touches $C000-$CFFF without flag bit 0, 3 write over the monitor (image or ZP $06-$1F), 4 unknown command, 5 FAULT (BRK in CALLed code), 6 not available in this build |
| BRK in a CALL | ProDOS foreground and resident builds hook BRKV ($03F0); the ROM's BREAK routine saves the registers, the hook unwinds to the CALL and replies status 5 + PC lo, PC hi, A, X, Y, P, S (PC = the BRK's address + 2, as the Monitor reports it). The monitor stays usable. Resident: the ROM's BRK path maps ROM over $D000-$FFFF, so the hook first restores the language-card mapping ProDOS had when it dispatched the IRQ (recorded at IRQ entry) -- without that, returning into ProDOS's handler executed ROM bytes |
| `$0A` FAULT | resident: reply = status, faults since install (8-bit), parked (0/1), record[16] = PC lo hi, A X Y P S, soft switches (bit 7..0 LCBNK2 LCRAM RAMRD RAMWRT INTCXROM ALTZP SLOTC3ROM 80STORE), 8 bytes from $0101+S. A BRK *outside* a monitor CALL (the foreground program crashed) is recorded and the machine PARKS in the hook with interrupts on, so the monitor keeps answering. A key pressed at the machine instead runs the previous BRKV handler (the Monitor) |
| `$0B` RESUME | resident, only while parked (else status 6): `mode(1) [addr(2)]`; 1 = BASIC.SYSTEM warm start ($03D0, IRQs on so the monitor stays live), 2 = jump to addr with the 6551 RX IRQ off (e.g. $C700 to boot slot 7). Both: fresh stack, 80STORE/RAMRD/RAMWRT/ALTZP off, slot ROMs, ROM read |
| MLI | `call(1) parmlist(1-64)`: the list is copied into the monitor, `JSR $BF00` runs, reply = status, MLI error (0 = ok), parmlist as the MLI left it. Pointers inside it address target memory (POKE buffers first, PEEK results after). Refused (6) by the resident build: MLI from interrupt context is unsafe |
| AUX | `op(1) bank(1) addr(2) len(1) [data]`: RamWorks auxiliary memory. op 0 reads len bytes (reply = status + data), op 1 writes `data` (len = its length). The range must lie in $0200-$BFFF; otherwise status 1. The monitor writes the bank to $C073, copies with the IIe firmware's AUXMOVE ($C311, which runs from ROM, so RAMRD never switches under the monitor's own code), then selects bank 0. The bank register is write-only, so the previous bank cannot be restored. $3C-$43 are saved and restored. Refused (6) by the resident build, which would need a 7th page |
| BOOT | `slot(1-7)`: reply first, then ROM + slot ROMs mapped and `JMP $Cn00`; the monitor is gone afterwards |
| HELLO | proto, machine id ($FBB3, $FBC0), slot, monitor start/end, max payload, flags (bit 0 = resident, bit 1 = diskless, bit 2 = A2TOP, bit 3 = streaming receive CRC, bit 4 = baud negotiation) |
| CALL | P forced to I set, D clear; returns A X Y P S |

Three builds:

* **A2MON.SYSTEM** (foreground, $2000): owns the machine, polls the 6551.
  `make disks` -> `build/disks/a2mon.po`.
* **A2MONR** (resident): `BRUN A2MONR` from BASIC.SYSTEM. A loader at $4000
  (clear of the BRUN file buffer below HIMEM) reserves 7 pages with
  GETBUFR (**$9300** on ProDOS 2.4.3 with nothing else resident; $9400
  with 6 pages before the fault hook; open files do not move it,
  BASIC.SYSTEM slides file buffers instead), applies a page-relocation
  table for whatever page it got (202 entries, derived at build time by
  linking at $9300 and $9400, `cmd/a2reloc`), copies itself there, runs
  its one-time setup from the loader (so it costs no resident memory),
  hooks BRKV,
  registers a ProDOS interrupt handler (ALLOC_INTERRUPT) and enables the
  6551 receive IRQ. The per-byte IRQ path touches no zero page; only a
  complete frame swaps $06-$1F with the monitor's saved image. Caveats:
  commands execute in interrupt context (CALL'd code runs with IRQs off
  and the monitor's zero page swapped in); under ProDOS the language card
  RAM is mapped during the IRQ, so $D000-$FFFF reads show ProDOS, not ROM
  (HELLO's machine id is captured at install time for that reason).
  **Requires the SSC's interrupt jumper/switch to be enabled.**
* **A2MON NMOS** (diskless foreground, `$6000`) starts with an Applesoft
  `CALL 24576` and polls the 6551. It shares v1 framing, memory access,
  CALL, STATUS and ECHO. ECHO returns at most 249 payload bytes plus a
  status byte. AUX, MLI, BOOT, FAULT and RESUME return status 6.
  POKE also protects the CPU stack. EXIT takes no payload and returns
  status 0 before handing back the serial stream. Host tools send EXIT
  once because its acknowledgement may be lost during the mode change.
  See the [physical commissioning runbook](../hardware/stock-iie-serial.md#diskless-a2mon-workflow)
  for entry, timeout, slot selection and recovery.

* **A2TOP** adds `$0D` to the optional stock monitor at `$7000`.
  Payload subcommands 0, 1 and 2 disable, enable and query the CRT.
  Subcommand 3 takes five little-endian 16-bit values for destination,
  bytes done, total bytes, and host-measured upload/download B/s.
  After the status byte, all TOP replies return 43 bytes. The layout is
  one enabled byte, four 32-bit counters (RX, TX, memory read and memory
  write bytes), six 16-bit counters (UART errors, overruns, request CRC
  errors, cached replies, VBL edges and field writes), current and last
  operation bytes, the 16-bit CALL address and the five progress values.
  Counters describe the current monitor entry and progress is supplied
  by the host. The [observability runbook](../hardware/physical-observability.md)
  covers the physical and MAME test procedures.

* **Streaming receive CRC** is an optional A2TOP build at `$9000`.
  It resets CRC at the raw start marker and folds each decoded
  SEQ/CMD/LEN/payload byte in before reading the next UART byte.
  The CRC trailer is compared before dispatch. The host framing,
  retries, reply format, limits and commands stay compatible.
  A raw start also discards the CRC from an incomplete request.

* **Baud handover** uses command `$0E` in the optional `$9000`
  build. Query carries subcommand 0 alone. Prepare and Confirm
  carry subcommands 1 and 2 followed by a four-byte nonce. A
  successful reply has five bytes after status: active command,
  active control, saved command, saved control and state
  (0 base rate, 1 pending, 2 confirmed). Prepare replies at 9600
  before the UART switches. Confirm is accepted at 19200 only
  for the same nonce. The host sends both phases once. On lost
  or rejected confirmation it switches back to 9600 and waits
  passively for Applesoft. EXIT ACK is sent at the active rate
  and followed by a guard before restoring the saved registers.

* **Native IPv4** advertises HELLO flag bit 5 in the optional
  `$9000` image. Command `$0F` carries one raw IPv4 datagram.
  The reply is status, disposition and, for disposition 0, the
  raw response of the same length. Nonzero dispositions 1–8 are
  length, header, destination, IPv4 checksum, protocol, transport
  type/port, transport checksum and fragmentation. Invalid packets
  inside a valid A2MON frame are counted and acknowledged as drops.
  Command `$10` takes an empty request. Its reply data has five
  little-endian 16-bit counters (RX, TX, ICMP pairs, drops, bad
  checksums), two 32-bit byte counts (RX, TX), one last disposition,
  one 16-bit UDP echo counter and the four address bytes in wire
  order. The existing replay cache prevents duplicate execution.
  [Limits, bridge and physical tests](../hardware/native-ipv4.md)

Measured lesson: the first resident build swapped zero page on every byte
(~1100 cycles) and overran the 6551 at 9600 baud (~1040 cycles per byte);
an RX capture ring showed 6 of 10 bytes surviving. Keep the per-byte path
short.

Verification (2026-11-30): `a2mon` 13 steps, `a2monr` and `a2monr-reloc`
15 steps each: the resident ones add a BRK inside a CALL (FAULT reply,
monitor intact, nothing parked), a BRK in the running BASIC program
(parked; FAULT record PC=$0316 A=$5A X=$A5), PEEK/STATUS while parked,
RESUME warm (BASIC prompt back, monitor alive, a second RESUME refused).
Resident size: 1,775 of 1,792 bytes. Earlier: `a2test emu` cases `a2mon` (12 steps, including a BRK fault
with the exact register record, CALL after a fault, MLI GET_PREFIX, and
BOOT 7 followed by a fresh HELLO from the restarted monitor) and `a2monr`
(10 steps, including the MLI refusal, and again as `a2monr-reloc` with
another GETBUFR client installed first so the monitor relocates to $9300,
including live PEEK of a running Applesoft program's counter and a host
POKE that ends its loop), both through MAME's SSC + null modem on a TCP
socket. Host client unit tests run against a Go fake with identical
semantics, including dropped replies (no double execution) and a closed
link (every call fails fast).


## Why not just IN#2/PR#2

Redirecting BASIC/monitor I/O to the SSC gives a console, not control: it
dies when a program takes over the screen or keyboard hooks, cannot move
binary data efficiently, has no framing or integrity, and cannot report a
crash. It is still the bootstrap path (how ROMDUMP and the monitor itself
get typed in), and the recovery path.

## Placement and footprint

* Target size: under 1 KiB of 65C02 code (assembled as `65SC02`).
* Two builds: ProDOS-hosted (resident above BASIC.SYSTEM buffers, hooked
  through the ProDOS interrupt/reset vectors, coexisting with programs) and
  bare (loaded by the RECOVERY image).
* Talks to the 6551 directly (slot configurable), polling; no interrupts
  required. Optional IRQ-driven receive ring when coexisting with an OS that
  owns the timer (maux already has its own SSC driver: under maux the
  monitor becomes a maux process instead).

## Framing

```
SOF $7E | seq u8 | cmd u8 | len u16le | payload[len] | crc16-ccitt (seq..payload)
```

* Byte-stuffing ($7D escape) so $7E never appears in the body.
* Every request gets exactly one response with the same seq; the host
  retries a timed-out request with the same seq and the target replays the
  cached response (idempotent retries, no double writes).
* Max payload 256 bytes (one page; fits a zero-page-free copy loop).
* 9600 baud baseline, negotiate up to 19200 (SSC max with standard
  crystal); RTS/CTS optional if the cable carries it.

## Commands

| cmd | name | notes |
|---|---|---|
| $01 | HELLO | returns protocol version, build id, capability bitmap, machine id ($FBB3/$FBC0), slot map |
| $02 | PEEK addr,len | refuses $C000-$C0FF unless the request sets the I/O flag; never reads $CFFF implicitly |
| $03 | POKE addr,data | same I/O policy as MCP; refuses writes over the monitor itself |
| $04 | CALL addr,A,X,Y,P | runs code; returns registers on RTS; watchdog via SSC timeout |
| $05 | UPLOAD addr,chunk | chunked binary load with per-chunk CRC |
| $06 | STATUS | last fault, uptime ticks (VBL count), stack depth, MLI busy flag |
| $07 | RAMWORKS bank | select/report $C073 bank with save/restore discipline |
| $08 | MLI | pass-through for a small set of safe ProDOS calls (GET_PREFIX, OPEN/READ/CLOSE, ONLINE) |
| $09 | BOOT slot | hand control to a slot's boot ROM (for TNFS-mounted images) |

## Crash and timeout handling

* BRK vector and IRQ vector are hooked to report `FAULT pc,sp,regs` before
  halting in the monitor loop; Ctrl-Reset re-enters the monitor through the
  reset vector hook (ProDOS-compatible $03F2/$03F4 power-up byte).
* Host-side deadlines per command; after N failures the host marks the
  target `unresponsive`, refuses further commands and requests a human (or,
  once fitted, a remote reset line).

## Safety

* The monitor never writes firmware (ROMXe/flash) and has no command to.
* Soft-switch writes require the explicit I/O flag, are logged host-side,
  and are restored where a save/restore pair exists (80STORE, RAMRD/WRT,
  ALTZP, LC state, INTCXROM, RAMWorks bank).
* All host access goes through `apple2-mcp` leases; the serial device is
  opened exclusively.

## High-speed extension (experimental, `HIGHSPEED` builds only)

The optional `$9000` image `a2mon-top-hs-s3.bin` adds this on top of
v1. Nothing changes for hosts that do not use it.
Research, cycle budgets and physical results:
[115200 on the SSC](../research/ssc-115200.md).

| item | extension |
|---|---|
| HELLO | flag bit 6 = high-speed extension |
| `$0E` prepare v2 | subcommand 1, `nonce(4) control(1) flags(1)`. Control is `$1F` (19200) or `$10` (115200: divisor select `0000`, XTAL1/16). Flags: bit 0 = byte-time engine (forced on at 115200), bit 1 = RTS-gated idle drawing. Control outside those values gets status 6. The 5-byte prepare keeps its v1 meaning (19200, old engine) |
| `$11` INFO | subcommand 0 → version, engine on, flags, target control, active control, engine frames (16), engine CRC/length rejections (16), image size (16) |
| `$11` READ | subcommand 1, `addr(2) len(2) flags(1)` → back-to-back frames `[status][offset lo hi][data ≤ 247]` covering the range. Status 1 for a zero length or a wrap, 2 for I/O without the flag. Missing data is requested again with a new SEQ |
| `$11` REDRAW | subcommand 2 → repaints every A2TOP field while the host waits (status 6 with the dashboard off) |
| `$11` WBEGIN | subcommand 3, `addr(2) len(2)` → opens a streamed WRITE into `[addr, addr+len)`. The range must lie in `$0200–$BFFF` and clear of the monitor (status 3 or 2 otherwise). The reply carries credits (data frames per burst, 16), chunk size (247) and guard flags (1) |
| `$12` data frame | `SEQ $12 LEN offlo offhi chk data[LEN-3]`. `chk` = `LEN + offlo + offhi + $5A` and is outside the CRC; like every byte it is escaped when it equals `$7D`/`$7E`. Each frame is bounds-checked and then stored directly; no reply. The host sends the requested number of extra raw `$7E` flags after each frame |
| `$11` WACK | subcommand 4 → the number of CRC-good frames since the last WACK, bad frames, refused frames, and the good offsets (2 bytes each); then clears. A same-SEQ retry replays the reply |
| `$11` WEND | subcommand 5 → closes the stream; totals of good and bad frames |
| `$11` VERIFY | subcommand 6, `addr(2) len(2) flags(1)` → CRC-16/CCITT-FALSE of the range (32 cycles per byte). Same range rules as READ |
| `$11` DECOMP | subcommand 7, `src(2) slen(2) dst(2) dlen(2)` → bounded ZX02 decode from the staging buffer into whole validated output pages. The reply is output length (2) and output CRC (2). A decoder refusal is status 1 with the reason (1 output, 2 input, 3 back-reference) and then 1 |
| watchdogs | idle ~28.5 s after the last complete frame; 6–8 s while confirmation is pending; transmit stall ~2.6 s. Each returns to Applesoft with the entry registers restored |

Command codes `$0F` and `$10` are left for the native IPv4 work.
