#!/usr/bin/env python3
"""Golden-vector protocol tests for tools/a2hid.py (A2-2188, A2-2258).

Pure-host only: no serial/USB device, no PTY, no MAME. Every expected
frame below is a hardcoded hex literal whose checksum was computed
independently (``sum(preceding bytes) & 0xFF``), not via ``a2hid`` --
so a codec regression cannot pass by agreeing with itself. The fake
serial port is ``MockSerialTransport`` from ``a2hid.py``.

Run directly (``python3 -I -B tools/test-a2hid-protocol.py``), via
``scripts/test-a2hid.sh`` or via ``scripts/test-host-scripts.sh``.
"""
import os
import subprocess
import sys
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import a2hid as m  # noqa: E402

TOOLS = os.path.dirname(os.path.abspath(__file__))
A2HID = os.path.join(TOOLS, "a2hid.py")

# --- Known-good frames (hardcoded hex, checksums verified by hand) ---
# Keyboard press/release: 57 AB 00 02 08 <8-byte report> SUM
A_PRESS = "57ab000208020004000000000012"      # Shift + 'a' (0x04)
A_RELEASE = "57ab00020800000000000000000c"    # all-zero release report
A_LOWER_PRESS = "57ab000208000004000000000010"  # 'a' unshifted
CTRL_C_PRESS = "57ab000208010006000000000013"  # Ctrl + 'c' (0x06)
BANG_PRESS = "57ab00020802001e00000000002c"    # Shift + '1' (0x1E) = '!'
# Mouse: 57 AB 00 CMD LEN <report> SUM
MOUSE_REL_LEFT = "57ab00050501010afb0114"      # left, dx=10, dy=-5, wheel=1
MOUSE_REL_RELEASE = "57ab00050501000000000d"   # buttons=0, all zero
MOUSE_ABS_100_200 = "57ab00040702006400c800003b"  # x=100, y=200
MOUSE_WHEEL_1 = "57ab00050501000000010e"       # wheel=1 only
# Replies: 57 AB 00 <CMD|0x80> 01 00 SUM / error <CMD|0xC0> 01 <status> SUM
KB_OK_REPLY = "57ab0082010085"
KB_ERR_REPLY = "57ab00c20101c6"                # status 0x01
KB_OK_REPLY_ADDR1 = "57ab0182010086"           # valid frame, wrong address
GET_INFO_FRAME = "57ab00010003"                # CMD_GET_INFO, empty data

# --- Known-bad frames (single-fault mutations of known-good frames) ---
BAD_CHECKSUM = "57ab000208020004000000000013"  # A_PRESS with SUM 0x12 -> 0x13
BAD_HEADER = "56ab000208020004000000000012"    # first byte 0x57 -> 0x56
TRUNCATED = "57ab0002080200040000000000"       # A_PRESS minus SUM byte
BAD_LENGTH = "57ab000209020004000000000012"    # LEN 0x08 -> 0x09
OVER_LENGTH = "57ab000241020004000000000012"   # LEN 0x41 = 65 > MAX_DATA
TRAILING_BYTE = A_PRESS + "00"                 # extra byte after frame
EMPTY = ""
HEADER_ONLY = "57ab"
BAD_MOUSE_CHECKSUM = "57ab00050501010afb0115"  # MOUSE_REL_LEFT SUM +1
# A2-2258: well-framed replies with a valid checksum but wrong status length.
BAD_ERR_MISSING_STATUS = "57ab00c200c4"       # error reply, no status byte
BAD_ERR_EXTRA_STATUS = "57ab00c2020001c7"     # error reply, two status bytes
BAD_OK_MISSING_STATUS = "57ab00820084"      # success reply, no status byte
BAD_OK_EXTRA_STATUS = "57ab008202000086"    # success reply, two status bytes
# A2-2258: well-framed report commands with valid checksums but bad payloads.
BAD_KB_SHORT = "57ab000207000000000000000b"  # keyboard payload 7 bytes, not 8
BAD_REL_REPORT_ID = "57ab00050502000000000e" # relative report id 2, not 1
BAD_ABS_X_4096 = "57ab000407020000100000001f" # absolute x=4096 > 4095


def hx(text):
    return bytes.fromhex(text)


class GoldenFrameTest(unittest.TestCase):
    def test_keyboard_press_release_golden(self):
        frames = m.events_to_frames(m.text_to_events("A"))
        self.assertEqual([f.hex() for f in frames], [A_PRESS, A_RELEASE])
        self.assertEqual(m.events_to_frames(m.text_to_events("a"))[0].hex(),
                         A_LOWER_PRESS)
        self.assertEqual(m.events_to_frames(m.parse_key_name("ctrl-c"))[0].hex(),
                         CTRL_C_PRESS)
        self.assertEqual(m.events_to_frames(m.text_to_events("!"))[0].hex(),
                         BANG_PRESS)

    def test_mouse_golden(self):
        self.assertEqual(m.mouse_rel_frame(m.MOUSE_LEFT, 10, -5, 1).hex(),
                         MOUSE_REL_LEFT)
        self.assertEqual(m.mouse_rel_frame(0, 0, 0, 0).hex(), MOUSE_REL_RELEASE)
        self.assertEqual(m.mouse_abs_frame(0, 100, 200, 0).hex(), MOUSE_ABS_100_200)
        self.assertEqual(m.mouse_rel_frame(0, 0, 0, 1).hex(), MOUSE_WHEEL_1)
        self.assertEqual(m.mouse_click_frames("left")[0].hex(),
                         "57ab00050501010000000e")
        self.assertEqual(m.mouse_click_frames("left")[1].hex(), MOUSE_REL_RELEASE)

    def test_reply_and_get_info_golden(self):
        self.assertEqual(m.encode_frame(0x82, b"\x00").hex(), KB_OK_REPLY)
        self.assertEqual(m.encode_frame(0xC2, b"\x01").hex(), KB_ERR_REPLY)
        self.assertEqual(m.encode_frame(m.CMD_GET_INFO, b"").hex(), GET_INFO_FRAME)

    def test_golden_checksums_independent(self):
        # Recompute each golden checksum from its own preceding bytes
        # with plain sum(), independent of a2hid.checksum/encode_frame.
        for text in [A_PRESS, A_RELEASE, A_LOWER_PRESS, CTRL_C_PRESS, BANG_PRESS,
                     MOUSE_REL_LEFT, MOUSE_REL_RELEASE, MOUSE_ABS_100_200,
                     MOUSE_WHEEL_1, KB_OK_REPLY, KB_ERR_REPLY, GET_INFO_FRAME]:
            raw = hx(text)
            self.assertEqual(raw[-1], sum(raw[:-1]) & 0xFF, text)
            self.assertEqual(raw[:2], b"\x57\xab", text)
            self.assertEqual(raw[4], len(raw) - 6, text)

    def test_decode_golden_literals(self):
        # Decode from literals only -- never via the encoder.
        self.assertEqual(m.decode_packet(hx(A_PRESS)),
                         (0, 0x02, bytes([2, 0, 4, 0, 0, 0, 0, 0])))
        self.assertEqual(m.decode_packet(hx(MOUSE_REL_LEFT)),
                         (0, 0x05, bytes([1, 1, 10, 0xFB, 1])))
        self.assertEqual(m.decode_packet(hx(MOUSE_ABS_100_200)),
                         (0, 0x04, bytes([2, 0, 100, 0, 200, 0, 0])))
        self.assertEqual(m.decode_packet(hx(KB_OK_REPLY)), (0, 0x82, b"\x00"))
        self.assertEqual(m.decode_packet(hx(GET_INFO_FRAME)), (0, 0x01, b""))
        self.assertEqual(m.decode_hid_report(hx(A_PRESS)[5:-1]), (2, (4,)))
        self.assertEqual(m.decode_mouse_rel_report(hx(MOUSE_REL_LEFT)[5:-1]),
                         (1, 10, -5, 1))
        self.assertEqual(m.decode_mouse_abs_report(hx(MOUSE_ABS_100_200)[5:-1]),
                         (0, 100, 200, 0))

    def test_decode_frames_golden_stream(self):
        stream = hx(A_PRESS + A_RELEASE + MOUSE_REL_LEFT + MOUSE_ABS_100_200)
        self.assertEqual(m.decode_frames(stream), [
            (0, 0x02, bytes([2, 0, 4, 0, 0, 0, 0, 0])),
            (0, 0x02, bytes(8)),
            (0, 0x05, bytes([1, 1, 10, 0xFB, 1])),
            (0, 0x04, bytes([2, 0, 100, 0, 200, 0, 0])),
        ])


class KnownBadFrameTest(unittest.TestCase):
    def test_decode_rejects_each_known_bad(self):
        for text in [BAD_CHECKSUM, BAD_HEADER, TRUNCATED, BAD_LENGTH,
                     OVER_LENGTH, TRAILING_BYTE, EMPTY, HEADER_ONLY,
                     BAD_MOUSE_CHECKSUM]:
            with self.assertRaises(m.FrameError, msg=text):
                m.decode_frame(hx(text))

    def test_decode_frames_rejects_bad_second_frame(self):
        # A good first frame must not mask a bad second frame.
        for bad in [BAD_CHECKSUM, BAD_HEADER, BAD_MOUSE_CHECKSUM]:
            with self.assertRaises(m.FrameError, msg=bad):
                m.decode_frames(hx(A_PRESS + bad))
        with self.assertRaises(m.FrameError):
            m.decode_frames(hx(A_PRESS) + b"\x57")  # trailing partial frame

    def test_validate_reply_rejects_known_bad(self):
        cmd = m.CMD_SEND_KB_GENERAL_DATA
        for text in [BAD_CHECKSUM, BAD_HEADER, TRUNCATED, BAD_LENGTH,
                     OVER_LENGTH, TRAILING_BYTE, EMPTY, HEADER_ONLY,
                     KB_ERR_REPLY, KB_OK_REPLY_ADDR1]:
            with self.assertRaises(m.DeviceError, msg=text):
                m.validate_reply(hx(text), cmd)
        # The one known-good reply validates.
        self.assertEqual(m.validate_reply(hx(KB_OK_REPLY), cmd), b"\x00")

    def test_mock_write_rejects_known_bad(self):
        mock = m.MockSerialTransport()
        for text in [BAD_CHECKSUM, BAD_HEADER, TRUNCATED, BAD_LENGTH,
                     OVER_LENGTH, TRAILING_BYTE, EMPTY, HEADER_ONLY]:
            with self.assertRaises(m.DeviceError, msg=text):
                mock.write(hx(text))
        self.assertEqual(mock.written, [])


class FrameDecodeGoldenTest(unittest.TestCase):
    def test_keyboard_frame_golden(self):
        self.assertEqual(m.keyboard_frame().hex(), A_RELEASE)
        self.assertEqual(m.keyboard_frame(2, (4,)).hex(), A_PRESS)
        self.assertEqual(m.keyboard_frame(1, (6,)).hex(), CTRL_C_PRESS)
        self.assertEqual(m.keyboard_frame(2, (0x1E,)).hex(), BANG_PRESS)

    def test_frame_decode_golden_literals(self):
        self.assertEqual(m.decode_keyboard_frame(hx(A_PRESS)), (0, 2, (4,)))
        self.assertEqual(m.decode_keyboard_frame(hx(A_RELEASE)), (0, 0, ()))
        self.assertEqual(m.decode_mouse_rel_frame(hx(MOUSE_REL_LEFT)),
                         (0, 1, 10, -5, 1))
        self.assertEqual(m.decode_mouse_abs_frame(hx(MOUSE_ABS_100_200)),
                         (0, 0, 100, 200, 0))
        self.assertEqual(m.decode_report_frame(hx(A_PRESS)),
                         (0, 0x02, (2, (4,))))
        self.assertEqual(m.decode_report_frame(hx(MOUSE_REL_LEFT)),
                         (0, 0x05, (1, 10, -5, 1)))
        self.assertEqual(m.decode_report_frame(hx(MOUSE_ABS_100_200)),
                         (0, 0x04, (0, 100, 200, 0)))

    def test_frame_decode_rejects_known_bad_literals(self):
        for text in [BAD_CHECKSUM, BAD_HEADER, TRUNCATED, BAD_LENGTH,
                     OVER_LENGTH, TRAILING_BYTE, EMPTY, HEADER_ONLY,
                     BAD_MOUSE_CHECKSUM]:
            for fn in (m.decode_keyboard_frame, m.decode_mouse_rel_frame,
                       m.decode_mouse_abs_frame, m.decode_report_frame):
                with self.assertRaises(m.FrameError, msg=(fn.__name__, text)):
                    fn(hx(text))

    def test_frame_decode_rejects_command_and_address(self):
        with self.assertRaises(m.FrameError):
            m.decode_keyboard_frame(hx(MOUSE_REL_LEFT))
        with self.assertRaises(m.FrameError):
            m.decode_mouse_rel_frame(hx(A_PRESS))
        with self.assertRaises(m.FrameError):
            m.decode_mouse_abs_frame(hx(MOUSE_REL_LEFT))
        with self.assertRaises(m.FrameError):
            m.decode_report_frame(hx(GET_INFO_FRAME))
        with self.assertRaises(m.FrameError):
            m.decode_keyboard_frame(hx(A_PRESS), expected_addr=1)
        with self.assertRaises(m.FrameError):
            m.decode_mouse_rel_frame(hx(MOUSE_REL_LEFT), expected_addr=0xFF)
        with self.assertRaises(m.FrameError):
            m.decode_report_frame(hx(MOUSE_ABS_100_200), expected_addr=1)

    def test_frame_decode_rejects_bad_payload_shapes(self):
        for text, fn in [
            (BAD_KB_SHORT, m.decode_keyboard_frame),
            (BAD_KB_SHORT, m.decode_report_frame),
            (BAD_REL_REPORT_ID, m.decode_mouse_rel_frame),
            (BAD_REL_REPORT_ID, m.decode_report_frame),
            (BAD_ABS_X_4096, m.decode_mouse_abs_frame),
            (BAD_ABS_X_4096, m.decode_report_frame),
        ]:
            with self.assertRaises(m.FrameError, msg=(fn.__name__, text)):
                fn(hx(text))


class ReplyLengthGoldenTest(unittest.TestCase):
    def test_reply_lengths_and_checksums(self):
        cmd = m.CMD_SEND_KB_GENERAL_DATA
        self.assertEqual(m.validate_reply(hx(KB_OK_REPLY), cmd), b"\x00")
        with self.assertRaisesRegex(m.DeviceError, "status 0x01"):
            m.validate_reply(hx(KB_ERR_REPLY), cmd)
        for text in (BAD_ERR_MISSING_STATUS, BAD_ERR_EXTRA_STATUS):
            with self.assertRaisesRegex(m.DeviceError, "data bytes", msg=text):
                m.validate_reply(hx(text), cmd)
        for text in (BAD_OK_MISSING_STATUS, BAD_OK_EXTRA_STATUS):
            with self.assertRaisesRegex(m.DeviceError, "reply data length", msg=text):
                m.validate_reply(hx(text), cmd)
        for text in (BAD_ERR_MISSING_STATUS, BAD_ERR_EXTRA_STATUS,
                     BAD_OK_MISSING_STATUS, BAD_OK_EXTRA_STATUS,
                     BAD_KB_SHORT, BAD_REL_REPORT_ID, BAD_ABS_X_4096):
            raw = hx(text)
            self.assertEqual(raw[-1], sum(raw[:-1]) & 0xFF, text)
            self.assertEqual(raw[:2], b"\x57\xab", text)
            self.assertEqual(raw[4], len(raw) - 6, text)


class AsciiMappingTest(unittest.TestCase):
    # Independent oracle: US layout, HID boot keycodes.
    def test_all_printable_ascii(self):
        expected = {}
        for i, ch in enumerate("abcdefghijklmnopqrstuvwxyz"):
            expected[ch] = (0, 0x04 + i)
            expected[ch.upper()] = (m.MOD_LSHIFT, 0x04 + i)
        for i, ch in enumerate("1234567890"):
            expected[ch] = (0, 0x1E + i)
        expected[" "] = (0, 0x2C)
        for ch, code in zip("-=[]\\;',./`", [0x2D, 0x2E, 0x2F, 0x30, 0x31,
                                            0x33, 0x34, 0x36, 0x37, 0x38, 0x35]):
            expected[ch] = (0, code)
        for ch, code in zip("!@#$%^&*()_+{}|:\"~<>?",
                            [0x1E, 0x1F, 0x20, 0x21, 0x22, 0x23, 0x24, 0x25,
                             0x26, 0x27, 0x2D, 0x2E, 0x2F, 0x30, 0x31, 0x33,
                             0x34, 0x35, 0x36, 0x37, 0x38]):
            expected[ch] = (m.MOD_LSHIFT, code)
        self.assertEqual(len(expected), 95)  # 0x20..0x7E
        for code in range(0x20, 0x7F):
            ch = chr(code)
            self.assertEqual(m.char_to_events(ch), [expected[ch]], repr(ch))

    def test_all_control_bytes(self):
        expected = {0x00: (m.MOD_LCTRL, 0x2C), 0x08: (0, 0x2A),
                    0x09: (0, 0x2B), 0x0A: (0, 0x28), 0x0D: (0, 0x28),
                    0x1B: (0, 0x29)}
        for o in range(0x01, 0x1B):
            if o not in expected:
                expected[o] = (m.MOD_LCTRL, 0x04 + o - 1)
        for o in range(0x1C):
            self.assertEqual(m.char_to_events(chr(o)), [expected[o]], hex(o))
        for o in (0x1C, 0x1D, 0x1E, 0x1F):
            with self.assertRaises(ValueError, msg=hex(o)):
                m.char_to_events(chr(o))

    def test_single_letter_key_name_preserves_case(self):
        self.assertEqual(m.parse_key_name("A"), [(m.MOD_LSHIFT, 0x04)])
        self.assertEqual(m.parse_key_name("Z"), [(m.MOD_LSHIFT, 0x1D)])
        self.assertEqual(m.parse_key_name("a"), [(0, 0x04)])
        self.assertEqual(m.parse_key_name("  A  "), [(m.MOD_LSHIFT, 0x04)])
        self.assertEqual(m.parse_key_name("1"), [(0, 0x1E)])
        self.assertEqual(m.parse_key_name("!"), [(m.MOD_LSHIFT, 0x1E)])

    def test_text_to_events_full_string(self):
        self.assertEqual(m.text_to_events("A\r"),
                         [(m.MOD_LSHIFT, 0x04), (0, 0x28)])
        self.assertEqual(m.text_to_events(""), [])


class FakeSerialMidSequenceTest(unittest.TestCase):
    def test_error_reply_stops_sequence(self):
        # Good reply for frame 1, error reply for frame 2: frame 3
        # (the second key's press) must never be written.
        mock = m.MockSerialTransport(
            [hx(KB_OK_REPLY), hx(KB_ERR_REPLY)], auto_ack=False)
        with self.assertRaises(m.DeviceError):
            m.send_events(mock, m.text_to_events("AB"))
        self.assertEqual(len(mock.written), 2)
        self.assertEqual(mock.written[0].hex(), A_PRESS)
        self.assertEqual(mock.written[1].hex(), A_RELEASE)

    def test_bad_checksum_reply_stops_sequence(self):
        mock = m.MockSerialTransport([hx(BAD_CHECKSUM)], auto_ack=False)
        with self.assertRaises(m.DeviceError):
            m.send_events(mock, m.text_to_events("AB"))
        self.assertEqual(len(mock.written), 1)

    def test_write_failure_stops_sequence(self):
        mock = m.MockSerialTransport(fail_after=1)
        with self.assertRaises(m.DeviceError):
            m.send_events(mock, m.text_to_events("AB"))
        self.assertEqual(len(mock.written), 1)

    def test_queued_golden_replies_accepted(self):
        mock = m.MockSerialTransport([hx(KB_OK_REPLY)] * 4, auto_ack=False)
        sent = m.send_events(mock, m.text_to_events("AB"))
        self.assertEqual(len(sent), 4)
        self.assertEqual(sent[0].hex(), A_PRESS)
        self.assertEqual(sent[2].hex(), "57ab000208020005000000000013")


class CliGoldenTest(unittest.TestCase):
    def run_cli(self, *args):
        return subprocess.run([sys.executable, "-B", A2HID, *args],
                              capture_output=True, text=True, timeout=30)

    def test_dry_run_golden_hex(self):
        r = self.run_cli("--dry-run", "A")
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(r.stdout.splitlines(), [A_PRESS, A_RELEASE])

    def test_mouse_dry_run_golden_hex(self):
        r = self.run_cli("--dry-run", "--mouse-move=10,-5",
                         "--mouse-click", "left", "--mouse-wheel", "1")
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(r.stdout.splitlines(),
                         ["57ab00050501000afb0012", "57ab00050501010000000e",
                          MOUSE_REL_RELEASE, MOUSE_WHEEL_1])

    def test_dry_run_deterministic_golden(self):
        args = ["--dry-run", "Deterministic-123!", "--key", "ctrl-c",
                "--key", "up"]
        first = self.run_cli(*args)
        second = self.run_cli(*args)
        self.assertEqual(first.returncode, 0, first.stderr)
        self.assertEqual(first.stdout, second.stdout)
        # First char 'D': Shift + 0x07, checksum 0x15.
        self.assertEqual(first.stdout.splitlines()[0],
                         "57ab000208020007000000000015")


if __name__ == "__main__":
    unittest.main(verbosity=2)
