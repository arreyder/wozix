#!/usr/bin/env python3
"""Host unit tests for tools/mbplayd.py (A2-2160)."""
from __future__ import annotations

import os
import struct
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import mbplayd as mb  # noqa: E402

TOOL = os.path.join(os.path.dirname(os.path.abspath(__file__)), "mbplayd.py")


def W(chip, reg, val):
    return mb.WriteOp(chip, reg, val)


def T(count):
    return mb.TickOp(count)


def R(chip):
    return mb.ResetOp(chip)


def header(magic=mb.MAGIC, version=mb.VERSION, flags=0, tick_hz=mb.TICK_HZ,
           count=0, r0=0, r1=0, r2=0):
    return struct.pack("<4sBBHHHHH", magic, version, flags, tick_hz,
                       count, r0, r1, r2)


def record(op, a=0, b=0, c=0):
    return struct.pack("<BBBB", op, a, b, c)


class EncodeParseTests(unittest.TestCase):
    def test_header_record_encoding_and_roundtrip(self):
        ops = [W(0, 7, 0x3E), T(15), W(1, 15, 0xFF), R(1)]
        data = mb.encode_stream(ops)
        self.assertEqual(len(data), mb.HEADER_SIZE + 4 * mb.RECORD_SIZE)
        self.assertEqual(
            data[:16],
            b"MBP1" + bytes([1, 0]) + struct.pack("<HHHHH", 60, 4, 0, 0, 0))
        self.assertEqual(data[16:20], bytes([0x01, 0, 7, 0x3E]))
        self.assertEqual(data[20:24], bytes([0x02, 15, 0, 0]))
        self.assertEqual(data[24:28], bytes([0x01, 1, 15, 0xFF]))
        self.assertEqual(data[28:32], bytes([0x03, 1, 0, 0]))
        stream = mb.parse_stream(data)
        self.assertEqual(stream.ops, tuple(ops))
        self.assertEqual(stream.total_ticks, 15)
        self.assertEqual(mb.encode_stream(stream.ops), data)
        self.assertEqual(mb.encode_stream(bytearray_ops(ops)), data)

    def test_empty_stream_and_64k_limits(self):
        empty = mb.encode_stream([])
        self.assertEqual(len(empty), mb.HEADER_SIZE)
        self.assertEqual(mb.parse_stream(empty), mb.Stream((), 0))
        res = mb.render(empty)
        self.assertEqual(res.events, ())
        self.assertEqual(res.final_tick, 0)
        self.assertEqual(res.registers, ((0,) * 16, (0,) * 16))
        self.assertEqual(mb.render_text(res), "t=00000 END ticks=0\n")
        max_ops = [T(1)] * mb.MAX_EVENTS
        max_data = mb.encode_stream(max_ops)
        self.assertEqual(len(max_data), mb.MAX_STREAM_BYTES)
        self.assertEqual(len(max_data), 65536)
        stream = mb.parse_stream(max_data)
        self.assertEqual(len(stream.ops), mb.MAX_EVENTS)
        self.assertEqual(stream.total_ticks, mb.MAX_EVENTS)
        with self.assertRaises(mb.MbplayError):
            mb.encode_stream(max_ops + [T(1)])
        self.assertEqual(mb.render(stream).final_tick, mb.MAX_EVENTS)
        # One maximum-length tick is legal; cumulative ticks are capped.
        one = mb.render(mb.encode_stream([T(mb.MAX_TICKS)]))
        self.assertEqual(one.final_tick, 65535)
        with self.assertRaises(mb.MbplayError) as cm:
            mb.encode_stream([T(mb.MAX_TICKS), T(1)])
        self.assertIn("total ticks", str(cm.exception))
        for bad in (T(0), T(mb.MAX_TICKS + 1)):
            with self.assertRaises(mb.MbplayError):
                mb.encode_stream([bad])

    def test_encode_rejects_invalid_ops(self):
        bad_ops = [
            W(2, 0, 0), W(-1, 0, 0), W(True, 0, 0), W(0, 16, 0),
            W(0, -1, 0), W(0, 0, 256), W(0, 0, -1), W(0, 0, "x"),
            R(2), R(True), T(0), T(65536), T(False), "not-an-op", None,
        ]
        for op in bad_ops:
            with self.assertRaises(mb.MbplayError, msg=repr(op)):
                mb.encode_stream([op])
        with self.assertRaises(mb.MbplayError) as cm:
            mb.encode_stream([W(0, 0, 0), T(1), W(0, 0, 1), "bad"])
        self.assertIn("record 3", str(cm.exception))


def bytearray_ops(ops):
    # Generators/other iterables are accepted by encode_stream too.
    for op in ops:
        yield op


class ParseErrorTests(unittest.TestCase):
    def expect_bad(self, data, needle, label=""):
        with self.assertRaises(mb.MbplayError, msg=label) as cm:
            mb.parse_stream(data)
        self.assertIn(needle, str(cm.exception), msg=label)

    def test_bad_header_and_size(self):
        good = mb.encode_stream([W(0, 7, 0x3E)])
        self.expect_bad(b"", "truncated", "empty")
        self.expect_bad(good[:15], "truncated", "short header")
        self.expect_bad(biters(good, 0, b"MBPX"), "magic", "bad magic")
        self.expect_bad(biter(good, 4, 2), "version", "bad version")
        self.expect_bad(biter(good, 5, 1), "flags", "bad flags")
        self.expect_bad(biter(good, 6, 59), "tick rate", "bad tick hz")
        for off in (10, 12, 14):
            self.expect_bad(biter(good, off, 1), "reserved header",
                            f"reserved {off}")
        self.expect_bad(good[:-1], "truncated", "short payload")
        self.expect_bad(good + b"\x00", "trailing bytes", "trailing")
        self.expect_bad(b"X" * (mb.MAX_STREAM_BYTES + 1),
                        "exceeds 65536-byte buffer", "oversize")
        self.expect_bad(header(count=mb.MAX_EVENTS + 1),
                        "exceeds 16380", "too many events")
        self.expect_bad(good + b"\x00" * (mb.MAX_STREAM_BYTES - len(good) + 1),
                        "exceeds 65536-byte buffer", "oversize trailing")
        self.expect_bad("not-bytes", "stream must be bytes", "type")

    def test_bad_records(self):
        cases = [
            (header(count=1) + record(0x00), "unknown opcode", "op 00"),
            (header(count=1) + record(0x04), "unknown opcode", "op 04"),
            (header(count=1) + record(0xFF), "unknown opcode", "op ff"),
            (header(count=1) + record(0x01, 2, 0, 0),
             "chip 2 out of range", "write chip"),
            (header(count=1) + record(0x01, 0, 16, 0),
             "register 16 out of range", "write reg"),
            (header(count=1) + record(0x02, 0, 0, 0),
             "tick count must be >= 1", "tick zero"),
            (header(count=1) + record(0x02, 1, 0, 1),
             "nonzero reserved byte", "tick reserved"),
            (header(count=1) + record(0x03, 2, 0, 0),
             "chip 2 out of range", "reset chip"),
            (header(count=1) + record(0x03, 0, 1, 0),
             "nonzero reserved bytes", "reset reserved b"),
            (header(count=1) + record(0x03, 0, 0, 1),
             "nonzero reserved bytes", "reset reserved c"),
            (header(count=2) + record(0x02, 0xFF, 0xFF, 0)
             + record(0x02, 1, 0, 0),
             "record 1: total ticks exceed 65535", "tick overflow"),
        ]
        for data, needle, label in cases:
            with self.subTest(label=label):
                self.expect_bad(data, needle, label)
        # Max single tick followed by a write is valid at tick 65535.
        edge = header(count=2) + record(0x02, 0xFF, 0xFF, 0) \
            + record(0x01, 0, 0, 0xAA)
        stream = mb.parse_stream(edge)
        self.assertEqual(stream.total_ticks, 65535)
        self.assertEqual(mb.render(stream).events,
                         (mb.TimelineEvent(65535, "write", 0, 0, 0xAA),))


def biter(data, offset, value):
    buf = bytearray(data)
    buf[offset] = value
    return bytes(buf)


def biters(data, offset, replacement):
    return data[:offset] + replacement + data[offset + len(replacement):]


class RenderTests(unittest.TestCase):
    def test_scheduler_same_tick_order_reset_and_registers(self):
        ops = [W(0, 7, 0x3E), T(2), W(0, 8, 12), W(1, 0, 0x4D),
               T(3), R(0), W(0, 8, 0)]
        data = mb.encode_stream(ops)
        res = mb.render(data)
        self.assertEqual(res.stream, mb.parse_stream(data))
        self.assertEqual(res.final_tick, 5)
        self.assertEqual(res.events, (
            mb.TimelineEvent(0, "write", 0, 7, 0x3E),
            mb.TimelineEvent(2, "write", 0, 8, 12),
            mb.TimelineEvent(2, "write", 1, 0, 0x4D),
            mb.TimelineEvent(5, "reset", 0),
            mb.TimelineEvent(5, "write", 0, 8, 0),
        ))
        self.assertEqual(res.registers[0], (0,) * 16)
        self.assertEqual(res.registers[1], (0x4D,) + (0,) * 15)
        self.assertEqual(mb.render(res.stream), res)
        expected = (
            "t=00000 WRITE chip=0 reg=0x07 val=0x3E\n"
            "t=00002 WRITE chip=0 reg=0x08 val=0x0C\n"
            "t=00002 WRITE chip=1 reg=0x00 val=0x4D\n"
            "t=00005 RESET chip=0\n"
            "t=00005 WRITE chip=0 reg=0x08 val=0x00\n"
            "t=00005 END ticks=5\n"
        )
        self.assertEqual(mb.render_text(res), expected)
        self.assertEqual(mb.render_text(data), expected)
        self.assertEqual(mb.render_text(res.stream), expected)

    def test_reset_clears_only_selected_chip_all_registers(self):
        ops = [W(0, r, r + 1) for r in range(16)]
        ops += [W(1, r, 0x80 + r) for r in range(16)]
        ops += [R(0)]
        res = mb.render(mb.encode_stream(ops))
        self.assertEqual(res.registers[0], (0,) * 16)
        self.assertEqual(res.registers[1], tuple(0x80 + r for r in range(16)))
        ops += [T(1), R(1), W(1, 15, 0x7F)]
        res2 = mb.render(mb.encode_stream(ops))
        self.assertEqual(res2.final_tick, 1)
        self.assertEqual(res2.registers[0], (0,) * 16)
        self.assertEqual(res2.registers[1], (0,) * 15 + (0x7F,))
        self.assertEqual(res2.events[-3:], (
            mb.TimelineEvent(0, "reset", 0),
            mb.TimelineEvent(1, "reset", 1),
            mb.TimelineEvent(1, "write", 1, 15, 0x7F),
        ))

    def test_chime_style_180_tick_stream(self):
        def period(p):
            return [W(0, 0, p & 0xFF), W(0, 1, (p >> 8) & 0xFF)]

        def note(p, ticks):
            return period(p) + [T(ticks)]

        ops = [R(0), W(0, 7, 0x3E), W(0, 9, 0), W(0, 10, 0), W(0, 8, 12)]
        ops += note(77, 15) + note(97, 15) + note(77, 15)
        ops += period(69) + [T(10)]
        for p in (69, 67, 65, 63, 61):
            ops += period(p) + [T(1)]
        ops += note(61, 15)
        ops += period(61)
        for p in (61, 63, 65, 67, 69):
            ops += period(p) + [T(1)]
        ops += note(69, 10) + note(77, 15) + note(92, 15)
        ops += period(103)
        for vol in range(12, 0, -1):
            ops += [W(0, 8, vol), T(5)]
        ops += [W(0, 8, 0), W(0, 7, 0x3F), R(0)]
        data = mb.encode_stream(ops)
        res = mb.render(data)
        self.assertEqual(res.final_tick, 180)
        self.assertEqual(res.stream.total_ticks, 180)
        self.assertEqual(res.events[0], mb.TimelineEvent(0, "reset", 0))
        self.assertEqual(res.events[1], mb.TimelineEvent(0, "write", 0, 7, 0x3E))
        self.assertIn(mb.TimelineEvent(15, "write", 0, 0, 97), res.events)
        self.assertEqual(res.events[-3:], (
            mb.TimelineEvent(180, "write", 0, 8, 0),
            mb.TimelineEvent(180, "write", 0, 7, 0x3F),
            mb.TimelineEvent(180, "reset", 0),
        ))
        self.assertEqual(res.registers, ((0,) * 16, (0,) * 16))
        text = mb.render_text(res)
        self.assertTrue(text.endswith(
            "t=00180 RESET chip=0\nt=00180 END ticks=180\n"))
        self.assertEqual(mb.render_text(data), text)
        self.assertEqual(mb.render(data), res)

    def test_render_rejects_non_bytes_and_bad_stream_ops(self):
        for bad in ("x", None, 12):
            with self.assertRaises(mb.MbplayError):
                mb.render(bad)
        for ops in ((W(2, 0, 0),), (W(0, 16, 0),), (R(2),),
                    (T(0),), (T(mb.MAX_TICKS), T(1)), ("op",)):
            with self.assertRaises(mb.MbplayError, msg=repr(ops)):
                mb.render(mb.Stream(ops, 0))


class CliTests(unittest.TestCase):
    def run_cli(self, *args, input=None):
        return subprocess.run(
            [sys.executable, "-I", "-B", TOOL, *args],
            input=input, capture_output=True, timeout=30)

    def test_cli_stdin_file_and_errors(self):
        data = mb.encode_stream([W(0, 7, 0x3E), T(2), R(0)])
        expected = (b"t=00000 WRITE chip=0 reg=0x07 val=0x3E\n"
                    b"t=00002 RESET chip=0\n"
                    b"t=00002 END ticks=2\n")
        r = self.run_cli(input=data)
        self.assertEqual((r.returncode, r.stdout, r.stderr),
                         (0, expected, b""))
        r = self.run_cli("-", input=data)
        self.assertEqual((r.returncode, r.stdout, r.stderr),
                         (0, expected, b""))
        with tempfile.TemporaryDirectory() as td:
            path = os.path.join(td, "demo.mbp1")
            with open(path, "wb") as handle:
                handle.write(data)
            r = self.run_cli(path)
            self.assertEqual((r.returncode, r.stdout, r.stderr),
                             (0, expected, b""))
        for bad, needle in (
            (b"", b"truncated"),
            (b"MBPX" + data[4:], b"magic"),
            (data + b"\x00", b"trailing bytes"),
            (b"\x00" * (mb.MAX_STREAM_BYTES + 1), b"exceeds"),
        ):
            r = self.run_cli(input=bad)
            self.assertEqual(r.returncode, 2, msg=needle)
            self.assertEqual(r.stdout, b"", msg=needle)
            self.assertIn(b"mbplayd:", r.stderr, msg=needle)
            self.assertIn(needle, r.stderr, msg=needle)
        r = self.run_cli("/nonexistent/mbplayd-file.mbp1")
        self.assertEqual(r.returncode, 2)
        self.assertIn(b"mbplayd:", r.stderr)


if __name__ == "__main__":
    unittest.main(verbosity=2)
