#!/usr/bin/env python3
"""HOST unit tests for scripts/check-kernel-budget.py (A2-493).

Covers the default boundary check and the opt-in --check-kledger hook (present
checker passing/failing, and absent checker skipping cleanly) against a
synthetic patched-maux tree, so no third_party checkout is needed.
"""
import os
import pathlib
import subprocess
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
SCRIPT = os.path.join(HERE, "check-kernel-budget.py")
HOLD = 0xA7E8


def mkpatched(d, *, size, hold=HOLD, kledger_rc=None, nm=True):
    d = pathlib.Path(d)
    (d / "build").mkdir(parents=True, exist_ok=True)
    (d / "build" / "MAUXPLAY.SYSTEM").write_bytes(b"\x00" * size)
    (d / "build" / "MAUXPLAY.SYSTEM_Output.txt").write_text(f"|   PT_HOLD equ ${hold:04X}\n")
    if kledger_rc is not None:
        (d / "scripts").mkdir(exist_ok=True)
        (d / "scripts" / "check_kledger.py").write_text(
            f"import sys\nprint('kledger ran')\nsys.exit({kledger_rc})\n")
        if nm:   # A2-612 N3: the teeth sub-check needs the NM image + listing
            (d / "build" / "MAUXNM.SYSTEM").write_bytes(b"\x00" * 8)
            (d / "build" / "MAUXNM.SYSTEM_Output.txt").write_text("| nm\n")


def run(*args):
    return subprocess.run([sys.executable, "-B", SCRIPT, *args],
                          capture_output=True, text=True)


class TestKernelBudget(unittest.TestCase):
    def test_within_budget_passes(self):
        with tempfile.TemporaryDirectory() as d:
            mkpatched(d, size=0x8000)  # end $A000 <= $A7E8
            r = run(d)
            self.assertEqual(r.returncode, 0, r.stderr)
            self.assertIn("bytes free", r.stdout)

    def test_over_budget_fails(self):
        with tempfile.TemporaryDirectory() as d:
            mkpatched(d, size=0x8800)  # end $A800 > $A7E8
            r = run(d)
            self.assertEqual(r.returncode, 1, r.stderr)

    def test_missing_pt_hold_fails(self):
        with tempfile.TemporaryDirectory() as d:
            mkpatched(d, size=0x8000)
            (pathlib.Path(d) / "build" / "MAUXPLAY.SYSTEM_Output.txt").write_text("no ledger here\n")
            r = run(d)
            self.assertNotEqual(r.returncode, 0)
            self.assertIn("PT_HOLD not found", (r.stdout + r.stderr))

    def test_check_kledger_absent_skips(self):
        with tempfile.TemporaryDirectory() as d:
            mkpatched(d, size=0x8000)  # no kledger script
            r = run(d, "--check-kledger")
            self.assertEqual(r.returncode, 0, r.stderr)
            self.assertIn("not present; skipped", r.stdout)

    def test_check_kledger_present_passes(self):
        with tempfile.TemporaryDirectory() as d:
            mkpatched(d, size=0x8000, kledger_rc=0)
            r = run(d, "--check-kledger")
            self.assertEqual(r.returncode, 0, r.stderr)
            self.assertIn("kledger ran", r.stdout)

    def test_check_kledger_prereq_missing_names_prereq(self):
        # A2-612 N3: no MAUXNM.SYSTEM is NOT a stale table. The message must
        # name the missing prerequisite and must not claim staleness.
        with tempfile.TemporaryDirectory() as d:
            mkpatched(d, size=0x8000, kledger_rc=0, nm=False)
            r = run(d, "--check-kledger")
            self.assertEqual(r.returncode, 1, r.stdout)
            self.assertIn("MAUXNM.SYSTEM", r.stderr)
            self.assertIn("NOT checked", r.stderr)
            self.assertNotIn("is stale", r.stderr)
            self.assertNotIn("kledger ran", r.stdout)

    def test_check_kledger_present_stale_fails(self):
        with tempfile.TemporaryDirectory() as d:
            mkpatched(d, size=0x8000, kledger_rc=1)
            r = run(d, "--check-kledger")
            self.assertEqual(r.returncode, 1, r.stdout)
            self.assertIn("stale", r.stderr)

    def test_default_is_fast_and_ignores_kledger(self):
        # A failing kledger script must not run without the flag.
        with tempfile.TemporaryDirectory() as d:
            mkpatched(d, size=0x8000, kledger_rc=1)
            r = run(d)
            self.assertEqual(r.returncode, 0, r.stderr)
            self.assertNotIn("kledger ran", r.stdout)


if __name__ == "__main__":
    unittest.main(verbosity=2)
