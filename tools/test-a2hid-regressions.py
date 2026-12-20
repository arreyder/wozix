#!/usr/bin/env python3
"""Regression tests for tools/a2hid.py edges probed under A2-2418.

Covers gaps left by test-a2hid.py / test-a2hid-protocol.py /
test-a2hid-hardening.py: mouse_click_frames fail-closed button types
(including the unhashable-button TypeError leak fixed here), checksum
over generic iterables, interior-zero HID key slots, valid/invalid
\\N{...} and octal escapes plus surrogate rejection, reset-combo
exactness, already-flagged reply commands, one-shot generator inputs
for send/events/mock replies, the NUL control character, unicode-
digit rejection in strict parsers, dribbled (header-split) PTY
replies, regular-file SerialTransport EOF/closed guards, and the
matching CLI exit codes. No real serial devices are opened.
Run directly: ``python3 -I -B tools/test-a2hid-regressions.py``.
"""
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


if __name__ == "__main__":
    unittest.main(verbosity=2)
