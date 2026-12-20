# a2hid — CH9329 UART HID host reference (A2-2164, extended A2-2258 / A2-2371 / A2-2394 / A2-2450 / A2-2479)

Status: **HOST reference/design only**. No guest, kernel, syscall, or ABI
change. The stdlib-only reference is `tools/a2hid.py` (unit test oracle
`tools/test-a2hid.py`, 63 tests, independent golden-vector suite
`tools/test-a2hid-protocol.py`, 27 tests, edge/hardening suite
`tools/test-a2hid-hardening.py`, 41 tests, and regression/edge suite
`tools/test-a2hid-regressions.py`, 51 tests; all wired into
`scripts/test-host-scripts.sh` and `scripts/test-trunk-ci.sh --host-only`).
The implementation landed earlier (A2-2035/A2-2066/A2-2105/A2-2140); this
note records the host reference contract and A2-2164 adds the architecture
design note plus the host-scripts wiring. A2-2258 adds high-level frame
codecs, strict error-reply status-length validation, the CLI reply timeout
option, and negative malformed/timeout coverage. A2-2371 and A2-2394 add
strict frame-data/checksum/transport/CLI type and bounds guards (including
bounded 1-hour timeout/delay ceilings and pre-I/O validation). A2-2450 adds
independent checksum/framing and reply-status matrices, report-codec
boundaries, stray-header PTY resync, strict CLI `--`/empty-transport/
option-abbreviation handling, and A2-2479 iterative key-prefix parsing,
bounded iterable consumption, pre-reset event type validation, and NUL-path/
timeout port guards. Bench wiring assumptions live in
`docs/hardware/a2hid-ch9329.md`.

## 1. Goal and device model

`a2hid` is a host-side driver/reference for a **CH9329 USB-HID module**
(serial side 9600 8N1, transmission mode 0). It turns Apple //e text, named
keys and mouse gestures into CH9329 frames, validates replies fail-closed,
and keeps input/report codecs pure and testable without hardware.

```
host --serial (assumed 9600 8N1)--> CH9329 --USB HID keyboard/mouse--> //e
```

The physical wiring, module baud setting and the IIe-side Reset keycode are
**unverified on hardware**; `KEY_RESET` is currently the HID Delete keycode
(`0x4C`) behind the `--allow-reset-combo` guard. The tool is never built
into an Apple II image.

## 2. CH9329 frame wire format

Datasheet V1.0 transmission mode 0, little-endian integers where multi-byte:

| Offset | Size | Field | Rules |
|---:|---:|---|---|
| 0 | 2 | header | fixed `0x57 0xAB` |
| 2 | 1 | address | `0x00` default, `0xFF` broadcast, any byte allowed |
| 3 | 1 | command | one byte (known commands below) |
| 4 | 1 | length | `0..64` (`MAX_DATA = 64`) |
| 5.. | `length` | data | command payload |
| last | 1 | checksum | low byte of the sum of all preceding bytes |

`encode_frame(cmd, data, addr=0x00)` builds `57 AB ADDR CMD LEN DATA SUM`,
rejecting booleans/non-integers, out-of-byte commands/addresses, non-byte
data (including `int`/`str` and boolean elements in iterables) and payloads
over 64 bytes with `ValueError`. Arbitrary data iterables are consumed only
through byte 65 and fail closed without materializing oversized/infinite
generators (A2-2479). `checksum(data)` is `sum(data) & 0xFF` over
bytes-like data or a byte iterable; it streams iterables without building a
list and rejects non-integer/boolean elements and non-iterable input with
`ValueError`. Decoders:

- `decode_packet(buf)` -> `(addr, cmd, data)` for exactly one frame;
- `decode_frame(buf, expected_addr=None)` -> `(cmd, data)`, rejecting a
  mismatched address when `expected_addr` is supplied;
- `decode_frames(buf)` -> list of `(addr, cmd, data)` for concatenated
  complete frames only (trailing/truncated bytes are errors).

All malformed input raises `FrameError`: short frame, bad header, length
byte over 64 or different from the actual payload length, checksum mismatch,
or trailing bytes. There is no partial-frame acceptance.

### Commands and HID report layouts

| Constant | Value | Payload |
|---|---:|---|
| `CMD_GET_INFO` | `0x01` | no report builder/decoder in this host reference |
| `CMD_SEND_KB_GENERAL_DATA` | `0x02` | 8-byte USB HID boot keyboard report |
| `CMD_SEND_KB_MEDIA_DATA` | `0x03` | constant only |
| `CMD_SEND_MS_ABS_DATA` | `0x04` | 7-byte absolute mouse report |
| `CMD_SEND_MS_REL_DATA` | `0x05` | 5-byte relative mouse report |
| `CMD_SEND_CUSTOM_HID_DATA` | `0x06` | constant only |

- **Keyboard** (`hid_report(modifier=0, keys=())`, `decode_hid_report`):
  `[modifier, reserved=0, key1..key6]`, 8 bytes, at most 6 keycodes
  (A2-2479 consumes arbitrary key iterables only through the 7th key,
  failing closed without materializing oversized/infinite generators).
  Modifiers: Left-Ctrl `0x01`, Left-Shift `0x02`, Left-Alt `0x04`,
  Left-GUI `0x08` (OpenApple), Right-Ctrl `0x10`, Right-Shift `0x20`,
  Right-Alt `0x40`, Right-GUI `0x80` (SolidApple). `events_to_frames`
  emits a press frame followed by an all-zero release report for every
  event so no key can stick; `decode_hid_report` requires 8 bytes and a zero
  reserved byte and trims trailing zero key slots (interior zeros preserved).
- **Relative mouse** (`mouse_rel_report(buttons, dx, dy, wheel)`,
  `decode_mouse_rel_report`): `[0x01, buttons, dx, dy, wheel]`, 5 bytes.
  Button bits: bit 0 left, bit 1 right, bit 2 middle (`0..0x07`);
  `dx`/`dy`/`wheel` are signed 8-bit (`-128..127`). Frames are 11 bytes.
- **Absolute mouse** (`mouse_abs_report(buttons, x, y, wheel)`,
  `decode_mouse_abs_report`): `[0x02, buttons, x_lo, x_hi, y_lo, y_hi,
  wheel]`, 7 bytes; `x`/`y` little-endian `0..4095` (CH9329 4096x4096 grid);
  `wheel` signed 8-bit. Frames are 13 bytes.
- `mouse_click_frames(button)` emits press then zero-button release report
  for `left`, `right`, or `middle`.
- Decoders enforce exact report length, report id (`0x01`/`0x02`), button
  bits outside `0x07`, keyboard reserved byte and absolute `0..4095` range;
  K/M builders reject bools, non-integers, out-of-range bytes/modifiers/
  buttons/deltas and >6 keyboard keys with `ValueError`.
- **Frame-level report codecs:** `keyboard_frame(modifier, keys)` mirrors
  `mouse_rel_frame`/`mouse_abs_frame`. `decode_keyboard_frame`,
  `decode_mouse_rel_frame` and `decode_mouse_abs_frame` decode one complete
  command frame and return the address plus the decoded report, enforcing
  the expected command, address and payload length. `decode_report_frame`
  dispatches any of the three report commands and returns `(addr, cmd,
  report)`; unsupported commands (including constant-only `GET_INFO`,
  media and custom-HID) and malformed payloads raise `FrameError`.

### Reply contract (fail closed)

Every command frame expects one reply frame at the same address:

- success: command `CMD | 0x80` with length 1 and status `0x00`;
- error: command `CMD | 0xC0` with exactly one status byte (reported in
  `DeviceError`); missing or extra status data is rejected as malformed;
- `validate_reply(raw, cmd, expected_addr=0x00)` rejects malformed frames,
  wrong address, wrong/error command, non-one-byte status or nonzero status
  with `DeviceError` (an error command is always rejected, and its length
  must be exactly one status byte).
- `send_frames` validates all outgoing frames before sending, writes one
  frame, waits for/validates its reply, and stops immediately on failure so
  no later frame is sent after a malformed/error/missing reply.

## 3. Apple //e key mapping

`char_to_events`, `parse_key_name` and `text_to_events` produce
`(modifier, keycode)` events:

- **Apple keys:** OpenApple = Left-GUI (`0x08`), SolidApple = Right-GUI
  (`0x80`). `openapple-<key>` and `solidapple-<key>` OR those modifiers onto
  the mapped key.
- **Printable ASCII (US layout):** `a..z` -> HID `0x04..0x1D`; `A..Z` adds
  Left-Shift; `1..9`, `0` -> `0x1E..0x27`; space `0x2C`; shifted punctuation
  (`!@#$%^&*()_+{}|:"~<>?`) adds Left-Shift; unshifted punctuation
  `- = [ ] \ ; ' ` , . /` maps directly. Any other non-ASCII/unmapped
  character raises `ValueError`.
- **Control bytes:** `0x00` -> Ctrl-Space; `0x01..0x1A` -> Ctrl-`A..Z`
  except Tab (`0x09`) and Enter (`0x0A`/`0x0D`); Backspace (`0x08`/`0x7F`)
  and Esc (`0x1B`) keep their dedicated keys.
- **Named keys:** `enter`/`return`, `esc`/`escape`, `tab`, `space`,
  `backspace`, `delete`, arrows (`up`, `down`, `left`, `right`), `insert`,
  `home`, `pageup`, `end`, `pagedown`, `f1..f12`, plus modifier prefixes
  `ctrl-<letter>`, `shift-<letter>`, `alt-<letter>`, `openapple-<key>`,
  `solidapple-<key>` (e.g. `ctrl-c`, `ctrl-u`, `openapple-reset`).
  Single-letter keys preserve case after `openapple-`/`solidapple-`
  prefixes too, so `openapple-A` is OpenApple+Shift+A. A2-2479 strips
  `openapple-`/`solidapple-` prefixes iteratively (after checking named
  keys), so deeply repeated prefixes cannot leak `RecursionError`; invalid
  suffixes still raise `ValueError` (CLI JSON error, exit 2). Event
  modifier/key bytes are validated before reset-combo detection, so
  malformed event descriptors raise `ValueError`, never `Refused`.
- **Reset guard:** `ctrl-openapple-reset` / `openapple-ctrl-reset` map to
  `RESET_COMBO = (MOD_LCTRL | MOD_LGUI, KEY_RESET)` and raise `Refused`
  unless `--allow-reset-combo` is given; the release report is still emitted
  on override. Unknown key names and malformed mouse pairs raise
  `ValueError`.

## 4. Transports, fake port and tests

`tools/a2hid.py` is stdlib-only Python 3 (`argparse`, `os`, `select`, `sys`,
`termios`, `time`). Transport interfaces are `write(bytes)`,
`read_frame(cmd)` and `close()`:

- `MockSerialTransport` (`tools/a2hid.py`): in-memory fake CH9329 port used
  by the pure-host tests. Queues raw bytes-like reply frames (rejects
  non-iterable/buffer/string/bool replies) or synthesizes a valid success
  reply (`auto_ack=True`; `auto_ack`/`fail_write` must be booleans),
  validates every bytes-like written frame through the codec before
  recording it, injects write failures (`fail_write`, `fail_after`), and
  rejects use after `close()` or invalid reply commands without consuming a
  queued reply.
- `DryRunTransport`: records bytes-like frames for `--dry-run` and
  synthesizes valid OK replies; rejects invalid commands with `DeviceError`;
  no device path is opened.
- `SerialTransport`: raw tty transport on `--device` or `--pty` for real
  hardware or a PTY slave; validates the timeout before opening and rejects
  invalid/NUL/nonexistent paths as `DeviceError`, reads framed replies
  against a finite timeout deadline (0 < timeout <= 3600 s), rejects
  invalid commands before waiting, writes bytes-like data only, fails
  closed on closed-transport use, and fails closed on malformed/partial
  replies. A2-2479 adds NUL-path/timeout guard tests (pure host, no real
  port opened).
- `tools/test-a2hid.py` (63 tests) uses `MockSerialTransport`, the
  old-style `FakeSerialTransport`, and an `os.openpty()` **fake PTY**
  loopback for `SerialTransport`. A2-2258 adds frame report decoder tests,
  exact error-reply status length tests, PTY oversize-length rejection, and
  an unanswered-PTY CLI timeout (`--timeout-ms 50` → exit 3). It also
  checks the CLI's missing-device failure with a deliberately nonexistent
  path. **No real serial device or `/dev/ttyUSB*` is opened in tests or in
  A2-2164/A2-2258 gates**, and no MAME boot is needed (HOST-only, 0 boots).
  `scripts/test-a2hid.sh` additionally runs shell-level exact-frame,
  reset-order, sandboxed-fake-port and dry-run determinism checks.
- `tools/test-a2hid-protocol.py` (27 tests, A2-2188/A2-2258) adds
  independent hardcoded golden frames (checksums computed outside `a2hid`),
  known-bad single-fault frames, an exhaustive printable/control ASCII
  oracle, fake-serial mid-sequence failure checks, frame-level decode
  golden literals, and checksum-valid replies/report frames with bad status
  lengths or payload shapes. Single-letter `--key` names preserve case, so
  `--key A` is the shifted key.
- `tools/test-a2hid-hardening.py` (41 tests, A2-2323/A2-2371/A2-2394)
  covers generic media-command framing, max-payload/broadcast streams,
  malformed second-frame streams, `expected_addr` type guards, known-command
  reply validation, report decoder boundaries, `send_frames` validation/
  retry/log/delay semantics, strict escape validation, and CLI/JSON/PTY
  error paths without serial hardware; A2-2394 adds bool/checksum data
  guards, pre-I/O `send_frames` log/frame/delay guards, prefixed-key case
  preservation, strict mock/dry-run reply and command guards, serial
  closed/invalid-command guards, and bounded timeout/delay CLI errors.
- `tools/test-a2hid-regressions.py` (51 tests, A2-2418/A2-2450/A2-2479)
  adds probed regression edges (fail-closed button types, checksum
  iterables, interior-zero HID key slots, `\N`/octal escapes, reset-combo
  exactness, generator inputs, dribbled/header-split PTY replies,
  regular-file EOF guards, unicode-digit strict-parser rejection) plus
  A2-2450 independent checksum/frame boundary matrices (all-byte checksum
  oracle, address/command/length matrix, header/length/checksum single
  faults), exhaustive reply-status propagation, report-codec boundary
  matrices, stray-header PTY resync, and strict CLI `--`/empty-transport/
  option-abbreviation handling; A2-2479 adds 6 bounded hardening tests
  covering 1500-deep modifier prefixes (API + CLI JSON envelope), bounded
  frame/HID-key generator consumption (65/7), pre-reset event byte
  validation, and NUL-path/timeout port guards. Run via
  `scripts/test-a2hid.sh`, `scripts/test-host-scripts.sh`, and
  `scripts/test-trunk-ci.sh --host-only`.
- CLI: `python3 -I -B tools/a2hid.py` supports `--dry-run`, `--device`,
  `--pty`, `--delay-ms` (0..3600000 ms), `--timeout-ms` (default 1000,
  1..3600000 ms), repeatable `--key`, `--mouse-move`, `--mouse-abs`,
  `--mouse-click`, `--mouse-wheel`, and `--allow-reset-combo`. Text escapes
  are validated explicitly; malformed or unknown escapes exit 2 rather than
  typing raw characters. `send_frames` prevalidates delay/log/frames before
  any transport I/O. Exit codes: `0` sent/dry-run, `1` refused reset combo,
  `2` usage/input error, `3` device/malformed/timeout reply failure.
  `--dry-run` prints deterministic lowercase hex frames and never opens a
  transport. Option parsing is exact (no prefix abbreviations), stops at
  `--` (so literal `--json`/`--mock` text cannot enable JSON/mock mode),
  and treats explicitly supplied empty `--device`/`--pty` values as present
  transports (mutually exclusive with `--dry-run`, open failure exit 3).
- Host gate wiring: `scripts/test-host-scripts.sh` and
  `scripts/test-trunk-ci.sh --host-only` run `tools/test-a2hid.py`,
  `tools/test-a2hid-protocol.py`, `tools/test-a2hid-hardening.py` and
  `tools/test-a2hid-regressions.py`
  (A2-2164/A2-2188/A2-2228/A2-2258/A2-2323/A2-2371/A2-2394/A2-2418/A2-2450/A2-2479).

## 5. Limits and scope

- Frame payload max 64 bytes; keyboard report max 8 bytes with <=6 keys;
  relative mouse report exactly 5 bytes; absolute mouse report exactly 7
  bytes; coordinates `0..4095`; signed deltas/wheel `-128..127`; buttons
  `0..7`; byte fields `0..255` (bools rejected everywhere); reply timeout
  finite `0 < timeout <= 3600 s` (`--timeout-ms` 1..3600000); frame delay
  finite `0..3600000 ms`; arbitrary frame-data/HID-key iterables are
  consumed at most 65/7 items respectively before rejecting over-limit
  input, and openapple-/solidapple- prefix nesting is iterative (no
  recursion depth failure).
- The host reference produces/consumes frames and validates replies; it
  does not verify CH9329 timing, USB enumeration, Apple IIe keyboard
  translation at the guest, or physical wiring.

## 6. Proven / Tested / Trusted / Out of scope

- **Proven (HOST):** base `7bcfafa8` already contains the A2-2035/A2-2066/
  A2-2105/A2-2140 codec, decoders, Apple //e mapping, mock/PTY transports
  and 43-test suite in `tools/a2hid.py` / `tools/test-a2hid.py`; A2-2164
  adds this architecture note, cross-links the hardware note, and wires the
  suite into `scripts/test-host-scripts.sh`. A2-2258 adds `keyboard_frame`,
  frame-level report decoders, exact error-reply status-length validation,
  `--timeout-ms`, and expanded malformed/timeout tests; A2-2371 and A2-2394
  extend the host suites to 63 + 27 + 41 tests with strict type/bounds,
  bool/checksum data, pre-I/O, transport, timeout/delay ceiling and clean
  CLI/JSON error guards. A2-2418/A2-2450 add the 45-test regressions suite
  (A2-2450 includes 11 framing/checksum/reply/CLI edge tests and fixes
  `--`/empty-transport/abbreviation CLI parsing) and host-scripts wiring;
  trunk CI host-only gates all four suites. A2-2479 extends the regressions
  suite to 51 tests, fixes deep modifier-prefix `RecursionError`, bounds
  frame/HID iterable consumption before materialization, validates event
  byte fields before the reset predicate, and adds NUL-path/timeout port
  guards. No duplicate rewrite and 0 guest bytes.
- **Tested:** `python3 -I -B -W error::ResourceWarning tools/test-a2hid.py`
  63/63 tests, `tools/test-a2hid-protocol.py` 27/27 tests,
  `tools/test-a2hid-hardening.py` 41/41 tests, and
  `tools/test-a2hid-regressions.py` 51/51 tests repeatedly plus
  `bash scripts/test-a2hid.sh` PASS and `scripts/test-trunk-ci.sh
  --host-only`; syntax, CLI dry-run/failure/timeout paths, host-scripts
  syntax, tmp-guards lint, diff checks, scope/guest-empty, merge-tree and
  scratch/pycache hygiene.
- **Trusted:** host Python 3 is the reference; `docs/hardware/a2hid-ch9329.md`
  documents assumed wiring and unverified Reset keycode. Only fake ports
  (`MockSerialTransport`, `FakeSerialTransport`, `DryRunTransport`, an
  `os.openpty()` PTY loopback and a nonexistent path) were exercised; no
  CH9329/module, serial device, MAME, or physical bench hardware was used.
- **Out of scope:** guest/kernel/ABI changes, real serial device or
  `/dev/ttyUSB*` access, hardware/bench validation, new media/custom-HID
  builders, changing existing A2-2035/A2-2066/A2-2105/A2-2140 codec
  behavior beyond A2-2258 report-frame/timeout validation, performance
  tuning, and folding/pushing/tagging.
