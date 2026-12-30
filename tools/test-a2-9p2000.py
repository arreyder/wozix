#!/usr/bin/env python3
"""Pure-host loopback tests for tools/a2-9p2000.py (A2-2082)."""
import os
import socket
import struct
import sys
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(__file__)))
import importlib.util
_spec = importlib.util.spec_from_file_location(
    "a2_9p2000", os.path.join(os.path.dirname(__file__), "a2-9p2000.py"))
p9 = importlib.util.module_from_spec(_spec)
sys.modules[_spec.name] = p9
_spec.loader.exec_module(p9)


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

    def test_truncated_and_trailing_all_message_families(self):
        samples = [
            ("Tversion", dict(msize=8192, version="9P2000")),
            ("Rversion", dict(msize=8192, version="9P2000")),
            ("Tattach", dict(fid=1, uname="u", aname="/")),
            ("Rattach", dict(qid=p9.Qid(0, 1, 0))),
            ("Twalk", dict(fid=1, newfid=2, wnames=["a", "b"])),
            ("Rwalk", dict(wqlids=[p9.Qid(0, 1, 0)])),
            ("Topen", dict(fid=1, mode=p9.OREAD)),
            ("Ropen", dict(qid=p9.Qid(0, 1, 0), iounit=0)),
            ("Tread", dict(fid=1, offset=0, count=10)),
            ("Rread", dict(data=b"abc")),
            ("Twrite", dict(fid=1, offset=0, data=b"abc")),
            ("Rwrite", dict(count=3)),
            ("Tclunk", dict(fid=1)), ("Rclunk", {}),
            ("Tstat", dict(fid=1)), ("Rstat", dict(stat=p9.Stat())),
            ("Rerror", dict(ename="boom")),
        ]
        for name, kw in samples:
            raw = p9.encode_message(name, 7, **kw)
            self.assertEqual(p9.decode_message(raw).type_name, name)
            for cut in (0, 1, 4, 6, len(raw) - 1):
                with self.assertRaises(p9.ProtocolError):
                    p9.decode_message(raw[:cut])
            with self.assertRaises(p9.ProtocolError):
                p9.decode_message(raw + b"x")

    def test_malformed_payloads_and_size_ceiling(self):
        def frame(tid, payload):
            return struct.pack("<IBH", 7 + len(payload), tid, 1) + payload
        with self.assertRaises(p9.ProtocolError):
            p9.encode_message("NoSuchMessage", 1)
        with self.assertRaises(p9.ProtocolError):
            p9.decode_message(frame(99, b""))                  # unknown type id
        # Tattach string length runs past the payload.
        with self.assertRaises(p9.ProtocolError):
            p9.decode_message(frame(104, struct.pack("<IIH", 1, p9.NOFID, 5) + b"ab"))
        # Rattach qid truncated at 12 of 13 bytes.
        with self.assertRaises(p9.ProtocolError):
            p9.decode_message(frame(105, b"\x00" * 12))
        # Rread count claims more bytes than the frame contains.
        with self.assertRaises(p9.ProtocolError):
            p9.decode_message(frame(117, struct.pack("<I", 10)))
        # Rstat size field runs past the frame.
        with self.assertRaises(p9.ProtocolError):
            p9.decode_message(frame(125, struct.pack("<H", 100) + b"\x00" * 3))
        # Size ceiling applies on encode and decode (MIN_MSIZE is separate).
        self.assertEqual(p9.MIN_MSIZE, 256)
        with self.assertRaises(p9.ProtocolError):
            p9.encode_message("Rread", 1, data=b"x" * p9.MAX_MSG)
        oversize = struct.pack("<IBH", p9.MAX_MSG + 1, 105, 1) + b"\x00" * (p9.MAX_MSG - 6)
        with self.assertRaises(p9.ProtocolError):
            p9.decode_message(oversize)

    def test_walk_element_ceiling(self):
        # walk(5): nwname/nwqid are at most 16 in both directions.
        self.assertEqual(p9.MAXWELEM, 16)
        ok = p9.encode_message("Twalk", 1, fid=1, newfid=2,
                                wnames=["a"] * 16)
        self.assertEqual(len(p9.decode_message(ok).fields["wnames"]), 16)
        with self.assertRaises(p9.ProtocolError):
            p9.encode_message("Twalk", 1, fid=1, newfid=2,
                              wnames=["a"] * 17)
        with self.assertRaises(p9.ProtocolError):
            p9.encode_message("Rwalk", 1, wqlids=[p9.Qid(0, 1, 0)] * 17)
        def frame(tid, payload):
            return struct.pack("<IBH", 7 + len(payload), tid, 1) + payload
        names17 = struct.pack("<IIH", 1, 2, 17) + b"".join(
            struct.pack("<H", 1) + b"a" for _ in range(17))
        with self.assertRaises(p9.ProtocolError):
            p9.decode_message(frame(110, names17))
        qids17 = struct.pack("<H", 17) + p9.Qid(0, 1, 0).pack() * 17
        with self.assertRaises(p9.ProtocolError):
            p9.decode_message(frame(111, qids17))

    def test_encode_range_checks_fail_closed(self):
        # Out-of-range integers raise ProtocolError (never struct.error)
        # and are never silently masked into a different wire value.
        bad_calls = [
            lambda: p9.encode_message("Tclunk", 0x10000, fid=1),
            lambda: p9.encode_message("Tclunk", -1, fid=1),
            lambda: p9.encode_message("Tclunk", True, fid=1),
            lambda: p9.encode_message("Tclunk", 1, fid=-1),
            lambda: p9.encode_message("Tclunk", 1, fid=2 ** 32),
            lambda: p9.encode_message("Tread", 1, fid=1, offset=-1, count=1),
            lambda: p9.encode_message("Tread", 1, fid=1, offset=0, count=2 ** 32),
            lambda: p9.encode_message("Topen", 1, fid=1, mode=256),
            lambda: p9.encode_message("Topen", 1, fid=1, mode=-1),
            lambda: p9.encode_message("Tcreate", 1, fid=1, name="x",
                                      perm=0, mode=256),
            lambda: p9.encode_message("Tflush", 1, oldtag=0x10000),
            lambda: p9.Qid(0, 2 ** 64, 0).pack(),
            lambda: p9.Qid(0, -1, 0).pack(),
            lambda: p9.Stat(length=2 ** 64).pack(),
            # Each string fits, but the stat body overflows its u16 size.
            lambda: p9.Stat(name="x" * 20000, uid="u" * 20000,
                            gid="g" * 20000, muid="m" * 20000).pack(),
        ]
        for call in bad_calls:
            with self.assertRaises(p9.ProtocolError):
                call()
        # Boundary values still encode exactly.
        m = p9.decode_message(p9.encode_message(
            "Tclunk", 0xFFFE, fid=p9.NOFID))
        self.assertEqual((m.tag, m.fields["fid"]), (0xFFFE, p9.NOFID))

    def test_encode_unknown_kwargs_fail_closed(self):
        valid = {
            "Tversion": (0xFFFF, dict(msize=8192, version="9P2000")),
            "Rflush": (1, {}), "Rclunk": (1, {}), "Rremove": (1, {}),
            "Rwstat": (1, {}), "Tclunk": (1, dict(fid=1)),
            "Rwrite": (1, dict(count=3)), "Rerror": (1, dict(ename="e")),
            "Topen": (1, dict(fid=1, mode=0)),
            "Twrite": (1, dict(fid=1, offset=0, data=b"x")),
            "Rstat": (1, dict(stat=p9.Stat())),
        }
        for type_name, (tag, kw) in valid.items():
            with self.assertRaises(p9.ProtocolError, msg=type_name):
                p9.encode_message(type_name, tag, bogus_field=1, **kw)
            p9.encode_message(type_name, tag, **kw)
        with self.assertRaises(p9.ProtocolError) as cm:
            p9.encode_message("Tversion", 0xFFFF, msize=8192,
                              version="9P2000", mszie=8192)
        self.assertIn("unknown field", str(cm.exception))
        with self.assertRaises(p9.ProtocolError):
            p9.encode_message("Rflush", 1, extra=None)

    def test_host_helper_file_data_bounds(self):
        srv = p9.InMemoryServer()
        for bad in (5, True, "abc", None, [1, 2]):
            with self.assertRaises(ValueError, msg=repr(bad)):
                srv.add_file("bad", bad)
        self.assertEqual(srv.root.children, {})
        srv.add_file("ok", memoryview(b"xy"))
        srv.add_file("ok2", bytearray(b"z"))
        self.assertEqual(srv.read_file("ok"), b"xy")
        self.assertEqual(srv.read_file("ok2"), b"z")
        with self.assertRaisesRegex(ValueError, "already exists"):
            srv.add_file("ok", b"new")
        self.assertEqual(srv.read_file("ok"), b"xy")
        srv.add_dir("d")
        srv.add_file("d/x", b"x")
        with self.assertRaisesRegex(ValueError, "already exists"):
            srv.add_file("d/x", b"y")
        with self.assertRaisesRegex(ValueError, "already exists"):
            srv.add_file("d", b"z")
        srv.add_file("f", b"f")
        for call in (lambda: srv.add_dir("f/sub"),
                     lambda: srv.add_dir("f"),
                     lambda: srv.add_file("f/sub", b"x"),
                     lambda: srv.read_file("f/sub")):
            with self.assertRaisesRegex(ValueError, "not a directory"):
                call()
        with self.assertRaisesRegex(ValueError, "directory"):
            srv.read_file("d")
        with self.assertRaisesRegex(ValueError, "not found"):
            srv.read_file("missing")
        with self.assertRaises(ValueError):
            srv.read_file("")
        # MAX_FILE_SIZE bounds validated helper file data fail-closed.
        orig = p9.MAX_FILE_SIZE
        try:
            p9.MAX_FILE_SIZE = 4
            capped = p9.InMemoryServer()
            with self.assertRaisesRegex(ValueError, "MAX_FILE_SIZE"):
                capped.add_file("big", b"12345")
            with self.assertRaisesRegex(ValueError, "MAX_FILE_SIZE"):
                capped.add_file("bigba", bytearray(b"12345"))
            with self.assertRaisesRegex(ValueError, "MAX_FILE_SIZE"):
                capped.add_file("bigmv", memoryview(b"12345678").cast("Q"))
            self.assertEqual(capped.root.children, {})
            capped.add_file("edge", b"1234")
            capped.add_file("edgemv", memoryview(b"1234").cast("I"))
            self.assertEqual(capped.read_file("edge"), b"1234")
            self.assertEqual(capped.read_file("edgemv"), b"1234")
        finally:
            p9.MAX_FILE_SIZE = orig

    def test_main_json_output(self):
        import json
        import subprocess
        script = os.path.join(os.path.dirname(__file__), "a2-9p2000.py")
        out = subprocess.run([sys.executable, "-I", "-B", script, "--json"],
                             capture_output=True, timeout=30, check=True)
        doc = json.loads(out.stdout.decode())
        self.assertEqual(doc["version"]["version"], "9P2000")
        self.assertEqual(doc["read"], "hello 9p2000\n")
        self.assertEqual(doc["stat"]["name"], "hello.txt")
        self.assertEqual(doc["stat"]["length"], 13)
        self.assertEqual(doc["path"], "hello.txt")
        self.assertEqual(out.stderr, b"")

    def test_main_json_error_and_usage_codes(self):
        import json
        import subprocess
        script = os.path.join(os.path.dirname(__file__), "a2-9p2000.py")

        def run(*args):
            return subprocess.run([sys.executable, "-I", "-B", script,
                                   *args], capture_output=True, timeout=30)

        # Missing file: error JSON on stderr only, exit 1, empty stdout.
        out = run("--json", "--path", "missing.txt")
        self.assertEqual(out.returncode, 1)
        self.assertEqual(out.stdout, b"")
        doc = json.loads(out.stderr.decode())
        self.assertIn("missing.txt", doc["error"])
        self.assertEqual(doc["error_type"], "NinePError")
        # Traversal path fails the same way and never reads outside root.
        out = run("--json", "--path", "../hello.txt")
        self.assertEqual(out.returncode, 1)
        self.assertEqual(out.stdout, b"")
        self.assertIn("escapes", json.loads(out.stderr.decode())["error"])
        # Unknown argument: usage exit 2, still JSON on stderr.
        out = run("--json", "--bogus")
        self.assertEqual(out.returncode, 2)
        self.assertEqual(json.loads(out.stderr.decode())["error_type"],
                         "usage")
        # Without --json the same failure is a plain stderr line, exit 1.
        out = run("--path", "missing.txt")
        self.assertEqual(out.returncode, 1)
        self.assertEqual(out.stdout, b"")
        self.assertTrue(out.stderr.decode().startswith("error: "))
        # Nested --path success round-trips through walk/open/read/stat.
        out = run("--json", "--path", "dir/a.txt")
        self.assertEqual(out.returncode, 0)
        self.assertEqual(json.loads(out.stdout.decode())["read"], "AAA")

    def test_host_helper_path_confinement(self):
        srv = p9.InMemoryServer()
        srv.add_file("dir/a.txt", b"AAA")
        for bad in ("../escape", "dir/../escape", "./x", "dir/./x",
                    "a/\x00b"):
            with self.assertRaises(ValueError, msg=bad):
                srv.add_dir(bad)
            with self.assertRaises(ValueError, msg=bad):
                srv.add_file(bad, b"x")
            with self.assertRaises(ValueError, msg=bad):
                srv.read_file(bad)
        with self.assertRaises(ValueError):
            srv.add_file("", b"x")
        with self.assertRaises(ValueError):
            srv.add_file("dir/..", b"x")
        # Leading/repeated slashes stay confined under the root.
        srv.add_file("/dir//b.txt", b"B")
        self.assertEqual(srv.read_file("dir/b.txt"), b"B")
        self.assertEqual(srv.read_file("dir/a.txt"), b"AAA")

    def test_walk_separator_and_root_dotdot_confinement(self):
        srv = p9.InMemoryServer()
        srv.add_file("dir/hello.txt", b"hi")
        c = p9.LoopbackClient(srv)
        c.version(); c.attach(0)
        # '..' at the root is confined: it resolves to the root itself.
        qids = c.walk(0, 0, [".."])
        self.assertEqual(len(qids), 1)
        self.assertEqual(qids[0].qtype, p9.QTDIR)
        # A wname containing '/' never resolves to a nested node.
        self.assertEqual(c.walk(0, 1, ["dir/hello.txt"]), [])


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

    def test_wstat_extend_zero_fills_and_caps(self):
        self.c.walk(0, 1, ["hello.txt"])
        st = self.c.stat(1); st.length = 16; st.mode = 0xFFFFFFFF
        self.c.wstat(1, st)
        self.assertEqual(self.srv.read_file("hello.txt"),
                         b"hello 9p2000\n\x00\x00\x00")
        # Extending past MAX_FILE_SIZE fails closed and changes nothing.
        st = self.c.stat(1); st.length = p9.MAX_FILE_SIZE + 1
        st.mode = 0xFFFFFFFF
        with self.assertRaises(p9.NinePError):
            self.c.wstat(1, st)
        self.assertEqual(len(self.srv.read_file("hello.txt")), 16)

    def test_client_flush_roundtrip_and_notag_rejected(self):
        self.c.flush(42)
        self.c.flush(0)
        with self.assertRaises(p9.ProtocolError):
            self.c.flush(p9.NOTAG)
        with self.assertRaises(p9.ProtocolError):
            self.c.flush(0x10000)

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

    def test_msize_negotiation_validation_and_version_reset(self):
        for bad in (0, 255, p9.MAX_MSG + 1, True, "256"):
            with self.assertRaises(ValueError):
                p9.InMemoryServer(msize=bad)
            with self.assertRaises(ValueError):
                p9.LoopbackClient(p9.InMemoryServer(), msize=bad)
        srv = p9.InMemoryServer(msize=1024)
        c = p9.LoopbackClient(srv, msize=512)
        self.assertEqual(c.version(), (512, "9P2000"))
        self.assertEqual(srv.msize, 512)
        srv2 = p9.InMemoryServer(msize=1024)
        c2 = p9.LoopbackClient(srv2, msize=4096)
        self.assertEqual(c2.version(), (1024, "9P2000"))  # server caps offer
        srv3 = p9.InMemoryServer(msize=1024)
        reply = srv3.handle(p9.encode_message("Tversion", 1, msize=255, version="9P2000"))
        m = p9.decode_message(reply)
        self.assertEqual(m.type_name, "Rerror")
        self.assertIn("msize", m.fields["ename"])
        # Unknown version remains Rversion "unknown" even with a large offer.
        m = p9.decode_message(srv3.handle(
            p9.encode_message("Tversion", 2, msize=p9.MAX_MSG + 1, version="9P2000.u")))
        self.assertEqual((m.type_name, m.fields["version"]), ("Rversion", "unknown"))
        # Client rejects a server that answers version "unknown".
        def bad_version(raw):
            req = p9.decode_message(raw)
            return p9.encode_message("Rversion", req.tag, msize=1024, version="unknown")
        with self.assertRaises(p9.NinePError):
            p9.LoopbackClient(transport=bad_version).version()
        # Tversion resets fid state on the server.
        srv4 = p9.InMemoryServer()
        c4 = p9.LoopbackClient(srv4)
        c4.version(); c4.attach(0)
        c4.version()
        with self.assertRaises(p9.NinePError):
            c4.stat(0)

    def test_msize_limits_on_read_write_and_directory(self):
        data = bytes(range(256)) * 4
        srv = p9.InMemoryServer(msize=256)
        srv.add_file("blob", data)
        d = srv.add_dir("d")
        for i in range(12):
            srv.add_file(f"d/f{i}", b"")
        c = p9.LoopbackClient(srv, msize=512)
        self.assertEqual(c.version()[0], 256)
        c.attach(0)
        c.walk(0, 1, ["blob"]); c.open(1, p9.OREAD)
        first = c.read(1, 0, 1000)
        self.assertEqual(len(first), 256 - 11)
        self.assertEqual(first, data[:256 - 11])
        self.assertEqual(len(p9.encode_message("Rread", 1, data=first)), 256)
        self.assertEqual(c.read_all(1, chunk=1000), data)
        # Directory reads use the same msize clamp.
        c.walk(0, 2, ["d"]); c.open(2, p9.OREAD)
        d0 = c.read(2, 0, 1000)
        self.assertLessEqual(len(d0), 256 - 11)
        c.clunk(2)
        # Twrite boundary: max frame is 256 B, overhead 4+1+2+4+8+4 = 23.
        c.walk(0, 3, ["blob"]); c.open(3, p9.ORDWR)
        max_write = 256 - 23
        with self.assertRaises(p9.ProtocolError):
            c.write(3, 0, b"x" * (max_write + 1))
        big = p9.encode_message("Twrite", 9, fid=3, offset=0, data=b"x" * (max_write + 1))
        self.assertEqual(len(big), 257)
        m = p9.decode_message(srv.handle(big))
        self.assertEqual(m.type_name, "Rerror")
        self.assertIn("exceeds msize", m.fields["ename"])
        self.assertEqual(srv.read_file("blob"), data)
        self.assertEqual(c.write(3, 0, b"y" * max_write), max_write)
        self.assertEqual(srv.read_file("blob")[:max_write], b"y" * max_write)
        # Offsets beyond the Wozix 32-bit range fail closed, not MemoryError.
        far = p9.encode_message("Twrite", 11, fid=3, offset=1 << 33, data=b"z")
        m = p9.decode_message(srv.handle(far))
        self.assertEqual(m.type_name, "Rerror")
        self.assertIn("offset", m.fields["ename"])

    def test_walk_same_fid_and_newfid_in_use(self):
        self.c.walk(0, 0, ["dir"])
        self.assertEqual(self.c.stat(0).name, "dir")
        q = self.c.walk(0, 0, [".."])
        self.assertEqual(len(q), 1)
        self.assertEqual(self.c.stat(0).name, "")
        self.c.walk(0, 1, ["dir"])
        with self.assertRaises(p9.NinePError):
            self.c.walk(0, 1, ["hello.txt"])              # newfid already in use
        q = self.c.walk(0, 0, ["nope"])
        self.assertEqual(q, [])                            # failed walk keeps fid
        self.assertEqual(self.c.stat(0).name, "")


    def test_client_rejects_wrong_reply_type_and_rwalk_overcount(self):
        # A reply of the wrong Rtype (tag-correct) is a ProtocolError,
        # not a KeyError crash on a missing field.
        def wrong_type(raw):
            tag = struct.unpack_from("<IBH", raw, 0)[2]
            return p9.encode_message("Rread", tag, data=b"zz")
        c = p9.LoopbackClient(transport=wrong_type)
        with self.assertRaises(p9.ProtocolError):
            c.stat(1)
        # Rwalk may return at most nwqid <= nwname qids.
        def overcount(raw):
            tag = struct.unpack_from("<IBH", raw, 0)[2]
            return p9.encode_message("Rwalk", tag,
                                     wqlids=[p9.Qid(0, 1, 0)] * 3)
        c2 = p9.LoopbackClient(transport=overcount)
        with self.assertRaises(p9.ProtocolError):
            c2.walk(0, 1, ["a"])

    def test_write_huge_sparse_offset_rejected_without_allocating(self):
        q = self.c.walk(0, 1, ["hello.txt"])
        self.assertEqual(len(q), 1)
        self.c.open(1, p9.ORDWR)
        with self.assertRaises(p9.NinePError):
            self.c.write(1, p9.MAX_FILE_SIZE, b"x")
        # The file is untouched by the rejected write.
        self.assertEqual(self.srv.read_file("hello.txt"),
                         b"hello 9p2000\n")

    def test_server_survives_dispatch_codec_error(self):
        # A directory entry whose stat cannot be packed (name longer
        # than a u16 string) makes the directory-read dispatch raise
        # ProtocolError; handle() must answer Rerror, not crash.
        srv = p9.InMemoryServer()
        srv.add_file("n" * 70000, b"")
        c = p9.LoopbackClient(srv)
        c.version(); c.attach(0); c.open(0)
        with self.assertRaises(p9.NinePError):
            c.read(0, 0, 8192)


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

    def test_tcp_idle_first_client_does_not_block_second(self):
        # An idle first connection must not wedge later clients until
        # its recv timeout; each connection runs on its own thread.
        srv = p9.InMemoryServer(); srv.add_file("f", b"second!")
        thread, port, stop = p9.serve_tcp_loopback(srv)
        try:
            with socket.create_connection(("127.0.0.1", port),
                                          timeout=5) as idle:
                transport = p9.tcp_transport("127.0.0.1", port)
                try:
                    c = p9.LoopbackClient(transport=transport)
                    c.version(); c.attach(0); c.walk(0, 1, ["f"])
                    c.open(1)
                    self.assertEqual(c.read_all(1), b"second!")
                finally:
                    transport.sock.close()
        finally:
            stop.set(); thread.join(timeout=5)

    def test_tcp_transport_rejects_bad_reply_size(self):
        # A peer advertising an oversize (or undersize) reply size is
        # rejected immediately instead of being read into memory.
        for advertised in (p9.MAX_MSG + 1, 3):
            ls = socket.socket()
            ls.bind(("127.0.0.1", 0)); ls.listen(1)
            port = ls.getsockname()[1]
            def fake_peer(sock=ls, size=advertised):
                conn, _ = sock.accept()
                with conn:
                    conn.recv(4096)
                    conn.sendall(struct.pack("<I", size))
                    conn.settimeout(2)
                    try:
                        conn.recv(4096)
                    except OSError:
                        pass
                sock.close()
            thread = __import__("threading").Thread(target=fake_peer,
                                                     daemon=True)
            thread.start()
            transport = p9.tcp_transport("127.0.0.1", port)
            try:
                with self.assertRaises(p9.ProtocolError):
                    transport(b"x" * 7)
            finally:
                transport.sock.close()
                thread.join(timeout=5)

    def _raw_reply(self, sock):
        hdr = p9._read_exact(sock, 4)
        (size,) = struct.unpack("<I", hdr)
        return p9.decode_message(hdr + p9._read_exact(sock, size - 4))

    def test_tcp_fragmented_delivery(self):
        # A reply must be reassembled however TCP segments the request:
        # deliver Tversion one byte at a time.
        srv = p9.InMemoryServer(); srv.add_file("f", b"x")
        thread, port, stop = p9.serve_tcp_loopback(srv)
        try:
            with socket.create_connection(("127.0.0.1", port), timeout=5) as s:
                raw = p9.encode_message("Tversion", p9.NOTAG,
                                        msize=8192, version="9P2000")
                for i in range(len(raw)):
                    s.sendall(raw[i:i + 1])
                m = self._raw_reply(s)
                self.assertEqual(m.type_name, "Rversion")
                self.assertEqual(m.fields["version"], "9P2000")
        finally:
            stop.set(); thread.join(timeout=5)

    def test_tcp_coalesced_messages(self):
        # Two messages in one sendall must yield two framed replies in order.
        srv = p9.InMemoryServer(); srv.add_file("f", b"x")
        thread, port, stop = p9.serve_tcp_loopback(srv)
        try:
            with socket.create_connection(("127.0.0.1", port), timeout=5) as s:
                s.sendall(p9.encode_message("Tversion", p9.NOTAG,
                                            msize=8192, version="9P2000")
                          + p9.encode_message("Tattach", 3, fid=0,
                                              uname="none", aname=""))
                first = self._raw_reply(s)
                second = self._raw_reply(s)
                self.assertEqual(first.type_name, "Rversion")
                self.assertEqual(second.type_name, "Rattach")
                self.assertEqual(second.tag, 3)
        finally:
            stop.set(); thread.join(timeout=5)

    def test_tcp_truncated_and_oversize_close_then_recover(self):
        # EOF mid-header and an oversize size prefix close that connection
        # without wedging the server for the next client.
        srv = p9.InMemoryServer(); srv.add_file("f", b"alive")
        thread, port, stop = p9.serve_tcp_loopback(srv)
        try:
            with socket.create_connection(("127.0.0.1", port), timeout=5) as s:
                s.sendall(b"\x13\x00")  # partial size header, then EOF
            with socket.create_connection(("127.0.0.1", port), timeout=5) as s:
                s.sendall(struct.pack("<I", p9.MAX_MSG + 1))
            transport = p9.tcp_transport("127.0.0.1", port)
            try:
                c = p9.LoopbackClient(transport=transport)
                c.version(); c.attach(0); c.walk(0, 1, ["f"]); c.open(1)
                self.assertEqual(c.read_all(1), b"alive")
            finally:
                transport.sock.close()
        finally:
            stop.set(); thread.join(timeout=5)


if __name__ == "__main__":
    unittest.main(verbosity=2)
