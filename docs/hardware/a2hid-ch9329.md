# a2hid — CH9329 USB keyboard injection (host side)

`tools/a2hid.py` (stdlib Python 3) types on the Enhanced //e keyboard path
for automated bench testing once CH9329 hardware is wired in. It is a host
tool only: it holds no guest code and is never built into an image.

## Wiring (assumed, unverified on hardware)

```
host --serial (9600 8N1)--> CH9329 module --USB HID keyboard--> //e keyboard interface
```

The exact electrical wiring, module baud setting, and the IIe-side keycode
for Reset have **not** been exercised against real hardware (no bench time
in A2-2035). Treat the reset keycode (`KEY_RESET`, currently HID Delete) as
a placeholder behind the `--allow-reset-combo` override.

## Protocol

Frame: `57 AB CMD LEN DATA... SUM`, `SUM = sum(preceding bytes) & 0xFF`.
Keypresses use `CMD_SEND_KB_GENERAL_DATA (0x02)` carrying the 8-byte HID
boot report (modifier, reserved, key1..key6). Every press is followed by
an all-zero release report. Replies are strictly validated (header,
length, checksum, command echo); a malformed or missing reply aborts the
run before the next key is sent (fail closed, exit 3).

Apple mapping: OpenApple = Left-GUI (0x08), SolidApple = Right-GUI (0x80).
Control bytes 0x01–0x1A map to Ctrl-A..Ctrl-Z except Tab, Enter, Esc, and
Backspace (0x08/0x7F); named keys cover arrows, Esc, Tab, Enter, Backspace,
Delete, F1–F12, Home/End/PageUp/PageDown/Insert, and
`ctrl-<letter>` / `shift-<letter>` / `alt-<letter>` / `openapple-<key>` /
`solidapple-<key>`. Frame encode and HID-report construction reject
out-of-byte-range commands, keycodes, and modifiers, and frame data over
255 bytes.

## Use

```bash
python3 tools/a2hid.py --dry-run "HELLO"            # print frames, send nothing
python3 tools/a2hid.py --device /dev/ttyACM0 --delay-ms 12 "HELLO\r"
python3 tools/a2hid.py --pty /dev/pts/N --key ctrl-c --key up
scripts/test-a2hid.sh                               # PTY loopback + unit tests
```

`Ctrl-OpenApple-Reset` is refused (exit 1) unless `--allow-reset-combo` is
passed, because it resets the machine. Exit codes: 0 sent, 1 refused,
2 usage, 3 device/reply failure (including a device that cannot be opened).
Pure-host tests need no hardware: `python3 tools/test-a2hid.py` uses a fake
in-memory serial transport plus a PTY loopback.
