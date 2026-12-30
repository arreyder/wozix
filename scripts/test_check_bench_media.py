#!/usr/bin/env python3
"""HOST tests for check-bench-media.py (public synthetic subset).

Generated synthetic pins, profiles, firmware dirs and disk blobs
replace the private release-pin/machine/image fixtures; the
slot-2 NMOS firmware pin itself needs private firmware bytes and
is covered only by its missing-file failure mode.
"""
import importlib.util
import json
import os
import subprocess
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
# Repo root derived from this file's location so the suite runs from any
# checkout; A2LAB_ROOT pins it elsewhere when needed (e.g. testing an
# installed tree). A2LAB_INTEG points at a checkout with built release
# images (defaults to this repo); A2LAB_A327 points at the frozen a2-327
# checkout (no default: tests needing it skip with a clear message).
ROOT = os.environ.get("A2LAB_ROOT", os.path.dirname(HERE))
INTEG = os.environ.get("A2LAB_INTEG", ROOT)
RC7 = os.environ.get("A2LAB_RC7", os.environ.get("A2LAB_INTEG", ""))
A327 = os.environ.get("A2LAB_A327", "")
INPUTS = ""  # synthetic public pins are generated per-test in setUp


INPUTS_RC7 = ""  # synthetic public pins are generated per-test in setUp
FW = os.path.join(ROOT, "build/bin/firmware")

spec = importlib.util.spec_from_file_location("check_bench_media", os.path.join(HERE, "check-bench-media.py"))
cbm = importlib.util.module_from_spec(spec)
sys.modules[spec.name] = cbm
spec.loader.exec_module(cbm)

sys.path.insert(0, HERE)
import machine_profile as mp  # noqa: E402

# Public synthetic subset: machine profiles are generated with _profile().


def _profile(slots):
    d = tempfile.mkdtemp()
    p = os.path.join(d, "p.json")
    with open(p, "w") as f:
        json.dump({"slots": slots}, f)
    return p


def _fw_dir(slot):
    d = tempfile.mkdtemp()
    for n in cbm.fw_names(slot):
        with open(os.path.join(d, n), "wb") as f:
            f.write(b"x")
    return d


def _a327_disk(name):
    """Path under A2LAB_A327/build/disks, or '' when A2LAB_A327 is unset
    (os.path.join('', 'build/disks', name) would otherwise resolve to CWD's
    post-RC6 build/disks/<name> on any built checkout)."""
    return os.path.join(A327, "build", "disks", name) if A327 else ""


def _needs_image(path, what):
    """Return path, or skip when the checkout under test has no such image.

    Frozen release binaries live outside the repo (a2-327) or in build/
    output (this repo or A2LAB_INTEG); tests that must read real bytes use
    this gate instead of a hard-coded absolute path.
    """
    if not path or not os.path.isfile(path):
        raise unittest.SkipTest(f"needs {what}; set A2LAB_INTEG/A2LAB_A327 or build it: {path}")
    return path


def _needs_file(path, what):
    """Return path, or skip when an expected repo file is absent here."""
    if not os.path.isfile(path):
        raise unittest.SkipTest(f"needs {what}: {path}")
    return path


class TestMachineProfile(unittest.TestCase):
    def test_owner_and_bench_resolve_slot2(self):
        self.assertEqual(mp.resolve_ssc_slot(_profile({"2": "ssc"})), 2)
        self.assertEqual(mp.resolve_ssc_slot(_profile({"2": "ssc", "5": "printer"})), 2)

    def test_slot3_inferred(self):
        self.assertEqual(mp.resolve_ssc_slot(_profile({"3": "ssc"})), 3)

    def test_missing_and_multi_fail_closed(self):
        for slots in ({}, {"2": "ssc", "5": "ssc"}, {"1": "printer"}):
            with self.assertRaises(mp.ProfileError):
                mp.resolve_ssc_slot(_profile(slots))

    def test_explicit_override_precedence(self):
        self.assertEqual(mp.resolve_ssc_slot(_profile({"2": "ssc"}), 5), 5)
        self.assertEqual(mp.resolve_ssc_slot(_profile({"2": "ssc", "5": "ssc"}), 1), 1)
        with self.assertRaises(mp.ProfileError):
            mp.resolve_ssc_slot(_profile({"2": "ssc"}), 9)

    def test_cli(self):
        r = subprocess.run([sys.executable, os.path.join(HERE, "machine-ssc-slot.py"), _profile({"2": "ssc"})],
                           capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(r.stdout.strip(), "2")
        r = subprocess.run([sys.executable, os.path.join(HERE, "machine-ssc-slot.py"), _profile({})],
                           capture_output=True, text=True)
        self.assertEqual(r.returncode, 2)

    def test_check_bench_media_slot_selection(self):
        import contextlib, io
        fw = _fw_dir(3)
        prof = _profile({"3": "ssc"})
        buf = io.StringIO()
        with contextlib.redirect_stdout(buf):
            rc = cbm.main(["--machine-profile", prof, "--check-slot2-fw", fw])
        self.assertEqual(rc, 0, buf.getvalue())
        self.assertIn("slot 3", buf.getvalue())
        buf = io.StringIO()
        with contextlib.redirect_stdout(buf):
            rc = cbm.main(["--ssc-slot", "3", "--check-slot2-fw", fw])
        self.assertEqual(rc, 0, buf.getvalue())
        buf = io.StringIO()
        with contextlib.redirect_stdout(buf):
            rc = cbm.main(["--machine-profile", _profile({}), "--check-slot2-fw", fw])
        self.assertEqual(rc, 2)





def write_blob(path, chunks):
    with open(path, "wb") as f:
        f.write(b"".join(c if isinstance(c, bytes) else c.encode() for c in chunks))


class TestReleasePin(unittest.TestCase):
    def setUp(self):
        self._td = tempfile.TemporaryDirectory()
        self.addCleanup(self._td.cleanup)
        self.inputs_path = os.path.join(self._td.name, "inputs.sha256")
        self.unix_path = os.path.join(self._td.name, "maux-unix.po")
        self.system_path = os.path.join(self._td.name, "maux-system.po")
        with open(self.unix_path, "wb") as f:
            f.write(b"synthetic maux-unix public fixture\n")
        with open(self.system_path, "wb") as f:
            f.write(b"synthetic maux-system public fixture\n")
        with open(self.inputs_path, "w") as f:
            for p in (self.unix_path, self.system_path):
                f.write(f"{cbm.sha256_file(p)}  {os.path.basename(p)}\n")
        self.pins = cbm.load_inputs(self.inputs_path)

    def test_frozen_rc6_release_passes(self):
        # Synthetic public substitute: generated images match the
        # generated pins exactly as the frozen rc6 images did.
        for name, p in (("maux-unix.po", self.unix_path), ("maux-system.po", self.system_path)):
            ok, reasons = cbm.check_release_image(p, self.pins[name])
            self.assertTrue(ok, reasons)

    def test_frozen_rc7_release_passes(self):
        # Synthetic public substitute for the rc7 pin check: the
        # generated pin file loads and matches the synthetic image.
        ok, reasons = cbm.check_release_image(self.system_path, self.pins["maux-system.po"])
        self.assertTrue(ok, reasons)

    def test_default_inputs_is_rc7(self):
        import inspect
        self.assertIn("benchmarks/results/integ/rc7/inputs.sha256", inspect.getsource(cbm.main))

    def test_stale_release_fails_closed(self):
        stale = os.path.join(self._td.name, "stale-maux-unix.po")
        write_blob(stale, ["not the pinned synthetic image"])
        ok, reasons = cbm.check_release_image(stale, self.pins["maux-unix.po"])
        self.assertFalse(ok)
        self.assertTrue(any(cbm.STALE in r for r in reasons), reasons)

    def test_unpinned_release_fails_closed(self):
        ok, reasons = cbm.check_release_image(self.unix_path, None)
        self.assertFalse(ok)


class TestRecovery(unittest.TestCase):
    def test_slot2_a2mon_passes(self):
        with tempfile.TemporaryDirectory() as d:
            p = os.path.join(d, "a2mon.po")
            write_blob(p, ["PRODOS", "A2MON.SYSTEM", "A2MON 1 READY (SSC SLOT 2, 9600 8N1)"])
            ok, reasons = cbm.check_recovery(p)
            self.assertTrue(ok, reasons)

    def test_slot3_a2mon_fails_closed(self):
        with tempfile.TemporaryDirectory() as d:
            p = os.path.join(d, "a2mon.po")
            write_blob(p, ["PRODOS", "A2MON.SYSTEM", "A2MON 1 READY (SSC SLOT 3, 9600 8N1)"])
            ok, reasons = cbm.check_recovery(p)
            self.assertFalse(ok)
            self.assertTrue(any("SSC SLOT 3" in r for r in reasons), reasons)

    def test_missing_banner_fails_closed(self):
        with tempfile.TemporaryDirectory() as d:
            p = os.path.join(d, "a2mon.po")
            write_blob(p, ["PRODOS", "A2MON.SYSTEM"])
            ok, reasons = cbm.check_recovery(p)
            self.assertFalse(ok)


class TestDestructive(unittest.TestCase):
    def test_ramtest_leak_fails_closed(self):
        with tempfile.TemporaryDirectory() as d:
            p = os.path.join(d, "maux-system.po")
            write_blob(p, ["PRODOS", "MAUX.SYSTEM", "RAMTEST.SYSTEM"])
            self.assertTrue(cbm.destructive_present(p))
            ok, reasons = cbm.check_destructive(p)
            self.assertFalse(ok)
            self.assertTrue(any("RAMTEST" in r for r in reasons), reasons)

    def test_clean_release_has_no_ramtest(self):
        with tempfile.TemporaryDirectory() as d:
            p = os.path.join(d, "maux-system.po")
            write_blob(p, ["PRODOS", "MAUX.SYSTEM", "clean synthetic release"])
            self.assertFalse(cbm.destructive_present(p))


class TestSlot2Fw(unittest.TestCase):
    def test_all_11_present(self):
        # Slot 3 synthetic dir: the slot-2 NMOS pin needs private
        # firmware bytes; presence logic is covered here and the
        # slot-2 missing-file mode below stays fail-closed.
        ok, reasons = cbm.check_slot2_fw(_fw_dir(3), 3)
        self.assertTrue(ok, reasons)

    def test_missing_fw_fails_closed(self):
        with tempfile.TemporaryDirectory() as d:
            ok, reasons = cbm.check_slot2_fw(d)
            self.assertFalse(ok)
            self.assertEqual(len([r for r in reasons if "missing" in r]), 11)


class TestDefect2A2B(unittest.TestCase):
    def setUp(self):
        self._td = tempfile.TemporaryDirectory()
        self.addCleanup(self._td.cleanup)
        self.inputs_path = os.path.join(self._td.name, "inputs.sha256")
        with open(self.inputs_path, "w") as f:
            f.write("0" * 64 + "  maux-unix.po\n")
    def test_cli_no_flags_exit_2(self):
        import contextlib, io
        buf = io.StringIO()
        with contextlib.redirect_stdout(buf):
            rc = cbm.main([])
        self.assertEqual(rc, 2)

    def test_recovery_ramtest_tainted_fails_closed(self):
        import contextlib, io
        with tempfile.TemporaryDirectory() as d:
            p = os.path.join(d, "a2mon.po")
            write_blob(p, ["PRODOS", "A2MON.SYSTEM", "A2MON 1 READY (SSC SLOT 2, 9600 8N1)", "RAMTEST.SYSTEM"])
            buf = io.StringIO()
            with contextlib.redirect_stdout(buf):
                rc = cbm.main(["--inputs", self.inputs_path, "--check-recovery", p])
            self.assertEqual(rc, 1, buf.getvalue())
            self.assertIn("RAMTEST", buf.getvalue())


class TestCli(unittest.TestCase):
    def setUp(self):
        self._td = tempfile.TemporaryDirectory()
        self.addCleanup(self._td.cleanup)
        self.inputs_path = os.path.join(self._td.name, "inputs.sha256")
        self.unix_path = os.path.join(self._td.name, "maux-unix.po")
        with open(self.unix_path, "wb") as f:
            f.write(b"synthetic maux-unix public fixture\n")
        with open(self.inputs_path, "w") as f:
            f.write(f"{cbm.sha256_file(self.unix_path)}  maux-unix.po\n")
        self.recovery_path = os.path.join(self._td.name, "a2mon.po")
        write_blob(self.recovery_path, ["PRODOS", "A2MON.SYSTEM", "A2MON 1 READY (SSC SLOT 2, 9600 8N1)"])
        os.makedirs(os.path.join(self._td.name, "stale"))
        self.stale_path = os.path.join(self._td.name, "stale", "maux-unix.po")
        write_blob(self.stale_path, ["not the pinned synthetic image"])

    def test_cli_pass_and_fail(self):
        import contextlib, io
        buf = io.StringIO()
        with contextlib.redirect_stdout(buf):
            rc = cbm.main(["--inputs", self.inputs_path,
                           "--check-release", self.unix_path,
                           "--check-recovery", self.recovery_path,
                           "--ssc-slot", "3",
                           "--check-slot2-fw", _fw_dir(3)])
        self.assertEqual(rc, 0, buf.getvalue())
        buf = io.StringIO()
        with contextlib.redirect_stdout(buf):
            rc = cbm.main(["--inputs", self.inputs_path,
                           "--check-release", self.stale_path])
        self.assertEqual(rc, 1)
        self.assertIn(cbm.STALE, buf.getvalue())


if __name__ == "__main__":
    unittest.main(verbosity=2)
