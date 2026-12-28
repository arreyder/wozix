#!/usr/bin/env python3
"""Hardening tests for tools/a2hid.py (A2-2323, extended A2-2371/A2-2394).

Covers the gaps left by test-a2hid.py / test-a2hid-protocol.py:
generic CH9329 media-command (0x03) framing, checksum and reply
validation, the --mock CLI alias (alias of --dry-run) with --json,
fail-closed type/bounds handling on the public encoding API, and
A2-2371 protocol/CLI edge coverage (max-length streams, expected_addr
type guards, known-command replies, report boundaries, send_frames
validation/retry/log/delay semantics, strict escape validation and
JSON/PTY error paths). No real serial devices are opened.
Run directly: ``python3 -I -B tools/test-a2hid-hardening.py``.
"""
import json
import os
import pty
import select
import subprocess
import sys
import threading
import time
import unittest
import warnings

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


class ProtocolEdgeHardeningTest(unittest.TestCase):
    """A2-2371: protocol edge, malformed-stream and decoder guards."""

    def test_max_payload_broadcast_frame_and_stream(self):
        payload = bytes(range(64))
        frame = m.encode_frame(m.CMD_SEND_CUSTOM_HID_DATA, payload, addr=0xFF)
        self.assertEqual(len(frame), 70)
        self.assertEqual(frame[:5], b"\x57\xab\xff\x06\x40")
        self.assertEqual(frame[5:-1], payload)
        self.assertEqual(frame[-1], sum(frame[:-1]) & 0xFF)
        self.assertEqual(m.decode_packet(frame), (0xFF, 0x06, payload))
        stream = frame + m.encode_frame(m.CMD_GET_INFO, b"")
        self.assertEqual(m.decode_frames(stream), [
            (0xFF, 0x06, payload), (0, 0x01, b"")])

    def test_decode_frames_rejects_second_frame_edge_errors(self):
        good = m.encode_frame(m.CMD_SEND_KB_GENERAL_DATA,
                              m.hid_report(0, (4,)))
        for tail in (b"\x57", b"\x57\xab", b"\x57\xab\x00",
                     bytes(4), bytes(5)):
            with self.assertRaises(m.FrameError, msg=tail.hex()):
                m.decode_frames(good + tail)
        oversize = b"\x57\xab\x00\x01\x41" + bytes(64) + b"\x00"
        with self.assertRaises(m.FrameError):
            m.decode_frames(good + oversize)
        truncated = good[:-1]
        with self.assertRaises(m.FrameError):
            m.decode_frames(good + truncated)
        bad_checksum = bytearray(good)
        bad_checksum[-1] ^= 0x01
        with self.assertRaises(m.FrameError):
            m.decode_frames(good + bytes(bad_checksum))

    def test_minimal_frame_and_length_limits(self):
        raw_get = bytes.fromhex("57ab00010003")
        self.assertEqual(m.encode_frame(m.CMD_GET_INFO, b""), raw_get)
        self.assertEqual(m.decode_packet(raw_get), (0, 0x01, b""))
        with self.assertRaises(m.FrameError):
            m.decode_packet(raw_get[:5])
        body = b"\x57\xab\x00\x02\x41" + bytes(65)
        frame65 = body + bytes((sum(body) & 0xFF,))
        with self.assertRaises(m.FrameError):
            m.decode_packet(frame65)
        with self.assertRaises(ValueError):
            m.encode_frame(0x02, bytes(65))

    def test_expected_addr_validation_fail_closed(self):
        kb = m.keyboard_frame(0, (4,))
        rel = m.mouse_rel_frame(1, 1, 2, 3)
        absf = m.mouse_abs_frame(1, 4, 5, 6)
        checks = [
            (m.decode_frame, kb),
            (m.decode_report_frame, kb),
            (m.decode_keyboard_frame, kb),
            (m.decode_mouse_rel_frame, rel),
            (m.decode_mouse_abs_frame, absf),
        ]
        for fn, raw in checks:
            self.assertIsNotNone(fn(raw, expected_addr=0))
        for bad in (True, False, -1, 256, 1.5, "0", []):
            for fn, raw in checks:
                with self.assertRaises(m.FrameError, msg=(fn.__name__, repr(bad))):
                    fn(raw, expected_addr=bad)
            ok = m.encode_frame(0x82, b"\x00")
            with self.assertRaises(m.DeviceError, msg=repr(bad)):
                m.validate_reply(ok, 0x02, expected_addr=bad)

    def test_reply_validation_known_commands_and_addresses(self):
        for cmd in (0x01, 0x02, 0x03, 0x04, 0x05, 0x06):
            for addr in (0x00, 0x01, 0xFF):
                ok = m.encode_frame((cmd | 0x80) & 0xFF, b"\x00", addr=addr)
                self.assertEqual(
                    m.validate_reply(ok, cmd, expected_addr=addr), b"\x00")
                err = m.encode_frame((cmd | 0xC0) & 0xFF, b"\x07", addr=addr)
                with self.assertRaisesRegex(m.DeviceError, "status 0x07"):
                    m.validate_reply(err, cmd, expected_addr=addr)
                with self.assertRaises(m.DeviceError):
                    m.validate_reply(ok, cmd, expected_addr=(addr ^ 1) & 0xFF)
        for bad in (None, "57ab0082010085", 5, []):
            with self.assertRaises(m.DeviceError, msg=repr(bad)):
                m.validate_reply(bad, 0x02)

    def test_report_decoder_boundaries_and_frame_type_guards(self):
        for buttons in range(8):
            self.assertEqual(
                m.decode_mouse_rel_report(
                    m.mouse_rel_report(buttons, -128, 127, -128)),
                (buttons, -128, 127, -128))
        for buttons in (8, 0x80, 0xFF):
            with self.assertRaises(m.FrameError):
                m.decode_mouse_rel_report(bytes((1, buttons, 0, 0, 0)))
            with self.assertRaises(m.FrameError):
                m.decode_mouse_abs_report(bytes((2, buttons, 0, 0, 0, 0, 0)))
        self.assertEqual(
            m.decode_mouse_abs_report(m.mouse_abs_report(7, 4095, 4095, 127)),
            (7, 4095, 4095, 127))
        with self.assertRaises(m.FrameError):
            m.decode_mouse_abs_report(bytes((2, 0, 0, 0, 0, 0x10, 0)))
        keys = (4, 5, 6, 7, 8, 9)
        self.assertEqual(m.decode_hid_report(m.hid_report(0, keys)), (0, keys))
        self.assertEqual(
            m.decode_hid_report(bytes((0, 0, 4, 0, 5, 0, 0, 0))),
            (0, (4, 0, 5)))
        raw = m.keyboard_frame(0, (4,))
        for buf in (raw, bytearray(raw), memoryview(raw)):
            self.assertEqual(m.decode_keyboard_frame(buf), (0, 0, (4,)))
        for fn in (m.decode_keyboard_frame, m.decode_mouse_rel_frame,
                   m.decode_mouse_abs_frame, m.decode_report_frame):
            for bad in ("57ab", None, 6, []):
                with self.assertRaises(m.FrameError,
                                       msg=(fn.__name__, repr(bad))):
                    fn(bad)

    def test_send_frames_validation_retry_order_and_log(self):
        class TrackedFlaky:
            def __init__(self, fail_on_attempt=None):
                self.written = []
                self.reads = []
                self.attempts = 0
                self.fail_on_attempt = fail_on_attempt

            def write(self, data):
                self.written.append(bytes(data))
                self.attempts += 1

            def read_frame(self, cmd):
                self.reads.append(cmd)
                if self.attempts == self.fail_on_attempt:
                    self.fail_on_attempt = None
                    raise m.DeviceError("lost reply")
                return m.validate_reply(
                    m.encode_frame((cmd | 0x80) & 0xFF, b"\x00"), cmd)

            def close(self):
                pass

        kb = m.keyboard_frame(0, (4,))
        rel = m.mouse_rel_frame(1, 2, 3, 4)
        absf = m.mouse_abs_frame(0, 100, 200, 0)
        transport = TrackedFlaky(fail_on_attempt=2)
        logged = []
        sent = m.send_frames(transport, [kb, rel, absf], retries=1,
                             log=logged.append)
        self.assertEqual(sent, [kb, rel, absf])
        self.assertEqual(transport.written, [kb, rel, rel, absf])
        self.assertEqual(transport.reads, [2, 5, 5, 4])
        self.assertEqual(logged, [kb, rel, absf])

        mock = m.MockSerialTransport()
        bad_frames = [
            bytes.fromhex("57ab000208020004000000000013"),
            kb[:-1], kb + b"\x00", "notbytes", b"bad",
        ]
        for bad in bad_frames:
            with self.assertRaises(ValueError, msg=repr(bad)):
                m.send_frames(mock, [kb, bad])
            self.assertEqual(mock.written, [])

        class FailSecond(TrackedFlaky):
            def read_frame(self, cmd):
                if cmd == m.CMD_SEND_MS_REL_DATA:
                    raise m.DeviceError("mid-sequence failure")
                return super().read_frame(cmd)

        transport2 = FailSecond()
        logged2 = []
        with self.assertRaises(m.DeviceError):
            m.send_frames(transport2, [kb, rel, absf], log=logged2.append)
        self.assertEqual(transport2.written, [kb, rel])
        self.assertEqual(logged2, [kb])

        mock = m.MockSerialTransport(fail_after=1)
        with self.assertRaises(m.DeviceError):
            m.send_frames(mock, [kb, rel], retries=1)
        self.assertEqual(mock.written, [kb])

    def test_send_frames_delay_semantics_and_validation(self):
        orig_sleep = m.time.sleep
        sleeps = []
        m.time.sleep = sleeps.append
        try:
            mock = m.MockSerialTransport()
            frames = [m.mouse_rel_frame(0, 1, 0, 0),
                      m.keyboard_frame(),
                      m.encode_frame(m.CMD_GET_INFO, b"")]
            self.assertEqual(
                m.send_frames(mock, frames, delay_ms=250), frames)
            self.assertEqual(sleeps, [0.25, 0.25])
            sleeps.clear()
            m.send_frames(mock, frames[:1], delay_ms=250)
            self.assertEqual(sleeps, [])
            m.send_frames(mock, frames, delay_ms=0)
            self.assertEqual(sleeps, [])
            m.send_frames(mock, frames, delay_ms=1.5)
            self.assertEqual(sleeps, [0.0015, 0.0015])
            sleeps.clear()
            for bad in (-1, True, "1", None, float("nan"), float("inf")):
                with self.assertRaises(ValueError, msg=repr(bad)):
                    m.send_frames(mock, [], delay_ms=bad)
        finally:
            m.time.sleep = orig_sleep


class TypeGuardHardeningTest(unittest.TestCase):
    """A2-2371: fix leaked TypeError/AttributeError paths on public APIs."""

    def test_hid_report_key_iterable_guard(self):
        for bad in (None, 5, object()):
            with self.assertRaises(ValueError, msg=repr(bad)):
                m.hid_report(keys=bad)
        self.assertEqual(m.hid_report(keys=b"\x04"),
                         bytes((0, 0, 4, 0, 0, 0, 0, 0)))

    def test_key_name_and_pair_string_guards(self):
        for bad in (None, 5, [], b"a"):
            with self.assertRaises(ValueError, msg=repr(bad)):
                m.parse_key_name(bad)
        self.assertEqual(m.parse_key_name("  ctrl-C  "),
                         [(m.MOD_LCTRL, 0x06)])
        self.assertEqual(m.parse_key_name("  UP  "), [(0, m.KEY_UP)])
        self.assertEqual(m.parse_key_name("openapple-shift-a"),
                         [(m.MOD_LGUI | m.MOD_LSHIFT, m.KEY_A)])
        self.assertEqual(m.parse_key_name("solidapple-ctrl-z"),
                         [(m.MOD_RGUI | m.MOD_LCTRL, m.KEY_Z)])
        for name, want in m.KEY_NAMES.items():
            self.assertEqual(m.parse_key_name(name), [want], name)
        for n in range(1, 13):
            self.assertEqual(m.parse_key_name(f"f{n}"),
                             [(0, m.KEY_F1 + n - 1)])
        for bad in (None, 5, [], 1.5):
            with self.assertRaises(ValueError, msg=repr(bad)):
                m._parse_pair(bad, "--mouse-move")
        self.assertEqual(m._parse_pair(" -128 , +127 ", "--mouse-move"),
                         (-128, 127))

    def test_serial_path_and_mock_fail_after_type_guards(self):
        for bad in (None, 0, 123, 1.5, []):
            with self.assertRaises(m.DeviceError, msg=repr(bad)):
                m.SerialTransport(bad, timeout=0.1)
        for bad in (-1, True, False, 1.5, "1", []):
            with self.assertRaises(ValueError, msg=repr(bad)):
                m.MockSerialTransport(fail_after=bad)
        for good in (None, 0, 1, 10):
            self.assertEqual(
                m.MockSerialTransport(fail_after=good).fail_after, good)


class EscapeHardeningTest(unittest.TestCase):
    """A2-2371: reject unknown escapes instead of typing them literally."""

    def test_valid_escapes_roundtrip_and_utf8(self):
        cases = {
            r"\r\n\t": "\r\n\t",
            r"\x41\n": "A\n",
            r"\\q": "\\q",
            r"\101": "A",
            r"\u0041": "A",
            r"\x41é": "Aé",
            "é": "é",
            "": "",
            r"\a\b\f\v": "\a\b\f\v",
            r"\0": "\x00",
        }
        for raw, want in cases.items():
            with warnings.catch_warnings(record=True) as caught:
                warnings.simplefilter("always")
                self.assertEqual(m._unescape_text(raw), want, raw)
            self.assertEqual(caught, [], raw)

    def test_invalid_escapes_rejected_without_warning(self):
        for raw in (r"\q", r"\8", r"\x", r"\x4", r"\xZZ",
                    r"\u12", r"\U0011", r"\N", r"\N{}", "\\",
                    r"\ ", "\\é"):
            with warnings.catch_warnings(record=True) as caught:
                warnings.simplefilter("always")
                with self.assertRaises(ValueError, msg=raw):
                    m._unescape_text(raw)
            self.assertEqual(caught, [], raw)


class CliEdgeHardeningTest(unittest.TestCase):
    """A2-2371: CLI escape, ordering, boundary and JSON/PTY error paths."""

    def test_cli_invalid_escape_fails_closed_and_json_safe(self):
        r = run_cli("--dry-run", r"\q")
        self.assertEqual(r.returncode, 2, r.stderr)
        self.assertEqual(r.stdout, "")
        self.assertIn("a2hid:", r.stderr)
        self.assertIn("invalid escape", r.stderr)
        r = run_cli("--json", "--dry-run", r"\q")
        self.assertEqual(r.returncode, 2, r.stderr)
        self.assertEqual(r.stdout, "")
        doc = json.loads(r.stderr)
        self.assertFalse(doc["ok"])
        self.assertEqual(doc["exit_code"], 2)
        self.assertIn("invalid escape", doc["error"])
        r = run_cli("--dry-run", r"\\q")
        self.assertEqual(r.returncode, 0, r.stderr)
        frames = [bytes.fromhex(x) for x in r.stdout.strip().splitlines()]
        self.assertEqual(len(frames), 4)
        self.assertEqual(
            [m.decode_keyboard_frame(f) for f in frames[::2]],
            [(0, 0, (0x31,)), (0, 0, (0x14,))])
        self.assertTrue(all(m.decode_keyboard_frame(f) == (0, 0, ())
                            for f in frames[1::2]))

    def test_cli_mouse_repeat_order_boundaries_and_bounds(self):
        args = [
            "--dry-run",
            "--mouse-move=-128,127", "--mouse-move", "0,0",
            "--mouse-abs", "0,0", "--mouse-abs", "4095,4095",
            "--mouse-click", "left", "--mouse-click", "right",
            "--mouse-click", "middle",
            "--mouse-wheel", "127", "--mouse-wheel", "-128",
        ]
        r = run_cli(*args)
        self.assertEqual(r.returncode, 0, r.stderr)
        raw = [bytes.fromhex(x) for x in r.stdout.strip().splitlines()]
        self.assertEqual(len(raw), 12)
        for frame in raw:
            self.assertEqual(m.decode_packet(frame)[0], 0)
            self.assertEqual(frame[-1], sum(frame[:-1]) & 0xFF)
        self.assertEqual(
            [m.decode_mouse_rel_frame(f) for f in raw[0:2]],
            [(0, 0, -128, 127, 0), (0, 0, 0, 0, 0)])
        self.assertEqual(
            [m.decode_mouse_abs_frame(f) for f in raw[2:4]],
            [(0, 0, 0, 0, 0), (0, 0, 4095, 4095, 0)])
        self.assertEqual(
            [m.decode_mouse_rel_frame(f) for f in raw[4:10]],
            [(0, 1, 0, 0, 0), (0, 0, 0, 0, 0),
             (0, 2, 0, 0, 0), (0, 0, 0, 0, 0),
             (0, 4, 0, 0, 0), (0, 0, 0, 0, 0)])
        self.assertEqual(
            [m.decode_mouse_rel_frame(f) for f in raw[10:12]],
            [(0, 0, 0, 0, 127), (0, 0, 0, 0, -128)])
        rj = run_cli("--json", *args)
        self.assertEqual(rj.returncode, 0, rj.stderr)
        doc = json.loads(rj.stdout)
        self.assertEqual(doc["frames_hex"], [x.hex() for x in raw])
        for bad in (["--dry-run", "--mouse-move=128,0"],
                    ["--dry-run", "--mouse-move=0,-129"],
                    ["--dry-run", "--mouse-abs=-1,0"],
                    ["--dry-run", "--mouse-abs=0,4096"],
                    ["--dry-run", "--mouse-abs=4096,4095"]):
            rb = run_cli(*bad)
            self.assertEqual(rb.returncode, 2, (bad, rb.stderr))
            self.assertEqual(rb.stdout, "")
            self.assertIn("a2hid:", rb.stderr)

    def test_cli_named_keys_reset_override_and_json_match(self):
        args = [
            "--dry-run", "--allow-reset-combo",
            "--key", "ctrl-openapple-reset", "--key", "openapple-a",
            "--key", "solidapple-z", "--key", "ctrl-reset",
            "--key", "f12", "--key", "UP",
        ]
        r = run_cli(*args)
        self.assertEqual(r.returncode, 0, r.stderr)
        raw = [bytes.fromhex(x) for x in r.stdout.strip().splitlines()]
        self.assertEqual(len(raw), 12)
        decoded = [m.decode_keyboard_frame(f) for f in raw]
        self.assertEqual(
            decoded,
            [(0, m.MOD_LCTRL | m.MOD_LGUI, (m.KEY_RESET,)), (0, 0, ()),
             (0, m.MOD_LGUI, (m.KEY_A,)), (0, 0, ()),
             (0, m.MOD_RGUI, (m.KEY_Z,)), (0, 0, ()),
             (0, m.MOD_LCTRL, (m.KEY_RESET,)), (0, 0, ()),
             (0, 0, (m.KEY_F1 + 11,)), (0, 0, ()),
             (0, 0, (m.KEY_UP,)), (0, 0, ())])
        rj = run_cli("--json", *args)
        self.assertEqual(rj.returncode, 0, rj.stderr)
        doc = json.loads(rj.stdout)
        self.assertEqual(doc["frames_hex"], [x.hex() for x in raw])
        self.assertEqual(doc["count"], 12)
        rref = run_cli("--json", "--dry-run",
                       "--key", "openapple-ctrl-reset")
        self.assertEqual(rref.returncode, 1, rref.stderr)
        self.assertEqual(rref.stdout, "")
        self.assertEqual(json.loads(rref.stderr)["exit_code"], 1)

    def test_cli_json_parse_errors_and_pty_failures(self):
        cases = [
            ["--json", "--dry-run", "--bogus", "A"],
            ["--json", "--dry-run", "--delay-ms"],
            ["--json", "--dry-run", "--delay-ms", "1_0", "A"],
            ["--json", "--dry-run", "--delay-ms", "-1", "A"],
            ["--json", "--dry-run", "--timeout-ms", "+0", "A"],
            ["--json", "--dry-run", "--mouse-abs=-1,0"],
            ["--json", "--dry-run", "--key", "bogus", "A"],
            ["--json", "--dry-run", "--key"],
        ]
        for args in cases:
            r = run_cli(*args)
            self.assertEqual(r.returncode, 2, (args, r.stdout, r.stderr))
            self.assertEqual(r.stdout, "")
            doc = json.loads(r.stderr)
            self.assertFalse(doc["ok"])
            self.assertEqual(doc["exit_code"], 2)
            self.assertTrue(doc["error"])
        r = run_cli("--json", "--pty",
                    "/nonexistent-dir-a2hid/pty-nope",
                    "--timeout-ms", "50", "A")
        self.assertEqual(r.returncode, 3, r.stderr)
        self.assertEqual(r.stdout, "")
        self.assertEqual(json.loads(r.stderr)["exit_code"], 3)
        master, slave = pty.openpty()
        try:
            r = run_cli("--json", "--pty", os.ttyname(slave),
                        "--timeout-ms", "50", "A")
        finally:
            os.close(master)
            os.close(slave)
        self.assertEqual(r.returncode, 3, r.stderr)
        self.assertEqual(r.stdout, "")
        doc = json.loads(r.stderr)
        self.assertFalse(doc["ok"])
        self.assertEqual(doc["exit_code"], 3)
        self.assertIn("no reply", doc["error"])
        master, slave = pty.openpty()
        stop = threading.Event()

        def responder():
            buf = b""
            while not stop.is_set():
                ready, _, _ = select.select([master], [], [], 0.1)
                if not ready:
                    continue
                try:
                    chunk = os.read(master, 64)
                except OSError:
                    break
                if not chunk:
                    break
                buf += chunk
                if len(buf) >= 6:
                    os.write(master, bytes.fromhex("57ab00c20101c6"))
                    break

        thread = threading.Thread(target=responder, daemon=True)
        thread.start()
        try:
            r = run_cli("--json", "--pty", os.ttyname(slave),
                        "--timeout-ms", "1000", "A")
        finally:
            stop.set()
            thread.join(timeout=2)
            os.close(master)
            os.close(slave)
        self.assertEqual(r.returncode, 3, r.stderr)
        self.assertEqual(r.stdout, "")
        doc = json.loads(r.stderr)
        self.assertFalse(doc["ok"])
        self.assertEqual(doc["exit_code"], 3)
        self.assertIn("status 0x01", doc["error"])


class A2_2394HardeningTest(unittest.TestCase):
    """A2-2394: strict data/checksum/transport/timeout/CLI edge guards."""

    def test_encode_and_checksum_reject_bools_and_bad_types(self):
        frame = m.encode_frame(0x03, b"\xe9\x00")
        self.assertEqual(m.encode_frame(0x03, [0xE9, 0]), frame)
        self.assertEqual(m.encode_frame(0x03, (0xE9, 0)), frame)
        self.assertEqual(m.checksum([0xE9, 0]), 0xE9)
        self.assertEqual(m.checksum((1, 2)), 3)
        self.assertEqual(m.checksum(memoryview(b"\x01\x02")), 3)
        for bad in ([True], [False], [1, True], (1, False)):
            with self.assertRaises(ValueError, msg=repr(bad)):
                m.encode_frame(0x03, bad)
            with self.assertRaises(ValueError, msg=repr(bad)):
                m.checksum(bad)
        for bad in ("ab", None, 2, 2.5):
            with self.assertRaises(ValueError, msg=repr(bad)):
                m.encode_frame(0x03, bad)
            with self.assertRaises(ValueError, msg=repr(bad)):
                m.checksum(bad)
        with self.assertRaises(ValueError):
            m.encode_frame(0x03, [True, 0])
        with self.assertRaises(ValueError):
            m.encode_frame(0x03, [0, 1.5])

    def test_send_frames_prevalidates_before_io(self):
        frame = m.encode_frame(m.CMD_GET_INFO, b"")
        mock = m.MockSerialTransport()
        for bad_log in (42, "log", []):
            with self.assertRaises(ValueError, msg=repr(bad_log)):
                m.send_frames(mock, [frame], log=bad_log)
        for bad_frames in (None, 5, True, "ab", b"abc"):
            with self.assertRaises(ValueError, msg=repr(bad_frames)):
                m.send_frames(mock, bad_frames)
        for bad_delay in (
                m.MAX_DELAY_MS + 1, 10 ** 400, -0.1, float("nan"),
                float("inf"), True, "1", None):
            with self.assertRaises(ValueError, msg=repr(bad_delay)):
                m.send_frames(mock, [frame], delay_ms=bad_delay)
        self.assertEqual(mock.written, [])
        self.assertEqual(
            m.send_frames(mock, [frame], delay_ms=m.MAX_DELAY_MS), [frame])
        self.assertEqual(mock.written, [frame])

    def test_events_and_prefixed_key_guards(self):
        self.assertEqual(m.parse_key_name("openapple-A"),
                         [(m.MOD_LGUI | m.MOD_LSHIFT, m.KEY_A)])
        self.assertEqual(m.parse_key_name("solidapple-A"),
                         [(m.MOD_RGUI | m.MOD_LSHIFT, m.KEY_A)])
        self.assertEqual(m.parse_key_name("OpenApple-A"),
                         [(m.MOD_LGUI | m.MOD_LSHIFT, m.KEY_A)])
        self.assertEqual(m.parse_key_name("openapple-a"),
                         [(m.MOD_LGUI, m.KEY_A)])
        self.assertEqual(m.parse_key_name("openapple-shift-A"),
                         [(m.MOD_LGUI | m.MOD_LSHIFT, m.KEY_A)])
        for bad in (None, 5, "ab", b"\x00\x04", [("nope",)],
                    [(1, 2, 3)], [(True, m.KEY_A)],
                    [(m.MOD_LCTRL, True)]):
            with self.assertRaises(ValueError, msg=repr(bad)):
                m.events_to_frames(bad)
        with self.assertRaises(ValueError):
            m.events_to_frames([], allow_reset_combo=1)

    def test_mock_and_dryrun_strict_replies_and_cmd_guards(self):
        raw = m.encode_frame(0x82, b"\x00")
        mock = m.MockSerialTransport([bytearray(raw)], auto_ack=False)
        self.assertEqual(mock.replies, [raw])
        for bad_replies in (None, 5, True, b"abc", "abc", [5], ["x"],
                            [None], [[1]]):
            with self.assertRaises(ValueError, msg=repr(bad_replies)):
                m.MockSerialTransport(replies=bad_replies)
        for kwargs in ({"auto_ack": "yes"}, {"auto_ack": 1},
                       {"fail_write": 0}, {"fail_write": "no"}):
            with self.assertRaises(ValueError, msg=repr(kwargs)):
                m.MockSerialTransport(**kwargs)
        for bad_cmd in (True, -1, 256, 1.5, "2", None):
            with self.assertRaises(m.DeviceError, msg=repr(bad_cmd)):
                mock.read_frame(bad_cmd)
            self.assertEqual(len(mock.replies), 1)
        self.assertEqual(mock.read_frame(0x02), b"\x00")
        dry = m.DryRunTransport()
        for bad_cmd in (True, -1, 256):
            with self.assertRaises(m.DeviceError):
                dry.read_frame(bad_cmd)
        mock2 = m.MockSerialTransport()
        mock2.write(bytearray(raw))
        mock2.write(memoryview(raw))
        self.assertEqual(mock2.written, [raw, raw])
        for bad in (5, True, [1], "ab", None):
            with self.assertRaises(m.DeviceError, msg=repr(bad)):
                mock2.write(bad)

    def test_serial_timeout_bounds_and_closed_guards(self):
        for bad in (m.MAX_TIMEOUT_S + 1.0, 10 ** 400, True, 0, -1,
                    float("inf"), float("nan"), "1", None):
            with self.assertRaises(ValueError, msg=repr(bad)):
                m.SerialTransport("/nonexistent-dir-a2hid/nope", timeout=bad)
        with self.assertRaisesRegex(m.DeviceError, "cannot open"):
            m.SerialTransport("/nonexistent-dir-a2hid/nope",
                              timeout=m.MAX_TIMEOUT_S)
        master, slave = pty.openpty()
        try:
            path = os.ttyname(slave)
            transport = m.SerialTransport(path, timeout=2.0)
            try:
                for bad_cmd in (True, -1, 256, 1.5, "2", None):
                    start = time.monotonic()
                    with self.assertRaises(m.DeviceError, msg=repr(bad_cmd)):
                        transport.read_frame(bad_cmd)
                    self.assertLess(time.monotonic() - start, 1.0)
                for bad_write in (5, True, "ab", None, [1]):
                    with self.assertRaises(m.DeviceError, msg=repr(bad_write)):
                        transport.write(bad_write)
                transport.write(b"\x57\xab\x00\x01\x00\x03")
            finally:
                transport.close()
            self.assertTrue(transport.closed)
            with self.assertRaises(m.DeviceError):
                transport.write(b"\x57\xab\x00\x01\x00\x03")
            with self.assertRaises(m.DeviceError):
                transport.read_frame(0x01)
            transport.close()
        finally:
            os.close(master)
            os.close(slave)

    def test_cli_bounded_timeout_delay_and_json_errors(self):
        cases = [
            (["--json", "--dry-run", "--timeout-ms",
              str(m.MAX_TIMEOUT_MS + 1), "A"], "--timeout-ms"),
            (["--json", "--dry-run", "--timeout-ms",
              str(10 ** 400), "A"], "--timeout-ms"),
            (["--json", "--pty", "/nonexistent-dir-a2hid/nope",
              "--timeout-ms", str(10 ** 400), "A"], "--timeout-ms"),
            (["--json", "--dry-run", "--delay-ms",
              str(m.MAX_DELAY_MS + 1), "A"], "--delay-ms"),
            (["--json", "--dry-run", "--delay-ms",
              str(10 ** 400), "A"], "--delay-ms"),
        ]
        for args, needle in cases:
            r = run_cli(*args)
            self.assertEqual(r.returncode, 2, (args, r.stdout, r.stderr))
            self.assertEqual(r.stdout, "")
            self.assertNotIn("Traceback", r.stderr)
            doc = json.loads(r.stderr)
            self.assertFalse(doc["ok"])
            self.assertEqual(doc["exit_code"], 2)
            self.assertIn(needle, doc["error"])
        r = run_cli("--json", "--dry-run", "--timeout-ms",
                    str(m.MAX_TIMEOUT_MS), "--delay-ms",
                    str(m.MAX_DELAY_MS), "A")
        self.assertEqual(r.returncode, 0, r.stderr)
        doc = json.loads(r.stdout)
        self.assertEqual(doc["timeout_ms"], m.MAX_TIMEOUT_MS)
        self.assertEqual(doc["delay_ms"], m.MAX_DELAY_MS)
        self.assertEqual(doc["count"], 2)
        r = run_cli("--dry-run", "--timeout-ms",
                    str(m.MAX_TIMEOUT_MS + 1), "A")
        self.assertEqual(r.returncode, 2)
        self.assertEqual(r.stdout, "")
        self.assertIn("--timeout-ms", r.stderr)
        self.assertNotIn("Traceback", r.stderr)


class CountingIterable:
    def __init__(self, count, value):
        self.count = count
        self.value = value
        self.consumed = 0

    def __iter__(self):
        for _ in range(self.count):
            self.consumed += 1
            yield self.value


class PayloadBoundsHardeningTest(unittest.TestCase):
    """Explicit payload/input size bounds for the CH9329 host driver."""

    def test_checksum_bounds(self):
        limit = m.MAX_CHECKSUM_ITEMS
        self.assertEqual(m.checksum(b"\x00" * limit), 0)
        self.assertEqual(m.checksum([2, 3, 4]), 9)
        self.assertEqual(m.checksum(CountingIterable(3, 2)), 6)
        for bad in (bytes(limit + 1), bytearray(limit + 1),
                    memoryview(bytes(limit + 1))):
            with self.assertRaisesRegex(ValueError, "checksum data too long"):
                m.checksum(bad)
        over = CountingIterable(limit + 100, 1)
        with self.assertRaisesRegex(ValueError, "checksum data too long"):
            m.checksum(over)
        self.assertEqual(over.consumed, limit + 1)

    def test_frame_payload_and_decode_bounds(self):
        payload = b"\xff" * m.MAX_DATA
        frame = m.encode_frame(m.CMD_SEND_CUSTOM_HID_DATA, payload, addr=0xFF)
        self.assertEqual(len(frame), m.MAX_FRAME_BYTES)
        self.assertEqual(m.decode_packet(frame),
                         (0xFF, m.CMD_SEND_CUSTOM_HID_DATA, payload))
        for bad in (payload + b"\x00", bytearray(payload) + b"\x00",
                    memoryview(payload + b"\x00")):
            with self.assertRaisesRegex(ValueError, "frame data too long"):
                m.encode_frame(m.CMD_SEND_CUSTOM_HID_DATA, bad)
        huge = b"\x57\xab" + b"\x00" * (m.MAX_FRAME_BYTES - 1)
        self.assertEqual(len(huge), m.MAX_FRAME_BYTES + 1)
        for buf in (huge, bytearray(huge), memoryview(huge)):
            with self.assertRaisesRegex(m.FrameError, "frame too long"):
                m.decode_packet(buf)
        with self.assertRaisesRegex(m.FrameError, "frame too long"):
            m.decode_report_frame(huge)
        with self.assertRaisesRegex(m.DeviceError, "frame too long"):
            m.validate_reply(huge, m.CMD_SEND_KB_GENERAL_DATA)

    def test_text_and_event_bounds(self):
        for bad in (None, 5, b"A", ["A"]):
            with self.assertRaises(ValueError, msg=repr(bad)):
                m._unescape_text(bad)
        too_long = "A" * (m.MAX_TEXT_CHARS + 1)
        with self.assertRaisesRegex(ValueError, "text too long"):
            m._unescape_text(too_long)
        with self.assertRaisesRegex(ValueError, "text too long"):
            m.text_to_events(too_long)
        self.assertEqual(len(m.text_to_events("a" * m.MAX_TEXT_CHARS)),
                         m.MAX_TEXT_CHARS)
        over = CountingIterable(m.MAX_EVENTS + 10, (0, 0x04))
        with self.assertRaisesRegex(ValueError, "too many events"):
            m.events_to_frames(over)
        self.assertEqual(over.consumed, m.MAX_EVENTS + 1)
        frames = m.events_to_frames([(0, 0x04)] * m.MAX_EVENTS)
        self.assertEqual(len(frames), m.MAX_FRAMES)
        self.assertEqual(len(m.events_to_frames([(0, 0x04)])), 2)

    def test_send_frames_retry_and_frame_bounds(self):
        frame = m.encode_frame(m.CMD_GET_INFO, b"")
        mock = m.MockSerialTransport()
        over = CountingIterable(m.MAX_FRAMES + 10, frame)
        with self.assertRaisesRegex(ValueError, "too many frames"):
            m.send_frames(mock, over)
        self.assertEqual(over.consumed, m.MAX_FRAMES + 1)
        self.assertEqual(mock.written, [])
        with self.assertRaisesRegex(ValueError, "retries"):
            m.send_frames(mock, [frame], retries=m.MAX_RETRIES + 1)
        self.assertEqual(mock.written, [])
        self.assertEqual(m.send_frames(mock, [frame],
                                       retries=m.MAX_RETRIES), [frame])
        self.assertEqual(mock.written, [frame])

    def test_mock_reply_queue_bound(self):
        reply = m.encode_frame(0x82, b"\x00")
        exact = m.MockSerialTransport(replies=[reply] * m.MAX_MOCK_REPLIES)
        self.assertEqual(len(exact.replies), m.MAX_MOCK_REPLIES)
        self.assertEqual(exact.read_frame(0x02), b"\x00")
        over = CountingIterable(m.MAX_MOCK_REPLIES + 10, reply)
        with self.assertRaisesRegex(ValueError, "too many mock replies"):
            m.MockSerialTransport(replies=over)
        self.assertEqual(over.consumed, m.MAX_MOCK_REPLIES + 1)

    def test_integer_literal_and_cli_input_bounds(self):
        zero_pad = "0" * (m.MAX_INT_DIGITS + 1)
        with self.assertRaises(Exception):
            m._strict_int(zero_pad)
        self.assertEqual(m._strict_int("0" * m.MAX_INT_DIGITS), 0)
        with self.assertRaises(ValueError):
            m._parse_pair(zero_pad + ",0", "--mouse-move")
        self.assertEqual(
            m._parse_pair("0" * m.MAX_INT_DIGITS + ",12", "--mouse-move"),
            (0, 12))
        r = run_cli("--json", "--dry-run", "--delay-ms", zero_pad, "A")
        self.assertEqual(r.returncode, 2, r.stderr)
        self.assertEqual(r.stdout, "")
        self.assertNotIn("Traceback", r.stderr)
        doc = json.loads(r.stderr)
        self.assertFalse(doc["ok"])
        self.assertEqual(doc["exit_code"], 2)
        self.assertIn("--delay-ms", doc["error"])
        r = run_cli("--json", "--dry-run", "A" * (m.MAX_TEXT_CHARS + 1))
        self.assertEqual(r.returncode, 2, r.stderr)
        self.assertEqual(r.stdout, "")
        self.assertNotIn("Traceback", r.stderr)
        doc = json.loads(r.stderr)
        self.assertFalse(doc["ok"])
        self.assertEqual(doc["exit_code"], 2)
        self.assertIn("text too long", doc["error"])

    def test_serial_reply_rejects_trailing_bytes(self):
        cmd = m.CMD_SEND_KB_GENERAL_DATA
        reply = m.encode_frame((cmd | m.REPLY_OK_MASK) & 0xFF, b"\x00")
        master, slave = pty.openpty()
        try:
            transport = m.SerialTransport(os.ttyname(slave), timeout=1.0)
            try:
                os.write(master, reply + b"\x99")
                with self.assertRaisesRegex(m.DeviceError, "trailing"):
                    transport.read_frame(cmd)
            finally:
                transport.close()
        finally:
            os.close(master)
            os.close(slave)


if __name__ == "__main__":
    unittest.main(verbosity=2)
