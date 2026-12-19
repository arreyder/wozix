#!/usr/bin/env python3
"""HOST unit tests for scripts/gen-contend-taps.py (A2-622, A2-621 NIT 1).

Pins the missing-image contract: by default the header sha256 is '?' with a
stderr warning and exit 0; --require-image exits 2 and writes nothing; a
present image yields its real sha256. Uses the patched build's listing (copied
into a temp dir without its image) and skips if that build is absent.
"""
import hashlib
import os
import pathlib
import shutil
import subprocess
import sys
import tempfile
import unittest

HERE = pathlib.Path(__file__).resolve().parent
SCRIPT = HERE / "gen-contend-taps.py"
BUILD = HERE.parent / "third_party/src/maux-patched/build"
LST = BUILD / "MAUXPLAY.SYSTEM_Output.txt"
IMG = BUILD / "MAUXPLAY.SYSTEM"


def run(*args):
    return subprocess.run([sys.executable, "-B", str(SCRIPT), *args],
                          capture_output=True, text=True)


@unittest.skipUnless(LST.is_file() and IMG.is_file(), "needs os/maux/build.sh patched")
class TestGenContendTaps(unittest.TestCase):
    def setUp(self):
        self.d = pathlib.Path(tempfile.mkdtemp())
        self.lst = self.d / LST.name
        shutil.copy(LST, self.lst)          # no MAUXPLAY.SYSTEM beside it

    def tearDown(self):
        shutil.rmtree(self.d)

    def test_missing_image_default_marks_question(self):
        r = run(str(self.lst))
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertRegex(r.stdout, r"# Flat image sha256 \(.*\): \?\n")
        self.assertIn("no flat image", r.stderr)
        self.assertIn("A2_TIMELINE=", r.stdout)

    def test_missing_image_require_fails_closed(self):
        r = run(str(self.lst), "--require-image")
        self.assertEqual(r.returncode, 2)
        self.assertEqual(r.stdout, "")
        self.assertIn("--require-image", r.stderr)

    def test_present_image_real_sha(self):
        want = hashlib.sha256(IMG.read_bytes()).hexdigest()
        r = run(str(self.lst), "--image", str(IMG), "--require-image")
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn(f"): {want}\n", r.stdout)
        self.assertNotRegex(r.stdout, r"sha256 \(.*\): \?")

    def test_default_listing_matches_committed_env(self):
        r = run("--require-image")
        self.assertEqual(r.returncode, 0, r.stderr)
        body = [l for l in r.stdout.splitlines() if not l.startswith("#")]
        env = HERE.parent / "tests/contend_spawn/taps-a2-622-p19.env"
        if env.is_file():
            want = [l for l in env.read_text().splitlines() if not l.startswith("#")]
            self.assertEqual(body, want)


if __name__ == "__main__":
    unittest.main()
