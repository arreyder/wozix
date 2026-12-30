#!/usr/bin/env python3
"""Pure-host tests for tools/a2_tnfs.py (A2-2170).

Socket-free, in-memory only: exact TNFS wire bytes, strict request/response
validation, fake-server semantics and the in-process loopback client.
Run: python3 -I -B tools/test-a2_tnfs.py
"""
from __future__ import annotations

import os
import struct
import sys
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import a2_tnfs as t  # noqa: E402


def req(seq, cmd, payload=b""):
    return bytes([seq, cmd]) + payload


def ok(seq, cmd, payload=b""):
    return bytes([seq, cmd | 0x80, 0]) + payload


def err_resp(seq, cmd, code):
    return bytes([seq, cmd | 0x80, code & 0xFF])


class CodecTests(unittest.TestCase):
    def test_constants_and_no_socket_surface(self):
        self.assertEqual((t.CMD_MOUNT, t.CMD_OPEN, t.CMD_CLOSE, t.CMD_READ,
                          t.CMD_WRITE, t.CMD_LSEEK, t.CMD_TELL, t.CMD_OPENDIR,
                          t.CMD_READDIR, t.CMD_CLOSEDIR, t.CMD_STAT,
                          t.CMD_UMOUNT, t.RES_FLAG),
                         (0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07,
                          0x08, 0x09, 0x10, 0x11, 0x80))
        self.assertEqual((t.ERR_GENERIC, t.ERR_NOENT, t.ERR_BADF,
                          t.ERR_INVAL, t.ERR_EXIST), (-1, -2, -3, -4, -5))
        self.assertEqual((t.MODE_READ, t.MODE_WRITE, t.MODE_CREATE,
                          t.MODE_APPEND), (1, 2, 4, 8))
        self.assertEqual((t.MAX_PACKET, t.MAX_READ, t.MAX_WRITE,
                          t.DEFAULT_PORT), (4096, 4093, 4088, 16345))
        self.assertEqual(
            t.SUPPORTED_COMMANDS,
            frozenset({t.CMD_MOUNT, t.CMD_UMOUNT, t.CMD_OPEN, t.CMD_READ,
                       t.CMD_CLOSE, t.CMD_STAT}))
        self.assertEqual(t.COMMAND_NAMES[t.CMD_STAT], "STAT")
        self.assertIs(t.FakeTnfsServer, t.InMemoryTnfsServer)
        for name in ("socket", "TnfsClient", "TnfsFile", "TnfsDir",
                     "sendto", "recvfrom"):
            self.assertFalse(hasattr(t, name), name)

    def test_mount_exact_wire(self):
        raw = t.encode_mount_request(7, "FUJI", "/MNT")
        expected = bytes([7, 0x00]) + b"FUJI\x00/MNT\x00"
        self.assertEqual(raw, expected)
        r = t.decode_request(raw)
        self.assertEqual((r.seq, r.cmd, r.cmd_name, r.server, r.mountpoint),
                         (7, t.CMD_MOUNT, "MOUNT", "FUJI", "/MNT"))
        response = bytes([7, 0x80, 0]) + struct.pack("<H", 0x1234)
        self.assertEqual(t.encode_response(7, t.CMD_MOUNT, 0,
                                           struct.pack("<H", 0x1234)),
                         response)
        self.assertEqual(t.decode_response(response, 7, t.CMD_MOUNT),
                         (0, struct.pack("<H", 0x1234)))
        self.assertEqual(t.decode_mount_response(response, 7), 0x1234)
        # Empty server/mountpoint strings are valid protocol cstrings.
        r = t.decode_request(t.encode_mount_request(8, "", ""))
        self.assertEqual((r.server, r.mountpoint), ("", ""))
        for bad in (req(7, t.CMD_MOUNT, b"FUJI\0"),
                    req(7, t.CMD_MOUNT, b"FUJI\0/MNT"),
                    req(7, t.CMD_MOUNT, b"FUJI\0/MNT\0extra")):
            with self.assertRaises(t.CodecError, msg=bad):
                t.decode_request(bad)
        with self.assertRaises(t.CodecError):
            t.decode_mount_response(
                t.encode_response(7, t.CMD_MOUNT, 0, b"x"), 7)

    def test_umount_and_close_exact_wire(self):
        raw = t.encode_umount_request(9, 0x1234)
        expected = bytes([9, 0x11]) + struct.pack("<H", 0x1234)
        self.assertEqual(raw, expected)
        r = t.decode_request(raw)
        self.assertEqual((r.seq, r.cmd, r.session), (9, t.CMD_UMOUNT, 0x1234))
        reply = bytes([9, 0x91, 0])
        self.assertEqual(t.decode_response(reply, 9, t.CMD_UMOUNT), (0, b""))
        self.assertIsNone(t.decode_umount_response(reply, 9))
        self.assertEqual(t.encode_response(9, t.CMD_UMOUNT), reply)
        self.assertIsNone(t.decode_umount_response(reply, 9))
        raw = t.encode_close_request(2, 0x1234, 0x5678)
        expected = bytes([2, 0x02]) + struct.pack("<HH", 0x1234, 0x5678)
        self.assertEqual(raw, expected)
        r = t.decode_request(raw)
        self.assertEqual((r.session, r.fd), (0x1234, 0x5678))
        reply = bytes([2, 0x82, 0])
        self.assertEqual(t.decode_response(reply, 2, t.CMD_CLOSE), (0, b""))
        self.assertIsNone(t.decode_close_response(reply, 2))
        self.assertEqual(t.encode_response(2, t.CMD_CLOSE), reply)
        for bad in (req(9, t.CMD_UMOUNT), req(9, t.CMD_UMOUNT, b"\0\0\0"),
                    req(2, t.CMD_CLOSE, b"\0" * 3),
                    req(2, t.CMD_CLOSE, b"\0" * 5)):
            with self.assertRaises(t.CodecError):
                t.decode_request(bad)

    def test_open_exact_wire(self):
        raw = t.encode_open_request(3, 0x1234, t.MODE_READ, "/A/B")
        expected = (bytes([3, 0x01]) + struct.pack("<HB", 0x1234, 1)
                    + b"/A/B\x00")
        self.assertEqual(raw, expected)
        r = t.decode_request(raw)
        self.assertEqual((r.seq, r.cmd, r.session, r.mode, r.path),
                         (3, t.CMD_OPEN, 0x1234, t.MODE_READ, "/A/B"))
        reply = bytes([3, 0x81, 0]) + struct.pack("<H", 0x5678)
        self.assertEqual(t.decode_response(reply, 3, t.CMD_OPEN),
                         (0, struct.pack("<H", 0x5678)))
        self.assertEqual(t.decode_open_response(reply, 3), 0x5678)
        self.assertEqual(t.encode_response(3, t.CMD_OPEN, 0,
                                           struct.pack("<H", 0x5678)), reply)
        with self.assertRaises(t.CodecError):
            t.encode_open_request(3, 0x1234, t.MODE_READ, "bad\x00path")
        for bad in (req(3, t.CMD_OPEN, struct.pack("<HB", 1, 1)),
                    req(3, t.CMD_OPEN, struct.pack("<HB", 1, 1) + b"/A"),
                    req(3, t.CMD_OPEN, struct.pack("<HB", 1, 1) + b"/A\x00x")):
            with self.assertRaises(t.CodecError):
                t.decode_request(bad)

    def test_read_exact_wire(self):
        raw = t.encode_read_request(4, 0x1234, 0x5678, 5)
        expected = bytes([4, 0x03]) + struct.pack("<HHH", 0x1234, 0x5678, 5)
        self.assertEqual(raw, expected)
        r = t.decode_request(raw)
        self.assertEqual((r.seq, r.cmd, r.session, r.fd, r.count),
                         (4, t.CMD_READ, 0x1234, 0x5678, 5))
        reply = bytes([4, 0x83, 0]) + b"hello"
        self.assertEqual(t.decode_response(reply, 4, t.CMD_READ),
                         (0, b"hello"))
        self.assertEqual(t.decode_read_response(reply, 4, 5), b"hello")
        self.assertEqual(t.decode_read_response(reply, 4), b"hello")
        self.assertEqual(t.decode_read_response(ok(4, t.CMD_READ), 4, 5), b"")
        self.assertEqual(t.encode_response(4, t.CMD_READ, 0, b"hello"), reply)
        with self.assertRaises(t.CodecError):
            t.decode_read_response(reply, 4, 2)
        with self.assertRaises(t.CodecError):
            t.encode_read_request(4, 1, 2, t.MAX_READ + 1)
        with self.assertRaises(t.CodecError):
            t.decode_request(req(4, t.CMD_READ,
                                 struct.pack("<HHH", 1, 2, t.MAX_READ + 1)))
        oversized = bytes([4, 0x83, 0]) + b"x" * (t.MAX_READ + 1)
        with self.assertRaises(t.CodecError):
            t.decode_response(oversized, 4, t.CMD_READ)

    def test_stat_exact_wire(self):
        raw = t.encode_stat_request(5, 0x1234, "/F")
        expected = (bytes([5, 0x10]) + struct.pack("<H", 0x1234) + b"/F\x00")
        self.assertEqual(raw, expected)
        r = t.decode_request(raw)
        self.assertEqual((r.seq, r.cmd, r.session, r.path),
                         (5, t.CMD_STAT, 0x1234, "/F"))
        body = struct.pack("<HI", 0x10, 0x12345678)
        reply = bytes([5, 0x90, 0]) + body
        self.assertEqual(t.decode_response(reply, 5, t.CMD_STAT), (0, body))
        st = t.decode_stat_response(reply, 5)
        self.assertEqual((st.mode, st.size, st.is_dir),
                         (0x10, 0x12345678, True))
        st = t.decode_stat_response(
            t.encode_response(5, t.CMD_STAT, 0, struct.pack("<HI", 0, 5)), 5)
        self.assertEqual((st.mode, st.size, st.is_dir), (0, 5, False))
        self.assertEqual(t.encode_response(5, t.CMD_STAT, 0, body), reply)
        with self.assertRaises(t.CodecError):
            t.decode_stat_response(ok(5, t.CMD_STAT, b"\x00" * 5), 5)
        error = err_resp(5, t.CMD_STAT, t.ERR_NOENT)
        self.assertEqual(t.decode_response(error, 5, t.CMD_STAT),
                         (t.ERR_NOENT, b""))
        with self.assertRaises(t.TnfsError) as cm:
            t.decode_stat_response(error, 5)
        self.assertEqual((cm.exception.code, cm.exception.cmd),
                         (t.ERR_NOENT, t.CMD_STAT))
        for bad in (req(5, t.CMD_STAT, b"\x01\x00"),
                    req(5, t.CMD_STAT, b"\x01\x00/F"),
                    req(5, t.CMD_STAT, b"\x01\x00/F\x00x")):
            with self.assertRaises(t.CodecError):
                t.decode_request(bad)

    def test_strict_request_framing_and_ranges(self):
        for bad in (b"", b"\x01", b"\x01\x00\x00"):
            with self.assertRaises(t.CodecError):
                t.decode_request(bad)
        with self.assertRaises(t.CodecError):
            t.decode_request(bytes([0, t.CMD_WRITE]))
        with self.assertRaises(t.CodecError):
            t.encode_request(0, t.CMD_WRITE)
        for bad_seq in (True, -1, 256, "0", None):
            with self.assertRaises(t.CodecError, msg=repr(bad_seq)):
                t.encode_request(bad_seq, t.CMD_MOUNT)
        for bad_cmd in (True, -1, 0x80, "0"):
            with self.assertRaises(t.CodecError, msg=repr(bad_cmd)):
                t.encode_request(0, bad_cmd)
        with self.assertRaises(t.CodecError):
            t.encode_request(0, t.CMD_MOUNT, "not-bytes")
        with self.assertRaises(t.CodecError):
            t.encode_request(0, t.CMD_MOUNT, b"x" * (t.MAX_PACKET - 1))
        self.assertEqual(len(t.encode_request(0, t.CMD_MOUNT,
                                               b"x" * (t.MAX_PACKET - 2))),
                         t.MAX_PACKET)
        with self.assertRaises(t.CodecError):
            t.decode_request(req(0, t.CMD_MOUNT) + b"x" * (t.MAX_PACKET - 1))
        with self.assertRaises(t.CodecError):
            t.encode_mount_request(0, "A\x00B", "/")
        with self.assertRaises(t.CodecError):
            t.encode_mount_request(0, b"\xff", "/")
        with self.assertRaises(t.CodecError):
            t.encode_open_request(0, 1, 1, "A\x00B")
        for bad in (True, -1, 0x10000):
            with self.assertRaises(t.CodecError, msg=repr(bad)):
                t.encode_umount_request(0, bad)
            with self.assertRaises(t.CodecError, msg=repr(bad)):
                t.encode_close_request(0, bad, 1)
            with self.assertRaises(t.CodecError, msg=repr(bad)):
                t.encode_close_request(0, 1, bad)
            with self.assertRaises(t.CodecError, msg=repr(bad)):
                t.encode_stat_request(0, bad, "/")
            with self.assertRaises(t.CodecError, msg=repr(bad)):
                t.encode_read_request(0, 1, 2, bad)
        with self.assertRaises(t.CodecError):
            t.encode_open_request(0, 1, 256, "/")
        with self.assertRaises(t.CodecError):
            t.encode_read_request(0, 1, 2, -1)
        with self.assertRaises(t.CodecError):
            t.decode_request(req(0, t.CMD_STAT, b"\x01\x00\xff\x00"))

    def test_strict_response_framing_and_errors(self):
        for bad in (b"", b"\x00\x80"):
            with self.assertRaises(t.CodecError):
                t.decode_response(bad, 0, t.CMD_MOUNT)
        good = ok(1, t.CMD_STAT, struct.pack("<HI", 0, 1))
        with self.assertRaises(t.CodecError):
            t.decode_response(good, 2, t.CMD_STAT)       # seq mismatch
        with self.assertRaises(t.CodecError):
            t.decode_response(good, 1, t.CMD_MOUNT)      # cmd mismatch
        with self.assertRaises(t.CodecError):
            t.decode_response(good + b"x" * (t.MAX_PACKET), 1, t.CMD_STAT)
        for bad in (True, -1, 256):
            with self.assertRaises(t.CodecError):
                t.encode_response(bad, t.CMD_STAT)
            with self.assertRaises(t.CodecError):
                t.decode_response(good, bad, t.CMD_STAT)
        with self.assertRaises(t.CodecError):
            t.encode_response(1, t.CMD_WRITE)
        with self.assertRaises(t.CodecError):
            t.encode_response(1, t.CMD_STAT, 128)
        with self.assertRaises(t.CodecError):
            t.encode_response(1, t.CMD_STAT, True)
        with self.assertRaises(t.CodecError):
            t.encode_response(1, t.CMD_STAT, 0, b"x" * (t.MAX_PACKET - 2))
        low = t.encode_response(1, t.CMD_STAT, -128)
        high = t.encode_response(1, t.CMD_STAT, 127)
        self.assertEqual(t.decode_response(low, 1, t.CMD_STAT), (-128, b""))
        self.assertEqual(t.decode_response(high, 1, t.CMD_STAT), (127, b""))
        self.assertEqual(t.encode_response(1, t.CMD_STAT, -2)[2], 0xFE)
        for bad_data, decoder in (
                (ok(1, t.CMD_MOUNT, b"x"), t.decode_mount_response),
                (ok(1, t.CMD_UMOUNT, b"x"), t.decode_umount_response),
                (ok(1, t.CMD_OPEN, b"x"), t.decode_open_response),
                (ok(1, t.CMD_CLOSE, b"x"), t.decode_close_response),
                (ok(1, t.CMD_STAT, b"x" * 5), t.decode_stat_response)):
            with self.assertRaises(t.CodecError):
                decoder(bad_data, 1)
        for err, decoder in (
                (err_resp(1, t.CMD_MOUNT, t.ERR_INVAL),
                 t.decode_mount_response),
                (err_resp(1, t.CMD_UMOUNT, t.ERR_INVAL),
                 t.decode_umount_response),
                (err_resp(1, t.CMD_OPEN, t.ERR_NOENT),
                 t.decode_open_response),
                (err_resp(1, t.CMD_CLOSE, t.ERR_BADF),
                 t.decode_close_response),
                (err_resp(1, t.CMD_STAT, t.ERR_NOENT),
                 t.decode_stat_response),
                (err_resp(1, t.CMD_READ, t.ERR_BADF),
                 t.decode_read_response)):
            with self.assertRaises(t.TnfsError):
                decoder(err, 1)

    def test_all_commands_roundtrip(self):
        reqs = [
            (0, t.CMD_MOUNT, t.encode_mount_request(0, "S", "/M"),
             ("server", "mountpoint", "S", "/M")),
            (255, t.CMD_UMOUNT, t.encode_umount_request(255, 7),
             ("session", None, 7, None)),
            (3, t.CMD_OPEN, t.encode_open_request(3, 7, 1, "/F"),
             ("session", "path", 7, "/F")),
            (4, t.CMD_READ, t.encode_read_request(4, 7, 2, 3),
             ("session", "fd", 7, 2)),
            (5, t.CMD_CLOSE, t.encode_close_request(5, 7, 2),
             ("session", "fd", 7, 2)),
            (6, t.CMD_STAT, t.encode_stat_request(6, 7, "/F"),
             ("session", "path", 7, "/F")),
        ]
        for seq, cmd, raw, (fa, fb, va, vb) in reqs:
            got = t.decode_request(raw)
            self.assertEqual((got.seq, got.cmd), (seq, cmd))
            if fb is not None:
                self.assertEqual((getattr(got, fa), getattr(got, fb)),
                                 (va, vb))
            else:
                self.assertEqual(getattr(got, fa), va)
        self.assertEqual(t.decode_mount_response(ok(0, t.CMD_MOUNT,
                                                    struct.pack("<H", 9)), 0), 9)
        self.assertIsNone(t.decode_umount_response(ok(1, t.CMD_UMOUNT), 1))
        self.assertEqual(t.decode_open_response(ok(2, t.CMD_OPEN,
                                                  struct.pack("<H", 4)), 2), 4)
        self.assertEqual(t.decode_read_response(ok(3, t.CMD_READ, b"abc"), 3,
                                                3), b"abc")
        self.assertIsNone(t.decode_close_response(ok(4, t.CMD_CLOSE), 4))
        self.assertEqual(t.decode_stat_response(ok(5, t.CMD_STAT,
                                                  struct.pack("<HI", 0, 3)), 5),
                         t.TnfsStat(0, 3))


class ServerTests(unittest.TestCase):
    @staticmethod
    def mount(srv, seq=0, server="", mountpoint="/"):
        return t.decode_mount_response(
            srv.handle(t.encode_mount_request(seq, server, mountpoint)), seq)

    def test_mount_umount_session_lifecycle(self):
        srv = t.InMemoryTnfsServer()
        srv.add_file("/F", b"abc")
        reply = srv.handle(t.encode_mount_request(1, "SERVER", "/MNT"))
        self.assertEqual(reply, bytes([1, 0x80, 0]) + struct.pack("<H", 1))
        self.assertEqual(t.decode_mount_response(reply, 1), 1)
        self.assertEqual(srv.sessions[1], ("SERVER", "/MNT"))
        sid2 = self.mount(srv, 2, "", "/")
        self.assertEqual((sid2, srv.sessions[2]), (2, ("", "/")))
        u = srv.handle(t.encode_umount_request(3, 1))
        self.assertEqual(u, bytes([3, 0x91, 0]))
        self.assertIsNone(t.decode_umount_response(u, 3))
        self.assertNotIn(1, srv.sessions)
        bad = srv.handle(t.encode_umount_request(4, 1))
        self.assertEqual(t.decode_response(bad, 4, t.CMD_UMOUNT),
                         (t.ERR_INVAL, b""))
        with self.assertRaises(t.TnfsError) as cm:
            t.decode_umount_response(bad, 4)
        self.assertEqual(cm.exception.code, t.ERR_INVAL)
        old = srv.handle(t.encode_stat_request(5, 1, "/F"))
        self.assertEqual(t.decode_response(old, 5, t.CMD_STAT),
                         (t.ERR_INVAL, b""))
        with self.assertRaises(t.TnfsError):
            t.decode_stat_response(old, 5)
        st = t.decode_stat_response(
            srv.handle(t.encode_stat_request(6, 2, "/F")), 6)
        self.assertEqual(st.size, 3)
        self.assertIsNone(t.decode_umount_response(
            srv.handle(t.encode_umount_request(7, 2)), 7))

    def test_open_read_close_cursor_eof(self):
        srv = t.InMemoryTnfsServer()
        srv.add_file("/HELLO.TXT", b"Hello, TNFS!\n")
        srv.add_file("/EMPTY", b"")
        srv.add_dir("/SUB")
        sid = self.mount(srv)

        def open_fd(path, mode=t.MODE_READ, seq=1):
            return srv.handle(t.encode_open_request(seq, sid, mode, path))

        fd = t.decode_open_response(open_fd("/HELLO.TXT"), 1)
        self.assertEqual(fd, 1)
        self.assertEqual(
            t.decode_read_response(
                srv.handle(t.encode_read_request(2, sid, fd, 5)), 2, 5),
            b"Hello")
        self.assertEqual(
            t.decode_read_response(
                srv.handle(t.encode_read_request(3, sid, fd, 999)), 3, 999),
            b", TNFS!\n")
        self.assertEqual(
            t.decode_read_response(
                srv.handle(t.encode_read_request(4, sid, fd, 1)), 4, 1), b"")
        self.assertEqual(
            t.decode_read_response(
                srv.handle(t.encode_read_request(5, sid, fd, 1)), 5, 1), b"")
        self.assertIsNone(t.decode_close_response(
            srv.handle(t.encode_close_request(6, sid, fd)), 6))
        closed = srv.handle(t.encode_close_request(7, sid, fd))
        self.assertEqual(t.decode_response(closed, 7, t.CMD_CLOSE),
                         (t.ERR_BADF, b""))
        read_closed = srv.handle(t.encode_read_request(8, sid, fd, 1))
        self.assertEqual(t.decode_response(read_closed, 8, t.CMD_READ),
                         (t.ERR_BADF, b""))
        fd2 = t.decode_open_response(open_fd("/EMPTY", seq=9), 9)
        self.assertEqual(
            t.decode_read_response(
                srv.handle(t.encode_read_request(10, sid, fd2, 10)), 10, 10),
            b"")
        for seq, path, mode, code in (
                (11, "/MISSING", t.MODE_READ, t.ERR_NOENT),
                (12, "/SUB", t.MODE_READ, t.ERR_INVAL),
                (13, "/HELLO.TXT", t.MODE_WRITE, t.ERR_INVAL),
                (14, "/HELLO.TXT", t.MODE_CREATE, t.ERR_INVAL),
                (15, "/HELLO.TXT", t.MODE_APPEND, t.ERR_INVAL),
                (16, "/HELLO.TXT", 0, t.ERR_INVAL)):
            reply = open_fd(path, mode, seq)
            self.assertEqual(t.decode_response(reply, seq, t.CMD_OPEN),
                             (code, b""), path)
        self.assertEqual(len(srv.open_fds), 1)

    def test_stat_and_seeding_paths(self):
        srv = t.InMemoryTnfsServer()
        srv.add_dir("/SUB/DIR")
        srv.add_file("/SUB/F.TXT", b"abc")
        srv.add_file("REL", b"xy")
        self.assertEqual(srv.read_file("/SUB/F.TXT"), b"abc")
        self.assertEqual(srv.read_file("/REL"), b"xy")
        srv.add_file("/REL", b"22")
        self.assertEqual(srv.read_file("/REL"), b"22")
        with self.assertRaises(ValueError):
            srv.add_file("/", b"x")
        with self.assertRaises(ValueError):
            srv.add_file("/SUB", b"x")
        with self.assertRaises(ValueError):
            srv.add_dir("/REL")
        with self.assertRaises(ValueError):
            srv.add_file("/NUL\x00NAME", b"x")
        sid = self.mount(srv)

        def stat(path, seq=1):
            return srv.handle(t.encode_stat_request(seq, sid, path))

        for path, mode, size in (("/", 0x10, 0), ("/SUB", 0x10, 0),
                                 ("/SUB/DIR", 0x10, 0), ("/SUB/F.TXT", 0, 3),
                                 ("/REL", 0, 2)):
            st = t.decode_stat_response(stat(path), 1)
            self.assertEqual((st.mode, st.size, st.is_dir),
                             (mode, size, bool(mode & 0x10)), path)
        for seq, path, code in ((2, "/NOPE", t.ERR_NOENT),
                                (3, "", t.ERR_INVAL)):
            reply = stat(path, seq)
            self.assertEqual(t.decode_response(reply, seq, t.CMD_STAT),
                             (code, b""), path)
        with self.assertRaises(t.CodecError):
            t.encode_stat_request(4, sid, "/NUL\x00X")

    def test_fd_session_isolation_and_umount_cleanup(self):
        srv = t.InMemoryTnfsServer()
        srv.add_file("/F", b"abcdef")
        sid1 = self.mount(srv, 0)
        sid2 = self.mount(srv, 1)
        fd1 = t.decode_open_response(
            srv.handle(t.encode_open_request(2, sid1, t.MODE_READ, "/F")), 2)
        fd2 = t.decode_open_response(
            srv.handle(t.encode_open_request(3, sid2, t.MODE_READ, "/F")), 3)
        self.assertEqual((fd1, fd2), (1, 2))
        cross = srv.handle(t.encode_read_request(4, sid2, fd1, 2))
        self.assertEqual(t.decode_response(cross, 4, t.CMD_READ),
                         (t.ERR_BADF, b""))
        cross = srv.handle(t.encode_read_request(5, sid1, fd2, 2))
        self.assertEqual(t.decode_response(cross, 5, t.CMD_READ),
                         (t.ERR_BADF, b""))
        self.assertEqual(t.decode_read_response(
            srv.handle(t.encode_read_request(6, sid1, fd1, 2)), 6, 2), b"ab")
        self.assertEqual(t.decode_read_response(
            srv.handle(t.encode_read_request(7, sid2, fd2, 2)), 7, 2), b"ab")
        self.assertEqual(
            t.decode_response(
                srv.handle(t.encode_close_request(8, sid2, fd1)), 8,
                t.CMD_CLOSE), (t.ERR_BADF, b""))
        self.assertIsNone(t.decode_close_response(
            srv.handle(t.encode_close_request(9, sid1, fd1)), 9))
        self.assertEqual(
            t.decode_response(
                srv.handle(t.encode_read_request(10, sid1, fd1, 1)), 10,
                t.CMD_READ), (t.ERR_BADF, b""))
        self.assertIsNone(t.decode_umount_response(
            srv.handle(t.encode_umount_request(11, sid1)), 11))
        self.assertEqual(t.decode_read_response(
            srv.handle(t.encode_read_request(12, sid2, fd2, 2)), 12, 2),
            b"cd")
        self.assertIsNone(t.decode_umount_response(
            srv.handle(t.encode_umount_request(13, sid2)), 13))
        self.assertEqual(srv.open_fds, {})
        self.assertEqual(
            t.decode_response(
                srv.handle(t.encode_stat_request(14, sid2, "/F")), 14,
                t.CMD_STAT), (t.ERR_INVAL, b""))
        self.assertEqual(
            t.decode_response(
                srv.handle(t.encode_open_request(15, sid1, t.MODE_READ, "/F")),
                15, t.CMD_OPEN), (t.ERR_INVAL, b""))

    def test_server_rejects_malformed_without_mutation(self):
        srv = t.InMemoryTnfsServer()
        srv.add_file("/F", b"abc")
        sid = self.mount(srv)
        fd = t.decode_open_response(
            srv.handle(t.encode_open_request(1, sid, t.MODE_READ, "/F")), 1)
        snapshot = (
            {k: bytes(v) for k, v in srv.files.items()},
            set(srv.dirs), dict(srv.sessions), dict(srv.open_fds),
            srv.next_session, srv.next_fd,
        )
        bads = [
            b"", b"\x01", bytes([0, t.CMD_WRITE]),
            req(0, t.CMD_MOUNT), req(0, t.CMD_MOUNT, b"A\0"),
            req(0, t.CMD_MOUNT, b"A\0B\0extra"),
            req(0, t.CMD_UMOUNT, b"\x01"),
            req(0, t.CMD_OPEN, struct.pack("<HB", sid, 1)),
            req(0, t.CMD_OPEN, struct.pack("<HB", sid, 1) + b"/F"),
            req(0, t.CMD_READ, struct.pack("<HH", sid, fd)),
            req(0, t.CMD_READ, struct.pack("<HHH", sid, fd, t.MAX_READ + 1)),
            req(0, t.CMD_CLOSE, struct.pack("<H", sid)),
            req(0, t.CMD_STAT, struct.pack("<H", sid) + b"/F"),
            req(0, t.CMD_STAT, b"\x01\x00\xff\x00"),
            b"x" * (t.MAX_PACKET + 1),
        ]
        for bad in bads:
            with self.assertRaises(t.CodecError, msg=repr(bad[:16])):
                srv.handle(bad)
            self.assertEqual(snapshot, (
                {k: bytes(v) for k, v in srv.files.items()},
                set(srv.dirs), dict(srv.sessions), dict(srv.open_fds),
                srv.next_session, srv.next_fd,
            ))
        # A semantic mode error still returns a clean TNFS error response.
        deny = srv.handle(t.encode_open_request(2, sid, t.MODE_WRITE, "/F"))
        self.assertEqual(t.decode_response(deny, 2, t.CMD_OPEN),
                         (t.ERR_INVAL, b""))
        self.assertEqual(snapshot[3], srv.open_fds)
        # A valid request still works after all rejections.
        st = t.decode_stat_response(
            srv.handle(t.encode_stat_request(3, sid, "/F")), 3)
        self.assertEqual(st, t.TnfsStat(0, 3))

    def test_server_read_boundaries_and_max_packet(self):
        srv = t.InMemoryTnfsServer()
        srv.add_file("/BIG", b"A" * 5000)
        sid = self.mount(srv)
        fd = t.decode_open_response(
            srv.handle(t.encode_open_request(1, sid, t.MODE_READ, "/BIG")), 1)
        zero = srv.handle(t.encode_read_request(2, sid, fd, 0))
        self.assertEqual(t.decode_read_response(zero, 2, 0), b"")
        max_reply = srv.handle(
            t.encode_read_request(3, sid, fd, t.MAX_READ))
        self.assertEqual(len(max_reply), t.MAX_PACKET)
        data = t.decode_read_response(max_reply, 3, t.MAX_READ)
        self.assertEqual(data, b"A" * t.MAX_READ)
        rest = t.decode_read_response(
            srv.handle(t.encode_read_request(4, sid, fd, 1000)), 4, 1000)
        self.assertEqual(rest, b"A" * (5000 - t.MAX_READ))
        self.assertEqual(t.decode_read_response(
            srv.handle(t.encode_read_request(5, sid, fd, 1)), 5, 1), b"")
        with self.assertRaises(t.CodecError):
            srv.handle(req(6, t.CMD_READ,
                           struct.pack("<HHH", sid, fd, 0xFFFF)))

    def test_loopback_client_end_to_end(self):
        srv = t.InMemoryTnfsServer()
        srv.add_file("/HELLO.TXT", b"Hello, TNFS!\n")
        srv.add_file("/EMPTY", b"")
        srv.add_dir("/SUB")
        c = t.LoopbackTnfsClient(srv)
        self.assertEqual(c.mount("FUJI", "/MNT"), 1)
        self.assertEqual(c.session, 1)
        self.assertEqual(c.stat("/HELLO.TXT"), t.TnfsStat(0, 13))
        self.assertFalse(c.stat("/HELLO.TXT").is_dir)
        self.assertTrue(c.stat("/SUB").is_dir)
        fd = c.open("/HELLO.TXT")
        self.assertEqual(fd, 1)
        self.assertEqual(c.read(fd, 5), b"Hello")
        self.assertEqual(c.read(fd, 100), b", TNFS!\n")
        self.assertEqual(c.read(fd, 1), b"")
        self.assertIsNone(c.close(fd))
        self.assertEqual(c.open("/EMPTY"), 2)
        self.assertEqual(c.read(2, 10), b"")
        self.assertIsNone(c.close(2))
        self.assertIsNone(c.umount())
        self.assertIsNone(c.session)
        # Sequence numbers wrap u8..u8 and remain usable.
        c2 = t.LoopbackTnfsClient(srv)
        c2.mount()
        for _ in range(260):
            self.assertEqual(c2.stat("/HELLO.TXT").size, 13)
        self.assertEqual(c2.seq, (1 + 260) & 0xFF)
        c2.umount()

    def test_loopback_client_error_paths(self):
        srv = t.InMemoryTnfsServer()
        srv.add_file("/HELLO.TXT", b"Hello")
        c = t.LoopbackTnfsClient(srv)
        for call in (lambda: c.open("/HELLO.TXT"), lambda: c.umount(),
                     lambda: c.read(1, 1), lambda: c.close(1),
                     lambda: c.stat("/HELLO.TXT")):
            with self.assertRaises(t.TnfsError) as cm:
                call()
            self.assertEqual(cm.exception.code, t.ERR_INVAL)
        c.mount()
        with self.assertRaises(t.TnfsError) as cm:
            c.open("/MISSING")
        self.assertEqual(cm.exception.code, t.ERR_NOENT)
        with self.assertRaises(t.TnfsError) as cm:
            c.open("/HELLO.TXT", t.MODE_WRITE)
        self.assertEqual(cm.exception.code, t.ERR_INVAL)
        fd = c.open("/HELLO.TXT")
        for call, code in (
                (lambda: c.read(999, 1), t.ERR_BADF),
                (lambda: c.close(999), t.ERR_BADF),
                (lambda: c.stat("/MISSING"), t.ERR_NOENT)):
            with self.assertRaises(t.TnfsError) as cm:
                call()
            self.assertEqual(cm.exception.code, code)
        c.close(fd)
        with self.assertRaises(t.TnfsError) as cm:
            c.read(fd, 1)
        self.assertEqual(cm.exception.code, t.ERR_BADF)
        c.umount()
        with self.assertRaises(t.TnfsError) as cm:
            c.stat("/HELLO.TXT")
        self.assertEqual(cm.exception.code, t.ERR_INVAL)
        with self.assertRaises(TypeError):
            t.LoopbackTnfsClient(object())


if __name__ == "__main__":
    unittest.main(verbosity=2)
