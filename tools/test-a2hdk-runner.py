#!/usr/bin/env python3
"""Host unit tests for tools/a2hdk-run.py (A2-2421)."""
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
import importlib.util  # noqa: E402

_spec = importlib.util.spec_from_file_location(
    "a2hdk_run", os.path.join(os.path.dirname(os.path.abspath(__file__)), "a2hdk-run.py"))
runner = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(runner)

TOOLS = os.path.dirname(os.path.abspath(__file__))
TOOL = os.path.join(TOOLS, "a2hdk-run.py")
SCHEMA_TOOL = os.path.join(TOOLS, "a2hdk.py")
EXAMPLE = os.path.join(TOOLS, "a2hdk-example.json")


def example_dev():
    return a2hdk.load_schema(EXAMPLE)


def example_cases():
    return json.loads(a2hdk.emit_cases(example_dev()))


def rw1c_dev():
    doc = json.loads(Path(EXAMPLE).read_text(encoding="utf-8"))
    doc["registers"] = [{"name": "STAT", "offset": 0, "width": 1, "access": "rw1c",
                         "reset": "$FF", "desc": "write-1-to-clear status"}]
    doc["window"] = {"base": "$C080", "span": 16, "slot": 4}
    return a2hdk.parse_schema(doc)


def device_with_registers(registers):
    doc = json.loads(Path(EXAMPLE).read_text(encoding="utf-8"))
    doc["registers"] = registers
    return a2hdk.parse_schema(doc)


class ModelTests(unittest.TestCase):
    def setUp(self):
        self.dev = example_dev()
        self.model = runner.RegisterModel(self.dev)

    def test_reset_values_little_endian(self):
        self.assertEqual(self.model.read(0xC080, 1), 0xA5)
        self.assertEqual(self.model.read(0xC084, 2), 0x0000)

    def test_ro_write_ignored(self):
        self.model.write(0xC080, 1, 0xFF)
        self.assertEqual(self.model.read(0xC080, 1), 0xA5)
        self.model.write(0xC084, 2, 0xFFFF)
        self.assertEqual(self.model.read(0xC084, 2), 0x0000)

    def test_rw_write_replaces_cell(self):
        self.model.write(0xC081, 1, 0xFF)
        self.assertEqual(self.model.read(0xC081, 1), 0xFF)
        self.model.write(0xC081, 1, 0x30)
        self.assertEqual(self.model.read(0xC081, 1), 0x30)

    def test_wo_shadow_and_undefined_read(self):
        self.model.write(0xC082, 1, 0x5A)
        self.assertEqual(self.model.read_shadow(0xC082, 1), 0x5A)
        with self.assertRaises(runner.UndefinedRead):
            self.model.read(0xC082, 1)

    def test_unmapped_read_undefined(self):
        with self.assertRaises(runner.UndefinedRead):
            self.model.read(0xC083, 1)

    def test_width2_little_endian_roundtrip(self):
        doc = json.loads(Path(EXAMPLE).read_text(encoding="utf-8"))
        doc["registers"][3]["access"] = "rw"
        dev = a2hdk.parse_schema(doc)
        model = runner.RegisterModel(dev)
        model.write(0xC084, 2, 0xBEEF)
        self.assertEqual(model.read(0xC084, 2), 0xBEEF)
        self.assertEqual(model.read(0xC085, 1), 0xBE)

    def test_rw1c_write_one_clears(self):
        model = runner.RegisterModel(rw1c_dev())
        self.assertEqual(model.read(0xC080, 1), 0xFF)
        model.write(0xC080, 1, 0x0F)
        self.assertEqual(model.read(0xC080, 1), 0xF0)
        model.write(0xC080, 1, 0x00)
        self.assertEqual(model.read(0xC080, 1), 0xF0)

    def test_side_effects_recorded_on_access(self):
        self.model.read(0xC084, 2)
        self.assertIn(("TICKS", "read", "latch-counter"), self.model.effects)
        self.model.write(0xC082, 1, 0)
        self.assertIn(("STROBE", "write", "start"), self.model.effects)

    def test_reset_restores_state(self):
        self.model.write(0xC081, 1, 0xFF)
        self.model.reset()
        self.assertEqual(self.model.read(0xC081, 1), 0x00)

    def test_mutations(self):
        flipped = runner.RegisterModel(self.dev, mutations=("reset:ID",))
        self.assertEqual(flipped.read(0xC080, 1), 0xA4)
        shifted = runner.RegisterModel(self.dev, mutations=("offset:ID",))
        with self.assertRaises(runner.UndefinedRead):
            shifted.read(0xC080, 1)
        with self.assertRaises(runner.CasesError):
            runner.RegisterModel(self.dev, mutations=("bogus:ID",))
        with self.assertRaises(runner.CasesError):
            runner.RegisterModel(self.dev, mutations=("reset:NOPE",))

    def test_mutated_model_fails_generated_cases(self):
        model = runner.RegisterModel(self.dev, mutations=("reset:ID",))
        report = runner.run_conformance(self.dev, example_cases(), model=model)
        self.assertFalse(report.ok)
        failed_ids = [r["id"] for r in report.failed]
        self.assertIn("SB_TEST.ID.read_reset", failed_ids)


class RunnerTests(unittest.TestCase):
    def setUp(self):
        self.dev = example_dev()
        self.doc = example_cases()
        self.report = runner.run_conformance(self.dev, self.doc)

    def test_example_all_pass(self):
        self.assertTrue(self.report.ok)
        self.assertEqual(self.report.passed, 12)
        self.assertEqual(self.report.failed, [])
        self.assertEqual(len(self.doc["cases"]), 12)
        self.assertEqual({r["status"] for r in self.report.results}, {"pass"})

    def test_case_kinds_all_exercised(self):
        kinds = {r["kind"] for r in self.report.results}
        self.assertEqual(kinds, set(runner.CASE_KINDS))

    def test_negative_controls_all_detected_on_example(self):
        self.assertEqual(len(self.doc["negative_controls"]), 7)
        self.assertEqual({c["status"] for c in self.report.controls}, {"detected"})
        self.assertEqual({c["mutation"] for c in self.report.controls}, {"reset", "offset"})

    def test_deterministic_report(self):
        again = runner.run_conformance(self.dev, example_cases())
        self.assertEqual(self.report.to_dict(), again.to_dict())
        self.assertEqual(json.dumps(self.report.to_dict(), sort_keys=True),
                         json.dumps(again.to_dict(), sort_keys=True))

    def test_report_summary_shape(self):
        data = self.report.to_dict()
        self.assertEqual(data["schema"], "a2hdk-run-report/1")
        self.assertEqual(data["device"], "sb-test")
        self.assertTrue(data["ok"])
        self.assertEqual(data["summary"], {
            "cases": 12, "passed": 12, "failed": 0, "controls": 7,
            "controls_detected": 7, "controls_undetectable": 0,
            "controls_undetected": 0})

    def test_wrong_expect_fails_case_not_crash(self):
        doc = copy.deepcopy(self.doc)
        doc["cases"][0]["expect"] = "0x00"
        report = runner.run_conformance(self.dev, doc)
        self.assertFalse(report.ok)
        self.assertEqual(report.failed[0]["id"], "SB_TEST.ID.read_reset")

    def test_unknown_kind_fails_closed(self):
        doc = copy.deepcopy(self.doc)
        doc["cases"][0]["kind"] = "poke"
        report = runner.run_conformance(self.dev, doc)
        self.assertFalse(report.ok)
        self.assertIn("unknown kind", report.failed[0]["detail"])

    def test_unknown_register_and_addr_mismatch_fail_closed(self):
        doc = copy.deepcopy(self.doc)
        doc["cases"][0]["register"] = "NOPE"
        report = runner.run_conformance(self.dev, doc)
        self.assertIn("unknown register", report.failed[0]["detail"])
        doc = copy.deepcopy(self.doc)
        doc["cases"][0]["addr"] = "0xC081"
        report = runner.run_conformance(self.dev, doc)
        self.assertIn("schema addr", report.failed[0]["detail"])

    def test_bad_hex_and_bool_fail_closed(self):
        doc = copy.deepcopy(self.doc)
        doc["cases"][0]["expect"] = "0xZZ"
        report = runner.run_conformance(self.dev, doc)
        self.assertIn("not an integer", report.failed[0]["detail"])
        doc = copy.deepcopy(self.doc)
        doc["cases"][0]["expect"] = True
        report = runner.run_conformance(self.dev, doc)
        self.assertIn("booleans", report.failed[0]["detail"])

    def test_width_mismatch_fails_closed(self):
        doc = copy.deepcopy(self.doc)
        doc["cases"][0]["width"] = 2
        report = runner.run_conformance(self.dev, doc)
        self.assertIn("width", report.failed[0]["detail"])

    def test_field_mask_case_validates_field_and_mask(self):
        doc = copy.deepcopy(self.doc)
        for c in doc["cases"]:
            if c["kind"] == "field_mask":
                c["field"] = "NOPE"
                break
        report = runner.run_conformance(self.dev, doc)
        self.assertTrue(any("unknown field" in r["detail"] for r in report.failed))

    def test_side_effect_case_detects_missing_effect(self):
        # a one-case doc whose id suffix does not match any fired effect fails
        doc = {"schema": runner.CASES_ID, "device": {}, "window": {},
               "cases": [{"id": "SB_TEST.STROBE.write.bogus", "kind": "side_effect",
                          "register": "STROBE", "addr": "0xC082", "width": 1,
                          "on": "write"}],
               "negative_controls": []}
        report = runner.run_conformance(self.dev, doc)
        self.assertFalse(report.ok)

    def test_read_undefined_case_fails_on_readable_register(self):
        doc = {"schema": runner.CASES_ID, "device": {}, "window": {},
               "cases": [{"id": "SB_TEST.ID.read_undefined", "kind": "read_undefined",
                          "register": "ID", "addr": "0xC080", "width": 1}],
               "negative_controls": []}
        report = runner.run_conformance(self.dev, doc)
        self.assertFalse(report.ok)
        self.assertIn("unexpectedly readable", report.failed[0]["detail"])

    def test_window_base_mismatch_rejected_before_run(self):
        doc = copy.deepcopy(self.doc)
        doc["window"]["base"] = "0xC090"
        with self.assertRaises(runner.CasesError):
            runner.run_conformance(self.dev, doc)

    def test_rw1c_emitted_cases_and_field_order(self):
        dev = device_with_registers([
            {"name": "STAT", "offset": 0, "width": 1, "access": "rw1c", "reset": "$A5"},
            {"name": "CTRL", "offset": 1, "width": 1, "access": "rw1c", "reset": "$00",
             "fields": [{"name": "GO", "lsb": 0, "width": 1}]},
            {"name": "CLR", "offset": 2, "width": 2, "access": "rw1c", "reset": "$1235",
             "fields": [{"name": "LOW", "lsb": 0, "width": 1},
                        {"name": "HIGH", "lsb": 8, "width": 2}],
             "side_effects": {"read": ["latched"], "write": ["cleared"]}},
        ])
        emitted = json.loads(a2hdk.emit_cases(dev))
        report = runner.run_conformance(dev, runner.load_cases(emitted))
        self.assertTrue(report.ok, report.failed)
        self.assertEqual(report.failed, [])
        ids = [r["id"] for r in report.results]
        self.assertLess(ids.index("SB_TEST.CLR.LOW.field_mask"),
                        ids.index("SB_TEST.CLR.write_readback"))
        # Replaying the old generic complement write expectation must fail.
        old_shape = copy.deepcopy(emitted)
        for case in old_shape["cases"]:
            if case["id"] == "SB_TEST.STAT.write_readback":
                case["expect"] = "0x5A"
        self.assertFalse(runner.run_conformance(dev, old_shape).ok)

    def test_wo_field_mask_cases_use_shadow(self):
        dev = device_with_registers([
            {"name": "CMD", "offset": 0, "width": 1, "access": "wo",
             "fields": [{"name": "START", "lsb": 0, "width": 1}]},
            {"name": "DATA", "offset": 2, "width": 2, "access": "wo",
             "fields": [{"name": "LO", "lsb": 0, "width": 1},
                        {"name": "HI", "lsb": 8, "width": 2}]},
        ])
        emitted = json.loads(a2hdk.emit_cases(dev))
        report = runner.run_conformance(dev, runner.load_cases(emitted))
        self.assertTrue(report.ok, report.failed)
        self.assertEqual({r["kind"] for r in report.results},
                         {"read_undefined", "write_readback", "field_mask"})

    def test_strict_integer_forms_reject_underscores_and_signs(self):
        for bad in ("0x1_0", "$A_5", "1_0", "+1"):
            doc = copy.deepcopy(self.doc)
            doc["cases"][0]["expect"] = bad
            report = runner.run_conformance(self.dev, doc)
            self.assertFalse(report.ok)
            self.assertIn("not an integer", report.failed[0]["detail"])

    def test_out_of_range_case_values_fail_closed(self):
        doc = copy.deepcopy(self.doc)
        doc["cases"][0]["expect"] = "0x1A5"
        report = runner.run_conformance(self.dev, doc)
        self.assertFalse(report.ok)
        self.assertIn("out of range", report.failed[0]["detail"])
        doc = copy.deepcopy(self.doc)
        for case in doc["cases"]:
            if case["id"] == "SB_TEST.CTRL.write_readback":
                case["value"] = "0x100"
                break
        report = runner.run_conformance(self.dev, doc)
        self.assertTrue(any("out of range" in r["detail"] for r in report.failed))

    def test_field_mask_rules_and_bad_field_types(self):
        doc = copy.deepcopy(self.doc)
        for case in doc["cases"]:
            if case["kind"] == "field_mask":
                case["expect"] = "0x00"
                break
        report = runner.run_conformance(self.dev, doc)
        self.assertTrue(any("field mask" in r["detail"] for r in report.failed))
        doc = copy.deepcopy(self.doc)
        for case in doc["cases"]:
            if case["kind"] == "field_mask":
                case["field"] = []
                break
        report = runner.run_conformance(self.dev, doc)
        self.assertTrue(any("field must be a string" in r["detail"] for r in report.failed))
        doc = copy.deepcopy(self.doc)
        doc["cases"][0]["register"] = []
        report = runner.run_conformance(self.dev, doc)
        self.assertTrue(any("register must be a string" in r["detail"] for r in report.failed))

    def test_rw1c_field_mask_expect_must_clear_field(self):
        dev = device_with_registers([
            {"name": "STAT", "offset": 0, "width": 1, "access": "rw1c", "reset": "$FF",
             "fields": [{"name": "LOW", "lsb": 0, "width": 1}]},
        ])
        cdoc = json.loads(a2hdk.emit_cases(dev))
        for case in cdoc["cases"]:
            if case["kind"] == "field_mask":
                case["expect"] = "0xFF"
                break
        report = runner.run_conformance(dev, cdoc)
        self.assertTrue(any("leaves field bits set" in r["detail"] for r in report.failed))

    def test_load_cases_strict_structure_and_duplicate_keys(self):
        with tempfile.TemporaryDirectory() as td:
            dup = Path(td) / "dup.json"
            dup.write_text('{"schema":"a2hdk-cases/1","cases":[],"negative_controls":[],"cases":[]}',
                           encoding="utf-8")
            with self.assertRaisesRegex(runner.CasesError, "duplicate key"):
                runner.load_cases(str(dup))
            binary = Path(td) / "binary.json"
            binary.write_bytes(b"\xff\xfe")
            with self.assertRaisesRegex(runner.CasesError, "cannot read"):
                runner.load_cases(str(binary))
        for bad, want in [
            ({"schema": runner.CASES_ID, "cases": [], "negative_controls": []}, "non-empty"),
            ({"schema": runner.CASES_ID, "cases": [], "negative_controls": [], "window": []}, "window"),
            ({"schema": runner.CASES_ID, "cases": [], "negative_controls": [], "device": []}, "device"),
            ({"schema": runner.CASES_ID, "cases": [], "negative_controls": [], "extra": 1}, "unknown key"),
        ]:
            with self.assertRaisesRegex(runner.CasesError, want):
                runner.load_cases(bad)

    def test_run_conformance_rejects_empty_cases_and_window_device_mismatch(self):
        with self.assertRaisesRegex(runner.CasesError, "non-empty"):
            runner.run_conformance(self.dev, {"schema": runner.CASES_ID, "device": {},
                                              "window": {}, "cases": [],
                                              "negative_controls": []})
        for mutate, want in [
            (lambda d: d["window"].__setitem__("span", 8), "window span"),
            (lambda d: d["window"].__setitem__("base", "0xZZ"), "not an integer"),
            (lambda d: d["window"].pop("base"), "expected base and span"),
            (lambda d: d["device"].__setitem__("name", "other"), "device name"),
        ]:
            doc = copy.deepcopy(self.doc)
            mutate(doc)
            with self.assertRaisesRegex(runner.CasesError, want):
                runner.run_conformance(self.dev, doc)
        doc = copy.deepcopy(self.doc)
        doc["window"] = ["x"]
        with self.assertRaisesRegex(runner.CasesError, "cases.window"):
            runner.run_conformance(self.dev, doc)

    def test_control_statuses_and_malformed_controls(self):
        doc = copy.deepcopy(self.doc)
        doc["negative_controls"] = [
            {"id": "bad-expect", "register": "ID", "mutation": "reset",
             "expect_fail_with": "0xZZ"},
            {"id": "bad-reg", "register": [], "mutation": "reset"},
            {"id": "unknown-mut", "register": "ID", "mutation": "bogus"},
        ]
        report = runner.run_conformance(self.dev, doc)
        self.assertFalse(report.ok)
        statuses = {c["id"]: c["status"] for c in report.controls}
        self.assertEqual(statuses, {"bad-expect": "undetected",
                                    "bad-reg": "undetected",
                                    "unknown-mut": "undetected"})
        bad_expect = [c for c in report.controls if c["id"] == "bad-expect"][0]
        self.assertIn("not an integer", bad_expect["detail"])
        doc = copy.deepcopy(self.doc)
        doc["negative_controls"] = [
            {"id": "wo-reset", "register": "STROBE", "mutation": "reset"}]
        report = runner.run_conformance(self.dev, doc)
        self.assertTrue(report.ok)
        self.assertEqual(report.controls[0]["status"], "undetectable")
        self.assertEqual(report.to_dict()["summary"],
                         {"cases": 12, "passed": 12, "failed": 0, "controls": 1,
                          "controls_detected": 0, "controls_undetectable": 1,
                          "controls_undetected": 0})
        doc = copy.deepcopy(self.doc)
        doc["negative_controls"] = [
            {"id": "wrong-alt", "register": "ID", "mutation": "reset",
             "expect_fail_with": "0xA5"}]
        report = runner.run_conformance(self.dev, doc)
        self.assertFalse(report.ok)
        self.assertEqual(report.controls[0]["status"], "undetected")

    def test_load_cases_validation(self):
        with self.assertRaises(runner.CasesError):
            runner.load_cases({"schema": "nope", "cases": [], "negative_controls": []})
        with self.assertRaises(runner.CasesError):
            runner.load_cases({"schema": runner.CASES_ID, "cases": {}})
        with self.assertRaises(runner.CasesError):
            runner.load_cases("/nonexistent/a2hdk.cases.json")
        self.assertEqual(runner.load_cases(example_cases())["schema"], runner.CASES_ID)


class CliTests(unittest.TestCase):
    def run_cli(self, *args, stdin=None):
        return subprocess.run([sys.executable, "-I", "-B", TOOL] + list(args),
                              capture_output=True, text=True, input=stdin)

    def cases_file(self, td):
        path = Path(td) / "sb-test.cases.json"
        path.write_text(a2hdk.emit_cases(example_dev()), encoding="utf-8")
        return str(path)

    def test_cli_ok_text_and_exit0(self):
        with tempfile.TemporaryDirectory() as td:
            proc = self.run_cli("--schema", EXAMPLE, "--cases", self.cases_file(td))
        self.assertEqual(proc.returncode, 0, proc.stderr)
        self.assertIn("12/12 cases pass", proc.stdout)
        self.assertIn("7/7 controls detected", proc.stdout)

    def test_cli_emit_cases_pipeline(self):
        # end-to-end: a2hdk.py --emit cases output feeds the runner verbatim
        emitted = subprocess.run([sys.executable, "-I", "-B", SCHEMA_TOOL, "--schema", EXAMPLE,
                                    "--emit", "cases"], capture_output=True, text=True)
        self.assertEqual(emitted.returncode, 0, emitted.stderr)
        proc = self.run_cli("--schema", EXAMPLE, "--cases", "-", stdin=emitted.stdout)
        self.assertEqual(proc.returncode, 0, proc.stderr)

    def test_cli_json_deterministic(self):
        with tempfile.TemporaryDirectory() as td:
            cases = self.cases_file(td)
            one = self.run_cli("--json", "--schema", EXAMPLE, "--cases", cases)
            two = self.run_cli("--json", "--schema", EXAMPLE, "--cases", cases)
        self.assertEqual(one.returncode, 0, one.stderr)
        self.assertEqual(one.stdout, two.stdout)
        doc = json.loads(one.stdout)
        self.assertTrue(doc["ok"])
        self.assertEqual(doc["summary"]["passed"], 12)

    def test_cli_mutated_model_exits_1(self):
        with tempfile.TemporaryDirectory() as td:
            proc = self.run_cli("--schema", EXAMPLE, "--cases", self.cases_file(td),
                                "--mutate", "reset:ID")
        self.assertEqual(proc.returncode, 1)
        self.assertIn("FAIL SB_TEST.ID.read_reset", proc.stdout)

    def test_cli_bad_cases_schema_and_files_exit_2(self):
        with tempfile.TemporaryDirectory() as td:
            bad = Path(td) / "bad.json"
            bad.write_text(json.dumps({"schema": "nope", "cases": [], "negative_controls": []}))
            proc = self.run_cli("--schema", EXAMPLE, "--cases", str(bad))
            self.assertEqual(proc.returncode, 2)
            proc = self.run_cli("--schema", EXAMPLE, "--cases", "/nonexistent/cases.json")
            self.assertEqual(proc.returncode, 2)
            proc = self.run_cli("--schema", "/nonexistent/schema.json", "--cases", str(bad))
            self.assertEqual(proc.returncode, 2)

    def test_cli_unknown_mutation_exits_2(self):
        with tempfile.TemporaryDirectory() as td:
            proc = self.run_cli("--schema", EXAMPLE, "--cases", self.cases_file(td),
                                "--mutate", "bogus:ID")
        self.assertEqual(proc.returncode, 2)

    def test_cli_rw1c_and_wo_emitted_pipeline_exit0(self):
        doc = json.loads(Path(EXAMPLE).read_text(encoding="utf-8"))
        doc["registers"] = [
            {"name": "STAT", "offset": 0, "width": 1, "access": "rw1c",
             "reset": "$A5", "fields": [{"name": "LOW", "lsb": 0, "width": 1}]},
            {"name": "CMD", "offset": 1, "width": 1, "access": "wo",
             "fields": [{"name": "GO", "lsb": 0, "width": 1}]}]
        with tempfile.TemporaryDirectory() as td:
            schema = Path(td) / "dev.json"
            schema.write_text(json.dumps(doc), encoding="utf-8")
            emitted = subprocess.run(
                [sys.executable, "-I", "-B", SCHEMA_TOOL, "--schema", str(schema),
                 "--emit", "cases"], capture_output=True, text=True)
            self.assertEqual(emitted.returncode, 0, emitted.stderr)
            proc = self.run_cli("--json", "--schema", str(schema),
                                "--cases", "-", stdin=emitted.stdout)
        self.assertEqual(proc.returncode, 0, proc.stderr)
        data = json.loads(proc.stdout)
        self.assertTrue(data["ok"])
        self.assertEqual(data["summary"]["failed"], 0)
        self.assertEqual(data["summary"]["controls_undetected"], 0)

    def test_cli_bad_cases_json_and_empty_exit2(self):
        with tempfile.TemporaryDirectory() as td:
            dup = Path(td) / "dup.json"
            dup.write_text('{"schema":"a2hdk-cases/1","cases":[],"negative_controls":[],"cases":[]}',
                           encoding="utf-8")
            proc = self.run_cli("--schema", EXAMPLE, "--cases", str(dup))
            self.assertEqual(proc.returncode, 2)
            self.assertIn("duplicate key", proc.stderr)
            empty = Path(td) / "empty.json"
            empty.write_text(json.dumps({"schema": runner.CASES_ID, "cases": [],
                                         "negative_controls": []}), encoding="utf-8")
            proc = self.run_cli("--schema", EXAMPLE, "--cases", str(empty))
            self.assertEqual(proc.returncode, 2)
            self.assertIn("non-empty", proc.stderr)

    def test_cli_json_malformed_control_exits_1(self):
        with tempfile.TemporaryDirectory() as td:
            cases = Path(td) / "bad-control.json"
            cdoc = example_cases()
            cdoc["negative_controls"] = [
                {"id": "bad", "register": "ID", "mutation": "reset",
                 "expect_fail_with": "0xZZ"}]
            cases.write_text(json.dumps(cdoc), encoding="utf-8")
            proc = self.run_cli("--json", "--schema", EXAMPLE, "--cases", str(cases))
        self.assertEqual(proc.returncode, 1)
        data = json.loads(proc.stdout)
        self.assertFalse(data["ok"])
        self.assertEqual(data["negative_controls"][0]["status"], "undetected")


if __name__ == "__main__":
    unittest.main(verbosity=2)
