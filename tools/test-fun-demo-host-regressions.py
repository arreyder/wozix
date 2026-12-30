#!/usr/bin/env python3
"""Deterministic HOST edge regressions for Fun & Demo tools (A2-2475).

Covers selected host references:
  * tools/mbplayd.py -- timeout overflow/bounds, --listen ASCII port policy,
    and clean CLI error envelopes for a NUL path.
  * tools/a2sql.py   -- ASCII-only SQL whitespace, bounded table reads, and
    CLI JSON errors for invalid UTF-8 stdin / huge numeric literals.
  * tools/a2lsm.py   -- unflushable recovered-WAL fail-closed validation
    (before torn-tail trimming), recovery threshold auto-flush, and UTF-8
    CLI argument error envelopes.

Pure HOST stdlib tests: no guest bytes, no MAME, no Docker, no serial/hardware
or external network. Run with:
    python3 -I -B tools/test-fun-demo-host-regressions.py
"""
from __future__ import annotations

import ast
import contextlib
import importlib.util
import io
import json
import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

sys.dont_write_bytecode = True

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
TOOL_LSM = os.path.join(HERE, "a2lsm.py")
TOOL_SQL = os.path.join(HERE, "a2sql.py")
TOOL_MB = os.path.join(HERE, "mbplayd.py")


def _load(name):
    mod_name = "_a2_2475_" + name
    spec = importlib.util.spec_from_file_location(
        mod_name, os.path.join(HERE, name + ".py"))
    mod = importlib.util.module_from_spec(spec)
    sys.modules[mod_name] = mod
    spec.loader.exec_module(mod)
    return mod


lsm = _load("a2lsm")
sql = _load("a2sql")
mb = _load("mbplayd")


class MbplaydHostEdgeTests(unittest.TestCase):
    def test_timeout_huge_int_and_huge_float_fail_closed(self):
        bad = (
            10 ** 400,
            -(10 ** 400),
            1e308,
            1e100,
            10 ** 10,
            float("inf"),
            float("-inf"),
            float("nan"),
            0,
            -0.25,
            True,
            "5",
            None,
        )
        for value in bad:
            with self.subTest(value=repr(value)):
                with self.assertRaises(ValueError):
                    mb._check_timeout(value)
                with self.assertRaises(ValueError):
                    mb.LoopbackServer(timeout=value)
                with self.assertRaises(ValueError):
                    mb.request_loopback(b"", 1, timeout=value)
        # Safe finite bounds remain accepted.
        self.assertEqual(mb._check_timeout(0.25), 0.25)
        self.assertEqual(mb._check_timeout(9223372036), 9223372036.0)
        self.assertEqual(mb._check_timeout(5), 5.0)

    def test_listen_rejects_non_ascii_digits(self):
        for value in ("127.0.0.1:\u0661", "127.0.0.1:\u00b2",
                      "127.0.0.1:\u0665"):
            with self.subTest(value=value):
                out, err = io.StringIO(), io.StringIO()
                with contextlib.redirect_stdout(out), \
                        contextlib.redirect_stderr(err):
                    rc = mb.main(["--listen", value])
                self.assertEqual(rc, 2)
                self.assertEqual(out.getvalue(), "")
                self.assertIn("mbplayd:", err.getvalue())
                self.assertNotIn("Traceback", err.getvalue())
        self.assertEqual(mb._parse_listen("127.0.0.1:0"), ("127.0.0.1", 0))
        self.assertEqual(mb._parse_listen("::1:0"), ("::1", 0))

    def test_cli_nul_path_text_and_json_errors_are_clean(self):
        out, err = io.StringIO(), io.StringIO()
        with contextlib.redirect_stdout(out), \
                contextlib.redirect_stderr(err):
            rc = mb.main(["\x00"])
        self.assertEqual(rc, 2)
        self.assertEqual(out.getvalue(), "")
        self.assertTrue(err.getvalue().startswith("mbplayd: "))
        self.assertNotIn("Traceback", err.getvalue())

        out, err = io.StringIO(), io.StringIO()
        with contextlib.redirect_stdout(out), \
                contextlib.redirect_stderr(err):
            rc = mb.main(["--json", "\x00"])
        self.assertEqual(rc, 2)
        self.assertEqual(out.getvalue(), "")
        doc = json.loads(err.getvalue())
        self.assertEqual(doc["status"], "error")
        self.assertIn("null", doc["error"])
        self.assertNotIn("Traceback", err.getvalue())


class A2SqlHostEdgeTests(unittest.TestCase):
    def test_ascii_whitespace_accepted_and_non_ascii_rejected(self):
        with tempfile.TemporaryDirectory(prefix="a2-2475-sql-ws-") as tmp:
            db = sql.Database(tmp)
            for ws in ("\u00a0", "\u2003", "\u2028", "\u0085", "\u3000",
                       "\x1c"):
                with self.subTest(ws=repr(ws)):
                    with self.assertRaises(sql.SqlError):
                        db.execute("CREATE" + ws + "TABLE BAD (A INT)")
                    with self.assertRaises(sql.SqlError):
                        db.execute(ws + "CREATE TABLE BAD2 (A INT)")
            self.assertEqual(os.listdir(tmp), [])
            self.assertIsNone(db.execute(
                "CREATE\tTABLE T\r\n(\nA\fINT\v)"))
            self.assertEqual(os.listdir(tmp), ["T.a2sql"])
            self.assertEqual(
                db.execute("SELECT * FROM T").columns, ("A",))

    def test_bounded_table_read_rejects_oversize_file(self):
        with tempfile.TemporaryDirectory(prefix="a2-2475-sql-big-") as tmp:
            db = sql.Database(tmp)
            db.execute("CREATE TABLE T (A INT)")
            path = Path(tmp) / "T.a2sql"
            original = path.read_bytes()
            with open(path, "wb") as handle:
                handle.truncate(sql.MAX_FILE_BYTES + 1)
            with self.assertRaises(sql.SqlError) as cm:
                db.execute("SELECT * FROM T")
            self.assertIn("exceeds 65536", str(cm.exception))
            self.assertEqual(path.stat().st_size, sql.MAX_FILE_BYTES + 1)
            path.write_bytes(original)
            self.assertEqual(db.execute("SELECT * FROM T").columns, ("A",))

    def test_cli_invalid_utf8_stdin_json_error(self):
        with tempfile.TemporaryDirectory(prefix="a2-2475-sql-utf8-") as tmp:
            res = subprocess.run(
                [sys.executable, "-I", "-B", TOOL_SQL, "--json", "-d", tmp],
                input=b"\xff", capture_output=True, timeout=20)
            self.assertEqual(res.returncode, 2)
            self.assertEqual(res.stdout, b"")
            doc = json.loads(res.stderr.decode("utf-8"))
            self.assertIn("error", doc)
            self.assertNotIn(b"Traceback", res.stderr)
            self.assertEqual(os.listdir(tmp), [])

    def test_cli_huge_numeric_literal_json_error(self):
        with tempfile.TemporaryDirectory(prefix="a2-2475-sql-biglit-") as tmp:
            payload = b"CREATE TABLE T (A TEXT(" + b"9" * 5000 + b"))"
            res = subprocess.run(
                [sys.executable, "-I", "-B", TOOL_SQL, "--json", "-d", tmp],
                input=payload, capture_output=True, timeout=20)
            self.assertEqual(res.returncode, 2)
            self.assertEqual(res.stdout, b"")
            doc = json.loads(res.stderr.decode("utf-8"))
            self.assertIn("error", doc)
            self.assertNotIn(b"Traceback", res.stderr)
            self.assertEqual(os.listdir(tmp), [])


class A2LsmHostEdgeTests(unittest.TestCase):
    MAX_RECORDS = 381  # 381 * 172-byte max frames = 65532 bytes

    def _max_wal(self):
        frames = []
        for i in range(self.MAX_RECORDS):
            key = ("%032d" % i).encode("ascii")
            frames.append(lsm.encode_wal_record(
                lsm.WalRecord(i + 1, key, b"v" * 128)))
        return b"".join(frames)

    def test_recovered_wal_unflushable_memtable_fails_before_trim(self):
        raw = self._max_wal()
        self.assertEqual(len(raw), 65532)
        self.assertLessEqual(len(raw), lsm.MAX_WAL_BYTES)
        for tail in (b"", b"tail"):
            with self.subTest(tail=tail):
                files = lsm.MemoryFS()
                files.write("wal.log", raw + tail)
                with self.assertRaises(lsm.LsmError) as cm:
                    lsm.LsmStore(files)
                self.assertIn("cannot fit one SSTable", str(cm.exception))
                self.assertEqual(files.read("wal.log"), raw + tail)
                self.assertEqual(files.listdir(), ["wal.log"])

    def test_recovery_threshold_still_flushes_on_next_put(self):
        files = lsm.MemoryFS()
        frames = []
        for i in range(lsm.MEMTABLE_MAX_ENTRIES):
            frames.append(lsm.encode_wal_record(lsm.WalRecord(
                i + 1, ("k%03d" % i).encode("ascii"), b"v")))
        files.write("wal.log", b"".join(frames))
        store = lsm.LsmStore(files)
        stats = store.stats()
        self.assertEqual(stats["memtable_entries"],
                         lsm.MEMTABLE_MAX_ENTRIES)
        self.assertEqual(stats["sstables"], 0)
        store.put(b"extra", b"1")
        stats = store.stats()
        self.assertEqual(stats["memtable_entries"], 0)
        self.assertEqual(stats["sstables"], 1)
        self.assertIsNone(files.read("wal.log"))
        self.assertEqual(store.get(b"extra"), b"1")
        self.assertEqual(lsm.LsmStore(files.clone()).get(b"k063"), b"v")

    def test_cli_invalid_utf8_arguments_fail_closed(self):
        with tempfile.TemporaryDirectory(prefix="a2-2475-lsm-utf8-") as tmp:
            store_dir = os.path.join(tmp, "store")
            bad = b"\xff".decode("utf-8", "surrogateescape")
            cases = (
                ("put", bad, "v"),
                ("get", bad),
                ("del", bad),
                ("scan", bad),
                ("scan", "a", bad),
            )
            for args in cases:
                with self.subTest(args=args):
                    res = subprocess.run(
                        [sys.executable, "-I", "-B", TOOL_LSM, "--json",
                         "--dir", store_dir, *args],
                        capture_output=True, timeout=20)
                    self.assertEqual(res.returncode, 2)
                    self.assertEqual(res.stdout, b"")
                    self.assertEqual(
                        json.loads(res.stderr.decode("utf-8")),
                        {"error": "CLI argument is not valid UTF-8 text"})
            self.assertEqual(os.listdir(store_dir), [])

    def test_cli_empty_value_and_scan_boundaries(self):
        with tempfile.TemporaryDirectory(prefix="a2-2475-lsm-cli-") as tmp:
            store_dir = os.path.join(tmp, "store")

            def run(*args, json_mode=True):
                cmd = [sys.executable, "-I", "-B", TOOL_LSM]
                if json_mode:
                    cmd.append("--json")
                cmd += ["--dir", store_dir, *args]
                return subprocess.run(cmd, capture_output=True, timeout=20)

            res = run("put", "a", "")
            self.assertEqual(res.returncode, 0, res.stderr)
            res = run("get", "a", json_mode=False)
            self.assertEqual((res.returncode, res.stdout, res.stderr),
                             (0, b"", b""))
            res = run("scan", "a", "a")
            self.assertEqual(json.loads(res.stdout.decode("utf-8")),
                             {"entries": []})
            res = run("scan", "a", "b")
            self.assertEqual(json.loads(res.stdout.decode("utf-8")),
                             {"entries": [["61", ""]]})


class HygieneAndWiringTests(unittest.TestCase):
    def test_sources_are_stdlib_only_and_host_safe(self):
        allowed = {
            "test-fun-demo-host-regressions.py": {
                "__future__", "ast", "contextlib", "importlib", "io", "json",
                "os", "pathlib", "subprocess", "sys", "tempfile", "unittest",
            },
            "a2lsm.py": {
                "__future__", "argparse", "dataclasses", "json", "os", "re",
                "struct", "sys", "typing", "zlib",
            },
            "a2sql.py": {
                "__future__", "argparse", "dataclasses", "json", "os",
                "pathlib", "re", "struct", "sys",
            },
            "mbplayd.py": {
                "__future__", "argparse", "dataclasses", "hashlib",
                "ipaddress", "json", "math", "socket", "struct", "sys",
            },
        }
        for name, expected in allowed.items():
            path = Path(HERE) / name
            tree = ast.parse(path.read_text(encoding="utf-8"), str(path))
            imports = set()
            for node in ast.walk(tree):
                if isinstance(node, ast.Import):
                    imports.update(alias.name.split(".")[0]
                                   for alias in node.names)
                elif isinstance(node, ast.ImportFrom) and node.module:
                    imports.add(node.module.split(".")[0])
            self.assertEqual(imports, expected, name)
        for name in ("a2lsm.py", "a2sql.py", "mbplayd.py"):
            src = (Path(HERE) / name).read_text(encoding="utf-8")
            for token in ("/dev/tty", "import requests", "import urllib",
                          "eval(", "exec("):
                self.assertNotIn(token, src, name + ": " + token)
            if name != "mbplayd.py":
                self.assertNotIn("import socket", src, name)

    def test_wiring_and_docs_include_a2_2475(self):
        host_scripts = (Path(ROOT) / "scripts/test-host-scripts.sh").read_text(
            encoding="utf-8")
        self.assertIn("A2-2475", host_scripts)
        self.assertIn(
            'python3 -I -B "$REPO_ROOT/tools/test-fun-demo-host-regressions.py"',
            host_scripts)
        trunk_path = Path(ROOT) / "scripts/test-trunk-ci.sh"
        if trunk_path.is_file():
            trunk_ci = trunk_path.read_text(encoding="utf-8")
            self.assertIn("A2-2475", trunk_ci)
            self.assertIn(
                "run python3 -I -B tools/test-fun-demo-host-regressions.py",
                trunk_ci)
        for doc in ("a2lsm.md", "a2sql.md", "mbplayd.md"):
            text = (Path(ROOT) / "docs/architecture" / doc).read_text(
                encoding="utf-8")
            self.assertIn("A2-2475", text, doc)
            self.assertIn("test-fun-demo-host-regressions.py", text, doc)


if __name__ == "__main__":
    unittest.main(verbosity=2)
