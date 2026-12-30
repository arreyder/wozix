#!/usr/bin/env python3
"""Host unit tests for tools/mbplayd.py (A2-2160)."""
from __future__ import annotations

import hashlib
import json
import os
import select
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time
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

    def test_render_and_encode_container_hardening(self):
        for bad in (None, 12, object()):
            with self.assertRaises(mb.MbplayError, msg=repr(bad)):
                mb.encode_stream(bad)
            with self.assertRaises(mb.MbplayError, msg=repr(bad)):
                mb.render(mb.Stream(bad, 0))
        with self.assertRaises(mb.MbplayError):
            mb.encode_stream("not-an-op-sequence")
        # Manually constructed Stream containers must obey the same limits and
        # internal consistency as parsed streams.
        with self.assertRaises(mb.MbplayError):
            mb.render(mb.Stream((T(1),), 0))
        with self.assertRaises(mb.MbplayError):
            mb.render(mb.Stream((T(1),), True))
        with self.assertRaises(mb.MbplayError):
            mb.render(mb.Stream((T(1),), mb.MAX_TICKS + 1))
        with self.assertRaises(mb.MbplayError):
            mb.render(mb.Stream((T(1),) * (mb.MAX_EVENTS + 1), 1))
        self.assertEqual(mb.render(mb.Stream((T(1),), 1)).final_tick, 1)
        self.assertEqual(
            mb.render(mb.Stream(iter((T(1), W(0, 7, 1))), 1)).final_tick, 1)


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

    def test_cli_json_and_inspect(self):
        data = mb.encode_stream([W(0, 7, 0x3E), T(2), R(0)])
        r = self.run_cli("--json", input=data)
        self.assertEqual((r.returncode, r.stderr), (0, b""))
        doc = json.loads(r.stdout)
        info = mb.inspect_stream(data)
        self.assertEqual(doc, info.as_dict())
        self.assertEqual(doc["status"], "ok")
        self.assertEqual(doc["format"], "MBP1")
        self.assertEqual(doc["version"], 1)
        self.assertEqual(doc["flags"], 0)
        self.assertEqual(doc["tick_hz"], 60)
        self.assertEqual(doc["bytes"], len(data))
        self.assertEqual(doc["records"], 3)
        self.assertEqual(doc["writes"], 1)
        self.assertEqual(doc["ticks"], 1)
        self.assertEqual(doc["resets"], 1)
        self.assertEqual(doc["timeline_events"], 2)
        self.assertEqual(doc["total_ticks"], 2)
        self.assertEqual(doc["sha256"], hashlib.sha256(data).hexdigest())
        self.assertEqual(doc["registers"][0][7], 0)
        r = self.run_cli("--inspect", input=data)
        self.assertEqual((r.returncode, r.stdout, r.stderr),
                         (0, mb.inspection_text(data).encode(), b""))
        with tempfile.TemporaryDirectory() as td:
            path = os.path.join(td, "demo.mbp1")
            with open(path, "wb") as handle:
                handle.write(data)
            r = self.run_cli("--json", path)
            self.assertEqual((r.returncode, r.stderr), (0, b""))
            self.assertEqual(json.loads(r.stdout), info.as_dict())
        for bad, needle in ((b"bad", "truncated"),
                            (data + b"\x00", "trailing bytes")):
            r = self.run_cli("--json", input=bad)
            self.assertEqual(r.returncode, 2)
            self.assertEqual(r.stdout, b"")
            err = json.loads(r.stderr)
            self.assertEqual(err["status"], "error")
            self.assertIn(needle, err["error"])
            r = self.run_cli("--inspect", input=bad)
            self.assertEqual((r.returncode, r.stdout), (2, b""))
            self.assertIn(b"mbplayd:", r.stderr)
        r = self.run_cli("--json", "/nonexistent/mbplayd-file.mbp1")
        self.assertEqual((r.returncode, r.stdout), (2, b""))
        self.assertEqual(json.loads(r.stderr)["status"], "error")
        r = self.run_cli("--json", "--inspect", input=data)
        self.assertEqual(r.returncode, 2)


class DecoderTests(unittest.TestCase):
    def test_decoder_chunked_roundtrip_and_limits(self):
        ops = [W(0, 7, 0x3E), T(2), W(1, 0, 0x4D), R(1), T(3), W(0, 8, 12)]
        data = mb.encode_stream(ops)
        expected = mb.parse_stream(data)
        dec = mb.StreamDecoder()
        self.assertEqual(dec.bytes_received, 0)
        self.assertIsNone(dec.event_count)
        for i, byte in enumerate(data):
            dec.feed(bytes([byte]))
            self.assertEqual(dec.bytes_received, i + 1)
            if i < mb.HEADER_SIZE - 1:
                self.assertIsNone(dec.event_count)
            else:
                self.assertEqual(dec.event_count, len(ops))
        self.assertEqual(dec.finish(), expected)
        with self.assertRaises(mb.MbplayError):
            dec.finish()
        with self.assertRaises(mb.MbplayError):
            dec.feed(b"")
        # No header is truncated; an encoded empty stream (header only) works.
        empty = mb.StreamDecoder()
        empty.feed(b"")
        with self.assertRaises(mb.MbplayError):
            empty.finish()
        empty = mb.StreamDecoder()
        empty.feed(mb.encode_stream([]))
        self.assertEqual(empty.finish(), mb.Stream((), 0))
        # Exact-65536-byte stream decodes incrementally.
        max_data = mb.encode_stream([T(1)] * mb.MAX_EVENTS)
        big = mb.StreamDecoder()
        for off in range(0, len(max_data), 8192):
            big.feed(max_data[off:off + 8192])
        self.assertEqual(big.bytes_received, mb.MAX_STREAM_BYTES)
        self.assertEqual(big.finish(), mb.parse_stream(max_data))

    def test_decoder_fail_closed_and_early_frame_validation(self):
        good = mb.encode_stream([W(0, 7, 0x3E)])
        # Non-bytes feed fails closed and stays failed.
        dec = mb.StreamDecoder()
        with self.assertRaises(mb.MbplayError) as cm:
            dec.feed("not-bytes")
        self.assertIn("stream must be bytes", str(cm.exception))
        with self.assertRaises(mb.MbplayError):
            dec.feed(good)
        with self.assertRaises(mb.MbplayError):
            dec.finish()
        # Truncated header at finish.
        dec = mb.StreamDecoder()
        dec.feed(good[:15])
        self.assertIsNone(dec.event_count)
        with self.assertRaises(mb.MbplayError) as cm:
            dec.finish()
        self.assertIn("truncated", str(cm.exception))
        # Bad magic is rejected as soon as the 16-byte header is present.
        dec = mb.StreamDecoder()
        dec.feed(b"MBPX" + good[4:12])
        with self.assertRaises(mb.MbplayError) as cm:
            dec.feed(good[12:16])
        self.assertIn("bad magic", str(cm.exception))
        with self.assertRaises(mb.MbplayError):
            dec.finish()
        # Header event-count and flag checks fail before any record arrives.
        for bad_header, needle in (
                (header(count=mb.MAX_EVENTS + 1), "exceeds 16380"),
                (header(flags=1), "flags")):
            dec = mb.StreamDecoder()
            with self.assertRaises(mb.MbplayError) as cm:
                dec.feed(bad_header)
            self.assertIn(needle, str(cm.exception))
        # Complete bad record is rejected as soon as its 4 bytes arrive.
        bad_rec = header(count=2) + record(0x01, 0, 7, 1) + record(0x04)
        dec = mb.StreamDecoder()
        dec.feed(bad_rec[:20])
        with self.assertRaises(mb.MbplayError) as cm:
            dec.feed(bad_rec[20:])
        self.assertIn("record 1: unknown opcode", str(cm.exception))
        with self.assertRaises(mb.MbplayError):
            dec.finish()
        # Trailing bytes rejected early.
        dec = mb.StreamDecoder()
        with self.assertRaises(mb.MbplayError) as cm:
            dec.feed(good + b"\x00")
        self.assertIn("trailing bytes", str(cm.exception))
        # Truncated payload at finish.
        dec = mb.StreamDecoder()
        dec.feed(header(count=2) + record(0x02, 1, 0, 0))
        with self.assertRaises(mb.MbplayError) as cm:
            dec.finish()
        self.assertIn("stream truncated: expected 24 bytes, got 20",
                      str(cm.exception))
        # Cumulative tick overflow rejected on the offending frame.
        over = header(count=2) + record(0x02, 0xFF, 0xFF, 0) \
            + record(0x02, 1, 0, 0)
        dec = mb.StreamDecoder()
        with self.assertRaises(mb.MbplayError) as cm:
            dec.feed(over)
        self.assertIn("record 1: total ticks exceed 65535", str(cm.exception))
        # Bounded buffer rejects max+1 before storing the excess chunk.
        max_data = mb.encode_stream([T(1)] * mb.MAX_EVENTS)
        dec = mb.StreamDecoder()
        dec.feed(max_data)
        with self.assertRaises(mb.MbplayError) as cm:
            dec.feed(b"\x00")
        self.assertIn("exceeds 65536-byte buffer", str(cm.exception))
        self.assertEqual(dec.bytes_received, mb.MAX_STREAM_BYTES)
        with self.assertRaises(mb.MbplayError):
            dec.finish()


class InspectTests(unittest.TestCase):
    def test_inspect_summary_json_and_text(self):
        ops = [W(0, 7, 0x3E), T(2), W(1, 15, 0xFF), R(1), T(3)]
        data = mb.encode_stream(ops)
        info = mb.inspect_stream(data)
        self.assertEqual(info, mb.inspect_stream(mb.parse_stream(data)))
        self.assertEqual(info.status, "ok")
        self.assertEqual(info.format, "MBP1")
        self.assertEqual((info.version, info.flags, info.tick_hz), (1, 0, 60))
        self.assertEqual((info.bytes, info.records), (len(data), 5))
        self.assertEqual((info.writes, info.ticks, info.resets), (2, 2, 1))
        self.assertEqual((info.timeline_events, info.total_ticks), (3, 5))
        self.assertEqual(info.sha256, hashlib.sha256(data).hexdigest())
        self.assertEqual(info.registers[0][7], 0x3E)
        self.assertEqual(info.registers[1][15], 0)
        doc = info.as_dict()
        self.assertEqual(json.loads(json.dumps(doc)), doc)
        self.assertEqual(doc["registers"], [list(r) for r in info.registers])
        self.assertEqual(doc["status"], "ok")
        text = mb.inspection_text(data)
        self.assertEqual(text, mb.inspection_text(info))
        lines = text.splitlines()
        self.assertEqual(len(lines), 3)
        self.assertIn("status=ok format=MBP1", lines[0])
        self.assertIn(f"sha256={info.sha256}", lines[0])
        self.assertTrue(lines[1].startswith("chip0 regs="))
        self.assertTrue(lines[2].startswith("chip1 regs="))
        self.assertTrue(text.endswith("\n"))
        with self.assertRaises(mb.MbplayError):
            mb.inspect_stream(b"bad")
        with self.assertRaises(mb.MbplayError):
            mb.inspection_text(b"bad")


class LoopbackTests(unittest.TestCase):
    def exchange(self, server, data):
        results = []

        def serve():
            try:
                results.append(("ok", server.serve_one()))
            except Exception as exc:  # pragma: no cover - failure detail
                results.append(("err", exc))

        thread = threading.Thread(target=serve, daemon=True)
        thread.start()
        try:
            reply = mb.request_loopback(data, server.port)
        finally:
            thread.join(5)
        self.assertFalse(thread.is_alive(), "loopback server thread hung")
        self.assertEqual(results[0][0], "ok", results)
        self.assertEqual(reply, results[0][1])
        return reply

    def test_loopback_modes_errors_and_bounds(self):
        data = mb.encode_stream([W(0, 7, 0x3E), T(2), R(0)])
        info = mb.inspect_stream(data)
        for mode in ("text", "inspect", "json"):
            with mb.LoopbackServer(mode=mode) as server:
                self.assertEqual(server.host, "127.0.0.1")
                self.assertGreater(server.port, 0)
                reply = self.exchange(server, data)
            if mode == "text":
                self.assertEqual(reply, mb.render_text(data).encode())
            elif mode == "inspect":
                self.assertEqual(reply, mb.inspection_text(data).encode())
            else:
                self.assertEqual(json.loads(reply), info.as_dict())
        # Malformed, empty and oversized requests get bounded error replies.
        with mb.LoopbackServer(mode="json") as server:
            for bad, needle in ((b"", "truncated"),
                                (b"bad", "truncated"),
                                (b"\x00" * (mb.MAX_STREAM_BYTES + 1),
                                 "exceeds 65536-byte buffer")):
                reply = self.exchange(server, bad)
                doc = json.loads(reply)
                self.assertEqual(doc["status"], "error")
                self.assertIn(needle, doc["error"])
        with mb.LoopbackServer(mode="text") as server:
            reply = self.exchange(server, b"bad")
            self.assertEqual(reply, b"mbplayd: stream truncated: 3 < 16 header bytes\n")
        # Client request validation and closed server state.
        with self.assertRaises(mb.MbplayError):
            mb.request_loopback("x", 1)
        server = mb.LoopbackServer(mode="json")
        server.close()
        server.close()
        with self.assertRaises(mb.MbplayError):
            server.serve_one()

    def test_loopback_timeout_and_policy_validation(self):
        with mb.LoopbackServer(mode="json", timeout=0.15) as server:
            results = []
            thread = threading.Thread(
                target=lambda: results.append(server.serve_one()), daemon=True)
            thread.start()
            try:
                with socket.create_connection(("127.0.0.1", server.port),
                                              timeout=5) as sock:
                    sock.sendall(b"MBP1")
                    reply = b""
                    while True:
                        chunk = sock.recv(4096)
                        if not chunk:
                            break
                        reply += chunk
            finally:
                thread.join(5)
            self.assertFalse(thread.is_alive())
            self.assertEqual(results[0], reply)
            self.assertIn("request timed out", json.loads(reply)["error"])
        with mb.LoopbackServer(mode="text", timeout=0.1) as server:
            with self.assertRaises(mb.MbplayError) as cm:
                server.serve_one()
            self.assertIn("accept timed out", str(cm.exception))
        for bad_host in ("203.0.113.1", "8.8.8.8", "0.0.0.0", "localhost"):
            with self.assertRaises(ValueError, msg=bad_host):
                mb.LoopbackServer(host=bad_host)
            with self.assertRaises(ValueError, msg=bad_host):
                mb.request_loopback(b"", 1, host=bad_host)
        for kwargs in ({"mode": "bogus"}, {"port": -1}, {"port": 65536},
                       {"port": True}, {"timeout": 0}, {"timeout": float("nan")},
                       {"timeout": float("inf")}):
            with self.assertRaises(ValueError, msg=repr(kwargs)):
                mb.LoopbackServer(**kwargs)
        with self.assertRaises(ValueError):
            mb.request_loopback(b"", True)
        with self.assertRaises(ValueError):
            mb.request_loopback(b"", 1, timeout=0)

    def test_cli_listen_loopback_json_and_refusals(self):
        data = mb.encode_stream([W(0, 7, 0x3E), T(2), R(0)])
        proc = subprocess.Popen(
            [sys.executable, "-I", "-B", TOOL, "--listen",
             "127.0.0.1:0", "--json"],
            stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
            stderr=subprocess.PIPE)
        try:
            ready = b""
            deadline = time.monotonic() + 5
            while b"\n" not in ready and time.monotonic() < deadline:
                readable, _, _ = select.select([proc.stderr], [], [], 0.2)
                if readable:
                    chunk = os.read(proc.stderr.fileno(), 256)
                    if not chunk:
                        break
                    ready += chunk
            self.assertRegex(ready, rb"mbplayd: listening 127\.0\.0\.1:\d+\n")
            port = int(ready.splitlines()[0].rsplit(b":", 1)[1])
            reply = mb.request_loopback(data, port)
            out, err = proc.communicate(timeout=5)
        finally:
            if proc.poll() is None:
                proc.kill()
                proc.wait(timeout=5)
            for stream in (proc.stdout, proc.stderr):
                if stream is not None:
                    stream.close()
        self.assertEqual(proc.returncode, 0)
        self.assertEqual(out, b"")
        self.assertEqual(json.loads(reply), mb.inspect_stream(data).as_dict())
        self.assertNotIn(b"mbplayd:", err)
        for args in (("--listen", "203.0.113.1:0"),
                     ("--listen", "0.0.0.0:0"),
                     ("--listen", "localhost:0"),
                     ("--listen", "127.0.0.1:65536"),
                     ("--listen", "bad")):
            r = subprocess.run(
                [sys.executable, "-I", "-B", TOOL, *args],
                input=b"", capture_output=True, timeout=10)
            self.assertEqual(r.returncode, 2, msg=args)
            self.assertIn(b"mbplayd:", r.stderr, msg=args)
        r = subprocess.run(
            [sys.executable, "-I", "-B", TOOL, "--listen",
             "127.0.0.1:0", "file.mbp1"],
            input=b"", capture_output=True, timeout=10)
        self.assertEqual(r.returncode, 2)
        self.assertIn(b"error:", r.stderr)


if __name__ == "__main__":
    unittest.main(verbosity=2)
