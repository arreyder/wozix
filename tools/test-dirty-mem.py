#!/usr/bin/env python3
"""A2-2240 host contract/model gate for dirty-memory qualification.

Validates the shared A2-2120/A2-2202/A2-2207 dirty-memory contract and
source wiring, then runs a deterministic in-memory model of recycled
process banks, repeated execs and cross-process isolation under the
0x00/0xAA/0x55 poison fills (including the 8 mutation families).

This is a fast, build-independent companion to the full 103-check
vrEmu6502 sim gate in scripts/test-noinit-dirty-mem.sh (wired into
scripts/test-host-scripts.sh). It is safe to run in
scripts/test-trunk-ci.sh --host-only.
"""
import json
import unittest
from dataclasses import dataclass
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
CONTRACT_PATH = ROOT / "scripts/dirty-mem-contracts.json"
SCRIPT = ROOT / "scripts/test-noinit-dirty-mem.sh"
FIXTURE = ROOT / "scripts/fixtures/noinit-dirty-mem/proc.c"
NEG = ROOT / "scripts/fixtures/noinit-dirty-mem/neg.c"
SIM = ROOT / "os/maux/a2boot/test/sim.c"
HOST_SCRIPTS = ROOT / "scripts/test-host-scripts.sh"
SKIP_AUDIT = ROOT / "scripts/check-skip-not-pass.py"
TRUNK_CI = ROOT / "scripts/test-trunk-ci.sh"

FILLS = {"0x00": 0x00, "0xAA": 0xAA, "0x55": 0x55}
OTHER_MARKER = {0x00: 0x55, 0xAA: 0x55, 0x55: 0xAA}
GREEN_PROGRAMS = ("/bin/ls", "/bin/lsx")
GREEN_COMMANDS = ("-al /", "/bin")
GREEN_SEQUENCE = ("-al /", "-al /", "/bin", "-al /")
GREEN_REPETITIONS = 4
ISO_LOOPS = 128


@dataclass(frozen=True)
class Mut:
    clear_noinit_on_recycle: bool = False
    zero_noinit_on_boot: bool = False
    skip_bss_clear: bool = False
    share_concurrent_bank: bool = False
    parent_aliased_with_child: bool = False
    skip_counts_as_pass: bool = False
    stale_noinit_write: bool = False
    replace_marker_with_fill: bool = False


MUTATIONS = (
    ("clear-noinit-on-recycle", Mut(clear_noinit_on_recycle=True),
     "recycled-marker"),
    ("zero-noinit-on-boot", Mut(zero_noinit_on_boot=True),
     "boot-poison"),
    ("skip-bss-clear", Mut(skip_bss_clear=True), "boot-bss-dirty"),
    ("share-concurrent-bank", Mut(share_concurrent_bank=True),
     "isolation-shared-bank"),
    ("parent-aliased-with-child", Mut(parent_aliased_with_child=True),
     "isolation-parent-corrupted"),
    ("skip-counts-as-pass", Mut(skip_counts_as_pass=True),
     "skip-counted-as-pass"),
    ("stale-noinit-write", Mut(stale_noinit_write=True),
     "recycled-marker"),
    ("replace-marker-with-fill", Mut(replace_marker_with_fill=True),
     "recycled-marker"),
)


class Bank:
    """A recycled process bank: .noinit survives spawns; .bss is cleared."""

    def __init__(self, fill, mut):
        self.mut = mut
        self.noinit = 0 if mut.zero_noinit_on_boot else fill
        # The simulator pre-fills aux RAM, so a bank starts dirty; crt0
        # clears .bss on every process entry unless skip_bss_clear bugs it.
        self.bss = fill

    def spawn(self):
        if not self.mut.skip_bss_clear:
            self.bss = 0

    def write_noinit(self, value):
        if not self.mut.stale_noinit_write:
            self.noinit = value

    def recycle_noinit(self, fill):
        if self.mut.replace_marker_with_fill:
            return fill
        if self.mut.clear_noinit_on_recycle:
            return 0
        return self.noinit


def scenario_boot(fill, mut):
    violations = []
    bank = Bank(fill, mut)
    bank.spawn()
    if bank.noinit != fill:
        violations.append("boot-poison:fill%02X:got%02X" %
                          (fill, bank.noinit))
    if bank.bss != 0:
        violations.append("boot-bss-dirty:0x%02X" % bank.bss)
    return violations


def scenario_recycle(fill, mut):
    violations = []
    bank = Bank(fill, mut)
    bank.spawn()
    if bank.noinit != fill:
        violations.append("recycle-boot-poison:fill%02X:got%02X" %
                          (fill, bank.noinit))
    marker = OTHER_MARKER[fill]
    bank.write_noinit(marker)
    bank.bss = 0xA5
    bank.spawn()  # next exec in the recycled bank
    got = bank.recycle_noinit(fill)
    if got != marker:
        violations.append("recycled-marker:fill%02X:want%02X:got%02X" %
                          (fill, marker, got))
    if bank.bss != 0:
        violations.append("recycled-bss-dirty:0x%02X" % bank.bss)
    # Repeated exec must keep the marker and clear .bss again.
    bank.spawn()
    got2 = bank.recycle_noinit(fill)
    if got2 != marker:
        violations.append("repeat-marker:fill%02X:want%02X:got%02X" %
                          (fill, marker, got2))
    if bank.bss != 0:
        violations.append("repeat-bss-dirty:0x%02X" % bank.bss)
    return violations


def exec_green(program, command, bank, mut):
    bank.spawn()
    if bank.bss != 0:
        return ("DIRTY-BSS", 1)
    # A clean utility never reads .noinit and emits stable bytes.
    return ("%s %s OK" % (program, command), 0)


def scenario_repeated_green(fill, mut):
    violations = []
    for program in GREEN_PROGRAMS:
        bank = Bank(fill, mut)
        bank.spawn()
        # One preceding exec dirties .bss and writes its .noinit marker.
        bank.write_noinit(OTHER_MARKER[fill])
        bank.bss = 0xA5
        outputs = []
        for command in GREEN_SEQUENCE:
            out, rc = exec_green(program, command, bank, mut)
            if rc != 0 or out == "DIRTY-BSS":
                violations.append("green-dirty:fill%02X:%s" % (fill, program))
            if command == "-al /":
                outputs.append(out)
        if len(set(outputs)) != 1:
            violations.append("green-mismatch:fill%02X:%s" %
                              (fill, program))
    return violations


def scenario_isolation(fill, mut):
    violations = []
    parent = Bank(fill, mut)
    parent.spawn()
    if parent.noinit != fill or parent.bss != 0:
        violations.append("isolation-parent-corrupted:fill%02X:noinit%02X:"
                          "bss%02X" % (fill, parent.noinit, parent.bss))
    markers = (0xAA, 0x55)
    workers = [Bank(fill, mut), Bank(fill, mut)]
    if mut.share_concurrent_bank:
        workers[1] = workers[0]
    elif mut.parent_aliased_with_child:
        workers[0] = parent
    for bank, marker in zip(workers, markers):
        bank.spawn()
        bank.noinit = marker
        bank.bss = (~marker) & 0xFF
    for bank, marker in zip(workers, markers):
        for _ in range(ISO_LOOPS):
            if bank.noinit != marker or bank.bss != ((~marker) & 0xFF):
                violations.append("isolation-shared-bank:marker%02X:"
                                  "noinit%02X:bss%02X" %
                                  (marker, bank.noinit, bank.bss))
                break
    if parent.noinit != fill or parent.bss != 0:
        violations.append("isolation-parent-corrupted:fill%02X:noinit%02X:"
                          "bss%02X" % (fill, parent.noinit, parent.bss))
    return violations


def policy_allows(present, mut):
    if not present and mut.skip_counts_as_pass:
        return True
    return bool(present)


def scenario_skip_policy(mut):
    violations = []
    if not policy_allows(True, mut):
        violations.append("skip-policy-present-denied")
    if policy_allows(False, mut):
        violations.append("skip-counted-as-pass")
    return violations


def run_model(mut):
    violations = []
    for fill in FILLS.values():
        violations += scenario_boot(fill, mut)
        violations += scenario_recycle(fill, mut)
        violations += scenario_repeated_green(fill, mut)
        violations += scenario_isolation(fill, mut)
    violations += scenario_skip_policy(mut)
    return violations


class DirtyMemContractTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.contract = json.loads(CONTRACT_PATH.read_text(encoding="utf-8"))
        cls.script = SCRIPT.read_text(encoding="utf-8")
        cls.fixture = FIXTURE.read_text(encoding="utf-8")
        cls.neg = NEG.read_text(encoding="utf-8")
        cls.sim = SIM.read_text(encoding="utf-8")
        cls.host_scripts = HOST_SCRIPTS.read_text(encoding="utf-8")
        cls.skip_audit = SKIP_AUDIT.read_text(encoding="utf-8")
        cls.trunk_ci = TRUNK_CI.read_text(encoding="utf-8") if TRUNK_CI.is_file() else ""

    def test_contract_schema_and_values(self):
        c = self.contract
        self.assertEqual(set(c), {
            "schema", "task", "base_task", "poison_fills", "fill_bytes",
            "recycled_bank", "cross_process_isolation",
            "repeated_exec_green", "skip_policy"})
        self.assertEqual(c["schema"], "a2-dirty-mem-contracts-v1")
        self.assertEqual(c["task"], "A2-2202")
        self.assertEqual(c["base_task"], "A2-2120")
        self.assertEqual(c["poison_fills"], ["0x00", "0xAA", "0x55"])
        self.assertEqual(c["fill_bytes"],
                         {"0x00": "00", "0xAA": "AA", "0x55": "55"})
        rb = c["recycled_bank"]
        self.assertEqual(rb["fixture"], "/dp")
        self.assertEqual(rb["marker_bytes"], ["0xAA", "0x55"])
        self.assertEqual(rb["noinit_bytes"], 256)
        self.assertEqual(rb["bss_bytes"], 512)
        self.assertEqual(rb["sequence"],
                         ["expect_boot", "fill_marker",
                          "expect_prev_marker", "repeat_expect"])
        self.assertTrue(rb["bss_cleared_each_exec"])
        self.assertTrue(rb["same_bank_reuse_required"])
        cp = c["cross_process_isolation"]
        self.assertEqual(cp["parent_mode"], "/dp iso2")
        self.assertEqual(cp["workers"], 2)
        self.assertEqual(cp["worker_markers"], ["0xAA", "0x55"])
        self.assertEqual(cp["validate_loops"], ISO_LOOPS)
        self.assertTrue(cp["parent_marker_preserved"])
        self.assertTrue(cp["bss_and_noinit_isolated"])
        rg = c["repeated_exec_green"]
        self.assertEqual(rg["programs"], list(GREEN_PROGRAMS))
        self.assertEqual(rg["commands"], list(GREEN_COMMANDS))
        self.assertEqual(rg["repetitions"], GREEN_REPETITIONS)
        self.assertTrue(rg["outputs_identical"])
        self.assertIn("SKIP never counts as PASS", c["skip_policy"])

    def test_source_wiring_and_skip_policy(self):
        for needle in (
            "scripts/dirty-mem-contracts.json",
            "scripts/lib/skip-guard.sh",
            "skip_or_fail",
            "PROC_FILLS",
            "recycle",
            "repeat",
            "iso2",
            "/dp",
            "ls-repeat",
            "lsx-repeat",
            "if len(full) > 127",
            "SKIP never counts as PASS",
            "FAIL (checks=%d failures=%d)",
        ):
            self.assertIn(needle, self.script)
        for needle in (
            "NLEN 256",
            "BLEN 512",
            "ISO_LOOPS 128",
            '__attribute__((section(".noinit")))',
            "maux_spawn",
            "maux_wait",
            "DIRTYPROC ISO2 PASS",
            '"iso"',
            '"iso2"',
        ):
            self.assertIn(needle, self.fixture)
        for needle in (
            "bug_counter",
            "bss_probe[512]",
            "NOINIT-NEG FAIL: .noinit dirty",
            "NOINIT-NEG FAIL: .bss not cleared",
        ):
            self.assertIn(needle, self.neg)
        for needle in ("--dirty-fill", "dirty_fill", "alt", "lfsr"):
            self.assertIn(needle, self.sim)
        self.assertIn("bash scripts/test-noinit-dirty-mem.sh",
                      self.host_scripts)
        self.assertIn('"scripts/test-noinit-dirty-mem.sh"', self.skip_audit)
        if self.trunk_ci:
            self.assertIn(
                "tools/test-dirty-mem.py", self.trunk_ci)

    def test_noinit_data_source_scan(self):
        sources = []
        for base in (ROOT / "apps/maux", ROOT / "sdk/maux"):
            for path in sorted(base.rglob("*")):
                if not path.is_file():
                    continue
                text = path.read_text(encoding="utf-8", errors="replace")
                if ('section(".noinit"' in text or
                        "section('.noinit'" in text):
                    sources.append(str(path.relative_to(ROOT)))
        self.assertIn("apps/maux/lsx.c", sources)

    def test_trunk_ci_host_only_runs_this_gate(self):
        if not self.trunk_ci:
            self.skipTest("scripts/test-trunk-ci.sh is not shipped in the public tree")
        host_region = self.trunk_ci.split("if [[ $mode == --host-only ]]",
                                         1)[1]
        self.assertIn("run python3 -I -B tools/test-dirty-mem.py",
                      host_region)
        self.assertIn("run python3 -I -B tools/test-a2hdk.py",
                      host_region)

    def test_clean_model_lifecycle(self):
        self.assertEqual(run_model(Mut()), [])
        # Two clean runs are identical (deterministic).
        self.assertEqual(run_model(Mut()), run_model(Mut()))

    def test_recycled_bank_and_bss_clean(self):
        for fill in FILLS.values():
            self.assertEqual(scenario_boot(fill, Mut()), [])
            self.assertEqual(scenario_recycle(fill, Mut()), [])
            self.assertEqual(scenario_isolation(fill, Mut()), [])

    def test_repeated_exec_green(self):
        for fill in FILLS.values():
            self.assertEqual(scenario_repeated_green(fill, Mut()), [])

    def test_all_eight_mutants_killed(self):
        self.assertEqual(len(MUTATIONS), 8)
        for name, mut, signature in MUTATIONS:
            with self.subTest(name=name):
                violations = run_model(mut)
                self.assertTrue(violations, "mutant survived: %s" % name)
                self.assertTrue(
                    any(signature in v for v in violations),
                    "mutant %s killed without %s: %r" %
                    (name, signature, violations[:3]))

    def test_skip_never_counts_as_pass(self):
        self.assertEqual(scenario_skip_policy(Mut()), [])
        self.assertIn("skip-counted-as-pass",
                      run_model(Mut(skip_counts_as_pass=True)))


if __name__ == "__main__":
    unittest.main(verbosity=2)
