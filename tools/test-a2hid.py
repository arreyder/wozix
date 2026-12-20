#!/usr/bin/env python3
"""Pure-host unit tests for tools/a2hid.py (A2-2105, expanded from A2-2066,
A2-2228 and A2-2258; wired into scripts/test-host-scripts.sh by A2-2164).

No real serial devices: MockSerialTransport (in a2hid.py) and an in-memory
fake stand in for the CH9329, and the PTY loopback uses pty.openpty().
Run directly (``python3 -I -B tools/test-a2hid.py``), via
``scripts/test-a2hid.sh`` or via ``scripts/test-host-scripts.sh``.
"""
import json
import math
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
    return subprocess.run([sys.executable, "-B", A2HID, *args],
                          capture_output=True, text=True, timeout=30)


class FakeSerialTransport:
    """Minimal old-style fake transport for compatibility-style tests."""

    def __init__(self, replies=()):
        self.written = []
        self.replies = list(replies)
        self.closed = False

    def write(self, data):
        self.written.append(bytes(data))

    def read_frame(self, cmd):
        if not self.replies:
            raise m.DeviceError("no reply queued")
        return m.validate_reply(self.replies.pop(0), cmd)

    def close(self):
        self.closed = True


def ok_replies(n, cmd=m.CMD_SEND_KB_GENERAL_DATA):
    return [m.encode_frame((cmd | m.REPLY_OK_MASK) & 0xFF, b"\x00")] * n


class FrameCodecTest(unittest.TestCase):
    def test_exact_bytes_and_checksum(self):
        frame = m.encode_frame(m.CMD_SEND_KB_GENERAL_DATA,
                               m.hid_report(0, (0x04,)))
        prefix = bytes([0x57, 0xAB, 0x00, 0x02, 0x08,
                        0x00, 0x00, 0x04, 0, 0, 0, 0, 0])
        self.assertEqual(frame, prefix + bytes([sum(prefix) & 0xFF]))
        self.assertEqual(len(frame), 14)  # 6 overhead + 8 data
        self.assertEqual(m.decode_packet(frame), (0, 2, m.hid_report(0, (4,))))

    def test_roundtrip_and_address(self):
        for addr, cmd, data in [(0x00, 0x02, bytes(8)),
                                (0x01, 0x01, b""),
                                (0xFF, 0x05, bytes(range(5))),
                                (0x00, 0x00, bytes(64))]:
            frame = m.encode_frame(cmd, data, addr=addr)
            self.assertEqual(m.decode_frame(frame), (cmd, data))
            self.assertEqual(m.decode_packet(frame), (addr, cmd, data))
            self.assertEqual(m.decode_frame(frame, expected_addr=addr), (cmd, data))
            if addr != 0x01:
                with self.assertRaises(m.FrameError):
                    m.decode_frame(frame, expected_addr=0x01)

    def test_decode_rejects_malformed(self):
        good = m.encode_frame(0x02, b"\x00")
        bads = [
            b"", b"\x57", b"\x57\xab\x00\x02\x00",  # too short
            b"\x00\xab" + good[2:],                  # bad header
            good[:-1] + b"\x00",                     # bad checksum
            good[:-1],                               # truncated
            good + b"\x00",                          # trailing byte
            good[:4] + b"\x09" + good[5:],           # length mismatch
            good[:4] + bytes([m.MAX_DATA + 1]) + good[5:],  # over-length
        ]
        for bad in bads:
            with self.assertRaises(m.FrameError, msg=bad.hex()):
                m.decode_frame(bad)

    def test_encode_rejects_out_of_range(self):
        for cmd, data, addr in [
            (-1, b"", 0), (256, b"", 0), (True, b"", 0),
            (0x02, bytes(m.MAX_DATA + 1), 0), (0x02, bytes(256), 0),
            (0x02, b"", -1), (0x02, b"", 256), (0x02, b"", True),
            (0x02, "hello", 0), (0x02, 5, 0),
        ]:
            with self.assertRaises(ValueError, msg=repr((cmd, data, addr))):
                m.encode_frame(cmd, data, addr=addr)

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
        for ch in ["é", "€"]:
            with self.assertRaises(ValueError):
                m.char_to_events(ch)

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
                       dict(modifier=-1), dict(keys=(256,)), dict(keys=(-1,)),
                       dict(keys=(True,)), dict(modifier=True)]:
            with self.assertRaises(ValueError, msg=str(kwargs)):
                m.hid_report(**kwargs)


class MouseTest(unittest.TestCase):
    def test_relative_report_exact(self):
        self.assertEqual(m.mouse_rel_report(), bytes([1, 0, 0, 0, 0]))
        self.assertEqual(m.mouse_rel_report(m.MOUSE_LEFT, 10, -5, 1),
                         bytes([1, 1, 10, 0xFB, 1]))
        self.assertEqual(m.mouse_rel_report(0x07, 127, -128, -1),
                         bytes([1, 7, 127, 0x80, 0xFF]))
        self.assertEqual(m.mouse_rel_report(m.MOUSE_RIGHT | m.MOUSE_MIDDLE, -1, 1, 0),
                         bytes([1, 6, 0xFF, 1, 0]))

    def test_relative_frame_exact(self):
        frame = m.mouse_rel_frame(m.MOUSE_LEFT, 10, -5, 1)
        self.assertEqual(m.decode_frame(frame, expected_addr=0),
                         (m.CMD_SEND_MS_REL_DATA, bytes([1, 1, 10, 0xFB, 1])))
        self.assertEqual(len(frame), 11)  # 6 overhead + 5 data
        self.assertEqual(frame[2:5], bytes([0, 5, 5]))

    def test_absolute_report_exact(self):
        self.assertEqual(m.mouse_abs_report(), bytes([2, 0, 0, 0, 0, 0, 0]))
        self.assertEqual(m.mouse_abs_report(m.MOUSE_RIGHT, 0x123, 0x0ABC, -1),
                         bytes([2, 2, 0x23, 0x01, 0xBC, 0x0A, 0xFF]))
        self.assertEqual(m.mouse_abs_report(7, 4095, 4095, 127),
                         bytes([2, 7, 0xFF, 0x0F, 0xFF, 0x0F, 0x7F]))
        frame = m.mouse_abs_frame(m.MOUSE_MIDDLE, 100, 200, 3)
        self.assertEqual(m.decode_frame(frame, expected_addr=0),
                         (m.CMD_SEND_MS_ABS_DATA,
                          bytes([2, 4, 100, 0, 200, 0, 3])))
        self.assertEqual(len(frame), 13)  # 6 overhead + 7 data
        self.assertEqual(frame[2:5], bytes([0, 4, 7]))

    def test_mouse_validation(self):
        for buttons in [-1, 8, True, 1.0]:
            with self.assertRaises(ValueError, msg=repr(buttons)):
                m.mouse_rel_report(buttons=buttons)
            with self.assertRaises(ValueError, msg=repr(buttons)):
                m.mouse_abs_report(buttons=buttons)
        for kwargs in [dict(dx=128), dict(dx=-129), dict(dy=128),
                       dict(dy=-129), dict(wheel=128), dict(wheel=-129),
                       dict(dx=True), dict(dy="1")]:
            with self.assertRaises(ValueError, msg=str(kwargs)):
                m.mouse_rel_report(**kwargs)
        for kwargs in [dict(x=-1), dict(x=4096), dict(y=-1), dict(y=4096),
                       dict(x=True), dict(y="1"), dict(wheel=128)]:
            with self.assertRaises(ValueError, msg=str(kwargs)):
                m.mouse_abs_report(**kwargs)
        with self.assertRaises(ValueError):
            m.mouse_click_frames("bogus")

    def test_click_frames(self):
        for button, code in m.MOUSE_BUTTONS.items():
            frames = m.mouse_click_frames(button)
            self.assertEqual(len(frames), 2)
            self.assertEqual(m.decode_frame(frames[0])[1], bytes([1, code, 0, 0, 0]))
            self.assertEqual(m.decode_frame(frames[1])[1], bytes([1, 0, 0, 0, 0]))


class ReportDecodeTest(unittest.TestCase):
    def test_hid_report_roundtrip(self):
        self.assertEqual(m.decode_hid_report(m.hid_report()), (0, ()))
        self.assertEqual(m.decode_hid_report(m.hid_report(3, (1, 2))), (3, (1, 2)))
        self.assertEqual(m.decode_hid_report(m.hid_report(0, (4, 0, 5))), (0, (4, 0, 5)))
        for code in range(0x20, 0x7F):
            for modifier, key in m.char_to_events(chr(code)):
                self.assertEqual(
                    m.decode_hid_report(m.hid_report(modifier, (key,))),
                    (modifier, (key,)), repr(chr(code)))

    def test_hid_report_decode_rejects(self):
        for bad in [b"", bytes(7), bytes(9),
                    bytes([0, 1, 4, 0, 0, 0, 0, 0])]:  # nonzero reserved byte
            with self.assertRaises(m.FrameError, msg=bad.hex()):
                m.decode_hid_report(bad)

    def test_mouse_report_roundtrip(self):
        for args in [(0, 0, 0, 0), (7, 127, -128, -1), (1, -128, 127, 1)]:
            self.assertEqual(m.decode_mouse_rel_report(m.mouse_rel_report(*args)), args)
        for args in [(0, 0, 0, 0), (7, 4095, 4095, -128), (2, 0x123, 0xABC, 127)]:
            self.assertEqual(m.decode_mouse_abs_report(m.mouse_abs_report(*args)), args)

    def test_mouse_report_decode_rejects(self):
        rel_bads = [b"", bytes(4), bytes(6),
                    bytes([2, 0, 0, 0, 0]),        # abs id in rel report
                    bytes([1, 8, 0, 0, 0])]        # button bit outside 0x07
        for bad in rel_bads:
            with self.assertRaises(m.FrameError, msg=bad.hex()):
                m.decode_mouse_rel_report(bad)
        abs_bads = [b"", bytes(6), bytes(8),
                    bytes([1, 0, 0, 0, 0, 0, 0]),  # rel id in abs report
                    bytes([2, 0x08, 0, 0, 0, 0, 0]),
                    bytes([2, 0, 0x00, 0x10, 0, 0, 0])]  # x = 4096 > 4095
        for bad in abs_bads:
            with self.assertRaises(m.FrameError, msg=bad.hex()):
                m.decode_mouse_abs_report(bad)

    def test_decode_frames_concatenated(self):
        frames = [m.encode_frame(0x02, m.hid_report(0, (4,))),
                  m.mouse_rel_frame(1, 10, -5, 1),
                  m.encode_frame(0x01, b"", addr=0xFF)]
        decoded = m.decode_frames(b"".join(frames))
        self.assertEqual(decoded, [m.decode_packet(f) for f in frames])
        self.assertEqual(m.decode_frames(b""), [])
        for bad in [frames[0] + b"\x57", frames[0][:-1], b"\x00" * 6]:
            with self.assertRaises(m.FrameError, msg=bad.hex()):
                m.decode_frames(bad)


class FrameReportCodecTest(unittest.TestCase):
    def test_keyboard_frame_and_decode(self):
        for modifier, keys in [(0, ()), (2, (4,)), (0x0A, (0x06, 0x52)),
                               (0, (0x04, 0x00, 0x05))]:
            frame = m.keyboard_frame(modifier, keys)
            self.assertEqual(frame, m.encode_frame(
                m.CMD_SEND_KB_GENERAL_DATA, m.hid_report(modifier, keys)))
            self.assertEqual(m.decode_keyboard_frame(frame),
                             (0, modifier, keys))
            self.assertEqual(m.decode_keyboard_frame(frame, expected_addr=0),
                             (0, modifier, keys))
            self.assertEqual(m.decode_report_frame(frame),
                             (0, m.CMD_SEND_KB_GENERAL_DATA, (modifier, keys)))
        for kwargs in [dict(keys=tuple(range(7))), dict(modifier=256),
                       dict(modifier=True), dict(keys=(True,))]:
            with self.assertRaises(ValueError, msg=str(kwargs)):
                m.keyboard_frame(**kwargs)

    def test_mouse_frame_decoders_and_address(self):
        rel = m.mouse_rel_frame(m.MOUSE_LEFT, 10, -5, 1)
        self.assertEqual(m.decode_mouse_rel_frame(rel),
                         (0, m.MOUSE_LEFT, 10, -5, 1))
        self.assertEqual(m.decode_report_frame(rel),
                         (0, m.CMD_SEND_MS_REL_DATA,
                          (m.MOUSE_LEFT, 10, -5, 1)))
        absf = m.mouse_abs_frame(m.MOUSE_MIDDLE, 0x123, 0xABC, -1)
        self.assertEqual(m.decode_mouse_abs_frame(absf),
                         (0, m.MOUSE_MIDDLE, 0x123, 0xABC, -1))
        self.assertEqual(m.decode_report_frame(absf),
                         (0, m.CMD_SEND_MS_ABS_DATA,
                          (m.MOUSE_MIDDLE, 0x123, 0xABC, -1)))
        addr_rel = m.encode_frame(m.CMD_SEND_MS_REL_DATA,
                                  m.mouse_rel_report(1, 1, 2, 3), addr=0x05)
        self.assertEqual(m.decode_mouse_rel_frame(addr_rel, expected_addr=0x05),
                         (0x05, 1, 1, 2, 3))
        self.assertEqual(m.decode_report_frame(addr_rel, expected_addr=0x05),
                         (0x05, m.CMD_SEND_MS_REL_DATA, (1, 1, 2, 3)))
        for fn in (m.decode_keyboard_frame, m.decode_mouse_rel_frame,
                   m.decode_mouse_abs_frame, m.decode_report_frame):
            with self.assertRaises(m.FrameError, msg=fn.__name__):
                fn(addr_rel, expected_addr=0x00)

    def test_frame_decoders_reject_wrong_command_and_payload(self):
        kb = m.keyboard_frame(0, (4,))
        rel = m.mouse_rel_frame(1, 0, 0, 0)
        absf = m.mouse_abs_frame(1, 0, 0, 0)
        for fn, frame in [(m.decode_keyboard_frame, rel),
                          (m.decode_mouse_rel_frame, kb),
                          (m.decode_mouse_abs_frame, kb),
                          (m.decode_mouse_rel_frame, absf)]:
            with self.assertRaises(m.FrameError, msg=fn.__name__):
                fn(frame)
        for cmd in (m.CMD_GET_INFO, m.CMD_SEND_KB_MEDIA_DATA,
                    m.CMD_SEND_CUSTOM_HID_DATA, 0x7F):
            raw = m.encode_frame(cmd, b"")
            with self.assertRaises(m.FrameError, msg=hex(cmd)):
                m.decode_report_frame(raw)
            with self.assertRaises(m.FrameError, msg=hex(cmd)):
                m.decode_keyboard_frame(raw)
        for cmd, payload in [
            (m.CMD_SEND_KB_GENERAL_DATA, b"\x00" * 7),
            (m.CMD_SEND_MS_REL_DATA, bytes([1, 0, 0, 0])),
            (m.CMD_SEND_MS_ABS_DATA, bytes([2, 0, 0, 0, 0, 0])),
        ]:
            raw = m.encode_frame(cmd, payload)
            decoder = {m.CMD_SEND_KB_GENERAL_DATA: m.decode_keyboard_frame,
                       m.CMD_SEND_MS_REL_DATA: m.decode_mouse_rel_frame,
                       m.CMD_SEND_MS_ABS_DATA: m.decode_mouse_abs_frame}[cmd]
            for fn in (m.decode_report_frame, decoder):
                with self.assertRaises(m.FrameError, msg=(fn.__name__, hex(cmd))):
                    fn(raw)
        for cmd, payload in [
            (m.CMD_SEND_MS_REL_DATA, bytes([2, 0, 0, 0, 0])),
            (m.CMD_SEND_MS_ABS_DATA, bytes([1, 0, 0, 0, 0, 0, 0])),
            (m.CMD_SEND_MS_ABS_DATA, bytes([2, 0, 0, 0x10, 0, 0, 0])),
        ]:
            raw = m.encode_frame(cmd, payload)
            with self.assertRaises(m.FrameError, msg=payload.hex()):
                m.decode_report_frame(raw)


class InputValidationTest(unittest.TestCase):
    def test_char_to_events_rejects_non_single(self):
        for bad in ["", "ab", 65, None, b"a"]:
            with self.assertRaises(ValueError, msg=repr(bad)):
                m.char_to_events(bad)

    def test_parse_pair_strict_integers(self):
        self.assertEqual(m._parse_pair("10,-5", "--mouse-move"), (10, -5))
        self.assertEqual(m._parse_pair(" 10 , +5 ", "--mouse-move"), (10, 5))
        for bad in ["1_0,2", "1.0,2", ",2", "1,", "1,2,3", "²,2"]:
            with self.assertRaises(ValueError, msg=bad):
                m._parse_pair(bad, "--mouse-move")


class EventsTest(unittest.TestCase):
    def test_press_release_pairing(self):
        frames = m.events_to_frames(m.text_to_events("Ab"))
        self.assertEqual(len(frames), 4)
        for rel in frames[1::2]:
            self.assertEqual(m.decode_frame(rel)[1], bytes(8))
        self.assertEqual(m.decode_frame(frames[0])[0], m.CMD_SEND_KB_GENERAL_DATA)

    def test_reset_combo_refused_and_override(self):
        combo = m.parse_key_name("ctrl-openapple-reset")
        with self.assertRaises(m.Refused):
            m.events_to_frames(combo)
        self.assertEqual(
            len(m.events_to_frames(combo, allow_reset_combo=True)), 2)
        with self.assertRaises(m.Refused):
            m.events_to_frames(m.parse_key_name("openapple-ctrl-reset"))


class MockTransportTest(unittest.TestCase):
    def test_send_events_auto_ack(self):
        mock = m.MockSerialTransport()
        sent = m.send_events(mock, m.text_to_events("Hi"))
        self.assertEqual(mock.written, sent)
        self.assertEqual(len(sent), 4)
        self.assertEqual(len(mock.replies), 0)
        self.assertEqual(m.decode_frame(sent[0])[0], m.CMD_SEND_KB_GENERAL_DATA)

    def test_send_mouse_frames_auto_ack(self):
        mock = m.MockSerialTransport()
        frames = [m.mouse_rel_frame(1, 10, -5, 1),
                  m.mouse_abs_frame(0, 100, 200, 0)]
        self.assertEqual(m.send_frames(mock, frames), frames)
        self.assertEqual(mock.written, frames)
        self.assertEqual(m.decode_frame(mock.written[0])[0], m.CMD_SEND_MS_REL_DATA)
        self.assertEqual(m.decode_frame(mock.written[1])[0], m.CMD_SEND_MS_ABS_DATA)

    def test_queued_reply_and_validation_failures(self):
        cmd = m.CMD_SEND_KB_GENERAL_DATA
        good = m.encode_frame(cmd | m.REPLY_OK_MASK, b"\x00")
        self.assertEqual(m.MockSerialTransport([good]).read_frame(cmd), b"\x00")
        for raw in [
            m.encode_frame(cmd | m.REPLY_ERR_MASK, b"\x00"),
            m.encode_frame(cmd | m.REPLY_OK_MASK, b"\x01"),
            m.encode_frame(cmd | m.REPLY_OK_MASK, b""),
            m.encode_frame(cmd | m.REPLY_OK_MASK, b"\x00\x00"),
            m.encode_frame(0x03 | m.REPLY_OK_MASK, b"\x00"),
            b"\xde\xad\xbe\xef",
        ]:
            mock = m.MockSerialTransport([raw], auto_ack=False)
            with self.assertRaises(m.DeviceError, msg=raw.hex()):
                mock.read_frame(cmd)
        with self.assertRaises(m.DeviceError):
            m.MockSerialTransport(auto_ack=False).read_frame(cmd)

    def test_mock_write_and_close_failures(self):
        for kwargs in [dict(fail_write=True), dict(fail_after=0)]:
            mock = m.MockSerialTransport(**kwargs)
            with self.assertRaises(m.DeviceError, msg=str(kwargs)):
                mock.write(m.events_to_frames(m.text_to_events("A"))[0])
        mock = m.MockSerialTransport(fail_after=1)
        frames = m.events_to_frames(m.text_to_events("A"))
        mock.write(frames[0])
        with self.assertRaises(m.DeviceError):
            mock.write(frames[1])
        mock = m.MockSerialTransport()
        with self.assertRaises(m.DeviceError):
            mock.write(b"bad")
        mock.close()
        with self.assertRaises(m.DeviceError):
            mock.write(m.events_to_frames(m.text_to_events("A"))[0])
        with self.assertRaises(m.DeviceError):
            mock.read_frame(m.CMD_SEND_KB_GENERAL_DATA)
        with self.assertRaises(ValueError):
            m.MockSerialTransport(fail_after=-1)

    def test_send_frames_delay_and_invalid(self):
        mock = m.MockSerialTransport()
        frame = m.mouse_rel_frame(0, 1, 0, 0)
        with self.assertRaises(ValueError):
            m.send_frames(mock, [frame], delay_ms=-1)
        with self.assertRaises(ValueError):
            m.send_frames(mock, [b"bad"], delay_ms=0)
        self.assertEqual(m.send_frames(mock, [frame]), [frame])

    def test_error_reply_requires_exact_status_byte(self):
        cmd = m.CMD_SEND_KB_GENERAL_DATA
        err = m.encode_frame(cmd | m.REPLY_ERR_MASK, b"\x01")
        with self.assertRaisesRegex(m.DeviceError, "status 0x01"):
            m.validate_reply(err, cmd)
        for data in (b"", b"\x00\x01"):
            with self.assertRaisesRegex(m.DeviceError, "data bytes"):
                m.validate_reply(
                    m.encode_frame(cmd | m.REPLY_ERR_MASK, data), cmd)
        for data in (b"", b"\x00\x00"):
            with self.assertRaisesRegex(m.DeviceError, "reply data length"):
                m.validate_reply(
                    m.encode_frame(cmd | m.REPLY_OK_MASK, data), cmd)

    def test_send_frames_empty_and_mixed_invalid(self):
        mock = m.MockSerialTransport()
        self.assertEqual(m.send_frames(mock, []), [])
        self.assertEqual(m.send_events(mock, []), [])
        self.assertEqual(mock.written, [])
        good = m.mouse_rel_frame(0, 1, 0, 0)
        with self.assertRaises(ValueError):
            m.send_frames(mock, [good, b"bad"])
        self.assertEqual(mock.written, [])

    def test_old_style_fake(self):
        fake = FakeSerialTransport(ok_replies(4))
        sent = m.send_events(fake, m.text_to_events("Hi"))
        self.assertEqual(fake.written, sent)
        fake = FakeSerialTransport([b"\xde\xad\xbe\xef"])
        with self.assertRaises(m.DeviceError):
            m.send_events(fake, m.text_to_events("ABC"))
        self.assertEqual(len(fake.written), 1)


class MissingDeviceTest(unittest.TestCase):
    def test_open_missing_path_is_device_error(self):
        with self.assertRaises(m.DeviceError):
            m.SerialTransport("/nonexistent-dir-a2hid/a2hid-nope")
        with self.assertRaises(ValueError):
            m.SerialTransport("/nonexistent-dir-a2hid/a2hid-nope", timeout=0)

    def test_cli_missing_device_exits_3(self):
        r = run_cli("--device", "/nonexistent-dir-a2hid/a2hid-nope", "A")
        self.assertEqual(r.returncode, 3, r.stderr)
        self.assertIn("a2hid:", r.stderr)


class PtyLoopbackTest(unittest.TestCase):
    def _run_pty(self, frames):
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
                while len(buf) >= 6:
                    if buf[:2] != m.HDR:
                        buf = buf[1:]
                        continue
                    ln = buf[4]
                    if len(buf) < ln + 6:
                        break
                    frame, buf = buf[:ln + 6], buf[ln + 6:]
                    received.append(frame)
                    try:
                        cmd, _ = m.decode_frame(frame)
                        os.write(master, m.encode_frame(
                            (cmd | m.REPLY_OK_MASK) & 0xFF, b"\x00"))
                    except m.FrameError as exc:
                        errors.append(str(exc))
                        os.write(master, b"\xde\xad\xbe\xef")

        thread = threading.Thread(target=responder, daemon=True)
        thread.start()
        try:
            transport = m.SerialTransport(os.ttyname(slave), timeout=2.0)
            try:
                m.send_frames(transport, frames, delay_ms=1)
            finally:
                transport.close()
            time.sleep(0.2)
        finally:
            stop.set()
            thread.join(timeout=2)
            os.close(master)
            os.close(slave)
        return received, errors

    def test_pty_keyboard_loopback(self):
        frames = m.events_to_frames(m.text_to_events("OK"))
        received, errors = self._run_pty(frames)
        self.assertEqual(errors, [])
        self.assertEqual(received, frames)
        for rel in received[1::2]:
            self.assertEqual(m.decode_frame(rel)[1], bytes(8))

    def test_pty_mouse_loopback(self):
        frames = [m.mouse_rel_frame(m.MOUSE_LEFT, 10, -5, 1),
                  m.mouse_abs_frame(0, 100, 200, 0)]
        received, errors = self._run_pty(frames)
        self.assertEqual(errors, [])
        self.assertEqual(received, frames)

    def test_pty_no_reply_timeout(self):
        master, slave = pty.openpty()
        try:
            transport = m.SerialTransport(os.ttyname(slave), timeout=0.05)
            try:
                with self.assertRaises(m.DeviceError):
                    transport.read_frame(m.CMD_SEND_KB_GENERAL_DATA)
            finally:
                transport.close()
        finally:
            os.close(master)
            os.close(slave)

    def test_pty_bad_replies_fail_closed(self):
        cmd = m.CMD_SEND_KB_GENERAL_DATA
        good = m.encode_frame(cmd | m.REPLY_OK_MASK, b"\x00")
        bad_replies = [
            m.encode_frame(cmd | m.REPLY_ERR_MASK, b"\x00"),
            m.encode_frame(cmd | m.REPLY_ERR_MASK, b"\x01"),
            m.encode_frame(cmd | m.REPLY_ERR_MASK, b""),
            m.encode_frame(cmd | m.REPLY_ERR_MASK, b"\x00\x01"),
            m.encode_frame(cmd | m.REPLY_OK_MASK, b"\x02"),
            m.encode_frame(cmd | m.REPLY_OK_MASK, b""),
            m.encode_frame(cmd | m.REPLY_OK_MASK, b"\x00\x00"),
            m.encode_frame(0x03 | m.REPLY_OK_MASK, b"\x00"),
            good[:-1] + b"\x00",
            m.encode_frame(cmd | m.REPLY_OK_MASK, b"\x00", addr=0x01),
        ]
        for raw in bad_replies:
            master, slave = pty.openpty()
            try:
                os.write(master, raw)
                transport = m.SerialTransport(os.ttyname(slave), timeout=0.2)
                try:
                    with self.assertRaises(m.DeviceError, msg=raw.hex()):
                        transport.read_frame(cmd)
                finally:
                    transport.close()
            finally:
                os.close(master)
                os.close(slave)


    def test_pty_oversize_length_rejected(self):
        cmd = m.CMD_SEND_KB_GENERAL_DATA
        master, slave = pty.openpty()
        try:
            transport = m.SerialTransport(os.ttyname(slave), timeout=0.2)
            try:
                os.write(master, bytes([0x57, 0xAB, 0x00, 0x82, 0x41]))
                with self.assertRaisesRegex(m.DeviceError, "exceeds 64"):
                    transport.read_frame(cmd)
            finally:
                transport.close()
        finally:
            os.close(master)
            os.close(slave)

    def test_cli_unanswered_pty_times_out_exit_3(self):
        master, slave = pty.openpty()
        try:
            start = time.monotonic()
            r = run_cli("--pty", os.ttyname(slave),
                        "--timeout-ms", "50", "A")
            elapsed = time.monotonic() - start
        finally:
            os.close(master)
            os.close(slave)
        self.assertEqual(r.returncode, 3, r.stderr)
        self.assertIn("a2hid:", r.stderr)
        self.assertIn("no reply", r.stderr)
        self.assertLess(elapsed, 1.5)

    def test_pty_partial_reply_times_out_incomplete(self):
        # A truncated reply (header only, no complete frame) must fail
        # closed at the deadline, not hang or be accepted (A2-2228).
        cmd = m.CMD_SEND_KB_GENERAL_DATA
        good = m.encode_frame(cmd | m.REPLY_OK_MASK, b"\x00")
        master, slave = pty.openpty()
        try:
            transport = m.SerialTransport(os.ttyname(slave), timeout=0.2)
            try:
                os.write(master, good[:3])
                with self.assertRaisesRegex(m.DeviceError, "incomplete frame"):
                    transport.read_frame(cmd)
            finally:
                transport.close()
        finally:
            os.close(master)
            os.close(slave)

    def test_pty_split_reply_reassembled_after_garbage(self):
        # Reply bytes arriving in fragments behind leading garbage must be
        # resynced to the header and reassembled before validation (A2-2228).
        cmd = m.CMD_SEND_KB_GENERAL_DATA
        good = m.encode_frame(cmd | m.REPLY_OK_MASK, b"\x00")
        master, slave = pty.openpty()
        try:
            transport = m.SerialTransport(os.ttyname(slave), timeout=2.0)
            try:
                def feed():
                    os.write(master, b"\x00\xffjunk")
                    time.sleep(0.05)
                    os.write(master, good[:3])
                    time.sleep(0.05)
                    os.write(master, good[3:])

                feeder = threading.Thread(target=feed, daemon=True)
                feeder.start()
                self.assertEqual(transport.read_frame(cmd), b"\x00")
                feeder.join(timeout=2)
            finally:
                transport.close()
        finally:
            os.close(master)
            os.close(slave)


class HardeningTest(unittest.TestCase):
    """A2-2292: decoder type guards, reply/timeout validation, opt-in retry."""

    def test_decoders_reject_non_bytes_types(self):
        decoders = [m.decode_packet, m.decode_hid_report,
                    m.decode_mouse_rel_report, m.decode_mouse_abs_report,
                    m.decode_frames, m.decode_keyboard_frame,
                    m.decode_report_frame]
        for fn in decoders:
            for bad in ("abc", None, 123, 1.5):
                with self.assertRaises(m.FrameError, msg=(fn.__name__, repr(bad))):
                    fn(bad)
        # An int must not be read as that many zero bytes.
        with self.assertRaises(m.FrameError):
            m.decode_frames(6)

    def test_validate_reply_bad_command_is_device_error(self):
        good = m.encode_frame(0x82, b"\x00")
        for bad_cmd in (300, -1, True, "2", None):
            with self.assertRaises(m.DeviceError, msg=repr(bad_cmd)):
                m.validate_reply(good, bad_cmd)
        self.assertEqual(m.validate_reply(good, 0x02), b"\x00")

    def test_serial_timeout_validation(self):
        for bad in (0, -1, True, "1", None, math.inf, math.nan):
            with self.assertRaises(ValueError, msg=repr(bad)):
                m.SerialTransport("/nonexistent-dir-a2hid/nope", timeout=bad)

    def test_send_frames_no_retry_by_default(self):
        # Fail-closed default: first DeviceError aborts, nothing re-sent.
        class Flaky:
            def __init__(self, fails):
                self.written, self.fails = [], fails

            def write(self, data):
                self.written.append(bytes(data))

            def read_frame(self, cmd):
                if self.fails > 0:
                    self.fails -= 1
                    raise m.DeviceError("lost reply")
                return m.validate_reply(
                    m.encode_frame((cmd | m.REPLY_OK_MASK) & 0xFF, b"\x00"), cmd)

            def close(self):
                pass

        frame = m.mouse_rel_frame(0, 1, 0, 0)
        flaky = Flaky(1)
        with self.assertRaises(m.DeviceError):
            m.send_frames(flaky, [frame])
        self.assertEqual(flaky.written, [frame])
        # Opt-in retries re-send the same frame, then succeed.
        flaky = Flaky(2)
        self.assertEqual(m.send_frames(flaky, [frame], retries=2), [frame])
        self.assertEqual(flaky.written, [frame, frame, frame])
        # Exhausted retries propagate DeviceError.
        flaky = Flaky(5)
        with self.assertRaises(m.DeviceError):
            m.send_frames(flaky, [frame], retries=1)
        self.assertEqual(flaky.written, [frame, frame])
        for bad in (-1, True, 1.5, "1"):
            with self.assertRaises(ValueError, msg=repr(bad)):
                m.send_frames(Flaky(0), [frame], retries=bad)


class CliJsonTest(unittest.TestCase):
    """A2-2292: --json diagnostics, transport exclusivity, strict ints."""

    def test_json_dry_run_matches_text_output(self):
        plain = run_cli("--dry-run", "Hi")
        self.assertEqual(plain.returncode, 0, plain.stderr)
        r = run_cli("--json", "--dry-run", "--timeout-ms", "250", "Hi")
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(r.stderr, "")
        doc = json.loads(r.stdout)
        self.assertTrue(doc["ok"])
        self.assertTrue(doc["dry_run"])
        self.assertEqual(doc["count"], 4)
        self.assertEqual(doc["timeout_ms"], 250)
        self.assertEqual(doc["frames_hex"], plain.stdout.strip().splitlines())

    def test_json_errors_keep_exit_codes(self):
        cases = [
            (["--json", "--dry-run", "--key", "bogus"], 2),
            (["--json", "--dry-run", "--key", "ctrl-openapple-reset"], 1),
            (["--json", "--device", "/nonexistent-dir-a2hid/nope", "A"], 3),
            (["--json", "Hi"], 2),                    # no transport (ap.error path)
            (["--json", "--dry-run"], 2),            # nothing to send
            (["--json", "--timeout-ms", "abc", "--dry-run", "A"], 2),
            (["--json", "--dry-run", "--device", "/x", "A"], 2),  # exclusive
            (["--json", "--pty", "/x", "--device", "/y", "A"], 2),
        ]
        for args, code in cases:
            r = run_cli(*args)
            self.assertEqual(r.returncode, code, (args, r.stdout, r.stderr))
            self.assertEqual(r.stdout, "", args)
            doc = json.loads(r.stderr)
            self.assertFalse(doc["ok"], args)
            self.assertEqual(doc["exit_code"], code, args)
            self.assertTrue(doc["error"], args)

    def test_transports_mutually_exclusive_without_json(self):
        for args in (["--dry-run", "--device", "/x", "A"],
                     ["--dry-run", "--pty", "/x", "A"],
                     ["--device", "/x", "--pty", "/y", "A"]):
            r = run_cli(*args)
            self.assertEqual(r.returncode, 2, (args, r.stderr))
            self.assertIn("mutually exclusive", r.stderr)

    def test_strict_int_cli_options(self):
        for args in (["--dry-run", "--mouse-wheel", "1_0", "A"],
                     ["--dry-run", "--timeout-ms", "1_0", "A"],
                     ["--dry-run", "--delay-ms", "1.5", "A"]):
            r = run_cli(*args)
            self.assertEqual(r.returncode, 2, (args, r.stderr))

    def test_escape_text_and_invalid_escape(self):
        r = run_cli("--dry-run", r"\x41\n")
        self.assertEqual(r.returncode, 0, r.stderr)
        frames = [bytes.fromhex(x) for x in r.stdout.strip().splitlines()]
        events = [m.decode_keyboard_frame(f) for f in frames[::2]]
        self.assertEqual(events, [(0, 2, (0x04,)), (0, 0, (0x28,))])  # "A" is shifted
        r = run_cli("--json", "--dry-run", r"\xZZ")
        self.assertEqual(r.returncode, 2, (r.stdout, r.stderr))
        self.assertFalse(json.loads(r.stderr)["ok"])

    def test_json_pty_success(self):
        master, slave = pty.openpty()
        stop = threading.Event()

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
                while len(buf) >= 6 and buf[:2] == m.HDR:
                    ln = buf[4]
                    if len(buf) < ln + 6:
                        break
                    frame, buf = buf[:ln + 6], buf[ln + 6:]
                    cmd, _ = m.decode_frame(frame)
                    os.write(master, m.encode_frame(
                        (cmd | m.REPLY_OK_MASK) & 0xFF, b"\x00"))

        thread = threading.Thread(target=responder, daemon=True)
        thread.start()
        try:
            r = run_cli("--json", "--pty", os.ttyname(slave),
                        "--timeout-ms", "2000", "A")
        finally:
            stop.set()
            thread.join(timeout=2)
            os.close(master)
            os.close(slave)
        self.assertEqual(r.returncode, 0, r.stderr)
        doc = json.loads(r.stdout)
        self.assertTrue(doc["ok"])
        self.assertFalse(doc["dry_run"])
        self.assertEqual(doc["count"], 2)


class CliTest(unittest.TestCase):
    def test_dry_run(self):
        r = run_cli("--dry-run", "Hi")
        self.assertEqual(r.returncode, 0, r.stderr)
        lines = r.stdout.strip().splitlines()
        self.assertEqual(len(lines), 4)
        self.assertTrue(all(len(x) == 28 for x in lines))
        for line in lines:
            self.assertEqual(m.decode_frame(bytes.fromhex(line))[0],
                             m.CMD_SEND_KB_GENERAL_DATA)

    def test_dry_run_deterministic(self):
        args = ["--dry-run", "Deterministic-123!", "--key", "ctrl-c", "--key", "up"]
        self.assertEqual(run_cli(*args).stdout, run_cli(*args).stdout)

    def test_mouse_cli_dry_run(self):
        r = run_cli("--dry-run", "--mouse-move=10,-5", "--mouse-click", "left",
                    "--mouse-wheel", "1", "--mouse-abs", "100,200")
        self.assertEqual(r.returncode, 0, r.stderr)
        lines = r.stdout.strip().splitlines()
        self.assertEqual(len(lines), 5)
        decoded = [m.decode_frame(bytes.fromhex(x)) for x in lines]
        self.assertEqual(decoded[0], (m.CMD_SEND_MS_REL_DATA,
                                      bytes([1, 0, 10, 0xFB, 0])))
        self.assertEqual(decoded[1], (m.CMD_SEND_MS_ABS_DATA,
                                      bytes([2, 0, 100, 0, 200, 0, 0])))
        self.assertEqual(decoded[2], (m.CMD_SEND_MS_REL_DATA,
                                      bytes([1, 1, 0, 0, 0])))
        self.assertEqual(decoded[3], (m.CMD_SEND_MS_REL_DATA,
                                      bytes([1, 0, 0, 0, 0])))
        self.assertEqual(decoded[4], (m.CMD_SEND_MS_REL_DATA,
                                      bytes([1, 0, 0, 0, 1])))

    def test_mouse_cli_errors_exit_2(self):
        bad_args = [
            ["--dry-run", "--mouse-move=1"],
            ["--dry-run", "--mouse-move=bad,1"],
            ["--dry-run", "--mouse-move=-129,0"],
            ["--dry-run", "--mouse-wheel", "128"],
            ["--dry-run", "--mouse-abs", "4096,0"],
            ["--dry-run", "--mouse-wheel", "-129"],
        ]
        for args in bad_args:
            r = run_cli(*args)
            self.assertEqual(r.returncode, 2, (args, r.stderr))
            self.assertIn("a2hid:", r.stderr)

    def test_reset_refused_exit_1_and_override(self):
        r = run_cli("--dry-run", "--key", "ctrl-openapple-reset")
        self.assertEqual(r.returncode, 1, r.stderr)
        r = run_cli("--dry-run", "--allow-reset-combo",
                    "--key", "ctrl-openapple-reset")
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(len(r.stdout.strip().splitlines()), 2)

    def test_bad_key_exit_2(self):
        r = run_cli("--dry-run", "--key", "bogus")
        self.assertEqual(r.returncode, 2, r.stderr)

    def test_no_transport_exit_2(self):
        self.assertEqual(run_cli("Hi").returncode, 2)
        self.assertEqual(run_cli("--dry-run").returncode, 2)
        self.assertEqual(run_cli("--dry-run", "--delay-ms", "-1", "A").returncode, 2)

    def test_timeout_ms_option_validation(self):
        for bad in ("0", "-1"):
            r = run_cli("--dry-run", "--timeout-ms", bad, "A")
            self.assertEqual(r.returncode, 2, (bad, r.stderr))
            self.assertIn("--timeout-ms", r.stderr)
        self.assertEqual(
            run_cli("--dry-run", "--timeout-ms", "abc", "A").returncode, 2)


if __name__ == "__main__":
    unittest.main(verbosity=2)
