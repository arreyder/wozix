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

    def test_unknown_keys_rejected_at_each_level(self):
        cases = []
        doc = good_doc()
        doc["extra"] = 1
        cases.append((doc, "schema"))
        doc = good_doc()
        doc["device"]["extra"] = 1
        cases.append((doc, "device"))
        doc = good_doc()
        doc["window"]["extra"] = 1
        cases.append((doc, "window"))
        doc = good_doc()
        doc["registers"][0]["extra"] = 1
        cases.append((doc, "ID"))
        doc = good_doc()
        doc["registers"][1]["fields"][0]["extra"] = 1
        cases.append((doc, "CTRL.fields[0]"))
        for doc, context in cases:
            with self.assertRaises(a2hdk.SchemaError) as caught:
                a2hdk.parse_schema(doc)
            self.assertIn(context, str(caught.exception))
            self.assertIn("unknown key", str(caught.exception))

    def test_model_type_and_text_validation(self):
        for bad in (None, 0, False, [], {}):
            doc = good_doc()
            doc["device"]["model"] = bad
            with self.assertRaisesRegex(a2hdk.SchemaError, "device.model"):
                a2hdk.parse_schema(doc)
        doc = good_doc()
        doc["device"]["model"] = "a\nb"
        with self.assertRaisesRegex(a2hdk.SchemaError, "control characters"):
            a2hdk.parse_schema(doc)
        doc = good_doc()
        del doc["device"]["model"]
        self.assertEqual(a2hdk.parse_schema(doc).model, "")
        doc = good_doc()
        doc["device"]["model"] = ""
        self.assertEqual(a2hdk.parse_schema(doc).model, "")

    def test_title_and_description_control_validation(self):
        for bad in ("bad\nline", "bad\x00title", "close */ comment", "   "):
            doc = good_doc()
            doc["device"]["title"] = bad
            with self.assertRaisesRegex(a2hdk.SchemaError, "device.title"):
                a2hdk.parse_schema(doc)
        for bad in ("bad\nline", "bad\x00desc"):
            doc = good_doc()
            doc["registers"][0]["desc"] = bad
            with self.assertRaisesRegex(a2hdk.SchemaError, "ID.desc"):
                a2hdk.parse_schema(doc)
        doc = good_doc()
        doc["registers"][0]["desc"] = ""
        self.assertEqual(a2hdk.parse_schema(doc).registers[0].desc, "")

    def test_side_effect_lists_must_be_nonempty_unique_and_safe(self):
        for bad in ([], ["start", "start"], ["bad name"], ["bad|name"],
                    ["x*/y"], ["1start"]):
            doc = good_doc()
            doc["registers"][2]["side_effects"] = {"write": bad}
            with self.assertRaisesRegex(a2hdk.SchemaError, "side_effects.write"):
                a2hdk.parse_schema(doc)
        doc = good_doc()
        doc["registers"][2]["side_effects"] = {"write": ["start", "clear_irq"]}
        self.assertEqual(a2hdk.parse_schema(doc).registers[2].side_effects["write"],
                         ("start", "clear_irq"))

    def test_explicit_null_fields_and_side_effects_rejected(self):
        doc = good_doc()
        doc["registers"][1]["fields"] = None
        with self.assertRaisesRegex(a2hdk.SchemaError, "CTRL.fields"):
            a2hdk.parse_schema(doc)
        doc = good_doc()
        doc["registers"][2]["side_effects"] = None
        with self.assertRaisesRegex(a2hdk.SchemaError, "STROBE.side_effects"):
            a2hdk.parse_schema(doc)
        doc = good_doc()
        doc["window"]["slot"] = None
        self.assertIsNone(a2hdk.parse_schema(doc).window.slot)

    def test_malformed_integer_strings_rejected(self):
        for bad in ("$", "0x", "$1_0", "0x1_0", "+1", "-1", "$+1",
                    "0x+1", "1 2", ""):
            doc = good_doc()
            doc["registers"][0]["reset"] = bad
            with self.assertRaisesRegex(a2hdk.SchemaError, "not an integer"):
                a2hdk.parse_schema(doc)

    def test_load_schema_rejects_bad_paths_duplicate_keys_and_utf8(self):
        for bad in (None, 123, b"/tmp/a2hdk.json"):
            with self.assertRaisesRegex(a2hdk.SchemaError, "cannot read"):
                a2hdk.load_schema(bad)
        with tempfile.TemporaryDirectory() as td:
            dup = Path(td) / "dup.json"
            dup.write_text('{"schema":"a2hdk-device/1","schema":"a2hdk-device/1"}',
                           encoding="utf-8")
            with self.assertRaisesRegex(a2hdk.SchemaError,
                                        "cannot parse .*duplicate key"):
                a2hdk.load_schema(dup)
            binary = Path(td) / "binary.json"
            binary.write_bytes(b"\xff\xfe")
            with self.assertRaisesRegex(a2hdk.SchemaError, "cannot read"):
                a2hdk.load_schema(binary)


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

    def test_rw1c_cases_use_clear_semantics(self):
        doc = good_doc()
        doc["registers"] = [
            {"name": "STAT", "offset": 0, "width": 1, "access": "rw1c",
             "reset": "$A5"},
            {"name": "CTRL", "offset": 1, "width": 1, "access": "rw1c",
             "reset": "$00", "fields": [{"name": "GO", "lsb": 0, "width": 1}]},
            {"name": "CLR", "offset": 2, "width": 2, "access": "rw1c",
             "reset": "$1235", "fields": [
                 {"name": "LOW", "lsb": 0, "width": 1},
                 {"name": "HIGH", "lsb": 8, "width": 2}]},
        ]
        cases = json.loads(a2hdk.emit_cases(a2hdk.parse_schema(doc)))["cases"]
        by_id = {c["id"]: c for c in cases}
        self.assertEqual(by_id["SB_TEST.STAT.write_readback"]["value"], "0xA5")
        self.assertEqual(by_id["SB_TEST.STAT.write_readback"]["expect"], "0x00")
        self.assertEqual(by_id["SB_TEST.CTRL.write_readback"]["value"], "0x00")
        self.assertEqual(by_id["SB_TEST.CTRL.write_readback"]["expect"], "0x00")
        self.assertEqual(by_id["SB_TEST.CLR.LOW.field_mask"]["expect"], "0x1234")
        self.assertEqual(by_id["SB_TEST.CLR.HIGH.field_mask"]["expect"], "0x1034")
        self.assertEqual(by_id["SB_TEST.CLR.write_readback"]["value"], "0x1034")
        self.assertEqual(by_id["SB_TEST.CLR.write_readback"]["expect"], "0x0000")
        # rw1c field masks must run while reset bits are still set, before the
        # clear-all write_readback.
        ids = [c["id"] for c in cases]
        self.assertLess(ids.index("SB_TEST.CLR.LOW.field_mask"),
                        ids.index("SB_TEST.CLR.write_readback"))
        self.assertLess(ids.index("SB_TEST.CLR.HIGH.field_mask"),
                        ids.index("SB_TEST.CLR.write_readback"))

    def test_wo_field_mask_cases_emitted(self):
        doc = good_doc()
        doc["registers"] = [
            {"name": "CMD", "offset": 0, "width": 1, "access": "wo",
             "fields": [{"name": "START", "lsb": 0, "width": 1}]},
            {"name": "DATA", "offset": 2, "width": 2, "access": "wo",
             "fields": [{"name": "LO", "lsb": 0, "width": 1},
                        {"name": "HI", "lsb": 8, "width": 2}]},
        ]
        cases = json.loads(a2hdk.emit_cases(a2hdk.parse_schema(doc)))["cases"]
        by_id = {c["id"]: c for c in cases}
        self.assertEqual(by_id["SB_TEST.CMD.START.field_mask"]["value"], "0x01")
        self.assertEqual(by_id["SB_TEST.DATA.HI.field_mask"]["value"], "0x0300")
        self.assertIn("SB_TEST.CMD.read_undefined", by_id)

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

    def test_cli_json_check_summary_and_errors(self):
        proc = self.run_cli("--json", "--schema", EXAMPLE, "--check")
        self.assertEqual(proc.returncode, 0, proc.stderr)
        self.assertEqual(proc.stderr, "")
        summary = json.loads(proc.stdout)
        self.assertEqual(summary["status"], "ok")
        self.assertEqual(summary["schema"], "a2hdk-device/1")
        self.assertEqual(summary["device"]["name"], "sb-test")
        self.assertEqual(summary["window"],
                         {"base": "0xC080", "span": 16, "slot": 4})
        self.assertEqual([r["name"] for r in summary["registers"]],
                         ["ID", "CTRL", "STROBE", "TICKS"])
        self.assertIsNone(summary["registers"][2]["reset"])
        proc = self.run_cli("--json", "--schema", "/nonexistent/a2hdk.json")
        self.assertEqual(proc.returncode, 2)
        self.assertEqual(proc.stdout, "")
        self.assertIn("cannot read", json.loads(proc.stderr)["error"])
        with tempfile.TemporaryDirectory() as td:
            bad = Path(td) / "bad.json"
            bad.write_text("{not json", encoding="utf-8")
            proc = self.run_cli("--json", "--schema", str(bad))
            self.assertEqual(proc.returncode, 2)
            self.assertEqual(proc.stdout, "")
            self.assertIn("cannot parse", json.loads(proc.stderr)["error"])

    def test_cli_json_emit_and_emit_all(self):
        proc = self.run_cli("--json", "--schema", EXAMPLE, "--emit", "c")
        self.assertEqual(proc.returncode, 0, proc.stderr)
        doc = json.loads(proc.stdout)
        self.assertEqual(doc["status"], "ok")
        self.assertEqual(doc["format"], "c")
        self.assertEqual(doc["filename"], "a2hdk-sb-test.h")
        self.assertEqual(doc["content"],
                         a2hdk.emit_c(a2hdk.load_schema(EXAMPLE)))
        proc = self.run_cli("--json", "--schema", EXAMPLE, "--emit", "cases")
        self.assertEqual(proc.returncode, 0, proc.stderr)
        self.assertEqual(json.loads(proc.stdout)["filename"],
                         "a2hdk-sb-test.cases.json")
        with tempfile.TemporaryDirectory() as td:
            out = Path(td) / "gen"
            proc = self.run_cli("--json", "--schema", EXAMPLE,
                                "--emit-all", str(out))
            self.assertEqual(proc.returncode, 0, proc.stderr)
            doc = json.loads(proc.stdout)
            self.assertEqual(doc["status"], "ok")
            self.assertEqual(doc["directory"], str(out))
            self.assertEqual(doc["files"], ["a2hdk-sb-test.cases.json",
                                            "a2hdk-sb-test.h",
                                            "a2hdk-sb-test.inc",
                                            "a2hdk-sb-test.md"])
            for name in doc["files"]:
                self.assertTrue((out / name).is_file())

    def test_cli_json_emit_all_write_error(self):
        with tempfile.TemporaryDirectory() as td:
            blocked = Path(td) / "blocked"
            blocked.write_text("not a directory", encoding="utf-8")
            proc = self.run_cli("--json", "--schema", EXAMPLE,
                                "--emit-all", str(blocked))
            self.assertEqual(proc.returncode, 2)
            self.assertEqual(proc.stdout, "")
            self.assertIn("cannot write", json.loads(proc.stderr)["error"])


if __name__ == "__main__":
    unittest.main(verbosity=2)
