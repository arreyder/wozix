#!/usr/bin/env python3
"""HOST-only comprehensive tests for tools/a2tnfs.py (A2-2301).

Loopback UDP on 127.0.0.1 only (in-process fake tnfsd + fault injection);
zero MAME boots, zero Docker, zero hardware/serial access. The suite checks
the strict validation/JSON CLI contract, deterministic output, bounded
timeout/retry paths, fail-closed malformed replies, session cleanup and the
host-only CI wiring.
"""
import ast
import importlib.util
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

ROOT = Path(__file__).resolve().parent.parent
TOOL = ROOT / "tools" / "a2tnfs.py"
DOC = ROOT / "docs" / "a2tnfs.md"
spec = importlib.util.spec_from_file_location("a2tnfs", TOOL)
m = importlib.util.module_from_spec(spec)
sys.modules[spec.name] = m
spec.loader.exec_module(m)

ERR_GENERIC, ERR_NOENT, ERR_BADF, ERR_INVAL, ERR_EXIST = (
    m.ERR_GENERIC, m.ERR_NOENT, m.ERR_BADF, m.ERR_INVAL, m.ERR_EXIST)


def _ok(seq, cmd, body=b""):
    return bytes([seq, cmd | 0x80, 0]) + body


def _err(seq, cmd, code):
    return bytes([seq, cmd | 0x80, code & 0xFF])


class FakeTnfsd(threading.Thread):
    """In-process loopback tnfsd stand-in with deterministic fault injection."""

    def __init__(self):
        super().__init__(daemon=True)
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sock.bind(("127.0.0.1", 0))
        self.port = self.sock.getsockname()[1]
        self.sock.settimeout(0.05)
        self.files = {
            "/HELLO.TXT": bytearray(b"Hello, TNFS!\n"),
            "/EMPTY": bytearray(),
            "/BIN.DAT": bytearray(b"\x00\xff\n"),
        }
        self.dirs = {"/", "/SUB"}
        self.sessions = set()
        self.fds = {}       # fd -> [path, pos, mode, session]
        self.dirfds = {}    # dirid -> [path, cursor, session]
        self.next_id = 1
        self.next_session = 0x4242
        self.mounts = []
        self.write_exec_count = 0
        self.requests = 0
        self.req_packets = []
        self.stop_evt = threading.Event()
        self._last_req = None
        self._last_resp = None
        # Faults consumed once (or as a command-keyed counter).
        self.drop_responses = 0
        self.drop_cmd = {}
        self.stale_seq_once = False
        self.wrong_cmd_once = False
        self.truncated_once = False
        self.oversize_once = False
        self.fault_cmd = None
        self.short_write_once = False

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
                data, addr = self.sock.recvfrom(4096)
            except socket.timeout:
                continue
            except OSError:
                break
            if not data:
                continue
            self.requests += 1
            self.req_packets.append(data)
            cmd = data[1] if len(data) > 1 else None
            if data == self._last_req and self._last_resp is not None:
                resp = self._last_resp
            else:
                resp = self.handle(data)
                self._last_req, self._last_resp = data, resp
            drop = False
            if self.drop_responses > 0:
                self.drop_responses -= 1
                drop = True
            elif cmd is not None and self.drop_cmd.get(cmd, 0) > 0:
                self.drop_cmd[cmd] -= 1
                drop = True
            if drop:
                continue
            if self.truncated_once and (self.fault_cmd is None or cmd == self.fault_cmd):
                self.truncated_once = False
                self.sock.sendto(b"\x00\x00", addr)
                continue
            if self.oversize_once and (self.fault_cmd is None or cmd == self.fault_cmd):
                self.oversize_once = False
                self.sock.sendto(b"\x00" * (m.MAX_PACKET + 1), addr)
                continue
            if self.stale_seq_once:
                self.stale_seq_once = False
                wrong = bytes([(data[0] + 1) & 0xFF, (cmd or 0) | 0x80, 0])
                self.sock.sendto(wrong, addr)
            if self.wrong_cmd_once:
                self.wrong_cmd_once = False
                wrong = bytes([data[0], ((cmd or 0) + 1) & 0x7F | 0x80, 0])
                self.sock.sendto(wrong, addr)
            if resp:
                try:
                    self.sock.sendto(resp, addr)
                except OSError:
                    pass

    @staticmethod
    def _cstr(buf, off):
        end = buf.find(b"\x00", off)
        if end < 0:
            raise ValueError("unterminated string")
        return buf[off:end].decode("utf-8"), end + 1

    def handle(self, data):
        if len(data) < 2:
            return b""
        seq, cmd, p = data[0], data[1], data[2:]
        try:
            if cmd == m.CMD_MOUNT:
                server, off = self._cstr(p, 0)
                mountpoint, _ = self._cstr(p, off)
                sid = self.next_session
                self.next_session = (self.next_session + 1) & 0xFFFF or 1
                self.sessions.add(sid)
                self.mounts.append((server, mountpoint))
                return _ok(seq, cmd, struct.pack("<H", sid))
            if cmd == m.CMD_UMOUNT:
                if len(p) != 2:
                    return _err(seq, cmd, ERR_INVAL)
                sid = struct.unpack("<H", p)[0]
                if sid not in self.sessions:
                    return _err(seq, cmd, ERR_INVAL)
                self.sessions.remove(sid)
                self.fds = {k: v for k, v in self.fds.items() if v[3] != sid}
                self.dirfds = {k: v for k, v in self.dirfds.items() if v[2] != sid}
                return _ok(seq, cmd)
            if len(p) < 2:
                return _err(seq, cmd, ERR_INVAL)
            sid = struct.unpack_from("<H", p)[0]
            if sid not in self.sessions:
                return _err(seq, cmd, ERR_INVAL)
            if cmd == m.CMD_OPEN:
                if len(p) < 4:
                    return _err(seq, cmd, ERR_INVAL)
                mode = p[2]
                path, _ = self._cstr(p, 3)
                if path in self.dirs:
                    return _err(seq, cmd, ERR_INVAL)
                if path not in self.files:
                    if not (mode & (m.MODE_CREATE | m.MODE_WRITE)):
                        return _err(seq, cmd, ERR_NOENT)
                    self.files[path] = bytearray()
                if (mode & m.MODE_WRITE) and not (mode & m.MODE_APPEND):
                    self.files[path] = bytearray()  # WRITE truncates/creates
                fid = self.next_id
                self.next_id += 1
                pos = len(self.files[path]) if (mode & m.MODE_APPEND) else 0
                self.fds[fid] = [path, pos, mode, sid]
                return _ok(seq, cmd, struct.pack("<H", fid))
            if len(p) < 4:
                return _err(seq, cmd, ERR_INVAL)
            ident = struct.unpack_from("<H", p, 2)[0]
            if cmd == m.CMD_CLOSE:
                if ident not in self.fds or self.fds[ident][3] != sid:
                    return _err(seq, cmd, ERR_BADF)
                del self.fds[ident]
                return _ok(seq, cmd)
            if cmd == m.CMD_CLOSEDIR:
                if ident not in self.dirfds or self.dirfds[ident][2] != sid:
                    return _err(seq, cmd, ERR_BADF)
                del self.dirfds[ident]
                return _ok(seq, cmd)
            if cmd == m.CMD_READ:
                if ident not in self.fds or self.fds[ident][3] != sid:
                    return _err(seq, cmd, ERR_BADF)
                if len(p) < 6:
                    return _err(seq, cmd, ERR_INVAL)
                n = struct.unpack_from("<H", p, 4)[0]
                path, pos, _mode, _sid = self.fds[ident]
                out = bytes(self.files[path][pos:pos + n])
                self.fds[ident][1] = pos + len(out)
                return _ok(seq, cmd, out)
            if cmd == m.CMD_WRITE:
                if ident not in self.fds or self.fds[ident][3] != sid:
                    return _err(seq, cmd, ERR_BADF)
                if len(p) < 6:
                    return _err(seq, cmd, ERR_INVAL)
                n = struct.unpack_from("<H", p, 4)[0]
                if len(p) < 6 + n:
                    return _err(seq, cmd, ERR_INVAL)
                payload = p[6:6 + n]
                path, pos, mode, _sid = self.fds[ident]
                if mode & m.MODE_APPEND:
                    pos = len(self.files[path])
                buf = self.files[path]
                if pos > len(buf):
                    buf.extend(b"\x00" * (pos - len(buf)))
                buf[pos:pos + len(payload)] = payload
                self.fds[ident][1] = pos + len(payload)
                self.write_exec_count += 1
                if self.short_write_once:
                    self.short_write_once = False
                    return _ok(seq, cmd, struct.pack("<H", max(0, len(payload) - 1)))
                return _ok(seq, cmd, struct.pack("<H", len(payload)))
            if cmd in (m.CMD_LSEEK, m.CMD_TELL):
                if ident not in self.fds or self.fds[ident][3] != sid:
                    return _err(seq, cmd, ERR_BADF)
                path, pos, _mode, _sid = self.fds[ident]
                if cmd == m.CMD_LSEEK:
                    if len(p) < 9:
                        return _err(seq, cmd, ERR_INVAL)
                    off, whence = struct.unpack_from("<iB", p, 4)
                    base = 0 if whence == 0 else pos if whence == 1 else len(self.files[path])
                    pos = max(0, base + off)
                    self.fds[ident][1] = pos
                return _ok(seq, cmd, struct.pack("<I", pos))
            if cmd == m.CMD_OPENDIR:
                path, _ = self._cstr(p, 2)
                if path not in self.dirs:
                    return _err(seq, cmd, ERR_NOENT)
                did = self.next_id
                self.next_id += 1
                self.dirfds[did] = [path, 0, sid]
                return _ok(seq, cmd, struct.pack("<H", did))
            if cmd == m.CMD_READDIR:
                if ident not in self.dirfds or self.dirfds[ident][2] != sid:
                    return _err(seq, cmd, ERR_BADF)
                if len(p) < 5:
                    return _err(seq, cmd, ERR_INVAL)
                base, cursor, _sid = self.dirfds[ident]
                count = p[4]
                entries = []
                for path in sorted(set(self.files) | set(self.dirs)):
                    if path == base:
                        continue
                    parent, _, name = path.rpartition("/")
                    if (parent or "/") != base:
                        continue
                    if path in self.dirs:
                        entries.append(bytes([m.TYPE_DIR]) + struct.pack("<I", 0)
                                       + name.encode() + b"\x00")
                    else:
                        entries.append(bytes([m.TYPE_FILE])
                                       + struct.pack("<I", len(self.files[path]))
                                       + name.encode() + b"\x00")
                page = entries[cursor:cursor + count]
                self.dirfds[ident][1] = cursor + len(page)
                return _ok(seq, cmd, b"".join(page))
            if cmd == m.CMD_STAT:
                path, _ = self._cstr(p, 2)
                if path in self.dirs:
                    return _ok(seq, cmd, struct.pack("<HI", 0x10, 0))
                if path not in self.files:
                    return _err(seq, cmd, ERR_NOENT)
                return _ok(seq, cmd, struct.pack("<HI", 0, len(self.files[path])))
            return _err(seq, cmd, ERR_INVAL)
        except (ValueError, struct.error, UnicodeDecodeError):
            return _err(seq, cmd, ERR_INVAL)


class TnfsLoopbackTests(unittest.TestCase):
    def setUp(self):
        self.srv = FakeTnfsd()
        self.srv.start()
        self.addCleanup(self.srv.stop)

    def _env(self):
        env = os.environ.copy()
        env["PYTHONDONTWRITEBYTECODE"] = "1"
        return env

    def run_cli(self, args, *, input_data=None, with_endpoint=True, timeout=10):
        cmd = [sys.executable, "-I", "-B", str(TOOL)]
        if with_endpoint:
            cmd += ["--host", "127.0.0.1", "--port", str(self.srv.port)]
        cmd += list(args)
        return subprocess.run(cmd, input=input_data, capture_output=True,
                              timeout=timeout, env=self._env())

    def assert_single_json(self, r, rc):
        self.assertEqual(r.returncode, rc, r.stdout.decode("utf-8", "replace")
                         + r.stderr.decode("utf-8", "replace"))
        text = r.stdout.decode("utf-8")
        lines = text.splitlines()
        self.assertEqual(len(lines), 1, text)
        self.assertEqual(r.stdout.count(b"\n"), 1, r.stdout)
        self.assertTrue(text.endswith("\n"))
        doc = json.loads(lines[0])
        self.assertEqual(lines[0], json.dumps(doc, sort_keys=True, separators=(",", ":")))
        return doc

    def assert_clean_sessions(self):
        self.assertEqual(self.srv.sessions, set())
        self.assertEqual(self.srv.fds, {})
        self.assertEqual(self.srv.dirfds, {})

    def test_success_json_ls_schema_sorted_and_deterministic(self):
        self.srv.files["/SUB/B.TXT"] = bytearray(b"bb")
        self.srv.files["/SUB/A.TXT"] = bytearray(b"a")
        args = ["--json", "ls", "/SUB"]
        r = self.run_cli(args)
        doc = self.assert_single_json(r, 0)
        self.assertEqual(doc["schema"], m.RESULT_SCHEMA)
        self.assertEqual((doc["ok"], doc["status"], doc["op"]), (True, "ok", "ls"))
        self.assertEqual((doc["host"], doc["port"], doc["timeout"], doc["retries"]),
                         ("127.0.0.1", self.srv.port, 2.0, 3))
        self.assertEqual((doc["server"], doc["mountpoint"], doc["path"]),
                         ("", "/", "/SUB"))
        self.assertEqual(doc["count"], 2)
        self.assertEqual([e["name"] for e in doc["entries"]], ["A.TXT", "B.TXT"])
        self.assertEqual(doc["entries"][0], {"name": "A.TXT", "type": "file", "size": 1})
        self.assertEqual(doc["entries"][1], {"name": "B.TXT", "type": "file", "size": 2})
        r2 = self.run_cli(args)
        self.assertEqual(r.stdout, r2.stdout)
        self.assert_clean_sessions()
        root = self.assert_single_json(self.run_cli(["--json", "ls", "/"]), 0)
        names = {e["name"]: e for e in root["entries"]}
        self.assertIn("HELLO.TXT", names)
        self.assertEqual(names["SUB"], {"name": "SUB", "type": "dir", "size": 0})
        self.assert_clean_sessions()

    def test_success_json_stat_file_dir_root(self):
        for path, expect in [
            ("/HELLO.TXT", (0, "0x0", 13, False)),
            ("/SUB", (0x10, "0x10", 0, True)),
            ("/", (0x10, "0x10", 0, True)),
        ]:
            with self.subTest(path=path):
                doc = self.assert_single_json(
                    self.run_cli(["--json", "stat", path]), 0)
                self.assertEqual((doc["mode"], doc["mode_hex"], doc["size"], doc["is_dir"]),
                                 expect)
                self.assertEqual((doc["path"], doc["op"], doc["status"]),
                                 (path, "stat", "ok"))
                self.assert_clean_sessions()
        first = self.run_cli(["--json", "stat", "/HELLO.TXT"])
        second = self.run_cli(["--json", "stat", "/HELLO.TXT"])
        self.assertEqual(first.stdout, second.stdout)

    def test_success_json_cat_binary_empty_and_deterministic(self):
        cases = [
            ("/HELLO.TXT", b"Hello, TNFS!\n"),
            ("/BIN.DAT", b"\x00\xff\n"),
            ("/EMPTY", b""),
        ]
        for path, payload in cases:
            with self.subTest(path=path):
                r = self.run_cli(["--json", "cat", path])
                doc = self.assert_single_json(r, 0)
                self.assertEqual((doc["path"], doc["bytes"], doc["data_hex"]),
                                 (path, len(payload), payload.hex()))
                self.assertNotIn(b"Hello, TNFS!", r.stdout)  # JSON stdout is ASCII hex only
                self.assert_clean_sessions()
        a = self.run_cli(["--json", "cat", "/BIN.DAT"])
        b = self.run_cli(["--json", "cat", "/BIN.DAT"])
        self.assertEqual(a.stdout, b.stdout)

    def test_success_json_put_stdin_file_empty_and_overwrite(self):
        with tempfile.TemporaryDirectory(prefix="a2tnfs-test-") as td:
            local = Path(td) / "payload.bin"
            local.write_bytes(b"via-file\x00\xff")
            for args, data, expected in [
                (["--json", "put", "-", "/PUT.TXT"], b"via-stdin", b"via-stdin"),
                (["--json", "put", str(local), "/PUT2.BIN"], None, b"via-file\x00\xff"),
                (["--json", "put", "-", "/EMPTY.TXT"], b"", b""),
            ]:
                with self.subTest(path=args[-1]):
                    doc = self.assert_single_json(
                        self.run_cli(args, input_data=data), 0)
                    self.assertEqual((doc["status"], doc["bytes"]),
                                     ("ok", len(expected)))
                    self.assertEqual(doc["chunks"], 1)
                    self.assertEqual(doc["local"], args[2])
                    self.assert_clean_sessions()
                    got = self.assert_single_json(
                        self.run_cli(["--json", "cat", args[-1]]), 0)
                    self.assertEqual(got["data_hex"], expected.hex())
        # Overwrite truncates rather than appending.
        self.srv.files["/OVER.TXT"] = bytearray(b"old-content")
        doc = self.assert_single_json(
            self.run_cli(["--json", "put", "-", "/OVER.TXT"], input_data=b"new"), 0)
        self.assertEqual(doc["bytes"], 3)
        got = self.assert_single_json(self.run_cli(["--json", "cat", "/OVER.TXT"]), 0)
        self.assertEqual(got["data_hex"], b"new".hex())
        self.assert_clean_sessions()

    def test_json_flag_before_and_after_subcommand_identical(self):
        before = self.run_cli(["--json", "stat", "/HELLO.TXT"])
        after = self.run_cli(["stat", "/HELLO.TXT", "--json"])
        self.assertEqual(before.returncode, 0)
        self.assertEqual(after.returncode, 0)
        self.assertEqual(before.stdout, after.stdout)
        self.assertEqual(after.stderr, b"")
        self.assert_single_json(after, 0)
        self.assert_clean_sessions()

    def test_plain_mode_ls_cat_stat_put_preserved(self):
        r = self.run_cli(["ls", "/"])
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn(b"HELLO.TXT", r.stdout)
        r = self.run_cli(["cat", "/HELLO.TXT"])
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(r.stdout, b"Hello, TNFS!\n")
        r = self.run_cli(["stat", "/HELLO.TXT"])
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn(b"size=13 dir=False", r.stdout)
        r = self.run_cli(["put", "-", "/PLAIN.TXT"], input_data=b"plain")
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn(b"wrote 5 bytes to /PLAIN.TXT", r.stdout)
        r = self.run_cli(["cat", "/PLAIN.TXT"])
        self.assertEqual(r.stdout, b"plain")
        self.assert_clean_sessions()

    def test_json_validation_errors_are_single_objects_and_send_nothing(self):
        cases = [
            (["--json", "--port", "0", "ls", "/"], "--port"),
            (["--json", "--port", "65536", "ls", "/"], "--port"),
            (["--json", "--port", "nope", "ls", "/"], "--port"),
            (["--json", "--timeout", "0", "ls", "/"], "--timeout"),
            (["--json", "--timeout", "-0.1", "ls", "/"], "--timeout"),
            (["--json", "--timeout", "nan", "ls", "/"], "--timeout"),
            (["--json", "--timeout", "inf", "ls", "/"], "--timeout"),
            (["--json", "--timeout", "60.1", "ls", "/"], "--timeout"),
            (["--json", "--timeout", "nope", "ls", "/"], "--timeout"),
            (["--json", "--retries", "-1", "ls", "/"], "--retries"),
            (["--json", "--retries", "21", "ls", "/"], "--retries"),
            (["--json", "--retries", "nope", "ls", "/"], "--retries"),
            (["--json", "--host", "", "ls", "/"], "--host"),
            (["--json", "--host", "bad host", "ls", "/"], "--host"),
            (["--json", "--mountpoint", "relative", "ls", "/"], "--mountpoint"),
            (["--json", "--mountpoint", "/A/../B", "ls", "/"], "--mountpoint"),
            (["--json", "--server", "x" * 256, "ls", "/"], "--server"),
            (["--json", "ls", "relative"], "absolute"),
            (["--json", "ls", "/A/../B"], ".."),
            (["--json", "ls", "/" + "x" * 255], "exceeds"),
            (["--json"], "required"),
            (["--json", "ls"], "required"),
            (["--json", "frob", "/"], "invalid choice"),
        ]
        for args, needle in cases:
            with self.subTest(args=args):
                before = self.srv.requests
                r = self.run_cli(args)
                doc = self.assert_single_json(r, 2)
                self.assertEqual(set(doc), {"schema", "ok", "status", "error"})
                self.assertEqual((doc["schema"], doc["ok"], doc["status"]),
                                 (m.RESULT_SCHEMA, False, "invalid"))
                self.assertIn(needle, doc["error"])
                self.assertIn(b"a2tnfs:", r.stderr)
                self.assertEqual(self.srv.requests, before)
                self.assertEqual(self.srv.sessions, set())

    def test_invalid_plain_mode_fails_closed_without_json_or_datagram(self):
        r = self.run_cli(["--port", "0", "ls", "/"])
        self.assertEqual(r.returncode, 2)
        self.assertEqual(r.stdout, b"")
        self.assertIn(b"a2tnfs: --port must be 1 to 65535", r.stderr)
        self.assertEqual(self.srv.requests, 0)

    def test_put_local_read_errors_fail_before_network(self):
        with tempfile.TemporaryDirectory(prefix="a2tnfs-test-") as td:
            missing = str(Path(td) / "missing.bin")
            for args in (["--json", "put", missing, "/X"], ["put", missing, "/X"]):
                with self.subTest(args=args):
                    before = self.srv.requests
                    r = self.run_cli(args)
                    if "--json" in args:
                        doc = self.assert_single_json(r, 2)
                        self.assertEqual(doc["status"], "invalid")
                        self.assertIn("cannot read", doc["error"])
                    else:
                        self.assertEqual(r.returncode, 2)
                        self.assertEqual(r.stdout, b"")
                        self.assertIn(b"a2tnfs: cannot read", r.stderr)
                    self.assertEqual(self.srv.requests, before)
                    self.assertEqual(self.srv.sessions, set())
            before = self.srv.requests
            r = self.run_cli(["--json", "put", td, "/X"])
            doc = self.assert_single_json(r, 2)
            self.assertIn("cannot read", doc["error"])
            self.assertEqual(self.srv.requests, before)

    def test_timeout_retries_bounds_accepted_at_edges(self):
        self.assertEqual(m.validate_config("127.0.0.1", 1, 0.001, 0),
                         ("127.0.0.1", 1, 0.001, 0))
        self.assertEqual(m.validate_config("localhost", 65535, 60.0, 20),
                         ("localhost", 65535, 60.0, 20))
        r = self.run_cli(["--json", "--timeout", "60", "--retries", "20",
                          "ls", "/"])
        doc = self.assert_single_json(r, 0)
        self.assertEqual((doc["timeout"], doc["retries"]), (60.0, 20))
        self.assert_clean_sessions()

    def test_library_config_validation_before_socket_and_path_guards(self):
        invalid = [
            ("", m.DEFAULT_PORT, 1.0, 3),
            ("bad host", m.DEFAULT_PORT, 1.0, 3),
            ("127.0.0.1", 0, 1.0, 3),
            ("127.0.0.1", 65536, 1.0, 3),
            ("127.0.0.1", True, 1.0, 3),
            ("127.0.0.1", m.DEFAULT_PORT, 0, 3),
            ("127.0.0.1", m.DEFAULT_PORT, -1.0, 3),
            ("127.0.0.1", m.DEFAULT_PORT, float("nan"), 3),
            ("127.0.0.1", m.DEFAULT_PORT, float("inf"), 3),
            ("127.0.0.1", m.DEFAULT_PORT, 60.1, 3),
            ("127.0.0.1", m.DEFAULT_PORT, 1.0, -1),
            ("127.0.0.1", m.DEFAULT_PORT, 1.0, 21),
            ("127.0.0.1", m.DEFAULT_PORT, 1.0, True),
        ]
        original = m.socket.socket
        try:
            def forbidden(*a, **kw):
                raise AssertionError("socket created before validation")
            m.socket.socket = forbidden
            for host, port, timeout, retries in invalid:
                with self.subTest(host=host, port=port, timeout=timeout, retries=retries):
                    with self.assertRaises(m.TnfsConfigError):
                        m.TnfsClient(host, port, timeout, retries=retries)
        finally:
            m.socket.socket = original
        c = m.TnfsClient("127.0.0.1", self.srv.port, timeout=1.0, retries=1)
        try:
            c.mount("tnfsd://127.0.0.1", "/")
            before = self.srv.requests
            bad_paths = ["", "relative", "/A/../B", "/..", "/A\x00B", "/" + "x" * 255]
            for path in bad_paths:
                with self.subTest(path=path[:20]):
                    with self.assertRaises(m.TnfsConfigError):
                        c.open(path)
                    with self.assertRaises(m.TnfsConfigError):
                        c.listdir(path)
                    with self.assertRaises(m.TnfsConfigError):
                        c.stat(path)
                    with self.assertRaises(m.TnfsConfigError):
                        c.opendir(path)
            for bad_server in ("a\x00b", "x" * 256):
                with self.assertRaises(m.TnfsConfigError):
                    c.mount(bad_server, "/")
            for bad_mount in ("relative", "/A/../B", "/A\x00B"):
                with self.assertRaises(m.TnfsConfigError):
                    c.mount("", bad_mount)
            self.assertEqual(self.srv.requests, before)
            c.umount()
        finally:
            c.close()
        self.assert_clean_sessions()

    def test_library_codec_and_handle_validation_bounds(self):
        for seq, cmd in [(256, 0), (-1, 0), (0, 0x80)]:
            with self.assertRaises(m.CodecError):
                m.encode_request(seq, cmd)
        with self.assertRaises(m.CodecError):
            m.encode_request(0, m.CMD_WRITE, b"x" * m.MAX_PACKET)
        for data, want_seq, want_cmd in [
            (b"", 0, m.CMD_READ),
            (b"\x00\x00", 0, m.CMD_READ),
            (b"\x00" * (m.MAX_PACKET + 1), 0, m.CMD_READ),
            (b"\x05\x83\x00", 0, m.CMD_READ),
            (b"\x00\x81\x00", 0, m.CMD_READ),
        ]:
            with self.assertRaises(m.CodecError):
                m.decode_response(data, want_seq, want_cmd)
        with self.assertRaises(m.CodecError):
            m._cstr("a\x00b")
        c = m.TnfsClient("127.0.0.1", self.srv.port, timeout=1.0)
        try:
            c.mount("", "/")
            with c.open("/HELLO.TXT") as f:
                for bad in (-1, True, "x", m.MAX_READ + 1):
                    with self.assertRaises(m.CodecError):
                        f.read(bad)
                for bad in (0, True, m.MAX_READ + 1):
                    with self.assertRaises(m.CodecError):
                        f.read_all(bad)
                with self.assertRaises(m.CodecError):
                    f.write(b"x" * (m.MAX_WRITE + 1))
                with self.assertRaises(m.CodecError):
                    f.seek("x")
                with self.assertRaises(m.CodecError):
                    f.seek(0x80000000)
                with self.assertRaises(m.CodecError):
                    f.seek(0, 3)
            with c.opendir("/") as d:
                for bad in (0, True, 256):
                    with self.assertRaises(m.CodecError):
                        d.readdir(bad)
                    with self.assertRaises(m.CodecError):
                        d.readdir_all(bad)
            before = self.srv.requests
            for bad in (0, True, 256):
                with self.assertRaises(m.CodecError):
                    c.listdir("/", bad)
            self.assertEqual(self.srv.requests, before)
            c.umount()
        finally:
            c.close()
        self.assert_clean_sessions()

    def test_library_core_operations_errors_and_cleanup(self):
        c = m.TnfsClient("127.0.0.1", self.srv.port, timeout=1.0, retries=1)
        try:
            self.assertEqual(c.mount("tnfsd://127.0.0.1", "/"), 0x4242)
            self.assertEqual(self.srv.mounts, [("tnfsd://127.0.0.1", "/")])
            with c.open("/HELLO.TXT") as f:
                self.assertEqual(f.read_all(), b"Hello, TNFS!\n")
                self.assertEqual(f.tell(), 13)
                self.assertEqual(f.seek(0), 0)
                self.assertEqual(f.read(5), b"Hello")
                self.assertEqual(f.seek(-2, m.SEEK_END), 11)
                self.assertEqual(f.read_all(), b"!\n")
                f.close()
                f.close()  # idempotent
                with self.assertRaises(m.TnfsError) as cm:
                    f.read(1)
                self.assertEqual(cm.exception.code, m.ERR_BADF)
            with c.open("/NEW.TXT", m.MODE_WRITE | m.MODE_CREATE) as f:
                self.assertEqual(f.write(b"abc"), 3)
                self.assertEqual(f.seek(0), 0)
                self.assertEqual(f.write(b"X"), 1)
            with c.open("/NEW.TXT") as f:
                self.assertEqual(f.read_all(), b"Xbc")
            with self.assertRaises(m.TnfsError) as cm:
                c.open("/NOPE")
            self.assertEqual(cm.exception.code, m.ERR_NOENT)
            with self.assertRaises(m.TnfsError) as cm:
                c.stat("/NOPE")
            self.assertEqual(cm.exception.code, m.ERR_NOENT)
            self.assertIn("noent", str(cm.exception))
            with self.assertRaises(m.TnfsError):
                c.listdir("/NOPE")
            st = c.stat("/HELLO.TXT")
            self.assertEqual(st, {"mode": 0, "size": 13, "is_dir": False})
            self.assertTrue(c.stat("/SUB")["is_dir"])
            for i in range(5):
                self.srv.files[f"/SUB/F{i}.TXT"] = bytearray(b"x")
            names = [n for n, _t, _s in c.listdir("/SUB", count=2)]
            self.assertEqual(names, [f"F{i}.TXT" for i in range(5)])
            with c.opendir("/SUB") as d:
                self.assertEqual(len(d.readdir_all(count=2)), 5)
                with self.assertRaises(m.CodecError):
                    d.readdir_all(count=0)
            c.umount()
            self.assert_clean_sessions()
            with self.assertRaises(m.TnfsError):
                c.open("/HELLO.TXT")
        finally:
            c.close()

    def test_cli_retry_after_dropped_response_resends_identical_packet(self):
        self.srv.drop_responses = 1
        r = self.run_cli(["--retries", "2", "--timeout", "0.15", "--json",
                          "ls", "/"])
        doc = self.assert_single_json(r, 0)
        self.assertEqual((doc["ok"], doc["status"]), (True, "ok"))
        mount_pkts = [p for p in self.srv.req_packets if len(p) > 1 and p[1] == m.CMD_MOUNT]
        self.assertGreaterEqual(len(mount_pkts), 2)
        self.assertEqual(mount_pkts[0], mount_pkts[1])
        self.assert_clean_sessions()

    def test_cli_put_retry_replays_write_without_double_apply(self):
        self.srv.drop_cmd[m.CMD_WRITE] = 1
        r = self.run_cli(["--retries", "2", "--timeout", "0.15", "--json",
                          "put", "-", "/RETRY.TXT"], input_data=b"once")
        doc = self.assert_single_json(r, 0)
        self.assertEqual((doc["bytes"], doc["chunks"]), (4, 1))
        self.assertEqual(self.srv.write_exec_count, 1)
        write_pkts = [p for p in self.srv.req_packets if len(p) > 1 and p[1] == m.CMD_WRITE]
        self.assertEqual(len(write_pkts), 2)
        self.assertEqual(write_pkts[0], write_pkts[1])
        got = self.assert_single_json(self.run_cli(["--json", "cat", "/RETRY.TXT"]), 0)
        self.assertEqual(got["data_hex"], b"once".hex())
        self.assert_clean_sessions()

    def test_cli_timeout_exhaustion_bounded_and_deterministic_json(self):
        args = ["--retries", "2", "--timeout", "0.08", "--json", "stat", "/HELLO.TXT"]
        outputs = []
        for _ in range(2):
            self.srv.drop_cmd[m.CMD_STAT] = 99
            before = len(self.srv.req_packets)
            start = time.monotonic()
            r = self.run_cli(args, timeout=5)
            elapsed = time.monotonic() - start
            doc = self.assert_single_json(r, 3)
            self.assertLess(elapsed, 2.0)
            self.assertEqual((doc["ok"], doc["status"], doc["op"]),
                             (False, "network_error", "stat"))
            self.assertEqual((doc["timeout"], doc["retries"], doc["host"], doc["port"]),
                             (0.08, 2, "127.0.0.1", self.srv.port))
            self.assertIn("after 3 attempt(s)", doc["error"])
            self.assertIn(b"a2tnfs: no response", r.stderr)
            stat_pkts = [p for p in self.srv.req_packets[before:]
                         if len(p) > 1 and p[1] == m.CMD_STAT]
            self.assertEqual(len(stat_pkts), 3)
            self.assertEqual(stat_pkts[0], stat_pkts[1])
            self.assertEqual(stat_pkts[0], stat_pkts[2])
            outputs.append(r.stdout)
            self.assert_clean_sessions()
        self.assertEqual(outputs[0], outputs[1])

    def test_cli_stale_seq_and_wrong_cmd_replies_ignored(self):
        self.srv.stale_seq_once = True
        doc = self.assert_single_json(self.run_cli(["--json", "ls", "/"]), 0)
        self.assertEqual(doc["status"], "ok")
        self.assert_clean_sessions()
        self.srv.wrong_cmd_once = True
        doc = self.assert_single_json(self.run_cli(["--json", "stat", "/HELLO.TXT"]), 0)
        self.assertEqual(doc["size"], 13)
        self.assert_clean_sessions()

    def test_cli_truncated_and_oversize_replies_fail_closed(self):
        self.srv.fault_cmd = m.CMD_STAT
        for fault, needle in [("truncated_once", "truncated"),
                              ("oversize_once", "too large")]:
            with self.subTest(fault=fault):
                setattr(self.srv, fault, True)
                before = len(self.srv.req_packets)
                r = self.run_cli(["--json", "--timeout", "0.2", "--retries", "0",
                                  "stat", "/HELLO.TXT"])
                doc = self.assert_single_json(r, 3)
                self.assertEqual((doc["ok"], doc["status"]), (False, "codec_error"))
                self.assertIn(needle, doc["error"])
                self.assertIn(b"a2tnfs:", r.stderr)
                stat_pkts = [p for p in self.srv.req_packets[before:]
                             if len(p) > 1 and p[1] == m.CMD_STAT]
                self.assertEqual(len(stat_pkts), 1)  # codec failure is immediate, no retry
                self.assert_clean_sessions()

    def test_cli_short_write_fails_closed_with_json_network_error(self):
        self.srv.short_write_once = True
        r = self.run_cli(["--json", "put", "-", "/SHORT.TXT"], input_data=b"abcdef")
        doc = self.assert_single_json(r, 3)
        self.assertEqual((doc["ok"], doc["status"]), (False, "network_error"))
        self.assertIn("short write", doc["error"])
        self.assertIn(b"a2tnfs: short write", r.stderr)
        self.assert_clean_sessions()

    def test_cli_tnfs_errors_json_fields_and_cleanup(self):
        for args, code, name, cmd in [
            (["--json", "stat", "/NOPE"], m.ERR_NOENT, "noent", m.CMD_STAT),
            (["--json", "cat", "/NOPE"], m.ERR_NOENT, "noent", m.CMD_OPEN),
            (["--json", "ls", "/NOPE"], m.ERR_NOENT, "noent", m.CMD_OPENDIR),
        ]:
            with self.subTest(args=args):
                r = self.run_cli(args)
                doc = self.assert_single_json(r, 1)
                self.assertEqual((doc["ok"], doc["status"], doc["op"]),
                                 (False, "tnfs_error", args[1]))
                self.assertEqual((doc["error_code"], doc["error_name"], doc["cmd"]),
                                 (code, name, cmd))
                self.assertEqual((doc["host"], doc["port"], doc["timeout"],
                                  doc["retries"], doc["server"], doc["mountpoint"]),
                                 ("127.0.0.1", self.srv.port, 2.0, 3, "", "/"))
                self.assertIn("tnfs error", doc["error"])
                self.assertIn(b"a2tnfs: tnfs error", r.stderr)
                self.assert_clean_sessions()
        first = self.run_cli(["--json", "stat", "/NOPE"])
        second = self.run_cli(["--json", "stat", "/NOPE"])
        self.assertEqual(first.stdout, second.stdout)

    def test_cli_server_and_mountpoint_options_recorded_in_json(self):
        doc = self.assert_single_json(
            self.run_cli(["--server", "tnfsd://127.0.0.1", "--mountpoint", "/",
                          "--json", "ls", "/"]), 0)
        self.assertEqual((doc["server"], doc["mountpoint"]),
                         ("tnfsd://127.0.0.1", "/"))
        self.assertEqual(self.srv.mounts, [("tnfsd://127.0.0.1", "/")])
        self.assert_clean_sessions()

    def test_hygiene_ast_docs_and_host_only_gate_wiring(self):
        source = TOOL.read_text(encoding="utf-8")
        tree = ast.parse(source)
        imports = set()
        for node in ast.walk(tree):
            if isinstance(node, ast.Import):
                imports.update(alias.name.split(".")[0] for alias in node.names)
            elif isinstance(node, ast.ImportFrom) and node.module:
                imports.add(node.module.split(".")[0])
        self.assertEqual(imports, {"argparse", "json", "math", "socket",
                                   "struct", "sys", "time"})
        calls = {node.func.id for node in ast.walk(tree)
                 if isinstance(node, ast.Call) and isinstance(node.func, ast.Name)}
        self.assertNotIn("eval", calls)
        self.assertNotIn("exec", calls)
        self.assertNotIn("subprocess", source)
        self.assertIn("RESULT_SCHEMA", source)
        docs = DOC.read_text(encoding="utf-8")
        for needle in ("--json", "a2tnfs-result-v1", "scripts/test-a2tnfs.py",
                       "MAX_TIMEOUT", "MAX_RETRIES", "fail-closed"):
            self.assertIn(needle, docs)
        gate_path = ROOT / "scripts" / "test-trunk-ci.sh"
        if gate_path.is_file():
            gate = gate_path.read_text(encoding="utf-8")
            head, _, tail = gate.partition("if [[ $mode == --host-only ]]; then")
            self.assertTrue(tail, "host-only block missing")
            host_block = tail.split('echo "trunk CI: host gate self-checks complete', 1)[0]
            self.assertIn("run python3 -I -B scripts/test-a2tnfs.py", host_block)
            self.assertIn("run python3 -I -B tools/test-a2_tnfs_client.py", host_block)
            self.assertIn("run python3 -I -B tools/test-a2_tnfs_oracle.py", host_block)


if __name__ == "__main__":
    unittest.main(verbosity=2)
