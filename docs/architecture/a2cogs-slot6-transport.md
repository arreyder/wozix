# A2CoGS Slot-6 transport for A2BENCH / a2flash (A2-2201)

Status: **HOST reference + host CLI mode implemented** (`tools/a2cogs_slot6.py`,
`tools/test-a2cogs_slot6.py`, `tools/a2flash.py --cogs`); the 65C02 guest shim is
design-only and has not been run on hardware or in MAME. This document corrects
section 3 of [a2bench-12-fast-flash.md](a2bench-12-fast-flash.md): A2CoGS does
**not** expose the W5500 as a UDP socket controller. The wire contract below is
the card's Technical Reference, firmware 1.51 (`docs/hardware/a2cogs/techref.md`
in the lab root).

## 1. What Slot 6 actually exposes

The A2CoGS card is an RP2350 bridge around a W5500. The Apple //e does not see
W5500 registers: it sees sixteen I/O registers at `$C080 + slot*16` and two
frame FIFOs (techref chapter 2). In particular:

- `+0 DATA` is a FIFO byte, not a socket payload register. Writes push host-to-card
  bytes; reads pop card-to-host bytes and return `$00` when empty, so every pop
  must be gated on STATUS bit 7, `BULK`, or `RXLO/RXHI`.
- Frames are `[OPCODE][LEN_LO][LEN_HI][PAYLOAD]`; host-to-card payload is at
  most **2048 bytes**, and a card-to-host DATA event carries at most **1024
  payload bytes** after its socket byte (techref chapter 3).
- Sockets 0..3 are **outbound TCP only** (`CONNECT $10`, `SEND $11`, `DATA $91`,
  `CLOSE $12`, `SEND_ACK $9A`). There is no UDP command, no `RECEIVE` opcode,
  and no listen/accept command. A W5500 hardware UDP register interface is not
  reachable from the bus.
- `LINK_OPEN $40` (bridge/NAT) can carry raw IP/Ethernet frames when the Apple
  supplies a host TCP/IP stack, but that is a full network-stack path, not a
  small UDP datagram shim.
- The kernel's `cogs.drv` is a resident LC driver and cannot be linked into
  A2BENCH's resident window (`$8000-$BEFF`, under 100 B spare after the 1.2
  repair). A2BENCH/a2flash need a standalone FIFO shim if Slot-6 is added.

The probe and recovery rules are also part of the contract (techref chapter 2
and `os/maux/direct/drv/cogs-abi.md`):

- Read only `+1 STATUS`, `+5 ID`, `+6 VERSION` eight times each before any write:
  ID must be `$A2`, VERSION must be steady and not `$00/$FF/$A2`, STATUS must
  not be `$FF`. An empty slot floats to `$FF`; a W5100 in the same slot exposes
  its address byte at `+5`, so it fails the ID check by construction.
- Only after the probe passes, send PING (`$00 00 00`). Its reply `$80` carries
  firmware major/minor, protocol `$04`, and caps; bit 0 (`NET`) must be set for
  sockets to be usable.
- The FIFOs are not trusted at a frame boundary: the kernel's `TIMER_PROBE`
  probes an AppleMouse in slot 5 by writing `$FF` to `$C0D0` (DATA on a CoGS in
  slot 6) and may read a queued frame byte. Before first use, and after any
  timeout or parse error, pulse CONTROL bit 3 (flush host-to-card and reset the
  parser), then bit 2 (flush card-to-host), and wait for SYNC (`+10`) to advance.
  A soft reset (bit 0) also drops all sockets.

## 2. Chosen transport: AF-over-CoGS-TCP

The A2flash protocol already has a self-delimiting frame:

```
'AF'  type  flags  seq u16  len u16  body[len]  crc16 u16
```

`len` bounds the body and the CRC-16 lets a receiver reject a damaged frame. The
same is true of A2BENCH's `'A2' type flags seq len body crc16` frame. Therefore
the Slot-6 design keeps the existing protocol bytes and carries them over one
CoGS TCP stream, rather than inventing a UDP command the firmware does not have:

1. The guest shim probes Slot 6 as above, resynchronises, then sends
   `CONNECT($10)` on one free card socket to the host's TCP listener (default
   `10.42.0.1:6504`, port 6504 for continuity with the W5100 deployment). The
   host is the TCP server; the card is the connector, matching CoGS's outbound
   socket model.
2. Host-to-card bytes are sent with `SEND($11)`: payload `[sock] + data`, with
   at most **2047 data bytes** (the 2048-byte frame payload cap minus the socket
   byte). One AF frame is at most 1034 bytes (`8 header + 1024 body + 2 CRC`), so
   each fit in one SEND; the host's stream parser does not depend on that.
3. Card-to-host bytes arrive as `DATA($91)` events: `[sock] + 1..1024 bytes`.
   TCP may coalesce or split AF frames arbitrarily; the receiver scans for `'AF'`,
   reads the length, waits for the CRC trailer, and skips garbage one byte at a
   time. Events for other sockets are ignored by matching the socket byte.
4. `SEND_ACK($9A)` acknowledges queueing, `CONNECTED($90)` must report result 0,
   `CLOSED($92)` ends the session, and `ERROR($93)` with sock `$FF` is a parser
   refusal (bad frame/unsupported). A stalled session is bounded by the host's
   `--retries` (A2-2069 fail-closed behaviour); the guest must resynchronise the
   CoGS FIFOs and reconnect after a timeout.
5. `--no-crc` remains opt-in and is still carried as the existing START flag. On
   CoGS/TCP the transport already has TCP checksums and ordered delivery, but the
   AF frame CRC remains the default and the guest may still refuse the no-CRC
   flag (the host retries CRC-checked, as it does on W5100).
6. `--window` keeps its existing host semantics. On a single TCP stream the
   card's socket is reliable, but the guest still must negotiate/limit its
   in-flight datagrams; the host parser handles coalesced ACKs in one `DATA`
   batch.

`tools/a2flash.py --cogs --bind ADDR --port PORT` implements the host side:

- It binds a TCP listener, accepts one card connection, and speaks the same
  START/DATA/FINISH exchange through `CogsApple` (same `send`/`wait`/`poll`
  interface as the UDP `Apple`). `AfStream` extracts AF frames from arbitrary
  stream chunks.
- `--window`, `--no-crc`, `--stats`, `--retries`, unit-1 `--allow-unit1` gating
  and the exit codes (0/1/2/3) are shared with the UDP path. `--cogs` refuses
  `--launch` because `--launch` drives A2BENCH over UDP; a2bench's own Slot-6
  host path is future work.
- This is an explicit bench/private-network listener (default bind `0.0.0.0`);
  pass `--bind 10.42.0.1` or `127.0.0.1` to restrict it. No card flashing is
  performed by the host tool or its tests.

## 3. A2BENCH Slot-6 path and fallback

If/when the guest shim is implemented:

- Probe Slot 6 first; if the probe and PING pass, select Slot-6 CoGS; otherwise
  fall through to Slot-3 W5100 exactly as today; otherwise Slot-2 SSC. The
  proposed `BR_INFO` capability bit is bit 5 (`CAP_COGS`, "W5500/CoGS up") next
  to the existing W5100/SSC bits, with the transport byte remaining the command's
  reply path.
- Slot-3 W5100 behaviour is byte-for-byte unchanged when Slot 6 is absent or the
  probe fails. The existing A2BENCH 1.2 screen fix and unit-1 flashing gates are
  independent of the transport choice.
- The resident A2BENCH window has very little free space (the 1.2 screen patch
  had to use `fill_text_page()` to fit). The guest shim must either displace a
  nonessential resident path or move to a loadable helper; this is a size/ABI
  decision for the guest task, not silently assumed here.

## 4. Host verification in this task

- `tools/a2cogs_slot6.py` is a pure-stdlib wire codec, probe, command
  encoder/decoder, and deterministic card model (PING/CONNECT/SEND/CLOSE,
  DATA/SEND_ACK/CONNECTED/CLOSED/ERROR, parser resync, socket split at 1024).
- `tools/test-a2cogs_slot6.py` (19 tests) covers probe rejection of empty/W5100/
  changing VERSION, PING caps, frame length limits, CONNECT/SEND/CLOSE wire
  layouts, FIFO parser recovery, card model events/refusals/soft reset, AF frames
  through CoGS SEND chunking and DATA segmentation, AF stream garbage/CRC
  resynchronisation, and the real `tools/a2flash.py --cogs` CLI against a
  scripted TCP Apple: byte-identical images, `--window 8`, `--no-crc` and its
  refusal fallback, fragmented/coalesced TCP chunks with garbage, short-write
  exit 1, mute exit 3, no-connection exit 3, `--launch` exit 2, and unit-1 exit 2.
- `scripts/test-a2flash.sh` runs the new suite alongside the existing UDP host
  suites. All are HOST-only: 0 MAME, 0 Docker, no `/dev/ttyUSB0`, no flashing.

## 5. Proven / Tested / Trusted / Out of Scope

- **Proven (HOST):** the Slot-6 design matches the 1.51 techref (registers,
  FIFOs, TCP-only sockets, 2048/1024 limits, probe/resync); the host `--cogs`
  transport reconstructs images byte-identically and preserves the existing fast
  and fail-closed semantics; UDP Slot-3 behaviour is untouched.
- **Tested:** 19 new unit/CLI tests, the existing 10 A2-958 + 16 fast tests, the
  A2BENCH 1.2 screenemu/realinit gates, and the existing A2BENCH image build and
  a2flash host suites (see `reports/agent-8/A2-2201.md`).
- **Trusted:** the Technical Reference is the authority for card behaviour; the
  card model is a host test double, not silicon. A2-2037/A2-2046/A2-2069 host
  window/fail-closed results are not re-derived.
- **Out of Scope:** the 65C02 CoGS guest shim (not implemented; no guest bytes
  changed), A2BENCH Slot-6 implementation and `BR_INFO` bit 5 in guest code,
  A2BENCH/a2flash hardware or MAME boots, RP2350/Wi-Fi streaming, and flashing.
