#!/usr/bin/env python3
"""HOST fixture tests for scripts/a2zp-advisor.py (A2-1007).

Synthetic .lbl + objdump-text + a2emu65-profile fixtures cover
static-only and profile-guided ranking, the safety exclusions
(address-taken, indexed layout, code/SMC symbols from a Merlin
listing, reserved ZP, no allocatable hole), the deny list (Bank-59 ABI
page + runtime `_errno`), the kernel-target budget caveat, headroom
accounting per target, and byte-identical JSON across runs. No
toolchain needed.
"""
import json
import os
import pathlib
import subprocess
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
SCRIPT = os.path.join(HERE, "a2zp-advisor.py")

LBL = """\
al 000002 .rc_resident
al 000003 .rc_next
al 000060 .zp_ok
al 000062 .zp_next
al 002000 .hot_var
al 002002 .hot_hi
al 002100 .cold_var
al 002101 .cold_next
al 002200 .addr_taken
al 002201 .at_next
al 002300 .indexed_var
al 002301 .ix_next
al 002400 .big_var
al 002600 .big_next
al 002500 .bank59_zp_save
al 002520 .bank59_mbox
al 002540 ._errno
"""


def objdump_text():
    lines = []
    pc = 0x8000
    for _ in range(10):
        lines.append("    %x:\tlda\t$2000 <hot_var>" % pc)
        pc += 4
    lines.append("    %x:\tlda\t$2100 <cold_var>" % pc)
    lines.append("    %x:\tsta\t$2100 <cold_var>" % (pc + 4))
    lines.append("    %x:\tlda\t#<addr_taken" % (pc + 8))
    lines.append("    %x:\tlda\t$2300 <indexed_var>,x" % (pc + 12))
    lines.append("    %x:\tlda\t$2400 <big_var>" % (pc + 16))
    lines.append("    %x:\tsta\t$2 <rc_resident>" % (pc + 20))
    lines.append("    %x:\tlda\t$60 <zp_ok>" % (pc + 24))
    lines.append("    %x:\tlda\t$2500 <bank59_zp_save>" % (pc + 28))
    lines.append("    %x:\tsta\t$2520 <bank59_mbox>" % (pc + 32))
    lines.append("    %x:\tlda\t$2540 <_errno>" % (pc + 36))
    return "\n".join(lines) + "\n", pc


PROFILE = {
    "cycles": 10 * 100 + 2,
    "samples": (
        [{"location": "main:$%04X" % (0x8000 + 4 * i), "cycles": 100}
         for i in range(10)]
        + [{"location": "main:$%04X" % (0x8028,), "cycles": 1},
           {"location": "main:$%04X" % (0x802C,), "cycles": 1}]
    ),
}

MERLIN = """\
  1 | 10 test.s 20 | Code | 00 | 00 | 00 | 08/0800 | smc_target  lda $2000
  2 | 11 test.s 21 | Data | 00 | 00 | 00 | 08/2000 | hot2  lda hot2
  3 | 12 test.s 22 | Data | 00 | 00 | 00 | 08/2001 | hot2_hi  .byte 0
"""


def run_advisor(*args):
    return subprocess.run([sys.executable, "-B", SCRIPT, *args],
                          capture_output=True, text=True)


class TestZpAdvisor(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.dir = pathlib.Path(self.tmp.name)
        (self.dir / "fix.lbl").write_text(LBL)
        text, _ = objdump_text()
        (self.dir / "fix.txt").write_text(text)
        (self.dir / "prof.json").write_text(json.dumps(PROFILE))

    def tearDown(self):
        self.tmp.cleanup()

    def advise(self, *extra):
        r = run_advisor(str(self.dir / "fix.lbl"), str(self.dir / "fix.txt"),
                        *extra)
        self.assertEqual(r.returncode, 0, r.stderr)
        return r

    def advise_json(self, *extra):
        r = self.advise("--json", *extra)
        return json.loads(r.stdout), r.stdout

    @staticmethod
    def by_name(result):
        return {c["name"]: c for c in result["candidates"]}

    def test_profile_guided_ranking(self):
        result, _ = self.advise_json("--profile", str(self.dir / "prof.json"))
        cands = self.by_name(result)
        hot = cands["hot_var"]
        self.assertEqual(hot["status"], "safe", hot)
        self.assertEqual(hot["zp_bytes"], 2)
        self.assertEqual(hot["static_bytes_saved"], 10)
        self.assertEqual(hot["dynamic_cycles_saved"], 1000)
        self.assertEqual(result["candidates"][0]["name"], "hot_var")
        self.assertEqual(cands["cold_var"]["dynamic_cycles_saved"], 2)
        self.assertEqual(result["profile_cycles"], 1002)
        self.assertEqual(result["profile_pcs"], 12)

    def test_static_only_ranking(self):
        result, _ = self.advise_json()
        cands = self.by_name(result)
        self.assertEqual(result["profile_cycles"], 0)
        self.assertEqual(cands["hot_var"]["dynamic_cycles_saved"], 0)
        self.assertEqual(cands["hot_var"]["static_per_zp_byte"], 5.0)
        self.assertEqual(result["candidates"][0]["name"], "hot_var")

    def test_safety_exclusions(self):
        result, _ = self.advise_json("--profile", str(self.dir / "prof.json"))
        cands = self.by_name(result)
        self.assertIn("address_taken", cands["addr_taken"]["reasons"])
        self.assertEqual(cands["addr_taken"]["status"], "blocked")
        self.assertIn("indexed", cands["indexed_var"]["reasons"])
        self.assertIn("no_allocatable_hole", cands["big_var"]["reasons"])
        self.assertIn("reserved_zp", cands["rc_resident"]["reasons"])
        # Already-ZP in the allocatable region: neither promoted nor blocked.
        self.assertNotIn("zp_ok", cands)
        self.assertNotIn("cold_next", cands)

    def test_deny_list_and_kernel_caveat(self):
        result, _ = self.advise_json()
        cands = self.by_name(result)
        for name in ("bank59_zp_save", "bank59_mbox", "_errno"):
            self.assertEqual(cands[name]["status"], "blocked", cands[name])
            self.assertIn("deny_list", cands[name]["reasons"])
            self.assertTrue(cands[name]["deny_reason"])
        self.assertIsNone(result["caveat"])
        # Kernel target: the pool is negotiated, not a budget, and the
        # result says so in JSON and in the table.
        kresult, _ = self.advise_json("--target", "kernel")
        self.assertIn("$D0-$FF", kresult["caveat"])
        self.assertIn("3 B", kresult["caveat"])
        self.assertIn("negotiated", kresult["caveat"])
        self.assertIn("caveat:", self.advise("--target", "kernel").stdout)

    def test_headroom_llvm_and_kernel(self):
        result, _ = self.advise_json()
        # $60-$FE allocatable (159 B) minus zp_ok (2 B) and zp_next (1 B).
        self.assertEqual(result["zp_headroom_bytes"], 156)
        self.assertEqual(result["zp_largest_hole_bytes"], 156)
        self.assertEqual(result["zp_holes"], [["$63", "$FE"]])
        r2 = run_advisor(str(self.dir / "fix.lbl"), str(self.dir / "fix.txt"),
                         "--target", "kernel", "--json")
        self.assertEqual(r2.returncode, 0, r2.stderr)
        kresult = json.loads(r2.stdout)
        kcands = self.by_name(kresult)
        # $60-$9F is a SmartPort clobber zone for the kernel target.
        self.assertIn("reserved_zp", kcands["zp_ok"]["reasons"])
        self.assertLess(kresult["zp_headroom_bytes"],
                        result["zp_headroom_bytes"])

    def test_code_symbol_excluded_merlin(self):
        mpath = self.dir / "TEST_Output.txt"
        mpath.write_text(MERLIN)
        r = run_advisor(str(mpath), "--json")
        self.assertEqual(r.returncode, 0, r.stderr)
        cands = self.by_name(json.loads(r.stdout))
        self.assertNotIn("smc_target", cands)
        self.assertIn("hot2", cands)
        self.assertEqual(cands["hot2"]["status"], "safe")

    def test_deterministic_json(self):
        _, out1 = self.advise_json("--profile", str(self.dir / "prof.json"))
        _, out2 = self.advise_json("--profile", str(self.dir / "prof.json"))
        self.assertEqual(out1, out2)
        parsed = json.loads(out1)
        keys = list(parsed.keys())
        self.assertEqual(keys, sorted(keys))
        # Table mode still prints the headroom summary.
        table = self.advise()
        self.assertIn("156 B free", table.stdout)
        self.assertIn("hot_var", table.stdout)

    def test_real_elf_if_built(self):
        elf = os.path.join(HERE, "..", "build/bin/maux-llvm/msh.bin.elf")
        if not os.path.isfile(elf):
            self.skipTest("msh.bin.elf not built")
        r1 = run_advisor(elf, "--json")
        self.assertEqual(r1.returncode, 0, r1.stderr)
        r2 = run_advisor(elf, "--json")
        self.assertEqual(r1.stdout, r2.stdout)
        result = json.loads(r1.stdout)
        self.assertGreater(result["zp_headroom_bytes"], 0)
        self.assertTrue(result["candidates"])
        for c in result["candidates"]:
            self.assertLess(c["zp_bytes"], 4096, c)

    def test_a2prof_ranked_json_bridge(self):
        # A2-1442: a2prof ranked JSON (functions[] flat cycles) feeds
        # --profile directly; refs inside smc_target ($0800) attribute its
        # per-instruction average (10000/1000 = 10) as dynamic cycles.
        mpath = self.dir / "TEST_Output.txt"
        mpath.write_text(MERLIN)
        ranked = {"cpu_model": "65C02", "cycles": 10000, "instructions": 1000,
                  "functions": [
                      {"name": "smc_target", "flat_cycles": 10000,
                       "cum_cycles": 10000, "flat_insns": 1000, "calls": 2},
                      {"name": "other", "flat_cycles": 5,
                       "cum_cycles": 5, "flat_insns": 5, "calls": 1}]}
        rpath = self.dir / "ranked.json"
        rpath.write_text(json.dumps(ranked))
        r = run_advisor(str(mpath), "--profile", str(rpath), "--json")
        self.assertEqual(r.returncode, 0, r.stderr)
        cands = self.by_name(json.loads(r.stdout))
        self.assertGreater(cands["hot2"]["dynamic_cycles_saved"], 0)
        self.assertEqual(cands["hot2"]["dynamic_cycles_saved"], 10)

    def test_a2zp_self_test(self):
        r = run_advisor("--self-test")
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertIn("SELF-TEST PASS", r.stdout)

    def test_missing_artifact_errors(self):
        r = run_advisor(str(self.dir / "nope.lbl"))
        self.assertNotEqual(r.returncode, 0)


if __name__ == "__main__":
    unittest.main(verbosity=2)
