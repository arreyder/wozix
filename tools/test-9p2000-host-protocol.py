#!/usr/bin/env python3
"""Pure-host 9P2000 protocol/tooling hardening tests (A2-2335).

Covers exact wire round-trips for the requested T/R message pairs,
bounded codec/server/client validation, strict-facade inheritance,
in-memory and loopback-TCP server behavior, and both --json CLIs.
No guest bytes, external network, serial device, or hardware are used.
"""
from __future__ import annotations

import ast
import importlib.util
import json
import os
import struct
import subprocess
import sys
import unittest

TOOLS = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, TOOLS)
import a2_9p as strict  # noqa: E402

_spec = importlib.util.spec_from_file_location(
    "a2_9p2000_host_protocol", os.path.join(TOOLS, "a2-9p2000.py"))
p9 = importlib.util.module_from_spec(_spec)
sys.modules[_spec.name] = p9
_spec.loader.exec_module(p9)


def frame(tid, tag, payload=b""):
    return struct.pack("<IBH", 7 + len(payload), tid, tag) + payload


def u16(value):
    return struct.pack("<H", value)


def u32(value):
    return struct.pack("<I", value)


def u64(value):
    return struct.pack("<Q", value)


def read_text(path):
    with open(path, encoding="utf-8") as handle:
        return handle.read()


class CodecHardeningTests(unittest.TestCase):
    def test_all_requested_wire_roundtrips_and_exports(self):
        for mod in (p9, strict):
            q = mod.Qid(vers=3, path=0x1122334455667788, qtype=mod.QTFILE)
            qd = mod.Qid(vers=1, path=2, qtype=mod.QTDIR)
            st = mod.Stat(1, 2, q, 0o644, 10, 20, 5, "f", "u", "g", "m")
            cases = [
                ("Tversion", mod.NOTAG, dict(msize=8192, version="9P2000")),
                ("Rversion", mod.NOTAG, dict(msize=8192, version="9P2000")),
                ("Tattach", 1, dict(fid=1, afid=mod.NOFID,
                                    uname="u", aname="/")),
                ("Rattach", 2, dict(qid=qd)),
                ("Twalk", 3, dict(fid=1, newfid=2, wnames=["a", "b"])),
                ("Rwalk", 4, dict(wqlids=[qd, q])),
                ("Topen", 5, dict(fid=2, mode=mod.OREAD)),
                ("Ropen", 6, dict(qid=q, iounit=0)),
                ("Tread", 7, dict(fid=2, offset=5, count=42)),
                ("Rread", 8, dict(data=b"\x00abc")),
                ("Twrite", 9, dict(fid=2, offset=3, data=b"xy")),
                ("Rwrite", 10, dict(count=2)),
                ("Tclunk", 11, dict(fid=2)),
                ("Rclunk", 12, {}),
                ("Tstat", 13, dict(fid=2)),
                ("Rstat", 14, dict(stat=st)),
                ("Rerror", 15, dict(ename="not found")),
            ]
            for name, tag, kw in cases:
                raw = mod.encode_message(name, tag, **kw)
                self.assertEqual(raw[:4], struct.pack("<I", len(raw)))
                self.assertEqual(raw[4], mod.MESSAGES[name])
                self.assertEqual(raw[5:7], struct.pack("<H", tag))
                msg = mod.decode_message(raw)
                self.assertEqual((msg.type_name, msg.tag), (name, tag))
                for key, val in kw.items():
                    self.assertEqual(msg.fields[key], val, (name, key))
            self.assertEqual(mod.pack_str("abc"), b"\x03\x00abc")
            self.assertEqual(mod.pack_qid(q), q.pack())
            self.assertEqual(mod.pack_stat(st), st.pack())
            self.assertEqual(mod.MAX_READ_BYTES, 1 << 20)
            self.assertTrue(hasattr(mod, "pack_stat"))
            self.assertEqual(mod.decode_message(bytearray(
                mod.encode_message("Tclunk", 1, fid=1))).fields["fid"], 1)

    def test_encode_payload_types_and_missing_fields_fail_closed(self):
        bad = [
            lambda: p9.pack_str(5),
            lambda: p9.pack_str([65]),
            lambda: p9.pack_str(True),
            lambda: p9.pack_str("x" * 0x10000),
            lambda: p9.pack_qid(5),
            lambda: p9.pack_stat(5),
            lambda: p9.encode_message("Rread", 1, data=5),
            lambda: p9.encode_message("Rread", 1, data="abc"),
            lambda: p9.encode_message("Rread", 1, data=[1, 2]),
            lambda: p9.encode_message("Twrite", 1, fid=1, offset=0, data=5),
            lambda: p9.encode_message("Twrite", 1, fid=1, offset=0, data="x"),
            lambda: p9.encode_message("Twalk", 1, fid=1, newfid=2, wnames="ab"),
            lambda: p9.encode_message("Twalk", 1, fid=1, newfid=2, wnames=b"ab"),
            lambda: p9.encode_message("Twalk", 1, fid=1, newfid=2, wnames=None),
            lambda: p9.encode_message("Twalk", 1, fid=1, newfid=2,
                                      wnames=["a"] * 17),
            lambda: p9.encode_message("Rwalk", 1, wqlids=[1]),
            lambda: p9.encode_message("Rwalk", 1, wqlids="abc"),
            lambda: p9.encode_message("Rattach", 1, qid=1),
            lambda: p9.encode_message("Ropen", 1, qid=1, iounit=0),
            lambda: p9.encode_message("Rauth", 1, aqid=1),
            lambda: p9.encode_message("Rstat", 1, stat=1),
            lambda: p9.encode_message("Twstat", 1, fid=1, stat=1),
            lambda: p9.Stat(qid=1).pack(),
            lambda: p9.encode_message("Tversion", 1),
            lambda: p9.encode_message("Tclunk", 1),
            lambda: p9.encode_message("Twrite", 1, fid=1, offset=0),
            lambda: p9.encode_message(123, 1),
            lambda: p9.decode_message(123),
            lambda: p9.decode_message("abc"),
            lambda: p9.decode_message(None),
            lambda: p9.encode_message("Rread", 1, data=b"x" * p9.MAX_MSG),
            lambda: p9.encode_message("Twrite", 1, fid=1, offset=0,
                                      data=b"x" * p9.MAX_MSG),
        ]
        for call in bad:
            with self.assertRaises(p9.ProtocolError):
                call()
        # bytes-like and tuple forms remain valid.
        self.assertEqual(
            p9.decode_message(p9.encode_message(
                "Twrite", 1, fid=1, offset=0, data=bytearray(b"xy"))).fields["data"],
            b"xy")
        self.assertEqual(
            p9.decode_message(p9.encode_message(
                "Twalk", 1, fid=1, newfid=2, wnames=("a",))).fields["wnames"],
            ["a"])
        self.assertEqual(p9.pack_str(bytearray(b"hi")), b"\x02\x00hi")

    def test_stat_unpack_strict_boundaries_no_struct_error(self):
        st = p9.Stat(3, 1, p9.Qid(0, 7, p9.QTDIR), p9.DMDIR | 0o755,
                     111, 222, 0, "dir", "u", "g", "m")
        blob = b"xx" + st.pack() + b"yy"
        got, end = p9.Stat.unpack(blob, 2)
        self.assertEqual((got, end), (st, 2 + len(st.pack())))
        malformed = [
            b"",
            b"\x00",
            b"\x00\x00",
            u16(1) + b"\x00",
            u16(6) + b"\x00" * 6,
            u16(200) + b"\x00" * 4,
            u16(0) + b"\x00" * 100,
        ]
        for raw in malformed:
            with self.assertRaises(p9.ProtocolError):
                p9.Stat.unpack(raw, 0)
        for off in (-1, True, 1.0, "0"):
            with self.assertRaises(p9.ProtocolError):
                p9.Stat.unpack(st.pack(), off)
            with self.assertRaises(p9.ProtocolError):
                p9.Qid.unpack(p9.Qid(0, 1, 0).pack(), off)
        for call in (lambda: p9.Stat.unpack("abc", 0),
                     lambda: p9.Qid.unpack("abc", 0)):
            with self.assertRaises(p9.ProtocolError):
                call()
        for raw in (
            frame(125, 1, u16(0)),
            frame(125, 1, u16(3) + b"\x00" * 3),
            frame(125, 1, u16(6) + b"\x00" * 6),
            frame(126, 1, u32(1) + u16(1) + b"\x00"),
            frame(126, 1, u32(1) + u16(0)),
        ):
            with self.assertRaises(p9.ProtocolError):
                p9.decode_message(raw)
            with self.assertRaises(strict.ProtocolError):
                strict.decode_message(raw)


class ServerHardeningTests(unittest.TestCase):
    def new_client(self, server_cls=p9.InMemoryServer, client_cls=p9.LoopbackClient):
        srv = server_cls()
        client = client_cls(srv)
        client.version()
        client.attach(0)
        return srv, client

    def test_nofid_and_afid_rejection_leave_state_unchanged(self):
        srv, c = self.new_client()
        srv.add_file("f", b"data")
        for call in (
            lambda: c.attach(p9.NOFID),
            lambda: c.walk(0, p9.NOFID, []),
            lambda: c.stat(p9.NOFID),
            lambda: c.clunk(p9.NOFID),
            lambda: c.remove(p9.NOFID),
        ):
            with self.assertRaisesRegex(p9.NinePError, "invalid fid"):
                call()
        self.assertEqual(set(srv.fids), {0})
        self.assertEqual(c.stat(0).name, "")
        raw = p9.encode_message("Tattach", 7, fid=1, afid=2,
                                uname="u", aname="")
        reply = p9.decode_message(srv.handle(raw))
        self.assertEqual(reply.type_name, "Rerror")
        self.assertIn("authentication", reply.fields["ename"])
        self.assertEqual(set(srv.fids), {0})
        raw = p9.encode_message("Tattach", 8, fid=p9.NOFID, afid=p9.NOFID,
                                uname="u", aname="")
        reply = p9.decode_message(srv.handle(raw))
        self.assertIn("invalid fid", reply.fields["ename"])

    def test_open_create_mode_and_state_guards(self):
        srv, c = self.new_client()
        srv.add_dir("d")
        srv.add_file("f", b"content")
        c.walk(0, 1, ["d"]); c.open(1, p9.OREAD)
        with self.assertRaisesRegex(p9.NinePError, "already open"):
            c.create(1, "new", 0o644)
        c.clunk(1)
        c.walk(0, 2, ["f"])
        for bad_mode in (0x04, 0x08, 0x20, 0x80, 0xFF):
            with self.assertRaisesRegex(p9.NinePError, "invalid open mode"):
                c.open(2, bad_mode)
        self.assertEqual(srv.read_file("f"), b"content")
        c.clunk(2)
        c.walk(0, 3, ["d"])
        with self.assertRaisesRegex(p9.NinePError, "invalid open mode"):
            c.create(3, "new", 0o644, mode=0x04)
        self.assertEqual(len(c.walk(0, 4, ["d", "new"])), 1)  # only d
        c.create(3, "new", 0o644, p9.ORDWR)
        self.assertEqual(c.write(3, 0, b"ok"), 2)
        self.assertEqual(c.read(3, 0, 10), b"ok")
        self.assertEqual(c.stat(3).length, 2)
        c.clunk(3)

    def test_remove_clunks_on_failure_and_protects_tree(self):
        srv, c = self.new_client()
        srv.add_dir("d/empty")
        srv.add_file("d/x", b"x")
        with self.assertRaisesRegex(p9.NinePError, "cannot remove root"):
            c.remove(0)
        with self.assertRaisesRegex(p9.NinePError, "fid not found"):
            c.stat(0)  # Tremove clunks the fid even when removal fails
        c.attach(0)
        c.walk(0, 1, ["d"])
        with self.assertRaisesRegex(p9.NinePError, "directory not empty"):
            c.remove(1)
        with self.assertRaisesRegex(p9.NinePError, "fid not found"):
            c.stat(1)
        self.assertEqual(srv.read_file("d/x"), b"x")
        c.walk(0, 2, ["d", "empty"])
        c.remove(2)
        self.assertEqual(len(c.walk(0, 3, ["d", "empty"])), 1)  # only d
        # A detached fid cannot later unlink a replacement name.
        c.walk(0, 4, ["d", "x"])
        self.assertEqual(c.stat(4).name, "x")

    def test_orclose_identity_does_not_remove_replacement(self):
        srv = p9.InMemoryServer()
        srv.add_file("d/x", b"old")
        srv.add_file("d/y", b"keep")
        c = p9.LoopbackClient(srv)
        c.version(); c.attach(0)
        c.walk(0, 1, ["d", "x"])
        c.open(1, p9.OREAD | p9.ORCLOSE)
        c.walk(0, 2, ["d", "x"])
        c.remove(2)
        self.assertEqual(len(c.walk(0, 3, ["d", "x"])), 1)  # only d
        c.walk(0, 4, ["d"])
        c.create(4, "x", 0o644, p9.ORDWR)
        c.write(4, 0, b"new")
        c.clunk(4)
        c.clunk(1)  # old ORCLOSE fid: replacement x must survive
        self.assertEqual(srv.read_file("d/x"), b"new")
        # Genuine ORCLOSE of a current file still removes it.
        c.walk(0, 5, ["d", "y"])
        c.open(5, p9.OREAD | p9.ORCLOSE)
        c.clunk(5)
        self.assertEqual(len(c.walk(0, 6, ["d", "y"])), 1)  # only d

    def test_tread_offset_bounds_and_twstat_dir_mode_bit(self):
        srv, c = self.new_client()
        srv.add_dir("d")
        srv.add_file("f", b"abc")
        c.walk(0, 1, ["f"]); c.open(1, p9.OREAD)
        with self.assertRaisesRegex(p9.NinePError, "offset out of range"):
            c.read(1, 1 << 33, 1)
        self.assertEqual(c.read(1, 0, 3), b"abc")
        c.clunk(1)
        c.walk(0, 2, ["d"])
        st = c.stat(2); st.mode = 0o700
        c.wstat(2, st)
        self.assertTrue(c.stat(2).mode & p9.DMDIR)
        self.assertEqual(c.stat(2).mode & 0o777, 0o700)
        c.clunk(2)
        c.walk(0, 3, ["f"])
        st = c.stat(3); st.mode = p9.DMDIR | 0o600
        c.wstat(3, st)
        self.assertFalse(c.stat(3).mode & p9.DMDIR)
        self.assertEqual(c.stat(3).mode & 0o777, 0o600)
        c.clunk(3)

    def test_client_read_all_bounds_and_malicious_replies(self):
        srv = p9.InMemoryServer()
        srv.add_file("hello", b"hello")
        c = p9.LoopbackClient(srv)
        c.version(); c.attach(0)
        c.walk(0, 1, ["hello"]); c.open(1, p9.OREAD)
        self.assertEqual(c.read_all(1, max_bytes=5), b"hello")
        with self.assertRaisesRegex(p9.ProtocolError, "max_bytes 3"):
            c.read_all(1, max_bytes=3)
        c.clunk(1)
        with self.assertRaises(ValueError):
            p9.LoopbackClient(transport=123)
        for bad in (0, True, -1, p9.MAX_MSG + 1):
            calls = []
            cc = p9.LoopbackClient(transport=lambda raw: calls.append(raw))
            with self.assertRaises(p9.ProtocolError):
                cc.read_all(1, chunk=bad)
            self.assertEqual(calls, [])
        for bad in (0, True, -1, p9.MAX_READ_BYTES + 1):
            calls = []
            cc = p9.LoopbackClient(transport=lambda raw: calls.append(raw))
            with self.assertRaises(p9.ProtocolError):
                cc.read_all(1, max_bytes=bad)
            self.assertEqual(calls, [])
        for reply in (42, "not-bytes"):
            cc = p9.LoopbackClient(transport=lambda raw, r=reply: r)
            with self.assertRaisesRegex(p9.ProtocolError, "bytes-like"):
                cc.attach(1)

        def big_read(raw):
            tag = struct.unpack_from("<H", raw, 5)[0]
            return p9.encode_message("Rread", tag, data=b"12345")
        with self.assertRaisesRegex(p9.ProtocolError, "exceeds requested 4"):
            p9.LoopbackClient(transport=big_read).read(1, 0, 4)

        def big_write(raw):
            tag = struct.unpack_from("<H", raw, 5)[0]
            return p9.encode_message("Rwrite", tag, count=5)
        with self.assertRaisesRegex(p9.ProtocolError, "exceeds 1"):
            p9.LoopbackClient(transport=big_write).write(1, 0, b"x")

    def test_walk_from_non_directory_cannot_resolve_dot_or_dotdot(self):
        for mod in (p9, strict):
            srv = mod.InMemoryServer()
            srv.add_file("d/f", b"f")
            srv.add_file("d/sibling", b"s")
            c = mod.LoopbackClient(srv)
            c.version(); c.attach(0)
            c.walk(0, 1, ["d", "f"])
            for names in ([".."], ["."], ["..", "sibling"], ["x"]):
                self.assertEqual(c.walk(1, 2, names), [], (mod.__name__, names))
                with self.assertRaisesRegex(mod.NinePError, "fid not found"):
                    c.stat(2)
            # The source file fid is intact and empty walk still clones it.
            self.assertEqual(c.stat(1).name, "f")
            self.assertEqual(c.walk(1, 3, []), [])
            self.assertEqual(c.stat(3).name, "f")
            # Root still clamps '..' and ordinary directory walks work.
            self.assertEqual(len(c.walk(0, 0, [".."])), 1)
            self.assertEqual(c.stat(0).name, "")

    def test_zero_length_twrite_is_noop_and_sparse_bounds(self):
        for mod in (p9, strict):
            srv = mod.InMemoryServer()
            srv.add_file("f", b"abc")
            c = mod.LoopbackClient(srv)
            c.version(); c.attach(0)
            c.walk(0, 1, ["f"]); c.open(1, p9.ORDWR)
            self.assertEqual(c.write(1, 2, b""), 0)
            self.assertEqual(c.write(1, 1000, b""), 0)
            self.assertEqual(c.write(1, p9.MAX_FILE_SIZE, b""), 0)
            self.assertEqual(srv.read_file("f"), b"abc")
            self.assertEqual(c.stat(1).length, 3)
            with self.assertRaisesRegex(mod.NinePError, "file too large"):
                c.write(1, p9.MAX_FILE_SIZE + 1, b"")
            with self.assertRaisesRegex(mod.NinePError, "offset out of range"):
                c.write(1, 1 << 32, b"")
            self.assertEqual(srv.read_file("f"), b"abc")

    def test_create_rejects_nul_and_illegal_modes_without_mutation(self):
        for mod in (p9, strict):
            srv = mod.InMemoryServer()
            srv.add_dir("d")
            c = mod.LoopbackClient(srv)
            c.version(); c.attach(0)
            c.walk(0, 1, ["d"])
            bad_cases = (
                ("bad\x00name", 0o644, p9.ORDWR, "invalid name"),
                ("file-exec", 0o644, p9.OEXEC, "permission denied"),
                ("dir-write", p9.DMDIR | 0o755, p9.OWRITE, "permission denied"),
                ("dir-rdwr", p9.DMDIR | 0o755, p9.ORDWR, "permission denied"),
            )
            for name, perm, mode, needle in bad_cases:
                with self.assertRaisesRegex(mod.NinePError, needle):
                    c.create(1, name, perm, mode)
            # None of the rejected creates inserted a child or opened fid 1.
            self.assertEqual(c.stat(1).name, "d")
            for name in ("bad", "file-exec", "dir-write", "dir-rdwr"):
                self.assertEqual(c.walk(0, 2, [name]), [])
            # The same directory fid remains usable for a valid create.
            c.create(1, "ok", 0o644, p9.ORDWR)
            self.assertEqual(c.write(1, 0, b"ok"), 2)
            self.assertEqual(srv.read_file("d/ok"), b"ok")

    def test_client_walk_bounds_arbitrary_iterables(self):
        for mod in (p9, strict):
            calls = []
            c = mod.LoopbackClient(
                transport=lambda raw: calls.append(raw) or None)
            consumed = [0]
            def bomb():
                for _ in range(1000):
                    consumed[0] += 1
                    yield "a"
            with self.assertRaisesRegex(mod.ProtocolError, "exceeds 16"):
                c.walk(0, 1, bomb())
            self.assertEqual(calls, [])
            self.assertLessEqual(consumed[0], 17)
            with self.assertRaisesRegex(mod.ProtocolError, "sequence of names"):
                c.walk(0, 1, 123)
            for bad_names in (["a"] * 17, tuple(["a"] * 17)):
                calls2 = []
                c2 = mod.LoopbackClient(
                    transport=lambda raw: calls2.append(raw) or None)
                with self.assertRaisesRegex(mod.ProtocolError, "exceeds 16"):
                    c2.walk(0, 1, bad_names)
                self.assertEqual(calls2, [])
            calls3 = []
            c3 = mod.LoopbackClient(
                transport=lambda raw: calls3.append(raw) or None)
            with self.assertRaisesRegex(mod.NinePError, "no reply"):
                c3.walk(0, 1, ["a"] * 16)
            self.assertEqual(len(calls3), 1)

    def test_malformed_core_frames_drop_without_state_mutation(self):
        def raw_frame(tid, tag, payload):
            return struct.pack("<IBH", 7 + len(payload), tid, tag) + payload
        malformed = [
            # Tversion: trailing byte after valid version string.
            raw_frame(100, p9.NOTAG,
                      u32(8192) + p9.pack_str("9P2000") + b"x"),
            # Tattach: truncated before uname/aname.
            raw_frame(104, 1, u32(1)),
            # Twalk: nwname says 2 but only one name is present.
            raw_frame(110, 1, u32(0) + u32(1) + u16(2) + p9.pack_str("d")),
            # Topen: missing mode byte.
            raw_frame(112, 1, u32(0)),
            # Tread: missing count.
            raw_frame(116, 1, u32(0) + u64(0)),
            # Twrite: count claims 5 bytes, only 2 supplied.
            raw_frame(118, 1, u32(0) + u64(0) + u32(5) + b"ab"),
            # Tclunk: trailing byte after fid.
            raw_frame(120, 1, u32(0) + b"x"),
        ]
        for mod in (p9, strict):
            srv = mod.InMemoryServer()
            srv.add_file("f", b"x")
            c = mod.LoopbackClient(srv)
            c.version(); c.attach(0)
            before = c.stat(0)
            for raw in malformed:
                self.assertIsNone(srv.handle(raw), (mod.__name__, raw[4]))
            self.assertEqual(c.stat(0), before)
            self.assertEqual(set(srv.fids), {0})
            # The server still dispatches valid requests after the drops.
            c.walk(0, 1, ["f"]); c.open(1, p9.OREAD)
            self.assertEqual(c.read_all(1), b"x")

    def test_strict_facade_inherits_hardening(self):
        s = strict
        srv, c = self.new_client(s.InMemoryServer, s.LoopbackClient)
        srv.add_dir("d")
        srv.add_file("d/x", b"old")
        srv.add_file("f", b"data")
        self.assertEqual(s.MAX_READ_BYTES, 1 << 20)
        with self.assertRaisesRegex(s.NinePError, "invalid fid"):
            c.walk(0, s.NOFID, [])
        c.walk(0, 1, ["f"])
        with self.assertRaisesRegex(s.NinePError, "invalid open mode"):
            c.open(1, 0x04)
        c.open(1, s.OREAD)
        self.assertEqual(c.read_all(1, max_bytes=4), b"data")
        c.clunk(1)
        self.assertEqual(srv.read_file("f"), b"data")
        c.walk(0, 3, ["d"])
        with self.assertRaisesRegex(s.NinePError, "directory not empty"):
            c.remove(3)
        with self.assertRaisesRegex(s.NinePError, "fid not found"):
            c.stat(3)
        # Strict server drops malformed Twstat and keeps state usable.
        malformed = frame(126, 4, u32(0) + u16(0))
        self.assertIsNone(srv.handle(malformed))
        self.assertEqual(c.stat(0).name, "")
        with self.assertRaisesRegex(s.ProtocolError, "exceeds requested 1"):
            def bad_read(raw):
                tag = struct.unpack_from("<H", raw, 5)[0]
                return s.encode_message("Rread", tag, data=b"12")
            s.LoopbackClient(transport=bad_read).read(1, 0, 1)

    def test_tcp_loopback_bounds_and_endpoint_validation(self):
        srv = p9.InMemoryServer()
        srv.add_file("f", b"tcp-data")
        thread, port, stop = p9.serve_tcp_loopback(srv)
        try:
            transport = p9.tcp_transport("127.0.0.1", port)
            try:
                c = p9.LoopbackClient(transport=transport)
                c.version(); c.attach(0)
                c.walk(0, 1, ["f"]); c.open(1, p9.OREAD)
                self.assertEqual(c.read_all(1, max_bytes=8), b"tcp-data")
                self.assertEqual(c.stat(1).length, 8)
                c.clunk(1)
            finally:
                transport.sock.close()
        finally:
            stop.set(); thread.join(timeout=5)
        for host in ("localhost", "8.8.8.8", "::1", "", None):
            with self.assertRaises(ValueError, msg=repr(host)):
                p9.serve_tcp_loopback(p9.InMemoryServer(), host=host)
            with self.assertRaises(ValueError, msg=repr(host)):
                p9.tcp_transport(host, 564)
        for bad_port in (True, -1, 65536, "0", None):
            with self.assertRaises(ValueError, msg=repr(bad_port)):
                p9.serve_tcp_loopback(p9.InMemoryServer(), port=bad_port)
            with self.assertRaises(ValueError, msg=repr(bad_port)):
                p9.tcp_transport("127.0.0.1", bad_port)
        with self.assertRaises(ValueError):
            p9.tcp_transport("127.0.0.1", 0)
        with self.assertRaises(ValueError):
            p9.serve_tcp_loopback(p9.InMemoryServer(), ready=object())


class CliAndWiringTests(unittest.TestCase):
    def run_script(self, script, *args):
        return subprocess.run(
            [sys.executable, "-I", "-B", os.path.join(TOOLS, script), *args],
            capture_output=True, timeout=30)

    def test_cli_json_status_and_error_envelopes(self):
        for script in ("a2-9p2000.py", "a2_9p.py"):
            first = self.run_script(script, "--json")
            second = self.run_script(script, "--json")
            self.assertEqual(first.returncode, 0, script)
            self.assertEqual(first.stderr, b"", script)
            self.assertEqual(first.stdout, second.stdout, script)
            doc = json.loads(first.stdout.decode())
            self.assertEqual(doc["version"]["version"], "9P2000")
            self.assertEqual(doc["read"], "hello 9p2000\n")
            self.assertEqual(doc["read_hex"], b"hello 9p2000\n".hex())
            self.assertEqual(doc["stat"]["name"], "hello.txt")
            self.assertEqual(doc["path"], "hello.txt")
            nested = self.run_script(script, "--json", "--path", "dir/a.txt")
            self.assertEqual(nested.returncode, 0, script)
            self.assertEqual(json.loads(nested.stdout.decode())["read"], "AAA")
            equals = self.run_script(script, "--json", "--path=dir/a.txt")
            self.assertEqual(equals.returncode, 0, script)
            self.assertEqual(json.loads(equals.stdout.decode())["read"], "AAA")
            for args, code, needle, etype in (
                (("--json", "--path", "missing.txt"), 1,
                 "missing.txt", "NinePError"),
                (("--json", "--path", "../hello.txt"), 1,
                 "escapes", "NinePError"),
                (("--json", "--path"), 2, "--path", "usage"),
                (("--json", "--bogus"), 2, "--bogus", "usage"),
            ):
                out = self.run_script(script, *args)
                self.assertEqual(out.returncode, code, (script, args))
                self.assertEqual(out.stdout, b"", (script, args))
                err = json.loads(out.stderr.decode())
                self.assertIn(needle, err["error"])
                self.assertEqual(err["error_type"], etype)
            plain = self.run_script(script, "--path", "missing.txt")
            self.assertEqual(plain.returncode, 1)
            self.assertEqual(plain.stdout, b"")
            self.assertTrue(plain.stderr.decode().startswith("error: "))

    def test_sources_docs_and_host_gate_wiring(self):
        base_src = read_text(os.path.join(TOOLS, "a2-9p2000.py"))
        strict_src = read_text(os.path.join(TOOLS, "a2_9p.py"))
        for src in (base_src, strict_src):
            self.assertNotIn("eval(", src)
            self.assertNotIn("exec(", src)
            self.assertNotIn("/dev/tty", src)
            self.assertNotIn("subprocess", src)
        self.assertNotIn("import socket", strict_src)
        strict_imports = set()
        for node in ast.walk(ast.parse(strict_src)):
            if isinstance(node, ast.Import):
                strict_imports.update(a.name for a in node.names)
            elif isinstance(node, ast.ImportFrom):
                strict_imports.add(node.module)
        self.assertEqual(strict_imports,
                         {"__future__", "importlib.util", "sys", "os", "json"})
        base_imports = set()
        for node in ast.walk(ast.parse(base_src)):
            if isinstance(node, ast.Import):
                base_imports.update(a.name for a in node.names)
            elif isinstance(node, ast.ImportFrom):
                base_imports.add(node.module)
        self.assertTrue({"socket", "struct", "threading", "time",
                         "dataclasses"}.issubset(base_imports))
        for needle in ("MAX_READ_BYTES", "def pack_stat", "invalid open mode",
                       "directory not empty", "authentication not required",
                       "file offset out of range", "bytes-like"):
            self.assertIn(needle, base_src)
        for needle in ("MAX_READ_BYTES", "pack_stat"):
            self.assertIn(needle, strict_src)
        gate_path = os.path.join(TOOLS, "..", "scripts", "test-trunk-ci.sh")
        if os.path.isfile(gate_path):
            gate = read_text(gate_path)
            line = "run python3 -I -B tools/test-9p2000-host-protocol.py"
            self.assertEqual(gate.count(line), 1)
            self.assertIn(line, gate)
            for existing in (
                "run python3 -I -B tools/test-a2-9p2000.py",
                "run python3 -I -B tools/test-a2_9p.py",
            ):
                self.assertEqual(gate.count(existing), 1)
            # The new suite sits with the existing 9P host-only block.
            block = gate[gate.index("tools/test-a2-9p2000.py"):
                         gate.index("tools/test-a2-9p2000.py") + 800]
            self.assertIn(line, block)
        codec_doc = read_text(os.path.join(
            TOOLS, "..", "docs", "architecture", "9p2000-host-codec.md"))
        facade_doc = read_text(os.path.join(
            TOOLS, "..", "docs", "architecture", "a2-9p.md"))
        for needle in ("A2-2335", "A2-2474", "MAX_READ_BYTES", "pack_stat",
                       "tools/test-9p2000-host-protocol.py",
                       "45 tests", "18 pure-host tests"):
            self.assertIn(needle, codec_doc)
        for needle in ("A2-2335", "A2-2474", "MAX_READ_BYTES",
                       "tools/test-9p2000-host-protocol.py", "19 tests",
                       "18 pure-host tests"):
            self.assertIn(needle, facade_doc)


if __name__ == "__main__":
    unittest.main(verbosity=2)
