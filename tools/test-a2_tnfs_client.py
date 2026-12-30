#!/usr/bin/env python3
"""Host tests for tools/a2_tnfs_client.py (A2-2210).

Pure host stdlib tests over loopback 127.0.0.1 UDP only:
  * in-process fake TnfsOracleServer tests with deterministic state;
  * real pinned local tnfsd (toolchains/.install/bin/tnfsd) interop tests
    started on loopback with a temporary root (never skipped: missing tnfsd
    is a hard failure so a missing dependency cannot masquerade as PASS).
No guest, kernel, MAME, Docker, card, or external network.
Run: python3 -I -B tools/test-a2_tnfs_client.py
"""
from __future__ import annotations

import ast
import json
import os
import socket
import subprocess
import sys
import tempfile
import threading
import time
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import a2_tnfs_client as cli  # noqa: E402
import a2_tnfs_oracle as t  # noqa: E402

TOOL = ROOT / "tools" / "a2_tnfs_client.py"
ORACLE = ROOT / "tools" / "a2_tnfs_oracle.py"
DOC = ROOT / "docs" / "architecture" / "tnfs-host-client.md"
WIRING = ROOT / "scripts" / "test-host-scripts.sh"


def seeded_fs():
    fs = t.TnfsInMemoryFs()
    fs.add_dir("/DIR", mode=0o755, mtime=1700000100, ctime=1700000100)
    fs.add_dir("/DIR/SUB", mode=0o755, mtime=1700000100, ctime=1700000100)
    fs.add_dir("/ONLY", mode=0o755, mtime=1700000110, ctime=1700000110)
    fs.add_file("/HELLO.TXT", b"hello tnfs\n", mode=0o644,
                mtime=1700000001, ctime=1700000001)
    fs.add_file("/EMPTY.TXT", b"", mode=0o644,
                mtime=1700000002, ctime=1700000002)
    fs.add_file("/DIR/A.TXT", b"alpha", mode=0o644,
                mtime=1700000200, ctime=1700000200)
    fs.add_file("/DIR/B.TXT", b"bravo!", mode=0o644,
                mtime=1700000150, ctime=1700000150)
    fs.add_file("/DIR/.HIDDEN", b"h", mode=0o644,
                mtime=1700000130, ctime=1700000130)
    fs.add_file("/DIR/SUB/DEEP.TXT", b"deep", mode=0o644,
                mtime=1700000190, ctime=1700000190)
    fs.add_file("/ONLY/A.TXT", b"a", mode=0o644,
                mtime=1700000300, ctime=1700000300)
    fs.add_file("/ONLY/B.TXT", b"b", mode=0o644,
                mtime=1700000301, ctime=1700000301)
    fs.add_file("/ONLY/C.BIN", b"c", mode=0o644,
                mtime=1700000302, ctime=1700000302)
    return fs


def run_cli(port, *args, timeout=15, extra_global=(), cwd=None):
    cmd = [sys.executable, "-I", "-B", str(TOOL),
           "--host", "127.0.0.1", "--port", str(port),
           "--timeout", "0.5", "--retries", "1", *extra_global,
           *map(str, args)]
    return subprocess.run(cmd, capture_output=True, text=True,
                          cwd=str(ROOT) if cwd is None else cwd,
                          timeout=timeout)


def run_raw(*args, timeout=15):
    return subprocess.run(
        [sys.executable, "-I", "-B", str(TOOL), *map(str, args)],
        capture_output=True, text=True, cwd=str(ROOT), timeout=timeout)


class ScriptedUdpServer:
    """Loopback-only deterministic responder for bad/stale/dropped datagrams."""

    def __init__(self, handler):
        self.handler = handler
        self.errors = []
        self.seen = []
        self._stop = threading.Event()
        self._sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self._sock.bind(("127.0.0.1", 0))
        self._sock.settimeout(0.02)
        self.port = self._sock.getsockname()[1]
        self._thread = threading.Thread(
            target=self._loop, name="scripted-tnfs", daemon=True)
        self._thread.start()

    def _loop(self):
        while not self._stop.is_set():
            try:
                data, addr = self._sock.recvfrom(t.MAX_MESSAGE_BYTES + 64)
            except socket.timeout:
                continue
            except OSError:
                break
            self.seen.append(bytes(data))
            try:
                replies = self.handler(bytes(data))
            except Exception as exc:  # noqa: BLE001 - surfaced by test assertion
                self.errors.append(exc)
                continue
            if replies is None:
                continue
            if isinstance(replies, (bytes, bytearray)):
                replies = [replies]
            for reply in replies:
                if reply is None:
                    continue
                try:
                    self._sock.sendto(bytes(reply), addr)
                except OSError:
                    break

    def stop(self):
        self._stop.set()
        try:
            self._sock.close()
        except OSError:
            pass
        self._thread.join(timeout=2.0)


class FakeServerCliTests(unittest.TestCase):
    def setUp(self):
        self.server = t.TnfsOracleServer(seeded_fs())
        self.port = self.server.start()
        self.addCleanup(self.server.stop)

    def json_cli(self, *args, expect=0, extra_global=()):
        p = run_cli(self.port, *args, extra_global=extra_global)
        self.assertEqual(p.returncode, expect,
                         "stdout=%r stderr=%r" % (p.stdout, p.stderr))
        self.assertEqual(self.server.sessions, {},
                         "session leaked after CLI command")
        if expect == 0:
            self.assertEqual(p.stderr, "")
            return json.loads(p.stdout)
        self.assertEqual(p.stdout, "")
        return None

    def test_mount_options_and_errors(self):
        m = self.json_cli("mount")
        self.assertEqual(m, {
            "schema": "a2-tnfs-client-mount-v1",
            "host": "127.0.0.1",
            "port": self.port,
            "mountpoint": "/",
            "session": 1,
            "version": [1, 3],
            "retry_ms": 1000,
            "umounted": True,
        })
        # Repeated mount output is deterministic apart from the monotonic
        # in-process fake session id (the real tnfsd session id is random).
        m_repeat = self.json_cli("mount")
        self.assertGreater(m_repeat["session"], m["session"])
        self.assertEqual(
            {k: v for k, v in m_repeat.items() if k != "session"},
            {k: v for k, v in m.items() if k != "session"})
        # Non-session commands are byte-deterministic.
        self.assertEqual(self.json_cli("stat", "/HELLO.TXT"),
                         self.json_cli("stat", "/HELLO.TXT"))
        self.assertEqual(self.json_cli("read", "/HELLO.TXT"),
                         self.json_cli("read", "/HELLO.TXT"))
        self.assertEqual(self.json_cli("dir", "/ONLY", "--opendirx"),
                         self.json_cli("dir", "/ONLY", "--opendirx"))
        m2 = self.json_cli(
            "mount", extra_global=("--mountpoint", "/DIR", "--version", "1.2"))
        self.assertEqual((m2["mountpoint"], m2["version"]), ("/DIR", [1, 3]))
        # Server status errors -> exit 1; invalid args -> exit 2.
        p = run_cli(self.port, "mount", extra_global=("--mountpoint", "/NOPE"))
        self.assertEqual(p.returncode, 1)
        self.assertIn("ENOENT (0x02) on MOUNT", p.stderr)
        p = run_cli(self.port, "mount", extra_global=("--version", "9.9"))
        self.assertEqual(p.returncode, 1)
        self.assertIn("EPROTO", p.stderr)
        for bad in (("--version", "1"), ("--version", "x.y"),
                    ("--version", "300.1"), ("--port", "0"),
                    ("--retries", "99"), ("--timeout", "0")):
            p = run_cli(self.port, "mount", extra_global=bad)
            self.assertEqual(p.returncode, 2, (bad, p.stderr))
        # Credentials and protocol-version mount options.
        srv = t.TnfsOracleServer(seeded_fs(), credentials={"alice": "secret"},
                                 protocol_version=(1, 2),
                                 min_retry_ms=50)
        port = srv.start()
        try:
            p = run_cli(port, "mount", extra_global=(
                "--mountpoint", "/DIR", "--user", "alice",
                "--password", "secret", "--version", "1.2"))
            self.assertEqual(p.returncode, 0, p.stderr)
            info = json.loads(p.stdout)
            self.assertEqual((info["mountpoint"], info["version"],
                              info["retry_ms"]), ("/DIR", [1, 2], 50))
            self.assertEqual(srv.sessions, {})
            p = run_cli(port, "mount", extra_global=(
                "--version", "1.2", "--user", "alice", "--password", "wrong"))
            self.assertEqual(p.returncode, 1)
            self.assertIn("EACCES", p.stderr)
            self.assertEqual(srv.sessions, {})
        finally:
            srv.stop()

    def test_umount_lifecycle_readdir_alias_and_json_flag(self):
        um = self.json_cli("umount")
        self.assertEqual(um, {
            "schema": "a2-tnfs-client-umount-v1",
            "host": "127.0.0.1",
            "port": self.port,
            "mountpoint": "/",
            "session": 1,
            "umounted": True,
        })
        um2 = self.json_cli("umount", extra_global=("--mountpoint", "/DIR"))
        self.assertEqual((um2["mountpoint"], um2["session"], um2["umounted"]),
                         ("/DIR", 2, True))
        # readdir is an explicit alias for the OPENDIR/READDIR dir command.
        d = self.json_cli("dir", "/ONLY", "--opendirx", "--wildcard", "*.TXT")
        rd = self.json_cli("readdir", "/ONLY", "--opendirx",
                           "--wildcard", "*.TXT")
        self.assertEqual(rd, d)
        plain_d = self.json_cli("dir", "/ONLY")
        plain_rd = self.json_cli("readdir", "/ONLY")
        self.assertEqual(plain_rd, plain_d)
        # --json is accepted explicitly and output is identical to the default.
        m_def = self.json_cli("mount")
        m_json = self.json_cli("mount", extra_global=("--json",))
        self.assertEqual(
            {k: v for k, v in m_json.items() if k != "session"},
            {k: v for k, v in m_def.items() if k != "session"})
        self.assertEqual(
            self.json_cli("stat", "/HELLO.TXT", extra_global=("--json",)),
            self.json_cli("stat", "/HELLO.TXT"))

    def test_checksum_and_expected_digests(self):
        hello_sha = ("8aa3532f1db5c6f41309b52c106667ad"
                     "8ebfd280683b7e441dc265ac2e90b8b8")
        hello_crc = "8e29455d"
        res = self.json_cli("checksum", "/HELLO.TXT")
        self.assertEqual(res, {
            "schema": "a2-tnfs-client-checksum-v1",
            "host": "127.0.0.1",
            "port": self.port,
            "path": "/HELLO.TXT",
            "bytes": 11,
            "chunks": 1,
            "sha256": hello_sha,
            "crc32": hello_crc,
            "expected_sha256": None,
            "expected_crc32": None,
            "verified": False,
        })
        chunked = self.json_cli("checksum", "/HELLO.TXT", "--chunk", "4")
        self.assertEqual(chunked, dict(res, chunks=3))
        empty = self.json_cli("checksum", "/EMPTY.TXT")
        self.assertEqual((empty["bytes"], empty["chunks"],
                          empty["sha256"], empty["crc32"]),
                         (0, 0,
                          "e3b0c44298fc1c149afbf4c8996fb924"
                          "27ae41e4649b934ca495991b7852b855",
                          "00000000"))
        # Binary payload checksum after writing it through the same session.
        self.json_cli("write", "/BIN.DAT", "--data-hex", "0001feff")
        binary = self.json_cli("checksum", "/BIN.DAT")
        self.assertEqual((binary["bytes"], binary["chunks"],
                          binary["sha256"], binary["crc32"]),
                         (4, 1,
                          "c5dbae22661af6db18a1f676db82a7ef"
                          "7de46d27c3a263a872f00478b0d99fc4",
                          "87bb9695"))
        # Expected digests are normalized lowercase and verified on success.
        ok = self.json_cli("checksum", "/HELLO.TXT",
                           "--expect-sha256", hello_sha.upper(),
                           "--expect-crc32", hello_crc.upper())
        self.assertEqual(ok, dict(res, expected_sha256=hello_sha,
                                  expected_crc32=hello_crc, verified=True))
        crc_only = self.json_cli("checksum", "/HELLO.TXT",
                                 "--expect-crc32", hello_crc)
        self.assertEqual((crc_only["expected_sha256"],
                          crc_only["expected_crc32"], crc_only["verified"]),
                         (None, hello_crc, True))
        sha_only = self.json_cli("checksum", "/HELLO.TXT",
                                 "--expect-sha256", hello_sha)
        self.assertEqual((sha_only["expected_sha256"],
                          sha_only["expected_crc32"], sha_only["verified"]),
                         (hello_sha, None, True))
        # Explicit --json yields byte-identical output for checksums.
        p_def = run_cli(self.port, "checksum", "/HELLO.TXT")
        p_json = run_cli(self.port, "checksum", "/HELLO.TXT",
                         extra_global=("--json",))
        self.assertEqual((p_def.returncode, p_json.returncode), (0, 0))
        self.assertEqual(p_def.stdout, p_json.stdout)

        # Mismatched expectations fail closed with exit 1 and no JSON.
        for argv, needle in (
            (("checksum", "/HELLO.TXT", "--expect-sha256", "0" * 64),
             "sha256 expected " + "0" * 64 + " got " + hello_sha),
            (("checksum", "/HELLO.TXT", "--expect-crc32", "deadbeef"),
             "crc32 expected deadbeef got " + hello_crc),
            (("checksum", "/HELLO.TXT", "--expect-sha256", hello_sha,
              "--expect-crc32", "00000000"),
             "crc32 expected 00000000 got " + hello_crc),
        ):
            p = run_cli(self.port, *argv)
            self.assertEqual((p.returncode, p.stdout), (1, ""),
                             (argv, p.stderr))
            self.assertIn("checksum mismatch", p.stderr)
            self.assertIn(needle, p.stderr)
            self.assertEqual(self.server.sessions, {})

        # Bad digest syntax, limits and server errors fail closed.
        for argv in (
            ("checksum", "/HELLO.TXT", "--expect-sha256", "abc"),
            ("checksum", "/HELLO.TXT", "--expect-sha256", "g" * 64),
            ("checksum", "/HELLO.TXT", "--expect-sha256", hello_sha + "00"),
            ("checksum", "/HELLO.TXT", "--expect-crc32", "1234"),
            ("checksum", "/HELLO.TXT", "--expect-crc32", "zzzzzzzz"),
        ):
            p = run_cli(self.port, *argv)
            self.assertEqual((p.returncode, p.stdout), (2, ""),
                             (argv, p.stderr))
            self.assertIn("expected exactly", p.stderr)
            self.assertEqual(self.server.sessions, {})
        p = run_cli(self.port, "checksum", "/HELLO.TXT",
                    "--max-bytes", "3")
        self.assertEqual((p.returncode, p.stdout), (2, ""))
        self.assertIn("exceeds --max-bytes 3", p.stderr)
        self.assertEqual(self.server.sessions, {})
        p = run_cli(self.port, "checksum", "/HELLO.TXT", "--chunk", "513")
        self.assertEqual((p.returncode, p.stdout), (2, ""))
        self.assertEqual(self.server.sessions, {})
        for argv, needle in (
            (("checksum", "/NOPE"), "ENOENT (0x02)"),
            (("checksum", "/DIR"), "EISDIR (0x0d)"),
        ):
            p = run_cli(self.port, *argv)
            self.assertEqual((p.returncode, p.stdout), (1, ""),
                             (argv, p.stderr))
            self.assertIn(needle, p.stderr)
            self.assertEqual(self.server.sessions, {})

    def test_stat_open_read(self):
        st = self.json_cli("stat", "/HELLO.TXT")
        self.assertEqual(st["schema"], "a2-tnfs-client-stat-v1")
        self.assertEqual(st["path"], "/HELLO.TXT")
        self.assertEqual(st["stat"]["size"], 11)
        self.assertEqual(st["stat"]["mode"], t.S_IFREG | 0o644)
        self.assertEqual(st["stat"]["mode_octal"], oct(t.S_IFREG | 0o644))
        self.assertTrue(st["stat"]["is_file"])
        self.assertFalse(st["stat"]["is_dir"])
        self.assertEqual(st["stat"]["mtime"], 1700000001)
        self.assertEqual(st["stat"]["uid"], 0)
        d = self.json_cli("stat", "/DIR")
        self.assertTrue(d["stat"]["is_dir"])
        self.assertEqual(self.json_cli("stat", "/DIR")["path"], "/DIR")

        op = self.json_cli("open", "/HELLO.TXT")
        self.assertEqual(op["schema"], "a2-tnfs-client-open-v1")
        self.assertEqual((op["path"], op["fd"], op["flags"], op["mode"],
                          op["mode_octal"]), ("/HELLO.TXT", 0, t.O_RDONLY,
                                              0o644, "0o644"))
        self.assertEqual(op["stat"]["size"], 11)

        rd = self.json_cli("read", "/HELLO.TXT")
        self.assertEqual(rd, {
            "schema": "a2-tnfs-client-read-v1",
            "host": "127.0.0.1",
            "port": self.port,
            "path": "/HELLO.TXT",
            "bytes": 11,
            "output": None,
            "data_hex": b"hello tnfs\n".hex(),
        })
        rd2 = self.json_cli("read", "/HELLO.TXT", "--chunk", "4")
        self.assertEqual(rd2, rd)
        empty = self.json_cli("read", "/EMPTY.TXT")
        self.assertEqual((empty["bytes"], empty["data_hex"]), (0, ""))
        with tempfile.TemporaryDirectory(prefix="a2tnfs-client-out-") as td:
            out = Path(td) / "out.bin"
            ro = self.json_cli("read", "/HELLO.TXT", "--output", str(out))
            self.assertEqual(ro["bytes"], 11)
            self.assertIsNone(ro["data_hex"])
            self.assertEqual(ro["output"], str(out))
            self.assertEqual(out.read_bytes(), b"hello tnfs\n")
        # Status error on stat/open/read -> exit 1, no leaked session.
        for argv in (("stat", "/NOPE"), ("open", "/NOPE"),
                     ("read", "/NOPE")):
            p = run_cli(self.port, *argv)
            self.assertEqual(p.returncode, 1, (argv, p.stderr))
            self.assertIn("ENOENT (0x02)", p.stderr)
            self.assertEqual(self.server.sessions, {})
        # Local limits / codec/usage validation -> exit 2.
        p = run_cli(self.port, "read", "/HELLO.TXT", "--max-bytes", "3")
        self.assertEqual(p.returncode, 2)
        self.assertIn("exceeds --max-bytes 3", p.stderr)
        self.assertEqual(self.server.sessions, {})
        with tempfile.TemporaryDirectory(prefix="a2tnfs-client-out-") as td:
            p = run_cli(self.port, "read", "/HELLO.TXT", "--output",
                        str(Path(td) / "no-such-dir" / "out"))
            self.assertEqual(p.returncode, 2)
            self.assertIn("cannot write output", p.stderr)
            self.assertEqual(self.server.sessions, {})
        for argv in (("read", "/HELLO.TXT", "--chunk", "513"),
                     ("open", "/HELLO.TXT", "--mode", "9999"),
                     ("open", "/HELLO.TXT", "--flags", "bogus")):
            p = run_cli(self.port, *argv)
            self.assertEqual(p.returncode, 2, (argv, p.stderr))

    def test_write_create_trunc_append_and_errors(self):
        first = self.json_cli("write", "/OUT.TXT", "--data", "hello write\n")
        self.assertEqual(first["schema"], "a2-tnfs-client-write-v1")
        self.assertEqual(first["path"], "/OUT.TXT")
        self.assertEqual(first["flags"], cli.DEFAULT_WRITE_FLAGS)
        self.assertEqual(first["mode"], 0o644)
        self.assertEqual(first["mode_octal"], "0o644")
        self.assertEqual((first["bytes"], first["chunks"], first["written"]),
                         (12, 1, 12))
        self.assertEqual(first["stat"]["size"], 12)
        self.assertNotIn("session", first)
        # Byte-deterministic repeat on the fixed-clock fake server.
        self.assertEqual(self.json_cli("write", "/OUT.TXT", "--data",
                                       "hello write\n"), first)
        self.assertEqual(self.server.fs.read_file("/OUT.TXT"),
                         b"hello write\n")

        # Default O_TRUNC replaces the old contents.
        trunc = self.json_cli("write", "/OUT.TXT", "--data", "xy")
        self.assertEqual((trunc["bytes"], trunc["written"],
                          trunc["stat"]["size"]), (2, 2, 2))
        self.assertEqual(self.server.fs.read_file("/OUT.TXT"), b"xy")

        # O_APPEND adds to the existing file (O_WRONLY|O_CREAT|O_APPEND).
        append_flags = t.O_WRONLY | t.O_CREAT | t.O_APPEND
        app = self.json_cli("write", "/OUT.TXT", "--data", "z",
                            "--flags", hex(append_flags))
        self.assertEqual((app["written"], app["stat"]["size"]), (1, 3))
        self.assertEqual(self.server.fs.read_file("/OUT.TXT"), b"xyz")

        # Binary-safe --data-hex, chunking and create mode.
        payload = bytes(range(256)) * 3
        wr = self.json_cli("write", "/BIN.DAT", "--data-hex", payload.hex(),
                           "--chunk", "100", "--mode", "0600")
        self.assertEqual((wr["bytes"], wr["written"], wr["chunks"]),
                         (len(payload), len(payload), 8))
        self.assertEqual(wr["stat"]["mode"], t.S_IFREG | 0o600)
        self.assertEqual(self.server.fs.read_file("/BIN.DAT"), payload)

        # Raw --input FILE payload and missing input validation.
        with tempfile.TemporaryDirectory(prefix="a2tnfs-client-in-") as td:
            src = Path(td) / "in.bin"
            raw = b"\x00input\xff" * 100
            src.write_bytes(raw)
            wi = self.json_cli("write", "/IN.DAT", "--input", str(src),
                               "--chunk", "64")
            self.assertEqual((wi["bytes"], wi["written"], wi["chunks"]),
                             (len(raw), len(raw), 11))
            self.assertEqual(self.server.fs.read_file("/IN.DAT"), raw)
            p = run_cli(self.port, "write", "/NOINPUT.TXT", "--input",
                        str(Path(td) / "missing.bin"))
            self.assertEqual((p.returncode, p.stdout), (2, ""))
            self.assertIn("cannot read input", p.stderr)
            self.assertEqual(self.server.sessions, {})

        # Empty payload creates/truncates an empty file with zero chunks.
        empty = self.json_cli("write", "/EMPTY.NEW", "--data", "")
        self.assertEqual((empty["bytes"], empty["chunks"],
                          empty["written"], empty["stat"]["size"]),
                         (0, 0, 0, 0))

        # Exclusive create succeeds once, then EEXIST.
        excl_flags = t.O_WRONLY | t.O_CREAT | t.O_EXCL
        self.assertEqual(self.json_cli("write", "/EXCL.NEW", "--data", "e",
                                       "--flags", hex(excl_flags))["written"],
                         1)
        p = run_cli(self.port, "write", "/EXCL.NEW", "--data", "e2",
                    "--flags", hex(excl_flags))
        self.assertEqual((p.returncode, p.stdout), (1, ""))
        self.assertIn("EEXIST (0x0b) on OPEN", p.stderr)
        self.assertEqual(self.server.sessions, {})

        # Server status failures keep exit 1 and leak no session.
        for argv, needle in (
                (("write", "/MISSING.TXT", "--data", "x", "--flags", "2"),
                 "ENOENT (0x02) on OPEN"),
                (("write", "/NODIR/X.TXT", "--data", "x"),
                 "ENOENT (0x02) on OPEN"),
                (("write", "/DIR", "--data", "x"),
                 "EISDIR (0x0d) on OPEN")):
            p = run_cli(self.port, *argv)
            self.assertEqual((p.returncode, p.stdout), (1, ""), p.stderr)
            self.assertIn(needle, p.stderr)
            self.assertEqual(self.server.sessions, {})
        self.server.fs.add_file("/RO.TXT", b"ro", mode=0o444,
                                mtime=1700000400, ctime=1700000400)
        p = run_cli(self.port, "write", "/RO.TXT", "--data", "x")
        self.assertEqual((p.returncode, p.stdout), (1, ""))
        self.assertIn("EACCES (0x09) on OPEN", p.stderr)
        self.assertEqual(self.server.sessions, {})
        self.assertEqual(self.server.fs.read_file("/RO.TXT"), b"ro")

        # Local validation/usage failures exit 2 before any session opens.
        bads = (
            ("--flags", "1"), ("--flags", "0x1000"), ("--mode", "9999"),
            ("--chunk", "0"), ("--chunk", "513"),
        )
        for extra in bads:
            p = run_cli(self.port, "write", "/X", "--data", "x", *extra)
            self.assertEqual((p.returncode, p.stdout), (2, ""),
                             (extra, p.stderr))
            self.assertEqual(self.server.sessions, {})
        for argv in (("write", "/X", "--data-hex", "0"),
                     ("write", "/X", "--data-hex", "zz"),
                     ("write", "/X"),
                     ("write", "/X", "--data", "x", "--data-hex", "78")):
            p = run_cli(self.port, *argv)
            self.assertEqual((p.returncode, p.stdout), (2, ""),
                             (argv, p.stderr))
            self.assertEqual(self.server.sessions, {})

    def test_path_traversal_local_guards(self):
        cases = (
            (("stat", "/../HELLO.TXT"), "may not contain '..'"),
            (("open", "/DIR/../HELLO.TXT"), "may not contain '..'"),
            (("read", "/DIR/../../etc/passwd"), "may not contain '..'"),
            (("checksum", "/DIR/../HELLO.TXT"), "may not contain '..'"),
            (("dir", "/DIR/.."), "may not contain '..'"),
            (("readdir", "relative"), "must be absolute"),
            (("write", "/../ESCAPE.TXT", "--data", "x"),
             "may not contain '..'"),
            (("write", "/DIR/..hidden", "--data", "x"),
             "may not contain '..'"),
            (("stat", "relative"), "must be absolute"),
            (("dir", ""), "must be absolute"),
            (("read", "/" + "A" * 256), "too long"),
        )
        for argv, needle in cases:
            p = run_cli(self.port, *argv)
            self.assertEqual((p.returncode, p.stdout), (2, ""),
                             (argv, p.stderr))
            self.assertIn(needle, p.stderr)
            self.assertEqual(self.server.sessions, {})
        for mp in ("/../x", "relative", "/" + "M" * 260):
            p = run_cli(self.port, "mount", extra_global=("--mountpoint", mp))
            self.assertEqual((p.returncode, p.stdout), (2, ""),
                             (mp, p.stderr))
            self.assertEqual(self.server.sessions, {})
        # Ordinary dot-names remain usable; only '..' is refused.
        hidden = self.json_cli("stat", "/DIR/.HIDDEN")
        self.assertEqual(hidden["stat"]["size"], 1)
        self.assertFalse(any("ESCAPE" in name for name in self.server.fs.nodes))
        # Library path validation is directly testable.
        self.assertEqual(cli.validate_path("/DIR/.HIDDEN"), "/DIR/.HIDDEN")
        for bad in (None, "", "rel", "/a/../b", "/a/..hidden",
                    "/a/\x00b", "/" + "x" * 256):
            with self.assertRaises(cli.ClientError):
                cli.validate_path(bad)
        with self.assertRaises(cli.ClientError):
            cli.validate_path("/" + "x" * 256, "mountpoint")

    def test_dir_plain_and_opendirx(self):
        plain = self.json_cli("dir", "/")
        self.assertEqual(plain["schema"], "a2-tnfs-client-dir-v1")
        self.assertFalse(plain["opendirx"])
        names = [e["name"] for e in plain["entries"]]
        self.assertEqual(set(names), {".", "..", "DIR", "HELLO.TXT",
                                      "EMPTY.TXT", "ONLY"})
        self.assertEqual((plain["total"], plain["count"]),
                         (len(names), len(names)))
        for row in plain["entries"]:
            self.assertEqual(set(row), {"name"})

        x = self.json_cli("dir", "/ONLY", "--opendirx",
                          "--wildcard", "*.TXT", "--batch", "1")
        self.assertTrue(x["opendirx"])
        self.assertEqual(x["total"], 2)
        self.assertEqual([e["name"] for e in x["entries"]],
                         ["A.TXT", "B.TXT"])
        for row in x["entries"]:
            self.assertEqual(set(row), {"name", "flags", "size", "mtime",
                                        "ctime"})
            self.assertEqual(row["flags"], 0)
        self.assertEqual([e["size"] for e in x["entries"]], [1, 1])
        one = self.json_cli("dir", "/ONLY", "--opendirx",
                            "--max-results", "1")
        self.assertEqual(one["count"], 1)
        self.assertEqual(one["total"], 1)
        # x options require --opendirx.
        p = run_cli(self.port, "dir", "/", "--wildcard", "*.TXT")
        self.assertEqual(p.returncode, 2)
        self.assertIn("require --opendirx", p.stderr)
        p = run_cli(self.port, "dir", "/DIR", "--opendirx", "--diropt", "999")
        self.assertEqual(p.returncode, 2)

    def test_new_ops_cli_fake_and_errors(self):
        # A2-2387 host ops over the in-process oracle server.
        mk = self.json_cli("mkdir", "/NEWONLY")
        self.assertEqual(mk["schema"], "a2-tnfs-client-mkdir-v1")
        self.assertTrue(mk["stat"]["is_dir"])
        p = run_cli(self.port, "mkdir", "/NEWONLY")
        self.assertEqual((p.returncode, p.stdout), (1, ""))
        self.assertIn("EEXIST (0x0b) on MKDIR", p.stderr)
        p = run_cli(self.port, "mkdir", "relative/path")
        self.assertEqual(p.returncode, 2)
        rn = self.json_cli("rename", "/HELLO.TXT", "/RENAMED.TXT")
        self.assertEqual(rn["schema"], "a2-tnfs-client-rename-v1")
        self.assertEqual((rn["old_path"], rn["new_path"]),
                         ("/HELLO.TXT", "/RENAMED.TXT"))
        ch = self.json_cli("chmod", "/RENAMED.TXT", "--mode", "0600")
        self.assertEqual(ch["schema"], "a2-tnfs-client-chmod-v1")
        self.assertEqual(ch["stat"]["mode"], 0o100600)
        p = run_cli(self.port, "chmod", "/RENAMED.TXT")
        self.assertEqual(p.returncode, 2)
        sz = self.json_cli("size")
        self.assertEqual(sz["schema"], "a2-tnfs-client-size-v1")
        self.assertEqual(sz["total_bytes"], t.DEFAULT_CAPACITY_BYTES)
        self.assertEqual(sz["total_kib"],
                         t.DEFAULT_CAPACITY_BYTES >> 10)
        fr = self.json_cli("free")
        self.assertEqual(fr["schema"], "a2-tnfs-client-free-v1")
        self.assertGreater(fr["free_bytes"], 0)
        self.assertLessEqual(fr["free_bytes"], sz["total_bytes"])
        ul = self.json_cli("unlink", "/RENAMED.TXT")
        self.assertEqual(ul["schema"], "a2-tnfs-client-unlink-v1")
        p = run_cli(self.port, "unlink", "/RENAMED.TXT")
        self.assertEqual((p.returncode, p.stdout), (1, ""))
        self.assertIn("ENOENT (0x02) on UNLINK", p.stderr)
        rm = self.json_cli("rmdir", "/NEWONLY")
        self.assertEqual(rm["schema"], "a2-tnfs-client-rmdir-v1")
        p = run_cli(self.port, "rmdir", "/DIR")
        self.assertEqual(p.returncode, 1)
        self.assertIn("ENOTEMPTY (0x17) on RMDIR", p.stderr)
        self.assertEqual(self.server.sessions, {})

    def test_lseek_cli_fake_and_errors(self):
        r = self.json_cli("lseek", "/HELLO.TXT", "--offset", "3")
        self.assertEqual(r, {
            "schema": "a2-tnfs-client-lseek-v1",
            "host": "127.0.0.1",
            "port": self.port,
            "path": "/HELLO.TXT",
            "offset": 3,
            "whence": "set",
            "position": 3,
        })
        end = self.json_cli("lseek", "/HELLO.TXT", "--offset", "-1",
                            "--whence", "end")
        self.assertEqual((end["offset"], end["whence"], end["position"]),
                         (-1, "end", 10))
        cur = self.json_cli("lseek", "/HELLO.TXT", "--offset", "2",
                            "--whence", "cur")
        self.assertEqual((cur["whence"], cur["position"]), ("cur", 2))
        p = run_cli(self.port, "lseek", "/HELLO.TXT", "--offset", "-12")
        self.assertEqual((p.returncode, p.stdout), (1, ""))
        self.assertIn("EINVAL (0x0e) on LSEEK", p.stderr)
        self.assertEqual(self.server.sessions, {})
        p = run_cli(self.port, "lseek", "/NOPE", "--offset", "0")
        self.assertEqual((p.returncode, p.stdout), (1, ""))
        self.assertIn("ENOENT (0x02) on OPEN", p.stderr)
        self.assertEqual(self.server.sessions, {})
        p = run_cli(self.port, "lseek", "/DIR", "--offset", "0")
        self.assertEqual((p.returncode, p.stdout), (1, ""))
        self.assertIn("EISDIR (0x0d) on OPEN", p.stderr)
        self.assertEqual(self.server.sessions, {})
        for bad in (("--offset", "2147483648"),
                    ("--offset", "-2147483649"),
                    ("--offset", "0", "--whence", "sideways"), ()):
            p = run_cli(self.port, "lseek", "/HELLO.TXT", *bad)
            self.assertEqual(p.returncode, 2, (bad, p.stderr))
            self.assertEqual(p.stdout, "")
            self.assertEqual(self.server.sessions, {})

    def test_transport_error_and_usage(self):
        s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        s.bind(("127.0.0.1", 0))
        closed_port = s.getsockname()[1]
        s.close()
        p = run_cli(closed_port, "mount",
                    extra_global=("--timeout", "0.05", "--retries", "0"))
        self.assertEqual(p.returncode, 3, p.stderr)
        self.assertTrue(p.stderr.startswith("a2-tnfs-client: transport:"))
        # Missing subcommand / bad host option use argparse exit 2.
        self.assertEqual(run_raw("--port", "16384").returncode, 2)
        p = run_cli(self.port, "bogus")
        self.assertEqual(p.returncode, 2)
        # Works under python3 -I from an unrelated working directory too.
        p = run_cli(self.port, "stat", "/HELLO.TXT", cwd="/tmp")
        self.assertEqual(p.returncode, 0, p.stderr)
        self.assertEqual(json.loads(p.stdout)["stat"]["size"], 11)

    def test_library_functions_direct(self):
        self.assertEqual(cli.parse_version("1.3"), (1, 3))
        with self.assertRaises(cli.ClientError):
            cli.parse_version("1.3.4")
        parser = cli._build_parser()
        args = parser.parse_args(
            ["--host", "127.0.0.1", "--port", str(self.port),
             "--timeout", "0.5", "--retries", "1", "stat", "/NOPE"])
        with self.assertRaises(t.TnfsStatusError):
            cli.run(args)
        # The connected() context unmounted and closed even after the error.
        self.assertEqual(self.server.sessions, {})


class MalformedProtocolTests(unittest.TestCase):
    """Malformed/stale/dropped datagram and strict framing negatives."""

    def _scripted(self, handler):
        srv = ScriptedUdpServer(handler)
        self.addCleanup(srv.stop)
        return srv

    def test_malformed_and_stale_responses_ignored(self):
        unmounts = []

        def handler(data):
            req = t.decode_request(data)
            if req.cmd == t.CMD_MOUNT:
                good = t.encode_response(7, req.seq, req.cmd, t.ERR_OK,
                                         t.encode_mount_reply((1, 3), 1000))
                return [
                    b"\x00\x01",  # truncated response header
                    t.encode_response(7, (req.seq + 1) & 0xFF, req.cmd,
                                      t.ERR_OK,
                                      t.encode_mount_reply((1, 3), 1000)),
                    t.encode_response(7, req.seq, t.CMD_STAT, t.ERR_OK, b""),
                    good,
                ]
            if req.cmd == t.CMD_UMOUNT:
                unmounts.append(req.conn_id)
                return t.encode_response(req.conn_id, req.seq, req.cmd,
                                         t.ERR_OK)
            raise AssertionError("unexpected command %r" % req.cmd)

        srv = self._scripted(handler)
        p = run_cli(srv.port, "mount",
                    extra_global=("--timeout", "0.5", "--retries", "1"))
        self.assertEqual(p.returncode, 0, p.stderr)
        out = json.loads(p.stdout)
        self.assertEqual((out["session"], out["version"]), (7, [1, 3]))
        self.assertEqual(unmounts, [7])
        self.assertEqual(srv.errors, [])
        self.assertEqual([t.decode_request(b).cmd for b in srv.seen],
                         [t.CMD_MOUNT, t.CMD_UMOUNT])

    def test_umount_status_error_and_malformed_reply(self):
        state = {"mounts": 0, "unmounts": 0}

        def handler(data):
            req = t.decode_request(data)
            if req.cmd == t.CMD_MOUNT:
                state["mounts"] += 1
                return t.encode_response(7, req.seq, req.cmd, t.ERR_OK,
                                         t.encode_mount_reply((1, 3), 1000))
            if req.cmd == t.CMD_UMOUNT:
                state["unmounts"] += 1
                return t.encode_response(req.conn_id, req.seq, req.cmd,
                                         t.ERR_EACCES)
            raise AssertionError("unexpected command %r" % req.cmd)

        srv = self._scripted(handler)
        p = run_cli(srv.port, "umount")
        self.assertEqual((p.returncode, p.stdout), (1, ""), p.stderr)
        self.assertIn("EACCES (0x09) on UMOUNT", p.stderr)
        self.assertEqual(state, {"mounts": 1, "unmounts": 1})
        self.assertEqual(srv.errors, [])
        self.assertEqual([t.decode_request(b).cmd for b in srv.seen],
                         [t.CMD_MOUNT, t.CMD_UMOUNT])

        state2 = {"mounts": 0, "unmounts": 0}

        def bad_handler(data):
            req = t.decode_request(data)
            if req.cmd == t.CMD_MOUNT:
                state2["mounts"] += 1
                return t.encode_response(8, req.seq, req.cmd, t.ERR_OK,
                                         t.encode_mount_reply((1, 3), 1000))
            if req.cmd == t.CMD_UMOUNT:
                state2["unmounts"] += 1
                return [b"\x08\x00",
                        t.encode_response(9, req.seq, req.cmd, t.ERR_OK)]
            raise AssertionError("unexpected command %r" % req.cmd)

        srv2 = self._scripted(bad_handler)
        p = run_cli(srv2.port, "umount",
                    extra_global=("--timeout", "0.05", "--retries", "0"))
        self.assertEqual((p.returncode, p.stdout), (3, ""), p.stderr)
        self.assertTrue(p.stderr.startswith("a2-tnfs-client: transport:"))
        self.assertEqual(state2, {"mounts": 1, "unmounts": 1})
        self.assertEqual(srv2.errors, [])

    def test_malformed_response_after_mount_fails_closed_and_unmounts(self):
        state = {"mounts": 0, "stats": 0, "unmounts": 0}

        def handler(data):
            req = t.decode_request(data)
            if req.cmd == t.CMD_MOUNT:
                state["mounts"] += 1
                return t.encode_response(9, req.seq, req.cmd, t.ERR_OK,
                                         t.encode_mount_reply((1, 3), 1000))
            if req.cmd == t.CMD_STAT:
                state["stats"] += 1
                return [b"\x09\x00",
                        t.encode_response(10, req.seq, req.cmd,
                                          t.ERR_OK, b""),
                        t.encode_response(9, req.seq, t.CMD_OPEN,
                                          t.ERR_OK, b"")]
            if req.cmd == t.CMD_UMOUNT:
                state["unmounts"] += 1
                return t.encode_response(req.conn_id, req.seq, req.cmd,
                                         t.ERR_OK)
            raise AssertionError("unexpected command %r" % req.cmd)

        srv = self._scripted(handler)
        p = run_cli(srv.port, "stat", "/HELLO.TXT",
                    extra_global=("--timeout", "0.05", "--retries", "1"))
        self.assertEqual((p.returncode, p.stdout), (3, ""), p.stderr)
        self.assertTrue(p.stderr.startswith("a2-tnfs-client: transport:"))
        self.assertEqual(state, {"mounts": 1, "stats": 2, "unmounts": 1})
        self.assertEqual(srv.errors, [])
        # The two STAT attempts resent the same sequence number.
        cmds = [(t.decode_request(b).cmd, t.decode_request(b).seq)
                for b in srv.seen]
        self.assertEqual(cmds, [(t.CMD_MOUNT, 0), (t.CMD_STAT, 1),
                                (t.CMD_STAT, 1), (t.CMD_UMOUNT, 2)])

    def test_dropped_datagrams_timeout_and_retry_identical_packet(self):
        def handler(data):
            return None

        srv = self._scripted(handler)
        p = run_cli(srv.port, "mount",
                    extra_global=("--timeout", "0.05", "--retries", "1"))
        self.assertEqual((p.returncode, p.stdout), (3, ""), p.stderr)
        self.assertTrue(p.stderr.startswith("a2-tnfs-client: transport:"))
        self.assertEqual(len(srv.seen), 2)
        self.assertEqual(srv.seen[0], srv.seen[1])
        req = t.decode_request(srv.seen[0])
        self.assertEqual((req.conn_id, req.seq, req.cmd), (0, 0, t.CMD_MOUNT))
        self.assertEqual(srv.errors, [])

    def test_raw_framing_malformed_requests_dropped_without_mutation(self):
        for bad in (b"", b"\x00\x00\x00", b"\x00" * 533):
            with self.assertRaises(t.TnfsCodecError):
                t.decode_request(bad)
        for bad in (b"", b"\x00\x00\x00\x00"):
            with self.assertRaises(t.TnfsCodecError):
                t.decode_response(bad)
        srv = t.TnfsOracleServer(seeded_fs())
        port = srv.start()
        self.addCleanup(srv.stop)
        sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        sock.bind(("127.0.0.1", 0))
        sock.settimeout(0.15)
        self.addCleanup(sock.close)
        addr = ("127.0.0.1", port)
        for bad in (b"\x00\x00\x00",
                    t.encode_request(0, 0, t.CMD_MOUNT, b"\x02"),
                    t.encode_request(0, 0, t.CMD_MOUNT, b"\x02\x01/"),
                    b"\x00" * 533):
            sock.sendto(bad, addr)
            with self.assertRaises(socket.timeout):
                sock.recvfrom(1024)
        self.assertEqual(srv.sessions, {})
        # Establish a real session, then prove a malformed OPEN payload is
        # dropped with no reply and no mutation of session/fd state.
        sock.sendto(t.encode_request(
            0, 0, t.CMD_MOUNT,
            t.encode_mount_payload("/", "", "", (1, 3))), addr)
        data, _ = sock.recvfrom(1024)
        resp = t.decode_response(data)
        self.assertEqual((resp.status, resp.cmd), (t.ERR_OK, t.CMD_MOUNT))
        sid = resp.conn_id
        self.assertEqual(len(srv.sessions), 1)
        sock.sendto(t.encode_request(sid, 1, t.CMD_OPEN, b"\x00"), addr)
        with self.assertRaises(socket.timeout):
            sock.recvfrom(1024)
        self.assertEqual(len(srv.sessions), 1)
        self.assertTrue(all(not s.fds for s in srv.sessions.values()))
        sock.sendto(t.encode_request(sid, 2, t.CMD_UMOUNT, b""), addr)
        data, _ = sock.recvfrom(1024)
        resp = t.decode_response(data)
        self.assertEqual(resp.status, t.ERR_OK)
        self.assertEqual(srv.sessions, {})


def _free_udp_port():
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]
    finally:
        s.close()


class RealTnfsdTests(unittest.TestCase):
    """Interop against the pinned local FujiNet tnfsd on loopback only."""

    @classmethod
    def setUpClass(cls):
        # A2-2359: a fresh worktree has no gitignored toolchains/.install,
        # so setUpClass ERRORed there (A2-2356 trunk host-only). Fall back
        # to the canonical lab installs (same pinned binary the trunk
        # preflight links, scripts/lib/stage-preflight.sh); still a hard
        # failure if no tnfsd exists anywhere -- never a skip.
        _cands = [os.environ.get("A2_TNFSD"),
                  str(ROOT / "toolchains" / ".install" / "bin" / "tnfsd")]
        for _sib in ("wozix", "apple2-lab"):
            _cands.append(str(ROOT.parent / _sib / "toolchains"
                              / ".install" / "bin" / "tnfsd"))
        _cands.append("~/wozix"
                      "/toolchains/.install/bin/tnfsd")
        tnfsd = next((c for c in _cands
                      if c and os.path.isfile(c) and os.access(c, os.X_OK)),
                     "")
        if not tnfsd:
            raise AssertionError(
                "pinned tnfsd not found/executable in any of %s; run "
                "scripts/bootstrap.sh tnfsd (a missing tnfsd is a failure, "
                "not a skip)" % ", ".join(c for c in _cands if c))
        cls.tnfsd = tnfsd
        cls.tmpdir = tempfile.TemporaryDirectory(prefix="a2tnfs-client-real-")
        root = Path(cls.tmpdir.name) / "root"
        (root / "DIR").mkdir(parents=True)
        (root / "EMPTY").mkdir()
        (root / "HELLO.TXT").write_bytes(b"hello tnfs\n")
        (root / "DIR" / "A.TXT").write_bytes(b"alpha")
        (root / "DIR" / "B.TXT").write_bytes(b"bravo!")
        (root / "ZERO.DAT").write_bytes(b"\x00\x01\xfe\xff")
        cls.root = root
        cls.log_path = Path(cls.tmpdir.name) / "tnfsd.log"
        # _free_udp_port() is a TOCTOU probe: it binds port 0, reads the
        # assigned port and closes the socket, so under parallel CI load
        # another process can claim that port before tnfsd binds it
        # ("Can't bind port N", tnfsd exits at once). Retry with a fresh
        # port when the server exits during startup instead of failing
        # the whole class on the lost race; a genuinely broken tnfsd
        # still hard-fails after the last attempt, with its log.
        ready = False
        last_err = None
        log = "<no log>"
        for _attempt in range(5):
            cls.log_file = cls.log_path.open("wb")
            cls.port = _free_udp_port()
            # Writable loopback temp root (no -r): read tests stay
            # read-only by operation, while write/append/exclusive tests
            # exercise real WRITE.
            cls.proc = subprocess.Popen(
                [tnfsd, "-b", "127.0.0.1", "-p", str(cls.port), str(root)],
                stdout=cls.log_file, stderr=subprocess.STDOUT,
                cwd=str(ROOT))
            # Wait until the server answers a mount probe.
            deadline = time.monotonic() + 5.0
            while time.monotonic() < deadline:
                if cls.proc.poll() is not None:
                    break
                c = t.TnfsOracleClient("127.0.0.1", cls.port, timeout=0.1,
                                       retries=0)
                try:
                    c.mount()
                    c.umount()
                    ready = True
                    break
                except Exception as exc:  # noqa: BLE001 - probe retry
                    last_err = exc
                    time.sleep(0.05)
                finally:
                    c.close()
            if ready:
                break
            cls._stop_proc()
            try:
                log = cls.log_path.read_text(encoding="utf-8",
                                             errors="replace")
            except OSError:
                log = "<no log>"
        if not ready:
            cls.tmpdir.cleanup()
            raise AssertionError(
                "tnfsd did not become ready on 127.0.0.1:%d: %s\n%s" %
                (cls.port, last_err, log))

    @classmethod
    def _stop_proc(cls):
        proc = getattr(cls, "proc", None)
        if proc is not None:
            if proc.poll() is None:
                proc.terminate()
                try:
                    proc.wait(timeout=3.0)
                except subprocess.TimeoutExpired:
                    proc.kill()
                    proc.wait(timeout=3.0)
            cls.proc = None
        log_file = getattr(cls, "log_file", None)
        if log_file is not None:
            if not log_file.closed:
                log_file.close()
            cls.log_file = None

    @classmethod
    def tearDownClass(cls):
        cls._stop_proc()
        tmpdir = getattr(cls, "tmpdir", None)
        if tmpdir is not None:
            tmpdir.cleanup()
            cls.tmpdir = None

    def cli(self, *args, expect=0, extra_global=()):
        p = run_cli(self.port, *args, timeout=20, extra_global=extra_global)
        if self.proc.poll() is not None:
            self.fail("tnfsd exited unexpected with rc=%r" % self.proc.returncode)
        self.assertEqual(p.returncode, expect,
                         "stdout=%r stderr=%r" % (p.stdout, p.stderr))
        if expect == 0:
            self.assertEqual(p.stderr, "")
            return json.loads(p.stdout)
        self.assertEqual(p.stdout, "")
        return None

    def test_real_tnfsd_mount_stat_open_read(self):
        m = self.cli("mount")
        self.assertEqual(m["schema"], "a2-tnfs-client-mount-v1")
        self.assertEqual(m["version"], [1, 3])
        self.assertEqual(m["retry_ms"], 1000)
        self.assertGreater(m["session"], 0)
        self.assertTrue(m["umounted"])

        st = self.cli("stat", "/HELLO.TXT")
        self.assertEqual(st["schema"], "a2-tnfs-client-stat-v1")
        self.assertEqual(st["stat"]["size"], 11)
        self.assertTrue(st["stat"]["is_file"])
        self.assertFalse(st["stat"]["is_dir"])
        d = self.cli("stat", "/DIR")
        self.assertTrue(d["stat"]["is_dir"])
        root = self.cli("stat", "/")
        self.assertTrue(root["stat"]["is_dir"])
        p = run_cli(self.port, "stat", "/NOPE", timeout=20)
        self.assertEqual(p.returncode, 1)
        self.assertIn("ENOENT (0x02) on STAT", p.stderr)

        op = self.cli("open", "/HELLO.TXT")
        self.assertGreaterEqual(op["fd"], 0)
        self.assertEqual(op["flags"], t.O_RDONLY)
        self.assertEqual(op["stat"]["size"], 11)

        rd = self.cli("read", "/HELLO.TXT")
        self.assertEqual((rd["bytes"], rd["data_hex"]),
                         (11, b"hello tnfs\n".hex()))
        rd_chunk = self.cli("read", "/HELLO.TXT", "--chunk", "4")
        self.assertEqual(rd_chunk, rd)
        bin_rd = self.cli("read", "/ZERO.DAT")
        self.assertEqual(bin_rd["data_hex"], "0001feff")
        with tempfile.TemporaryDirectory(prefix="a2tnfs-client-real-out-") as td:
            out = Path(td) / "out.bin"
            ro = self.cli("read", "/DIR/A.TXT", "--output", str(out))
            self.assertEqual((ro["bytes"], ro["output"], ro["data_hex"]),
                             (5, str(out), None))
            self.assertEqual(out.read_bytes(), b"alpha")
        p = run_cli(self.port, "read", "/NOPE", timeout=20)
        self.assertEqual(p.returncode, 1)
        self.assertIn("ENOENT", p.stderr)
        p = run_cli(self.port, "read", "/DIR", timeout=20)
        self.assertEqual(p.returncode, 1)
        self.assertIn("EISDIR", p.stderr)

    def test_real_tnfsd_dir_and_mountpoint(self):
        plain = self.cli("dir", "/")
        names = [e["name"] for e in plain["entries"]]
        for want in (".", "..", "DIR", "EMPTY", "HELLO.TXT", "ZERO.DAT"):
            self.assertIn(want, names)
        self.assertEqual(plain["total"], len(names))
        d = self.cli("dir", "/DIR")
        self.assertEqual({e["name"] for e in d["entries"]},
                         {".", "..", "A.TXT", "B.TXT"})
        x = self.cli("dir", "/DIR", "--opendirx", "--wildcard", "*.TXT",
                     "--batch", "1")
        self.assertTrue(x["opendirx"])
        self.assertEqual([e["name"] for e in x["entries"]],
                         ["A.TXT", "B.TXT"])
        self.assertEqual([e["size"] for e in x["entries"]], [5, 6])
        for row in x["entries"]:
            self.assertEqual(set(row), {"name", "flags", "size", "mtime",
                                        "ctime"})
            self.assertEqual(row["flags"], 0)
        # MOUNT --mountpoint changes the session root.
        rd = self.cli("read", "/A.TXT", extra_global=("--mountpoint", "/DIR"))
        self.assertEqual(rd["data_hex"], b"alpha".hex())

    def test_real_tnfsd_path_traversal_refused_local(self):
        escape = self.root.parent / "ESCAPE.TXT"
        cases = (
            (("stat", "/../HELLO.TXT"), "may not contain '..'"),
            (("read", "/DIR/../../HELLO.TXT"), "may not contain '..'"),
            (("write", "/../ESCAPE.TXT", "--data", "x"),
             "may not contain '..'"),
            (("write", "/DIR/..hidden", "--data", "x"),
             "may not contain '..'"),
            (("read", "HELLO.TXT"), "must be absolute"),
        )
        for argv, needle in cases:
            p = run_cli(self.port, *argv, timeout=20)
            self.assertEqual((p.returncode, p.stdout), (2, ""),
                             (argv, p.stderr))
            self.assertIn(needle, p.stderr)
            self.assertFalse(escape.exists())
            self.assertFalse((self.root / "ESCAPE.TXT").exists())
            self.assertFalse((self.root / "DIR" / "..hidden").exists())
        p = run_cli(self.port, "mount", timeout=20,
                    extra_global=("--mountpoint", "/../x"))
        self.assertEqual((p.returncode, p.stdout), (2, ""), p.stderr)
        self.assertIn("may not contain '..'", p.stderr)
        # The local guard did not disturb the real server or existing files.
        rd = self.cli("read", "/HELLO.TXT")
        self.assertEqual(rd["data_hex"], b"hello tnfs\n".hex())

    def test_real_tnfsd_write_read_append_and_errors(self):
        wr = self.cli("write", "/WRITE.TXT", "--data", "hello real\n")
        self.assertEqual(wr["schema"], "a2-tnfs-client-write-v1")
        self.assertEqual((wr["bytes"], wr["written"], wr["chunks"]),
                         (11, 11, 1))
        self.assertEqual(wr["stat"]["size"], 11)
        self.assertEqual((self.root / "WRITE.TXT").read_bytes(),
                         b"hello real\n")
        rd = self.cli("read", "/WRITE.TXT")
        self.assertEqual(rd["data_hex"], b"hello real\n".hex())

        # Default O_TRUNC replaces, O_APPEND appends.
        self.cli("write", "/WRITE.TXT", "--data", "ab")
        self.assertEqual((self.root / "WRITE.TXT").read_bytes(), b"ab")
        app_flags = t.O_WRONLY | t.O_CREAT | t.O_APPEND
        app = self.cli("write", "/WRITE.TXT", "--data", "cd",
                       "--flags", hex(app_flags))
        self.assertEqual((app["written"], app["stat"]["size"]), (2, 4))
        self.assertEqual((self.root / "WRITE.TXT").read_bytes(), b"abcd")

        # Chunked binary --data-hex and --input round-trips.
        payload = bytes(range(256)) * 2
        wb = self.cli("write", "/BIN.DAT", "--data-hex", payload.hex(),
                      "--chunk", "128")
        self.assertEqual((wb["bytes"], wb["written"], wb["chunks"]),
                         (512, 512, 4))
        self.assertEqual((self.root / "BIN.DAT").read_bytes(), payload)
        with tempfile.TemporaryDirectory(prefix="a2tnfs-client-real-in-") as td:
            src = Path(td) / "in.bin"
            raw = b"\x00real\xff" * 100
            src.write_bytes(raw)
            wi = self.cli("write", "/INPUT.DAT", "--input", str(src),
                          "--chunk", "200")
            self.assertEqual((wi["bytes"], wi["written"], wi["chunks"]),
                             (len(raw), len(raw), 3))
            self.assertEqual((self.root / "INPUT.DAT").read_bytes(), raw)
            rback = self.cli("read", "/INPUT.DAT", "--chunk", "77")
            self.assertEqual(rback["data_hex"], raw.hex())

        # Real-server status failures and local guards.
        excl_flags = t.O_WRONLY | t.O_CREAT | t.O_EXCL
        p = run_cli(self.port, "write", "/WRITE.TXT", "--data", "x",
                    "--flags", hex(excl_flags), timeout=20)
        self.assertEqual((p.returncode, p.stdout), (1, ""))
        self.assertIn("EEXIST (0x0b) on OPEN", p.stderr)
        p = run_cli(self.port, "write", "/NOFILE.REAL", "--data", "x",
                    "--flags", "2", timeout=20)
        self.assertEqual((p.returncode, p.stdout), (1, ""))
        self.assertIn("ENOENT (0x02) on OPEN", p.stderr)
        p = run_cli(self.port, "write", "/DIR", "--data", "x", timeout=20)
        self.assertEqual((p.returncode, p.stdout), (1, ""))
        self.assertIn("EISDIR (0x0d) on OPEN", p.stderr)
        p = run_cli(self.port, "write", "/X", "--data", "x",
                    "--flags", "1", timeout=20)
        self.assertEqual((p.returncode, p.stdout), (2, ""), p.stderr)
        self.assertIn("O_WRONLY or O_RDWR", p.stderr)
        self.assertEqual(self.proc.poll(), None)

    def test_real_tnfsd_checksum_umount_readdir_and_json(self):
        um = self.cli("umount")
        self.assertEqual(um["schema"], "a2-tnfs-client-umount-v1")
        self.assertEqual((um["mountpoint"], um["umounted"]), ("/", True))
        self.assertGreater(um["session"], 0)
        hello_sha = ("8aa3532f1db5c6f41309b52c106667ad"
                     "8ebfd280683b7e441dc265ac2e90b8b8")
        hello_crc = "8e29455d"
        cs = self.cli("checksum", "/HELLO.TXT",
                      "--expect-sha256", hello_sha,
                      "--expect-crc32", hello_crc)
        self.assertEqual((cs["schema"], cs["path"], cs["bytes"]),
                         ("a2-tnfs-client-checksum-v1", "/HELLO.TXT", 11))
        self.assertGreaterEqual(cs["chunks"], 1)
        self.assertEqual((cs["sha256"], cs["crc32"]),
                         (hello_sha, hello_crc))
        self.assertEqual((cs["expected_sha256"], cs["expected_crc32"],
                          cs["verified"]), (hello_sha, hello_crc, True))
        zero = self.cli("checksum", "/ZERO.DAT", "--chunk", "2")
        self.assertEqual((zero["bytes"], zero["sha256"], zero["crc32"],
                          zero["verified"]),
                         (4,
                          "c5dbae22661af6db18a1f676db82a7ef"
                          "7de46d27c3a263a872f00478b0d99fc4",
                          "87bb9695", False))
        self.assertGreaterEqual(zero["chunks"], 1)
        p = run_cli(self.port, "checksum", "/HELLO.TXT",
                    "--expect-sha256", "0" * 64, timeout=20)
        self.assertEqual((p.returncode, p.stdout), (1, ""))
        self.assertIn("checksum mismatch", p.stderr)
        self.assertEqual(self.cli("readdir", "/DIR"), self.cli("dir", "/DIR"))
        self.assertEqual(self.cli("checksum", "/HELLO.TXT",
                                  extra_global=("--json",)),
                         self.cli("checksum", "/HELLO.TXT"))
        self.assertEqual(self.proc.poll(), None)

    def test_real_tnfsd_lseek_cli_and_closedir_lifecycle(self):
        ls = self.cli("lseek", "/HELLO.TXT", "--offset", "6")
        self.assertEqual(ls["schema"], "a2-tnfs-client-lseek-v1")
        self.assertEqual((ls["path"], ls["offset"], ls["whence"],
                          ls["position"]),
                         ("/HELLO.TXT", 6, "set", 6))
        end = self.cli("lseek", "/HELLO.TXT", "--offset", "-5",
                       "--whence", "end")
        self.assertEqual((end["offset"], end["position"]), (-5, 6))
        cur = self.cli("lseek", "/HELLO.TXT", "--offset", "2",
                       "--whence", "cur")
        self.assertEqual((cur["whence"], cur["position"]), ("cur", 2))
        p = run_cli(self.port, "lseek", "/HELLO.TXT",
                    "--offset", "-12", timeout=20)
        self.assertEqual((p.returncode, p.stdout), (1, ""))
        self.assertIn("EINVAL (0x0e) on LSEEK", p.stderr)
        p = run_cli(self.port, "lseek", "/NOPE", "--offset", "0",
                    timeout=20)
        self.assertEqual((p.returncode, p.stdout), (1, ""))
        self.assertIn("ENOENT (0x02) on OPEN", p.stderr)
        with t.TnfsOracleClient("127.0.0.1", self.port, timeout=2.0) as c:
            c.mount()
            fd = c.open("/HELLO.TXT", t.O_RDONLY)
            self.assertEqual(c.lseek(fd, 1, t.SEEK_CUR), 1)
            self.assertEqual(c.read(fd, 2), b"el")
            self.assertEqual(c.lseek(fd, 0, t.SEEK_END), 11)
            self.assertEqual(c.read(fd, 1), b"")
            self.assertEqual(c.lseek(fd, -5, t.SEEK_END), 6)
            self.assertEqual(c.read_all(fd), b"tnfs\n")
            self.assertEqual(c.lseek(fd, 0, t.SEEK_SET), 0)
            c.close_file(fd)
            with self.assertRaises(t.TnfsStatusError) as cm:
                c.lseek(fd, 0, t.SEEK_SET)
            self.assertEqual(cm.exception.status, t.ERR_EBADFD)
            h = c.opendir("/DIR")
            names = []
            while True:
                name = c.readdir(h)
                if name is None:
                    break
                names.append(name)
            self.assertEqual(set(names), {".", "..", "A.TXT", "B.TXT"})
            c.closedir(h)
            with self.assertRaises(t.TnfsStatusError) as cm:
                c.readdir(h)
            self.assertEqual(cm.exception.status, t.ERR_EBADF)
            c.umount()
        self.assertEqual(self.proc.poll(), None)


    def test_real_tnfsd_new_ops_roundtrip_and_errors(self):
        # A2-2387: wire-compat proof of the new ops against pinned tnfsd.
        # The shared loopback root is mutated by other tests in arbitrary
        # order, so use unique names under it and clean up after itself.
        mk = self.cli("mkdir", "/A2387DIR")
        self.assertEqual(mk["schema"], "a2-tnfs-client-mkdir-v1")
        self.assertTrue((self.root / "A2387DIR").is_dir())
        p = run_cli(self.port, "mkdir", "/A2387DIR", timeout=20)
        self.assertEqual((p.returncode, p.stdout), (1, ""))
        self.assertIn("EEXIST (0x0b) on MKDIR", p.stderr)
        wr = self.cli("write", "/A2387DIR/NOTE.TXT", "--data", "note")
        self.assertEqual(wr["bytes"], 4)
        ch = self.cli("chmod", "/A2387DIR/NOTE.TXT", "--mode", "0600")
        self.assertEqual(ch["stat"]["mode"] & 0o777, 0o600)
        self.assertEqual(
            os.stat(self.root / "A2387DIR" / "NOTE.TXT").st_mode & 0o777,
            0o600)
        rn = self.cli("rename", "/A2387DIR/NOTE.TXT", "/A2387DIR/MOVED.TXT")
        self.assertEqual(rn["new_path"], "/A2387DIR/MOVED.TXT")
        self.assertTrue((self.root / "A2387DIR" / "MOVED.TXT").is_file())
        self.assertEqual(
            (self.root / "A2387DIR" / "MOVED.TXT").read_bytes(), b"note")
        p = run_cli(self.port, "rmdir", "/A2387DIR", timeout=20)
        self.assertEqual(p.returncode, 1)
        self.assertIn("ENOTEMPTY (0x17) on RMDIR", p.stderr)
        sz = self.cli("size")
        self.assertGreater(sz["total_bytes"], 0)
        self.assertGreater(sz["total_kib"], 0)
        fr = self.cli("free")
        self.assertGreaterEqual(fr["free_bytes"], 0)
        self.assertGreater(fr["free_kib"], 0)
        self.assertLessEqual(fr["free_bytes"], sz["total_bytes"])
        ul = self.cli("unlink", "/A2387DIR/MOVED.TXT")
        self.assertEqual(ul["schema"], "a2-tnfs-client-unlink-v1")
        self.assertFalse((self.root / "A2387DIR" / "MOVED.TXT").exists())
        p = run_cli(self.port, "unlink", "/A2387DIR", timeout=20)
        self.assertEqual(p.returncode, 1)
        self.assertIn("EISDIR", p.stderr)
        rm = self.cli("rmdir", "/A2387DIR")
        self.assertEqual(rm["schema"], "a2-tnfs-client-rmdir-v1")
        self.assertFalse((self.root / "A2387DIR").exists())
        # TELLDIR is library-level (no handle survives a one-shot CLI);
        # real tnfsd returns an opaque cookie, so only type/OK is proven.
        with t.TnfsOracleClient("127.0.0.1", self.port,
                                timeout=2.0) as c:
            c.mount()
            h = c.opendir("/")
            pos = c.telldir(h)
            self.assertIsInstance(pos, int)
            self.assertGreaterEqual(pos, 0)
            c.readdir(h)
            self.assertNotEqual(c.telldir(h), pos)
            c.closedir(h)
            with self.assertRaises(t.TnfsStatusError) as cm:
                c.telldir(h)
            self.assertEqual(cm.exception.status, t.ERR_EBADF)
            c.umount()
        self.assertEqual(self.proc.poll(), None)


class HygieneTests(unittest.TestCase):
    def test_client_stdlib_only_and_local_safety(self):
        src = TOOL.read_text(encoding="utf-8")
        tree = ast.parse(src)
        imports = set()
        for node in ast.walk(tree):
            if isinstance(node, ast.Import):
                imports.update(alias.name.split(".")[0] for alias in node.names)
            elif isinstance(node, ast.ImportFrom):
                if node.module:
                    imports.add(node.module.split(".")[0])
        self.assertEqual(imports, {
            "__future__", "argparse", "contextlib", "hashlib", "importlib",
            "json", "pathlib", "sys", "typing", "zlib",
        })
        for forbidden in ("socket", "ssl", "urllib", "http", "requests",
                          "subprocess", "ctypes", "os"):
            self.assertNotIn(forbidden, imports)
        # Client delegates defaults to the oracle's loopback/16384 constants.
        self.assertIn("oracle.DEFAULT_HOST", src)
        self.assertIn("oracle.DEFAULT_PORT", src)
        self.assertNotIn("bind((\"0.0.0.0\"", src)
        self.assertNotIn("/dev/tty", src)
        self.assertNotIn("eval(", src)
        self.assertNotIn("exec(", src)
        oracle_src = ORACLE.read_text(encoding="utf-8")
        self.assertIn('host != "127.0.0.1"', oracle_src)
        self.assertNotIn("0.0.0.0", oracle_src)

    def test_doc_and_wiring_present(self):
        self.assertTrue(DOC.is_file(), "missing design doc %s" % DOC)
        doc = DOC.read_text(encoding="utf-8")
        for needle in ("A2-2210", "A2-2245", "A2-2276", "A2-2334", "tnfsd",
                       "mount", "umount", "open", "read", "readdir", "write",
                       "lseek", "LSEEK", "dir", "stat", "checksum", "--json",
                       "in-process fake", "test-tnfs-protocol-ops", "Proven",
                       "Tested", "Trusted", "Out of Scope", "SKIP"):
            self.assertIn(needle, doc)
        wiring = WIRING.read_text(encoding="utf-8")
        self.assertIn("tools/test-a2_tnfs_client.py", wiring)
        self.assertIn("tools/test-tnfs-protocol-ops.py", wiring)
        trunk_path = ROOT / "scripts" / "test-trunk-ci.sh"
        if trunk_path.is_file():
            trunk = trunk_path.read_text(encoding="utf-8")
            self.assertIn("tools/test-a2_tnfs_client.py", trunk)
            self.assertIn("tools/test-a2_tnfs_oracle.py", trunk)
            self.assertIn("tools/test-tnfs-protocol-ops.py", trunk)
        self.assertNotIn("services", TOOL.read_text(encoding="utf-8"))


if __name__ == "__main__":
    unittest.main()
