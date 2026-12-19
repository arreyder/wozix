#!/usr/bin/env python3
"""Pure-host loopback tests for tools/a2-9p2000.py (A2-2082)."""
import os
import struct
import sys
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(__file__)))
import importlib.util
_spec = importlib.util.spec_from_file_location(
    "a2_9p2000", os.path.join(os.path.dirname(__file__), "a2-9p2000.py"))
p9 = importlib.util.module_from_spec(_spec); _spec.loader.exec_module(p9)


class CodecTests(unittest.TestCase):
    def roundtrip(self, type_name, tag=7, **kw):
        raw = p9.encode_message(type_name, tag, **kw)
        size, tid, rtag = struct.unpack_from("<IBH", raw, 0)
        self.assertEqual(size, len(raw))
        self.assertEqual(rtag, tag)
        self.assertEqual(tid, p9.MESSAGES[type_name])
        m = p9.decode_message(raw)
        self.assertEqual(m.type_name, type_name); self.assertEqual(m.tag, tag)
        return m

    def test_version(self):
        m = self.roundtrip("Tversion", msize=8192, version="9P2000")
        self.assertEqual(m.fields, {"msize": 8192, "version": "9P2000"})

    def test_attach_open_create(self):
        m = self.roundtrip("Tattach", fid=3, afid=p9.NOFID, uname="u", aname="")
        self.assertEqual(m.fields["fid"], 3)
        m = self.roundtrip("Topen", fid=3, mode=p9.OREAD)
        self.assertEqual(m.fields["mode"], 0)
        m = self.roundtrip("Tcreate", fid=3, name="f", perm=0o644, mode=p9.ORDWR)
        self.assertEqual(m.fields["name"], "f")
        q = p9.Qid(1, 2, p9.QTDIR)
        m = self.roundtrip("Ropen", qid=q, iounit=0)
        self.assertEqual(m.fields["qid"], q)

    def test_walk_read_write(self):
        q1, q2 = p9.Qid(0, 1, 0), p9.Qid(0, 2, p9.QTDIR)
        m = self.roundtrip("Twalk", fid=1, newfid=2, wnames=["a", "..", "b"])
        self.assertEqual(m.fields["wnames"], ["a", "..", "b"])
        m = self.roundtrip("Rwalk", wqlids=[q1, q2])
        self.assertEqual(m.fields["wqlids"], [q1, q2])
        m = self.roundtrip("Tread", fid=1, offset=5, count=99)
        self.assertEqual(m.fields["offset"], 5)
        m = self.roundtrip("Rread", data=b"abc\x00def")
        self.assertEqual(m.fields["data"], b"abc\x00def")
        m = self.roundtrip("Twrite", fid=1, offset=0, data=b"xy")
        self.assertEqual(m.fields["data"], b"xy")
        m = self.roundtrip("Rwrite", count=2)
        self.assertEqual(m.fields["count"], 2)

    def test_clunk_stat_flush_error(self):
        self.roundtrip("Tclunk", fid=9)
        self.roundtrip("Rclunk")
        self.roundtrip("Tremove", fid=9); self.roundtrip("Rremove")
        self.roundtrip("Tstat", fid=9)
        self.roundtrip("Tflush", oldtag=42); self.roundtrip("Rflush")
        m = self.roundtrip("Rerror", ename="fid not found")
        self.assertEqual(m.fields["ename"], "fid not found")
        m = self.roundtrip("Tauth", afid=1, uname="u", aname="a")
        self.assertEqual(m.fields["uname"], "u")

    def test_stat_roundtrip(self):
        st = p9.Stat(3, 1, p9.Qid(0, 7, p9.QTDIR), p9.DMDIR | 0o755,
                     111, 222, 0, "dir", "u", "g", "m")
        raw = st.pack()
        got, end = p9.Stat.unpack(raw, 0)
        self.assertEqual(end, len(raw)); self.assertEqual(got, st)
        # size field excludes itself
        self.assertEqual(struct.unpack_from("<H", raw, 0)[0], len(raw) - 2)
        self.roundtrip("Rstat", stat=st)
        self.roundtrip("Twstat", fid=4, stat=st)

    def test_wire_layout(self):
        # Tversion: size type tag msize strlen+bytes, all little-endian
        raw = p9.encode_message("Tversion", 1, msize=1024, version="9P2000")
        self.assertEqual(raw[:4], struct.pack("<I", len(raw)))
        self.assertEqual(raw[4], 100); self.assertEqual(raw[5:7], struct.pack("<H", 1))
        self.assertEqual(raw[7:11], struct.pack("<I", 1024))
        self.assertEqual(raw[11:], b"\x06\x009P2000")

    def test_qid_exact_bytes_from_spec(self):
        # 9P2000 stat(5)/fcall.h: qid = type[1] vers[4] path[8] (A2-2087).
        q = p9.Qid(vers=0x11223344, path=0x5566778899AABBCC, qtype=0x80)
        spec = struct.pack("<BIQ", 0x80, 0x11223344, 0x5566778899AABBCC)
        self.assertEqual(q.pack(), spec)
        got, end = p9.Qid.unpack(spec, 0)
        self.assertEqual((got.qtype, got.vers, got.path),
                         (0x80, 0x11223344, 0x5566778899AABBCC))
        self.assertEqual(end, 13)

    def test_qid_bearing_messages_exact_bytes(self):
        # Build expected frames from the spec with struct.pack only,
        # independent of the codec under test (red-first for A2-2087).
        spec_qid = struct.pack("<BIQ", 0x80, 0xA1B2C3D4, 0x0102030405060708)
        q = p9.Qid(vers=0xA1B2C3D4, path=0x0102030405060708, qtype=0x80)
        def frame(tid, tag, payload):
            return struct.pack("<IBH", 7 + len(payload), tid, tag) + payload
        # Rattach(105): qid
        raw = p9.encode_message("Rattach", 9, qid=q)
        self.assertEqual(raw, frame(105, 9, spec_qid))
        m = p9.decode_message(frame(105, 9, spec_qid))
        self.assertEqual(m.fields["qid"], q)
        # Rwalk(111): nwqid[2] + each qid
        raw = p9.encode_message("Rwalk", 3, wqlids=[q, q])
        self.assertEqual(raw, frame(111, 3, struct.pack("<H", 2) + spec_qid + spec_qid))
        m = p9.decode_message(frame(111, 3, struct.pack("<H", 1) + spec_qid))
        self.assertEqual(m.fields["wqlids"], [q])
        # Ropen(113) / Rcreate(115): qid + iounit[4]
        for name, tid in (("Ropen", 113), ("Rcreate", 115)):
            raw = p9.encode_message(name, 4, qid=q, iounit=8192)
            self.assertEqual(raw, frame(tid, 4, spec_qid + struct.pack("<I", 8192)))
            m = p9.decode_message(frame(tid, 4, spec_qid + struct.pack("<I", 77)))
            self.assertEqual(m.fields["qid"], q)
            self.assertEqual(m.fields["iounit"], 77)
        # Rstat(125): stat = size[2](excl. itself) type[2] dev[4] qid mode[4] ...
        body = (struct.pack("<HI", 3, 1) + spec_qid
                + struct.pack("<IIIQ", p9.DMDIR | 0o755, 111, 222, 0)
                + b"".join(p9.pack_str(s) for s in ("dir", "u", "g", "m")))
        stat_blob = struct.pack("<H", len(body)) + body
        st = p9.Stat(3, 1, q, p9.DMDIR | 0o755, 111, 222, 0, "dir", "u", "g", "m")
        raw = p9.encode_message("Rstat", 5, stat=st)
        self.assertEqual(raw, frame(125, 5, stat_blob))
        m = p9.decode_message(frame(125, 5, stat_blob))
        self.assertEqual(m.fields["stat"].qid, q)
        self.assertEqual(m.fields["stat"].name, "dir")

    def test_rejects_bad_frames(self):
        good = p9.encode_message("Tclunk", 1, fid=1)
        with self.assertRaises(p9.ProtocolError):
            p9.decode_message(good[:-1])                      # truncated
        with self.assertRaises(p9.ProtocolError):
            p9.decode_message(good + b"x")                    # size mismatch
        bad = bytearray(good); bad[4] = 99                    # unknown type
        with self.assertRaises(p9.ProtocolError):
            p9.decode_message(bytes(bad))
        with self.assertRaises(p9.ProtocolError):
            p9.decode_message(b"\x01\x02")                    # too short
        bad2 = bytearray(good); struct.pack_into("<I", bad2, 0, 3)
        with self.assertRaises(p9.ProtocolError):
            p9.decode_message(bytes(bad2))                    # size < header
        # server drops untaggable frames instead of crashing
        self.assertIsNone(p9.InMemoryServer().handle(b"\x01\x02"))


class ServerTests(unittest.TestCase):
    def setUp(self):
        self.srv = p9.InMemoryServer()
        self.srv.add_file("hello.txt", b"hello 9p2000\n")
        self.srv.add_dir("dir/sub")
        self.srv.add_file("dir/a.txt", b"AAA")
        self.c = p9.LoopbackClient(self.srv)
        self.c.version(); self.c.attach(0)

    def test_read_file(self):
        q = self.c.walk(0, 1, ["hello.txt"])
        self.assertEqual(len(q), 1); self.assertFalse(q[0].is_dir)
        self.c.open(1)
        self.assertEqual(self.c.read_all(1), b"hello 9p2000\n")
        self.assertEqual(self.c.read(1, 100, 10), b"")  # EOF
        self.c.clunk(1)

    def test_walk_dotdot_and_partial(self):
        self.c.walk(0, 1, ["dir", "sub"])
        q = self.c.walk(1, 2, [".."])
        self.assertEqual(len(q), 1)
        st = self.c.stat(2); self.assertEqual(st.name, "dir")
        # partial walk: second element missing -> 1 qid, newfid not created
        q = self.c.walk(0, 3, ["dir", "nope", "x"])
        self.assertEqual(len(q), 1)
        with self.assertRaises(p9.NinePError):
            self.c.stat(3)

    def test_write_and_create(self):
        self.c.walk(0, 1, ["dir"])
        self.c.create(1, "new.txt", 0o644, p9.ORDWR)
        self.assertEqual(self.c.write(1, 0, b"data"), 4)
        self.assertEqual(self.c.write(1, 6, b"!"), 1)   # zero-fill gap
        self.c.clunk(1)
        self.assertEqual(self.srv.read_file("dir/new.txt"), b"data\x00\x00!")
        with self.assertRaises(p9.NinePError):          # create existing
            self.c.walk(0, 1, ["dir"]); self.c.create(1, "new.txt", 0o644)

    def test_write_permission(self):
        self.c.walk(0, 1, ["hello.txt"]); self.c.open(1, p9.OREAD)
        with self.assertRaises(p9.NinePError):
            self.c.write(1, 0, b"no")
        with self.assertRaises(p9.NinePError):          # read unopened fid
            self.c.walk(0, 2, ["hello.txt"]); self.c.read(2, 0, 1)

    def test_stat_fields(self):
        self.c.walk(0, 1, ["dir", "a.txt"])
        st = self.c.stat(1)
        self.assertEqual(st.name, "a.txt"); self.assertEqual(st.length, 3)
        self.assertFalse(st.qid.is_dir); self.assertEqual(st.mode & 0o777, 0o644)
        self.c.clunk(1)
        self.c.walk(0, 1, ["dir"])
        st = self.c.stat(1)
        self.assertTrue(st.qid.is_dir); self.assertTrue(st.mode & p9.DMDIR)

    def test_dir_read(self):
        self.c.walk(0, 1, ["dir"]); self.c.open(1, p9.OREAD)
        blob = self.c.read_all(1)
        names = []
        off = 0
        while off < len(blob):
            st, off = p9.Stat.unpack(blob, off); names.append(st.name)
        self.assertEqual(names, ["a.txt", "sub"])

    def test_remove_and_clunk_errors(self):
        self.c.walk(0, 1, ["hello.txt"]); self.c.remove(1)
        q = self.c.walk(0, 2, ["hello.txt"])
        self.assertEqual(q, [])                          # gone
        with self.assertRaises(p9.NinePError):
            self.c.clunk(99)                             # unknown fid
        with self.assertRaises(p9.NinePError):
            self.c.attach(0)                             # fid in use

    def test_wstat_truncate(self):
        self.c.walk(0, 1, ["hello.txt"])
        st = self.c.stat(1); st.length = 5; st.mode = 0o600
        self.c.wstat(1, st)
        self.assertEqual(self.srv.read_file("hello.txt"), b"hello")
        self.assertEqual(self.c.stat(1).mode & 0o777, 0o600)

    def test_open_dir_for_write_rejected(self):
        self.c.walk(0, 1, ["dir"])
        with self.assertRaises(p9.NinePError):
            self.c.open(1, p9.OWRITE)
        with self.assertRaises(p9.NinePError):
            self.c.open(1, p9.ORDWR)

    def test_open_otrunc_without_write_rejected(self):
        self.c.walk(0, 1, ["hello.txt"])
        with self.assertRaises(p9.NinePError):
            self.c.open(1, p9.OREAD | p9.OTRUNC)
        self.assertEqual(self.srv.read_file("hello.txt"), b"hello 9p2000\n")
        # with write permission it truncates
        q = self.c.walk(0, 2, ["hello.txt"])
        self.c.open(2, p9.OWRITE | p9.OTRUNC)
        self.assertEqual(self.srv.read_file("hello.txt"), b"")

    def test_orclose_removes_on_clunk(self):
        self.c.walk(0, 1, ["hello.txt"])
        self.c.open(1, p9.OWRITE | p9.ORCLOSE)
        self.c.clunk(1)
        self.assertEqual(self.c.walk(0, 2, ["hello.txt"]), [])

    def test_orclose_dir_open_survives_clunk(self):
        # open(5): illegal to remove a directory on close (A2-2098/A2-2102)
        self.c.walk(0, 1, ["dir"])
        self.c.open(1, p9.OREAD | p9.ORCLOSE)
        self.c.clunk(1)
        q = self.c.walk(0, 2, ["dir", "sub"])
        self.assertEqual(len(q), 2)  # dir and its child still walkable

    def test_orclose_created_dir_survives_clunk(self):
        self.c.walk(0, 1, ["dir"])
        self.c.create(1, "newdir", p9.DMDIR | 0o755, p9.OREAD | p9.ORCLOSE)
        self.c.clunk(1)
        q = self.c.walk(0, 2, ["dir", "newdir"])
        self.assertEqual(len(q), 2)  # created dir still walkable

    def test_version_negotiation(self):
        srv = p9.InMemoryServer()
        raw = srv.handle(p9.encode_message("Tversion", 1, msize=999999, version="9P2000.u"))
        m = p9.decode_message(raw)
        self.assertEqual(m.fields["version"], "unknown")  # no common version (version(5))


class TcpLoopbackTests(unittest.TestCase):
    def test_tcp_roundtrip_and_loopback_only(self):
        srv = p9.InMemoryServer(); srv.add_file("f", b"tcp!")
        thread, port, stop = p9.serve_tcp_loopback(srv)
        try:
            transport = p9.tcp_transport("127.0.0.1", port)
            c = p9.LoopbackClient(transport=transport)
            c.version(); c.attach(0); c.walk(0, 1, ["f"]); c.open(1)
            self.assertEqual(c.read_all(1), b"tcp!")
            transport.sock.close()
        finally:
            stop.set(); thread.join(timeout=5)
        with self.assertRaises(ValueError):
            p9.serve_tcp_loopback(p9.InMemoryServer(), host="8.8.8.8")
        with self.assertRaises(ValueError):
            p9.tcp_transport("203.0.113.1", 564)


if __name__ == "__main__":
    unittest.main(verbosity=2)
