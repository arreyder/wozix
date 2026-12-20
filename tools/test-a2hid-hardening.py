#!/usr/bin/env python3
"""Hardening tests for tools/a2hid.py (A2-2323).

Covers the gaps left by test-a2hid.py / test-a2hid-protocol.py:
generic CH9329 media-command (0x03) framing, checksum and reply
validation, the --mock CLI alias (alias of --dry-run) with --json,
and fail-closed type/bounds handling on the public encoding API.
No real serial devices are opened.
Run directly: ``python3 -I -B tools/test-a2hid-hardening.py``.
"""
import json
import os
import subprocess
import sys
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import a2hid as m  # noqa: E402

TOOLS = os.path.dirname(os.path.abspath(__file__))
A2HID = os.path.join(TOOLS, "a2hid.py")


def run_cli(*args):
    return subprocess.run([sys.executable, "-B", A2HID, *args],
                          capture_output=True, text=True, timeout=30)


def golden_media_frame(data=b"\xe9\x00"):
    body = b"\x57\xab\x00\x03" + bytes((len(data),)) + data
    return body + bytes((sum(body) & 0xFF,))


class MediaFrameTest(unittest.TestCase):
    """CMD_SEND_KB_MEDIA_DATA (0x03): generic framing only.

    a2hid has no media-usage encoder (the CH9329 media payload layout
    is not documented in docs/hardware/a2hid-ch9329.md), so these tests
    pin the command-agnostic frame layer: encode, decode, checksum,
    reply validation and transport auto-ack for media frames.
    """

    def test_media_frame_golden_bytes(self):
        frame = m.encode_frame(m.CMD_SEND_KB_MEDIA_DATA, b"\xe9\x00")
        self.assertEqual(frame, golden_media_frame())
        self.assertEqual(frame.hex(), "57ab000302e900f0")
        self.assertEqual(frame[-1], sum(frame[:-1]) & 0xFF)

    def test_media_frame_roundtrip_and_stream(self):
        press = m.encode_frame(m.CMD_SEND_KB_MEDIA_DATA, b"\xe9\x00")
        release = m.encode_frame(m.CMD_SEND_KB_MEDIA_DATA, b"\x00\x00")
        self.assertEqual(release.hex(), "57ab000302000007")
        self.assertEqual(m.decode_packet(press),
                         (0, m.CMD_SEND_KB_MEDIA_DATA, b"\xe9\x00"))
        self.assertEqual(m.decode_frame(release),
                         (m.CMD_SEND_KB_MEDIA_DATA, b"\x00\x00"))
        self.assertEqual(m.decode_frames(press + release),
                         [(0, 3, b"\xe9\x00"), (0, 3, b"\x00\x00")])
        self.assertEqual(
            m.decode_packet(m.encode_frame(3, b"\xe9\x00", addr=0xFF))[0], 0xFF)

    def test_media_frame_rejects_bad_checksum_and_oversize(self):
        bad = bytearray(golden_media_frame())
        bad[-1] ^= 0xFF
        with self.assertRaises(m.FrameError):
            m.decode_packet(bytes(bad))
        with self.assertRaises(ValueError):
            m.encode_frame(m.CMD_SEND_KB_MEDIA_DATA, b"\x00" * (m.MAX_DATA + 1))
        # Exactly MAX_DATA bytes is in bounds.
        frame = m.encode_frame(m.CMD_SEND_KB_MEDIA_DATA, b"\x00" * m.MAX_DATA)
        self.assertEqual(len(m.decode_packet(frame)[2]), m.MAX_DATA)

    def test_media_reply_validation(self):
        ok = m.encode_frame(0x03 | m.REPLY_OK_MASK, b"\x00")
        self.assertEqual(ok.hex(), "57ab0083010086")
        self.assertEqual(m.validate_reply(ok, m.CMD_SEND_KB_MEDIA_DATA), b"\x00")
        err = m.encode_frame(0x03 | m.REPLY_ERR_MASK, b"\x02")
        with self.assertRaises(m.DeviceError) as ctx:
            m.validate_reply(err, m.CMD_SEND_KB_MEDIA_DATA)
        self.assertIn("status 0x02", str(ctx.exception))
        # A keyboard success reply must not validate as a media reply.
        with self.assertRaises(m.DeviceError):
            m.validate_reply(m.encode_frame(0x82, b"\x00"),
                             m.CMD_SEND_KB_MEDIA_DATA)

    def test_media_frames_over_mock_and_dryrun_transports(self):
        frame = golden_media_frame()
        mock = m.MockSerialTransport()
        self.assertEqual(m.send_frames(mock, [frame]), [frame])
        self.assertEqual(mock.written, [frame])
        dry = m.DryRunTransport()
        self.assertEqual(m.send_frames(dry, [frame]), [frame])
        self.assertEqual(dry.frames, [frame])

    def test_media_frame_is_not_a_decoded_report(self):
        # decode_report_frame supports keyboard/mouse reports only;
        # media payloads fail closed instead of guessing a layout.
        with self.assertRaises(m.FrameError) as ctx:
            m.decode_report_frame(golden_media_frame())
        self.assertIn("unsupported report command 0x03", str(ctx.exception))

    def test_malformed_media_frame_never_written(self):
        mock = m.MockSerialTransport()
        with self.assertRaises(ValueError):
            m.send_frames(mock, [b"\x57\xab\x00\x03\x02\xe9"])
        self.assertEqual(mock.written, [])


class TypeAndBoundsHardeningTest(unittest.TestCase):
    def test_encode_frame_bytes_like_equivalence(self):
        want = m.encode_frame(0x03, b"\xe9\x00")
        self.assertEqual(m.encode_frame(0x03, bytearray(b"\xe9\x00")), want)
        self.assertEqual(m.encode_frame(0x03, memoryview(b"\xe9\x00")), want)
        self.assertEqual(m.encode_frame(0x03, [0xE9, 0x00]), want)

    def test_encode_frame_rejects_bad_types_and_values(self):
        for cmd, data in ((True, b""), (2.0, b""), (-1, b""), (256, b""),
                          (0x03, "ab"), (0x03, None), (0x03, 2),
                          (0x03, [256]), (0x03, [-1])):
            with self.assertRaises(ValueError, msg=(cmd, data)):
                m.encode_frame(cmd, data)
        with self.assertRaises(ValueError):
            m.encode_frame(0x03, b"", addr=True)
        with self.assertRaises(ValueError):
            m.encode_frame(0x03, b"", addr=0x100)

    def test_text_to_events_rejects_non_str(self):
        for bad in (None, 65, b"A", ["A"]):
            with self.assertRaises(ValueError, msg=bad):
                m.text_to_events(bad)
        self.assertEqual(m.text_to_events(""), [])

    def test_key_parsing_bounds(self):
        for bad in ("", "   ", "ctrl-!", "ctrl-", "f13", "é"):
            with self.assertRaises(ValueError, msg=bad):
                m.parse_key_name(bad)
        with self.assertRaises(ValueError):
            m.char_to_events("é")
        with self.assertRaises(ValueError):
            m.char_to_events("")

    def test_dryrun_transport_write_fails_closed(self):
        dry = m.DryRunTransport()
        for bad in ("ab", None, 2, b"bad", b"\x57\xab\x00\x03\x02\xe9"):
            with self.assertRaises(m.DeviceError, msg=bad):
                dry.write(bad)
        self.assertEqual(dry.frames, [])
        good = golden_media_frame()
        dry.write(bytearray(good))
        self.assertEqual(dry.frames, [good])

    def test_small_pure_helpers(self):
        self.assertEqual(m.checksum(b""), 0)
        self.assertEqual(m.checksum(bytearray(b"\x01\x02")), 3)
        self.assertEqual(m.decode_frames(b""), [])
        self.assertEqual(m._strict_int("+12"), 12)
        self.assertEqual(m._strict_int(" -3 "), -3)
        for bad in ("1_0", "١٢", "12a", "", "+", "1.5"):
            with self.assertRaises(Exception, msg=bad):
                m._strict_int(bad)
        self.assertTrue(m.is_reset_combo(m.RESET_COMBO[0], (m.KEY_RESET,)))
        self.assertFalse(m.is_reset_combo(0, (m.KEY_RESET,)))


class MockCliTest(unittest.TestCase):
    def test_mock_alias_matches_dry_run_text(self):
        plain = run_cli("--dry-run", "Hi")
        mock = run_cli("--mock", "Hi")
        self.assertEqual(mock.returncode, 0, mock.stderr)
        self.assertEqual(mock.stdout, plain.stdout)
        self.assertEqual(mock.stderr, "")

    def test_mock_json_marks_mock_and_matches_frames(self):
        plain = run_cli("--dry-run", "Hi")
        r = run_cli("--json", "--mock", "Hi")
        self.assertEqual(r.returncode, 0, r.stderr)
        doc = json.loads(r.stdout)
        self.assertTrue(doc["ok"])
        self.assertTrue(doc["dry_run"])
        self.assertTrue(doc["mock"])
        self.assertEqual(doc["frames_hex"], plain.stdout.strip().splitlines())
        # Plain --dry-run JSON keeps its pre-A2-2323 shape (no mock key).
        dry = json.loads(run_cli("--json", "--dry-run", "Hi").stdout)
        self.assertNotIn("mock", dry)

    def test_mock_and_dry_run_together_is_one_transport(self):
        r = run_cli("--mock", "--dry-run", "A")
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(len(r.stdout.strip().splitlines()), 2)

    def test_mock_exclusive_with_device_and_pty(self):
        for args in (["--mock", "--device", "/x", "A"],
                     ["--mock", "--pty", "/x", "A"]):
            r = run_cli(*args)
            self.assertEqual(r.returncode, 2, (args, r.stderr))
            self.assertIn("mutually exclusive", r.stderr)

    def test_mock_json_errors_keep_exit_codes(self):
        r = run_cli("--json", "--mock", "--key", "bogus", "A")
        self.assertEqual(r.returncode, 2, (r.stdout, r.stderr))
        self.assertEqual(r.stdout, "")
        doc = json.loads(r.stderr)
        self.assertFalse(doc["ok"])
        self.assertEqual(doc["exit_code"], 2)
        r = run_cli("--json", "--mock", "--key", "ctrl-openapple-reset")
        self.assertEqual(r.returncode, 1, (r.stdout, r.stderr))
        self.assertEqual(json.loads(r.stderr)["exit_code"], 1)


if __name__ == "__main__":
    unittest.main(verbosity=2)
