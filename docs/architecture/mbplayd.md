# mbplayd — minimal Mockingboard player HOST reference (A2-2160, hardened A2-2279, A2-2475)

Status: **HOST reference/design only**. No guest code, kernel, syscall, or
ABI change. The executable reference is `tools/mbplayd.py` (unit test oracle
`tools/test-mbplayd.py`, wired into `scripts/test-host-scripts.sh` and
`scripts/test-trunk-ci.sh --host-only`).

## 1. Goal and hardware model

`mbplayd` is the Fun & Demo track's minimal Mockingboard player reference:
it defines a compact **AY-3-8910 register-write stream** (`MBP1`), parses it
strictly, and renders a deterministic register-write timeline through a
60 Hz tick scheduler sized for a 64K-class guest. It is an oracle for a
future guest player, not an audio synthesizer or a 6522 VIA driver.

Hardware grounding in this tree:

- A Mockingboard exposes an AY-3-8910 through a 6522 VIA (slot 4 on the
  standard card / A2FPGA virtual Mockingboard). VIA port A (`ORA`) is the AY
  data bus and port B (`ORB`) is the AY control bus: bit 0 = `BC1`,
  bit 1 = `BDIR`, bit 2 = `/RESET` (high = AY running). An AY register
  write must execute the strict bus cycle `IDLE -> ORA(reg) -> LATCH ->
  IDLE -> ORA(val) -> WRITE -> IDLE` (the A2-1161 real-slot-4 fix; see
  `apps/maux/chime_core.h` and `scripts/test-boot-chime.py` for the
  existing bus-cycle oracle).
- `mbplayd` models **logical** register writes, not individual VIA port
  writes: each `WRITE` record is one complete AY register write, and each
  `RESET` record is one `/RESET` pulse for the selected chip. The guest
  driver still owns the strict VIA bus-cycle ordering and slot addressing.
- Two logical AY chips are supported (`chip` 0 and 1, standard two-chip
  Mockingboard layout), each with the standard 16 registers (`0/1` tone A
  period, `2/3` tone B, `4/5` tone C, `6` noise period, `7` mixer/I/O,
  `8/9/10` amplitude A/B/C, `11/12` envelope period, `13` envelope shape,
  `14/15` I/O ports). A single-chip target simply uses chip 0. The
  reference records/replays register values only; it does not synthesize
  waveforms or envelope/noise audio.

## 2. MBP1 stream format

All multi-byte fields are little-endian. The whole stream (header plus
records) is hard-capped at **65536 bytes**; there is no variable-length
payload or padding. `HEADER_SIZE = 16`, `RECORD_SIZE = 4`; total bytes must
equal `16 + 4 * event_count`.

### Header (16 bytes)

| Offset | Size | Field | Required value |
|---:|---:|---|---|
| 0 | 4 | magic | ASCII `MBP1` |
| 4 | 1 | version | `1` |
| 5 | 1 | flags | `0` |
| 6 | 2 | tick_hz (`u16`) | `60` |
| 8 | 2 | event_count (`u16`) | `0..16380` |
| 10 | 2 | reserved (`u16`) | `0` |
| 12 | 4 | reserved | `0` (two zero `u16`s) |

### Records (4 bytes each, `event_count` records in order)

| Opcode | Byte 1 | Byte 2 | Byte 3 | Meaning |
|---:|---|---|---|---|
| `0x01` WRITE | `chip` `0..1` | `reg` `0..15` | `val` `0..255` | write one AY register |
| `0x02` TICK | `ticks` low byte | `ticks` high byte | `0` | delay `1..65535` ticks (LE `u16`) |
| `0x03` RESET | `chip` `0..1` | `0` | `0` | reset one chip (zero all 16 registers) |

No other opcodes exist. `WRITE` accepts every byte value for all 16
registers; `TICK` with count 0, unknown opcodes, out-of-range chip/register
ids, nonzero reserved bytes, nonzero header reserved fields, bad
magic/version/flags/tick rate, event-count mismatches, truncated input,
trailing bytes and streams over 65536 bytes are all rejected with
`MbplayError` (fail closed before any timeline is produced). `RESET` clears
all 16 registers of that chip (matching `/RESET` clearing the AY register
file) and does not affect the other chip.

## 3. Tick scheduler

- **Time base:** one global 60 Hz tick counter shared by both chips, starts
  at `0`. The header requires `tick_hz = 60`; other rates are rejected
  rather than silently reinterpreted. One tick is 16.67 ms; 15 ticks is a
  121 BPM eighth note, matching the boot chime scheduler.
- **Operations:**
  - `TICK n` advances `current_tick += n` (a delay, not an absolute
    timestamp). It is a scheduling boundary; it emits no timeline event.
  - `WRITE chip reg val` applies immediately at `current_tick`, updates
    that chip's register file, and appends one timeline event.
  - `RESET chip` applies immediately at `current_tick`, zeroes all 16
    registers of that chip, and appends one timeline event.
- **Determinism:** records are processed in stream order. Records at the
  same tick keep their stream order (no sorting or coalescing). There is no
  drift, wall-clock dependence, concurrency, interrupt preemption or real
  sleep in the reference: re-rendering the same bytes always produces the
  same events, timestamps, final tick and final register file.
- **Budget:** cumulative ticks may not exceed **65535** (`u16`, 18 min
  12.25 s at 60 Hz). A single `TICK` count is `1..65535`; a stream whose
  cumulative ticks would overflow 65535 is rejected. The final tick is
  reported even if the stream ends in a write/reset (no implicit trailing
  tick is emitted).

## 4. 64K-class buffer limits

| Constant | Value | 64K-class rationale |
|---|---:|---|
| `MAX_STREAM_BYTES` | 65536 | entire stream must fit one 64 KiB guest buffer/page |
| `HEADER_SIZE` / `RECORD_SIZE` | 16 / 4 | fixed aligned header and records; no variable payload |
| `MAX_EVENTS` | 16380 | `(65536 - 16) // 4`; max encoded length is exactly 65536 bytes |
| `TICK_HZ` | 60 | fixed scheduler tick; one `u16` count per delay |
| `MAX_TICKS` | 65535 | cumulative timeline budget fits one `u16` tick counter |
| `CHIP_COUNT` / `REG_COUNT` | 2 / 16 | 32 bytes of live register state (2 x 16 `u8`) |

A 64K-class guest can hold the immutable stream in one bounded buffer and
step it with a cursor: live state is only the 32-byte register file, a
`u16` tick counter, and the record cursor. No dynamic allocation or
rendered-timeline buffer is required on the guest; the host renders text.
The reference enforces the same limits on parse and encode. Streams that
exceed 65536 bytes, 16380 records, or 65535 cumulative ticks are rejected
before timeline events are produced.

## 5. Host reference API and CLI

`tools/mbplayd.py` is stdlib-only Python 3. Public names: `MbplayError`,
`WriteOp`, `TickOp`, `ResetOp`, `Stream`, `TimelineEvent`, `RenderResult`,
`StreamInspection`, `StreamDecoder`, `LoopbackServer`, `parse_stream`,
`encode_stream`, `render`, `render_text`, `inspect_stream`, `inspection_text`,
`request_loopback`, `main`, and the format/limit constants above.

- `parse_stream(data)` accepts bytes-like input, validates every header and
  record field, returns `Stream(ops, total_ticks)`; errors identify the
  failing header field or `record N`.
- `encode_stream(ops)` validates `WriteOp`/`TickOp`/`ResetOp` sequences and
  emits canonical `MBP1` bytes (round-trip stable with `parse_stream`).
  Non-iterable `ops` raises `MbplayError` rather than leaking `TypeError`.
- `render(source)` accepts bytes-like input or a `Stream` and returns
  `RenderResult(stream, events, final_tick, registers)` where `events` is a
  tuple of `TimelineEvent(tick, kind, chip, reg, val)` and `registers` is a
  tuple of two 16-byte tuples (the final chip register files). Manually
  constructed `Stream` values are validated against the same event/tick
  limits, iterable ops and consistent `total_ticks` before rendering.
- `StreamDecoder` is the bounded incremental frame/stream validator:
  `feed(chunk)` accepts bytes-like chunks, buffers at most 65536 bytes,
  validates the 16-byte header as soon as it is complete and validates each
  complete 4-byte record as it arrives; any error leaves the decoder in a
  permanent fail-closed state. `finish()` returns `Stream(ops, total_ticks)`
  only after the exact header-declared byte length is present with no
  truncation or trailing bytes. It exposes `bytes_received` and (once the
  header is valid) `event_count`.
- `inspect_stream(source)` returns a bounded frozen `StreamInspection`
  (status/format/version/flags/tick_hz/bytes/records/writes/ticks/resets/
  timeline_events/total_ticks/sha256/final registers); `as_dict()` is the
  JSON-ready shape and `inspection_text(source)` is the deterministic
  human-readable summary.
- `render_text(source)` returns canonical timeline text: zero-padded
  5-digit ticks, uppercase hex register/value bytes, and a final `END`
  line. Example for `[WRITE 0 7 0x3E, TICK 2, RESET 0]`:

```text
t=00000 WRITE chip=0 reg=0x07 val=0x3E
t=00002 RESET chip=0
t=00002 END ticks=2
```

- `LoopbackServer(host="127.0.0.1", port=0, mode="text", timeout=5.0)`
  binds an explicit numeric loopback address only (`127.0.0.1` or `::1`;
  non-loopback/wildcard/hostname strings are refused before bind). Each
  `serve_one()` accepts one connection, requires at most 65536 input bytes
  followed by a write half-close, sends one bounded timeline/inspect/JSON
  response (or bounded error response), and closes the connection.
  `request_loopback(data, port, host="127.0.0.1", timeout=5.0)` is the
  matching bounded client helper.

A2-2475 hardening: loopback timeouts must be finite positive values that
fit the host socket/PyTime_t range (huge ints/floats raise `ValueError`
cleanly); `--listen` accepts ASCII decimal ports only; CLI file-open
`ValueError`s are reported through the normal text/JSON error envelope.
`tools/test-fun-demo-host-regressions.py` covers these edges and is wired
into both host gates.

CLI:

```sh
python3 -I -B tools/mbplayd.py stream.mbp1       # rendered timeline (default)
python3 -I -B tools/mbplayd.py < stream.mbp1     # stdin (or pass -)
python3 -I -B tools/mbplayd.py --inspect stream.mbp1  # bounded status text
python3 -I -B tools/mbplayd.py --json stream.mbp1     # bounded status JSON
python3 -I -B tools/mbplayd.py --listen 127.0.0.1:0 --json  # serve one loopback request
```

The CLI reads at most 65537 input bytes and prints the rendered timeline to
stdout by default. `--inspect` prints the deterministic status summary and
`--json` prints one JSON status/inspection object with `status: "ok"` and
the fields of `StreamInspection.as_dict()`. Malformed streams, limit
violations and I/O errors print `mbplayd: <message>` to stderr and exit `2`
(or, with `--json`, one compact JSON error object with `status: "error"` on
stderr and empty stdout); success exits `0`. `--listen HOST:PORT` (mutually
usable with `--json`/`--inspect` to select the response mode) binds only a
loopback host, writes `mbplayd: listening HOST:PORT` to stderr, serves one
request, and exits.

## 6. Proven / Tested / Trusted / Out of scope

- **Proven (HOST):** `tools/test-mbplayd.py` (18 tests, A2-2279 extension of
  the A2-2160 10-test suite) checks canonical header/record encoding,
  round-trip, empty and exact-65536-byte streams, cumulative/zero tick
  limits, invalid ops, bad header/record/size/truncation/trailing cases,
  same-tick ordering, reset semantics per chip and all 16 registers, final
  register files, a 180-tick chime-style sequence, render validation,
  incremental `StreamDecoder` chunk/early-failure/fail-closed bounds,
  `StreamInspection`/`--json`/`--inspect` fields and CLI error shapes,
  `LoopbackServer`/`request_loopback` text/inspect/json modes, loopback-only
  refusal, timeout/oversize bounds and `--listen` lifecycle, plus CLI
  stdin/file/error behavior. It is wired into both
  `scripts/test-host-scripts.sh` and `scripts/test-trunk-ci.sh --host-only`.
- **Trusted:** host Python 3 is the reference; no guest player/driver, VIA
  bus-cycle implementation, audio synthesis, or MAME boot was implemented
  or run (HOST-only task, 0 boots). The strict VIA bus cycle remains the
  responsibility of the guest driver (see `apps/maux/chime_core.h`).
  Loopback transport tests exercise only in-process/127.0.0.1 TCP and do
  not provide a guest or physical network transport.
- **Out of scope:** guest `mbplayd` player/daemon, 6522 VIA bit-banging,
  AY audio/envelope/noise synthesis, timing/priority preemption, VIA timer
  setup, stream compression, Wozix transport/VFS integration, external
  network exposure, performance tuning, and card/flashing work.
