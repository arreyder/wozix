#!/usr/bin/env python3
"""CLI error-path regressions for the Forth/Lisp/Zork HOST references.

Added under A2-2486 (P2-HOST-BACKLOG-FEATURES). The base suites
(test-a2forth.py / test-a2lisp.py / test-a2zm.py) cover interpreter
semantics; this suite pins the fail-closed CLI contract probed there:
missing/directory/binary inputs, malformed manifests and stories, and
out-of-range limits must exit nonzero with a clean message (JSON object
on stderr in JSON modes, ``tool:`` prefix otherwise) and never a Python
traceback. The a2lisp/a2zm JSON-error behaviour was hardened in the
same change (surrogate-escaped stdin previously leaked ``\\udcXX``
escapes into JSON; a2zm --json/--validate errors were plain text).

Run directly: ``python3 -I -B tools/test-a2forth-lisp-zork-regressions.py``.
Pure HOST: subprocess only, no sockets, devices, or emulators.
"""
import json
import os
import subprocess
import sys
import tempfile
import unittest

TOOLS = os.path.dirname(os.path.abspath(__file__))
FORTH = os.path.join(TOOLS, "a2forth.py")
LISP = os.path.join(TOOLS, "a2lisp.py")
ZM = os.path.join(TOOLS, "a2zm.py")
PY = sys.executable


def run(tool, *args, data=None):
    return subprocess.run([PY, "-I", "-B", tool, *args], input=data,
                          capture_output=True, timeout=30)


def err_text(res):
    # stderr must be strict UTF-8 (no surrogate escapes) in every mode.
    return res.stderr.decode("utf-8")


class CleanFailureMixin:
    def assert_clean(self, res, rc):
        self.assertEqual(res.returncode, rc, err_text(res))
        self.assertNotIn("Traceback", err_text(res))
        self.assertNotIn("\\udc", err_text(res))


class ForthCliTests(CleanFailureMixin, unittest.TestCase):
    def test_missing_and_directory_source(self):
        self.assert_clean(run(FORTH, "/nonexistent.fs"), 2)
        self.assert_clean(run(FORTH, TOOLS), 2)

    def test_limit_validation(self):
        for args in (("--max-steps", "0"), ("--max-steps", "abc"),
                     ("--max-depth", "9999"), ("--timeout", "0"),
                     ("--timeout", "9999")):
            with self.subTest(args=args):
                self.assert_clean(run(FORTH, *args, "-e", "1 ."), 2)

    def test_script_manifest_validation(self):
        with tempfile.TemporaryDirectory(prefix="a2forth-reg-") as tmp:
            self.assert_clean(
                run(FORTH, "--script", os.path.join(tmp, "no.json")), 2)
            bad = os.path.join(tmp, "bad.json")
            with open(bad, "w", encoding="utf-8") as fh:
                fh.write("not json")
            self.assert_clean(run(FORTH, "--script", bad), 2)
            bad = os.path.join(tmp, "key.json")
            with open(bad, "w", encoding="utf-8") as fh:
                fh.write('{"bad":1}')
            self.assert_clean(run(FORTH, "--script", bad), 2)
            bad = os.path.join(tmp, "case.json")
            with open(bad, "w", encoding="utf-8") as fh:
                fh.write('{"schema":"a2forth-script-v1",'
                         '"cases":[{"name":"x"}]}')
            self.assert_clean(run(FORTH, "--script", bad), 2)

    def test_binary_stdin_and_json_eval_error(self):
        res = run(FORTH, "-", data=b"\xff\xfe\x00bad")
        self.assert_clean(res, 2)
        self.assertIn("not valid UTF-8", err_text(res))
        res = run(FORTH, "--json", "-e", "NOSUCHWORD")
        self.assert_clean(res, 1)
        doc = json.loads(res.stdout.decode("utf-8"))
        self.assertIn("undefined word", doc["error"])


class LispCliTests(CleanFailureMixin, unittest.TestCase):
    def test_binary_stdin_is_clean_json_error(self):
        res = run(LISP, "--json", data=b"\xff\xfe\x00bad")
        self.assert_clean(res, 2)
        doc = json.loads(err_text(res))
        self.assertIn("not valid UTF-8", doc["error"])

    def test_reader_and_arithmetic_errors(self):
        for prog in ("(+ 1", ")((", "(/ 1 0)"):
            with self.subTest(prog=prog):
                res = run(LISP, "--json", prog)
                self.assert_clean(res, 2)
                json.loads(err_text(res))
        res = run(LISP, "(/ 1 0)")
        self.assert_clean(res, 2)
        self.assertTrue(err_text(res).startswith("a2lisp:"))

    def test_deep_nesting_and_empty_input(self):
        deep = ("(" * 5000 + "1" + ")" * 5000).encode("utf-8")
        res = run(LISP, "--json", data=deep)
        self.assert_clean(res, 2)
        self.assertIn("nesting", json.loads(err_text(res))["error"])
        res = run(LISP, "--json", data=b"")
        self.assertEqual(res.returncode, 0, err_text(res))
        self.assertEqual(json.loads(res.stdout.decode("utf-8"))["result"],
                         "NIL")


class ZmCliTests(CleanFailureMixin, unittest.TestCase):
    def _story(self, tmp, name, data):
        path = os.path.join(tmp, name)
        with open(path, "wb") as fh:
            fh.write(data)
        return path

    def test_json_mode_errors_are_json(self):
        with tempfile.TemporaryDirectory(prefix="a2zm-reg-") as tmp:
            missing = os.path.join(tmp, "no.z3")
            res = run(ZM, "--json", missing)
            self.assert_clean(res, 2)
            doc = json.loads(err_text(res))
            self.assertEqual(doc["status"], "error")
            res = run(ZM, "--validate", missing)
            self.assert_clean(res, 2)
            self.assertEqual(json.loads(err_text(res))["status"], "error")

            short = self._story(tmp, "short.z3", b"\x03garbage")
            res = run(ZM, "--json", short)
            self.assert_clean(res, 1)
            self.assertIn("header", json.loads(err_text(res))["error"])

            v5 = self._story(tmp, "v5.z3", bytes([5]) + bytes(63))
            res = run(ZM, "--validate", v5)
            self.assert_clean(res, 1)
            self.assertIn("version", json.loads(err_text(res))["error"])

            res = run(ZM, "--json", "--input-file",
                      os.path.join(tmp, "no.txt"), short)
            self.assert_clean(res, 2)
            json.loads(err_text(res))

    def test_plain_mode_and_arg_validation_unchanged(self):
        with tempfile.TemporaryDirectory(prefix="a2zm-reg-") as tmp:
            res = run(ZM, os.path.join(tmp, "no.z3"))
            self.assert_clean(res, 2)
            self.assertTrue(err_text(res).startswith("a2zm:"))
            res = run(ZM, tmp)
            self.assert_clean(res, 2)
            for args in (("--max-steps", "0"), ("--max-steps", "-1"),
                         ("--seed", "abc")):
                with self.subTest(args=args):
                    self.assert_clean(run(ZM, *args, "no.z3"), 2)


if __name__ == "__main__":
    unittest.main(verbosity=2)
