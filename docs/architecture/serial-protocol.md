# Resident management monitor over the SSC (design)

Status: **design**. The first CPU-side serial program (ROMDUMP) exists and is
verified in emulation; this document defines the general monitor that will
back the MCP `physical` target. Nothing here is implemented yet.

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
