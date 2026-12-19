#!/usr/bin/env python3
"""Pure-host unit tests for tools/a2hid.py (A2-2066, originally A2-2035).

No real serial devices: a fake in-memory transport stands in for the
CH9329, and the PTY loopback uses pty.openpty(). Run directly
(``python3 tools/test-a2hid.py``) or via scripts/test-a2hid.sh.
"""
import os
import pty
import select
import subprocess
import sys
import threading
import time
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import a2hid as m  # noqa: E402

TOOLS = os.path.dirname(os.path.abspath(__file__))
A2HID = os.path.join(TOOLS, "a2hid.py")


def run_cli(*args):
    return subprocess.run([sys.executable, A2HID, *args],
                          capture_output=True, text=True, timeout=30)


class FakeSerialTransport:
    """In-memory fake serial: records writes, plays back queued replies."""

    def __init__(self, replies=()):
        self.written = []
        self.replies = list(replies)  # raw reply bytes, one per read_frame
        self.closed = False

    def write(self, data):
        self.written.append(bytes(data))

    def read_frame(self, cmd):
        if not self.replies:
            raise m.DeviceError("no reply queued")
        try:
            rcmd, data = m.decode_frame(self.replies.pop(0))
        except m.FrameError as exc:  # like SerialTransport: fail closed
            raise m.DeviceError(f"malformed reply: {exc}") from exc
        if rcmd != cmd:
            raise m.DeviceError(f"unexpected reply cmd 0x{rcmd:02x}")
        return data

    def close(self):
        self.closed = True


def ok_replies(n, cmd=m.CMD_SEND_KB_GENERAL_DATA):
    return [m.encode_frame(cmd, b"\x00")] * n


class FrameCodecTest(unittest.TestCase):
    def test_exact_bytes_and_checksum(self):
        frame = m.encode_frame(0x02, m.hid_report(0, (0x04,)))
        prefix = bytes([0x57, 0xAB, 0x02, 0x08, 0x00, 0x00, 0x04, 0, 0, 0, 0, 0])
        self.assertEqual(frame, prefix + bytes([sum(prefix) & 0xFF]))

    def test_roundtrip(self):
        for cmd, data in [(0x02, bytes(8)), (0x00, b""), (0xFF, b"\x01\x02")]:
            self.assertEqual(m.decode_frame(m.encode_frame(cmd, data)), (cmd, data))

    def test_decode_rejects_malformed(self):
        good = m.encode_frame(0x02, b"\x00")
        bads = [b"", b"\x57", b"\x00\xab" + good[2:], good[:-1] + b"\x00",
                good[:-1], good[:3] + b"\x09" + good[4:], good + b"\x00"]
        for bad in bads:
            with self.assertRaises(m.FrameError, msg=bad.hex()):
                m.decode_frame(bad)

    def test_encode_rejects_out_of_range(self):
        for cmd, data in [(-1, b""), (256, b""), (0x02, bytes(256))]:
            with self.assertRaises(ValueError):
                m.encode_frame(cmd, data)

    def test_checksum_is_sum_low_byte(self):
        self.assertEqual(m.checksum(b"\xff\xff"), 0xFE)
        self.assertEqual(m.checksum(b""), 0)


class KeymapTest(unittest.TestCase):
    def test_ascii_and_modifiers(self):
        cases = {"a": (0, 0x04), "z": (0, 0x1D), "A": (2, 0x04), "Z": (2, 0x1D),
                 "1": (0, 0x1E), "0": (0, 0x27), "!": (2, 0x1E), " ": (0, 0x2C),
                 "-": (0, 0x2D), "_": (2, 0x2D), "/": (0, 0x38), "?": (2, 0x38),
                 "\r": (0, 0x28), "\n": (0, 0x28), "\t": (0, 0x2B), "\x1b": (0, 0x29),
                 "\x7f": (0, 0x2A), "\x08": (0, 0x2A), "\x01": (1, 0x04),
                 "\x03": (1, 0x06), "\x15": (1, 0x18), "\x1a": (1, 0x1D)}
        for ch, want in cases.items():
            self.assertEqual(m.char_to_events(ch), [want], repr(ch))

    def test_unmapped_char_rejected(self):
        with self.assertRaises(ValueError):
            m.char_to_events("é")

    def test_named_keys(self):
        cases = {"ctrl-c": (1, 0x06), "ctrl-u": (1, 0x18), "shift-a": (2, 0x04),
                 "alt-a": (4, 0x04), "up": (0, 0x52), "openapple-a": (8, 0x04),
                 "solidapple-a": (0x80, 0x04), "f1": (0, 0x3A), "f12": (0, 0x45),
                 "home": (0, 0x4A), "pageup": (0, 0x4B), "end": (0, 0x4D),
                 "pagedown": (0, 0x4E), "insert": (0, 0x49), "enter": (0, 0x28)}
        for name, want in cases.items():
            self.assertEqual(m.parse_key_name(name), [want], name)

    def test_unknown_key_rejected(self):
        for name in ["bogus", "f13", "ctrl-", "", "ctrl-1"]:
            with self.assertRaises(ValueError, msg=name):
                m.parse_key_name(name)

    def test_report_shape_and_validation(self):
        self.assertEqual(m.hid_report(3, (1, 2)),
                         bytes([3, 0, 1, 2, 0, 0, 0, 0]))
        for kwargs in [dict(keys=tuple(range(7))), dict(modifier=256),
                       dict(modifier=-1), dict(keys=(256,)), dict(keys=(-1,))]:
            with self.assertRaises(ValueError, msg=str(kwargs)):
                m.hid_report(**kwargs)


class EventsTest(unittest.TestCase):
    def test_press_release_pairing(self):
        frames = m.events_to_frames(m.text_to_events("Ab"))
        self.assertEqual(len(frames), 4)
        for rel in frames[1::2]:
            self.assertEqual(m.decode_frame(rel)[1], bytes(8))

    def test_reset_combo_refused_and_override(self):
        combo = m.parse_key_name("ctrl-openapple-reset")
        with self.assertRaises(m.Refused):
            m.events_to_frames(combo)
        self.assertEqual(
            len(m.events_to_frames(combo, allow_reset_combo=True)), 2)
        # The same combo spelled via the openapple- prefix is also refused.
        with self.assertRaises(m.Refused):
            m.events_to_frames(m.parse_key_name("openapple-ctrl-reset"))


class FakeSerialTest(unittest.TestCase):
    def test_send_events_over_fake_serial(self):
        fake = FakeSerialTransport(ok_replies(4))
        sent = m.send_events(fake, m.text_to_events("Hi"))
        self.assertEqual(fake.written, sent)
        self.assertEqual(len(sent), 4)

    def test_malformed_reply_fails_closed(self):
        fake = FakeSerialTransport([b"\xde\xad\xbe\xef"])
        with self.assertRaises(m.DeviceError):
            m.send_events(fake, m.text_to_events("ABC"))
        self.assertEqual(len(fake.written), 1)  # second key never sent

    def test_wrong_cmd_reply_fails_closed(self):
        fake = FakeSerialTransport(ok_replies(1, cmd=0x99))
        with self.assertRaises(m.DeviceError):
            m.send_events(fake, m.text_to_events("A"))
        self.assertEqual(len(fake.written), 1)

    def test_missing_reply_fails_closed(self):
        fake = FakeSerialTransport()
        with self.assertRaises(m.DeviceError):
            m.send_events(fake, m.text_to_events("A"))


class MissingDeviceTest(unittest.TestCase):
    def test_open_missing_path_is_device_error(self):
        with self.assertRaises(m.DeviceError):
            m.SerialTransport("/nonexistent-dir-a2hid/a2hid-nope")

    def test_cli_missing_device_exits_3(self):
        r = run_cli("--device", "/nonexistent-dir-a2hid/a2hid-nope", "A")
        self.assertEqual(r.returncode, 3, r.stderr)
        self.assertIn("a2hid:", r.stderr)


class PtyLoopbackTest(unittest.TestCase):
    def test_pty_loopback(self):
        master, slave = pty.openpty()
        received, errors, stop = [], [], threading.Event()

        def responder():
            buf = b""
            while not stop.is_set():
                ready, _, _ = select.select([master], [], [], 0.2)
                if not ready:
                    continue
                try:
                    chunk = os.read(master, 64)
                except OSError:
                    break
                if not chunk:
                    break
                buf += chunk
                while len(buf) >= 5:
                    ln = buf[3]
                    if len(buf) < ln + 5:
                        break
                    frame, buf = buf[:ln + 5], buf[ln + 5:]
                    received.append(frame)
                    try:
                        cmd, _ = m.decode_frame(frame)
                        os.write(master, m.encode_frame(cmd, b"\x00"))
                    except m.FrameError as exc:
                        errors.append(str(exc))
                        os.write(master, b"\xde\xad\xbe\xef")

        thread = threading.Thread(target=responder, daemon=True)
        thread.start()
        try:
            transport = m.SerialTransport(os.ttyname(slave), timeout=2.0)
            try:
                m.send_events(transport, m.text_to_events("OK"), delay_ms=1)
            finally:
                transport.close()
            time.sleep(0.3)
        finally:
            stop.set()
            thread.join(timeout=2)
            os.close(master)
            os.close(slave)
        self.assertEqual(errors, [])
        self.assertEqual(len(received), 4)
        for rel in received[1::2]:
            self.assertEqual(m.decode_frame(rel)[1], bytes(8))


class CliTest(unittest.TestCase):
    def test_dry_run(self):
        r = run_cli("--dry-run", "Hi")
        self.assertEqual(r.returncode, 0, r.stderr)
        lines = r.stdout.strip().splitlines()
        self.assertEqual(len(lines), 4)
        self.assertTrue(all(len(x) == 26 for x in lines))

    def test_dry_run_deterministic(self):
        args = ["--dry-run", "Deterministic-123!", "--key", "ctrl-c", "--key", "up"]
        self.assertEqual(run_cli(*args).stdout, run_cli(*args).stdout)

    def test_reset_refused_exit_1(self):
        r = run_cli("--dry-run", "--key", "ctrl-openapple-reset")
        self.assertEqual(r.returncode, 1, r.stderr)

    def test_bad_key_exit_2(self):
        r = run_cli("--dry-run", "--key", "bogus")
        self.assertEqual(r.returncode, 2, r.stderr)

    def test_no_transport_exit_2(self):
        self.assertEqual(run_cli("Hi").returncode, 2)


if __name__ == "__main__":
    unittest.main(verbosity=2)
