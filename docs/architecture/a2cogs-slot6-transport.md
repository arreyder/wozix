# A2CoGS Slot-6 transport / W5500 host support (A2-2201, extended A2-2250/A2-2464)

Status: **HOST reference + host CLI mode implemented** (`tools/a2cogs_slot6.py`,
`tools/test-a2cogs_slot6.py`, `tools/a2flash.py --cogs`); A2-2250 adds the pure
host W5500 SPI/register/socket/MACRAW model (`tools/a2w5500.py`,
`tools/test-a2w5500.py`) and Slot-6 STATUS/CARDCFG config/probe helpers. Both
host suites are wired into `scripts/test-trunk-ci.sh --host-only`. A2-2368 adds
the guest side: A2BENCH's read-only Slot-6 probe reporting `CAP_COGS`, and the
loadable `cogs6.bin` payload shim (`os/maux/a2pxe/cogs6.c`), exercised on a
W65C02 card model by `scripts/test-cogs6.sh`. It has not been run on hardware
or in MAME. This
document corrects section 3 of
[a2bench-12-fast-flash.md](a2bench-12-fast-flash.md): A2CoGS does **not** expose
the W5500 as a UDP socket controller. The wire contract below is the card's
Technical Reference (`docs/hardware/a2cogs/techref.md` in the lab root): the
Slot-6 transport is from firmware 1.51 and STATUS/CARDCFG from 1.53.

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
- On the card, the W5500's hardwired TCP/IP is not used: the RP2350 drives it
  in MACRAW mode as a plain MAC/PHY and runs lwIP above it (techref chapter 11).
  A rail dip on a GS reset can clear SHAR and the 16 KB + 16 KB socket-0 buffer
  split while the hardware filter remains, so the card polls SHAR and
  re-programs SHAR, the buffer split and MACRAW together. A2-2250's host W5500
  model tests this exact SPI/MACRAW bring-up and reset recovery.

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
- `--window`, `--no-crc`, `--stats`, `--json`, `--timeout`/`--retries` bounded
  validation, unit-1 `--allow-unit1` gating and the exit codes (0/1/2/3) are
  shared with the UDP path. `--cogs` refuses `--launch` because `--launch` drives
  A2BENCH over UDP; a2bench's own Slot-6 host path is future work.
- This is an explicit bench/private-network listener (default bind `0.0.0.0`);
  pass `--bind 10.42.0.1` or `127.0.0.1` to restrict it. No card flashing is
  performed by the host tool or its tests.

## 3. A2BENCH Slot-6 path and fallback

Implemented by A2-2368 in the loadable-helper form this section anticipated: the
resident part carries only the read-only probe (eight reads each of STATUS/ID/
VERSION at slot 6's base `$C0E0`; it cost 61 B and the main soft-stack reservation
in `bench.ld` gave up $50 so the resident assert holds with 22 B to spare). On a
pass, `BR_INFO` sets capability bit 5 (`CAP_COGS`); the W5100 and SSC paths are
byte-for-byte unchanged, so the fallback order is detection-first, transport
unchanged. The CONNECT/SEND/DATA path is `cogs6.bin` (`cogs6.c` +
`cogs6_payload.c`, linked at `$4000` like `a2nbd`, entered by `BC_CHAIN` kind 2):
probe, resync, PING (NET cap required), CONNECT socket 0 to the netboot block's
gateway (else `10.42.0.1`) on port 6504, then A2 frames over the TCP stream
(PING/INFO subset; transport byte 3, slot byte 6). DATA events that land while a
command waits for its ACK are stashed for the stream reader, never discarded.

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

## 4. Host verification (A2-2201 + A2-2250)

A2-2201 host files:

- `tools/a2cogs_slot6.py` is a pure-stdlib wire codec, probe, command
  encoder/decoder, and deterministic card model (PING/CONNECT/SEND/CLOSE,
  DATA/SEND_ACK/CONNECTED/CLOSED/ERROR, parser resync, socket split at 1024).
  A2-2250 extends it with techref 1.53 STATUS (`$81`, 9/11/17-byte replies),
  CARDCFG_SET/GET (`$67/$68`, `$E7/$E8`, 22-byte record), `probe_card()` and
  `configure_card()` helpers, and card-model request validation.
- `tools/test-a2cogs_slot6.py` (27 tests) covers probe rejection of empty/W5100/
  changing VERSION, PING caps, frame length limits, CONNECT/SEND/CLOSE wire
  layouts, FIFO parser recovery, card model events/refusals/soft reset, STATUS
  and CARDCFG encoding/decoding/bounds, card-model malformed request rejection,
  AF frames through CoGS SEND chunking and DATA segmentation, AF stream garbage/
  CRC resynchronisation, and the real `tools/a2flash.py --cogs` CLI against a
  scripted TCP Apple: byte-identical images, `--window 8`, `--no-crc` and its
  refusal fallback, fragmented/coalesced TCP chunks with garbage, corrupted
  reply retry, persistent-corruption fail-closed exit 3, short-write exit 1,
  mute exit 3, no-connection exit 3, `--launch` exit 2, and unit-1 exit 2.
  A2-2428 adds decoder socket-ID validation (0..3, ERROR `$FF`), integer-address
  rejection in CARDCFG encoding, malformed PING refusal/recovery, and `--cogs --json` result/validation object coverage.
  A2-2464 adds `tools/test-a2flash-w5500-regressions.py` (21 HOST tests, wired
  into `scripts/test-trunk-ci.sh --host-only`, `scripts/test-host-scripts.sh`
  and `tools/Makefile`): strict payload/codec/socket validation, fail-closed
  probe register/PHYCFGR reads, W5500 MAC/IP/MACRAW prevalidation without
  mutation, send_socket stale-`IR_TIMEOUT` recovery with TX_WR rollback, and
  A2BENCH `CAP_COGS`/wiring assertions.

A2-2250 W5500 host files:

- `tools/a2w5500.py` implements the W5500 SPI frame shape
  (`BSB<<3 | RWB`, big-endian 16-bit address, auto-increment data), validates
  reserved bits/BSBs/lengths/register spans, and provides a deterministic
  register/socket/MACRAW device model. It models common and socket register
  blocks, socket commands and statuses, RX/TX ring buffers and MACRAW length
  prefixes, MAC/IP validation, 16 KB + 16 KB socket-0 MACRAW configuration,
  VERSIONR/PHY link probing, connect/send timeout paths, SPI timeout failure,
  and SHAR/buffer-split/MACRAW recovery after a chip reset behind the RP2350.
- `tools/test-a2w5500.py` (16 tests) covers SPI header/frame encoding, malformed
  frame/register/command/buffer/timing negatives, probe absent/wrong-version/
  timeout/link-down cases, register burst/endianness and read-only VERSIONR,
  Slot-6 MACRAW configure/readback/match, invalid MAC/IP/buffer-split rejects,
  reset recovery, TCP socket framing and timeouts, and MACRAW RX/TX framing via
  both raw registers and helpers, and configured-size TX/RX ring wrapping.
  A2-2464's `tools/test-a2flash-w5500-regressions.py` adds 21 HOST regressions
  for integer/bool MAC/IP/frame/payload traps, short or oversize PHYCFGR probe
  reads (fail-closed, no IndexError), transactional MACRAW reconfiguration, and
  stale-timeout SEND recovery/A2BENCH wiring.
- `tools/a2benchctl.py` reports the proposed `BR_INFO` capability bit 5 as
  `CoGS` (`CAP_COGS = 32`) in text and `--json` output; `scripts/test-a2benchctl.py`
  has a test for it. Guest A2BENCH code and `BR_INFO` emission are unchanged.
- `scripts/test-trunk-ci.sh --host-only` runs `tools/test-a2w5500.py` and
  `tools/test-a2cogs_slot6.py` in addition to the existing host suites. All are
  HOST-only: 0 MAME, 0 Docker, no `/dev/ttyUSB0`, no flashing; loopback TCP is
  used only by the scripted `a2flash --cogs` tests.

## 5. Proven / Tested / Trusted / Out of Scope

- **Proven (HOST):** the Slot-6 design matches the 1.51 techref (registers,
  FIFOs, TCP-only sockets, 2048/1024 limits, probe/resync) and the 1.53
  STATUS/CARDCFG records; the host `--cogs` transport reconstructs images
  byte-identically and preserves the existing fast and fail-closed semantics;
  UDP Slot-3 behaviour is untouched; the A2-2250 W5500 model covers SPI frame
  shape, reserved/malformed frames and commands, register/socket/MACRAW
  framing, Slot-6 config/probe, timeout paths and SHAR/split/MACRAW recovery.
- **Tested:** 27 A2CoGS Slot-6 tests (A2-2201 + A2-2250/A2-2428), 16 W5500
  host tests, 21 A2-2464 host regressions, `scripts/test-a2benchctl.py`
  including `CAP_COGS`, the existing 11 A2-958 + 43 fast tests, the A2BENCH 1.2
  screenemu/realinit gates, and the existing A2BENCH image build and a2flash
  host suites (see `reports/agent-8/A2-2201.md`).
- **Trusted:** the Technical Reference is the authority for card behaviour; the
  card and W5500 models are host test doubles, not silicon. A2-2037/A2-2046/
  A2-2069 host window/fail-closed results are not re-derived.
- **Out of Scope:** (superseded in part by A2-2368: the guest shim, the probe and
  the `BR_INFO` bit 5 emission now exist as above; still open) Slot-6 config/probe
  guest ABI beyond presence, the full A2BENCH command set over CoGS (the payload
  answers PING/INFO only), A2BENCH/a2flash hardware or MAME boots, RP2350/Wi-Fi
  streaming, W5500 hardwired-socket firmware emulation, and flashing.
