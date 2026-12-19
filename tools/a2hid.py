#!/usr/bin/env python3
"""a2hid -- drive a CH9329 USB-HID keyboard module from the host (A2-2035).

    a2hid.py --dry-run "HELLO"
    a2hid.py --device /dev/ttyACM0 --delay-ms 12 "HELLO\r"
    a2hid.py --pty /dev/pts/3 --key ctrl-a --key up

The CH9329 speaks a small framed serial protocol. Every frame is
``0x57 0xAB CMD LEN DATA... SUM`` where SUM is the low byte of the sum of
all preceding bytes. Sending a key is CMD_SEND_KB_GENERAL_DATA (0x02)
with the 8-byte USB HID boot-keyboard report (modifier, reserved,
key1..key6). Each key press is always paired with an all-zero release
report so a key can never stick on the Apple IIe.

Apple //e mapping notes: OpenApple is the HID Left-GUI modifier (0x08)
and SolidApple is Left-Alt (0x04), matching common //e-to-USB adapters.
Ctrl-A..Ctrl-Z are control bytes 0x01..0x1A except Tab, Enter, Esc and
Backspace keep their dedicated keys. The Ctrl-OpenApple-Reset combo is
refused unless --allow-reset-combo is given; its exact keycode on the
bench wiring is unverified (see docs/hardware/a2hid-ch9329.md).

Exit: 0 sent, 1 refused, 2 usage, 3 device or malformed-reply failure.
"""
import argparse
import os
import select
import sys
import termios
import time

HDR = b"\x57\xab"
CMD_SEND_KB_GENERAL_DATA = 0x02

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


def checksum(data):
    return sum(data) & 0xFF


def encode_frame(cmd, data=b""):
    if not 0 <= cmd <= 0xFF:
        raise ValueError(f"command out of byte range: {cmd!r}")
    data = bytes(data)
    if len(data) > 0xFF:
        raise ValueError(f"frame data too long: {len(data)} bytes (max 255)")
    body = HDR + bytes((cmd, len(data))) + data
    return body + bytes((checksum(body),))


def decode_frame(buf):
    """(cmd, data) for one whole checked frame, else FrameError. Fail closed."""
    buf = bytes(buf)
    if len(buf) < 5:
        raise FrameError(f"frame too short: {len(buf)} bytes")
    if buf[:2] != HDR:
        raise FrameError(f"bad header: {buf[:2].hex()}")
    cmd, length = buf[2], buf[3]
    if length != len(buf) - 5:
        raise FrameError(f"length byte {length} != actual {len(buf) - 5}")
    if checksum(buf[:-1]) != buf[-1]:
        raise FrameError("checksum mismatch")
    return cmd, buf[4:-1]


def hid_report(modifier=0, keys=()):
    keys = list(keys)
    if len(keys) > 6:
        raise ValueError("boot keyboard report holds at most 6 keys")
    if not 0 <= modifier <= 0xFF:
        raise ValueError(f"modifier out of byte range: {modifier!r}")
    for key in keys:
        if not 0 <= key <= 0xFF:
            raise ValueError(f"keycode out of byte range: {key!r}")
    return bytes((modifier, 0)) + bytes(keys + [0] * (6 - len(keys)))


def is_reset_combo(modifier, keys):
    return modifier == RESET_COMBO[0] and KEY_RESET in keys


def char_to_events(ch):
    """One character -> [(modifier, keycode)]."""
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
    name = name.strip().lower()
    if name in KEY_NAMES:
        return [KEY_NAMES[name]]
    if len(name) == 1:
        return char_to_events(name)
    if name.startswith("ctrl-") and len(name) == 6 and "a" <= name[5] <= "z":
        return [(MOD_LCTRL, KEY_A + ord(name[5]) - ord("a"))]
    if name.startswith("shift-") and len(name) == 7 and "a" <= name[6] <= "z":
        return [(MOD_LSHIFT, KEY_A + ord(name[6]) - ord("a"))]
    if name.startswith("alt-") and len(name) == 5 and "a" <= name[4] <= "z":
        return [(MOD_LALT, KEY_A + ord(name[4]) - ord("a"))]
    if name.startswith("openapple-") and len(name) > 10:
        sub = parse_key_name(name[len("openapple-"):])
        return [(m | MOD_LGUI, k) for (m, k) in sub]
    if name.startswith("solidapple-") and len(name) > 11:
        sub = parse_key_name(name[len("solidapple-"):])
        return [(m | MOD_RGUI, k) for (m, k) in sub]
    raise ValueError(f"unknown key name: {name!r}")


def text_to_events(text):
    events = []
    for ch in text:
        events.extend(char_to_events(ch))
    return events


RELEASE_REPORT = hid_report()


def events_to_frames(events, allow_reset_combo=False):
    """Press+release frame pairs; refuses Ctrl-OpenApple-Reset by default."""
    frames = []
    for modifier, key in events:
        if is_reset_combo(modifier, (key,)) and not allow_reset_combo:
            raise Refused(
                "refusing Ctrl-OpenApple-Reset; pass --allow-reset-combo to override")
        frames.append(encode_frame(CMD_SEND_KB_GENERAL_DATA,
                                    hid_report(modifier, (key,))))
        frames.append(encode_frame(CMD_SEND_KB_GENERAL_DATA, RELEASE_REPORT))
    return frames


class SerialTransport:
    """Raw tty transport on a device path (serial device or PTY slave)."""

    def __init__(self, path, timeout=1.0):
        self.path, self.timeout = path, timeout
        try:
            self.fd = os.open(path, os.O_RDWR | os.O_NOCTTY)
        except OSError as exc:
            raise DeviceError(f"cannot open {path}: {exc.strerror or exc}") from exc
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

    def write(self, data):
        view = memoryview(data)
        while view:
            try:
                n = os.write(self.fd, view)
            except OSError as exc:
                raise DeviceError(
                    f"write to {self.path} failed: {exc.strerror or exc}") from exc
            view = view[n:]

    def read_frame(self, cmd):
        """Read and strictly validate one reply frame; fail closed."""
        buf, deadline = b"", time.monotonic() + self.timeout
        while time.monotonic() < deadline:
            wait = max(0.0, deadline - time.monotonic())
            ready, _, _ = select.select([self.fd], [], [], wait)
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
            if len(buf) >= 5 and buf[3] == len(buf) - 5:
                break
        if not buf:
            raise DeviceError(f"no reply from {self.path}")
        try:
            rcmd, data = decode_frame(buf)
        except FrameError as exc:
            raise DeviceError(f"malformed reply from {self.path}: {exc}") from exc
        if rcmd != cmd:
            raise DeviceError(f"unexpected reply cmd 0x{rcmd:02x} (want 0x{cmd:02x})")
        return data

    def close(self):
        os.close(self.fd)


class DryRunTransport:
    def __init__(self):
        self.frames = []

    def write(self, data):
        self.frames.append(bytes(data))

    def read_frame(self, cmd):
        data = encode_frame(cmd, b"\x00")
        decode_frame(data)  # self-check, never fails silently
        return b"\x00"

    def close(self):
        pass


def send_events(transport, events, delay_ms=0, allow_reset_combo=False, log=None):
    frames = events_to_frames(events, allow_reset_combo=allow_reset_combo)
    press = frames[0::2]
    for i, frame in enumerate(frames):
        transport.write(frame)
        transport.read_frame(CMD_SEND_KB_GENERAL_DATA)
        if log is not None:
            log(frame)
        if delay_ms and i % 2 == 1 and press and i // 2 < len(press) - 1:
            time.sleep(delay_ms / 1000.0)
    return frames


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("text", nargs="?", default="", help="text to type (escapes allowed)")
    ap.add_argument("--key", action="append", default=[], metavar="NAME",
                    help="named key (e.g. up, ctrl-c, ctrl-u, esc, enter); repeatable")
    ap.add_argument("--device", help="serial device, e.g. /dev/ttyACM0")
    ap.add_argument("--pty", help="PTY slave path for loopback testing")
    ap.add_argument("--dry-run", action="store_true", help="print frames, send nothing")
    ap.add_argument("--delay-ms", type=int, default=0, help="delay between keys")
    ap.add_argument("--allow-reset-combo", action="store_true",
                    help="allow Ctrl-OpenApple-Reset (bench wiring unverified)")
    args = ap.parse_args(argv)
    if args.delay_ms < 0:
        ap.error("--delay-ms must be >= 0")
    if not (args.dry_run or args.device or args.pty):
        ap.error("one of --dry-run, --device or --pty is required")
    try:
        text = args.text.encode().decode("unicode_escape") if "\\" in args.text else args.text
        events = text_to_events(text)
        for name in args.key:
            events.extend(parse_key_name(name))
    except ValueError as exc:
        print(f"a2hid: {exc}", file=sys.stderr)
        return 2
    if not events:
        ap.error("nothing to send")
    try:
        frames = events_to_frames(events, allow_reset_combo=args.allow_reset_combo)
    except Refused as exc:
        print(f"a2hid: {exc}", file=sys.stderr)
        return 1
    if args.dry_run:
        for frame in frames:
            print(frame.hex())
        return 0
    try:
        transport = SerialTransport(args.pty or args.device)
    except DeviceError as exc:
        print(f"a2hid: {exc}", file=sys.stderr)
        return 3
    try:
        send_events(transport, events, delay_ms=args.delay_ms,
                    allow_reset_combo=args.allow_reset_combo)
    except (Refused, DeviceError) as exc:
        print(f"a2hid: {exc}", file=sys.stderr)
        return 3 if isinstance(exc, DeviceError) else 1
    finally:
        transport.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
