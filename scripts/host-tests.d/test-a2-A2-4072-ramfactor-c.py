#!/usr/bin/env python3
# a2-host-only: yes
"""A2-4072 HOST gate for GH #81 RamFactor C Slice 1 (cache-policy evaluator).

Compiles tools/rf8m_cache_eval.c and tests/host/test_rf8m_cache_eval.c plain
(-O2 -Werror) and under ASan+UBSan, runs the unit + fault-injection suite in
both, replays the full 4-budget x 4-policy x 6-workload matrix, checks
invariants (0 stale reads, disabled = 0 RamFactor activity, exec-only never
loses cycles, determinism) and that the research doc carries the measured
summary rows verbatim. Zero build/ dependency; scratch lives in a temporary
directory that is removed on exit.

Usage: python3 -I -B scripts/host-tests.d/test-a2-A2-4072-ramfactor-c.py
"""
import os
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

sys.dont_write_bytecode = True
ROOT = Path(__file__).resolve().parents[2]
TOOL = ROOT / "tools/rf8m_cache_eval.c"
TEST = ROOT / "tests/host/test_rf8m_cache_eval.c"
DOC = ROOT / "docs/research/ramfactor-c-cache-evaluation.md"
CC = os.environ.get("CC") or shutil.which("cc") or "gcc"
BASE = ["-std=c99", "-Wall", "-Wextra", "-Werror", "-pedantic"]
SAN = ["-O1", "-g", "-fsanitize=address,undefined", "-fno-sanitize-recover=all"]
POLICIES = ["disabled", "exec-only", "clean-block-only", "combined"]
BUDGETS = ["256 KiB", "1 MiB", "4 MiB", "7.99 MiB"]
WORKLOADS = ["shell-spawn", "ls-/bin", "ls-al-/", "du-/bin", "find", "concurrent"]


def run(cmd, cwd, timeout=180):
    p = subprocess.run(cmd, cwd=cwd, capture_output=True, text=True, timeout=timeout)
    return p.returncode, p.stdout[:1 << 20], p.stderr[:1 << 20]


class RamFactorCGate(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory(prefix="a2-4072-")
        cls.d = Path(cls.tmp.name)
        env_ok = {}
        for name, flags, src in (("eval", ["-O2"], TOOL), ("eval_san", SAN, TOOL),
                                 ("test", ["-O2"], TEST), ("test_san", SAN, TEST)):
            rc, out, err = run([CC] + BASE + flags + [str(src), "-o", str(cls.d / name)], cls.d)
            env_ok[name] = (rc, err)
        cls.builds = env_ok

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def test_builds_clean(self):
        for name, (rc, err) in self.builds.items():
            self.assertEqual(rc, 0, f"{name}: {err}")

    def _suite(self, name):
        rc, out, err = run([str(self.d / name)], self.d)
        self.assertEqual(rc, 0, out + err)
        self.assertRegex(out, r"^PASS \d+/\d+ checks")
        self.assertNotIn("runtime error", err)
        return out

    def test_unit_plain(self):
        self._suite("test")

    def test_unit_asan_ubsan(self):
        self._suite("test_san")

    def _matrix(self, name):
        rc, out, err = run([str(self.d / name), "--full"], self.d)
        self.assertEqual(rc, 0, err)
        rows = {}
        for line in out.splitlines()[2:]:
            cells = [c.strip() for c in line.strip().strip("|").split("|")]
            self.assertEqual(len(cells), 15, line)
            rows[(cells[0], cells[1], cells[2])] = [int(x) for x in cells[3:]]
        return out, rows

    def test_matrix_invariants_and_determinism(self):
        out, rows = self._matrix("eval")
        out_san, _ = self._matrix("eval_san")
        self.assertEqual(out, out_san)
        self.assertEqual(len(rows), 4 * 4 * 7)
        for b in BUDGETS:
            for p in POLICIES:
                for w in WORKLOADS + ["ALL"]:
                    r = rows[(b, p, w)]
                    self.assertEqual(r[-1], 0, f"stale reads {b} {p} {w}")
                    if p == "disabled":
                        self.assertEqual(r[0] + r[5] + r[6] + r[8], 0)
                    if p == "exec-only" and w == "ALL":
                        self.assertGreater(r[8], 0, f"exec-only lost cycles {b}")
        # 4 MiB unified block cache must beat exec-only overall once bulk fits
        self.assertGreater(rows[("4 MiB", "clean-block-only", "ALL")][8],
                           rows[("4 MiB", "exec-only", "ALL")][8])

    def test_doc_carries_measured_summary(self):
        rc, out, err = run([str(self.d / "eval")], self.d)
        self.assertEqual(rc, 0, err)
        doc = DOC.read_text()
        for line in out.splitlines():
            self.assertIn(line.strip(), doc, "doc summary table out of date")
        for word in ("go/no-go", "Proven", "Trusted", "drop-at-boot", "16384"):
            self.assertIn(word, doc)

    def test_dropin_hygiene(self):
        src = Path(__file__).read_text()
        self.assertIn("# a2-host-only: yes", src.splitlines()[1])
        self.assertNotIn("build/", "".join(p.read_text() for p in (TOOL, TEST)))


if __name__ == "__main__":
    unittest.main(verbosity=1)
