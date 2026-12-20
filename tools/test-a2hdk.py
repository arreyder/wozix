#!/usr/bin/env python3
"""Host unit tests for tools/a2hdk.py (A2-2173)."""
from __future__ import annotations

import copy
import json
import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import a2hdk  # noqa: E402

TOOLS = os.path.dirname(os.path.abspath(__file__))
TOOL = os.path.join(TOOLS, "a2hdk.py")
EXAMPLE = os.path.join(TOOLS, "a2hdk-example.json")


def good_doc():
    return json.loads(Path(EXAMPLE).read_text(encoding="utf-8"))


class ValidationTests(unittest.TestCase):
    def test_example_file_validates(self):
        dev = a2hdk.load_schema(EXAMPLE)
        self.assertEqual(dev.name, "sb-test")
        self.assertEqual(dev.window.base, 0xC080)
        self.assertEqual(dev.window.span, 16)
        self.assertEqual(dev.window.slot, 4)
        self.assertEqual([r.name for r in dev.registers_by_offset],
                         ["ID", "CTRL", "STROBE", "TICKS"])

    def test_registers_are_normalized_by_offset(self):
        doc = good_doc()
        doc["registers"] = list(reversed(doc["registers"]))
        dev = a2hdk.parse_schema(doc)
        self.assertEqual([r.name for r in dev.registers],
                         ["ID", "CTRL", "STROBE", "TICKS"])

    def test_schema_id_is_exact(self):
        doc = good_doc()
        doc["schema"] = "a2hdk-device/2"
        with self.assertRaisesRegex(a2hdk.SchemaError, "expected 'a2hdk-device/1'"):
            a2hdk.parse_schema(doc)
        doc["schema"] = 1
        with self.assertRaises(a2hdk.SchemaError):
            a2hdk.parse_schema(doc)

    def test_top_level_must_be_object(self):
        with self.assertRaisesRegex(a2hdk.SchemaError, "expected an object"):
            a2hdk.parse_schema([1, 2])

    def test_device_name_pattern(self):
        for bad in ("Sb-Test", "sb_test", "1sb", "", None):
            doc = good_doc()
            doc["device"]["name"] = bad
            with self.assertRaisesRegex(a2hdk.SchemaError, "device.name"):
                a2hdk.parse_schema(doc)

    def test_device_title_required(self):
        doc = good_doc()
        del doc["device"]["title"]
        with self.assertRaisesRegex(a2hdk.SchemaError, "device.title"):
            a2hdk.parse_schema(doc)

    def test_evidence_enum(self):
        doc = good_doc()
        doc["device"]["evidence"] = "MAYBE"
        with self.assertRaisesRegex(a2hdk.SchemaError, "device.evidence"):
            a2hdk.parse_schema(doc)
        doc["device"]["evidence"] = "PHYSICAL"
        self.assertEqual(a2hdk.parse_schema(doc).evidence, "PHYSICAL")

    def test_window_must_be_in_the_mmio_page(self):
        doc = good_doc()
        doc["window"]["base"] = "$8000"
        with self.assertRaisesRegex(a2hdk.SchemaError, "window.base"):
            a2hdk.parse_schema(doc)
        doc["window"]["base"] = "$D000"
        with self.assertRaisesRegex(a2hdk.SchemaError, "window.base"):
            a2hdk.parse_schema(doc)

    def test_window_must_not_leave_the_page(self):
        doc = good_doc()
        doc["window"]["base"] = "$CFF0"
        doc["window"]["span"] = 32
        with self.assertRaisesRegex(a2hdk.SchemaError, "leaves the"):
            a2hdk.parse_schema(doc)

    def test_window_span_bounds(self):
        for bad in (0, 257):
            doc = good_doc()
            doc["window"]["span"] = bad
            with self.assertRaisesRegex(a2hdk.SchemaError, "window.span"):
                a2hdk.parse_schema(doc)

    def test_window_slot_bounds(self):
        for bad in (0, 8):
            doc = good_doc()
            doc["window"]["slot"] = bad
            with self.assertRaisesRegex(a2hdk.SchemaError, "window.slot"):
                a2hdk.parse_schema(doc)
        doc = good_doc()
        del doc["window"]["slot"]
        self.assertIsNone(a2hdk.parse_schema(doc).window.slot)

    def test_no_registers_rejected(self):
        doc = good_doc()
        doc["registers"] = []
        with self.assertRaisesRegex(a2hdk.SchemaError, "non-empty list"):
            a2hdk.parse_schema(doc)

    def test_duplicate_register_names(self):
        doc = good_doc()
        doc["registers"].append(copy.deepcopy(doc["registers"][0]))
        with self.assertRaisesRegex(a2hdk.SchemaError, "duplicate register name ID"):
            a2hdk.parse_schema(doc)

    def test_register_offset_bounds(self):
        doc = good_doc()
        doc["registers"][0]["offset"] = 16
        with self.assertRaisesRegex(a2hdk.SchemaError, "ID.offset"):
            a2hdk.parse_schema(doc)

    def test_register_must_fit_window(self):
        doc = good_doc()
        doc["registers"].append({"name": "TAIL", "offset": 15, "width": 2,
                                 "access": "ro", "reset": 0})
        with self.assertRaisesRegex(a2hdk.SchemaError, "leaves the 16-byte window"):
            a2hdk.parse_schema(doc)

    def test_width_bounds(self):
        for bad in (0, 3):
            doc = good_doc()
            doc["registers"][0]["width"] = bad
            with self.assertRaisesRegex(a2hdk.SchemaError, "ID.width"):
                a2hdk.parse_schema(doc)

    def test_access_enum(self):
        doc = good_doc()
        doc["registers"][0]["access"] = "read"
        with self.assertRaisesRegex(a2hdk.SchemaError, "ID.access"):
            a2hdk.parse_schema(doc)

    def test_reset_required_for_readable_registers(self):
        doc = good_doc()
        del doc["registers"][0]["reset"]
        with self.assertRaisesRegex(a2hdk.SchemaError, "ID.reset: required"):
            a2hdk.parse_schema(doc)
        dev = a2hdk.parse_schema(good_doc())
        strobe = [r for r in dev.registers if r.name == "STROBE"][0]
        self.assertIsNone(strobe.reset)

    def test_reset_must_fit_width(self):
        doc = good_doc()
        doc["registers"][0]["reset"] = 0x100
        with self.assertRaisesRegex(a2hdk.SchemaError, "ID.reset"):
            a2hdk.parse_schema(doc)

    def test_integer_forms_and_boolean_rejection(self):
        doc = good_doc()
        doc["registers"][0]["reset"] = "165"        # decimal string
        self.assertEqual(a2hdk.parse_schema(doc).registers[0].reset, 165)
        doc["registers"][0]["reset"] = "0xA5"       # 0x prefix
        self.assertEqual(a2hdk.parse_schema(doc).registers[0].reset, 0xA5)
        doc["registers"][0]["reset"] = True         # bool is not an int
        with self.assertRaisesRegex(a2hdk.SchemaError, "booleans are not integers"):
            a2hdk.parse_schema(doc)
        doc["registers"][0]["reset"] = "not-a-number"
        with self.assertRaisesRegex(a2hdk.SchemaError, "not an integer"):
            a2hdk.parse_schema(doc)

    def test_overlapping_registers_rejected(self):
        doc = good_doc()
        doc["registers"].append({"name": "CLASH", "offset": 4, "width": 1,
                                 "access": "ro", "reset": 0})
        with self.assertRaisesRegex(a2hdk.SchemaError, "overlaps"):
            a2hdk.parse_schema(doc)

    def test_field_bounds_and_overlap(self):
        doc = good_doc()
        doc["registers"][1]["fields"][1]["lsb"] = 7
        doc["registers"][1]["fields"][1]["width"] = 2
        with self.assertRaisesRegex(a2hdk.SchemaError, "outside 8-bit register"):
            a2hdk.parse_schema(doc)
        doc = good_doc()
        doc["registers"][1]["fields"].append({"name": "MODE2", "lsb": 5, "width": 1})
        with self.assertRaisesRegex(a2hdk.SchemaError, "overlap"):
            a2hdk.parse_schema(doc)

    def test_field_names_unique_and_pattern(self):
        doc = good_doc()
        doc["registers"][1]["fields"][1]["name"] = "ENABLE"
        with self.assertRaisesRegex(a2hdk.SchemaError, "duplicate field name ENABLE"):
            a2hdk.parse_schema(doc)
        doc = good_doc()
        doc["registers"][1]["fields"][0]["name"] = "enable"
        with self.assertRaisesRegex(a2hdk.SchemaError, "bad identifier"):
            a2hdk.parse_schema(doc)

    def test_side_effect_kinds_and_values(self):
        doc = good_doc()
        doc["registers"][2]["side_effects"] = {"poke": ["start"]}
        with self.assertRaisesRegex(a2hdk.SchemaError, "unknown kind"):
            a2hdk.parse_schema(doc)
        doc = good_doc()
        doc["registers"][2]["side_effects"] = {"write": "start"}
        with self.assertRaisesRegex(a2hdk.SchemaError, "list of names"):
            a2hdk.parse_schema(doc)

    def test_load_schema_errors(self):
        with self.assertRaisesRegex(a2hdk.SchemaError, "cannot read"):
            a2hdk.load_schema("/nonexistent/a2hdk.json")
        with tempfile.TemporaryDirectory() as td:
            bad = Path(td) / "bad.json"
            bad.write_text("{not json", encoding="utf-8")
            with self.assertRaisesRegex(a2hdk.SchemaError, "cannot parse"):
                a2hdk.load_schema(bad)


class EmitTests(unittest.TestCase):
    def setUp(self):
        self.dev = a2hdk.load_schema(EXAMPLE)

    def test_c_header_structure_and_determinism(self):
        text = a2hdk.emit_c(self.dev)
        self.assertEqual(text, a2hdk.emit_c(self.dev))
        self.assertIn("#ifndef A2HDK_SB_TEST_H", text)
        self.assertIn("#define SB_TEST_WINDOW_BASE 0xC080u", text)
        self.assertIn("#define SB_TEST_WINDOW_SPAN 16u", text)
        self.assertIn("#define SB_TEST_SLOT 4u", text)
        self.assertIn("#define SB_TEST_ID (SB_TEST_WINDOW_BASE + 0x00u)", text)
        self.assertIn("#define SB_TEST_TICKS (SB_TEST_WINDOW_BASE + 0x04u)", text)
        self.assertIn("#define SB_TEST_CTRL_ENABLE 0x01u", text)
        self.assertIn("#define SB_TEST_CTRL_MODE 0x30u", text)
        self.assertIn("#define SB_TEST_CTRL_MODE_SHIFT 4", text)
        self.assertIn("/* side effect (write): start */", text)
        self.assertTrue(text.endswith("#endif /* A2HDK_SB_TEST_H */\n"))

    def test_c_header_orders_registers_by_offset(self):
        text = a2hdk.emit_c(self.dev)
        self.assertLess(text.index("SB_TEST_ID "), text.index("SB_TEST_CTRL "))
        self.assertLess(text.index("SB_TEST_CTRL "), text.index("SB_TEST_STROBE "))
        self.assertLess(text.index("SB_TEST_STROBE "), text.index("SB_TEST_TICKS "))

    def test_asm_header(self):
        text = a2hdk.emit_asm(self.dev)
        self.assertEqual(text, a2hdk.emit_asm(self.dev))
        self.assertIn("SB_TEST_WINDOW_BASE = $C080", text)
        self.assertIn("SB_TEST_WINDOW_SPAN = 16", text)
        self.assertIn("SB_TEST_ID = SB_TEST_WINDOW_BASE + $00", text)
        self.assertIn("SB_TEST_TICKS = SB_TEST_WINDOW_BASE + $04", text)
        self.assertIn("SB_TEST_CTRL_MODE = $30", text)

    def test_markdown_map(self):
        text = a2hdk.emit_map(self.dev)
        self.assertIn("| Offset | Addr | Name | Width | Access | Reset | Side effects | Fields |", text)
        self.assertIn("| 0 | `$C080` | `ID` | 1 | ro | `$A5` | - | - |", text)
        self.assertIn("| 4 | `$C084` | `TICKS` | 2 | ro | `$0000` | read:latch-counter | - |", text)
        self.assertIn("write:start", text)
        self.assertIn("MODE(4..5)", text)

    def test_cases_json_rules(self):
        doc = json.loads(a2hdk.emit_cases(self.dev))
        self.assertEqual(doc["schema"], "a2hdk-cases/1")
        self.assertEqual(doc["device"]["name"], "sb-test")
        self.assertEqual(doc["window"], {"base": "0xC080", "span": 16})
        by_id = {c["id"]: c for c in doc["cases"]}
        self.assertEqual(by_id["SB_TEST.ID.read_reset"]["expect"], "0xA5")
        self.assertEqual(by_id["SB_TEST.TICKS.read_reset"]["expect"], "0x0000")
        self.assertEqual(by_id["SB_TEST.ID.write_ignored"]["kind"], "write_ignored")
        self.assertNotIn("SB_TEST.ID.write_readback", by_id)
        self.assertNotIn("SB_TEST.STROBE.read_reset", by_id)
        self.assertEqual(by_id["SB_TEST.STROBE.read_undefined"]["kind"], "read_undefined")
        self.assertIn("SB_TEST.CTRL.MODE.field_mask", by_id)
        self.assertEqual(by_id["SB_TEST.CTRL.MODE.field_mask"]["value"], "0x30")
        self.assertIn("SB_TEST.TICKS.read.latch-counter", by_id)
        self.assertEqual(by_id["SB_TEST.TICKS.read.latch-counter"]["kind"], "side_effect")
        controls = {c["id"]: c for c in doc["negative_controls"]}
        self.assertEqual(controls["SB_TEST.ID.reset_mismatch"]["expect_fail_with"], "0xA4")
        self.assertEqual(controls["SB_TEST.ID.alias_mismatch"]["addr"], "0xC081")
        self.assertNotIn("SB_TEST.STROBE.reset_mismatch", controls)
        self.assertIn("SB_TEST.STROBE.alias_mismatch", controls)

    def test_cases_json_deterministic(self):
        self.assertEqual(a2hdk.emit_cases(self.dev), a2hdk.emit_cases(self.dev))

    def test_emit_all_filenames(self):
        files = a2hdk.emit_all(self.dev)
        self.assertEqual(sorted(files), [
            "a2hdk-sb-test.cases.json", "a2hdk-sb-test.h",
            "a2hdk-sb-test.inc", "a2hdk-sb-test.md"])
        self.assertEqual(files["a2hdk-sb-test.h"], a2hdk.emit_c(self.dev))

    def test_emissions_ignore_input_order(self):
        doc = good_doc()
        doc["registers"] = list(reversed(doc["registers"]))
        dev = a2hdk.parse_schema(doc)
        for emit in (a2hdk.emit_c, a2hdk.emit_asm, a2hdk.emit_map, a2hdk.emit_cases):
            self.assertEqual(emit(dev), emit(self.dev))


class CliTests(unittest.TestCase):
    def run_cli(self, *args):
        return subprocess.run([sys.executable, "-I", "-B", TOOL] + list(args),
                              capture_output=True, text=True)

    def test_check_ok(self):
        proc = self.run_cli("--schema", EXAMPLE, "--check")
        self.assertEqual(proc.returncode, 0, proc.stderr)
        self.assertIn("a2hdk: sb-test ok: 4 register(s) in $C080-$C08F, HOST", proc.stdout)

    def test_check_default_mode(self):
        self.assertEqual(self.run_cli("--schema", EXAMPLE).returncode, 0)

    def test_bad_schema_exits_2(self):
        with tempfile.TemporaryDirectory() as td:
            bad = Path(td) / "bad.json"
            doc = good_doc()
            doc["window"]["base"] = "$1234"
            bad.write_text(json.dumps(doc), encoding="utf-8")
            proc = self.run_cli("--schema", str(bad))
            self.assertEqual(proc.returncode, 2)
            self.assertTrue(proc.stderr.startswith("a2hdk: "), proc.stderr)

    def test_missing_schema_file_exits_2(self):
        proc = self.run_cli("--schema", "/nonexistent/a2hdk.json")
        self.assertEqual(proc.returncode, 2)
        self.assertIn("cannot read", proc.stderr)

    def test_emit_stdout(self):
        proc = self.run_cli("--schema", EXAMPLE, "--emit", "c")
        self.assertEqual(proc.returncode, 0, proc.stderr)
        self.assertIn("#define SB_TEST_ID", proc.stdout)
        proc = self.run_cli("--schema", EXAMPLE, "--emit", "cases")
        self.assertEqual(json.loads(proc.stdout)["schema"], "a2hdk-cases/1")

    def test_emit_all_is_deterministic(self):
        with tempfile.TemporaryDirectory() as td:
            out1, out2 = Path(td) / "one", Path(td) / "two"
            for out in (out1, out2):
                proc = self.run_cli("--schema", EXAMPLE, "--emit-all", str(out))
                self.assertEqual(proc.returncode, 0, proc.stderr)
            names = sorted(p.name for p in out1.iterdir())
            self.assertEqual(names, ["a2hdk-sb-test.cases.json", "a2hdk-sb-test.h",
                                     "a2hdk-sb-test.inc", "a2hdk-sb-test.md"])
            for name in names:
                self.assertEqual((out1 / name).read_bytes(), (out2 / name).read_bytes(),
                                 name)

    def test_emit_all_creates_parent_dirs(self):
        with tempfile.TemporaryDirectory() as td:
            out = Path(td) / "nested" / "gen"
            proc = self.run_cli("--schema", EXAMPLE, "--emit-all", str(out))
            self.assertEqual(proc.returncode, 0, proc.stderr)
            self.assertTrue((out / "a2hdk-sb-test.h").is_file())

    def test_usage_error_exits_2(self):
        proc = self.run_cli()
        self.assertEqual(proc.returncode, 2)
        self.assertIn("usage", proc.stderr.lower())

    def test_check_and_emit_are_mutually_exclusive(self):
        proc = self.run_cli("--schema", EXAMPLE, "--check", "--emit", "c")
        self.assertEqual(proc.returncode, 2)

    def test_malformed_json_exits_2(self):
        with tempfile.TemporaryDirectory() as td:
            bad = Path(td) / "bad.json"
            bad.write_text("{not json", encoding="utf-8")
            proc = self.run_cli("--schema", str(bad))
            self.assertEqual(proc.returncode, 2)
            self.assertIn("cannot parse", proc.stderr)

    def test_unknown_emit_format_exits_2(self):
        proc = self.run_cli("--schema", EXAMPLE, "--emit", "bogus")
        self.assertEqual(proc.returncode, 2)
        self.assertIn("invalid choice", proc.stderr)


if __name__ == "__main__":
    unittest.main(verbosity=2)
