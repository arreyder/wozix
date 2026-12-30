#!/usr/bin/env python3
"""Pure-host tests for tools/a2_9p.py (A2-2166).

In-memory fake file server and in-process loopback only; no sockets or
devices.  The wire oracle uses struct.pack directly for exact frames.
Run: python3 -I -B tools/test-a2_9p.py
"""
from __future__ import annotations

import os
import struct
import sys
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import a2_9p as p9  # noqa: E402


def frame(tid, tag, payload=b""):
    return struct.pack("<IBH", 7 + len(payload), tid, tag) + payload


def u16(value):
    return struct.pack("<H", value)


def u32(value):
    return struct.pack("<I", value)


def u64(value):
    return struct.pack("<Q", value)


class CodecTests(unittest.TestCase):
    def test_constants_and_no_socket_surface(self):
        expected = {
            "Tversion": 100, "Rversion": 101, "Tattach": 104, "Rattach": 105,
            "Rerror": 107, "Twalk": 110, "Rwalk": 111, "Topen": 112,
            "Ropen": 113, "Tread": 116, "Rread": 117, "Twrite": 118,
            "Rwrite": 119, "Tclunk": 120, "Rclunk": 121, "Tstat": 124,
            "Rstat": 125,
        }
        for name, tid in expected.items():
            self.assertEqual(p9.MESSAGES[name], tid)
        self.assertEqual((p9.NOTAG, p9.NOFID), (0xFFFF, 0xFFFFFFFF))
        self.assertEqual((p9.MIN_MSIZE, p9.MAX_MSG), (256, 1 << 20))
        self.assertEqual((p9.QTDIR, p9.QTFILE), (0x80, 0x00))
        self.assertIs(p9.FakeFileServer, p9.InMemoryServer)
        for name in ("encode_message", "decode_message", "LoopbackClient",
                     "Qid", "Stat", "NinePError", "ProtocolError"):
            self.assertTrue(hasattr(p9, name), name)
        # The minimal reference exposes no socket/TCP entry points.
        for name in ("serve_tcp_loopback", "tcp_transport", "socket"):
            self.assertFalse(hasattr(p9, name), name)

    def test_version_exact_wire_and_roundtrip(self):
        raw = p9.encode_message(
            "Tversion", p9.NOTAG, msize=8192, version="9P2000")
        self.assertEqual(
            raw, frame(100, 0xFFFF, u32(8192) + p9.pack_str("9P2000")))
        self.assertEqual(raw[:7], struct.pack("<IBH", len(raw), 100, 0xFFFF))
        msg = p9.decode_message(raw)
        self.assertEqual((msg.type_name, msg.tag), ("Tversion", p9.NOTAG))
        self.assertEqual(msg.fields, {"msize": 8192, "version": "9P2000"})
        reply = p9.encode_message(
            "Rversion", p9.NOTAG, msize=4096, version="unknown")
        self.assertEqual(
            reply, frame(101, 0xFFFF, u32(4096) + p9.pack_str("unknown")))
        msg = p9.decode_message(reply)
        self.assertEqual((msg.type_name, msg.tag), ("Rversion", p9.NOTAG))
        self.assertEqual(msg.fields["version"], "unknown")

    def test_version_strict_tag_rules(self):
        for bad_tag in (0, 1, 0x7FFF, 0xFFFE):
            with self.assertRaises(p9.ProtocolError, msg=bad_tag):
                p9.encode_message(
                    "Tversion", bad_tag, msize=8192, version="9P2000")
            with self.assertRaises(p9.ProtocolError, msg=bad_tag):
                p9.encode_message(
                    "Rversion", bad_tag, msize=8192, version="9P2000")
        raw = frame(100, 1, u32(8192) + p9.pack_str("9P2000"))
        with self.assertRaises(p9.ProtocolError):
            p9.decode_message(raw)
        raw = frame(101, 0, u32(8192) + p9.pack_str("9P2000"))
        with self.assertRaises(p9.ProtocolError):
            p9.decode_message(raw)
        # NOTAG is reserved for version; Rerror may use it for version errors.
        with self.assertRaises(p9.ProtocolError):
            p9.encode_message(
                "Tattach", p9.NOTAG, fid=1, afid=p9.NOFID,
                uname="u", aname="")
        raw = frame(104, p9.NOTAG,
                    u32(1) + u32(p9.NOFID) + p9.pack_str("u") + p9.pack_str(""))
        with self.assertRaises(p9.ProtocolError):
            p9.decode_message(raw)
        for tag in (0, 1, 0xFFFE, p9.NOTAG):
            msg = p9.decode_message(
                p9.encode_message("Rerror", tag, ename="bad"))
            self.assertEqual(msg.tag, tag)
            self.assertEqual(msg.fields["ename"], "bad")

    def test_tag_type_range_and_tflush_oldtag(self):
        for bad in (True, False, -1, 0x10000, "1", None, 1.0):
            with self.assertRaises(p9.ProtocolError, msg=repr(bad)):
                p9.encode_message("Tclunk", bad, fid=1)
            with self.assertRaises(p9.ProtocolError, msg=repr(bad)):
                p9.encode_message(
                    "Tversion", bad, msize=8192, version="9P2000")
        raw = p9.encode_message("Tflush", 9, oldtag=0xFFFE)
        self.assertEqual(raw, frame(108, 9, u16(0xFFFE)))
        msg = p9.decode_message(raw)
        self.assertEqual((msg.type_name, msg.tag, msg.fields["oldtag"]),
                         ("Tflush", 9, 0xFFFE))
        for bad in (True, -1, 0xFFFF, 0x10000, "1", None):
            with self.assertRaises(p9.ProtocolError, msg=repr(bad)):
                p9.encode_message("Tflush", 5, oldtag=bad)
        with self.assertRaises(p9.ProtocolError):
            p9.decode_message(frame(108, 5, u16(0xFFFF)))
        with self.assertRaises(p9.ProtocolError):
            p9.encode_message("Tflush", p9.NOTAG, oldtag=1)

    def test_encode_unknown_kwargs_fail_closed(self):
        with self.assertRaises(p9.ProtocolError) as cm:
            p9.encode_message("Tversion", p9.NOTAG, msize=8192,
                              version="9P2000", bogus=1)
        self.assertIn("unknown field", str(cm.exception))
        with self.assertRaises(p9.ProtocolError):
            p9.encode_message("Rflush", 1, unexpected=None)
        with self.assertRaises(p9.ProtocolError):
            p9.encode_message("Tclunk", 1, fid=1, extr=2)
        # Valid fields still encode exactly through the strict facade.
        raw = p9.encode_message("Tclunk", 1, fid=1)
        self.assertEqual(raw, frame(120, 1, u32(1)))
        # File-data helper bounds are inherited from the canonical impl.
        srv = p9.InMemoryServer()
        for bad in (5, True, "abc", None):
            with self.assertRaises(ValueError, msg=repr(bad)):
                srv.add_file("bad", bad)
        self.assertEqual(srv.root.children, {})
        srv.add_file("ok", bytearray(b"xy"))
        with self.assertRaisesRegex(ValueError, "already exists"):
            srv.add_file("ok", b"z")
        orig = p9._impl.MAX_FILE_SIZE
        try:
            p9._impl.MAX_FILE_SIZE = 2
            with self.assertRaisesRegex(ValueError, "MAX_FILE_SIZE"):
                srv.add_file("big", b"123")
        finally:
            p9._impl.MAX_FILE_SIZE = orig
        self.assertEqual(srv.read_file("ok"), b"xy")

    def test_attach_and_walk_exact_wire(self):
        raw = p9.encode_message(
            "Tattach", 7, fid=1, afid=p9.NOFID, uname="u", aname="/")
        payload = (u32(1) + u32(p9.NOFID) + p9.pack_str("u")
                   + p9.pack_str("/"))
        self.assertEqual(raw, frame(104, 7, payload))
        self.assertEqual(p9.decode_message(raw).fields,
                         {"fid": 1, "afid": p9.NOFID, "uname": "u",
                          "aname": "/"})
        q = p9.Qid(vers=0x11223344, path=0x5566778899AABBCC,
                   qtype=p9.QTDIR)
        raw = p9.encode_message("Rattach", 8, qid=q)
        self.assertEqual(raw, frame(105, 8, q.pack()))
        self.assertEqual(p9.decode_message(raw).fields["qid"], q)
        raw = p9.encode_message(
            "Twalk", 9, fid=1, newfid=2, wnames=["a", "..", "b"])
        payload = (u32(1) + u32(2) + u16(3) + p9.pack_str("a")
                   + p9.pack_str("..") + p9.pack_str("b"))
        self.assertEqual(raw, frame(110, 9, payload))
        msg = p9.decode_message(raw)
        self.assertEqual(msg.fields,
                         {"fid": 1, "newfid": 2, "wnames": ["a", "..", "b"]})
        raw = p9.encode_message("Twalk", 10, fid=1, newfid=2, wnames=[])
        self.assertEqual(raw, frame(110, 10, u32(1) + u32(2) + u16(0)))
        q2 = p9.Qid(vers=1, path=2, qtype=p9.QTFILE)
        raw = p9.encode_message("Rwalk", 11, wqlids=[q, q2])
        self.assertEqual(raw, frame(111, 11, u16(2) + q.pack() + q2.pack()))
        self.assertEqual(p9.decode_message(raw).fields["wqlids"], [q, q2])

    def test_open_read_write_clunk_exact_wire(self):
        q = p9.Qid(vers=3, path=4, qtype=p9.QTFILE)
        raw = p9.encode_message("Topen", 1, fid=3, mode=p9.OREAD)
        self.assertEqual(raw, frame(112, 1, u32(3) + bytes([p9.OREAD])))
        self.assertEqual(p9.decode_message(raw).fields,
                         {"fid": 3, "mode": p9.OREAD})
        raw = p9.encode_message("Ropen", 2, qid=q, iounit=0)
        self.assertEqual(raw, frame(113, 2, q.pack() + u32(0)))
        self.assertEqual(p9.decode_message(raw).fields,
                         {"qid": q, "iounit": 0})
        raw = p9.encode_message(
            "Tread", 3, fid=3, offset=0x0102030405060708, count=42)
        self.assertEqual(
            raw, frame(116, 3, u32(3) + u64(0x0102030405060708) + u32(42)))
        self.assertEqual(p9.decode_message(raw).fields,
                         {"fid": 3, "offset": 0x0102030405060708, "count": 42})
        raw = p9.encode_message("Rread", 4, data=b"abc\x00def")
        self.assertEqual(raw, frame(117, 4, u32(7) + b"abc\x00def"))
        self.assertEqual(p9.decode_message(raw).fields["data"], b"abc\x00def")
        raw = p9.encode_message("Twrite", 5, fid=3, offset=5, data=b"xy")
        self.assertEqual(raw, frame(118, 5, u32(3) + u64(5) + u32(2) + b"xy"))
        self.assertEqual(p9.decode_message(raw).fields,
                         {"fid": 3, "offset": 5, "data": b"xy"})
        raw = p9.encode_message("Rwrite", 6, count=2)
        self.assertEqual(raw, frame(119, 6, u32(2)))
        self.assertEqual(p9.decode_message(raw).fields["count"], 2)
        raw = p9.encode_message("Tclunk", 7, fid=3)
        self.assertEqual(raw, frame(120, 7, u32(3)))
        self.assertEqual(p9.decode_message(raw).fields["fid"], 3)
        raw = p9.encode_message("Rclunk", 8)
        self.assertEqual(raw, frame(121, 8))
        self.assertEqual(p9.decode_message(raw).type_name, "Rclunk")

    def test_stat_and_rerror_exact_wire(self):
        q = p9.Qid(vers=0, path=3, qtype=p9.QTFILE)
        body = (struct.pack("<HI", 3, 1) + q.pack()
                + struct.pack("<IIIQ", 0o644, 100, 200, 5)
                + p9.pack_str("f") + p9.pack_str("u")
                + p9.pack_str("g") + p9.pack_str("m"))
        stat_blob = u16(len(body)) + body
        st = p9.Stat(3, 1, q, 0o644, 100, 200, 5, "f", "u", "g", "m")
        raw = p9.encode_message("Tstat", 1, fid=4)
        self.assertEqual(raw, frame(124, 1, u32(4)))
        self.assertEqual(p9.decode_message(raw).fields, {"fid": 4})
        raw = p9.encode_message("Rstat", 2, stat=st)
        self.assertEqual(raw, frame(125, 2, stat_blob))
        self.assertEqual(p9.decode_message(raw).fields["stat"], st)
        raw = p9.encode_message("Rerror", 3, ename="fid not found")
        self.assertEqual(raw, frame(107, 3, p9.pack_str("fid not found")))
        self.assertEqual(p9.decode_message(raw).fields,
                         {"ename": "fid not found"})

    def test_strict_length_and_malformed_payloads(self):
        good = p9.encode_message("Tclunk", 1, fid=1)
        for bad in (b"", b"\x01\x02", good[:-1], good + b"x",
                    b"\x00" * 7, good[:4] + b"\x63" + good[5:]):
            with self.assertRaises(p9.ProtocolError, msg=bad.hex()):
                p9.decode_message(bad)
        oversize = (struct.pack("<IBH", p9.MAX_MSG + 1, 120, 1)
                    + bytes(p9.MAX_MSG + 1 - 7))
        with self.assertRaises(p9.ProtocolError):
            p9.decode_message(oversize)
        malformed = [
            frame(116, 1, u32(1) + u64(0)),                 # Tread short
            frame(117, 1, u32(5) + b"ab"),                  # Rread truncated
            frame(118, 1, u32(1) + u64(0) + u32(3) + b"x"),  # Twrite short
            frame(104, 1, u32(1) + u32(2) + u16(4) + b"A"),  # attach string
            frame(111, 1, u16(1) + bytes(12)),              # Rwalk short qid
            frame(125, 1, u16(200) + b"\x00" * 4),          # Rstat truncated
        ]
        for bad in malformed:
            with self.assertRaises(p9.ProtocolError, msg=bad.hex()):
                p9.decode_message(bad)


class ServerTests(unittest.TestCase):
    def new_client(self, msize=65536):
        srv = p9.FakeFileServer(msize=msize)
        return srv, p9.LoopbackClient(srv, msize=msize)

    def test_server_drops_malformed_and_illegal_tags(self):
        srv = p9.FakeFileServer()
        good = p9.encode_message("Tversion", p9.NOTAG,
                                 msize=8192, version="9P2000")
        self.assertIsNone(srv.handle(b""))
        self.assertIsNone(srv.handle(good[:-1]))
        bad_tag = frame(100, 1, u32(8192) + p9.pack_str("9P2000"))
        self.assertIsNone(srv.handle(bad_tag))
        self.assertEqual(srv.msize, 65536)
        attach_bad = frame(
            104, p9.NOTAG,
            u32(1) + u32(p9.NOFID) + p9.pack_str("u") + p9.pack_str(""))
        self.assertIsNone(srv.handle(attach_bad))
        self.assertEqual(srv.fids, {})
        reply = srv.handle(good)
        msg = p9.decode_message(reply)
        self.assertEqual((msg.type_name, msg.tag), ("Rversion", p9.NOTAG))
        self.assertEqual(msg.fields, {"msize": 8192, "version": "9P2000"})
        self.assertEqual(srv.msize, 8192)
        low = srv.handle(p9.encode_message(
            "Tversion", p9.NOTAG, msize=100, version="9P2000"))
        msg = p9.decode_message(low)
        self.assertEqual((msg.type_name, msg.tag), ("Rerror", p9.NOTAG))
        self.assertIn("at least", msg.fields["ename"])

    def test_version_negotiation_and_strict_client(self):
        srv = p9.FakeFileServer(msize=8192)
        client = p9.LoopbackClient(srv, msize=16384)
        self.assertEqual(client.version(), (8192, "9P2000"))
        self.assertEqual((srv.msize, client.msize), (8192, 8192))
        # Unknown version -> Rversion "unknown" with NOTAG, strict decodable.
        reply = srv.handle(p9.encode_message(
            "Tversion", p9.NOTAG, msize=8192, version="9P2000.u"))
        msg = p9.decode_message(reply)
        self.assertEqual((msg.type_name, msg.tag, msg.fields["version"]),
                         ("Rversion", p9.NOTAG, "unknown"))
        # Client rejects an out-of-range returned msize.
        def bad_msize(raw):
            return p9.encode_message(
                "Rversion", p9.NOTAG, msize=100, version="9P2000")
        with self.assertRaises(p9.ProtocolError):
            p9.LoopbackClient(transport=bad_msize).version()
        # Client rejects a non-NOTAG Rversion at the strict decoder.
        def bad_version_tag(raw):
            return frame(101, 1, u32(8192) + p9.pack_str("9P2000"))
        with self.assertRaises(p9.ProtocolError):
            p9.LoopbackClient(transport=bad_version_tag).version()
        # Unknown version raises NinePError from version().
        def unknown_version(raw):
            return p9.encode_message(
                "Rversion", p9.NOTAG, msize=8192, version="unknown")
        with self.assertRaises(p9.NinePError):
            p9.LoopbackClient(transport=unknown_version).version()

    def test_attach_walk_open_read_stat_clunk(self):
        srv = p9.FakeFileServer()
        srv.add_dir("dir")
        srv.add_file("dir/hello.txt", b"hello 9P2000\n")
        client = p9.LoopbackClient(srv)
        self.assertEqual(client.version(), (65536, "9P2000"))
        qroot = client.attach(1)
        self.assertTrue(qroot.is_dir)
        self.assertEqual(qroot.qtype, p9.QTDIR)
        qids = client.walk(1, 2, ["dir", "hello.txt"])
        self.assertEqual(len(qids), 2)
        self.assertEqual((qids[0].qtype, qids[1].qtype),
                         (p9.QTDIR, p9.QTFILE))
        self.assertEqual(client.open(2, p9.OREAD), qids[1])
        self.assertEqual(client.read_all(2), b"hello 9P2000\n")
        self.assertEqual(client.read(2, 1, 4), b"ello")
        st = client.stat(2)
        self.assertEqual((st.name, st.length, st.qid),
                         ("hello.txt", 13, qids[1]))
        self.assertEqual((st.uid, st.gid, st.muid), ("none", "none", "none"))
        self.assertEqual(st.mode & 0o777, 0o644)
        client.clunk(2)
        with self.assertRaisesRegex(p9.NinePError, "fid not found"):
            client.stat(2)
        self.assertEqual(client.stat(1).name, "")
        client.clunk(1)
        with self.assertRaisesRegex(p9.NinePError, "fid not found"):
            client.clunk(1)
        self.assertEqual(srv.read_file("dir/hello.txt"), b"hello 9P2000\n")

    def test_walk_partial_clone_same_fid_and_errors(self):
        srv = p9.FakeFileServer()
        srv.add_dir("a/b")
        srv.add_file("a/b/f.txt", b"xyz")
        client = p9.LoopbackClient(srv)
        client.version()
        client.attach(1)
        qids = client.walk(1, 2, ["a", "b"])
        self.assertEqual(len(qids), 2)
        # Partial walk returns qids seen but leaves newfid untouched.
        partial = client.walk(2, 3, ["f.txt", "missing", "x"])
        self.assertEqual(len(partial), 1)
        with self.assertRaisesRegex(p9.NinePError, "fid not found"):
            client.stat(3)
        self.assertEqual(client.stat(2).name, "b")
        # Empty walk clones the fid; same-fid walk moves it.
        self.assertEqual(client.walk(2, 4, []), [])
        self.assertEqual(client.stat(4).name, "b")
        moved = client.walk(4, 4, [".."])
        self.assertEqual(len(moved), 1)
        self.assertEqual(client.stat(4).name, "a")
        with self.assertRaisesRegex(p9.NinePError, "fid already in use"):
            client.walk(1, 2, [])
        with self.assertRaisesRegex(p9.NinePError, "fid already in use"):
            client.attach(1)
        with self.assertRaisesRegex(p9.NinePError, "fid not found"):
            client.walk(99, 5, [])

    def test_write_zero_fill_permissions_and_offsets(self):
        srv = p9.FakeFileServer()
        srv.add_file("f", b"abc")
        srv.add_dir("d")
        client = p9.LoopbackClient(srv)
        client.version()
        client.attach(1)
        client.walk(1, 2, ["f"])
        client.open(2, p9.ORDWR)
        self.assertEqual(client.write(2, 2, b"XY"), 2)
        self.assertEqual(client.read_all(2), b"abXY")
        self.assertEqual(client.write(2, 6, b"Z"), 1)
        self.assertEqual(client.read_all(2), b"abXY\x00\x00Z")
        self.assertEqual(client.stat(2).length, 7)
        with self.assertRaisesRegex(p9.NinePError, "offset out of range"):
            client.write(2, 0x100000000, b"x")
        client.clunk(2)
        # Read-only fid refuses write.
        client.walk(1, 3, ["f"])
        client.open(3, p9.OREAD)
        with self.assertRaisesRegex(p9.NinePError, "permission denied"):
            client.write(3, 0, b"q")
        client.clunk(3)
        # Write-only fid refuses read.
        client.walk(1, 4, ["f"])
        client.open(4, p9.OWRITE)
        with self.assertRaisesRegex(p9.NinePError, "permission denied"):
            client.read(4, 0, 1)
        client.clunk(4)
        # Directory refuses write open.
        client.walk(1, 5, ["d"])
        with self.assertRaisesRegex(p9.NinePError, "permission denied"):
            client.open(5, p9.OWRITE)
        client.clunk(5)

    def test_open_guards_orclose_and_truncate(self):
        srv = p9.FakeFileServer()
        srv.add_file("f", b"data")
        srv.add_dir("d")
        client = p9.LoopbackClient(srv)
        client.version()
        client.attach(1)
        client.walk(1, 2, ["f"])
        client.open(2, p9.ORDWR)
        with self.assertRaisesRegex(p9.NinePError, "already open"):
            client.open(2, p9.OREAD)
        client.clunk(2)
        # OTRUNC requires write access.
        client.walk(1, 3, ["f"])
        with self.assertRaisesRegex(p9.NinePError, "permission denied"):
            client.open(3, p9.OREAD | p9.OTRUNC)
        client.open(3, p9.OREAD)
        self.assertEqual(client.read_all(3), b"data")
        client.clunk(3)
        # ORCLOSE removes a file on clunk.
        client.walk(1, 4, ["f"])
        client.open(4, p9.ORDWR | p9.ORCLOSE)
        client.clunk(4)
        self.assertEqual(client.walk(1, 5, ["f"]), [])
        # ORCLOSE on a directory must not remove it.
        qd = client.walk(1, 7, ["d"])[0]
        client.open(7, p9.OREAD | p9.ORCLOSE)
        client.clunk(7)
        self.assertEqual(client.walk(1, 8, ["d"])[0], qd)

    def test_read_clamping_and_oversize_request(self):
        srv, client = self.new_client(msize=256)
        srv.add_file("big", b"A" * 300)
        self.assertEqual(client.version(), (256, "9P2000"))
        client.attach(1)
        client.walk(1, 2, ["big"])
        client.open(2, p9.OREAD)
        first = client.read(2, 0, 1000)
        self.assertEqual(first, b"A" * (256 - 11))
        rest = client.read(2, len(first), 1000)
        self.assertEqual(first + rest, b"A" * 300)
        # A request larger than negotiated msize gets a strict Rerror reply.
        oversized = p9.encode_message(
            "Twrite", 9, fid=2, offset=0, data=b"B" * 300)
        reply = srv.handle(oversized)
        msg = p9.decode_message(reply)
        self.assertEqual((msg.type_name, msg.tag), ("Rerror", 9))
        self.assertIn("exceeds msize 256", msg.fields["ename"])

    def test_client_tag_echo_reply_errors_and_sizes(self):
        srv = p9.FakeFileServer()

        def wrong_tag(raw):
            m = p9.decode_message(raw)
            next_tag = (m.tag + 1) % 0xFFFE + 1
            return p9.encode_message("Rerror", next_tag, ename="wrong")
        client = p9.LoopbackClient(transport=wrong_tag)
        with self.assertRaisesRegex(p9.ProtocolError, "tag mismatch"):
            client.attach(1)

        def rerror(raw):
            m = p9.decode_message(raw)
            return p9.encode_message("Rerror", m.tag, ename="nope")
        client = p9.LoopbackClient(transport=rerror)
        with self.assertRaisesRegex(p9.NinePError, "^nope$"):
            client.attach(1)

        client = p9.LoopbackClient(transport=lambda raw: None)
        with self.assertRaisesRegex(p9.NinePError, "no reply"):
            client.attach(1)

        # Reply over msize is rejected before decode.
        def huge_reply(raw):
            tag = struct.unpack_from("<H", raw, 5)[0]
            return p9.encode_message("Rerror", tag, ename="x" * 300)
        client = p9.LoopbackClient(transport=huge_reply, msize=256)
        with self.assertRaisesRegex(p9.ProtocolError, "reply size"):
            client.attach(1)
        # Outgoing request over msize is rejected before transport.
        calls = []
        client = p9.LoopbackClient(
            transport=lambda raw: calls.append(raw), msize=256)
        with self.assertRaisesRegex(p9.ProtocolError, "message size"):
            client.write(1, 0, b"x" * 300)
        self.assertEqual(calls, [])

    def test_server_read_dir_and_stat(self):
        srv = p9.FakeFileServer()
        srv.add_dir("d")
        srv.add_file("d/a", b"1")
        srv.add_file("d/b", b"22")
        client = p9.LoopbackClient(srv)
        client.version()
        client.attach(1)
        qd = client.walk(1, 2, ["d"])[0]
        self.assertTrue(qd.is_dir)
        client.open(2, p9.OREAD)
        blob = client.read_all(2)
        # Directory read returns packed Stat blobs; use strict Rstat decode
        # by framing one blob at a time.
        names = []
        while blob:
            size = struct.unpack_from("<H", blob, 0)[0]
            blob = blob[2:]
            chunk, blob = blob[:size], blob[size:]
            raw = frame(125, 1, u16(size) + chunk)
            names.append(p9.decode_message(raw).fields["stat"].name)
        self.assertEqual(names, ["a", "b"])
        st = client.stat(2)
        self.assertEqual((st.name, st.qid), ("d", qd))
        self.assertTrue(st.mode & p9.DMDIR)


    def test_client_rejects_wrong_reply_type_and_rwalk_overcount(self):
        # Facade strict client: tag-correct but type-wrong replies and
        # Rwalk counts above nwname fail closed with ProtocolError.
        def wrong_type(raw):
            tag = struct.unpack_from("<IBH", raw, 0)[2]
            return p9.encode_message("Rread", tag, data=b"zz")
        c = p9.LoopbackClient(transport=wrong_type)
        with self.assertRaises(p9.ProtocolError):
            c.stat(1)
        def overcount(raw):
            tag = struct.unpack_from("<IBH", raw, 0)[2]
            return p9.encode_message("Rwalk", tag,
                                     wqlids=[p9.Qid(0, 1, 0)] * 3)
        c2 = p9.LoopbackClient(transport=overcount)
        with self.assertRaises(p9.ProtocolError):
            c2.walk(0, 1, ["a"])
        # The walk ceiling is exported and enforced by the codec.
        self.assertEqual(p9.MAXWELEM, 16)
        with self.assertRaises(p9.ProtocolError):
            p9.encode_message("Twalk", 1, fid=1, newfid=2,
                              wnames=["a"] * 17)

    def test_confined_host_helpers_and_cli_json(self):
        import json
        import subprocess
        # Strict facade inherits the impl's root-confined helpers.
        srv = p9.InMemoryServer()
        with self.assertRaises(ValueError):
            srv.add_file("../escape", b"x")
        with self.assertRaises(ValueError):
            srv.add_dir("a/../b")
        with self.assertRaises(ValueError):
            srv.read_file("a\x00b")
        srv.add_file("dir/a.txt", b"AAA")
        self.assertEqual(srv.read_file("/dir//a.txt"), b"AAA")

        script = os.path.join(os.path.dirname(__file__), "a2_9p.py")

        def run(*args):
            return subprocess.run([sys.executable, "-I", "-B", script,
                                   *args], capture_output=True, timeout=30)

        out = run("--json")
        self.assertEqual(out.returncode, 0)
        self.assertEqual(out.stderr, b"")
        doc = json.loads(out.stdout.decode())
        self.assertEqual(doc["version"]["version"], "9P2000")
        self.assertEqual(doc["read"], "hello 9p2000\n")
        self.assertEqual(doc["path"], "hello.txt")

        out = run("--json", "--path", "dir/a.txt")
        self.assertEqual(out.returncode, 0)
        self.assertEqual(json.loads(out.stdout.decode())["read"], "AAA")

        out = run("--json", "--path", "../hello.txt")
        self.assertEqual(out.returncode, 1)
        self.assertEqual(out.stdout, b"")
        doc = json.loads(out.stderr.decode())
        self.assertIn("escapes", doc["error"])
        self.assertEqual(doc["error_type"], "NinePError")

        out = run("--json", "--path", "missing.txt")
        self.assertEqual(out.returncode, 1)
        self.assertEqual(out.stdout, b"")
        self.assertIn("missing.txt",
                      json.loads(out.stderr.decode())["error"])

        out = run("--json", "--bogus")
        self.assertEqual(out.returncode, 2)
        self.assertEqual(json.loads(out.stderr.decode())["error_type"],
                         "usage")

        out = run("--path", "missing.txt")
        self.assertEqual(out.returncode, 1)
        self.assertEqual(out.stdout, b"")
        self.assertTrue(out.stderr.decode().startswith("error: "))


if __name__ == "__main__":
    unittest.main(verbosity=2)
