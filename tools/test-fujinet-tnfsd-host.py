#!/usr/bin/env python3
"""Bounded HOST tests for FujiNet tnfsd client/protocol tooling (A2-2330).

Pure host stdlib tests over loopback 127.0.0.1 UDP and in-memory fakes:
  * legacy tools/a2tnfs.py wire framing, aggregate caps, validation and mock
    tnfsd commands (mount/umount/open/close/read/write/seek/tell/opendir/
    readdir/stat) plus deterministic --json status/errors;
  * modern tools/a2_tnfs_oracle.py and tools/a2_tnfs_client.py constructor,
    host/wildcard/write/read-reply bounds and loopback commands;
  * source-safety and host-only gate/doc wiring.

No guest, kernel, SDK, firmware, MAME, Docker, external network or serial
hardware is touched. Run: python3 -I -B tools/test-fujinet-tnfsd-host.py
"""
from __future__ import annotations

import ast
import contextlib
import io
import json
import os
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
TOOLS = ROOT / "tools"
sys.path.insert(0, str(TOOLS))
import a2tnfs as legacy  # noqa: E402
import a2_tnfs_client as modern  # noqa: E402
import a2_tnfs_oracle as oracle  # noqa: E402

LEGACY_TOOL = TOOLS / "a2tnfs.py"
MODERN_TOOL = TOOLS / "a2_tnfs_client.py"
ORACLE_TOOL = TOOLS / "a2_tnfs_oracle.py"


def run_tool(name, *args, stdin=b"", timeout=15):
    return subprocess.run(
        [sys.executable, "-I", "-B", str(TOOLS / name), *map(str, args)],
        input=stdin, capture_output=True, timeout=timeout)


def run_main(module, argv):
    out, err = io.StringIO(), io.StringIO()
    with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
        rc = module.main(list(argv))
    return rc, out.getvalue(), err.getvalue()


def parse_single_json(test, result, rc):
    test.assertEqual(result.returncode, rc,
                     (result.stdout, result.stderr))
    text = result.stdout.decode("utf-8")
    test.assertTrue(text.strip(), "empty stdout JSON")
    return json.loads(text)


def _cstr(buf, off):
    end = buf.find(b"\x00", off)
    if end < 0:
        raise ValueError("unterminated string")
    return buf[off:end].decode("utf-8"), end + 1


class LegacyFakeTnfsd(threading.Thread):
    """In-process loopback legacy-wire tnfsd stub for bounded host tests."""

    def __init__(self, *, full_readdir=False):
        super().__init__(daemon=True)
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sock.bind(("127.0.0.1", 0))
        self.port = self.sock.getsockname()[1]
        self.sock.settimeout(0.05)
        self.full_readdir = full_readdir
        self.files = {
            "/HELLO.TXT": bytearray(b"Hello, TNFS!\n"),
            "/EMPTY": bytearray(),
            "/BIN.DAT": bytearray(b"\x00\xff\n"),
        }
        self.dirs = {"/", "/SUB"}
        self.dir_entries = {
            "/": [("HELLO.TXT", legacy.TYPE_FILE, 13),
                  ("EMPTY", legacy.TYPE_FILE, 0),
                  ("SUB", legacy.TYPE_DIR, 0)],
            "/SUB": [("F0.TXT", legacy.TYPE_FILE, 1),
                     ("F1.TXT", legacy.TYPE_FILE, 2)],
        }
        self.sessions = set()
        self.fds = {}
        self.dirfds = {}
        self.requests = []
        self.mounts = []
        self.next_session = 0x4242
        self.next_fd = 1
        self.next_dir = 1
        self.stop_evt = threading.Event()

    def stop(self):
        self.stop_evt.set()
        self.join(timeout=2)
        try:
            self.sock.close()
        except OSError:
            pass

    @staticmethod
    def _ok(seq, cmd, body=b""):
        return bytes([seq, cmd | legacy.RES_FLAG, 0]) + body

    @staticmethod
    def _err(seq, cmd, err):
        return bytes([seq, cmd | legacy.RES_FLAG]) + struct.pack("b", err)

    def handle(self, data):
        if len(data) < 2:
            return None
        seq, cmd, p = data[0], data[1], data[2:]
        try:
            if cmd == legacy.CMD_MOUNT:
                server, off = _cstr(p, 0)
                mountpoint, off = _cstr(p, off)
                if off != len(p):
                    return self._err(seq, cmd, legacy.ERR_INVAL)
                sid = self.next_session
                self.next_session = (self.next_session + 1) & 0xFFFF or 1
                self.sessions.add(sid)
                self.mounts.append((server, mountpoint))
                return self._ok(seq, cmd, struct.pack("<H", sid))
            if cmd == legacy.CMD_UMOUNT:
                if len(p) != 2:
                    return self._err(seq, cmd, legacy.ERR_INVAL)
                sid = struct.unpack("<H", p)[0]
                if sid not in self.sessions:
                    return self._err(seq, cmd, legacy.ERR_INVAL)
                self.sessions.remove(sid)
                for fd in [k for k, v in self.fds.items() if v["session"] == sid]:
                    del self.fds[fd]
                for did in [k for k, v in self.dirfds.items()
                            if v["session"] == sid]:
                    del self.dirfds[did]
                return self._ok(seq, cmd)
            if cmd == legacy.CMD_OPEN:
                if len(p) < 3:
                    return self._err(seq, cmd, legacy.ERR_INVAL)
                sid, mode = struct.unpack("<HB", p[:3])
                path, off = _cstr(p, 3)
                if off != len(p) or sid not in self.sessions:
                    return self._err(seq, cmd, legacy.ERR_INVAL)
                if path in self.dirs:
                    return self._err(seq, cmd, legacy.ERR_INVAL)
                if path not in self.files:
                    if not (mode & legacy.MODE_CREATE):
                        return self._err(seq, cmd, legacy.ERR_NOENT)
                    self.files[path] = bytearray()
                if mode & legacy.MODE_WRITE and not (mode & legacy.MODE_APPEND):
                    self.files[path] = bytearray()
                pos = len(self.files[path]) if (mode & legacy.MODE_APPEND) else 0
                fd = self.next_fd
                self.next_fd = (self.next_fd + 1) & 0xFFFF or 1
                self.fds[fd] = {"session": sid, "path": path, "pos": pos,
                                "mode": mode}
                return self._ok(seq, cmd, struct.pack("<H", fd))
            if cmd == legacy.CMD_CLOSE:
                if len(p) != 4:
                    return self._err(seq, cmd, legacy.ERR_INVAL)
                sid, fd = struct.unpack("<HH", p)
                ent = self.fds.get(fd)
                if ent is None or ent["session"] != sid:
                    return self._err(seq, cmd, legacy.ERR_BADF)
                del self.fds[fd]
                return self._ok(seq, cmd)
            if cmd == legacy.CMD_READ:
                if len(p) != 6:
                    return self._err(seq, cmd, legacy.ERR_INVAL)
                sid, fd, count = struct.unpack("<HHH", p)
                ent = self.fds.get(fd)
                if ent is None or ent["session"] != sid:
                    return self._err(seq, cmd, legacy.ERR_BADF)
                buf = self.files[ent["path"]]
                start = ent["pos"]
                chunk = bytes(buf[start:start + count])
                ent["pos"] = start + len(chunk)
                return self._ok(seq, cmd, chunk)
            if cmd == legacy.CMD_WRITE:
                if len(p) < 6:
                    return self._err(seq, cmd, legacy.ERR_INVAL)
                sid, fd, count = struct.unpack("<HHH", p[:6])
                chunk = p[6:]
                ent = self.fds.get(fd)
                if (ent is None or ent["session"] != sid or
                        len(chunk) != count or
                        not (ent["mode"] & legacy.MODE_WRITE)):
                    return self._err(seq, cmd, legacy.ERR_BADF)
                buf = self.files[ent["path"]]
                if ent["pos"] > len(buf):
                    buf.extend(b"\x00" * (ent["pos"] - len(buf)))
                buf[ent["pos"]:ent["pos"] + count] = chunk
                ent["pos"] += count
                return self._ok(seq, cmd, struct.pack("<H", count))
            if cmd == legacy.CMD_LSEEK:
                if len(p) != 9:
                    return self._err(seq, cmd, legacy.ERR_INVAL)
                sid, fd, off, whence = struct.unpack("<HHiB", p)
                ent = self.fds.get(fd)
                if ent is None or ent["session"] != sid:
                    return self._err(seq, cmd, legacy.ERR_BADF)
                base = {legacy.SEEK_SET: 0,
                        legacy.SEEK_CUR: ent["pos"],
                        legacy.SEEK_END: len(self.files[ent["path"]])}.get(whence)
                if base is None or base + off < 0:
                    return self._err(seq, cmd, legacy.ERR_INVAL)
                ent["pos"] = base + off
                return self._ok(seq, cmd, struct.pack("<I", ent["pos"]))
            if cmd == legacy.CMD_TELL:
                if len(p) != 4:
                    return self._err(seq, cmd, legacy.ERR_INVAL)
                sid, fd = struct.unpack("<HH", p)
                ent = self.fds.get(fd)
                if ent is None or ent["session"] != sid:
                    return self._err(seq, cmd, legacy.ERR_BADF)
                return self._ok(seq, cmd, struct.pack("<I", ent["pos"]))
            if cmd == legacy.CMD_OPENDIR:
                if len(p) < 2:
                    return self._err(seq, cmd, legacy.ERR_INVAL)
                sid = struct.unpack("<H", p[:2])[0]
                path, off = _cstr(p, 2)
                if off != len(p) or sid not in self.sessions or path not in self.dirs:
                    return self._err(seq, cmd, legacy.ERR_NOENT)
                did = self.next_dir
                self.next_dir = (self.next_dir + 1) & 0xFFFF or 1
                self.dirfds[did] = {"session": sid, "path": path, "cursor": 0}
                return self._ok(seq, cmd, struct.pack("<H", did))
            if cmd == legacy.CMD_READDIR:
                if len(p) != 5:
                    return self._err(seq, cmd, legacy.ERR_INVAL)
                sid, did, count = struct.unpack("<HHB", p)
                ent = self.dirfds.get(did)
                if ent is None or ent["session"] != sid:
                    return self._err(seq, cmd, legacy.ERR_BADF)
                if self.full_readdir:
                    rows = [(legacy.TYPE_FILE, 0, "E%d" % (i % 10))
                            for i in range(count)]
                else:
                    all_rows = self.dir_entries.get(ent["path"], [])
                    start = ent["cursor"]
                    rows = [(typ, size, name) for name, typ, size in
                            all_rows[start:start + count]]
                    ent["cursor"] = start + len(rows)
                body = b"".join(bytes([typ]) + struct.pack("<I", size) +
                                name.encode("utf-8") + b"\x00"
                                for typ, size, name in rows)
                return self._ok(seq, cmd, body)
            if cmd == legacy.CMD_CLOSEDIR:
                if len(p) != 4:
                    return self._err(seq, cmd, legacy.ERR_INVAL)
                sid, did = struct.unpack("<HH", p)
                ent = self.dirfds.get(did)
                if ent is None or ent["session"] != sid:
                    return self._err(seq, cmd, legacy.ERR_BADF)
                del self.dirfds[did]
                return self._ok(seq, cmd)
            if cmd == legacy.CMD_STAT:
                if len(p) < 2:
                    return self._err(seq, cmd, legacy.ERR_INVAL)
                sid = struct.unpack("<H", p[:2])[0]
                path, off = _cstr(p, 2)
                if off != len(p) or sid not in self.sessions:
                    return self._err(seq, cmd, legacy.ERR_INVAL)
                if path in self.files:
                    return self._ok(seq, cmd, struct.pack(
                        "<HI", 0, len(self.files[path])))
                if path in self.dirs:
                    return self._ok(seq, cmd, struct.pack("<HI", 0x10, 0))
                return self._err(seq, cmd, legacy.ERR_NOENT)
            return self._err(seq, cmd, legacy.ERR_GENERIC)
        except (ValueError, UnicodeDecodeError, struct.error):
            return None

    def run(self):
        while not self.stop_evt.is_set():
            try:
                data, addr = self.sock.recvfrom(legacy.MAX_PACKET + 64)
            except socket.timeout:
                continue
            except OSError:
                break
            self.requests.append(bytes(data))
            resp = self.handle(data)
            if resp is not None:
                try:
                    self.sock.sendto(resp, addr)
                except OSError:
                    break


class ModernScriptedServer(threading.Thread):
    def __init__(self, handler):
        super().__init__(daemon=True)
        self.handler = handler
        self.seen = []
        self.errors = []
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sock.bind(("127.0.0.1", 0))
        self.sock.settimeout(0.05)
        self.port = self.sock.getsockname()[1]
        self.stop_evt = threading.Event()

    def stop(self):
        self.stop_evt.set()
        self.join(timeout=2)
        try:
            self.sock.close()
        except OSError:
            pass

    def run(self):
        while not self.stop_evt.is_set():
            try:
                data, addr = self.sock.recvfrom(oracle.MAX_MESSAGE_BYTES + 64)
            except socket.timeout:
                continue
            except OSError:
                break
            self.seen.append(bytes(data))
            try:
                replies = self.handler(bytes(data))
            except Exception as exc:  # noqa: BLE001 - asserted by test
                self.errors.append(exc)
                continue
            if replies is None:
                continue
            if isinstance(replies, (bytes, bytearray)):
                replies = [replies]
            for reply in replies:
                try:
                    self.sock.sendto(bytes(reply), addr)
                except OSError:
                    break


class UdpProbe:
    def __init__(self):
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sock.bind(("127.0.0.1", 0))
        self.sock.settimeout(0.15)
        self.port = self.sock.getsockname()[1]

    def assert_silent(self, test):
        try:
            data, _ = self.sock.recvfrom(4096)
        except socket.timeout:
            return
        test.fail("unexpected datagram sent before validation: %r" % data)

    def close(self):
        self.sock.close()


class LegacyCodecAndBoundsTests(unittest.TestCase):
    def test_request_response_framing_and_type_bounds(self):
        for seq, cmd in [(True, 0), (0, True), (-1, 0), (256, 0),
                         (0, -1), (0, 0x80)]:
            with self.subTest(seq=seq, cmd=cmd):
                with self.assertRaises(legacy.CodecError):
                    legacy.encode_request(seq, cmd)
        for payload in ("text", 5, None, object()):
            with self.assertRaises(legacy.CodecError):
                legacy.encode_request(0, legacy.CMD_READ, payload)
        max_payload = b"x" * (legacy.MAX_PACKET - 2)
        self.assertEqual(len(legacy.encode_request(
            0, legacy.CMD_WRITE, max_payload)), legacy.MAX_PACKET)
        with self.assertRaises(legacy.CodecError):
            legacy.encode_request(0, legacy.CMD_WRITE, max_payload + b"x")
        self.assertEqual(legacy.encode_request(
            1, legacy.CMD_READ, bytearray(b"ab")),
            b"\x01\x03ab")

        good = bytes([0, legacy.CMD_READ | legacy.RES_FLAG, 0]) + b"ok"
        self.assertEqual(legacy.decode_response(good, 0, legacy.CMD_READ),
                         (0, b"ok"))
        max_resp = (bytes([0, legacy.CMD_READ | legacy.RES_FLAG, 0]) +
                    b"\x00" * (legacy.MAX_PACKET - 3))
        self.assertEqual(len(legacy.decode_response(
            max_resp, 0, legacy.CMD_READ)[1]), legacy.MAX_PACKET - 3)
        negatives = [
            (b"", 0, legacy.CMD_READ),
            (b"\x00\x00", 0, legacy.CMD_READ),
            (b"\x00" * (legacy.MAX_PACKET + 1), 0, legacy.CMD_READ),
            (bytes([1, legacy.CMD_READ | legacy.RES_FLAG, 0]),
             0, legacy.CMD_READ),
            (bytes([0, legacy.CMD_STAT | legacy.RES_FLAG, 0]),
             0, legacy.CMD_READ),
        ]
        for data, seq, cmd in negatives:
            with self.subTest(data=data[:8]):
                with self.assertRaises(legacy.CodecError):
                    legacy.decode_response(data, seq, cmd)

    def test_config_and_aggregate_limits_fail_locally(self):
        invalid = [
            ("", legacy.DEFAULT_PORT, 1.0, 3),
            ("bad host", legacy.DEFAULT_PORT, 1.0, 3),
            ("x" * 254, legacy.DEFAULT_PORT, 1.0, 3),
            ("127.0.0.1", 0, 1.0, 3),
            ("127.0.0.1", True, 1.0, 3),
            ("127.0.0.1", legacy.DEFAULT_PORT, True, 3),
            ("127.0.0.1", legacy.DEFAULT_PORT, 0, 3),
            ("127.0.0.1", legacy.DEFAULT_PORT, -1.0, 3),
            ("127.0.0.1", legacy.DEFAULT_PORT, float("nan"), 3),
            ("127.0.0.1", legacy.DEFAULT_PORT, float("inf"), 3),
            ("127.0.0.1", legacy.DEFAULT_PORT, 60.1, 3),
            ("127.0.0.1", legacy.DEFAULT_PORT, 1.0, -1),
            ("127.0.0.1", legacy.DEFAULT_PORT, 1.0, 21),
            ("127.0.0.1", legacy.DEFAULT_PORT, 1.0, True),
        ]
        original = legacy.socket.socket
        try:
            def forbidden(*a, **kw):
                raise AssertionError("socket created before config validation")
            legacy.socket.socket = forbidden
            for host, port, timeout, retries in invalid:
                with self.subTest(host=host[:12], port=port,
                                  timeout=timeout, retries=retries):
                    with self.assertRaises(legacy.TnfsConfigError):
                        legacy.TnfsClient(host, port, timeout, retries=retries)
        finally:
            legacy.socket.socket = original

        class DummyClient:
            session = 1

            def _call(self, *a, **kw):
                raise AssertionError("local validation did not happen first")

        c = DummyClient()
        f = legacy.TnfsFile(c, 1, "/X")
        d = legacy.TnfsDir(c, 1, "/")
        for bad in (0, True, legacy.MAX_FILE_BYTES + 1):
            with self.subTest(max_bytes=bad):
                with self.assertRaises(legacy.CodecError):
                    f.read_all(max_bytes=bad)
        for bad in (0, True, legacy.MAX_DIR_ENTRIES + 1):
            with self.subTest(max_entries=bad):
                with self.assertRaises(legacy.CodecError):
                    d.readdir_all(max_entries=bad)
        for bad in (0, True, legacy.MAX_READ + 1):
            with self.assertRaises(legacy.CodecError):
                f.read_all(chunk=bad)
        for bad in (0, True, 256):
            with self.assertRaises(legacy.CodecError):
                d.readdir_all(count=bad)
        for bad in ("text", 5, None, [1, 2]):
            with self.subTest(data=bad):
                with self.assertRaises(legacy.CodecError):
                    f.write(bad)
        with self.assertRaises(legacy.CodecError):
            f.seek(0, True)
        with self.assertRaises(legacy.CodecError):
            f.seek(True, legacy.SEEK_SET)
        c2 = legacy.TnfsClient("127.0.0.1", 9, timeout=1.0, retries=0)
        try:
            with self.assertRaises(legacy.CodecError):
                c2.listdir("/", max_entries=0)
            with self.assertRaises(legacy.CodecError):
                c2.listdir("/", count=0)
        finally:
            c2.close()


class LegacyLoopbackTests(unittest.TestCase):
    def _server(self, **kw):
        srv = LegacyFakeTnfsd(**kw)
        srv.start()
        self.addCleanup(srv.stop)
        return srv

    def test_mock_tnfsd_session_commands_and_caps(self):
        srv = self._server()
        c = legacy.TnfsClient("127.0.0.1", srv.port, timeout=0.5, retries=0)
        try:
            self.assertEqual(c.mount("tnfsd://lab", "/"), 0x4242)
            self.assertEqual(srv.mounts, [("tnfsd://lab", "/")])
            with c.open("/HELLO.TXT") as f:
                self.assertEqual(f.read_all(), b"Hello, TNFS!\n")
                self.assertEqual(f.tell(), 13)
                self.assertEqual(f.seek(0), 0)
                self.assertEqual(f.read(5), b"Hello")
                self.assertEqual(f.seek(-2, legacy.SEEK_END), 11)
                self.assertEqual(f.read_all(chunk=2), b"!\n")
                self.assertEqual(f.seek(0), 0)
                with self.assertRaises(legacy.CodecError):
                    f.read_all(max_bytes=4)
                for bad in ("text", 5, None):
                    with self.assertRaises(legacy.CodecError):
                        f.write(bad)
                with self.assertRaises(legacy.CodecError):
                    f.seek(0, True)
            with c.open("/NEW.TXT",
                        legacy.MODE_WRITE | legacy.MODE_CREATE) as f:
                self.assertEqual(f.write(b"abc"), 3)
                self.assertEqual(f.seek(0), 0)
                self.assertEqual(f.write(bytearray(b"X")), 1)
                self.assertEqual(f.write(memoryview(b"Y")), 1)
            with c.open("/NEW.TXT") as f:
                self.assertEqual(f.read_all(), b"XYc")
            self.assertEqual(c.stat("/HELLO.TXT"),
                             {"mode": 0, "size": 13, "is_dir": False})
            self.assertEqual(c.stat("/SUB"),
                             {"mode": 0x10, "size": 0, "is_dir": True})
            with c.opendir("/SUB") as d:
                self.assertEqual(d.readdir_all(count=1),
                                 [("F0.TXT", legacy.TYPE_FILE, 1),
                                  ("F1.TXT", legacy.TYPE_FILE, 2)])
            self.assertEqual(sorted(c.listdir("/")),
                             [("EMPTY", legacy.TYPE_FILE, 0),
                              ("HELLO.TXT", legacy.TYPE_FILE, 13),
                              ("SUB", legacy.TYPE_DIR, 0)])
            c.umount()
        finally:
            c.close()
        self.assertEqual((srv.sessions, srv.fds, srv.dirfds), (set(), {}, {}))

        big = self._server(full_readdir=True)
        c2 = legacy.TnfsClient("127.0.0.1", big.port, timeout=0.5, retries=0)
        try:
            c2.mount("", "/")
            with c2.opendir("/") as d:
                with self.assertRaises(legacy.CodecError) as ctx:
                    d.readdir_all(count=4, max_entries=4)
                self.assertIn("max_entries", str(ctx.exception))
            c2.umount()
        finally:
            c2.close()
        self.assertEqual((big.sessions, big.fds, big.dirfds), (set(), {}, {}))

    def test_cli_json_loopback_and_bounded_fail_closed(self):
        srv = self._server()
        endpoint = ["--host", "127.0.0.1", "--port", str(srv.port),
                    "--timeout", "0.5", "--retries", "0"]
        ls1 = run_tool("a2tnfs.py", "--json", *endpoint, "ls", "/")
        doc = parse_single_json(self, ls1, 0)
        ls2 = run_tool("a2tnfs.py", *endpoint, "ls", "/", "--json")
        self.assertEqual(ls1.stdout, ls2.stdout)
        self.assertEqual(doc["schema"], legacy.RESULT_SCHEMA)
        self.assertEqual((doc["ok"], doc["status"], doc["op"]),
                         (True, "ok", "ls"))
        self.assertEqual(doc["count"], 3)
        self.assertEqual(doc["entries"][0]["name"], "EMPTY")
        cat = parse_single_json(
            self, run_tool("a2tnfs.py", "--json", *endpoint,
                           "cat", "/HELLO.TXT"), 0)
        self.assertEqual(cat["data_hex"], b"Hello, TNFS!\n".hex())
        stat = parse_single_json(
            self, run_tool("a2tnfs.py", "--json", *endpoint,
                           "stat", "/HELLO.TXT"), 0)
        self.assertEqual((stat["size"], stat["is_dir"]), (13, False))
        with tempfile.TemporaryDirectory(prefix="a2-2330-put-") as tmp:
            src = os.path.join(tmp, "small.bin")
            with open(src, "wb") as handle:
                handle.write(b"payload\x00tail")
            put = parse_single_json(
                self, run_tool("a2tnfs.py", "--json", *endpoint,
                               "put", src, "/PUT.BIN"), 0)
            self.assertEqual((put["bytes"], put["local"]),
                             (12, src))
            self.assertEqual(bytes(srv.files["/PUT.BIN"]), b"payload\x00tail")
            err = parse_single_json(
                self, run_tool("a2tnfs.py", "--json", *endpoint,
                               "cat", "/NOPE"), 1)
            self.assertEqual((err["ok"], err["status"], err["op"]),
                             (False, "tnfs_error", "cat"))
            self.assertEqual(err["error_code"], legacy.ERR_NOENT)
            bad = parse_single_json(
                self, run_tool("a2tnfs.py", "--json", *endpoint,
                               "ls", "relative"), 2)
            self.assertEqual((bad["ok"], bad["status"]),
                             (False, "invalid"))
            before = len(srv.requests)
            oversized = os.path.join(tmp, "oversized.bin")
            with open(oversized, "wb") as handle:
                handle.write(b"x" * (legacy.MAX_FILE_BYTES + 1))
            over = parse_single_json(
                self, run_tool("a2tnfs.py", "--json", *endpoint,
                               "put", oversized, "/OVER.BIN"), 2)
            self.assertEqual((over["ok"], over["status"]),
                             (False, "invalid"))
            self.assertIn("local input exceeds", over["error"])
            self.assertEqual(len(srv.requests), before)
            stdin_over = parse_single_json(
                self, run_tool("a2tnfs.py", "--json", *endpoint,
                               "put", "-", "/STDIN.BIN",
                               stdin=b"y" * (legacy.MAX_FILE_BYTES + 1)), 2)
            self.assertIn("local input exceeds", stdin_over["error"])
            self.assertEqual(len(srv.requests), before)
        self.assertEqual((srv.sessions, srv.fds, srv.dirfds), (set(), {}, {}))

        full = self._server(full_readdir=True)
        result = run_tool("a2tnfs.py", "--json", "--host", "127.0.0.1",
                          "--port", str(full.port), "--timeout", "0.5",
                          "--retries", "0", "ls", "/")
        doc = parse_single_json(self, result, 3)
        self.assertEqual((doc["ok"], doc["status"]),
                         (False, "codec_error"))
        self.assertIn("max_entries", doc["error"])
        self.assertEqual((full.sessions, full.fds, full.dirfds),
                         (set(), {}, {}))


class ModernBoundsAndLoopbackTests(unittest.TestCase):
    def test_oracle_client_constructor_and_directory_caps(self):
        bad_hosts = ["", "bad host", "bad\thost", "bad\x00host", "x" * 254,
                     None, 5]
        for host in bad_hosts:
            with self.subTest(host=host):
                with self.assertRaises(oracle.TnfsCodecError):
                    oracle.TnfsOracleClient(host=host)
        for port in (0, 65536, True, -1, "16384"):
            with self.assertRaises(oracle.TnfsCodecError):
                oracle.TnfsOracleClient(port=port)
        for timeout in (True, 0, -0.1, float("nan"), float("inf"), 60.1,
                        "nope", None):
            with self.subTest(timeout=timeout):
                with self.assertRaises(oracle.TnfsCodecError):
                    oracle.TnfsOracleClient(timeout=timeout)
        for retries in (-1, 21, True):
            with self.assertRaises(oracle.TnfsCodecError):
                oracle.TnfsOracleClient(retries=retries)
        c = oracle.TnfsOracleClient("127.0.0.1", 1, timeout=60.0, retries=20)
        self.assertEqual((c.host, c.port, c.timeout, c.retries),
                         ("127.0.0.1", 1, 60.0, 20))

        fs = oracle.TnfsInMemoryFs()
        fs.add_file("/F.TXT", b"12345678")
        server = oracle.TnfsOracleServer(fs)
        port = server.start()
        self.addCleanup(server.stop)
        client = oracle.TnfsOracleClient(
            "127.0.0.1", port, timeout=0.5, retries=0)
        try:
            client.mount()
            fd = client.open("/F.TXT")
            with self.assertRaises(oracle.TnfsCodecError) as ctx:
                client.read_all(fd, max_bytes=3)
            self.assertIn("max_bytes", str(ctx.exception))
            for bad_chunk in (0, True, oracle.MAX_IO_BYTES + 1):
                with self.assertRaises(oracle.TnfsCodecError):
                    client.read_all(fd, chunk=bad_chunk)
            for bad_max in (0, True, oracle.MAX_READ_BYTES + 1):
                with self.assertRaises(oracle.TnfsCodecError):
                    client.read_all(fd, max_bytes=bad_max)
            client.close_file(fd)
            fd = client.open("/F.TXT")
            self.assertEqual(client.read_all(fd, max_bytes=8), b"12345678")
            client.close_file(fd)
            client.umount()
        finally:
            client.close()
        self.assertEqual(server.sessions, {})

        class InfiniteDirClient:
            def __init__(self):
                self.closed = []

            def opendir(self, path):
                return 7

            def readdir(self, handle):
                return "E"

            def closedir(self, handle):
                self.closed.append(handle)

            def opendirx(self, path, *a, **kw):
                return 7, 0

            def readdirx(self, handle, batch):
                return type("Reply", (), {"entries": [], "dir_status": 0})()

            def listdir(self, path, **opts):
                return oracle.TnfsOracleClient.listdir(self, path, **opts)

            def listdirx(self, path, *a, **kw):
                return oracle.TnfsOracleClient.listdirx(self, path, *a, **kw)

        fake = InfiniteDirClient()
        with self.assertRaises(oracle.TnfsCodecError) as ctx:
            oracle.TnfsOracleClient.listdir(fake, "/")
        self.assertIn("MAX_DIR_ENTRIES", str(ctx.exception))
        self.assertEqual(fake.closed, [7])
        fake2 = InfiniteDirClient()
        with self.assertRaises(oracle.TnfsCodecError) as ctx:
            oracle.TnfsOracleClient.listdirx(fake2, "/")
        self.assertIn("MAX_DIR_PAGES", str(ctx.exception))
        self.assertEqual(fake2.closed, [7])

    def test_modern_loopback_commands_and_json(self):
        fs = oracle.TnfsInMemoryFs()
        fs.add_file("/HELLO.TXT", b"hello tnfs\n")
        fs.add_dir("/DIR")
        server = oracle.TnfsOracleServer(fs)
        port = server.start()
        self.addCleanup(server.stop)
        base = ["--host", "127.0.0.1", "--port", str(port),
                "--timeout", "0.5", "--retries", "0"]
        mount = parse_single_json(
            self, run_tool("a2_tnfs_client.py", *base, "mount"), 0)
        self.assertEqual(mount["schema"], modern.SCHEMA_MOUNT)
        self.assertEqual((mount["version"], mount["umounted"]),
                         ([1, 3], True))
        stat = parse_single_json(
            self, run_tool("a2_tnfs_client.py", *base,
                           "stat", "/HELLO.TXT"), 0)
        self.assertEqual(stat["stat"]["size"], 11)
        write = parse_single_json(
            self, run_tool("a2_tnfs_client.py", *base,
                           "write", "/NEW.TXT", "--data", "hi"), 0)
        self.assertEqual((write["bytes"], write["written"]), (2, 2))
        read1 = run_tool("a2_tnfs_client.py", *base, "read", "/NEW.TXT")
        read2 = run_tool("a2_tnfs_client.py", "--json", *base,
                         "read", "/NEW.TXT")
        self.assertEqual((read1.returncode, read2.returncode), (0, 0))
        self.assertEqual(read1.stdout, read2.stdout)
        body = json.loads(read1.stdout)
        self.assertEqual((body["bytes"], body["data_hex"]), (2, "6869"))
        self.assertEqual(server.sessions, {})

    def test_modern_local_validation_and_write_caps_send_nothing(self):
        probe = UdpProbe()
        self.addCleanup(probe.close)
        bad_hosts = ["", "bad host", "bad\thost", "x" * 254]
        for host in bad_hosts:
            result = run_tool(
                "a2_tnfs_client.py", "--host", host, "--port", probe.port,
                "--timeout", "0.05", "--retries", "0", "mount")
            self.assertEqual(result.returncode, 2,
                             (host, result.stdout, result.stderr))
            self.assertEqual(result.stdout, b"")
            self.assertIn(b"--host", result.stderr)
        wild = run_tool(
            "a2_tnfs_client.py", "--host", "127.0.0.1",
            "--port", probe.port, "--timeout", "0.05", "--retries", "0",
            "dir", "/", "--opendirx", "--wildcard", "x" * 256)
        self.assertEqual((wild.returncode, wild.stdout), (2, b""),
                         wild.stderr)
        self.assertIn(b"wildcard", wild.stderr)
        rc, out, err = run_main(modern, [
            "--host", "127.0.0.1", "--port", str(probe.port),
            "--timeout", "0.05", "--retries", "0", "dir", "/",
            "--opendirx", "--wildcard", "bad\x00pattern"])
        self.assertEqual((rc, out), (2, ""))
        self.assertIn("wildcard", err)

        old_cap = modern.MAX_WRITE_BYTES
        modern.MAX_WRITE_BYTES = 8
        try:
            with tempfile.TemporaryDirectory(prefix="a2-2330-write-") as tmp:
                path = os.path.join(tmp, "nine.bin")
                with open(path, "wb") as handle:
                    handle.write(b"123456789")
                cases = [
                    ["--data", "123456789"],
                    ["--data-hex", "000102030405060708"],
                    ["--input", path],
                ]
                for payload_args in cases:
                    with self.subTest(payload_args=payload_args[:1]):
                        rc, out, err = run_main(modern, [
                            "--host", "127.0.0.1", "--port", str(probe.port),
                            "--timeout", "0.05", "--retries", "0",
                            "write", "/X", *payload_args])
                        self.assertEqual((rc, out), (2, ""))
                        self.assertIn("exceeds 8 bytes", err)
        finally:
            modern.MAX_WRITE_BYTES = old_cap
        probe.assert_silent(self)

    def test_modern_oversized_read_reply_fails_closed_and_cleans_up(self):
        state = {"mounts": 0, "opens": 0, "reads": 0, "closes": 0,
                 "unmounts": 0}

        def handler(data):
            req = oracle.decode_request(data)
            if req.cmd == oracle.CMD_MOUNT:
                state["mounts"] += 1
                return oracle.encode_response(
                    7, req.seq, req.cmd, oracle.ERR_OK,
                    oracle.encode_mount_reply((1, 3), 1000))
            if req.cmd == oracle.CMD_OPEN:
                state["opens"] += 1
                return oracle.encode_response(
                    req.conn_id, req.seq, req.cmd, oracle.ERR_OK,
                    oracle.encode_fd_payload(1))
            if req.cmd == oracle.CMD_READ:
                state["reads"] += 1
                # Requested chunk is 4; reply violates the client bound.
                return oracle.encode_response(
                    req.conn_id, req.seq, req.cmd, oracle.ERR_OK,
                    oracle.encode_read_reply(b"12345"))
            if req.cmd == oracle.CMD_CLOSE:
                state["closes"] += 1
                return oracle.encode_response(
                    req.conn_id, req.seq, req.cmd, oracle.ERR_OK)
            if req.cmd == oracle.CMD_UMOUNT:
                state["unmounts"] += 1
                return oracle.encode_response(
                    req.conn_id, req.seq, req.cmd, oracle.ERR_OK)
            raise AssertionError("unexpected cmd %r" % req.cmd)

        srv = ModernScriptedServer(handler)
        srv.start()
        self.addCleanup(srv.stop)
        result = run_tool(
            "a2_tnfs_client.py", "--host", "127.0.0.1",
            "--port", str(srv.port), "--timeout", "0.5", "--retries", "0",
            "read", "/X", "--chunk", "4")
        self.assertEqual((result.returncode, result.stdout), (2, b""),
                         result.stderr)
        self.assertIn(b"READ reply 5 exceeds requested 4", result.stderr)
        self.assertEqual(state, {"mounts": 1, "opens": 1, "reads": 1,
                                 "closes": 1, "unmounts": 1})
        self.assertEqual(srv.errors, [])


class WiringAndSafetyTests(unittest.TestCase):
    @staticmethod
    def _imports(path):
        tree = ast.parse(path.read_text(encoding="utf-8"))
        imports = set()
        for node in ast.walk(tree):
            if isinstance(node, ast.Import):
                imports.update(alias.name.split(".")[0]
                               for alias in node.names)
            elif isinstance(node, ast.ImportFrom) and node.module:
                imports.add(node.module.split(".")[0])
        return tree, imports

    def test_sources_are_bounded_stdlib_only_host_tools(self):
        tree, imports = self._imports(LEGACY_TOOL)
        self.assertEqual(imports, {"argparse", "json", "math", "socket",
                                   "struct", "sys", "time"})
        src = LEGACY_TOOL.read_text(encoding="utf-8")
        for needle in ("MAX_FILE_BYTES", "MAX_DIR_ENTRIES", "validate_host",
                       "cannot read stdin", "local input exceeds"):
            self.assertIn(needle, src)
        self.assertNotIn("/dev/tty", src)
        for node in ast.walk(tree):
            if isinstance(node, ast.Call) and isinstance(node.func, ast.Name):
                self.assertNotIn(node.func.id, {"eval", "exec"})
            if isinstance(node, ast.keyword) and node.arg == "shell":
                self.assertNotIn(True, [getattr(node.value, "value", None)])

        tree, imports = self._imports(MODERN_TOOL)
        self.assertEqual(imports, {
            "__future__", "argparse", "contextlib", "hashlib", "importlib",
            "json", "pathlib", "sys", "typing", "zlib",
        })
        src = MODERN_TOOL.read_text(encoding="utf-8")
        for needle in ("MAX_WRITE_BYTES", "validate_host", "READ reply",
                       "encode_cstr(args.wildcard", "exceeds %d bytes"):
            self.assertIn(needle, src)
        for forbidden in ("eval(", "exec(", "/dev/tty"):
            self.assertNotIn(forbidden, src)
        self.assertNotIn("import socket", src)
        self.assertNotIn("import subprocess", src)

        tree, imports = self._imports(ORACLE_TOOL)
        self.assertEqual(imports, {
            "__future__", "argparse", "json", "socket", "struct", "sys",
            "threading", "time", "dataclasses", "typing",
        })
        src = ORACLE_TOOL.read_text(encoding="utf-8")
        for needle in ("validate_host", "MAX_HOST_CHARS", "MAX_READ_BYTES",
                       "MAX_DIR_ENTRIES", "MAX_DIR_PAGES", "MAX_TIMEOUT"):
            self.assertIn(needle, src)
        self.assertNotIn("/dev/tty", src)
        for node in ast.walk(tree):
            if isinstance(node, ast.Call) and isinstance(node.func, ast.Name):
                self.assertNotIn(node.func.id, {"eval", "exec"})

    def test_host_only_gate_and_docs_wiring(self):
        gate_path = ROOT / "scripts" / "test-trunk-ci.sh"
        if gate_path.is_file():
            gate = gate_path.read_text(encoding="utf-8")
            head, marker, tail = gate.partition("if [[ $mode == --host-only ]]; then")
            self.assertTrue(marker, "host-only marker missing")
            host_block = tail.split(
                'echo "trunk CI: host gate self-checks complete', 1)[0]
            for wired in (
                "run python3 -I -B tools/test-fujinet-tnfsd-host.py",
                "run python3 -I -B scripts/test-a2tnfs.py",
                "run python3 -I -B tools/test-a2_tnfs_client.py",
                "run python3 -I -B tools/test-a2_tnfs_oracle.py",
            ):
                self.assertIn(wired, host_block)
            self.assertEqual(gate.count("tools/test-fujinet-tnfsd-host.py"), 1)
        legacy_doc = (ROOT / "docs" / "a2tnfs.md").read_text(encoding="utf-8")
        for needle in ("A2-2330", "MAX_FILE_BYTES", "MAX_DIR_ENTRIES",
                       "tools/test-fujinet-tnfsd-host.py"):
            self.assertIn(needle, legacy_doc)
        modern_doc = (ROOT / "docs" / "architecture" /
                      "tnfs-host-client.md").read_text(encoding="utf-8")
        for needle in ("A2-2330", "MAX_WRITE_BYTES", "MAX_READ_BYTES",
                       "MAX_DIR_PAGES", "validate_host",
                       "tools/test-fujinet-tnfsd-host.py"):
            self.assertIn(needle, modern_doc)
        oracle_doc = (ROOT / "docs" / "architecture" /
                      "wozix-tnfs-client.md").read_text(encoding="utf-8")
        self.assertIn("A2-2330", oracle_doc)


if __name__ == "__main__":
    unittest.main(verbosity=2)
