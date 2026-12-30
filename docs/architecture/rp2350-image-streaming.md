# RP2350 USB/Wi-Fi image streaming: bounded HOST reference (A2-2317)

Status: **HOST reference + deterministic tests** (`tools/a2rp2350_stream.py`,
`tools/test-a2rp2350_stream.py`), wired into `scripts/test-trunk-ci.sh --host-only`.
**0 firmware bytes, 0 guest/kernel/SDK bytes, 0 hardware accesses, 0 MAME boots.**
No real USB/serial device is opened, no BOOTSEL/1200-baud touch or flashing
path exists, and the existing WPU `WP` firmware allowlist is unchanged.

This task fills the P2-A2BENCH-FAST-FLASH-AND-W5500 host/design follow-up:
the A2CoGS/WPU work already carries `a2flash` frames over UDP/CoGS TCP and WPU
`WP` frames over USB CDC, but there was no bounded host protocol for streaming
a raw image to an RP2350 over a USB-CDC or Wi-Fi byte stream. The wire format
below is a **reference contract for a future matching RP2350 receiver**; it is
deliberately distinct from `WP` so pointing current WPU firmware at it fails
closed instead of being mistaken for a supported command.

## 1. Frame format (`'RS'`, version 1)

All integers are little-endian. The parser is self-delimiting and scans for
`'RS'`, so arbitrary byte-stream fragmentation, coalescing, leading garbage,
and CRC-damaged frames are recoverable.

| Offset | Size | Field |
|---:|---:|---|
| 0 | 1 | magic `'R'` (`0x52`) |
| 1 | 1 | magic `'S'` (`0x53`) |
| 2 | 1 | version `1` |
| 3 | 1 | type |
| 4 | 1 | sequence (`0..255`, echoed by responses) |
| 5 | 1 | status (`0` in requests; `ST_*` in responses) |
| 6 | 2 | payload length (`0..240`) |
| 8 | 4 | byte offset |
| 12 | n | payload |
| 12+n | 2 | CRC-16/CCITT-FALSE (init `0xFFFF`, poly `0x1021`) over bytes `0..12+n` |

Maximum frame size is **254 bytes** (12 header + 240 payload + 2 CRC), fitting
inside the WPU CDC adapter's 1024-byte rings and 266-byte WPU frame envelope.

### Types and status codes

- Requests: `START` (`0x01`), `DATA` (`0x02`), `END` (`0x03`), `ABORT` (`0x04`).
- Responses: `ACK` (`0x81`), `NACK` (`0x82`), `FAULT` (`0xF0`).
- Statuses: `OK=0x00`, `BAD_MAGIC=0x01`, `BAD_VERSION=0x02`, `BAD_TYPE=0x03`,
  `BAD_LEN=0x04`, `BAD_CRC=0x05`, `BAD_OFFSET=0x06`, `IMAGE_CRC=0x07`,
  `BUSY=0x08`, `ABORTED=0x09`, `TOO_LARGE=0x0A`, `PROTOCOL=0x0B`,
  `IMAGE_SHA256=0x0C`.

### Transfer flow

1. `START` (seq 0) payload `<IIH32s`: total image bytes (1..16 MiB),
   CRC-32 of the whole image, chunk size (16..240 bytes), and SHA-256 of the
   whole image. Legacy 10-byte `<IIH` START frames are still accepted with
   SHA-256 verification skipped. The START header offset is 0 for a fresh
   stream (receiver ACKs next offset 0) or a resume offset: a receiver holding
   a matching in-progress image (same total/CRC-32/SHA-256) ACKs with its
   received byte count and the host continues DATA from there; a resume
   request to an idle receiver is `NACK BAD_OFFSET` and a mismatched image
   is `NACK BUSY`.
2. `DATA` (seq 1.. wrapping mod 256) carries one chunk at its byte offset.
   The receiver validates the frame CRC, bounds, sequence window and exact
   offset, appends the chunk, and replies `ACK` with `<I` next expected offset.
   A duplicate in-order DATA (lost ACK) is acknowledged idempotently without
   appending twice; a conflicting or out-of-order offset is `NACK BAD_OFFSET`
   with the expected next offset.
3. `END` (next seq) has no payload and offset = total image bytes. The receiver
   checks the received length and whole-image CRC-32 and SHA-256 (when the
   START carried a digest), then replies `ACK` with next offset = total, or
   `NACK IMAGE_CRC`/`IMAGE_SHA256`/`BAD_OFFSET`/`PROTOCOL`.
   A duplicate END after a lost ACK is idempotent.
4. `ABORT` (status `0`, empty payload) resets the receiver session and is
   ACKed with `ABORTED`; malformed ABORT requests (nonzero status or payload)
   are refused with `NACK PROTOCOL` without resetting an active session. The
   host sends ABORT best-effort on any failure. `FAULT` is a terminal receiver
   refusal.

### Host retry and fail-closed rules

- Requests are stop-and-wait; each response is waited up to `--timeout`
  (finite, > 0, <= 30 s). A timeout or retryable NACK (`BAD_CRC`, `BUSY`)
  retransmits the same frame up to `--retries` (1..100).
- Exhausting a timeout/retryable NACK fails with exit 3 (`no_answer`); a
  non-retryable NACK/FAULT, ACK with a wrong next offset, malformed/short
  response, or frame-level protocol error fails with exit 1 (`refused`).
- Validation errors (image missing/empty/non-regular/over 16 MiB, invalid
  chunk/timeout/retries/port, or mock-only fault with TCP) fail with exit 2 and
  in `--json` mode print one deterministic `status: "invalid"` object.
- `--json` prints one compact sorted `a2rp2350-stream-v1` object on stdout and
  sends progress to stderr; no elapsed-time values are included. `--dry-run`
  computes the chunk plan/CRC-32 and prints `status: "dry_run"` without opening
  any transport.

## 2. Transports and safety boundary

- `--transport mock` (default): a deterministic in-memory `MockReceiver` and
  `MockTransport` model a matching RP2350 receiver over a simulated USB-CDC
  byte stream (fixed 7-byte request and 5-byte reply fragments by default).
  Fault injection (`--mock-fault`) covers one dropped DATA, one `NACK BUSY`,
  one corrupt ACK CRC, a corrupted whole-image CRC, a truncated END, a refused
  START, and one dropped END.
- `--transport tcp --host H --port P`: explicit Wi-Fi byte-stream client using
  the same framing; unit tests use IPv4 `127.0.0.1` loopback only. Connection
  refusal or peer close fails closed with `no_answer` (exit 3).
- **No real USB device path exists in the tool:** it has no serial/pyserial
  import, never opens `/dev/tty*` or `/dev/ttyACM*`, has no `subprocess`,
  no BOOTSEL/1200-baud sequence, no flash/UF2/picotool path, and never writes
  `/tmp`. Tests assert the source imports only stdlib modules and contains
  none of those device/flash strings.

## 3. Proven / Tested / Trusted / Out of scope

- **Proven (HOST):** deterministic frame codec/CRC-16, stream resynchronisation,
  mock receiver state machine, chunk/offset/CRC/ACK retry handling, JSON/dry-run
  CLI and byte-identical mock/loopback-TCP streams; bounds and fail-closed
  exits are enforced.
- **Tested:** `tools/test-a2rp2350_stream.py` in `scripts/test-trunk-ci.sh
  --host-only` (0 MAME boots).
- **Trusted:** a future RP2350 receiver (not implemented here) must implement
  this reference protocol; the mock and loopback TCP server are host test
  doubles, not silicon or firmware. The live USB-CDC/Wi-Fi link, MTU/ring
  backpressure, and actual flash-write timing are not qualified.
- **Out of scope:** RP2350/USB/Wi-Fi firmware changes, BOOTSEL/UF2 flashing,
  real `/dev/ttyACM*` or network bench access, MAME/guest/SDK changes, and
  physical-bench qualification (owner-gated).
