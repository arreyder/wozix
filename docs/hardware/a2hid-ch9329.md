# a2hid — CH9329 USB HID keyboard/mouse injection (host side)

`tools/a2hid.py` (stdlib Python 3) drives a CH9329 USB-HID module for
automated bench testing once the module is wired in. It is a host tool
only: it holds no guest code and is never built into an image. Host
reference design, protocol/test contract and limits:
`docs/architecture/a2hid.md`.

## Wiring (assumed, unverified on hardware)

```
host --serial (9600 8N1)--> CH9329 module --USB HID keyboard/mouse--> //e
```

The exact electrical wiring, module baud setting, and the IIe-side keycode
for Reset have **not** been exercised against real hardware (no bench time
in A2-2035/A2-2105). Treat the reset keycode (`KEY_RESET`, currently HID
Delete) as a placeholder behind the `--allow-reset-combo` override.

## Protocol (CH9329 datasheet V1.0, transmission mode 0)

Frame: `57 AB ADDR CMD LEN DATA... SUM`, with default `ADDR = 0x00`,
`LEN` in `0..64`, and `SUM = sum(all preceding bytes) & 0xFF`. The host
waits for one reply per command frame: a success reply is
`CMD | 0x80` with a one-byte status (`0x00` = OK); `CMD | 0xC0` is an
error reply. Replies are strictly validated (header, address, length,
checksum, command echo and status); a malformed, error, or missing reply
aborts the run before the next frame is sent (fail closed, exit 3).

- **Keyboard** (`CMD_SEND_KB_GENERAL_DATA = 0x02`): 8-byte USB HID boot
  report (modifier, reserved, key1..key6). Every press is followed by an
  all-zero release report so a key can never stick on the Apple IIe.
- **Relative mouse** (`CMD_SEND_MS_REL_DATA = 0x05`, 5 bytes):
  `01 BUTTONS DX DY WHEEL`; buttons bit0 left, bit1 right, bit2 middle;
  `DX`/`DY`/`WHEEL` signed 8-bit (`-128..127`).
- **Absolute mouse** (`CMD_SEND_MS_ABS_DATA = 0x04`, 7 bytes):
  `02 BUTTONS X_LO X_HI Y_LO Y_HI WHEEL`; X/Y are little-endian
  `0..4095` (CH9329's 4096×4096 grid); `WHEEL` signed 8-bit.

Apple mapping: OpenApple = Left-GUI (0x08), SolidApple = Right-GUI
(0x80). Control bytes 0x01–0x1A map to Ctrl-A..Ctrl-Z except Tab, Enter,
Esc, and Backspace (0x08/0x7F); named keys cover arrows, Esc, Tab, Enter,
Backspace, Delete, F1–F12, Home/End/PageUp/PageDown/Insert, and
`ctrl-<letter>` / `shift-<letter>` / `alt-<letter>` / `openapple-<key>` /
`solidapple-<key>`. Frame encode and report construction reject
out-of-byte-range commands, addresses, keycodes, modifiers, mouse buttons
and signed deltas, and frame data over 64 bytes.

## Use

```bash
python3 tools/a2hid.py --dry-run "HELLO"            # print frames, send nothing
python3 tools/a2hid.py --device /dev/ttyACM0 --delay-ms 12 "HELLO\r"
python3 tools/a2hid.py --device /dev/ttyACM0 --timeout-ms 250 "HELLO\r"
python3 tools/a2hid.py --pty /dev/pts/N --key ctrl-c --key up
python3 tools/a2hid.py --dry-run --mouse-move=10,-5 --mouse-click left --mouse-wheel 1
python3 tools/a2hid.py --dry-run --mouse-abs 100,200  # CH9329 0..4095 grid
scripts/test-a2hid.sh                               # PTY loopback + unit tests
```

Mouse options are repeatable and execute after keyboard text/keys in
option order per group (`--mouse-move`, `--mouse-abs`, `--mouse-click`,
`--mouse-wheel`). `Ctrl-OpenApple-Reset` is refused (exit 1) unless
`--allow-reset-combo` is passed, because it resets the machine. Exit
codes: 0 sent, 1 refused, 2 usage, 3 device/reply failure (including a
device that cannot be opened).

Report decoders invert the builders for captured frames:
`decode_hid_report`, `decode_mouse_rel_report`, and
`decode_mouse_abs_report` strictly validate length, report id, button
bits, the keyboard reserved byte, and the absolute 0..4095 range.
`keyboard_frame` mirrors the mouse frame builders; `decode_keyboard_frame`,
`decode_mouse_rel_frame`, `decode_mouse_abs_frame`, and the dispatching
`decode_report_frame` validate one complete CH9329 command frame (header,
length, checksum, address, command and payload) and decode its report;
`decode_frames` splits a buffer of concatenated frames. Error replies must
carry exactly one status byte. Mouse-pair CLI arguments accept only plain
signed decimal integers. `--timeout-ms` controls the reply timeout (default
1000 ms; must be 1..3600000) and `--delay-ms` must be 0..3600000 ms;
frame/checksum/transport/CLI validation rejects booleans, non-byte data,
non-finite/out-of-range timeout/delay values and invalid reply commands
before I/O.

Pure-host tests need no hardware: `python3 -I -B tools/test-a2hid.py` (63
tests) uses the built-in `MockSerialTransport` (queue raw bytes-like replies
or synthesize CH9329 acknowledgements, inject write/close failures) plus a
PTY loopback for `SerialTransport` and CLI timeout/negative checks;
`tools/test-a2hid-protocol.py` (27 tests) adds independent golden-frame and
malformed/timeout vectors; `tools/test-a2hid-hardening.py` (41 tests) adds
protocol edge, stream, type-guard, escape, pre-I/O, bounded timeout/delay
and JSON/PTY error-path coverage (A2-2323/A2-2371/A2-2394);
`tools/test-a2hid-regressions.py` (51 tests) adds probed regression,
A2-2450 checksum/framing/reply-status/report-codec/PTY-resync and strict
CLI `--`/empty-transport/option-abbreviation coverage, and A2-2479
iterative deep key-prefix, bounded frame/HID iterable consumption,
pre-reset event type validation, and NUL-path/timeout port guards.
All four suites are wired into `scripts/test-host-scripts.sh` (A2-2164)
and `scripts/test-trunk-ci.sh --host-only` (A2-2228/A2-2258/A2-2323);
`scripts/test-a2hid.sh` adds shell-level dry-run determinism and fake-port
checks.
