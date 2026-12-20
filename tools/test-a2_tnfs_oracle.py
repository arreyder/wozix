#!/usr/bin/env python3
"""Host tests for tools/a2_tnfs_oracle.py (A2-2186).

Pure stdlib, loopback 127.0.0.1 UDP only; no guest, MAME, Docker, or
external network.  Run: python3 -I -B tools/test-a2_tnfs_oracle.py
"""
from __future__ import annotations

import ast
import copy
import json
import os
import socket
import struct
import subprocess
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import a2_tnfs_oracle as t  # noqa: E402

TOOL = ROOT / "tools" / "a2_tnfs_oracle.py"
VECTORS = ROOT / "tests" / "protocol" / "tnfs-oracle-vectors.json"
DOC = ROOT / "docs" / "architecture" / "wozix-tnfs-client.md"


def seeded_fs():
    fs = t.TnfsInMemoryFs()
    fs.add_dir("/DIR", mode=0o755, mtime=1700000100, ctime=1700000100)
    fs.add_dir("/DIR/SUB", mode=0o755, mtime=1700000100, ctime=1700000100)
    fs.add_file("/HELLO.TXT", b"hello tnfs\n", mode=0o644,
                mtime=1700000001, ctime=1700000001)
    fs.add_file("/DIR/A.TXT", b"alpha", mode=0o644,
                mtime=1700000200, ctime=1700000200)
    fs.add_file("/DIR/B.TXT", b"bravo!", mode=0o644,
                mtime=1700000150, ctime=1700000150)
    fs.add_file("/DIR/C.BIN", b"0123456789", mode=0o600,
                mtime=1700000180, ctime=1700000180)
    fs.add_file("/DIR/.HIDDEN", b"h", mode=0o644,
                mtime=1700000130, ctime=1700000130)
    fs.add_file("/DIR/SUB/DEEP.TXT", b"deep", mode=0o644,
                mtime=1700000190, ctime=1700000190)
    fs.add_file("/RO.TXT", b"readonly", mode=0o444,
                mtime=1700000050, ctime=1700000050)
    fs.add_file("/APPEND.TXT", b"base", mode=0o644,
                mtime=1700000060, ctime=1700000060)
    fs.add_file("/EMPTY.TXT", b"", mode=0o644,
                mtime=1700000070, ctime=1700000070)
    return fs


def fresh_server(**kwargs):
    opts = {}
    for key in ("credentials", "protocol_version", "min_retry_ms",
                "clock", "eagain_once_cmd", "eagain_retry_ms"):
        if key in kwargs:
            opts[key] = kwargs.pop(key)
    return t.TnfsOracleServer(kwargs.pop("fs", seeded_fs()), **opts, **kwargs)


def raw_mount(server, peer=("direct", 0), **kwargs):
    pkt = t.encode_request(0, 0, t.CMD_MOUNT, t.encode_mount_payload(**kwargs))
    return t.decode_response(server.process(pkt, peer=peer))


def mount_ok(server, **kwargs):
    resp = raw_mount(server, **kwargs)
    assert resp.status == t.ERR_OK, resp
    return resp.conn_id


def call(server, sid, seq, cmd, payload=b"", peer=("direct", 0)):
    return t.decode_response(server.process(
        t.encode_request(sid, seq, cmd, payload), peer=peer))


def run_cli(*args):
    return subprocess.run(
        [sys.executable, "-I", "-B", str(TOOL), *map(str, args)],
        capture_output=True, text=True, cwd=str(ROOT), timeout=30)


class CodecTests(unittest.TestCase):
    def test_pinned_constants(self):
        self.assertEqual(t.PROTOCOL_VERSION, (1, 3))
        self.assertEqual(t.DEFAULT_PORT, 16384)
        self.assertEqual((t.MAX_MESSAGE_BYTES, t.MAX_IO_BYTES,
                          t.MAX_FDS, t.MAX_DIR_HANDLES),
                         (532, 512, 16, 8))
        self.assertEqual(
            (t.CMD_MOUNT, t.CMD_UMOUNT, t.CMD_OPENDIR, t.CMD_READDIR,
             t.CMD_CLOSEDIR, t.CMD_OPENDIRX, t.CMD_READDIRX, t.CMD_READ,
             t.CMD_WRITE, t.CMD_CLOSE, t.CMD_STAT, t.CMD_LSEEK,
             t.CMD_OPEN),
            (0x00, 0x01, 0x10, 0x11, 0x12, 0x17, 0x18, 0x21, 0x22,
             0x23, 0x24, 0x25, 0x29))
        self.assertEqual((t.SEEK_SET, t.SEEK_CUR, t.SEEK_END), (0, 1, 2))
        self.assertEqual(t.COMMAND_NAMES[t.CMD_LSEEK], "LSEEK")
        self.assertEqual((t.ERR_OK, t.ERR_ENOENT, t.ERR_EBADF, t.ERR_EAGAIN,
                          t.ERR_EACCES, t.ERR_EEXIST, t.ERR_ENOTDIR,
                          t.ERR_EISDIR, t.ERR_EINVAL, t.ERR_ENAMETOOLONG,
                          t.ERR_ENOSYS, t.ERR_EPROTO, t.ERR_EBADFD,
                          t.ERR_EOF, t.ERR_EBADSESSION),
                         (0x00, 0x02, 0x06, 0x07, 0x09, 0x0B, 0x0C, 0x0D,
                          0x0E, 0x15, 0x16, 0x1B, 0x1C, 0x21, 0xFF))
        self.assertEqual((t.O_RDONLY, t.O_WRONLY, t.O_RDWR, t.O_APPEND,
                          t.O_CREAT, t.O_TRUNC, t.O_EXCL),
                         (0x0001, 0x0002, 0x0003, 0x0008, 0x0100, 0x0200,
                          0x0400))
        self.assertEqual((t.TNFS_DIROPT_NO_FOLDERSFIRST,
                          t.TNFS_DIROPT_NO_SKIPHIDDEN,
                          t.TNFS_DIROPT_NO_SKIPSPECIAL,
                          t.TNFS_DIROPT_DIR_PATTERN,
                          t.TNFS_DIROPT_TRAVERSE,
                          t.TNFS_DIROPT_NO_FOLDERS),
                         (0x01, 0x02, 0x04, 0x08, 0x10, 0x20))
        self.assertEqual((t.TNFS_DIRSORT_NONE, t.TNFS_DIRSORT_CASE,
                          t.TNFS_DIRSORT_DESCENDING,
                          t.TNFS_DIRSORT_MODIFIED, t.TNFS_DIRSORT_SIZE,
                          t.TNFS_DIRSTATUS_EOF),
                         (0x01, 0x02, 0x04, 0x08, 0x10, 0x01))
        self.assertEqual(t.COMMAND_NAMES[t.CMD_READDIRX], "READDIRX")
        self.assertEqual(t.status_name(0x21), "EOF")
        self.assertEqual(t.status_name(0xFF), "EBADSESSION")

    def test_envelope_exact_and_strict(self):
        pkt = t.encode_request(0x1234, 0x56, t.CMD_STAT, b"X")
        self.assertEqual(pkt, bytes.fromhex("341256241058")[:0] +
                         struct.pack("<HBB", 0x1234, 0x56, t.CMD_STAT) + b"X")
        req = t.decode_request(pkt)
        self.assertEqual((req.conn_id, req.seq, req.cmd, req.payload),
                         (0x1234, 0x56, t.CMD_STAT, b"X"))
        resp = t.encode_response(0xBEEF, 0x56, t.CMD_STAT, 0,
                                 b"payload")
        self.assertEqual(resp[:5], struct.pack("<HBBB", 0xBEEF, 0x56,
                                               t.CMD_STAT, 0))
        dec = t.decode_response(resp)
        self.assertEqual((dec.conn_id, dec.seq, dec.cmd, dec.status,
                          dec.payload),
                         (0xBEEF, 0x56, t.CMD_STAT, 0, b"payload"))
        for bad in (b"", b"\x00", b"\x00\x00\x00"):
            with self.assertRaises(t.TnfsCodecError):
                t.decode_request(bad)
            with self.assertRaises(t.TnfsCodecError):
                t.decode_response(bad)
        with self.assertRaises(t.TnfsCodecError):
            t.decode_response(b"\x00" * 4)
        with self.assertRaises(t.TnfsCodecError):
            t.encode_request(0, 0, 0, b"x" * (t.MAX_MESSAGE_BYTES - 3))
        with self.assertRaises(t.TnfsCodecError):
            t.encode_response(0, 0, 0, 0, b"x" * (t.MAX_MESSAGE_BYTES - 4))
        for args in ((True, 0, 0), (0, 256, 0), (0, 0, 256),
                     (0x10000, 0, 0), (0, -1, 0)):
            with self.assertRaises(t.TnfsCodecError):
                t.encode_request(*args)
        with self.assertRaises(t.TnfsCodecError):
            t.decode_request(b"x" * 533)

    def test_mount_payload_wire_and_validation(self):
        raw = t.encode_mount_payload("/MNT", "alice", "secret", (1, 2))
        self.assertEqual(raw, bytes.fromhex("02012f4d4e5400616c6963650073656372657400"))
        m = t.decode_mount_payload(raw)
        self.assertEqual((m.version, m.mountpoint, m.user, m.password),
                         ((1, 2), "/MNT", "alice", "secret"))
        anonymous = t.encode_mount_payload("/", "", "", (1, 3))
        self.assertEqual(anonymous, bytes.fromhex("03012f000000"))
        for bad in (b"", b"\x02", b"\x02\x01/\x00a\x00",
                    b"\x02\x01/\x00a\x00b\x00Z",
                    b"\x02\x01/\x00a\x00b"):
            with self.assertRaises(t.TnfsCodecError):
                t.decode_mount_payload(bad)
        with self.assertRaises(t.TnfsCodecError):
            t.decode_mount_payload(b"\x02\x01\xff\x00\x00\x00")
        with self.assertRaises(t.TnfsCodecError):
            t.encode_mount_payload("a\x00b")
        with self.assertRaises(t.TnfsCodecError):
            t.encode_mount_payload("/", version=(256, 0))
        self.assertEqual(t.decode_mount_reply(
            t.encode_mount_reply((1, 3), 250)), ((1, 3), 250))
        self.assertEqual(t.decode_mount_error_payload(b"\x03\x01"), (1, 3))
        for bad in (b"", b"\x03\x01", b"\x03\x01\xe8"):
            with self.assertRaises(t.TnfsCodecError):
                t.decode_mount_reply(bad)

    def test_open_read_write_payloads_strict(self):
        raw = t.encode_open_payload(t.O_RDONLY, 0, "/A/B")
        self.assertEqual(raw, bytes.fromhex("010000002f412f4200"))
        op = t.decode_open_payload(raw)
        self.assertEqual((op.flags, op.mode, op.path), (1, 0, "/A/B"))
        for payload in (b"", b"\x01\x00", b"\x01\x00\x00\x00/A",
                        b"\x01\x00\x00\x00/A\x00Z"):
            with self.assertRaises(t.TnfsCodecError):
                t.decode_open_payload(payload)
        self.assertEqual(t.encode_read_payload(3, 256),
                         bytes.fromhex("030001"))
        self.assertEqual(t.decode_read_payload(bytes.fromhex("030001")),
                         t.ReadPayload(3, 256))
        for bad in (b"", b"\x03", b"\x03\x00\x01Z"):
            with self.assertRaises(t.TnfsCodecError):
                t.decode_read_payload(bad)
        w = t.encode_write_payload(2, b"abc")
        self.assertEqual(w, bytes.fromhex("020300616263"))
        self.assertEqual(t.decode_write_payload(w), t.WritePayload(2, b"abc"))
        for bad in (b"", b"\x02\x03\x00ab", b"\x02\x01\x00ab",
                    b"\x02\x01\x02" + b"x" * 513):
            with self.assertRaises(t.TnfsCodecError):
                t.decode_write_payload(bad)
        self.assertEqual(t.decode_fd_payload(b"\x07"), 7)
        for bad in (b"", b"\x00\x01"):
            with self.assertRaises(t.TnfsCodecError):
                t.decode_fd_payload(bad)

    def test_reply_payloads_strict(self):
        self.assertEqual(t.encode_read_reply(b"abc"), b"\x03\x00abc")
        self.assertEqual(t.decode_read_reply(b"\x03\x00abc"), b"abc")
        for bad in (b"", b"\x03\x00ab", b"\x03\x00abcd",
                    b"\x01\x02" + b"x" * 512):
            with self.assertRaises(t.TnfsCodecError):
                t.decode_read_reply(bad)
        self.assertEqual(t.encode_u16_reply(513), b"\x01\x02")
        self.assertEqual(t.decode_u16_reply(b"\x01\x02"), 513)
        self.assertEqual(t.encode_stat_payload(t.TnfsStat(
            0o100644, 0, 0, 11, 1, 2, 3)),
            struct.pack("<HHHIIII", 0o100644, 0, 0, 11, 1, 2, 3))
        st = t.decode_stat_payload(struct.pack("<HHHIIII", 0o100644, 0, 0,
                                               11, 1, 2, 3))
        self.assertEqual((st.mode, st.size, st.is_file, st.is_dir),
                         (0o100644, 11, True, False))
        for bad in (b"", b"x" * 21, b"x" * 23):
            with self.assertRaises(t.TnfsCodecError):
                t.decode_stat_payload(bad)

    def test_opendir_readdir_opendirx_readdirx_codec(self):
        raw = t.encode_opendirx_payload(0x02, 0x10, 1234, "*.TXT", "/DIR")
        self.assertEqual(raw[:4], bytes([2, 0x10, 0xD2, 0x04]))
        p = t.decode_opendirx_payload(raw)
        self.assertEqual((p.diropt, p.dirsort, p.max_results,
                          p.wildcard, p.path),
                         (0x02, 0x10, 1234, "*.TXT", "/DIR"))
        self.assertEqual(t.encode_opendir_reply(3), b"\x03")
        self.assertEqual(t.decode_opendirx_reply(
            t.encode_opendir_reply(3, 7)), (3, 7))
        self.assertEqual(t.decode_readdir_reply(
            t.encode_readdir_reply("SUB")), "SUB")
        self.assertEqual(t.decode_readdirx_payload(
            t.encode_readdirx_payload(2, 5)), t.ReadDirXPayload(2, 5))
        reply = t.ReaddirxReply(2, t.TNFS_DIRSTATUS_EOF, 4, (
            t.ReaddirxEntry(t.TNFS_DIRENTRY_DIR, 0, 100, 90, "SUB"),
            t.ReaddirxEntry(0, 5, 200, 200, "A.TXT")))
        enc = t.encode_readdirx_reply(reply)
        self.assertEqual(t.decode_readdirx_reply(enc), reply)
        for bad in (b"", b"\x00\x00\x00", b"\x02\x00\x00\x00" + b"\x00" * 20,
                    b"\x01\x00\x00\x00" + b"\x00" * 13):
            with self.assertRaises(t.TnfsCodecError):
                t.decode_readdirx_reply(bad)
        with self.assertRaises(t.TnfsCodecError):
            t.decode_opendirx_payload(raw + b"Z")
        with self.assertRaises(t.TnfsCodecError):
            t.encode_opendirx_payload(256, 0, 0, "", "/")
        with self.assertRaises(t.TnfsCodecError):
            t.decode_readdirx_payload(b"\x00\x01\x02")


class ServerTests(unittest.TestCase):
    def test_mount_options_and_errors(self):
        s = fresh_server()
        resp = raw_mount(s, version=(1, 2))
        self.assertEqual((resp.conn_id, resp.status,
                          t.decode_mount_reply(resp.payload)),
                         (1, 0, ((1, 3), 1000)))
        sid2 = mount_ok(s, mountpoint="/DIR", version=(1, 3),
                        user="any", password="anything")
        self.assertEqual(sid2, 2)
        # Mountpoint is the virtual root for the session.
        st = call(s, sid2, 1, t.CMD_STAT, t.encode_path_payload("/A.TXT"))
        self.assertEqual(st.status, t.ERR_OK)
        self.assertEqual(t.decode_stat_payload(st.payload).size, 5)
        # Version and mountpoint failures return version payload + conn 0.
        for ver, status in (((2, 0), t.ERR_EPROTO),
                            ((1, 4), t.ERR_EPROTO),
                            ((0, 0), t.ERR_EPROTO)):
            r = raw_mount(s, version=ver)
            self.assertEqual((r.conn_id, r.status,
                              t.decode_mount_error_payload(r.payload)),
                             (0, status, (1, 3)))
        r = raw_mount(s, mountpoint="/NOPE")
        self.assertEqual((r.conn_id, r.status), (0, t.ERR_ENOENT))
        r = raw_mount(s, mountpoint="/HELLO.TXT")
        self.assertEqual((r.conn_id, r.status), (0, t.ERR_ENOTDIR))
        for mp in ("", "relative", "/DIR/../DIR"):
            r = raw_mount(s, mountpoint=mp)
            self.assertIn(r.status, (t.ERR_EINVAL, t.ERR_ENOENT))
        # Credentials option fails closed.
        s2 = fresh_server(credentials={"alice": "secret"},
                          protocol_version=(1, 3), min_retry_ms=250)
        r = raw_mount(s2, mountpoint="/", user="alice", password="bad")
        self.assertEqual((r.conn_id, r.status), (0, t.ERR_EACCES))
        r = raw_mount(s2, mountpoint="/", user="bob", password="secret")
        self.assertEqual((r.conn_id, r.status), (0, t.ERR_EACCES))
        ok = raw_mount(s2, mountpoint="/", user="alice", password="secret",
                       version=(1, 3))
        self.assertEqual((ok.conn_id, ok.status,
                          t.decode_mount_reply(ok.payload)),
                         (1, 0, ((1, 3), 250)))
        # Unknown session and unknown command.
        r = call(s, 999, 1, t.CMD_STAT, t.encode_path_payload("/"))
        self.assertEqual((r.status, r.conn_id), (t.ERR_EBADSESSION, 999))
        sid = mount_ok(s)
        r = call(s, sid, 1, 0x7F)
        self.assertEqual(r.status, t.ERR_ENOSYS)
        r = call(s, sid, 2, t.CMD_UMOUNT)
        self.assertEqual(r.status, t.ERR_OK)
        r = call(s, sid, 3, t.CMD_STAT, t.encode_path_payload("/"))
        self.assertEqual(r.status, t.ERR_EBADSESSION)

    def test_open_flags_modes_and_errors(self):
        s = fresh_server()
        sid = mount_ok(s)
        # Create with mode 0640, write, truncate, append, read back.
        r = call(s, sid, 1, t.CMD_OPEN, t.encode_open_payload(
            t.O_WRONLY | t.O_CREAT | t.O_TRUNC, 0o640, "/NEW.TXT"))
        self.assertEqual((r.status, r.payload), (0, b"\x00"))
        r = call(s, sid, 2, t.CMD_WRITE, t.encode_write_payload(0, b"abc"))
        self.assertEqual((r.status, r.payload), (0, b"\x03\x00"))
        self.assertEqual(s.fs.read_file("/NEW.TXT"), b"abc")
        call(s, sid, 3, t.CMD_CLOSE, b"\x00")
        st = call(s, sid, 4, t.CMD_STAT, t.encode_path_payload("/NEW.TXT"))
        stat = t.decode_stat_payload(st.payload)
        self.assertEqual((stat.mode, stat.size, stat.mtime, stat.ctime),
                         (0o100640, 3, 1700000000, 1700000000))
        # O_EXCL, O_APPEND, O_RDWR, O_TRUNC options.
        r = call(s, sid, 5, t.CMD_OPEN, t.encode_open_payload(
            t.O_WRONLY | t.O_CREAT | t.O_EXCL, 0o644, "/NEW.TXT"))
        self.assertEqual(r.status, t.ERR_EEXIST)
        r = call(s, sid, 6, t.CMD_OPEN, t.encode_open_payload(
            t.O_WRONLY | t.O_APPEND, 0, "/NEW.TXT"))
        self.assertEqual((r.status, r.payload), (0, b"\x00"))
        self.assertEqual(call(s, sid, 7, t.CMD_WRITE,
                             t.encode_write_payload(0, b"XYZ")).status, 0)
        call(s, sid, 8, t.CMD_CLOSE, b"\x00")
        self.assertEqual(s.fs.read_file("/NEW.TXT"), b"abcXYZ")
        r = call(s, sid, 9, t.CMD_OPEN, t.encode_open_payload(
            t.O_RDWR, 0, "/NEW.TXT"))
        self.assertEqual(r.status, 0)
        self.assertEqual(call(s, sid, 10, t.CMD_WRITE,
                             t.encode_write_payload(0, b"!")).status, 0)
        call(s, sid, 11, t.CMD_CLOSE, b"\x00")
        self.assertEqual(s.fs.read_file("/NEW.TXT"), b"!bcXYZ")
        r = call(s, sid, 12, t.CMD_OPEN, t.encode_open_payload(
            t.O_WRONLY | t.O_TRUNC, 0, "/NEW.TXT"))
        self.assertEqual(r.status, 0)
        call(s, sid, 13, t.CMD_CLOSE, b"\x00")
        self.assertEqual(s.fs.read_file("/NEW.TXT"), b"")
        # Missing, directory, parent-not-dir, permissions, invalid flags.
        r = call(s, sid, 14, t.CMD_OPEN, t.encode_open_payload(
            t.O_RDONLY, 0, "/MISSING.TXT"))
        self.assertEqual(r.status, t.ERR_ENOENT)
        r = call(s, sid, 15, t.CMD_OPEN, t.encode_open_payload(
            t.O_RDONLY, 0, "/DIR"))
        self.assertEqual(r.status, t.ERR_EISDIR)
        r = call(s, sid, 16, t.CMD_OPEN, t.encode_open_payload(
            t.O_WRONLY | t.O_CREAT, 0o644, "/HELLO.TXT/CHILD"))
        self.assertEqual(r.status, t.ERR_ENOTDIR)
        r = call(s, sid, 17, t.CMD_OPEN, t.encode_open_payload(
            t.O_WRONLY, 0, "/RO.TXT"))
        self.assertEqual(r.status, t.ERR_EACCES)
        r = call(s, sid, 18, t.CMD_OPEN, t.encode_open_payload(
            0, 0, "/HELLO.TXT"))
        self.assertEqual(r.status, t.ERR_EINVAL)
        r = call(s, sid, 19, t.CMD_OPEN, t.encode_open_payload(
            t.O_RDONLY | t.O_CREAT, 0o644, "/X.TXT"))
        self.assertEqual(r.status, t.ERR_EINVAL)
        r = call(s, sid, 20, t.CMD_OPEN, t.encode_open_payload(
            0xFFFF, 0, "/HELLO.TXT"))
        self.assertEqual(r.status, t.ERR_EINVAL)
        r = call(s, sid, 21, t.CMD_OPEN, t.encode_open_payload(
            t.O_WRONLY | t.O_CREAT, 0x2000, "/BADMODE"))
        self.assertEqual(r.status, t.ERR_EINVAL)
        self.assertNotIn("/BADMODE", s.fs.nodes)

    def test_fd_lifecycle_and_read_write_bounds(self):
        s = fresh_server()
        sid = mount_ok(s)
        # Fill all 16 fds, verify lowest-free allocation and fd reuse.
        for i in range(16):
            r = call(s, sid, i + 1, t.CMD_OPEN, t.encode_open_payload(
                t.O_RDONLY, 0, "/HELLO.TXT"))
            self.assertEqual((r.status, r.payload), (0, bytes([i])))
        r = call(s, sid, 20, t.CMD_OPEN, t.encode_open_payload(
            t.O_RDONLY, 0, "/HELLO.TXT"))
        self.assertEqual(r.status, t.ERR_EMFILE)
        call(s, sid, 21, t.CMD_CLOSE, bytes([7]))
        r = call(s, sid, 22, t.CMD_OPEN, t.encode_open_payload(
            t.O_RDONLY, 0, "/HELLO.TXT"))
        self.assertEqual((r.status, r.payload), (0, bytes([7])))
        for i in range(16):
            self.assertEqual(call(s, sid, 30 + i, t.CMD_CLOSE,
                                  bytes([i])).status, 0)
        for i in range(16):
            self.assertEqual(call(s, sid, 50 + i, t.CMD_CLOSE,
                                  bytes([i])).status, t.ERR_EBADFD)
        # Read/write direction and cursor/EOF behavior.
        fd = call(s, sid, 70, t.CMD_OPEN, t.encode_open_payload(
            t.O_WRONLY, 0, "/HELLO.TXT")).payload[0]
        self.assertEqual(call(s, sid, 71, t.CMD_READ,
                             t.encode_read_payload(fd, 1)).status, t.ERR_EBADF)
        call(s, sid, 72, t.CMD_CLOSE, bytes([fd]))
        fd = call(s, sid, 73, t.CMD_OPEN, t.encode_open_payload(
            t.O_RDONLY, 0, "/HELLO.TXT")).payload[0]
        self.assertEqual(call(s, sid, 74, t.CMD_WRITE,
                             t.encode_write_payload(fd, b"x")).status,
                         t.ERR_EBADF)
        r = call(s, sid, 75, t.CMD_READ, t.encode_read_payload(fd, 5))
        self.assertEqual((r.status, t.decode_read_reply(r.payload)), (0, b"hello"))
        r = call(s, sid, 76, t.CMD_READ, t.encode_read_payload(fd, 512))
        self.assertEqual(t.decode_read_reply(r.payload), b" tnfs\n")
        r = call(s, sid, 77, t.CMD_READ, t.encode_read_payload(fd, 512))
        self.assertEqual((r.status, r.payload), (t.ERR_EOF, b""))
        r = call(s, sid, 78, t.CMD_READ, t.encode_read_payload(fd, 0))
        self.assertEqual((r.status, r.payload), (t.ERR_EOF, b""))
        call(s, sid, 79, t.CMD_CLOSE, bytes([fd]))
        self.assertEqual(call(s, sid, 80, t.CMD_READ,
                             t.encode_read_payload(fd, 1)).status,
                         t.ERR_EBADFD)
        # READ clamps acount > 512 to MAX_IO, WRITE is strict <= 512.
        r = call(s, sid, 81, t.CMD_OPEN, t.encode_open_payload(
            t.O_RDONLY, 0, "/HELLO.TXT"))
        fd = r.payload[0]
        r = call(s, sid, 82, t.CMD_READ, t.encode_read_payload(fd, 0xFFFF))
        self.assertEqual((r.status, t.decode_read_reply(r.payload)),
                         (0, b"hello tnfs\n"))
        call(s, sid, 83, t.CMD_CLOSE, bytes([fd]))
        r = call(s, sid, 84, t.CMD_OPEN, t.encode_open_payload(
            t.O_RDWR | t.O_CREAT, 0o644, "/BIG.BIN"))
        fd = r.payload[0]
        chunk = b"Q" * 512
        self.assertEqual(call(s, sid, 85, t.CMD_WRITE,
                             t.encode_write_payload(fd, chunk)).status, 0)
        self.assertEqual(s.fs.read_file("/BIG.BIN"), chunk)

    def test_stat_exact_payload_and_dir_modes(self):
        s = fresh_server()
        sid = mount_ok(s)
        r = call(s, sid, 1, t.CMD_STAT, t.encode_path_payload("/HELLO.TXT"))
        self.assertEqual(r.payload.hex(),
                         "a481000000000b00000001f1536501f1536501f15365")
        st = t.decode_stat_payload(r.payload)
        self.assertEqual((st.mode, st.uid, st.gid, st.size, st.atime,
                          st.mtime, st.ctime, st.is_file, st.is_dir),
                         (0o100644, 0, 0, 11, 1700000001, 1700000001,
                          1700000001, True, False))
        r = call(s, sid, 2, t.CMD_STAT, t.encode_path_payload("/"))
        root = t.decode_stat_payload(r.payload)
        self.assertEqual((root.mode, root.size, root.is_dir), (0o040755, 0, True))
        r = call(s, sid, 3, t.CMD_STAT, t.encode_path_payload("/EMPTY.TXT"))
        self.assertEqual((r.status, t.decode_stat_payload(r.payload).size), (0, 0))
        r = call(s, sid, 4, t.CMD_STAT, t.encode_path_payload("/NOPE.TXT"))
        self.assertEqual(r.status, t.ERR_ENOENT)
        # Read updates atime to the deterministic server clock.
        fd = call(s, sid, 5, t.CMD_OPEN, t.encode_open_payload(
            t.O_RDONLY, 0, "/DIR/A.TXT")).payload[0]
        call(s, sid, 6, t.CMD_READ, t.encode_read_payload(fd, 1))
        call(s, sid, 7, t.CMD_CLOSE, bytes([fd]))
        st = t.decode_stat_payload(call(
            s, sid, 8, t.CMD_STAT, t.encode_path_payload("/DIR/A.TXT")).payload)
        self.assertEqual((st.atime, st.mtime, st.ctime),
                         (1700000000, 1700000200, 1700000200))

    def test_plain_directory_raw_order_eof_and_handles(self):
        s = fresh_server()
        sid = mount_ok(s)
        r = call(s, sid, 1, t.CMD_OPENDIR, t.encode_path_payload("/DIR"))
        self.assertEqual((r.status, r.payload), (0, b"\x00"))
        names = []
        for seq in range(2, 12):
            r = call(s, sid, seq, t.CMD_READDIR, b"\x00")
            if r.status == t.ERR_EOF:
                self.assertEqual(r.payload, b"")
                break
            self.assertEqual(r.status, 0)
            names.append(t.decode_readdir_reply(r.payload))
        self.assertEqual(names, [".", "..", ".HIDDEN", "A.TXT", "B.TXT",
                                 "C.BIN", "SUB"])
        # EOF repeats until closed; bad handle and file opendir errors.
        self.assertEqual(call(s, sid, 12, t.CMD_READDIR, b"\x00").status,
                         t.ERR_EOF)
        self.assertEqual(call(s, sid, 13, t.CMD_READDIR, b"\x05").status,
                         t.ERR_EBADF)
        self.assertEqual(call(s, sid, 14, t.CMD_OPENDIR,
                              t.encode_path_payload("/HELLO.TXT")).status,
                         t.ERR_ENOTDIR)
        self.assertEqual(call(s, sid, 15, t.CMD_OPENDIR,
                              t.encode_path_payload("/NOPE")).status,
                         t.ERR_ENOENT)
        self.assertEqual(call(s, sid, 16, t.CMD_CLOSEDIR, b"\x05").status,
                         t.ERR_EBADF)
        self.assertEqual(call(s, sid, 17, t.CMD_CLOSEDIR, b"\x00").status, 0)
        self.assertEqual(call(s, sid, 18, t.CMD_READDIR, b"\x00").status,
                         t.ERR_EBADF)
        # 8 dir handles max; handles allocated lowest-free and reused.
        for i in range(8):
            r = call(s, sid, 20 + i, t.CMD_OPENDIR,
                     t.encode_path_payload("/DIR"))
            self.assertEqual((r.status, r.payload), (0, bytes([i])))
        self.assertEqual(call(s, sid, 28, t.CMD_OPENDIR,
                              t.encode_path_payload("/DIR")).status,
                         t.ERR_EMFILE)
        call(s, sid, 29, t.CMD_CLOSEDIR, bytes([3]))
        self.assertEqual(call(s, sid, 30, t.CMD_OPENDIR,
                              t.encode_path_payload("/DIR")).payload, b"\x03")
        # READDIRX on a plain OPENDIR handle is rejected.
        self.assertEqual(call(s, sid, 31, t.CMD_READDIRX,
                              t.encode_readdirx_payload(0, 0)).status,
                         t.ERR_EINVAL)

    def test_opendirx_sorting_and_filter_options(self):
        s = fresh_server()
        sid = mount_ok(s)

        def names(diropt=0, dirsort=0, max_results=0, wildcard="",
                  batch=0):
            r = call(s, sid, 1, t.CMD_OPENDIRX, t.encode_opendirx_payload(
                diropt, dirsort, max_results, wildcard, "/DIR"))
            self.assertEqual(r.status, 0)
            h, count = t.decode_opendirx_reply(r.payload)
            out = []
            while True:
                rr = call(s, sid, 2, t.CMD_READDIRX,
                          t.encode_readdirx_payload(h, batch))
                if rr.status == t.ERR_EOF:
                    break
                self.assertEqual(rr.status, 0)
                reply = t.decode_readdirx_reply(rr.payload)
                out.extend(e.name for e in reply.entries)
                if reply.dir_status & t.TNFS_DIRSTATUS_EOF:
                    break
            call(s, sid, 3, t.CMD_CLOSEDIR, bytes([h]))
            self.assertEqual(len(out), count)
            return out

        # Default: dirs first, case-insensitive name ascending; skips dot,
        # dotdot, hidden and wildcard-by-default applies to files only.
        self.assertEqual(names(), ["SUB", "A.TXT", "B.TXT", "C.BIN"])
        self.assertEqual(names(wildcard="*.TXT"), ["SUB", "A.TXT", "B.TXT"])
        self.assertEqual(names(diropt=t.TNFS_DIROPT_DIR_PATTERN,
                               wildcard="S*"), ["SUB"])
        self.assertEqual(names(diropt=t.TNFS_DIROPT_NO_SKIPHIDDEN),
                         ["SUB", ".HIDDEN", "A.TXT", "B.TXT", "C.BIN"])
        self.assertEqual(names(diropt=t.TNFS_DIROPT_NO_SKIPHIDDEN |
                               t.TNFS_DIROPT_NO_SKIPSPECIAL),
                         [".", "..", "SUB", ".HIDDEN", "A.TXT", "B.TXT",
                          "C.BIN"])
        self.assertEqual(names(diropt=t.TNFS_DIROPT_NO_FOLDERSFIRST,
                               dirsort=t.TNFS_DIRSORT_CASE),
                         ["A.TXT", "B.TXT", "C.BIN", "SUB"])
        self.assertEqual(names(diropt=t.TNFS_DIROPT_NO_FOLDERS),
                         ["A.TXT", "B.TXT", "C.BIN"])
        self.assertEqual(names(dirsort=t.TNFS_DIRSORT_SIZE),
                         ["SUB", "A.TXT", "B.TXT", "C.BIN"])
        self.assertEqual(names(dirsort=t.TNFS_DIRSORT_SIZE |
                               t.TNFS_DIRSORT_DESCENDING),
                         ["SUB", "C.BIN", "B.TXT", "A.TXT"])
        self.assertEqual(names(dirsort=t.TNFS_DIRSORT_MODIFIED),
                         ["SUB", "B.TXT", "C.BIN", "A.TXT"])
        self.assertEqual(names(dirsort=t.TNFS_DIRSORT_NONE),
                         ["A.TXT", "B.TXT", "C.BIN", "SUB"])
        self.assertEqual(names(diropt=t.TNFS_DIROPT_NO_SKIPHIDDEN |
                               t.TNFS_DIROPT_NO_SKIPSPECIAL |
                               t.TNFS_DIROPT_NO_FOLDERSFIRST,
                               dirsort=t.TNFS_DIRSORT_SIZE |
                               t.TNFS_DIRSORT_DESCENDING, wildcard="*"),
                         ["C.BIN", "B.TXT", "A.TXT", ".HIDDEN", "SUB",
                          "..", "."])
        self.assertEqual(names(dirsort=t.TNFS_DIRSORT_NONE, max_results=2),
                         ["A.TXT", "B.TXT"])
        self.assertEqual(names(diropt=t.TNFS_DIROPT_NO_SKIPHIDDEN |
                               t.TNFS_DIROPT_NO_SKIPSPECIAL,
                               dirsort=t.TNFS_DIRSORT_CASE, batch=2),
                         [".", "..", "SUB", ".HIDDEN", "A.TXT", "B.TXT",
                          "C.BIN"])
        # Invalid options fail closed without creating a handle.
        for diropt, dirsort in ((0x40, 0), (0, 0x40),
                                (t.TNFS_DIROPT_TRAVERSE, 0)):
            r = call(s, sid, 10, t.CMD_OPENDIRX,
                     t.encode_opendirx_payload(diropt, dirsort, 0, "", "/DIR"))
            self.assertEqual(r.status, t.ERR_EINVAL)
        self.assertEqual(call(s, sid, 11, t.CMD_READDIRX,
                              t.encode_readdirx_payload(0, 0)).status,
                         t.ERR_EBADF)

    def test_readdirx_pagination_positions_and_eof_flag(self):
        s = fresh_server()
        sid = mount_ok(s)
        r = call(s, sid, 1, t.CMD_OPENDIRX, t.encode_opendirx_payload(
            0, 0, 0, "*.TXT", "/DIR"))
        h, count = t.decode_opendirx_reply(r.payload)
        self.assertEqual((h, count), (0, 3))
        seen = []
        rr = call(s, sid, 2, t.CMD_READDIRX, t.encode_readdirx_payload(0, 1))
        reply = t.decode_readdirx_reply(rr.payload)
        self.assertEqual((reply.count, reply.dir_status, reply.pos),
                         (1, 0, 0))
        seen.append(reply.entries[0].name)
        rr = call(s, sid, 3, t.CMD_READDIRX, t.encode_readdirx_payload(0, 1))
        reply = t.decode_readdirx_reply(rr.payload)
        self.assertEqual((reply.count, reply.dir_status, reply.pos),
                         (1, 0, 1))
        seen.append(reply.entries[0].name)
        rr = call(s, sid, 4, t.CMD_READDIRX, t.encode_readdirx_payload(0, 1))
        reply = t.decode_readdirx_reply(rr.payload)
        self.assertEqual((reply.count, reply.dir_status, reply.pos),
                         (1, t.TNFS_DIRSTATUS_EOF, 2))
        seen.append(reply.entries[0].name)
        self.assertEqual(seen, ["SUB", "A.TXT", "B.TXT"])
        rr = call(s, sid, 5, t.CMD_READDIRX, t.encode_readdirx_payload(0, 1))
        self.assertEqual((rr.status, rr.payload), (t.ERR_EOF, b""))
        # READDIR on an exhausted extended handle is at EOF; a fresh
        # extended handle yields its first selected name to READDIR too.
        self.assertEqual(call(s, sid, 6, t.CMD_READDIR,
                              bytes([h])).status, t.ERR_EOF)
        call(s, sid, 7, t.CMD_CLOSEDIR, bytes([h]))
        r = call(s, sid, 8, t.CMD_OPENDIRX, t.encode_opendirx_payload(
            0, 0, 0, "", "/DIR"))
        h, _ = t.decode_opendirx_reply(r.payload)
        self.assertEqual(t.decode_readdir_reply(call(
            s, sid, 9, t.CMD_READDIR, bytes([h])).payload), "SUB")
        # Count 0 returns all remaining entries that fit in one datagram.
        call(s, sid, 10, t.CMD_CLOSEDIR, bytes([h]))
        r = call(s, sid, 11, t.CMD_OPENDIRX, t.encode_opendirx_payload(
            0, 0, 0, "", "/DIR"))
        h, _ = t.decode_opendirx_reply(r.payload)
        rr = call(s, sid, 12, t.CMD_READDIRX, t.encode_readdirx_payload(h, 0))
        reply = t.decode_readdirx_reply(rr.payload)
        self.assertEqual(reply.count, 4)
        self.assertEqual(reply.dir_status, t.TNFS_DIRSTATUS_EOF)
        self.assertEqual([e.name for e in reply.entries],
                         ["SUB", "A.TXT", "B.TXT", "C.BIN"])

    def test_malformed_requests_preserve_state(self):
        s = fresh_server()
        sid = mount_ok(s)
        before = {p: bytes(n.data) for p, n in s.fs.nodes.items()}
        bad_packets = [
            b"\x00\x00\x00",
            t.encode_request(sid, 1, t.CMD_OPEN,
                             t.encode_open_payload(t.O_WRONLY | t.O_CREAT,
                                                   0o644, "/NO.TXT") + b"Z"),
            t.encode_request(sid, 2, t.CMD_READ,
                             t.encode_read_payload(0, 4) + b"Z"),
            t.encode_request(sid, 3, t.CMD_STAT,
                             t.encode_path_payload("/") + b"Z"),
            struct.pack("<HBB", 0, 0, t.CMD_MOUNT) + b"\x02\x01/",
            t.encode_request(sid, 3, t.CMD_UMOUNT, b"Z"),
            b"\x00" * 533,
        ]
        for pkt in bad_packets:
            with self.assertRaises(t.TnfsCodecError):
                s.process(pkt, peer=("direct", 0))
        self.assertNotIn("/NO.TXT", s.fs.nodes)
        self.assertEqual({p: bytes(n.data) for p, n in s.fs.nodes.items()},
                         before)
        self.assertEqual(s.sessions[("direct", 0), sid].fds, {})
        # Server still answers normally after malformed datagrams.
        self.assertEqual(call(s, sid, 4, t.CMD_STAT,
                              t.encode_path_payload("/")).status, 0)

    def test_eagain_backoff_option(self):
        s = fresh_server(eagain_once_cmd=t.CMD_STAT, eagain_retry_ms=1)
        port = s.start()
        try:
            with t.TnfsOracleClient("127.0.0.1", port, timeout=1.0,
                                    retries=1) as c:
                c.mount()
                st = c.stat("/HELLO.TXT")
                self.assertEqual(st.size, 11)
                self.assertTrue(s._eagain_done)
                c.umount()
        finally:
            s.stop()


class VectorTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.doc = json.loads(VECTORS.read_text(encoding="utf-8"))

    def test_vector_document_and_counts(self):
        doc = t.validate_vectors_document(self.doc)
        self.assertEqual(doc["schema"], "a2-tnfs-vectors-v1")
        self.assertEqual(doc["protocol_version"], [1, 3])
        self.assertEqual(doc["max_message_bytes"], 532)
        self.assertGreaterEqual(len(doc["good"]), 8)
        self.assertGreaterEqual(len(doc["bad"]), 20)
        self.assertGreaterEqual(sum(len(v["steps"]) for v in doc["good"]), 50)
        self.assertGreaterEqual(sum(len(v["steps"]) for v in doc["bad"]), 30)
        # Frozen, independently observable wire bytes in the vector file.
        first = doc["good"][0]
        self.assertEqual(first["name"], "mount-anonymous-v12-umount")
        self.assertEqual(first["steps"][0]["request_hex"],
                         "0000000002012f000000")
        self.assertEqual(first["steps"][0]["expect_hex"],
                         "01000000000301e803")
        self.assertEqual(first["steps"][0]["expect_status"], "OK")
        self.assertEqual(first["steps"][1]["expect_hex"], "0100010100")
        bad_names = {v["name"] for v in doc["bad"]}
        for needle in ("bad-mount-version-eproto",
                       "bad-mount-credentials-eacces",
                       "bad-unknown-session-ebadsession",
                       "bad-open-missing-enoent",
                       "bad-open-exclusive-eexist",
                       "bad-open-readonly-write-eacces",
                       "bad-open-directory-eisdir",
                       "bad-open-invalid-flags-einvalid",
                       "bad-read-bad-fd-ebadfd",
                       "bad-read-writeonly-ebadf",
                       "bad-write-readonly-ebadf",
                       "bad-header-truncated",
                       "bad-request-oversize"):
            self.assertIn(needle, bad_names)
        codec_bad = [s for v in doc["bad"] for s in v["steps"]
                     if "expect_codec_error" in s]
        status_bad = [s for v in doc["bad"] for s in v["steps"]
                      if "expect_status" in s and s["expect_status"] not in
                      ("OK",)]
        self.assertGreaterEqual(len(codec_bad), 5)
        self.assertGreaterEqual(len(status_bad), 20)

    def test_replay_all_good_vectors_exact(self):
        for vec in self.doc["good"]:
            actual = t.replay_vector(vec)
            self.assertEqual(len(actual), len(vec["steps"]), vec["name"])
            for step, got in zip(vec["steps"], actual):
                self.assertEqual(got, {"response_hex": step["expect_hex"]},
                                 vec["name"])

    def test_replay_all_bad_vectors_exact(self):
        for vec in self.doc["bad"]:
            actual = t.replay_vector(vec)
            self.assertEqual(len(actual), len(vec["steps"]), vec["name"])
            for step, got in zip(vec["steps"], actual):
                if "expect_codec_error" in step:
                    self.assertIn("codec_error", got, vec["name"])
                    self.assertIn(step["expect_codec_error"],
                                  got["codec_error"], vec["name"])
                else:
                    self.assertEqual(got, {"response_hex": step["expect_hex"]},
                                     vec["name"])

    def test_validate_vectors_cli(self):
        c = run_cli("--validate-vectors", VECTORS)
        self.assertEqual(c.returncode, 0, c.stderr)
        data = json.loads(c.stdout)
        self.assertEqual((data["valid"], data["good_vectors"],
                          data["bad_vectors"], data["schema"]),
                         (True, 8, 27, "a2-tnfs-oracle-v1"))
        # Missing file and malformed document fail closed.
        c = run_cli("--validate-vectors", ROOT / "tests/protocol/nope.json")
        self.assertNotEqual(c.returncode, 0)
        self.assertIn("a2-tnfs-oracle:", c.stderr)

    def test_vector_file_independent_mutation_detection(self):
        # Mutating a frozen byte must make replay fail; proves vectors are
        # not merely a re-encoding of runtime state.
        vec = copy.deepcopy(self.doc["good"][0])
        vec["steps"][0]["expect_hex"] = "01000000000301e804"
        with self.assertRaises(AssertionError):
            t.replay_vector(vec)
        vec = copy.deepcopy(self.doc["bad"][0])
        vec["steps"][0]["expect_status"] = "OK"
        with self.assertRaises(AssertionError):
            t.replay_vector(vec)


class UdpClientTests(unittest.TestCase):
    def setUp(self):
        self.server = fresh_server()
        self.port = self.server.start()
        self.addCleanup(self.server.stop)

    def test_loopback_full_session_options(self):
        with t.TnfsOracleClient("127.0.0.1", self.port, timeout=2.0) as c:
            m = c.mount(version=(1, 2), user="", password="")
            self.assertEqual(m, {"session": 1, "version": (1, 3),
                                 "retry_ms": 1000})
            self.assertEqual(c.listdir("/DIR"),
                             [".", "..", ".HIDDEN", "A.TXT", "B.TXT",
                              "C.BIN", "SUB"])
            h, count, entries = c.listdirx("/DIR", wildcard="*.TXT",
                                           batch=1)
            self.assertEqual((h, count, [e.name for e in entries]),
                             (0, 3, ["SUB", "A.TXT", "B.TXT"]))
            st = c.stat("/DIR/A.TXT")
            self.assertEqual((st.size, st.mode, st.is_file), (5, 0o100644, True))
            fd = c.open("/HELLO.TXT", t.O_RDONLY)
            self.assertEqual(c.read(fd, 5), b"hello")
            self.assertEqual(c.read_all(fd), b" tnfs\n")
            self.assertEqual(c.read(fd, 10), b"")
            c.close_file(fd)
            fd = c.open("/NEW.TXT", t.O_WRONLY | t.O_CREAT | t.O_TRUNC,
                        0o640)
            self.assertEqual(c.write(fd, b"loopback"), 8)
            c.close_file(fd)
            fd = c.open("/NEW.TXT", t.O_RDONLY)
            self.assertEqual(c.read_all(fd), b"loopback")
            c.close_file(fd)
            with self.assertRaises(t.TnfsStatusError) as cm:
                c.open("/NOPE.TXT")
            self.assertEqual(cm.exception.status, t.ERR_ENOENT)
            c.umount()
            self.assertIsNone(c.session)
            self.assertIsNone(c.retry_ms)

    def test_loopback_mountpoint_and_credentials(self):
        server = fresh_server(credentials={"alice": "secret"})
        port = server.start()
        self.addCleanup(server.stop)
        with t.TnfsOracleClient("127.0.0.1", port, timeout=2.0) as c:
            with self.assertRaises(t.TnfsStatusError) as cm:
                c.mount(user="alice", password="wrong")
            self.assertEqual(cm.exception.status, t.ERR_EACCES)
            m = c.mount(mountpoint="/DIR", user="alice", password="secret",
                        version=(1, 3))
            self.assertEqual((m["session"], m["version"]), (1, (1, 3)))
            self.assertEqual(c.read_all(c.open("/A.TXT")), b"alpha")
            c.umount()

    def test_client_transport_errors_and_eagain(self):
        # EAGAIN once is retried after backoff with the same sequence.
        s = fresh_server(eagain_once_cmd=t.CMD_READ, eagain_retry_ms=1)
        port = s.start()
        try:
            with t.TnfsOracleClient("127.0.0.1", port, timeout=1.0,
                                    retries=1) as c:
                c.mount()
                fd = c.open("/HELLO.TXT")
                self.assertEqual(c.read_all(fd), b"hello tnfs\n")
                c.close_file(fd)
                c.umount()
            self.assertTrue(s._eagain_done)
        finally:
            s.stop()
        # A silent fake UDP socket deterministically raises transport error.
        class SilentSock:
            def __init__(self):
                self.sent = 0

            def sendto(self, data, addr):
                self.sent += 1
                return len(data)

            def settimeout(self, timeout):
                pass

            def recvfrom(self, n):
                raise socket.timeout()

            def close(self):
                pass

        fake = SilentSock()
        with t.TnfsOracleClient("127.0.0.1", 14444, timeout=0.01,
                                retries=1, sock=fake) as c:
            with self.assertRaises(t.TnfsTransportError):
                c.mount()
            self.assertEqual(fake.sent, 2)

    def test_server_bind_is_loopback_only(self):
        s = fresh_server()
        with self.assertRaises(ValueError):
            s.start(host="0.0.0.0")
        self.addCleanup(s.stop)

    def test_cli_self_test_demo_and_decode(self):
        c = run_cli("--self-test")
        self.assertEqual(c.returncode, 0, c.stderr)
        self.assertIn("a2-tnfs-oracle: SELF-TEST PASS", c.stdout)
        c = run_cli("--demo")
        self.assertEqual(c.returncode, 0, c.stderr)
        demo = json.loads(c.stdout)
        self.assertEqual(demo["schema"], "a2-tnfs-oracle-v1")
        self.assertEqual(demo["mount"],
                         {"session": 1, "version": [1, 3], "retry_ms": 1000})
        self.assertEqual(demo["stat"], {"mode": 0o100644, "size": 11,
                                        "is_dir": False})
        self.assertEqual(demo["read_text"], "hello tnfs\n")
        self.assertEqual(demo["dir_entries"], ["SUB", "A.TXT"])
        d2 = run_cli("--demo")
        self.assertEqual(c.stdout, d2.stdout)
        # Decode request/response exact from vector bytes.
        c = run_cli("--decode-request", "0000000002012f000000")
        self.assertEqual(c.returncode, 0, c.stderr)
        req = json.loads(c.stdout)["request"]
        self.assertEqual((req["conn_id"], req["seq"], req["cmd"],
                          req["cmd_name"], req["payload_hex"]),
                         (0, 0, 0, "MOUNT", "02012f000000"))
        c = run_cli("--decode-response", "01000000000301e803")
        self.assertEqual(c.returncode, 0, c.stderr)
        resp = json.loads(c.stdout)["response"]
        self.assertEqual((resp["conn_id"], resp["seq"], resp["cmd_name"],
                          resp["status"], resp["status_name"],
                          resp["payload_hex"]),
                         (1, 0, "MOUNT", 0, "OK", "0301e803"))
        # Malformed hex is a usage/codec error (exit 2).
        c = run_cli("--decode-request", "000000")
        self.assertEqual(c.returncode, 2)
        self.assertIn("a2-tnfs-oracle:", c.stderr)
        c = run_cli()
        self.assertEqual(c.returncode, 2)


class HygieneTests(unittest.TestCase):
    def test_stdlib_only_imports_no_external_network(self):
        tree = ast.parse(TOOL.read_text(encoding="utf-8"))
        imports = set()
        for node in ast.walk(tree):
            if isinstance(node, ast.Import):
                imports.update(alias.name.split(".")[0] for alias in node.names)
            elif isinstance(node, ast.ImportFrom):
                if node.module:
                    imports.add(node.module.split(".")[0])
        self.assertEqual(imports, {
            "__future__", "argparse", "json", "socket", "struct",
            "sys", "threading", "time", "dataclasses", "typing",
        })
        for forbidden in ("subprocess", "urllib", "http", "requests", "ssl",
                          "hashlib", "ctypes"):
            self.assertNotIn(forbidden, imports)
        src = TOOL.read_text(encoding="utf-8")
        self.assertIn('host != "127.0.0.1"', src)
        self.assertNotIn("0.0.0.0", src)
        self.assertNotIn("/dev/tty", src)

    def test_vector_and_doc_artifacts_present(self):
        self.assertTrue(VECTORS.is_file())
        self.assertTrue(DOC.is_file())
        doc = DOC.read_text(encoding="utf-8")
        for needle in ("Uthernet II", "W5100", "TNFS 1.3", "16384",
                       "OPENDIRX", "READDIRX", "known-good", "known-bad"):
            self.assertIn(needle, doc)
        self.assertIn("a2_tnfs_oracle.py", doc)
        self.assertIn("tnfs-oracle-vectors.json", doc)

    def test_host_scripts_wiring_and_tmp_guards(self):
        script = (ROOT / "scripts" / "test-host-scripts.sh").read_text(
            encoding="utf-8")
        self.assertIn("tools/test-a2_tnfs_oracle.py", script)
        for path in (TOOL, ROOT / "tools" / "test-a2_tnfs_oracle.py"):
            self.assertNotIn("\x00", path.read_text(encoding="utf-8"))


class NewOpsTests(unittest.TestCase):
    """A2-2387: MKDIR/RMDIR/TELLDIR/UNLINK/CHMOD/RENAME/SIZE/FREE.

    Opcode and payload expectations mirror the pinned tnfsd dispatch
    tables (dircmd 0x15 TELLDIR, filecmd 0x26 UNLINK / 0x27 CHMOD /
    0x28 RENAME, devcmd 0x30..0x33 SIZE/FREE/SIZEBYTES/FREEBYTES),
    verified against the pinned tnfsd binary on loopback.
    """

    def setUp(self):
        self.fs = seeded_fs()
        self.server = t.TnfsOracleServer(self.fs)
        self.port = self.server.start()
        self.addCleanup(self.server.stop)
        self.client = t.TnfsOracleClient("127.0.0.1", self.port,
                                         timeout=2.0)
        self.addCleanup(self.client.close)
        self.client.mount()

    def status_of(self, fn, *args):
        with self.assertRaises(t.TnfsStatusError) as cm:
            fn(*args)
        return cm.exception.status

    def test_pinned_new_opcode_constants(self):
        self.assertEqual(
            (t.CMD_MKDIR, t.CMD_RMDIR, t.CMD_TELLDIR, t.CMD_UNLINK,
             t.CMD_CHMOD, t.CMD_RENAME, t.CMD_SIZE, t.CMD_FREE,
             t.CMD_SIZEBYTES, t.CMD_FREEBYTES),
            (0x13, 0x14, 0x15, 0x26, 0x27, 0x28, 0x30, 0x31, 0x32, 0x33))
        for cmd in (t.CMD_MKDIR, t.CMD_RMDIR, t.CMD_TELLDIR, t.CMD_UNLINK,
                    t.CMD_CHMOD, t.CMD_RENAME, t.CMD_SIZE, t.CMD_FREE,
                    t.CMD_SIZEBYTES, t.CMD_FREEBYTES):
            self.assertIn(cmd, t.SUPPORTED_COMMANDS)

    def test_new_codec_exact_bytes_and_rejections(self):
        # CHMOD: mode u16le + path\0 (tnfsd masks mode & 0o777 server-side).
        self.assertEqual(t.encode_chmod_payload(0o600, "/A.TXT"),
                         struct.pack("<H", 0o600) + b"/A.TXT\x00")
        self.assertEqual(t.decode_chmod_payload(
            t.encode_chmod_payload(0o4755, "/A.TXT")),
            t.ChmodPayload(0o4755, "/A.TXT"))
        with self.assertRaises(t.TnfsCodecError):
            t.decode_chmod_payload(struct.pack("<H", 0o600) + b"/A.TXT")
        with self.assertRaises(t.TnfsCodecError):
            t.decode_chmod_payload(
                t.encode_chmod_payload(0o600, "/A.TXT") + b"X")
        # RENAME: old\0new\0; a single string is a codec error.
        self.assertEqual(t.encode_rename_payload("/A", "/B"),
                         b"/A\x00/B\x00")
        self.assertEqual(t.decode_rename_payload(b"/A\x00/B\x00"),
                         t.RenamePayload("/A", "/B"))
        with self.assertRaises(t.TnfsCodecError):
            t.decode_rename_payload(b"/A\x00")
        with self.assertRaises(t.TnfsCodecError):
            t.decode_rename_payload(b"/A\x00/B\x00X")
        # u64 replies (SIZEBYTES/FREEBYTES) and u32 KiB replies.
        self.assertEqual(t.encode_u64_reply(0x1122334455667788),
                         struct.pack("<Q", 0x1122334455667788))
        self.assertEqual(t.decode_u64_reply(struct.pack("<Q", 42)), 42)
        with self.assertRaises(t.TnfsCodecError):
            t.decode_u64_reply(struct.pack("<I", 42))
        self.assertEqual(t.decode_lseek_reply(struct.pack("<I", 7)), 7)

    def test_mkdir_rmdir_roundtrip_and_errors(self):
        c = self.client
        c.mkdir("/NEWDIR")
        st = c.stat("/NEWDIR")
        self.assertTrue(st.is_dir)
        self.assertEqual(st.mode, t.S_IFDIR | 0o755)
        self.assertEqual(self.status_of(c.mkdir, "/NEWDIR"), t.ERR_EEXIST)
        self.assertEqual(self.status_of(c.mkdir, "/NOPE/SUB"),
                         t.ERR_ENOENT)
        self.assertEqual(self.status_of(c.mkdir, "/HELLO.TXT/SUB"),
                         t.ERR_ENOTDIR)
        self.assertEqual(self.status_of(c.rmdir, "/DIR"),
                         t.ERR_ENOTEMPTY)
        self.assertEqual(self.status_of(c.rmdir, "/HELLO.TXT"),
                         t.ERR_ENOTDIR)
        self.assertEqual(self.status_of(c.rmdir, "/"), t.ERR_EINVAL)
        self.assertEqual(self.status_of(c.rmdir, "/NOPE"), t.ERR_ENOENT)
        c.rmdir("/NEWDIR")
        self.assertEqual(self.status_of(c.stat, "/NEWDIR"), t.ERR_ENOENT)

    def test_unlink_roundtrip_and_errors(self):
        c = self.client
        self.assertEqual(self.status_of(c.unlink, "/DIR"), t.ERR_EISDIR)
        self.assertEqual(self.status_of(c.unlink, "/NOPE"), t.ERR_ENOENT)
        c.unlink("/HELLO.TXT")
        self.assertEqual(self.status_of(c.stat, "/HELLO.TXT"),
                         t.ERR_ENOENT)

    def test_chmod_roundtrip_mask_and_errors(self):
        c = self.client
        c.chmod("/HELLO.TXT", 0o600)
        self.assertEqual(c.stat("/HELLO.TXT").mode, t.S_IFREG | 0o600)
        # Server masks to permission bits only, like tnfsd (& 0o777).
        c.chmod("/HELLO.TXT", 0o4755)
        self.assertEqual(c.stat("/HELLO.TXT").mode & 0o7777, 0o755)
        self.assertEqual(self.status_of(c.chmod, "/NOPE", 0o600),
                         t.ERR_ENOENT)

    def test_rename_file_dir_replace_and_errors(self):
        c = self.client
        c.rename("/HELLO.TXT", "/RENAMED.TXT")
        fd = c.open("/RENAMED.TXT")
        self.assertEqual(c.read_all(fd), b"hello tnfs\n")
        c.close_file(fd)
        self.assertEqual(self.status_of(c.stat, "/HELLO.TXT"),
                         t.ERR_ENOENT)
        # Renaming a directory moves its whole subtree.
        c.rename("/DIR", "/MOVED")
        self.assertEqual(c.read_all(c.open("/MOVED/SUB/DEEP.TXT")),
                         b"deep")
        # File onto existing file replaces it (POSIX rename).
        c.rename("/RENAMED.TXT", "/MOVED/A.TXT")
        self.assertEqual(c.stat("/MOVED/A.TXT").size, 11)
        # Type mismatches and bad destinations.
        self.assertEqual(
            self.status_of(c.rename, "/MOVED/SUB", "/MOVED/B.TXT"),
            t.ERR_ENOTDIR)
        self.assertEqual(
            self.status_of(c.rename, "/MOVED", "/MOVED/A.TXT"),
            t.ERR_EINVAL)
        self.assertEqual(
            self.status_of(c.rename, "/MOVED/A.TXT", "/MOVED"),
            t.ERR_EISDIR)
        self.assertEqual(self.status_of(c.rename, "/NOPE", "/X"),
                         t.ERR_ENOENT)
        self.assertEqual(self.status_of(c.rename, "/MOVED/A.TXT",
                                        "/NOPE/X"), t.ERR_ENOENT)
        self.assertEqual(self.status_of(c.rename, "/MOVED",
                                        "/MOVED/SUB/INNER"),
                         t.ERR_EINVAL)
        self.assertEqual(self.status_of(c.rename, "/MOVED", "/"),
                         t.ERR_EINVAL)

    def test_telldir_cursor_and_errors(self):
        c = self.client
        h = c.opendir("/DIR")
        self.assertEqual(c.telldir(h), 0)
        self.assertEqual(c.readdir(h), ".")
        self.assertEqual(c.telldir(h), 1)
        self.assertEqual(c.readdir(h), "..")
        self.assertEqual(c.telldir(h), 2)
        self.assertEqual(self.status_of(c.telldir, 9), t.ERR_EBADF)
        c.closedir(h)
        self.assertEqual(self.status_of(c.telldir, h), t.ERR_EBADF)

    def test_size_free_capacity_accounting(self):
        c = self.client
        total = self.fs.capacity_bytes
        used = self.fs.used_bytes()
        self.assertEqual(c.size(by_bytes=True), total)
        self.assertEqual(c.size(), total >> 10)
        self.assertEqual(c.free(by_bytes=True), total - used)
        self.assertEqual(c.free(), (total - used) >> 10)
        before = c.free(by_bytes=True)
        c.unlink("/DIR/C.BIN")
        self.assertEqual(c.free(by_bytes=True), before + 10)
        self.assertEqual(c.size(by_bytes=True), total)


class DeterminismTests(unittest.TestCase):
    def test_vector_replay_twice_identical(self):
        doc = json.loads(VECTORS.read_text(encoding="utf-8"))
        a = [t.replay_vector(v) for v in doc["good"] + doc["bad"]]
        b = [t.replay_vector(v) for v in doc["good"] + doc["bad"]]
        self.assertEqual(a, b)

    def test_udp_demo_twice_identical(self):
        c1 = run_cli("--demo")
        c2 = run_cli("--demo")
        self.assertEqual((c1.returncode, c1.stdout),
                         (c2.returncode, c2.stdout))


if __name__ == "__main__":
    unittest.main()
