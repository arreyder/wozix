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
        tnfsd = os.environ.get("A2_TNFSD") or str(
            ROOT / "toolchains" / ".install" / "bin" / "tnfsd")
        if not (os.path.isfile(tnfsd) and os.access(tnfsd, os.X_OK)):
            raise AssertionError(
                "pinned tnfsd not found/executable at %s; run "
                "scripts/bootstrap.sh tnfsd (a missing tnfsd is a failure, "
                "not a skip)" % tnfsd)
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
        cls.log_file = cls.log_path.open("wb")
        cls.port = _free_udp_port()
        cls.proc = subprocess.Popen(
            [tnfsd, "-b", "127.0.0.1", "-p", str(cls.port), "-r", str(root)],
            stdout=cls.log_file, stderr=subprocess.STDOUT,
            cwd=str(ROOT))
        # Wait until the server answers a mount probe.
        ready = False
        deadline = time.monotonic() + 5.0
        last_err = None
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
        if not ready:
            cls._stop_proc()
            try:
                log = cls.log_path.read_text(encoding="utf-8", errors="replace")
            except OSError:
                log = "<no log>"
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
            "__future__", "argparse", "contextlib", "importlib", "json",
            "pathlib", "sys", "typing",
        })
        for forbidden in ("socket", "ssl", "urllib", "http", "requests",
                          "subprocess", "hashlib", "ctypes", "os"):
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
        for needle in ("A2-2210", "tnfsd", "mount", "open", "read", "dir",
                       "stat", "in-process fake", "Proven", "Tested",
                       "Trusted", "Out of Scope", "SKIP"):
            self.assertIn(needle, doc)
        self.assertIn("tools/test-a2_tnfs_client.py",
                      WIRING.read_text(encoding="utf-8"))
        self.assertNotIn("services", TOOL.read_text(encoding="utf-8"))


if __name__ == "__main__":
    unittest.main()
