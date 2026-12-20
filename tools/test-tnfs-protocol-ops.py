#!/usr/bin/env python3
"""Bounded pure-HOST TNFS protocol operation tests (A2-2334).

Exercises the canonical strict TNFS 1.3 oracle/client in
tools/a2_tnfs_oracle.py directly and over loopback UDP:
  * MOUNT/UMOUNT lifecycle and error status codes;
  * OPEN/READ/WRITE/LSEEK/CLOSE and STAT, including signed LSEEK offsets and
    SEEK_SET/SEEK_CUR/SEEK_END;
  * OPENDIR/READDIR/CLOSEDIR lifecycle and error paths;
  * strict codec/length/range validation and malformed packet preservation;
  * scripted fake-socket stale/malformed/timeout/retry bounded handling.

No external network, real server, guest, kernel, MAME, Docker or hardware.
Run: python3 -I -B tools/test-tnfs-protocol-ops.py
"""
from __future__ import annotations

import ast
import json
import socket
import struct
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import a2_tnfs_oracle as t  # noqa: E402

TOOL = ROOT / "tools" / "a2_tnfs_oracle.py"
CLIENT = ROOT / "tools" / "a2_tnfs_client.py"
DOC = ROOT / "docs" / "architecture" / "tnfs-host-client.md"
WIRING = ROOT / "scripts" / "test-host-scripts.sh"
PEER = ("direct", 0)


def seeded_fs():
    fs = t.TnfsInMemoryFs()
    fs.add_dir("/DIR", mode=0o755, mtime=1700000100, ctime=1700000100)
    fs.add_dir("/DIR/SUB", mode=0o755, mtime=1700000100, ctime=1700000100)
    fs.add_file("/HELLO.TXT", b"hello tnfs\n", mode=0o644,
                mtime=1700000001, ctime=1700000001)
    fs.add_file("/RO.TXT", b"readonly", mode=0o444,
                mtime=1700000002, ctime=1700000002)
    fs.add_file("/DIR/A.TXT", b"alpha", mode=0o644,
                mtime=1700000200, ctime=1700000200)
    fs.add_file("/DIR/B.TXT", b"bravo!", mode=0o644,
                mtime=1700000150, ctime=1700000150)
    fs.add_file("/DIR/SUB/DEEP.TXT", b"deep", mode=0o644,
                mtime=1700000190, ctime=1700000190)
    return fs


def call_raw(server, sid, seq, cmd, payload=b"", peer=PEER):
    return t.decode_response(server.process(
        t.encode_request(sid, seq, cmd, payload), peer=peer))


def mount_ok(server, peer=PEER, **kwargs):
    pkt = t.encode_mount_payload(
        kwargs.get("mountpoint", "/"), kwargs.get("user", ""),
        kwargs.get("password", ""), kwargs.get("version", t.PROTOCOL_VERSION))
    resp = call_raw(server, 0, 0, t.CMD_MOUNT, pkt, peer=peer)
    if resp.status != t.ERR_OK:
        raise AssertionError("mount failed: 0x%02x" % resp.status)
    return resp.conn_id


class CodecTests(unittest.TestCase):
    def test_lseek_wire_constants_and_roundtrip(self):
        self.assertEqual(t.CMD_LSEEK, 0x25)
        self.assertEqual(t.COMMAND_NAMES[t.CMD_LSEEK], "LSEEK")
        self.assertEqual((t.SEEK_SET, t.SEEK_CUR, t.SEEK_END), (0, 1, 2))
        self.assertEqual(t.encode_lseek_payload(7, 6, t.SEEK_SET),
                         bytes.fromhex("070006000000"))
        self.assertEqual(t.encode_lseek_payload(7, -2, t.SEEK_CUR),
                         bytes.fromhex("0701feffffff"))
        self.assertEqual(t.encode_lseek_payload(255, 0x7FFFFFFF, t.SEEK_END),
                         bytes.fromhex("ff02ffffff7f"))
        for fd, offset, whence in ((0, 0, t.SEEK_SET),
                                   (7, -2, t.SEEK_CUR),
                                   (255, -0x80000000, t.SEEK_END),
                                   (12, 0x7FFFFFFF, t.SEEK_SET)):
            raw = t.encode_lseek_payload(fd, offset, whence)
            self.assertEqual(len(raw), 6)
            p = t.decode_lseek_payload(raw)
            self.assertEqual((p.fd, p.offset, p.whence),
                             (fd, offset, whence))
        self.assertEqual(t.encode_lseek_reply(0x01020304),
                         bytes.fromhex("04030201"))
        self.assertEqual(t.decode_lseek_reply(bytes.fromhex("04030201")),
                         0x01020304)
        self.assertEqual(t.decode_lseek_reply(b"\x00" * 4), 0)

    def test_lseek_codec_rejects_malformed_and_out_of_range(self):
        for args in ((True, 0, 0), (7, True, 0), (7, 0, True),
                     (-1, 0, 0), (256, 0, 0), (7, -0x80000001, 0),
                     (7, 0x80000000, 0), (7, 0, -1), (7, 0, 3)):
            with self.assertRaises(t.TnfsCodecError):
                t.encode_lseek_payload(*args)
        for raw in (b"", b"\x00" * 5, b"\x00" * 7,
                    struct.pack("<BBi", 0, 3, 0)):
            with self.assertRaises(t.TnfsCodecError):
                t.decode_lseek_payload(raw)
        for args in ((-1,), (0x100000000,), (True,)):
            with self.assertRaises(t.TnfsCodecError):
                t.encode_lseek_reply(*args)
        for raw in (b"", b"\x00" * 3, b"\x00" * 5):
            with self.assertRaises(t.TnfsCodecError):
                t.decode_lseek_reply(raw)

    def test_envelope_request_response_strict_lseek(self):
        payload = t.encode_lseek_payload(4, 9, t.SEEK_CUR)
        pkt = t.encode_request(0x1234, 7, t.CMD_LSEEK, payload)
        req = t.decode_request(pkt)
        self.assertEqual((req.conn_id, req.seq, req.cmd, req.payload),
                         (0x1234, 7, t.CMD_LSEEK, payload))
        resp_raw = t.encode_response(0x1234, 7, t.CMD_LSEEK, t.ERR_OK,
                                     t.encode_lseek_reply(13))
        resp = t.decode_response(resp_raw)
        self.assertEqual((resp.conn_id, resp.seq, resp.cmd, resp.status),
                         (0x1234, 7, t.CMD_LSEEK, t.ERR_OK))
        self.assertEqual(t.decode_lseek_reply(resp.payload), 13)
        # An oversized LSEEK envelope is rejected before any dispatch.
        with self.assertRaises(t.TnfsCodecError):
            t.encode_request(1, 0, t.CMD_LSEEK,
                             b"x" * (t.MAX_MESSAGE_BYTES - 3))


class DirectServerTests(unittest.TestCase):
    def setUp(self):
        self.server = t.TnfsOracleServer(seeded_fs())
        self.sid = mount_ok(self.server)
        self.seq = 0

    def call(self, cmd, payload=b"", expect=t.ERR_OK):
        self.seq += 1
        resp = call_raw(self.server, self.sid, self.seq, cmd, payload)
        self.assertEqual(resp.status, expect,
                         "cmd=0x%02x status=0x%02x expected=0x%02x" %
                         (cmd, resp.status, expect))
        return resp

    def test_mount_umount_lifecycle_and_errors(self):
        srv = t.TnfsOracleServer(seeded_fs(),
                                 credentials={"alice": "secret"})
        cases = [
            ("/", "alice", "wrong", (1, 3), t.ERR_EACCES),
            ("/", "", "", (1, 3), t.ERR_EACCES),
            ("/", "alice", "secret", (2, 0), t.ERR_EPROTO),
            ("/NOPE", "alice", "secret", (1, 3), t.ERR_ENOENT),
            ("/HELLO.TXT", "alice", "secret", (1, 3), t.ERR_ENOTDIR),
        ]
        for mp, user, password, version, expect in cases:
            pkt = t.encode_mount_payload(mp, user, password, version)
            resp = call_raw(srv, 0, 0, t.CMD_MOUNT, pkt)
            self.assertEqual(resp.status, expect)
            self.assertEqual(resp.conn_id, 0)
            self.assertEqual(t.decode_mount_error_payload(resp.payload),
                             (1, 3))
            self.assertEqual(t.status_name(resp.status),
                             t.STATUS_NAMES[expect])
        # Malformed MOUNT payloads fail closed before creating a session.
        for payload in (b"", b"\x03\x01", b"\x03\x01/\x00a\x00",
                        b"\x03\x01/\x00a\x00b\x00\x00"):
            with self.assertRaises(t.TnfsCodecError):
                srv.process(t.encode_request(
                    0, 0, t.CMD_MOUNT, payload), peer=PEER)
        self.assertEqual(srv.sessions, {})
        # Successful mount/unmount and EBADSESSION/unknown-command errors.
        sid = mount_ok(srv, user="alice", password="secret")
        self.sid = sid
        self.call(0x7E, expect=t.ERR_ENOSYS)
        self.call(t.CMD_UMOUNT, expect=t.ERR_OK)
        self.call(t.CMD_UMOUNT, expect=t.ERR_EBADSESSION)

    def test_open_read_write_lseek_close_and_stat(self):
        open_payload = t.encode_open_payload(
            t.O_RDWR | t.O_CREAT | t.O_TRUNC, 0o640, "/NEW.DAT")
        r = self.call(t.CMD_OPEN, open_payload)
        fd = t.decode_fd_payload(r.payload, "fd")
        self.assertEqual(self.call(t.CMD_WRITE, t.encode_write_payload(
            fd, b"abcdef")).payload, t.encode_u16_reply(6))
        self.assertEqual(self.call(t.CMD_LSEEK, t.encode_lseek_payload(
            fd, 0, t.SEEK_SET)).payload, t.encode_lseek_reply(0))
        self.assertEqual(t.decode_read_reply(self.call(
            t.CMD_READ, t.encode_read_payload(fd, 3)).payload), b"abc")
        self.assertEqual(self.call(t.CMD_LSEEK, t.encode_lseek_payload(
            fd, 1, t.SEEK_CUR)).payload, t.encode_lseek_reply(4))
        self.assertEqual(t.decode_read_reply(self.call(
            t.CMD_READ, t.encode_read_payload(fd, 2)).payload), b"ef")
        self.assertEqual(self.call(t.CMD_LSEEK, t.encode_lseek_payload(
            fd, -2, t.SEEK_END)).payload, t.encode_lseek_reply(4))
        self.assertEqual(t.decode_read_reply(self.call(
            t.CMD_READ, t.encode_read_payload(fd, 4)).payload), b"ef")
        self.call(t.CMD_READ, t.encode_read_payload(fd, 2), expect=t.ERR_EOF)
        self.assertEqual(self.call(t.CMD_LSEEK, t.encode_lseek_payload(
            fd, 10, t.SEEK_SET)).payload, t.encode_lseek_reply(10))
        self.call(t.CMD_READ, t.encode_read_payload(fd, 2), expect=t.ERR_EOF)
        self.assertEqual(self.call(t.CMD_LSEEK, t.encode_lseek_payload(
            fd, 2, t.SEEK_SET)).payload, t.encode_lseek_reply(2))
        self.assertEqual(t.decode_u16_reply(self.call(
            t.CMD_WRITE, t.encode_write_payload(fd, b"XY")).payload), 2)
        self.assertEqual(self.call(t.CMD_LSEEK, t.encode_lseek_payload(
            fd, 0, t.SEEK_SET)).payload, t.encode_lseek_reply(0))
        self.assertEqual(t.decode_read_reply(self.call(
            t.CMD_READ, t.encode_read_payload(fd, 10)).payload), b"abXYef")
        self.assertEqual(self.call(t.CMD_LSEEK, t.encode_lseek_payload(
            fd, 0x7FFFFFFF, t.SEEK_SET)).payload,
            t.encode_lseek_reply(0x7FFFFFFF))
        self.assertEqual(self.call(t.CMD_LSEEK, t.encode_lseek_payload(
            fd, -1, t.SEEK_SET), t.ERR_EINVAL).status, t.ERR_EINVAL)
        self.assertEqual(self.call(t.CMD_LSEEK, t.encode_lseek_payload(
            fd, 0, t.SEEK_SET)).payload, t.encode_lseek_reply(0))
        # STAT reflects the in-place write; other status codes are explicit.
        st = t.decode_stat_payload(self.call(
            t.CMD_STAT, t.encode_path_payload("/NEW.DAT")).payload)
        self.assertEqual((st.size, st.mode, st.is_file),
                         (6, t.S_IFREG | 0o640, True))
        self.call(t.CMD_STAT, t.encode_path_payload("/NOPE"),
                  expect=t.ERR_ENOENT)
        self.call(t.CMD_OPEN, t.encode_open_payload(
            t.O_RDONLY, 0, "/DIR"), expect=t.ERR_EISDIR)
        self.call(t.CMD_OPEN, t.encode_open_payload(
            t.O_WRONLY | t.O_CREAT | t.O_EXCL, 0o644, "/NEW.DAT"),
            expect=t.ERR_EEXIST)
        self.call(t.CMD_OPEN, t.encode_open_payload(
            t.O_RDONLY, 0, "/NOPE"), expect=t.ERR_ENOENT)
        self.call(t.CMD_OPEN, t.encode_open_payload(
            t.O_WRONLY | t.O_CREAT, 0o644, "/HELLO.TXT/CHILD"),
            expect=t.ERR_ENOTDIR)
        self.call(t.CMD_OPEN, t.encode_open_payload(
            t.O_WRONLY | t.O_TRUNC, 0, "/RO.TXT"), expect=t.ERR_EACCES)
        # CLOSE and closed/invalid fd/whence error paths.
        self.call(t.CMD_CLOSE, t.encode_fd_payload(fd), expect=t.ERR_OK)
        self.call(t.CMD_CLOSE, t.encode_fd_payload(fd), expect=t.ERR_EBADFD)
        self.call(t.CMD_LSEEK, t.encode_lseek_payload(fd, 0),
                  expect=t.ERR_EBADFD)
        ro = t.decode_fd_payload(self.call(t.CMD_OPEN, t.encode_open_payload(
            t.O_RDONLY, 0, "/HELLO.TXT")).payload)
        self.call(t.CMD_WRITE, t.encode_write_payload(ro, b"x"),
                  expect=t.ERR_EBADF)
        self.call(t.CMD_LSEEK, t.encode_lseek_payload(
            ro, 6, t.SEEK_SET), expect=t.ERR_OK)
        self.assertEqual(t.decode_read_reply(self.call(
            t.CMD_READ, t.encode_read_payload(ro, 5)).payload), b"tnfs\n")
        # Invalid LSEEK payload/whence fails codec before state mutation.
        before = self.call(t.CMD_LSEEK, t.encode_lseek_payload(
            ro, 0, t.SEEK_CUR)).payload
        for raw in (b"", b"\x00" * 5, b"\x00" * 7,
                    struct.pack("<BBi", ro, 3, 0)):
            with self.assertRaises(t.TnfsCodecError):
                self.server.process(t.encode_request(
                    self.sid, 99, t.CMD_LSEEK, raw), peer=PEER)
        self.assertEqual(self.call(t.CMD_LSEEK, t.encode_lseek_payload(
            ro, 0, t.SEEK_CUR)).payload, before)
        self.call(t.CMD_CLOSE, t.encode_fd_payload(ro), expect=t.ERR_OK)
        self.call(t.CMD_UMOUNT, expect=t.ERR_OK)

    def test_opendir_readdir_closedir_lifecycle_and_errors(self):
        r = self.call(t.CMD_OPENDIR, t.encode_path_payload("/DIR"))
        handle = t.decode_opendir_reply(r.payload)
        names = []
        while True:
            r = call_raw(self.server, self.sid, self.seq + 1,
                         t.CMD_READDIR, t.encode_fd_payload(handle, "dir handle"))
            self.seq += 1
            if r.status == t.ERR_EOF:
                break
            self.assertEqual(r.status, t.ERR_OK)
            names.append(t.decode_readdir_reply(r.payload))
        self.assertEqual(set(names), {".", "..", "A.TXT", "B.TXT", "SUB"})
        self.call(t.CMD_CLOSEDIR, t.encode_fd_payload(handle, "dir handle"))
        self.call(t.CMD_CLOSEDIR, t.encode_fd_payload(handle, "dir handle"),
                  expect=t.ERR_EBADF)
        self.call(t.CMD_READDIR, t.encode_fd_payload(handle, "dir handle"),
                  expect=t.ERR_EBADF)
        self.call(t.CMD_OPENDIR, t.encode_path_payload("/NOPE"),
                  expect=t.ERR_ENOENT)
        self.call(t.CMD_OPENDIR, t.encode_path_payload("/HELLO.TXT"),
                  expect=t.ERR_ENOTDIR)
        # Malformed directory payloads raise codec errors and preserve state.
        for cmd, payload in ((t.CMD_OPENDIR, b"/DIR"),
                             (t.CMD_OPENDIR, b"/DIR\x00tail"),
                             (t.CMD_READDIR, b""),
                             (t.CMD_READDIR, b"\x00\x00"),
                             (t.CMD_CLOSEDIR, b""),
                             (t.CMD_CLOSEDIR, b"\x00\x00")):
            with self.assertRaises(t.TnfsCodecError):
                self.server.process(t.encode_request(
                    self.sid, 120, cmd, payload), peer=PEER)
        # Existing session remains healthy after malformed requests.
        r = self.call(t.CMD_OPENDIR, t.encode_path_payload("/"))
        h = t.decode_opendir_reply(r.payload)
        self.call(t.CMD_CLOSEDIR, t.encode_fd_payload(h, "dir handle"))
        self.assertEqual(self.server.sessions[(PEER, self.sid)].fds, {})
        self.assertEqual(self.server.sessions[(PEER, self.sid)].dirs, {})
        self.call(t.CMD_UMOUNT, expect=t.ERR_OK)


class LoopbackClientTests(unittest.TestCase):
    def test_client_full_operation_matrix_over_loopback(self):
        server = t.TnfsOracleServer(seeded_fs())
        port = server.start()
        try:
            with t.TnfsOracleClient("127.0.0.1", port, timeout=1.0) as c:
                m = c.mount()
                self.assertEqual((m["session"], m["version"]), (1, (1, 3)))
                st = c.stat("/HELLO.TXT")
                self.assertEqual((st.size, st.is_file), (11, True))
                fd = c.open("/NEW.DAT", t.O_RDWR | t.O_CREAT | t.O_TRUNC,
                            0o644)
                self.assertEqual(c.write(fd, b"0123456789"), 10)
                self.assertEqual(c.lseek(fd, 2, t.SEEK_SET), 2)
                self.assertEqual(c.read(fd, 3), b"234")
                self.assertEqual(c.lseek(fd, -4, t.SEEK_END), 6)
                self.assertEqual(c.read_all(fd), b"6789")
                self.assertEqual(c.lseek(fd, 0, t.SEEK_SET), 0)
                c.close_file(fd)
                with self.assertRaises(t.TnfsStatusError) as cm:
                    c.lseek(fd, 0, t.SEEK_SET)
                self.assertEqual((cm.exception.status, cm.exception.name),
                                 (t.ERR_EBADFD, "EBADFD"))
                h = c.opendir("/DIR")
                names = []
                while True:
                    name = c.readdir(h)
                    if name is None:
                        break
                    names.append(name)
                self.assertEqual(set(names), {".", "..", "A.TXT", "B.TXT",
                                               "SUB"})
                c.closedir(h)
                with self.assertRaises(t.TnfsStatusError) as cm:
                    c.readdir(h)
                self.assertEqual(cm.exception.status, t.ERR_EBADF)
                with self.assertRaises(t.TnfsStatusError) as cm:
                    c.lseek(fd + 9, 0, t.SEEK_SET)
                self.assertEqual(cm.exception.status, t.ERR_EBADFD)
                c.umount()
            self.assertEqual(server.sessions, {})
        finally:
            server.stop()


class ScriptedSock:
    def __init__(self, replies=()):
        self.replies = list(replies)
        self.sent = []
        self.timeouts = []

    def sendto(self, data, addr):
        self.sent.append(bytes(data))
        return len(data)

    def settimeout(self, timeout):
        self.timeouts.append(timeout)

    def recvfrom(self, size):
        if not self.replies:
            raise socket.timeout()
        item = self.replies.pop(0)
        if isinstance(item, BaseException):
            raise item
        return item, ("127.0.0.1", 1)

    def close(self):
        pass


class TransportNegativeTests(unittest.TestCase):
    def _client(self, sock, retries=0):
        c = t.TnfsOracleClient("127.0.0.1", 19999, timeout=0.05,
                               retries=retries, sock=sock)
        c.session = 1
        return c

    def test_stale_malformed_and_wrong_packets_are_ignored(self):
        sock = ScriptedSock([
            b"\x00",  # truncated response header
            t.encode_response(1, 0, t.CMD_READ, 0, b""),  # wrong command
            t.encode_response(2, 0, t.CMD_LSEEK, 0,
                              t.encode_lseek_reply(3)),  # wrong conn id
            t.encode_response(1, 1, t.CMD_LSEEK, 0,
                              t.encode_lseek_reply(3)),  # wrong seq
            t.encode_response(1, 0, t.CMD_LSEEK, 0,
                              t.encode_lseek_reply(7)),  # valid
        ])
        c = self._client(sock)
        self.assertEqual(c.lseek(2, 5, t.SEEK_CUR), 7)
        payload = t.encode_lseek_payload(2, 5, t.SEEK_CUR)
        expected = t.encode_request(1, 0, t.CMD_LSEEK, payload)
        self.assertEqual(sock.sent, [expected])
        self.assertTrue(sock.timeouts)
        self.assertTrue(all(0 < timeout <= 0.05 for timeout in sock.timeouts))

    def test_status_error_and_malformed_lseek_reply(self):
        sock = ScriptedSock([
            t.encode_response(1, 0, t.CMD_LSEEK, t.ERR_EBADFD),
        ])
        with self.assertRaises(t.TnfsStatusError) as cm:
            self._client(sock).lseek(2, 0)
        self.assertEqual((cm.exception.status, cm.exception.cmd,
                          cm.exception.name),
                         (t.ERR_EBADFD, t.CMD_LSEEK, "EBADFD"))
        self.assertIn("LSEEK", str(cm.exception))
        self.assertEqual(len(sock.sent), 1)
        sock2 = ScriptedSock([
            t.encode_response(1, 0, t.CMD_LSEEK, t.ERR_OK, b"\x01\x02\x03"),
        ])
        with self.assertRaises(t.TnfsCodecError):
            self._client(sock2).lseek(2, 0)
        self.assertEqual(len(sock2.sent), 1)

    def test_timeout_retry_identical_and_bounded(self):
        sock = ScriptedSock([
            socket.timeout(),
            t.encode_response(1, 0, t.CMD_LSEEK, 0,
                              t.encode_lseek_reply(11)),
        ])
        c = self._client(sock, retries=1)
        self.assertEqual(c.lseek(3, -1, t.SEEK_END), 11)
        expected = t.encode_request(
            1, 0, t.CMD_LSEEK, t.encode_lseek_payload(3, -1, t.SEEK_END))
        self.assertEqual(sock.sent, [expected, expected])
        sock2 = ScriptedSock([])
        c2 = self._client(sock2, retries=1)
        with self.assertRaises(t.TnfsTransportError):
            c2.lseek(3, -1, t.SEEK_END)
        self.assertEqual(len(sock2.sent), 2)
        self.assertEqual(sock2.sent[0], sock2.sent[1])
        self.assertEqual(len(sock2.timeouts), 2)

    def test_malformed_request_codec_never_mutates_session(self):
        server = t.TnfsOracleServer(seeded_fs())
        sid = mount_ok(server)
        pkt = t.encode_request(sid, 1, t.CMD_LSEEK,
                               struct.pack("<BBi", 0, 9, 0))
        with self.assertRaises(t.TnfsCodecError):
            server.process(pkt, peer=PEER)
        self.assertEqual(len(server.sessions), 1)
        self.assertEqual(server.sessions[(PEER, sid)].fds, {})
        self.assertEqual(server.sessions[(PEER, sid)].dirs, {})


class HygieneTests(unittest.TestCase):
    def _imports(self, path):
        tree = ast.parse(path.read_text(encoding="utf-8"))
        out = set()
        for node in ast.walk(tree):
            if isinstance(node, ast.Import):
                out.update(alias.name.split(".")[0] for alias in node.names)
            elif isinstance(node, ast.ImportFrom):
                if node.module:
                    out.add(node.module.split(".")[0])
        return out

    def test_sources_are_host_only_and_stdlib(self):
        self.assertLessEqual(self._imports(TOOL), {
            "__future__", "argparse", "json", "socket", "struct",
            "sys", "threading", "time", "dataclasses", "typing",
        })
        self.assertLessEqual(self._imports(CLIENT), {
            "__future__", "argparse", "contextlib", "hashlib", "importlib",
            "json", "pathlib", "sys", "typing", "zlib",
        })
        for forbidden in ("subprocess", "urllib", "http", "requests", "ssl",
                          "ctypes", "os"):
            self.assertNotIn(forbidden, self._imports(TOOL))
            self.assertNotIn(forbidden, self._imports(CLIENT))
        self.assertNotIn("/dev/tty", TOOL.read_text(encoding="utf-8"))
        self.assertNotIn("/dev/tty", CLIENT.read_text(encoding="utf-8"))

    def test_doc_and_wiring_present(self):
        doc = DOC.read_text(encoding="utf-8")
        for needle in ("A2-2334", "LSEEK", "lseek", "test-tnfs-protocol-ops",
                       "Proven", "Tested", "Trusted", "Out of Scope"):
            self.assertIn(needle, doc)
        self.assertIn("tools/test-tnfs-protocol-ops.py",
                      WIRING.read_text(encoding="utf-8"))


if __name__ == "__main__":
    unittest.main()
