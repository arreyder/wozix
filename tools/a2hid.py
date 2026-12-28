#!/usr/bin/env python3
"""a2hid -- drive a CH9329 USB-HID module from the host (A2-2035/A2-2105).

Host reference design: docs/architecture/a2hid.md (A2-2164); bench wiring:
docs/hardware/a2hid-ch9329.md.

    a2hid.py --dry-run "HELLO"        (--mock is an alias for --dry-run)
    a2hid.py --device /dev/ttyACM0 --delay-ms 12 "HELLO\r"
    a2hid.py --pty /dev/pts/3 --key ctrl-a --key up
    a2hid.py --dry-run --mouse-move=10,-5 --mouse-click left --mouse-wheel 1

The CH9329 protocol transmission-mode frame is
``0x57 0xAB ADDR CMD LEN DATA... SUM`` where SUM is the low byte of the
sum of all preceding bytes (header, address, command, length and data).
ADDR defaults to 0x00, data is limited to 64 bytes, and a success reply
uses ``CMD | 0x80`` with a one-byte status (0 = OK); ``CMD | 0xC0`` marks
an error reply. Keyboard commands carry the 8-byte USB HID boot-keyboard
report (modifier, reserved, key1..key6). Each key press is paired with an
all-zero release report so a key can never stick on the Apple IIe.
Relative and absolute mouse reports follow the CH9329 5-byte and 7-byte
layouts documented in docs/hardware/a2hid-ch9329.md. Keyboard/relative/
absolute command frames have strict frame-level decoders, and
``--timeout-ms`` sets the reply timeout in milliseconds (default 1000,
bounded 1..3600000); ``--delay-ms`` is bounded 0..3600000. Frame data,
checksums, reply frames and transports reject booleans, non-byte values,
non-finite/out-of-range timeouts/delays and invalid commands fail-closed.
Deep OpenApple/SolidApple key prefixes are parsed iteratively; frame-data
and HID-key iterables are consumed only up to their protocol bounds (65/7)
so oversized or infinite generators fail closed without materialization.

Apple //e mapping notes: OpenApple is the HID Left-GUI modifier (0x08)
and SolidApple is Right-GUI (0x80), matching common //e-to-USB adapters.
Ctrl-A..Ctrl-Z are control bytes 0x01..0x1A except Tab, Enter, Esc and
Backspace keep their dedicated keys. The Ctrl-OpenApple-Reset combo is
refused unless --allow-reset-combo is given; its exact keycode on the
bench wiring is unverified (see docs/hardware/a2hid-ch9329.md).

Exit: 0 sent, 1 refused, 2 usage, 3 device or malformed-reply failure.
``--json`` emits one JSON object (stdout on success, stderr on error)
with the same exit codes. ``send_frames(..., retries=N)`` is an opt-in
re-send of one frame after a DeviceError (default 0: fail closed with
no retry, so a lost reply can never double-type a key by default).
"""
import argparse
import json
import math
import os
import select
import sys
import termios
import time

HDR = b"\x57\xab"
DEFAULT_ADDR = 0x00
BROADCAST_ADDR = 0xFF
MAX_DATA = 64
MAX_TIMEOUT_MS = 3_600_000
MAX_TIMEOUT_S = MAX_TIMEOUT_MS / 1000.0
MAX_DELAY_MS = 3_600_000
MAX_TEXT_CHARS = 2048
MAX_EVENTS = 2048
MAX_FRAMES = 4096
MAX_MOCK_REPLIES = 4096
MAX_CHECKSUM_ITEMS = 65536
MAX_RETRIES = 1000
MAX_INT_DIGITS = 64
MAX_FRAME_BYTES = MAX_DATA + 6

CMD_GET_INFO = 0x01
CMD_SEND_KB_GENERAL_DATA = 0x02
CMD_SEND_KB_MEDIA_DATA = 0x03
CMD_SEND_MS_ABS_DATA = 0x04
CMD_SEND_MS_REL_DATA = 0x05
CMD_SEND_CUSTOM_HID_DATA = 0x06
REPLY_OK_MASK = 0x80
REPLY_ERR_MASK = 0xC0

MOD_LCTRL = 0x01
MOD_LSHIFT = 0x02
MOD_LALT = 0x04
MOD_LGUI = 0x08  # OpenApple
MOD_RCTRL = 0x10
MOD_RSHIFT = 0x20
MOD_RALT = 0x40
MOD_RGUI = 0x80  # SolidApple (right side)

KEY_NONE = 0x00
KEY_ERROR_ROLLOVER = 0x01
KEY_A, KEY_Z = 0x04, 0x1D
KEY_1, KEY_0 = 0x1E, 0x27
KEY_ENTER, KEY_ESC, KEY_BACKSPACE, KEY_TAB, KEY_SPACE = 0x28, 0x29, 0x2A, 0x2B, 0x2C
KEY_RIGHT, KEY_LEFT, KEY_DOWN, KEY_UP = 0x4F, 0x50, 0x51, 0x52
KEY_DELETE = 0x4C
KEY_INSERT, KEY_HOME, KEY_PAGEUP, KEY_END, KEY_PAGEDOWN = 0x49, 0x4A, 0x4B, 0x4D, 0x4E
KEY_F1 = 0x3A  # F1..F12 are consecutive: 0x3A..0x45
# Unverified on bench wiring: the IIe reset key has no HID boot keycode.
KEY_RESET = KEY_DELETE
RESET_COMBO = (MOD_LCTRL | MOD_LGUI, KEY_RESET)

MOUSE_LEFT = 0x01
MOUSE_RIGHT = 0x02
MOUSE_MIDDLE = 0x04
MOUSE_BUTTONS = {"left": MOUSE_LEFT, "right": MOUSE_RIGHT, "middle": MOUSE_MIDDLE}
MOUSE_REL_REPORT_ID = 0x01
MOUSE_ABS_REPORT_ID = 0x02
MOUSE_REL_DATA_LEN = 5
MOUSE_ABS_DATA_LEN = 7
MOUSE_ABS_MAX = 4095

# US-layout printable punctuation: char -> (keycode, needs_shift)
_PUNCT = {
    "-": (0x2D, False), "=": (0x2E, False), "[": (0x2F, False), "]": (0x30, False),
    "\\": (0x31, False), ";": (0x33, False), "'": (0x34, False), "`": (0x35, False),
    ",": (0x36, False), ".": (0x37, False), "/": (0x38, False),
    "!": (0x1E, True), "@": (0x1F, True), "#": (0x20, True), "$": (0x21, True),
    "%": (0x22, True), "^": (0x23, True), "&": (0x24, True), "*": (0x25, True),
    "(": (0x26, True), ")": (0x27, True), "_": (0x2D, True), "+": (0x2E, True),
    "{": (0x2F, True), "}": (0x30, True), "|": (0x31, True), ":": (0x33, True),
    '"': (0x34, True), "~": (0x35, True), "<": (0x36, True), ">": (0x37, True),
    "?": (0x38, True),
}

KEY_NAMES = {
    "enter": (0, KEY_ENTER), "return": (0, KEY_ENTER), "esc": (0, KEY_ESC),
    "escape": (0, KEY_ESC), "tab": (0, KEY_TAB), "space": (0, KEY_SPACE),
    "backspace": (0, KEY_BACKSPACE), "delete": (0, KEY_DELETE),
    "up": (0, KEY_UP), "down": (0, KEY_DOWN), "left": (0, KEY_LEFT), "right": (0, KEY_RIGHT),
    "ctrl-openapple-reset": RESET_COMBO, "ctrl-reset": (MOD_LCTRL, KEY_RESET),
    "openapple-reset": (MOD_LGUI, KEY_RESET),
    "insert": (0, KEY_INSERT), "home": (0, KEY_HOME), "pageup": (0, KEY_PAGEUP),
    "end": (0, KEY_END), "pagedown": (0, KEY_PAGEDOWN),
}
KEY_NAMES.update({f"f{n}": (0, KEY_F1 + n - 1) for n in range(1, 13)})


class Refused(Exception):
    pass


class FrameError(Exception):
    pass


class DeviceError(Exception):
    pass


def _byte(value, name):
    if isinstance(value, bool) or not isinstance(value, int) or not 0 <= value <= 0xFF:
        raise ValueError(f"{name} out of byte range: {value!r}")
    return value


def _int8(value, name):
    if isinstance(value, bool) or not isinstance(value, int) or not -128 <= value <= 127:
        raise ValueError(f"{name} out of signed byte range: {value!r}")
    return value & 0xFF


def _finite_float(value, name, *, min_value=0.0, max_value=None,
                  exclusive_min=False):
    if isinstance(value, bool) or not isinstance(value, (int, float)):
        raise ValueError(f"{name} must be a finite number")
    try:
        number = float(value)
    except OverflowError as exc:
        raise ValueError(f"{name} must be a finite number") from exc
    if not math.isfinite(number):
        raise ValueError(f"{name} must be finite")
    if number < min_value or (exclusive_min and number == min_value):
        relation = ">" if exclusive_min else ">="
        raise ValueError(f"{name} must be {relation} {min_value:g}")
    if max_value is not None and number > max_value:
        raise ValueError(f"{name} must be <= {max_value:g}")
    return number


def _mouse_buttons(buttons):
    if (isinstance(buttons, bool) or not isinstance(buttons, int)
            or not 0 <= buttons <= (MOUSE_LEFT | MOUSE_RIGHT | MOUSE_MIDDLE)):
        raise ValueError(f"mouse buttons out of range: {buttons!r}")
    return buttons


def checksum(data):
    if isinstance(data, (bytes, bytearray, memoryview)):
        size = _bytes_like_size(data)
        if size > MAX_CHECKSUM_ITEMS:
            raise ValueError(
                f"checksum data too long: {size} bytes (max {MAX_CHECKSUM_ITEMS})")
        return sum(bytes(data)) & 0xFF
    if isinstance(data, (str, int)) or isinstance(data, bool):
        raise ValueError(
            f"checksum data must be bytes-like or byte iterable, "
            f"got {type(data).__name__}")
    try:
        iterator = iter(data)
    except TypeError as exc:
        raise ValueError(
            f"checksum data must be bytes-like or byte iterable, "
            f"got {type(data).__name__}") from exc
    total = 0
    count = 0
    for item in iterator:
        if count >= MAX_CHECKSUM_ITEMS:
            raise ValueError(
                f"checksum data too long: exceeds {MAX_CHECKSUM_ITEMS} items")
        total += _byte(item, "checksum data byte")
        count += 1
    return total & 0xFF


def _coerce_bytes(data, exc_type, what="data"):
    """bytes(data) for bytes-like input, else ``exc_type`` (fail closed).

    Rejects str/int/None instead of leaking TypeError or, worse,
    interpreting an int as a zero-filled byte count.
    """
    if isinstance(data, (bytes, bytearray, memoryview)):
        return bytes(data)
    raise exc_type(f"{what} must be bytes-like, got {type(data).__name__}")


def _bytes_like_size(data):
    """Byte length of bytes-like input (memoryview uses nbytes)."""
    if isinstance(data, memoryview):
        return data.nbytes
    return len(data)


def _coerce_expected_addr(value):
    if value is None:
        return None
    try:
        return _byte(value, "expected_addr")
    except ValueError as exc:
        raise FrameError(str(exc)) from exc


def _strict_int(text):
    """argparse int type: optional sign + ASCII digits only (no ``1_0``)."""
    stripped = str(text).strip()
    digits = stripped[1:] if stripped[:1] in "+-" else stripped
    if (not digits or len(digits) > MAX_INT_DIGITS
            or not digits.isascii() or not digits.isdigit()):
        raise argparse.ArgumentTypeError(f"expected an integer: {text!r}")
    return int(stripped, 10)


def encode_frame(cmd, data=b"", addr=DEFAULT_ADDR):
    """Build one CH9329 command frame: 57 AB ADDR CMD LEN DATA SUM."""
    cmd = _byte(cmd, "command")
    addr = _byte(addr, "address")
    if isinstance(data, (bytes, bytearray, memoryview)):
        size = _bytes_like_size(data)
        if size > MAX_DATA:
            raise ValueError(
                f"frame data too long: {size} bytes (max {MAX_DATA})")
        payload = bytes(data)
    else:
        if isinstance(data, (str, int)) or isinstance(data, bool):
            raise ValueError(
                f"frame data must be bytes-like or byte iterable: {type(data).__name__}")
        if isinstance(data, (list, tuple)):
            if len(data) > MAX_DATA:
                raise ValueError(
                    f"frame data too long: {len(data)} bytes (max {MAX_DATA})")
            items = data
        else:
            try:
                iterator = iter(data)
            except TypeError as exc:
                raise ValueError(
                    f"frame data must be bytes-like or byte iterable: {type(data).__name__}") from exc
            # Bound generator/iterable consumption before materializing it.
            items = []
            for item in iterator:
                if len(items) >= MAX_DATA:
                    raise ValueError(
                        f"frame data too long: exceeds {MAX_DATA} bytes "
                        f"(max {MAX_DATA})")
                items.append(item)
        payload = bytes(_byte(item, "frame data byte") for item in items)
    if len(payload) > MAX_DATA:
        raise ValueError(f"frame data too long: {len(payload)} bytes (max {MAX_DATA})")
    body = HDR + bytes((addr, cmd, len(payload))) + payload
    return body + bytes((checksum(body),))


def decode_packet(buf):
    """(addr, cmd, data) for one whole checked frame, else FrameError."""
    if isinstance(buf, (bytes, bytearray, memoryview)):
        size = _bytes_like_size(buf)
        if size > MAX_FRAME_BYTES:
            raise FrameError(
                f"frame too long: {size} bytes (max {MAX_FRAME_BYTES})")
    buf = _coerce_bytes(buf, FrameError, "frame")
    if len(buf) < 6:
        raise FrameError(f"frame too short: {len(buf)} bytes")
    if buf[:2] != HDR:
        raise FrameError(f"bad header: {buf[:2].hex()}")
    addr, cmd, length = buf[2], buf[3], buf[4]
    if length > MAX_DATA:
        raise FrameError(f"length byte {length} exceeds max {MAX_DATA}")
    if length != len(buf) - 6:
        raise FrameError(f"length byte {length} != actual {len(buf) - 6}")
    if checksum(buf[:-1]) != buf[-1]:
        raise FrameError("checksum mismatch")
    return addr, cmd, buf[5:-1]


def decode_frame(buf, expected_addr=None):
    """(cmd, data) for one whole checked frame, else FrameError.

    If ``expected_addr`` is given, reject frames addressed elsewhere.
    """
    expected_addr = _coerce_expected_addr(expected_addr)
    addr, cmd, data = decode_packet(buf)
    if expected_addr is not None and addr != expected_addr:
        raise FrameError(
            f"unexpected address 0x{addr:02x} (want 0x{expected_addr:02x})")
    return cmd, data


def hid_report(modifier=0, keys=()):
    """8-byte USB HID boot-keyboard report (modifier, reserved, 6 keys)."""
    modifier = _byte(modifier, "modifier")
    try:
        iterator = iter(keys)
    except TypeError as exc:
        raise ValueError(
            f"keys must be an iterable of keycodes: {type(keys).__name__}") from exc
    # Bound generator/iterable consumption at the 7th key instead of
    # materializing an arbitrarily large or infinite key iterable.
    ordered = []
    for key in iterator:
        if len(ordered) >= 6:
            raise ValueError("boot keyboard report holds at most 6 keys")
        ordered.append(key)
    keys = [_byte(key, "keycode") for key in ordered]
    return bytes((modifier, 0)) + bytes(keys + [0] * (6 - len(keys)))


def keyboard_frame(modifier=0, keys=()):
    """CH9329 keyboard command frame carrying one 8-byte boot report."""
    return encode_frame(CMD_SEND_KB_GENERAL_DATA, hid_report(modifier, keys))


def mouse_rel_report(buttons=0, dx=0, dy=0, wheel=0):
    """5-byte CH9329 relative mouse report (CMD_SEND_MS_REL_DATA)."""
    buttons = _mouse_buttons(buttons)
    return bytes((
        MOUSE_REL_REPORT_ID,
        buttons,
        _int8(dx, "dx"),
        _int8(dy, "dy"),
        _int8(wheel, "wheel"),
    ))


def mouse_abs_report(buttons=0, x=0, y=0, wheel=0):
    """7-byte CH9329 absolute mouse report (CMD_SEND_MS_ABS_DATA)."""
    buttons = _mouse_buttons(buttons)
    for value, name in ((x, "x"), (y, "y")):
        if (isinstance(value, bool) or not isinstance(value, int)
                or not 0 <= value <= MOUSE_ABS_MAX):
            raise ValueError(f"{name} out of range 0..{MOUSE_ABS_MAX}: {value!r}")
    wheel = _int8(wheel, "wheel")
    return bytes((
        MOUSE_ABS_REPORT_ID,
        buttons,
        x & 0xFF, (x >> 8) & 0xFF,
        y & 0xFF, (y >> 8) & 0xFF,
        wheel,
    ))


def mouse_rel_frame(buttons=0, dx=0, dy=0, wheel=0):
    return encode_frame(CMD_SEND_MS_REL_DATA, mouse_rel_report(buttons, dx, dy, wheel))


def mouse_abs_frame(buttons=0, x=0, y=0, wheel=0):
    return encode_frame(CMD_SEND_MS_ABS_DATA, mouse_abs_report(buttons, x, y, wheel))


def mouse_click_frames(button="left"):
    if not isinstance(button, str) or button not in MOUSE_BUTTONS:
        raise ValueError(f"unknown mouse button: {button!r}")
    code = MOUSE_BUTTONS[button]
    return [mouse_rel_frame(code, 0, 0, 0), mouse_rel_frame(0, 0, 0, 0)]


def _signed_byte(value):
    return value - 256 if value >= 128 else value


def decode_hid_report(data):
    """(modifier, keys) for one 8-byte boot-keyboard report, else FrameError.

    Trailing zero key slots are trimmed; interior zeros are preserved.
    The reserved byte must be zero, as produced by ``hid_report``.
    """
    data = _coerce_bytes(data, FrameError, "keyboard report")
    if len(data) != 8:
        raise FrameError(f"keyboard report needs 8 bytes, got {len(data)}")
    if data[1] != 0:
        raise FrameError(f"keyboard report reserved byte nonzero: 0x{data[1]:02x}")
    keys = tuple(data[2:])
    while keys and keys[-1] == 0:
        keys = keys[:-1]
    return data[0], keys


def decode_mouse_rel_report(data):
    """(buttons, dx, dy, wheel) for one 5-byte relative mouse report."""
    data = _coerce_bytes(data, FrameError, "relative mouse report")
    if len(data) != MOUSE_REL_DATA_LEN:
        raise FrameError(
            f"relative mouse report needs {MOUSE_REL_DATA_LEN} bytes, got {len(data)}")
    if data[0] != MOUSE_REL_REPORT_ID:
        raise FrameError(f"relative mouse report id 0x{data[0]:02x} != 0x{MOUSE_REL_REPORT_ID:02x}")
    if data[1] & ~0x07:
        raise FrameError(f"relative mouse buttons out of range: 0x{data[1]:02x}")
    return data[1], _signed_byte(data[2]), _signed_byte(data[3]), _signed_byte(data[4])


def decode_mouse_abs_report(data):
    """(buttons, x, y, wheel) for one 7-byte absolute mouse report."""
    data = _coerce_bytes(data, FrameError, "absolute mouse report")
    if len(data) != MOUSE_ABS_DATA_LEN:
        raise FrameError(
            f"absolute mouse report needs {MOUSE_ABS_DATA_LEN} bytes, got {len(data)}")
    if data[0] != MOUSE_ABS_REPORT_ID:
        raise FrameError(f"absolute mouse report id 0x{data[0]:02x} != 0x{MOUSE_ABS_REPORT_ID:02x}")
    if data[1] & ~0x07:
        raise FrameError(f"absolute mouse buttons out of range: 0x{data[1]:02x}")
    x = data[2] | (data[3] << 8)
    y = data[4] | (data[5] << 8)
    for value, name in ((x, "x"), (y, "y")):
        if value > MOUSE_ABS_MAX:
            raise FrameError(f"absolute mouse {name} {value} exceeds {MOUSE_ABS_MAX}")
    return data[1], x, y, _signed_byte(data[6])


def decode_frames(buf):
    """[(addr, cmd, data)] for a buffer of concatenated whole frames.

    Strict: trailing bytes that do not form a complete frame are an error.
    """
    buf = _coerce_bytes(buf, FrameError, "frames buffer")
    frames = []
    offset = 0
    while offset < len(buf):
        if len(buf) - offset < 6:
            raise FrameError(f"trailing {len(buf) - offset} bytes at offset {offset}")
        length = buf[offset + 4]
        total = length + 6
        if length > MAX_DATA:
            raise FrameError(f"length byte {length} exceeds max {MAX_DATA} at offset {offset}")
        chunk = buf[offset:offset + total]
        if len(chunk) < total:
            raise FrameError(f"truncated frame at offset {offset}")
        frames.append(decode_packet(chunk))
        offset += total
    return frames


def _decode_report_payload(cmd, data):
    if cmd == CMD_SEND_KB_GENERAL_DATA:
        return decode_hid_report(data)
    if cmd == CMD_SEND_MS_REL_DATA:
        return decode_mouse_rel_report(data)
    if cmd == CMD_SEND_MS_ABS_DATA:
        return decode_mouse_abs_report(data)
    raise FrameError(f"unsupported report command 0x{cmd:02x}")


def decode_report_frame(raw, expected_addr=None):
    """(addr, cmd, report) for one strict keyboard/mouse report frame."""
    expected_addr = _coerce_expected_addr(expected_addr)
    addr, cmd, data = decode_packet(raw)
    if expected_addr is not None and addr != expected_addr:
        raise FrameError(
            f"unexpected address 0x{addr:02x} (want 0x{expected_addr:02x})")
    return addr, cmd, _decode_report_payload(cmd, data)


def _decode_exact_report_frame(raw, expected_addr, expected_cmd, decode):
    expected_addr = _coerce_expected_addr(expected_addr)
    addr, cmd, data = decode_packet(raw)
    if expected_addr is not None and addr != expected_addr:
        raise FrameError(
            f"unexpected address 0x{addr:02x} (want 0x{expected_addr:02x})")
    if cmd != expected_cmd:
        raise FrameError(
            f"unexpected command 0x{cmd:02x} (want 0x{expected_cmd:02x})")
    return (addr,) + decode(data)


def decode_keyboard_frame(raw, expected_addr=None):
    """(addr, modifier, keys) for one strict keyboard command frame."""
    return _decode_exact_report_frame(
        raw, expected_addr, CMD_SEND_KB_GENERAL_DATA, decode_hid_report)


def decode_mouse_rel_frame(raw, expected_addr=None):
    """(addr, buttons, dx, dy, wheel) for one strict relative-mouse frame."""
    return _decode_exact_report_frame(
        raw, expected_addr, CMD_SEND_MS_REL_DATA, decode_mouse_rel_report)


def decode_mouse_abs_frame(raw, expected_addr=None):
    """(addr, buttons, x, y, wheel) for one strict absolute-mouse frame."""
    return _decode_exact_report_frame(
        raw, expected_addr, CMD_SEND_MS_ABS_DATA, decode_mouse_abs_report)


def is_reset_combo(modifier, keys):
    return modifier == RESET_COMBO[0] and KEY_RESET in keys


def char_to_events(ch):
    """One character -> [(modifier, keycode)]."""
    if not isinstance(ch, str) or len(ch) != 1:
        raise ValueError(f"expected a single character: {ch!r}")
    o = ord(ch)
    if ch in "\r\n":
        return [(0, KEY_ENTER)]
    if ch == "\t":
        return [(0, KEY_TAB)]
    if ch == "\x1b":
        return [(0, KEY_ESC)]
    if ch in "\x08\x7f":
        return [(0, KEY_BACKSPACE)]
    if o == 0x00:
        return [(MOD_LCTRL, KEY_SPACE)]
    if 0x01 <= o <= 0x1A:
        return [(MOD_LCTRL, KEY_A + o - 1)]
    if "a" <= ch <= "z":
        return [(0, KEY_A + o - ord("a"))]
    if "A" <= ch <= "Z":
        return [(MOD_LSHIFT, KEY_A + o - ord("A"))]
    if "1" <= ch <= "9":
        return [(0, KEY_1 + o - ord("1"))]
    if ch == "0":
        return [(0, KEY_0)]
    if ch == " ":
        return [(0, KEY_SPACE)]
    if ch in _PUNCT:
        code, shift = _PUNCT[ch]
        return [(MOD_LSHIFT if shift else 0, code)]
    raise ValueError(f"no HID mapping for character U+{o:04X}")


def parse_key_name(name):
    if not isinstance(name, str):
        raise ValueError(f"key name must be str, got {type(name).__name__}")
    stripped = name.strip()
    modifier = 0
    base = None
    # Match named keys before stripping prefixes (so e.g. ``openapple-reset``
    # stays the KEY_NAMES combo), then strip openapple-/solidapple- prefixes
    # iteratively rather than recursively: deeply repeated prefixes fail
    # closed as ValueError instead of leaking RecursionError.
    while True:
        name = stripped.lower()
        if name in KEY_NAMES:
            base = [KEY_NAMES[name]]
            break
        if len(stripped) > 10 and stripped[:10].lower() == "openapple-":
            modifier |= MOD_LGUI
            stripped = stripped[10:].strip()
            continue
        if len(stripped) > 11 and stripped[:11].lower() == "solidapple-":
            modifier |= MOD_RGUI
            stripped = stripped[11:].strip()
            continue
        break
    if base is None:
        if len(stripped) == 1:
            # Preserve case: a single uppercase letter is the shifted key
            # (char_to_events adds Left-Shift); lowercasing first would
            # silently drop the shift.
            base = char_to_events(stripped)
        else:
            name = stripped.lower()
            if len(name) == 1:
                base = char_to_events(name)
            elif name.startswith("ctrl-") and len(name) == 6 and "a" <= name[5] <= "z":
                base = [(MOD_LCTRL, KEY_A + ord(name[5]) - ord("a"))]
            elif name.startswith("shift-") and len(name) == 7 and "a" <= name[6] <= "z":
                base = [(MOD_LSHIFT, KEY_A + ord(name[6]) - ord("a"))]
            elif name.startswith("alt-") and len(name) == 5 and "a" <= name[4] <= "z":
                base = [(MOD_LALT, KEY_A + ord(name[4]) - ord("a"))]
            else:
                raise ValueError(f"unknown key name: {name!r}")
    if modifier:
        return [(m | modifier, k) for (m, k) in base]
    return base


def text_to_events(text):
    if not isinstance(text, str):
        raise ValueError(f"text must be str, got {type(text).__name__}")
    if len(text) > MAX_TEXT_CHARS:
        raise ValueError(
            f"text too long: {len(text)} chars (max {MAX_TEXT_CHARS})")
    events = []
    for ch in text:
        events.extend(char_to_events(ch))
    return events


RELEASE_REPORT = hid_report()


def events_to_frames(events, allow_reset_combo=False):
    """Press+release frame pairs; refuses Ctrl-OpenApple-Reset by default."""
    if not isinstance(allow_reset_combo, bool):
        raise ValueError("allow_reset_combo must be a boolean")
    if isinstance(events, (str, bytes, bytearray, memoryview)) or isinstance(events, bool):
        raise ValueError("events must be an iterable of (modifier, key) pairs")
    try:
        iterator = iter(events)
    except TypeError as exc:
        raise ValueError(
            "events must be an iterable of (modifier, key) pairs") from exc
    frames = []
    event_count = 0
    for event in iterator:
        if event_count >= MAX_EVENTS:
            raise ValueError(f"too many events: exceeds {MAX_EVENTS}")
        event_count += 1
        if not isinstance(event, (tuple, list)) or len(event) != 2:
            raise ValueError(
                f"event must be a (modifier, key) pair, got {event!r}")
        modifier, key = event
        # Validate byte fields before the reset predicate so malformed
        # modifier/key types fail as ValueError rather than Refused.
        modifier = _byte(modifier, "modifier")
        key = _byte(key, "keycode")
        if is_reset_combo(modifier, (key,)) and not allow_reset_combo:
            raise Refused(
                "refusing Ctrl-OpenApple-Reset; pass --allow-reset-combo to override")
        frames.append(keyboard_frame(modifier, (key,)))
        frames.append(keyboard_frame())
    return frames


def validate_reply(raw, cmd, expected_addr=DEFAULT_ADDR):
    """Decode and validate a CH9329 reply frame; fail closed with DeviceError."""
    try:
        cmd = _byte(cmd, "command")
    except ValueError as exc:
        raise DeviceError(str(exc)) from exc
    try:
        rcmd, data = decode_frame(raw, expected_addr=expected_addr)
    except FrameError as exc:
        raise DeviceError(f"malformed reply: {exc}") from exc
    error_cmd = (cmd | REPLY_ERR_MASK) & 0xFF
    ok_cmd = (cmd | REPLY_OK_MASK) & 0xFF
    if rcmd == error_cmd:
        if len(data) != 1:
            raise DeviceError(
                f"CH9329 error reply cmd 0x{rcmd:02x} has {len(data)} data "
                "bytes (want 1)")
        raise DeviceError(
            f"CH9329 error reply cmd 0x{rcmd:02x} (status 0x{data[0]:02x})")
    if rcmd != ok_cmd:
        raise DeviceError(
            f"unexpected reply cmd 0x{rcmd:02x} (want 0x{ok_cmd:02x})")
    if len(data) != 1:
        raise DeviceError(f"reply data length {len(data)} != 1")
    if data[0] != 0:
        raise DeviceError(
            f"CH9329 command 0x{cmd:02x} failed: status 0x{data[0]:02x}")
    return data


class SerialTransport:
    """Raw tty transport on a device path (serial device or PTY slave)."""

    def __init__(self, path, timeout=1.0):
        self.timeout = _finite_float(
            timeout, "timeout", min_value=0.0, max_value=MAX_TIMEOUT_S,
            exclusive_min=True)
        self.path = path
        try:
            self.fd = os.open(path, os.O_RDWR | os.O_NOCTTY)
        except OSError as exc:
            raise DeviceError(f"cannot open {path}: {exc.strerror or exc}") from exc
        except (TypeError, ValueError) as exc:
            raise DeviceError(f"cannot open {path}: {exc}") from exc
        try:
            attrs = termios.tcgetattr(self.fd)
            attrs[0] = attrs[1] = 0
            attrs[2] |= termios.CS8 | termios.CREAD | termios.CLOCAL
            attrs[2] &= ~termios.PARENB
            attrs[3] &= ~(termios.ICANON | termios.ECHO | termios.ISIG | termios.IEXTEN)
            attrs[4] = attrs[5] = termios.B9600
            attrs[6][termios.VMIN] = 0
            attrs[6][termios.VTIME] = 0
            termios.tcsetattr(self.fd, termios.TCSANOW, attrs)
            termios.tcflush(self.fd, termios.TCIOFLUSH)
        except termios.error:
            pass  # not a tty (regular file): still allow write/read
        except BaseException:
            os.close(self.fd)
            raise
        self.closed = False

    def write(self, data):
        if self.closed:
            raise DeviceError(f"write to {self.path} on closed transport")
        payload = _coerce_bytes(data, DeviceError, "write data")
        view = memoryview(payload)
        while view:
            try:
                n = os.write(self.fd, view)
            except OSError as exc:
                raise DeviceError(
                    f"write to {self.path} failed: {exc.strerror or exc}") from exc
            if n <= 0:
                raise DeviceError(f"write to {self.path} made no progress")
            view = view[n:]

    def read_frame(self, cmd):
        """Read and strictly validate one reply frame; fail closed."""
        if self.closed:
            raise DeviceError(f"read from {self.path} on closed transport")
        try:
            cmd = _byte(cmd, "command")
        except ValueError as exc:
            raise DeviceError(str(exc)) from exc
        buf, deadline = b"", time.monotonic() + self.timeout
        while time.monotonic() < deadline:
            wait = max(0.0, deadline - time.monotonic())
            try:
                ready, _, _ = select.select([self.fd], [], [], wait)
            except (OSError, ValueError) as exc:
                raise DeviceError(
                    f"read from {self.path} failed: {exc}") from exc
            if not ready:
                break
            try:
                chunk = os.read(self.fd, 64)
            except OSError as exc:
                raise DeviceError(
                    f"read from {self.path} failed: {exc.strerror or exc}") from exc
            if not chunk:
                break
            buf += chunk
            idx = buf.find(HDR)
            if idx < 0:
                buf = buf[-1:] if buf.endswith(HDR[:1]) else b""
                continue
            if idx:
                buf = buf[idx:]
            if len(buf) < 5:
                continue
            length = buf[4]
            if length > MAX_DATA:
                raise DeviceError(
                    f"malformed reply from {self.path}: length byte {length} exceeds {MAX_DATA}")
            total = length + 6
            if len(buf) < total:
                continue
            if len(buf) > total:
                raise DeviceError(
                    f"malformed reply from {self.path}: trailing {len(buf) - total} bytes")
            frame = buf[:total]
            try:
                return validate_reply(frame, cmd)
            except DeviceError as exc:
                raise DeviceError(f"reply from {self.path}: {exc}") from exc
        if not buf:
            raise DeviceError(f"no reply from {self.path}")
        raise DeviceError(f"malformed reply from {self.path}: incomplete frame")

    def close(self):
        if not self.closed:
            os.close(self.fd)
            self.closed = True


class MockSerialTransport:
    """In-memory mock CH9329 serial transport for deterministic tests.

    ``replies`` may hold raw reply frames consumed one per ``read_frame``;
    with ``auto_ack=True`` (default) an empty queue synthesizes a valid
    ``cmd | 0x80`` success reply. ``fail_after`` raises DeviceError on the
    Nth (0-based) write; ``fail_write=True`` fails every write.
    """

    def __init__(self, replies=(), auto_ack=True, fail_after=None, fail_write=False):
        if not isinstance(auto_ack, bool):
            raise ValueError("auto_ack must be a boolean")
        if not isinstance(fail_write, bool):
            raise ValueError("fail_write must be a boolean")
        if fail_after is not None and (isinstance(fail_after, bool)
                                       or not isinstance(fail_after, int)
                                       or fail_after < 0):
            raise ValueError("fail_after must be an int >= 0 or None")
        if (isinstance(replies, (str, bytes, bytearray, memoryview))
                or isinstance(replies, bool)):
            raise ValueError("replies must be an iterable of bytes-like frames")
        try:
            reply_iterator = iter(replies)
        except TypeError as exc:
            raise ValueError(
                "replies must be an iterable of bytes-like frames") from exc
        self.written = []
        self.replies = []
        for reply in reply_iterator:
            if len(self.replies) >= MAX_MOCK_REPLIES:
                raise ValueError(
                    f"too many mock replies: exceeds {MAX_MOCK_REPLIES}")
            self.replies.append(_coerce_bytes(reply, ValueError, "mock reply"))
        self.auto_ack = auto_ack
        self.fail_after = fail_after
        self.fail_write = fail_write
        self.closed = False

    def write(self, data):
        if self.closed:
            raise DeviceError("write on closed mock transport")
        if self.fail_write or (self.fail_after is not None
                               and len(self.written) >= self.fail_after):
            raise DeviceError("mock write failure")
        frame = _coerce_bytes(data, DeviceError, "mock write frame")
        try:
            decode_packet(frame)
        except FrameError as exc:
            raise DeviceError(f"mock write malformed frame: {exc}") from exc
        self.written.append(frame)

    def read_frame(self, cmd):
        if self.closed:
            raise DeviceError("read on closed mock transport")
        try:
            cmd = _byte(cmd, "command")
        except ValueError as exc:
            raise DeviceError(str(exc)) from exc
        if self.replies:
            raw = self.replies.pop(0)
        elif self.auto_ack:
            raw = encode_frame((cmd | REPLY_OK_MASK) & 0xFF, b"\x00")
        else:
            raise DeviceError("no reply queued")
        return validate_reply(raw, cmd)

    def close(self):
        self.closed = True


class DryRunTransport:
    """No-device transport for --dry-run; records frames and fakes success."""

    def __init__(self):
        self.frames = []

    def write(self, data):
        frame = _coerce_bytes(data, DeviceError, "frame")
        try:
            decode_packet(frame)
        except FrameError as exc:
            raise DeviceError(f"dry-run write malformed frame: {exc}") from exc
        self.frames.append(frame)

    def read_frame(self, cmd):
        try:
            cmd = _byte(cmd, "command")
        except ValueError as exc:
            raise DeviceError(str(exc)) from exc
        raw = encode_frame((cmd | REPLY_OK_MASK) & 0xFF, b"\x00")
        validate_reply(raw, cmd)
        return b"\x00"

    def close(self):
        pass


def send_frames(transport, frames, delay_ms=0, log=None, retries=0):
    """Send frames in order, waiting for and validating each CH9329 reply.

    ``retries`` (default 0) re-sends the same frame after a DeviceError
    at most that many times. It is opt-in because a lost reply after the
    device acted would double-type on a retry; the default fails closed
    at the first device error with no further frames written.
    """
    delay_ms = _finite_float(
        delay_ms, "delay_ms", min_value=0.0, max_value=MAX_DELAY_MS)
    if log is not None and not callable(log):
        raise ValueError("log must be callable or None")
    if isinstance(retries, bool) or not isinstance(retries, int) or retries < 0:
        raise ValueError("retries must be an integer >= 0")
    if retries > MAX_RETRIES:
        raise ValueError(f"retries must be <= {MAX_RETRIES}")
    if (isinstance(frames, (str, bytes, bytearray, memoryview))
            or isinstance(frames, bool)):
        raise ValueError("frames must be an iterable of frame bytes")
    try:
        iterator = iter(frames)
    except TypeError as exc:
        raise ValueError(
            "frames must be an iterable of frame bytes") from exc
    ordered = []
    for frame in iterator:
        if len(ordered) >= MAX_FRAMES:
            raise ValueError(f"too many frames: exceeds {MAX_FRAMES}")
        frame = _coerce_bytes(frame, ValueError, "frame")
        try:
            cmd, _ = decode_frame(frame)
        except FrameError as exc:
            raise ValueError(f"invalid frame: {exc}") from exc
        ordered.append((frame, cmd))
    for i, (frame, cmd) in enumerate(ordered):
        attempts = 0
        while True:
            try:
                transport.write(frame)
                transport.read_frame(cmd)
                break
            except DeviceError:
                attempts += 1
                if attempts > retries:
                    raise
        if log is not None:
            log(frame)
        if delay_ms and i < len(ordered) - 1:
            time.sleep(delay_ms / 1000.0)
    return [frame for frame, _ in ordered]


def send_events(transport, events, delay_ms=0, allow_reset_combo=False, log=None):
    frames = events_to_frames(events, allow_reset_combo=allow_reset_combo)
    return send_frames(transport, frames, delay_ms=delay_ms, log=log)


def _parse_pair(spec, name):
    if not isinstance(spec, str):
        raise ValueError(
            f"{name} expects two comma-separated integers: {spec!r}")
    parts = spec.split(",")
    if len(parts) != 2:
        raise ValueError(f"{name} expects two comma-separated integers: {spec!r}")
    values = []
    for part in parts:
        text = part.strip()
        digits = text[1:] if text[:1] in "+-" else text
        if (not digits or len(digits) > MAX_INT_DIGITS
                or not digits.isascii() or not digits.isdigit()):
            raise ValueError(f"{name} expects two integers: {spec!r}")
        values.append(int(text, 10))
    return values[0], values[1]


def _unescape_text(text):
    """Decode backslash escapes in CLI text without mangling UTF-8.

    Invalid escapes raise ValueError (exit 2 at the CLI) rather than
    silently typing the raw characters (Python's unicode_escape codec
    otherwise preserves unknown escapes such as ``\\q``).
    """
    if not isinstance(text, str):
        raise ValueError(f"text must be str, got {type(text).__name__}")
    if len(text) > MAX_TEXT_CHARS:
        raise ValueError(
            f"text too long: {len(text)} chars (max {MAX_TEXT_CHARS})")
    if "\\" not in text:
        return text

    def _require_hex(start, count, escape):
        chunk = text[start:start + count]
        if (len(chunk) != count
                or any(c not in "0123456789abcdefABCDEF" for c in chunk)):
            raise ValueError(
                f"invalid escape sequence in text: {escape!r}")

    i = 0
    while i < len(text):
        if text[i] != "\\":
            i += 1
            continue
        if i + 1 >= len(text):
            raise ValueError("invalid escape sequence in text: trailing backslash")
        esc = text[i + 1]
        if esc in "abfnrtv'\"\\":
            i += 2
        elif esc in "01234567":
            j = i + 2
            while j < len(text) and j < i + 4 and text[j] in "01234567":
                j += 1
            i = j
        elif esc == "x":
            _require_hex(i + 2, 2, text[i:i + 4])
            i += 4
        elif esc == "u":
            _require_hex(i + 2, 4, text[i:i + 6])
            i += 6
        elif esc == "U":
            _require_hex(i + 2, 8, text[i:i + 10])
            i += 10
        elif esc == "N":
            end = text.find("}", i + 3) if text[i + 2:i + 3] == "{" else -1
            if end <= i + 3:
                raise ValueError("invalid escape sequence in text: \\N{...}")
            i = end + 1
        else:
            raise ValueError(f"invalid escape sequence in text: \\{esc}")
    try:
        return text.encode("utf-8").decode("unicode_escape").encode("latin-1").decode("utf-8")
    except (UnicodeDecodeError, UnicodeEncodeError) as exc:
        raise ValueError(f"invalid escape sequence in text: {exc}") from exc


class _Parser(argparse.ArgumentParser):
    def __init__(self, *args, json_mode=False, **kwargs):
        super().__init__(*args, **kwargs)
        self._json_mode = json_mode

    def error(self, message):
        if self._json_mode:
            print(json.dumps({"ok": False, "error": message, "exit_code": 2}),
                  file=sys.stderr)
            raise SystemExit(2)
        super().error(message)


def _cli_error(exc, code, json_mode):
    if json_mode:
        print(json.dumps({"ok": False, "error": str(exc), "exit_code": code}),
              file=sys.stderr)
    else:
        print(f"a2hid: {exc}", file=sys.stderr)
    return code


def main(argv=None):
    effective = list(sys.argv[1:]) if argv is None else list(argv)
    # Flags after the argparse ``--`` separator are positional text (or
    # option values), never mode switches.  Disable prefix abbreviations so
    # option parsing is exact and matches this pre-scan.
    option_tokens = (
        effective[:effective.index("--")]
        if "--" in effective else effective)
    json_mode = "--json" in option_tokens
    ap = _Parser(description=__doc__.splitlines()[0], json_mode=json_mode,
                 allow_abbrev=False)
    ap.add_argument("text", nargs="?", default="", help="text to type (escapes allowed)")
    ap.add_argument("--key", action="append", default=[], metavar="NAME",
                    help="named key (e.g. up, ctrl-c, ctrl-u, esc, enter); repeatable")
    ap.add_argument("--mouse-move", action="append", default=[], metavar="DX,DY",
                    help="relative mouse move in signed pixels (repeatable)")
    ap.add_argument("--mouse-abs", action="append", default=[], metavar="X,Y",
                    help="absolute mouse move in CH9329 0..4095 coordinates (repeatable)")
    ap.add_argument("--mouse-click", action="append", choices=sorted(MOUSE_BUTTONS),
                    default=[], metavar="BUTTON",
                    help="mouse click: left, right or middle (repeatable)")
    ap.add_argument("--mouse-wheel", action="append", type=_strict_int, default=[],
                    metavar="STEPS", help="mouse wheel steps, signed (repeatable)")
    ap.add_argument("--device", help="serial device, e.g. /dev/ttyACM0")
    ap.add_argument("--pty", help="PTY slave path for loopback testing")
    ap.add_argument("--dry-run", "--mock", action="store_true", dest="dry_run",
                    help="print frames, send nothing (--mock is an alias)")
    ap.add_argument("--delay-ms", type=_strict_int, default=0, help="delay between frames")
    ap.add_argument("--timeout-ms", type=_strict_int, default=1000,
                    help="reply timeout in milliseconds (default 1000)")
    ap.add_argument("--json", action="store_true",
                    help="emit one JSON object (stdout on success, stderr on error)")
    ap.add_argument("--allow-reset-combo", action="store_true",
                    help="allow Ctrl-OpenApple-Reset (bench wiring unverified)")
    args = ap.parse_args(argv)
    if args.delay_ms < 0:
        ap.error("--delay-ms must be >= 0")
    if args.delay_ms > MAX_DELAY_MS:
        ap.error(f"--delay-ms must be <= {MAX_DELAY_MS}")
    if args.timeout_ms <= 0:
        ap.error("--timeout-ms must be > 0")
    if args.timeout_ms > MAX_TIMEOUT_MS:
        ap.error(f"--timeout-ms must be <= {MAX_TIMEOUT_MS}")
    transports = [
        bool(args.dry_run), args.device is not None, args.pty is not None]
    if sum(transports) > 1:
        ap.error("--dry-run, --device and --pty are mutually exclusive")
    if not any(transports):
        ap.error("one of --dry-run, --device or --pty is required")
    try:
        text = _unescape_text(args.text)
        events = text_to_events(text)
        for name in args.key:
            events.extend(parse_key_name(name))
        frames = events_to_frames(events, allow_reset_combo=args.allow_reset_combo)
        for spec in args.mouse_move:
            dx, dy = _parse_pair(spec, "--mouse-move")
            frames.append(mouse_rel_frame(0, dx, dy, 0))
        for spec in args.mouse_abs:
            x, y = _parse_pair(spec, "--mouse-abs")
            frames.append(mouse_abs_frame(0, x, y, 0))
        for button in args.mouse_click:
            frames.extend(mouse_click_frames(button))
        for steps in args.mouse_wheel:
            frames.append(mouse_rel_frame(0, 0, 0, steps))
        if len(frames) > MAX_FRAMES:
            raise ValueError(f"too many frames: exceeds {MAX_FRAMES}")
    except Refused as exc:
        return _cli_error(exc, 1, json_mode)
    except ValueError as exc:
        return _cli_error(exc, 2, json_mode)
    if not frames:
        ap.error("nothing to send")
    if args.dry_run:
        if json_mode:
            doc = {
                "ok": True, "dry_run": True, "count": len(frames),
                "timeout_ms": args.timeout_ms, "delay_ms": args.delay_ms,
                "frames_hex": [frame.hex() for frame in frames]}
            if "--mock" in option_tokens:
                doc["mock"] = True
            print(json.dumps(doc))
        else:
            for frame in frames:
                print(frame.hex())
        return 0
    try:
        transport_path = args.pty if args.pty is not None else args.device
        transport = SerialTransport(transport_path,
                                    timeout=args.timeout_ms / 1000.0)
    except DeviceError as exc:
        return _cli_error(exc, 3, json_mode)
    try:
        sent = send_frames(transport, frames, delay_ms=args.delay_ms)
    except (Refused, DeviceError) as exc:
        return _cli_error(exc, 3 if isinstance(exc, DeviceError) else 1, json_mode)
    finally:
        transport.close()
    if json_mode:
        print(json.dumps({
            "ok": True, "dry_run": False, "count": len(sent),
            "timeout_ms": args.timeout_ms, "delay_ms": args.delay_ms,
            "frames_hex": [frame.hex() for frame in sent]}))
    return 0


if __name__ == "__main__":
    sys.exit(main())
