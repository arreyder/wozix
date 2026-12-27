#!/usr/bin/env python3
"""Host unit/oracle tests for tools/a2gpmark.py (A2-3863, gh#53)."""
from __future__ import annotations

import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import a2gpmark  # noqa: E402

TOOLS = os.path.dirname(os.path.abspath(__file__))
TOOL = os.path.join(TOOLS, "a2gpmark.py")
EXAMPLE_TRACE = os.path.join(TOOLS, "a2gpmark-example.trace")
ROOT = os.path.dirname(TOOLS)


def run_cli(*args):
    return subprocess.run([sys.executable, "-I", "-B", TOOL, *args],
                          capture_output=True, text=True, timeout=60)


class HardwareTableTests(unittest.TestCase):
    def test_marker_addresses_and_pins(self):
        expected = {
            "AN0": (0xC058, 0xC059, 15),
            "AN1": (0xC05A, 0xC05B, 14),
            "AN2": (0xC05C, 0xC05D, 13),
            "AN3": (0xC05E, 0xC05F, 12),
        }
        for name, (clear, set_, pin) in expected.items():
            spec = a2gpmark.MARKERS[name]
            self.assertEqual(spec.clear_addr, clear)
            self.assertEqual(spec.set_addr, set_)
            self.assertEqual(spec.pin, pin)
            self.assertEqual(spec.idle_level, 0)

    def test_inputs_and_connector_pins(self):
        self.assertEqual(a2gpmark.INPUTS["PB0"]["addr"], 0xC061)
        self.assertEqual(a2gpmark.INPUTS["PB1"]["addr"], 0xC062)
        self.assertEqual(a2gpmark.INPUTS["PB2"]["addr"], 0xC063)
        self.assertEqual(a2gpmark.INPUTS["PB0"]["pin"], 2)
        self.assertEqual(a2gpmark.INPUTS["PB1"]["pin"], 3)
        self.assertEqual(a2gpmark.INPUTS["PB2"]["pin"], 4)
        self.assertEqual(a2gpmark.INPUTS["STROBE"]["addr"], 0xC040)
        self.assertEqual(a2gpmark.INPUTS["STROBE"]["pin"], 5)
        for idx, (addr, pin) in enumerate(((0xC064, 6), (0xC065, 10),
                                           (0xC066, 7), (0xC067, 11))):
            self.assertEqual(a2gpmark.INPUTS["PDL%d" % idx]["addr"], addr)
            self.assertEqual(a2gpmark.INPUTS["PDL%d" % idx]["pin"], pin)

    def test_board_profiles(self):
        iie = a2gpmark.get_board("apple-iie")
        self.assertTrue(iie.annunciators and iie.strobe and iie.an3_video_conflict)
        self.assertFalse(iie.ioudis_switches)
        iic = a2gpmark.get_board("apple-iic")
        self.assertFalse(iic.annunciators)
        self.assertFalse(iic.strobe)
        self.assertTrue(iic.ioudis_switches)
        with self.assertRaisesRegex(a2gpmark.A2GPError, "unknown board"):
            a2gpmark.get_board("apple-iii")

    def test_cpu_clock_matches_mame_profile(self):
        self.assertEqual(a2gpmark.CPU_HZ, 1_021_800)
        self.assertEqual(a2gpmark.MARKER_STORE_CYCLES, 4)
        self.assertEqual(a2gpmark.WRAPPER_ADDED_CYCLES, 8)


class MarkerOpTests(unittest.TestCase):
    def test_set_clear_bytes_and_cycles(self):
        cases = {
            "AN0": ("8D59C0", "8D58C0", "sta $C059", "sta $C058"),
            "AN1": ("8D5BC0", "8D5AC0", "sta $C05B", "sta $C05A"),
            "AN2": ("8D5DC0", "8D5CC0", "sta $C05D", "sta $C05C"),
            "AN3": ("8D5FC0", "8D5EC0", "sta $C05F", "sta $C05E"),
        }
        for marker, (set_hex, clear_hex, set_asm, clear_asm) in cases.items():
            op = a2gpmark.marker_op(marker, "set", "apple-ii", "text")
            self.assertEqual(op.bytes_hex, set_hex)
            self.assertEqual(op.size, 3)
            self.assertEqual(op.cycles, 4)
            self.assertEqual(op.asm, set_asm)
            self.assertEqual(op.level, 1)
            self.assertEqual(op.preserves, ("A", "X", "Y", "SP", "P"))
            self.assertEqual(op.clobbers, ())
            self.assertEqual(op.writes, (int(set_hex[4:6] + set_hex[2:4], 16),))
            op = a2gpmark.marker_op(marker, "clear", "apple-ii", "text")
            self.assertEqual(op.bytes_hex, clear_hex)
            self.assertEqual(op.asm, clear_asm)
            self.assertEqual(op.level, 0)

    def test_strobe_pulse(self):
        op = a2gpmark.marker_op("STROBE", "pulse", "apple-iie", "text")
        self.assertEqual(op.bytes_hex, "8D40C0")
        self.assertEqual(op.asm, "sta $C040")
        self.assertIsNone(op.level)
        self.assertEqual(op.size, 3)
        self.assertEqual(op.cycles, 4)
        self.assertEqual(op.writes, (0xC040,))
        with self.assertRaisesRegex(a2gpmark.A2GPError, "only supports the 'pulse'"):
            a2gpmark.marker_op("STROBE", "set", "apple-iie", "text")
        with self.assertRaisesRegex(a2gpmark.A2GPError, "only pulse-only"):
            a2gpmark.marker_op("AN0", "pulse", "apple-iie", "text")

    def test_toggle_refused(self):
        with self.assertRaisesRegex(a2gpmark.A2GPError, "no readback"):
            a2gpmark.marker_op("AN0", "toggle", "apple-iie", "text")
        with self.assertRaisesRegex(a2gpmark.A2GPError, "invalid marker action"):
            a2gpmark.marker_op("AN0", "blink", "apple-iie", "text")

    def test_conflicts_fail_closed(self):
        with self.assertRaisesRegex(a2gpmark.MarkerConflict, "AN3 is reserved"):
            a2gpmark.marker_op("AN3", "set", "apple-iie", "text")
        with self.assertRaisesRegex(a2gpmark.MarkerConflict, "AN3 is reserved"):
            a2gpmark.marker_op("AN3", "clear", "apple-iie", "dhgr")
        # Apple II/II+ has no DHGR conflict.
        self.assertEqual(a2gpmark.marker_op("AN3", "set", "apple-ii", "text").bytes_hex,
                         "8D5FC0")
        for marker in ("AN0", "AN1", "AN2", "AN3"):
            with self.assertRaisesRegex(a2gpmark.MarkerConflict, "not available"):
                a2gpmark.marker_op(marker, "set", "apple-iic", "text")
        with self.assertRaisesRegex(a2gpmark.MarkerConflict, "STROBE is not available"):
            a2gpmark.marker_op("STROBE", "pulse", "apple-iic", "text")
        with self.assertRaisesRegex(a2gpmark.A2GPError, "invalid video mode"):
            a2gpmark.marker_op("AN0", "set", "apple-iie", "superhires")
        with self.assertRaisesRegex(a2gpmark.A2GPError, "unknown marker"):
            a2gpmark.marker_op("AN4", "set", "apple-iie", "text")


class PlanAndTimingTests(unittest.TestCase):
    def test_default_plan_selects_an0_an1(self):
        plan = a2gpmark.select_marker_plan("apple-iie", "text", "AN0").to_dict()
        self.assertEqual(plan["schema"], a2gpmark.PLAN_SCHEMA)
        self.assertEqual(plan["selected_marker"], "AN0")
        self.assertEqual(plan["selected_pair"], ["AN0", "AN1"])
        self.assertEqual(plan["known_routine"]["name"], "SCH_SWITCH")
        self.assertEqual(plan["window"]["bytes_hex"], "8D59C08D58C0")
        self.assertEqual(plan["window"]["size"], 6)
        self.assertEqual(plan["window"]["added_cpu_cycles"], 8)
        self.assertEqual(plan["window"]["level_width_overhead_cycles"], 4)
        self.assertEqual(plan["overhead"]["wrapper_bytes"], 6)
        self.assertEqual(plan["overhead"]["wrapper_cycles"], 8)
        rejected = {item["marker"]: item["reason"] for item in plan["rejected"]}
        self.assertIn("AN3", rejected)
        self.assertIn("DHGR", rejected["AN3"])
        self.assertIn("STROBE", rejected)
        self.assertIn("narrow pulse", rejected["STROBE"])
        self.assertIn("A", plan["ownership"]["preserves"])
        self.assertIn("readback", plan["ownership"])
        self.assertIn("5V", plan["wiring"]["logic_level"])
        self.assertIn("LAP-C 16032", plan["wiring"]["analyzer"])
        self.assertIn("owner-authorized", plan["wiring"]["physical_plan"])

    def test_plan_an3_allowed_only_without_video_conflict(self):
        plan = a2gpmark.select_marker_plan("apple-ii", "text", "AN3").to_dict()
        self.assertEqual(plan["selected_pair"], ["AN3", "AN0"])
        self.assertNotIn("AN3", [x["marker"] for x in plan["rejected"]])
        with self.assertRaisesRegex(a2gpmark.MarkerConflict, "AN3 is reserved"):
            a2gpmark.select_marker_plan("apple-iie", "text", "AN3")

    def test_plan_shift_mod_and_invalid_boards(self):
        plan = a2gpmark.select_marker_plan("apple-iie", "text", "AN1",
                                           shift_mod=True).to_dict()
        self.assertEqual(plan["selected_pair"], ["AN1", "AN0"])
        self.assertTrue(plan["shift_mod"])
        with self.assertRaisesRegex(a2gpmark.A2GPError, "not applicable"):
            a2gpmark.select_marker_plan("apple-ii", "text", "AN0", shift_mod=True)
        with self.assertRaises(a2gpmark.MarkerConflict):
            a2gpmark.select_marker_plan("apple-iic", "text", "AN0")
        with self.assertRaises(a2gpmark.MarkerConflict):
            a2gpmark.select_marker_plan("apple-iic", "text", "STROBE")

    def test_wrapper_calibration_math(self):
        wrapper = a2gpmark.emit_wrapper("AN0", "apple-iie", "text", 100)
        self.assertEqual(wrapper["bytes_hex"], "8D59C08D58C0")
        self.assertEqual(wrapper["expected_event_delta_cycles"], 104)
        self.assertEqual(wrapper["expected_level_high_cycles"], 104)
        self.assertEqual(wrapper["expected_total_cpu_cycles"], 108)
        self.assertEqual(wrapper["calibrated_routine_cycles"], 100)
        self.assertEqual(wrapper["calibration"]["marker_store_cycles"], 4)
        timing = a2gpmark.window_timing(100, irq_cycles=15, marker="AN1")
        self.assertEqual(timing["expected_level_high_cycles"], 119)
        self.assertEqual(timing["calibrated_routine_cycles"], 100)
        self.assertEqual(timing["expected_total_cpu_cycles"], 123)
        self.assertIn("IRQ cycles", timing["note"])

    def test_wrapper_and_timing_validation(self):
        with self.assertRaisesRegex(a2gpmark.A2GPError, "narrow pulse"):
            a2gpmark.emit_wrapper("STROBE", "apple-iie", "text")
        with self.assertRaisesRegex(a2gpmark.A2GPError, "routine_cycles"):
            a2gpmark.emit_wrapper("AN0", "apple-iie", "text", -1)
        with self.assertRaisesRegex(a2gpmark.A2GPError, "routine_cycles"):
            a2gpmark.emit_wrapper("AN0", "apple-iie", "text", True)
        with self.assertRaisesRegex(a2gpmark.A2GPError, "routine_cycles"):
            a2gpmark.emit_wrapper("AN0", "apple-iie", "text", 1 << 40)
        with self.assertRaisesRegex(a2gpmark.A2GPError, "irq_cycles"):
            a2gpmark.window_timing(10, irq_cycles=-1)


class ModelTests(unittest.TestCase):
    def test_access_decode_and_restore(self):
        model = a2gpmark.GamePortModel("apple-iie", "text")
        self.assertEqual(model.levels, {"AN0": 0, "AN1": 0, "AN2": 0, "AN3": 0})
        self.assertEqual(model.high_markers, [])
        op = model.reserve("AN0", "trace-window")
        self.assertEqual(op.action, "clear")
        self.assertEqual(model.owners["AN0"], "trace-window")
        with self.assertRaisesRegex(a2gpmark.MarkerConflict, "already owned"):
            model.reserve("AN0", "other")
        self.assertEqual(model.reserve("AN0", "trace-window").marker, "AN0")
        with self.assertRaisesRegex(a2gpmark.MarkerConflict, "AN3 is reserved"):
            model.reserve("AN3", "trace")
        self.assertEqual(model.reserve("STROBE", "events").action, "pulse")

        set_op = a2gpmark.marker_op("AN0", "set", "apple-iie", "text")
        clear_op = a2gpmark.marker_op("AN0", "clear", "apple-iie", "text")
        model.apply(set_op, 0)
        self.assertEqual(model.levels["AN0"], 1)
        self.assertEqual(model.high_markers, ["AN0"])
        model.apply(clear_op, 104)
        self.assertEqual(model.levels["AN0"], 0)
        # Reads also act as writes in the IIe/MAME decode; never read back.
        model.access(0xC059, False, 200)
        self.assertEqual(model.levels["AN0"], 1)
        restored = model.restore_all(300)
        self.assertEqual(len(restored), 1)
        self.assertEqual(restored[0].address, 0xC058)
        self.assertEqual(model.levels["AN0"], 0)
        model.access(0xC040, True, 400, 0)
        self.assertEqual(model.strobe_events, [400])
        self.assertEqual(len(model.events), 5)
        with self.assertRaisesRegex(a2gpmark.A2GPError, "non-negative"):
            model.access(0xC059, True, -1)

    def test_non_annunciator_board_and_validation(self):
        model = a2gpmark.GamePortModel("apple-iic", "text")
        self.assertEqual(model.levels, {})
        self.assertEqual(model.access(0xC059, True, 0), [])
        self.assertEqual(model.access(0xC040, True, 0), [])
        self.assertEqual(model.access(0xC05E, True, 0), [])
        with self.assertRaisesRegex(a2gpmark.MarkerConflict, "unavailable"):
            model.apply(a2gpmark.MarkerOp(
                "AN0", "set", 0xC059, 1, 3, 4, b"\x8d\x59\xc0",
                "sta $C059"), 0)
        with self.assertRaisesRegex(a2gpmark.A2GPError, "expected a MarkerOp"):
            model.apply("nope")
        with self.assertRaisesRegex(a2gpmark.A2GPError, "owner"):
            a2gpmark.GamePortModel("apple-iie").reserve("AN1", "  ")


class TraceTests(unittest.TestCase):
    def test_example_trace(self):
        report = a2gpmark.parse_mame_trace(EXAMPLE_TRACE, "apple-iie")
        self.assertEqual(report["schema"], a2gpmark.TRACE_SCHEMA)
        self.assertEqual(report["board"], "apple-iie")
        self.assertEqual(report["signals"],
                         ["AN0", "AN1", "AN2", "AN3", "STROBE"])
        self.assertEqual(report["cpu_clock_hz"], 1_021_800)
        self.assertEqual(report["gameport_events_seen"], 7)
        self.assertEqual(report["irq_annotations"], 1)
        an0 = report["per_signal"]["AN0"]
        self.assertEqual(an0["kind"], "level")
        self.assertEqual(an0["window_count"], 2)
        self.assertEqual(an0["raw_min_cycles"], 50)
        self.assertEqual(an0["raw_max_cycles"], 104)
        self.assertEqual(an0["calibrated_min_cycles"], 46)
        self.assertEqual(an0["calibrated_max_cycles"], 100)
        self.assertEqual(an0["windows"][0]["start_cycle"], 1000)
        self.assertEqual(an0["windows"][0]["end_cycle"], 1104)
        self.assertEqual(an0["windows"][0]["calibrated_cycles"], 100)
        self.assertEqual(an0["windows"][1]["start_cycle"], 4000)
        self.assertEqual(an0["windows"][1]["calibrated_cycles"], 46)
        an1 = report["per_signal"]["AN1"]
        self.assertEqual(an1["window_count"], 1)
        self.assertEqual(an1["windows"][0]["raw_cycles"], 270)
        self.assertEqual(an1["windows"][0]["calibrated_cycles"], 266)
        self.assertEqual(an1["windows"][0]["irq_count"], 1)
        self.assertEqual(report["per_signal"]["AN2"]["window_count"], 0)
        self.assertEqual(report["per_signal"]["AN3"]["window_count"], 0)
        strobe = report["per_signal"]["STROBE"]
        self.assertEqual(strobe["kind"], "pulse")
        self.assertEqual(strobe["pulses"], 1)
        self.assertEqual(strobe["cycles"], [3000])

    def test_signal_subset_and_edge_cases(self):
        report = a2gpmark.parse_mame_trace(EXAMPLE_TRACE, "apple-iie",
                                           ["an0", "STROBE"])
        self.assertEqual(report["signals"], ["AN0", "STROBE"])
        self.assertEqual(set(report["per_signal"]), {"AN0", "STROBE"})
        with tempfile.TemporaryDirectory() as tmp:
            trace = Path(tmp) / "edge.trace"
            trace.write_text(
                "@W 0 C059 00\n"
                "@W 10 C059 00\n"
                "@W 20 C058 00\n"
                "@W 30 C058 00\n"
                "@W 40 C05B 00\n", encoding="utf-8")
            report = a2gpmark.parse_mame_trace(str(trace), "apple-iie", ["AN0", "AN1"])
            an0 = report["per_signal"]["AN0"]
            self.assertEqual(an0["window_count"], 1)
            self.assertEqual(an0["windows"][0]["raw_cycles"], 20)
            self.assertEqual(an0["windows"][0]["calibrated_cycles"], 16)
            self.assertEqual(an0["redundant_sets"], 1)
            self.assertEqual(an0["unmatched_clears"], 1)
            self.assertFalse(an0["open_at_end"])
            self.assertTrue(report["per_signal"]["AN1"]["open_at_end"])

    def test_trace_errors_and_board_availability(self):
        with self.assertRaisesRegex(a2gpmark.A2GPError, "no game-port marker signals"):
            a2gpmark.parse_mame_trace(EXAMPLE_TRACE, "apple-iic")
        with self.assertRaisesRegex(a2gpmark.A2GPError, "unavailable"):
            a2gpmark.parse_mame_trace(EXAMPLE_TRACE, "apple-iic", ["AN0"])
        with self.assertRaisesRegex(a2gpmark.A2GPError, "unavailable"):
            a2gpmark.parse_mame_trace(EXAMPLE_TRACE, "apple-iic", ["STROBE"])
        with self.assertRaisesRegex(a2gpmark.A2GPError, "unknown signal"):
            a2gpmark.parse_mame_trace(EXAMPLE_TRACE, "apple-iie", ["AN9"])
        with tempfile.TemporaryDirectory() as tmp:
            bad = Path(tmp) / "bad.trace"
            bad.write_text("@W not-a-cycle C059 00\n", encoding="utf-8")
            with self.assertRaisesRegex(a2gpmark.TraceError, "malformed trace event"):
                a2gpmark.parse_mame_trace(str(bad), "apple-iie")
            with self.assertRaisesRegex(a2gpmark.A2GPError, "cannot read trace"):
                a2gpmark.parse_mame_trace(str(Path(tmp) / "missing.trace"))


class RepoAuditTests(unittest.TestCase):
    def test_scan_classifies_and_sorts(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "apps").mkdir()
            (root / "apps" / "video.s").write_text(
                "SETAN3 = $C05E\n"
                "        sta $C059\n"
                "        lda $C061\n"
                "        lda $C040\n"
                "        sta $C070\n"
                "        sta $C073\n"
                "        ; $C030 ignored\n", encoding="utf-8")
            (root / "docs").mkdir()
            (root / "docs" / "note.md").write_text("$C05E ignored\n", encoding="utf-8")
            findings = a2gpmark.repo_audit(str(root))
            signals = [(f["line"], f["token"], f["signal"]) for f in findings]
            self.assertIn((1, "SETAN3", "AN3"), signals)
            self.assertIn((1, "$C05E", "AN3"), signals)
            self.assertIn((2, "$C059", "AN0"), signals)
            self.assertIn((3, "$C061", "PB0"), signals)
            self.assertIn((4, "$C040", "STROBE"), signals)
            self.assertIn((5, "$C070", "PDL_TRIGGER"), signals)
            self.assertIn((6, "$C073", "RAMWORKS_BANK"), signals)
            self.assertFalse(any(f["token"] == "$C030" for f in findings))
            self.assertEqual(findings, sorted(
                findings, key=lambda x: (x["path"], x["line"], x["token"], x["signal"])))

    def test_actual_tree_finds_an3_and_pb_users(self):
        report = a2gpmark.audit_report("apple-iie", ROOT)
        paths = {f["path"] for f in report["findings"]}
        self.assertTrue(any(p.startswith("apps/video/") for p in paths))
        self.assertTrue(any(p.startswith("apps/maux/") for p in paths))
        an3 = [f for f in report["findings"] if f["signal"] == "AN3"]
        self.assertTrue(an3)
        pb = {f["signal"] for f in report["findings"]
              if f["signal"].startswith("PB")}
        self.assertTrue({"PB0", "PB1", "PB2"} <= pb)


class A2Emu65OracleTests(unittest.TestCase):
    def _find_a2emu65(self):
        env = os.environ.get("A2EMU65")
        if env and os.path.isfile(env):
            return env
        found = shutil.which("a2emu65")
        if found:
            return found
        fallback = "~/wozix/tools/a2emu65"
        return fallback if os.path.isfile(fallback) else None

    def test_wrapper_adds_calibrated_8_cycles(self):
        binary = self._find_a2emu65()
        if not binary:
            print("a2emu65 cross-check not run (binary unavailable)")
            return
        wrapper = a2gpmark.emit_wrapper("AN0", "apple-iie", "text")
        start = wrapper["ops"]["start"]
        end = wrapper["ops"]["end"]
        marked = (bytes.fromhex(start["bytes_hex"]) + b"\xEA\xEA" +
                  bytes.fromhex(end["bytes_hex"]) + b"\x00")
        baseline = b"\xEA\xEA\x00"
        with tempfile.TemporaryDirectory() as tmp:
            for name, payload in (("marked.bin", marked), ("base.bin", baseline)):
                path = Path(tmp) / name
                path.write_bytes(payload)
                proc = subprocess.run(
                    [binary, "--load", "main:0x4000:%s" % path,
                     "--pc", "0x4000", "--max-cycles", "1000"],
                    capture_output=True, text=True, timeout=30)
                self.assertEqual(proc.returncode, 0, proc.stderr)
                m = re.search(r"HALT=BRK cycles=(\d+)", proc.stdout)
                self.assertTrue(m, proc.stdout)
                if name == "marked.bin":
                    marked_cycles = int(m.group(1))
                else:
                    baseline_cycles = int(m.group(1))
        self.assertEqual(baseline_cycles, 4)
        self.assertEqual(marked_cycles, 12)
        self.assertEqual(marked_cycles - baseline_cycles,
                         a2gpmark.WRAPPER_ADDED_CYCLES)
        # A strobe pulse is one 4-cycle store.
        strobe = a2gpmark.marker_op("STROBE", "pulse", "apple-iie")
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "strobe.bin"
            path.write_bytes(strobe.bytes + b"\x00")
            proc = subprocess.run(
                [binary, "--load", "main:0x4000:%s" % path,
                 "--pc", "0x4000", "--max-cycles", "1000"],
                capture_output=True, text=True, timeout=30)
            self.assertEqual(proc.returncode, 0, proc.stderr)
            m = re.search(r"HALT=BRK cycles=(\d+)", proc.stdout)
            self.assertEqual(int(m.group(1)), 4)


class CliTests(unittest.TestCase):
    def test_emit_plan_trace_cli_json_and_exit_codes(self):
        r = run_cli("emit", "--marker", "AN0", "--op", "set", "--json")
        self.assertEqual(r.returncode, 0, r.stderr)
        data = json.loads(r.stdout)
        self.assertEqual(data["bytes_hex"], "8D59C0")
        self.assertEqual(data["cycles"], 4)

        r = run_cli("emit", "--marker", "AN0", "--op", "wrapper",
                    "--routine-cycles", "100", "--json")
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(json.loads(r.stdout)["expected_event_delta_cycles"], 104)

        r = run_cli("emit", "--marker", "AN0", "--op", "wrapper", "--syntax", "merlin")
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn("DO TRACE_MARKS", r.stdout)
        self.assertIn("sta $C059", r.stdout)
        self.assertIn("sta $C058", r.stdout)
        self.assertIn("FIN", r.stdout)

        r = run_cli("plan", "--json")
        self.assertEqual(r.returncode, 0, r.stderr)
        plan = json.loads(r.stdout)
        self.assertEqual(plan["selected_pair"], ["AN0", "AN1"])
        r2 = run_cli("plan", "--json")
        self.assertEqual(r.stdout, r2.stdout)

        r = run_cli("trace", EXAMPLE_TRACE, "--json")
        self.assertEqual(r.returncode, 0, r.stderr)
        report = json.loads(r.stdout)
        self.assertEqual(report["per_signal"]["AN0"]["window_count"], 2)
        r2 = run_cli("trace", EXAMPLE_TRACE, "--json")
        self.assertEqual(r.stdout, r2.stdout)
        self.assertIn("AN0", run_cli("trace", EXAMPLE_TRACE).stdout)

        r = run_cli("audit", "--json")
        self.assertEqual(r.returncode, 0, r.stderr)
        audit = json.loads(r.stdout)
        self.assertEqual(audit["schema"], a2gpmark.AUDIT_SCHEMA)
        self.assertEqual(audit["board"], "apple-iie")
        self.assertIn("AN0", audit["markers"])
        self.assertIn("STROBE", audit["inputs"])

        # Fail-closed validation exits 2 with a2gpmark prefix; argparse
        # rejects an unknown --op choice with exit 2 as well.
        for args in (("emit", "--marker", "AN3", "--op", "set"),
                     ("plan", "--board", "apple-iic"),
                     ("trace", "/nonexistent/trace"),
                     ("emit", "--marker", "AN0", "--op", "set", "--board", "bogus")):
            r = run_cli(*args)
            self.assertEqual(r.returncode, 2, (args, r.stdout, r.stderr))
            self.assertIn("a2gpmark:", r.stderr)
        r = run_cli("emit", "--marker", "AN0", "--op", "toggle")
        self.assertEqual(r.returncode, 2, r.stdout)


if __name__ == "__main__":
    unittest.main(verbosity=2)
