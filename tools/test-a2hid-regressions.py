#!/usr/bin/env python3
"""Regression tests for tools/a2hid.py edges probed under A2-2418/A2-2450/A2-2479.

Covers gaps left by test-a2hid.py / test-a2hid-protocol.py /
test-a2hid-hardening.py: mouse_click_frames fail-closed button types
(including the unhashable-button TypeError leak fixed here), checksum
over generic iterables, interior-zero HID key slots, valid/invalid
\\N{...} and octal escapes plus surrogate rejection, reset-combo
exactness, already-flagged reply commands, one-shot generator inputs
for send/events/mock replies, the NUL control character, unicode-
digit rejection in strict parsers, dribbled (header-split) PTY
replies, regular-file SerialTransport EOF/closed guards, and the
matching CLI exit codes. A2-2450 adds independent checksum/frame
boundary matrices, exhaustive reply-status/report-codec boundaries,
stray-header PTY resync, and strict CLI ``--``/empty-transport/option-
abbreviation handling (including the fixed pre-scan leaks). A2-2479
adds bounded-iterable/key-prefix depth, reset-modifier type, and
NUL-path/timeout port guards. No real serial devices are opened.
Run directly: ``python3 -I -B tools/test-a2hid-regressions.py``.
"""
import json
import os
import pty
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


class MouseClickFramesTest(unittest.TestCase):
    def test_non_string_buttons_fail_closed_with_value_error(self):
        # Regression: an unhashable button used to leak TypeError from
        # the MOUSE_BUTTONS dict lookup instead of ValueError.
        for bad in (["left"], None, 1, 1.0, True, b"left", ("left",)):
            with self.assertRaises(ValueError, msg=repr(bad)):
                m.mouse_click_frames(bad)

    def test_unknown_and_case_mismatched_buttons_rejected(self):
        for bad in ("LEFT", "Left", "", "back", "left "):
            with self.assertRaises(ValueError, msg=repr(bad)):
                m.mouse_click_frames(bad)

    def test_each_button_presses_then_releases(self):
        for name, code in (("left", 1), ("right", 2), ("middle", 4)):
            frames = m.mouse_click_frames(name)
            self.assertEqual(len(frames), 2)
            self.assertEqual(m.decode_mouse_rel_frame(frames[0]),
                             (0, code, 0, 0, 0))
            self.assertEqual(m.decode_mouse_rel_frame(frames[1]),
                             (0, 0, 0, 0, 0))


class ChecksumIterableTest(unittest.TestCase):
    def test_generator_and_memoryview_inputs(self):
        self.assertEqual(m.checksum(x for x in (1, 2, 255)), 2)
        self.assertEqual(m.checksum(memoryview(b"\x01\x02")), 3)
        self.assertEqual(m.checksum(bytearray(b"\xff\xff")), 254)
        self.assertEqual(m.checksum([]), 0)

    def test_bool_and_out_of_range_items_rejected(self):
        for bad in ([True], [1, False], [256], [-1], [1.5], ["a"]):
            with self.assertRaises(ValueError, msg=repr(bad)):
                m.checksum(bad)

    def test_str_int_and_none_rejected(self):
        for bad in ("abc", 5, None, True):
            with self.assertRaises(ValueError, msg=repr(bad)):
                m.checksum(bad)


class HidReportInteriorZeroTest(unittest.TestCase):
    def test_interior_zero_key_slots_preserved(self):
        report = bytes((0, 0, 0x04, 0, 0x05, 0, 0, 0))
        self.assertEqual(m.decode_hid_report(report), (0, (0x04, 0, 0x05)))

    def test_leading_zero_key_slot_preserved(self):
        report = bytes((2, 0, 0, 0x04, 0, 0, 0, 0))
        self.assertEqual(m.decode_hid_report(report), (2, (0, 0x04)))

    def test_all_zero_report_decodes_to_no_keys(self):
        self.assertEqual(m.decode_hid_report(bytes(8)), (0, ()))


class UnescapeTextTest(unittest.TestCase):
    def test_valid_named_escape(self):
        self.assertEqual(
            m._unescape_text(r"\N{LATIN CAPITAL LETTER A}b"), "Ab")

    def test_octal_and_hex_escapes(self):
        self.assertEqual(m._unescape_text(r"\101\x42"), "AB")
        self.assertEqual(m._unescape_text(r"\x4a\x4A"), "JJ")

    def test_surrogate_and_out_of_latin1_rejected(self):
        for bad in (r"\ud800", r"\U0001F600"):
            with self.assertRaises(ValueError, msg=bad):
                m._unescape_text(bad)

    def test_named_escape_requires_braced_nonempty_name(self):
        for bad in (r"\Nabc", r"\N{}", r"\N{", r"\N"):
            with self.assertRaises(ValueError, msg=bad):
                m._unescape_text(bad)


class ResetComboExactnessTest(unittest.TestCase):
    def test_superset_modifier_is_not_the_reset_combo(self):
        self.assertFalse(m.is_reset_combo(0x49, (m.KEY_RESET,)))
        self.assertFalse(m.is_reset_combo(0x01, (m.KEY_RESET,)))
        self.assertFalse(m.is_reset_combo(0x08, (m.KEY_RESET,)))

    def test_reset_key_among_other_keys_still_refused(self):
        # Direct predicate: reset keycode anywhere in the key tuple.
        self.assertTrue(m.is_reset_combo(m.RESET_COMBO[0], (0x04, m.KEY_RESET)))
        event = (m.RESET_COMBO[0], m.KEY_RESET)
        with self.assertRaises(m.Refused):
            m.events_to_frames([event])
        self.assertEqual(
            len(m.events_to_frames([event], allow_reset_combo=True)), 2)

    def test_ctrl_reset_without_openapple_is_allowed(self):
        events = m.parse_key_name("ctrl-reset")
        self.assertEqual(len(m.events_to_frames(events)), 2)


class ValidateReplyFlaggedCommandTest(unittest.TestCase):
    def test_already_flagged_ok_command_accepted(self):
        raw = m.encode_frame(0x82, b"\x00")
        self.assertEqual(m.validate_reply(raw, 0x82), b"\x00")

    def test_already_flagged_error_command_rejected(self):
        raw = m.encode_frame(0xC2, b"\x07")
        with self.assertRaises(m.DeviceError):
            m.validate_reply(raw, 0x82)


class GeneratorInputTest(unittest.TestCase):
    def test_send_frames_accepts_one_shot_generator(self):
        frame = m.keyboard_frame(0, (0x04,))
        sent = m.send_frames(m.DryRunTransport(), iter([frame]))
        self.assertEqual(sent, [frame])

    def test_events_to_frames_accepts_generator(self):
        self.assertEqual(len(m.events_to_frames(iter([(0, 0x04)]))), 2)

    def test_mock_replies_accept_generator(self):
        mock = m.MockSerialTransport(
            replies=iter([m.encode_frame(0x82, b"\x00")]))
        self.assertEqual(mock.read_frame(0x02), b"\x00")

    def test_hid_report_rejects_seven_keys_from_generator(self):
        with self.assertRaises(ValueError):
            m.hid_report(0, (x for x in range(7)))

    def test_encode_frame_rejects_65_bytes_from_generator(self):
        with self.assertRaises(ValueError):
            m.encode_frame(0x02, (x for x in range(65)))


class KeyNameAndControlTest(unittest.TestCase):
    def test_nul_character_is_ctrl_space(self):
        self.assertEqual(m.char_to_events("\x00"), [(1, 0x2C)])

    def test_uppercase_and_padded_key_names(self):
        self.assertEqual(m.parse_key_name("CTRL-C"), [(1, 0x06)])
        self.assertEqual(m.parse_key_name("  ctrl-c  "), [(1, 0x06)])
        self.assertEqual(m.parse_key_name("F1"), [(0, 0x3A)])

    def test_empty_openapple_suffix_and_zero_padded_fkey_rejected(self):
        for bad in ("openapple-", "f01", "ctrl-enter"):
            with self.assertRaises(ValueError, msg=bad):
                m.parse_key_name(bad)

    def test_unicode_digits_rejected_by_strict_parsers(self):
        with self.assertRaises(Exception):
            m._strict_int("١٢")
        with self.assertRaises(ValueError):
            m._parse_pair("١,2", "--mouse-move")


class DribbledReplyPtyTest(unittest.TestCase):
    def test_reply_split_byte_by_byte_including_header(self):
        master, slave = pty.openpty()
        slave_name = os.ttyname(slave)

        def responder():
            buf = b""
            try:
                while len(buf) < 6:
                    chunk = os.read(master, 64)
                    if not chunk:
                        return
                    buf += chunk
                cmd, _ = m.decode_frame(buf)
                reply = m.encode_frame((cmd | 0x80) & 0xFF, b"\x00")
                for i in range(len(reply)):
                    os.write(master, reply[i:i + 1])
                    time.sleep(0.01)
            except OSError:
                return

        thread = threading.Thread(target=responder, daemon=True)
        thread.start()
        transport = m.SerialTransport(slave_name, timeout=5.0)
        try:
            transport.write(m.keyboard_frame(0, (0x04,)))
            self.assertEqual(transport.read_frame(0x02), b"\x00")
        finally:
            transport.close()
            thread.join(timeout=2)
            os.close(master)
            os.close(slave)


class RegularFileSerialTransportTest(unittest.TestCase):
    def test_eof_read_and_closed_guards(self):
        path = os.path.join("/tmp", f"a2hid-reg-{os.getpid()}.bin")
        with open(path, "wb"):
            pass
        try:
            transport = m.SerialTransport(path, timeout=0.5)
            with self.assertRaises(m.DeviceError):
                transport.read_frame(0x02)  # immediate EOF
            transport.write(m.encode_frame(0x82, b"\x00"))
            transport.close()
            transport.close()  # idempotent
            with self.assertRaises(m.DeviceError):
                transport.write(b"\x00")
            with self.assertRaises(m.DeviceError):
                transport.read_frame(0x02)
        finally:
            if os.path.exists(path):
                os.unlink(path)

    def test_huge_timeout_rejected_before_open(self):
        with self.assertRaises(ValueError):
            m.SerialTransport("/nonexistent-a2hid-path", timeout=10 ** 400)


class CliRegressionTest(unittest.TestCase):
    def test_named_and_octal_escapes_type_the_letter(self):
        for text in (r"\N{LATIN CAPITAL LETTER A}", r"\101"):
            result = run_cli("--dry-run", text)
            self.assertEqual(result.returncode, 0, result.stderr)
            frames = result.stdout.strip().splitlines()
            self.assertEqual(len(frames), 2)

    def test_surrogate_escape_exits_2(self):
        result = run_cli("--dry-run", r"\ud800")
        self.assertEqual(result.returncode, 2)

    def test_strict_int_and_pair_cli_errors_exit_2(self):
        for args in (("--mouse-wheel", "1_0"), ("--mouse-move=1.5,0"),
                     ("--mouse-abs=-1,0"), ("--mouse-move=١,2",)):
            result = run_cli("--dry-run", *args)
            self.assertEqual(result.returncode, 2, (args, result.stdout))

    def test_nothing_to_send_json_error(self):
        result = run_cli("--json", "--dry-run")
        self.assertEqual(result.returncode, 2)
        self.assertIn('"nothing to send"', result.stderr)


class A2_2450FramingAndChecksumTest(unittest.TestCase):
    """Independent checksum/framing matrices and strict decoder edges."""

    def test_checksum_independent_oracle_and_iterable_types(self):
        self.assertEqual(sum(range(256)) & 0xFF, 0x80)
        for data in (bytes(range(256)), bytearray(range(256)),
                     memoryview(bytes(range(256))), list(range(256)),
                     tuple(range(256)), range(256),
                     (b for b in range(256))):
            self.assertEqual(m.checksum(data), 0x80, type(data).__name__)
        self.assertEqual(m.checksum(b"\xff" * 17), (0xFF * 17) & 0xFF)
        self.assertEqual(m.checksum([0xFF] * 256), 0)
        self.assertEqual(m.checksum(b""), 0)
        self.assertEqual(m.checksum(memoryview(b"").cast("B")), 0)
        for bad in ("", "ab", 0, 1, True, False, None, 1.5,
                    [True], [False], [256], [-1], ["1"], [None]):
            with self.assertRaises(ValueError, msg=repr(bad)):
                m.checksum(bad)

    def test_frame_roundtrip_boundary_matrix_independent_checksum(self):
        addrs = (0, 1, 0x7F, 0x80, 0xFE, 0xFF)
        cmds = (0, 1, 2, 3, 4, 5, 6, 0x7F, 0x80, 0xFF)
        lengths = (0, 1, 2, 63, 64)
        checked = 0
        for addr in addrs:
            for cmd in cmds:
                for length in lengths:
                    payload = bytes(
                        (addr * 17 + cmd * 29 + i * 53) & 0xFF
                        for i in range(length))
                    raw = m.encode_frame(cmd, payload, addr=addr)
                    body = b"\x57\xab" + bytes((addr, cmd, length)) + payload
                    expected = body + bytes((sum(body) & 0xFF,))
                    self.assertEqual(raw, expected, (addr, cmd, length))
                    self.assertEqual(m.decode_packet(raw),
                                     (addr, cmd, payload))
                    self.assertEqual(m.decode_frame(raw),
                                     (cmd, payload))
                    self.assertEqual(m.decode_frame(raw, expected_addr=addr),
                                     (cmd, payload))
                    checked += 1
        self.assertEqual(checked, len(addrs) * len(cmds) * len(lengths))
        # Max-byte frame wrap: checksum must stay the low byte of the sum.
        max_frame = m.encode_frame(0xFF, b"\xff" * 64, addr=0xFF)
        self.assertEqual(len(max_frame), 70)
        self.assertEqual(max_frame[:5], b"\x57\xab\xff\xff\x40")
        self.assertEqual(max_frame[-1], sum(max_frame[:-1]) & 0xFF)
        self.assertEqual(m.decode_packet(bytearray(max_frame)),
                         (0xFF, 0xFF, b"\xff" * 64))
        self.assertEqual(m.decode_packet(memoryview(max_frame)),
                         (0xFF, 0xFF, b"\xff" * 64))

    def test_decode_rejects_length_header_checksum_and_type_faults(self):
        payload = b"\x00\xff"
        raw = m.encode_frame(0x02, payload)
        self.assertEqual(m.decode_packet(bytearray(raw)), (0, 2, payload))
        self.assertEqual(m.decode_packet(memoryview(raw)), (0, 2, payload))
        faults = []
        for index, value in ((0, 0x56), (1, 0xAA)):
            bad = bytearray(raw)
            bad[index] = value
            faults.append(bytes(bad))
        for declared in (0, 1, 3, 4, 64, 65, 0xFF):
            body = b"\x57\xab\x00\x02" + bytes((declared,)) + payload
            faults.append(body + bytes((sum(body) & 0xFF,)))
        faults.extend([raw[:-1] + bytes(((raw[-1] + 1) & 0xFF,)),
                       raw[:-1] + bytes(((raw[-1] - 1) & 0xFF,)),
                       raw + b"\x00", raw[:-1], b"\x57\xab\x00\x01"])
        for bad in faults:
            with self.assertRaises(m.FrameError, msg=bad.hex()):
                m.decode_packet(bad)
        for bad in (None, 6, "57ab", list(raw), tuple(raw)):
            for fn in (m.decode_packet, m.decode_frames,
                       m.decode_keyboard_frame, m.decode_report_frame):
                with self.assertRaises(m.FrameError, msg=(fn.__name__, repr(bad))):
                    fn(bad)

    def test_decode_frames_byte_like_empty_and_tail_boundaries(self):
        get = m.encode_frame(m.CMD_GET_INFO, b"")
        maxf = m.encode_frame(m.CMD_SEND_CUSTOM_HID_DATA, bytes(range(64)),
                              addr=0xFF)
        want = [(0, 1, b""), (0, 1, b""),
                (0xFF, 0x06, bytes(range(64)))]
        stream = get + get + maxf
        for buf in (stream, bytearray(stream), memoryview(stream)):
            self.assertEqual(m.decode_frames(buf), want)
        for empty in (b"", bytearray(), memoryview(b"")):
            self.assertEqual(m.decode_frames(empty), [])
        for count in range(1, 6):
            with self.assertRaises(m.FrameError, msg=count):
                m.decode_frames(get + b"\x00" * count)
        bad_header = b"\x56\xab" + get[2:]
        bad_checksum = get[:-1] + b"\x00"
        for bad in (get + maxf[:-1], get + bad_header, get + bad_checksum):
            with self.assertRaises(m.FrameError):
                m.decode_frames(bad)

    def test_report_codec_boundary_matrix_and_dispatch_errors(self):
        modifier_values = (0, 1, 0x7F, 0x80, 0xFE, 0xFF)
        key_sets = ((), (0x04,), (4, 0, 5), (1, 2, 3, 4, 5, 6))
        for modifier in modifier_values:
            for keys in key_sets:
                report = m.hid_report(modifier, keys)
                self.assertEqual(m.decode_hid_report(report),
                                 (modifier, tuple(keys)))
                frame = m.keyboard_frame(modifier, keys)
                self.assertEqual(m.decode_keyboard_frame(frame),
                                 (0, modifier, tuple(keys)))
                self.assertEqual(m.decode_report_frame(frame),
                                 (0, m.CMD_SEND_KB_GENERAL_DATA,
                                  (modifier, tuple(keys))))
        rel_vectors = ((0, 0, 0), (-128, -128, -128), (127, 127, 127),
                       (-128, 127, -128), (127, -128, 127),
                       (-1, 1, -1))
        for buttons in range(8):
            for dx, dy, wheel in rel_vectors:
                report = m.mouse_rel_report(buttons, dx, dy, wheel)
                self.assertEqual(report[0], m.MOUSE_REL_REPORT_ID)
                self.assertEqual(len(report), m.MOUSE_REL_DATA_LEN)
                self.assertEqual(m.decode_mouse_rel_report(report),
                                 (buttons, dx, dy, wheel))
                frame = m.mouse_rel_frame(buttons, dx, dy, wheel)
                self.assertEqual(m.decode_mouse_rel_frame(frame),
                                 (0, buttons, dx, dy, wheel))
                self.assertEqual(m.decode_report_frame(frame),
                                 (0, m.CMD_SEND_MS_REL_DATA,
                                  (buttons, dx, dy, wheel)))
        abs_vectors = ((0, 0), (1, 1), (255, 256), (256, 255),
                       (4094, 4095), (4095, 4094), (4095, 4095),
                       (0, 4095), (4095, 0))
        for buttons in (0, 1, 2, 4, 7):
            for x, y in abs_vectors:
                for wheel in (-128, 0, 127):
                    report = m.mouse_abs_report(buttons, x, y, wheel)
                    self.assertEqual(report[0], m.MOUSE_ABS_REPORT_ID)
                    self.assertEqual(len(report), m.MOUSE_ABS_DATA_LEN)
                    self.assertEqual(report[2:6], bytes((
                        x & 0xFF, x >> 8, y & 0xFF, y >> 8)))
                    self.assertEqual(m.decode_mouse_abs_report(report),
                                     (buttons, x, y, wheel))
                    frame = m.mouse_abs_frame(buttons, x, y, wheel)
                    self.assertEqual(m.decode_mouse_abs_frame(frame),
                                     (0, buttons, x, y, wheel))
                    self.assertEqual(m.decode_report_frame(frame),
                                     (0, m.CMD_SEND_MS_ABS_DATA,
                                      (buttons, x, y, wheel)))
        for cmd, data in ((m.CMD_GET_INFO, b""),
                          (m.CMD_SEND_KB_MEDIA_DATA, b"\xe9\x00"),
                          (m.CMD_SEND_CUSTOM_HID_DATA, b"\x00")):
            with self.assertRaises(m.FrameError, msg=hex(cmd)):
                m.decode_report_frame(m.encode_frame(cmd, data))
        bad_reports = (
            bytes((0, 1, 0, 0, 0, 0, 0, 0)),       # reserved byte nonzero
            bytes((0, 0, 4, 0, 0, 0, 0)),           # keyboard too short
            bytes((2, 0, 0, 0, 0, 0, 0)),           # relative id wrong
            bytes((1, 8, 0, 0, 0)),                 # relative buttons too high
            bytes((2, 0, 0, 0x10, 0, 0, 0)),        # abs x=4096
            bytes((2, 0, 0, 0, 0, 0x10, 0)),        # abs y=4096
            bytes((2, 0, 0, 0, 0, 0)),              # abs too short
        )
        for report in (bad_reports[0], bad_reports[1]):
            with self.assertRaises(m.FrameError):
                m.decode_hid_report(report)
        for report in (bad_reports[2], bad_reports[3]):
            with self.assertRaises(m.FrameError):
                m.decode_mouse_rel_report(report)
        for report in bad_reports[4:]:
            with self.assertRaises(m.FrameError):
                m.decode_mouse_abs_report(report)

    def test_validate_reply_status_matrix(self):
        for cmd in (0x01, 0x02, 0x03, 0x04, 0x05, 0x06):
            ok = m.encode_frame((cmd | m.REPLY_OK_MASK) & 0xFF, b"\x00")
            self.assertEqual(m.validate_reply(ok, cmd), b"\x00")
        for status in range(1, 256):
            raw = m.encode_frame(0x82, bytes((status,)))
            with self.assertRaisesRegex(m.DeviceError,
                                        f"status 0x{status:02x}"):
                m.validate_reply(raw, 0x02)
        for status in range(256):
            raw = m.encode_frame(0xC2, bytes((status,)))
            with self.assertRaisesRegex(m.DeviceError,
                                        f"status 0x{status:02x}"):
                m.validate_reply(raw, 0x02)
        for raw in (m.encode_frame(0xC2, b""),
                    m.encode_frame(0xC2, b"\x00\x00"),
                    m.encode_frame(0x82, b""),
                    m.encode_frame(0x82, b"\x00\x00"),
                    m.encode_frame(0x82, b"\x00", addr=0x01)):
            with self.assertRaises(m.DeviceError):
                m.validate_reply(raw, 0x02)


class A2_2450SerialReplyEdgeTest(unittest.TestCase):
    def test_stray_header_byte_before_valid_reply_is_resynced(self):
        cmd = m.CMD_SEND_KB_GENERAL_DATA
        good = m.encode_frame((cmd | m.REPLY_OK_MASK) & 0xFF, b"\x00")
        master, slave = pty.openpty()
        try:
            transport = m.SerialTransport(os.ttyname(slave), timeout=1.0)
            try:
                # A trailing 0x57 before the real 57 AB header must not
                # poison the header search or drop the valid reply.
                os.write(master, b"\x00\x57" + good)
                self.assertEqual(transport.read_frame(cmd), b"\x00")
            finally:
                transport.close()
        finally:
            os.close(master)
            os.close(slave)


class A2_2450CliOptionTest(unittest.TestCase):
    def test_double_dash_stops_json_and_mock_option_scan(self):
        literal_json = [f.hex() for f in
                        m.events_to_frames(m.text_to_events("--json"))]
        literal_mock = [f.hex() for f in
                        m.events_to_frames(m.text_to_events("--mock"))]
        r = run_cli("--dry-run", "--", "--json")
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(r.stderr, "")
        self.assertFalse(r.stdout.lstrip().startswith("{"))
        self.assertEqual(r.stdout.strip().splitlines(), literal_json)
        r = run_cli("--json", "--dry-run", "--", "--json")
        self.assertEqual(r.returncode, 0, r.stderr)
        doc = json.loads(r.stdout)
        self.assertEqual(doc["frames_hex"], literal_json)
        self.assertNotIn("mock", doc)
        r = run_cli("--json", "--dry-run", "--", "--mock")
        self.assertEqual(r.returncode, 0, r.stderr)
        doc = json.loads(r.stdout)
        self.assertEqual(doc["frames_hex"], literal_mock)
        self.assertNotIn("mock", doc)
        r = run_cli("--dry-run", "--mock", "--", "--json")
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertFalse(r.stdout.lstrip().startswith("{"))
        self.assertEqual(r.stdout.strip().splitlines(), literal_json)

    def test_abbreviated_options_rejected_strictly(self):
        for args in (("--dry-run", "--js", "Hi"),
                     ("--dry-run", "--dev", "/x", "Hi"),
                     ("--dry-run", "--dry", "Hi"),
                     ("--dry-run", "--time", "100", "Hi")):
            r = run_cli(*args)
            self.assertEqual(r.returncode, 2, (args, r.stderr))
            self.assertEqual(r.stdout, "", args)
            self.assertNotIn("Traceback", r.stderr)
        r = run_cli("--json", "--js", "Hi")
        self.assertEqual(r.returncode, 2, r.stderr)
        self.assertEqual(r.stdout, "")
        doc = json.loads(r.stderr)
        self.assertEqual(doc["exit_code"], 2)
        self.assertFalse(doc["ok"])

    def test_empty_device_and_pty_values_are_explicit_transports(self):
        for args in (("--dry-run", "--device", "", "Hi"),
                     ("--dry-run", "--pty", "", "Hi")):
            r = run_cli(*args)
            self.assertEqual(r.returncode, 2, (args, r.stderr))
            self.assertEqual(r.stdout, "", args)
            self.assertIn("mutually exclusive", r.stderr)
            doc_args = ("--json",) + args
            rj = run_cli(*doc_args)
            self.assertEqual(rj.returncode, 2, (doc_args, rj.stderr))
            self.assertEqual(rj.stdout, "", doc_args)
            doc = json.loads(rj.stderr)
            self.assertEqual(doc["exit_code"], 2)
            self.assertIn("mutually exclusive", doc["error"])
        r = run_cli("--device", "", "--pty", "", "Hi")
        self.assertEqual(r.returncode, 2, r.stderr)
        self.assertIn("mutually exclusive", r.stderr)
        for flag in ("--device", "--pty"):
            r = run_cli(flag, "", "Hi")
            self.assertEqual(r.returncode, 3, (flag, r.stderr))
            self.assertEqual(r.stdout, "")
            self.assertIn("a2hid: cannot open", r.stderr)
            rj = run_cli("--json", flag, "", "Hi")
            self.assertEqual(rj.returncode, 3, (flag, rj.stderr))
            self.assertEqual(rj.stdout, "")
            doc = json.loads(rj.stderr)
            self.assertEqual(doc["exit_code"], 3)
            self.assertIn("cannot open", doc["error"])

    def test_json_option_after_positional_text_before_separator(self):
        plain = run_cli("--dry-run", "Hi")
        self.assertEqual(plain.returncode, 0, plain.stderr)
        r = run_cli("--dry-run", "Hi", "--json")
        self.assertEqual(r.returncode, 0, r.stderr)
        doc = json.loads(r.stdout)
        self.assertEqual(doc["frames_hex"], plain.stdout.strip().splitlines())


class A2_2479BoundedHardeningTest(unittest.TestCase):
    """A2-2479: iterative key prefixes, bounded iterables and reset guards."""

    def test_deep_modifier_prefixes_are_iterative_and_do_not_recurse(self):
        depth = 1500
        self.assertEqual(
            m.parse_key_name("openapple-" * depth + "A"),
            [(m.MOD_LGUI | m.MOD_LSHIFT, m.KEY_A)])
        mixed = "openapple-solidapple-" * 800 + "ctrl-z"
        self.assertEqual(
            m.parse_key_name(mixed),
            [(m.MOD_LGUI | m.MOD_RGUI | m.MOD_LCTRL, m.KEY_Z)])
        for bad in ("openapple-" * 1200, "openapple-" * 1200 + "bogus"):
            with self.assertRaises(ValueError, msg=repr(bad[:34])):
                m.parse_key_name(bad)

    def test_cli_deep_prefixed_key_json_envelope(self):
        key = "openapple-" * 1500 + "A"
        r = run_cli("--json", "--dry-run", "--key", key)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(r.stderr, "")
        doc = json.loads(r.stdout)
        self.assertEqual(doc["count"], 2)
        frames = [bytes.fromhex(x) for x in doc["frames_hex"]]
        self.assertEqual(m.decode_keyboard_frame(frames[0]),
                         (0, m.MOD_LGUI | m.MOD_LSHIFT, (m.KEY_A,)))
        self.assertEqual(m.decode_keyboard_frame(frames[1]), (0, 0, ()))
        bad_key = "openapple-" * 1500 + "bogus"
        rb = run_cli("--json", "--dry-run", "--key", bad_key)
        self.assertEqual(rb.returncode, 2, rb.stderr)
        self.assertEqual(rb.stdout, "")
        self.assertNotIn("Traceback", rb.stderr)
        doc = json.loads(rb.stderr)
        self.assertFalse(doc["ok"])
        self.assertEqual(doc["exit_code"], 2)
        self.assertIn("unknown key name", doc["error"])

    def test_encode_frame_bounds_iterable_before_materializing(self):
        class CountingKeys:
            def __init__(self, count):
                self.count = count
                self.consumed = 0

            def __iter__(self):
                for _ in range(self.count):
                    self.consumed += 1
                    yield 0x04

        over = CountingKeys(100000)
        with self.assertRaisesRegex(ValueError, "too long"):
            m.encode_frame(m.CMD_SEND_KB_GENERAL_DATA, over)
        self.assertEqual(over.consumed, m.MAX_DATA + 1)
        exact = CountingKeys(m.MAX_DATA)
        frame = m.encode_frame(m.CMD_SEND_CUSTOM_HID_DATA, exact)
        self.assertEqual(exact.consumed, m.MAX_DATA)
        self.assertEqual(m.decode_packet(frame),
                         (0, m.CMD_SEND_CUSTOM_HID_DATA, b"\x04" * m.MAX_DATA))
        with self.assertRaisesRegex(ValueError, "65 bytes"):
            m.encode_frame(m.CMD_SEND_CUSTOM_HID_DATA, [0x04] * 65)

    def test_hid_report_bounds_iterable_before_materializing(self):
        class CountingKeys:
            def __init__(self, count):
                self.count = count
                self.consumed = 0

            def __iter__(self):
                for _ in range(self.count):
                    self.consumed += 1
                    yield 0x04

        over = CountingKeys(100000)
        with self.assertRaisesRegex(ValueError, "at most 6 keys"):
            m.hid_report(0, over)
        self.assertEqual(over.consumed, 7)
        exact = CountingKeys(6)
        self.assertEqual(m.hid_report(0, exact),
                         bytes((0, 0, 4, 4, 4, 4, 4, 4)))
        self.assertEqual(exact.consumed, 6)
        with self.assertRaisesRegex(ValueError, "at most 6 keys"):
            m.hid_report(0, (4, 4, 4, 4, 4, 4, 4))

    def test_events_validate_modifier_and_key_before_reset_guard(self):
        bad_events = (
            (9.0, m.KEY_RESET),
            (9, float(m.KEY_RESET)),
            (True, m.KEY_A),
            (m.MOD_LCTRL, True),
            (256, m.KEY_A),
            (-1, m.KEY_A),
            (m.MOD_LCTRL, 256),
        )
        for event in bad_events:
            with self.assertRaises(ValueError, msg=repr(event)):
                m.events_to_frames([event])
        event = (m.RESET_COMBO[0], m.KEY_RESET)
        with self.assertRaises(m.Refused):
            m.events_to_frames([event])
        self.assertEqual(len(m.events_to_frames([event], allow_reset_combo=True)), 2)

    def test_serial_port_nul_and_timeout_guards_remain_fail_closed(self):
        for bad_path in ("", "\x00", "bad\x00path", None, 0, 123, 1.5, [], object()):
            with self.assertRaises(m.DeviceError, msg=repr(bad_path)):
                m.SerialTransport(bad_path, timeout=0.1)
        for bad_timeout in (0, -0.1, True, False, "1", None, float("nan"),
                            float("inf"), m.MAX_TIMEOUT_S + 0.001, 10 ** 400):
            with self.assertRaises(ValueError, msg=repr(bad_timeout)):
                m.SerialTransport("\x00", timeout=bad_timeout)


if __name__ == "__main__":
    unittest.main(verbosity=2)
