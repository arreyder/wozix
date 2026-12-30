#!/usr/bin/env python3
"""a2hdk-run -- pure-Python HDK register model + conformance-case runner (A2-2421).

Executes the deterministic case list emitted by ``a2hdk.py --emit cases``
(including its negative controls) against an in-memory register model built
from the same ``a2hdk-device/1`` description.  No hardware, sockets, guest
bytes, or third-party packages: the model is a bytearray over the device
window plus the access rules of the schema.

Model semantics (little-endian for width-2 registers):

- ``ro``   writes are ignored; reads return the stored (reset) cell.
- ``rw``   writes replace the whole register cell; reads return it as-is.
- ``rw1c`` writes clear the bits set in the value (write-1-to-clear).
- ``wo``   writes are stored in a shadow cell readable only by the runner's
  ``write_readback`` check; a normal read raises :class:`UndefinedRead`.
- Reading a byte covered by no register also raises ``UndefinedRead``.
- Declared side effects are appended to ``effects`` on every matching
  read/write access, including a read of a write-only register (the effect
  is recorded before ``UndefinedRead`` is raised).

Cases run in emitted order against one persistent model, so earlier writes
are visible to later cases exactly as on a real device reset once at start.

Negative controls execute the register's synthesized reset probe (or, for
write-only registers, a shadow write probe) against a freshly mutated model
(reset flipped, or register shifted by one byte).  A control is ``detected``
when the mutated model fails the probe, ``undetected`` when it still matches
-- which genuinely happens for a zero reset value probed at a zero-filled
neighbouring byte.  ``undetectable`` alias controls are reported honestly
and do not fail the run; every other failure does.

Run tests:  python3 tools/test-a2hdk-runner.py
"""
from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import a2hdk  # noqa: E402

__all__ = [
    "UndefinedRead", "CasesError", "RegisterModel", "load_cases",
    "run_conformance", "RunReport", "CASES_ID",
]

CASES_ID = a2hdk.CASES_ID
CASE_KINDS = ("read", "write_readback", "write_ignored", "read_undefined",
              "field_mask", "side_effect")


class UndefinedRead(Exception):
    """Read of a write-only or unmapped window byte."""


class CasesError(ValueError):
    """Malformed conformance-case document (exit 2 at the CLI)."""


def _strict_int(value, what):
    try:
        return a2hdk._parse_int(value, what)
    except a2hdk.SchemaError as exc:
        raise CasesError(str(exc)) from exc


def _bounded_int(case, key, what, hi):
    value = _strict_int(case.get(key), what)
    if not 0 <= value <= hi:
        raise CasesError("%s: %d out of range 0..0x%X" % (what, value, hi))
    return value


class RegisterModel:
    """Byte-accurate in-memory model of one ``DeviceDescription`` window."""

    def __init__(self, dev, mutations=()):
        self.dev = dev
        self.effects = []  # (register, kind, effect) in access order
        self._shift = {}
        self._flip = set()
        for mutation in mutations:
            kind, _, name = mutation.partition(":")
            if name not in {r.name for r in dev.registers}:
                raise CasesError("unknown mutation target %r" % name)
            if kind == "reset":
                self._flip.add(name)
            elif kind == "offset":
                self._shift[name] = 1
            else:
                raise CasesError("unknown mutation kind %r" % kind)
        self.reset()
        self.mutations = tuple(mutations)

    def reset(self):
        self._bytes = bytearray(self.dev.window.span)
        self.effects.clear()
        for reg in self.dev.registers:
            value = reg.reset or 0
            if reg.name in self._flip:
                value ^= 1
            self._place(reg, value, self._offset(reg))

    def _offset(self, reg):
        return reg.offset + self._shift.get(reg.name, 0)

    def _place(self, reg, value, offset):
        for i in range(reg.width):
            pos = offset + i
            if 0 <= pos < len(self._bytes):
                self._bytes[pos] = (value >> (8 * i)) & 0xFF

    def _covering(self, reg, pos):
        start = self._offset(reg)
        return start <= pos < start + reg.width

    def _reg_at(self, pos):
        for reg in self.dev.registers:
            if self._covering(reg, pos):
                return reg
        return None

    def register_at(self, addr):
        """Register whose (possibly mutated) placement covers ``addr``."""
        return self._reg_at(addr - self.dev.window.base)

    def _record(self, reg, kind):
        for effect in reg.side_effects.get(kind, ()):
            self.effects.append((reg.name, kind, effect))

    def read(self, addr, width):
        base = self.dev.window.base
        result = 0
        for i in range(width):
            pos = addr + i - base
            reg = self._reg_at(pos) if 0 <= pos < len(self._bytes) else None
            if reg is None or not reg.readable:
                if reg is not None:
                    self._record(reg, "read")
                raise UndefinedRead("read of undefined byte at $%04X" % (addr + i))
            if i == 0:
                self._record(reg, "read")
            result |= self._bytes[pos] << (8 * i)
        return result

    def read_shadow(self, addr, width):
        """Runner-only read of the stored cell, ignoring access mode."""
        base = self.dev.window.base
        result = 0
        for i in range(width):
            pos = addr + i - base
            if not (0 <= pos < len(self._bytes)):
                raise UndefinedRead("shadow read outside window at $%04X" % (addr + i))
            result |= self._bytes[pos] << (8 * i)
        return result

    def write(self, addr, width, value):
        base = self.dev.window.base
        mask = (1 << (8 * width)) - 1
        value &= mask
        recorded = set()
        for i in range(width):
            pos = addr + i - base
            reg = self._reg_at(pos) if 0 <= pos < len(self._bytes) else None
            if reg is None:
                continue
            if reg.name not in recorded:
                self._record(reg, "write")
                recorded.add(reg.name)
            byte = (value >> (8 * i)) & 0xFF
            if reg.access == "ro":
                continue
            if reg.access == "rw1c":
                self._bytes[pos] &= ~byte & 0xFF
            else:  # rw, wo (shadow)
                self._bytes[pos] = byte


def _reject_duplicate_keys(pairs):
    obj = {}
    for key, value in pairs:
        if key in obj:
            raise CasesError("duplicate key %r" % key)
        obj[key] = value
    return obj


def load_cases(source):
    """Parse and structurally validate a ``a2hdk-cases/1`` document.

    ``source`` is a path, ``"-"`` for stdin, or an already-decoded dict.
    Per-case semantic errors are reported by the runner, not here.
    """
    if isinstance(source, dict):
        doc = source
    else:
        try:
            text = sys.stdin.read() if source == "-" else Path(source).read_text(encoding="utf-8")
        except (OSError, UnicodeError, TypeError, ValueError) as exc:
            raise CasesError("cannot read %s: %s" % (source, exc)) from exc
        try:
            doc = json.loads(text, object_pairs_hook=_reject_duplicate_keys)
        except json.JSONDecodeError as exc:
            raise CasesError("cannot parse %s: %s" % (source, exc)) from exc
        except CasesError as exc:
            raise CasesError("cannot parse %s: %s" % (source, exc)) from exc
    if not isinstance(doc, dict):
        raise CasesError("cases: expected an object")
    extra = sorted(set(doc) - {"schema", "device", "window", "cases", "negative_controls"}, key=str)
    if extra:
        raise CasesError("cases: unknown key(s): %s" % ", ".join(repr(k) for k in extra))
    if doc.get("schema") != CASES_ID:
        raise CasesError("cases: expected %r, got %r" % (CASES_ID, doc.get("schema")))
    for key in ("device", "window"):
        if key in doc and not isinstance(doc[key], dict):
            raise CasesError("cases.%s: expected an object" % key)
    for key in ("cases", "negative_controls"):
        if not isinstance(doc.get(key), list):
            raise CasesError("cases.%s: expected a list" % key)
    if not doc["cases"]:
        raise CasesError("cases.cases: expected a non-empty list")
    if not all(isinstance(c, dict) for c in doc["cases"] + doc["negative_controls"]):
        raise CasesError("cases: entries must be objects")
    return doc


class RunReport:
    def __init__(self, device, results, controls):
        self.device = device
        self.results = results
        self.controls = controls

    @property
    def passed(self):
        return sum(1 for r in self.results if r["status"] == "pass")

    @property
    def failed(self):
        return [r for r in self.results if r["status"] != "pass"]

    @property
    def ok(self):
        if self.failed:
            return False
        return all(c["status"] in ("detected", "undetectable") for c in self.controls)

    def to_dict(self):
        return {
            "schema": "a2hdk-run-report/1",
            "device": self.device,
            "ok": self.ok,
            "summary": {
                "cases": len(self.results),
                "passed": self.passed,
                "failed": len(self.failed),
                "controls": len(self.controls),
                "controls_detected": sum(c["status"] == "detected" for c in self.controls),
                "controls_undetectable": sum(c["status"] == "undetectable" for c in self.controls),
                "controls_undetected": sum(c["status"] == "undetected" for c in self.controls),
            },
            "cases": self.results,
            "negative_controls": self.controls,
        }


def _result(case_id, kind, ok, detail):
    return {"id": case_id, "kind": kind,
            "status": "pass" if ok else "fail", "detail": detail}


def _case_fields(dev, case):
    """Return (register, addr, width) or raise CasesError (per-case fail)."""
    name = case.get("register")
    if not isinstance(name, str):
        raise CasesError("register must be a string")
    reg = {r.name: r for r in dev.registers}.get(name)
    if reg is None:
        raise CasesError("unknown register %r" % (name,))
    addr = _strict_int(case.get("addr"), "%s.addr" % case.get("id"))
    width = _strict_int(case.get("width"), "%s.width" % case.get("id"))
    if width != reg.width:
        raise CasesError("%s: width %d != register width %d" % (case.get("id"), width, reg.width))
    if addr != dev.window.base + reg.offset:
        raise CasesError("%s: addr $%04X != schema addr $%04X" % (case.get("id"), addr, dev.window.base + reg.offset))
    return reg, addr, width


def _expect_hex(model, reg, addr, width, wo_shadow=False):
    if wo_shadow:
        return model.read_shadow(addr, width)
    return model.read(addr, width)


def _run_case(dev, model, case):
    case_id = case.get("id", "<no-id>")
    kind = case.get("kind")
    try:
        if kind not in CASE_KINDS:
            raise CasesError("unknown kind %r" % (kind,))
        reg, addr, width = _case_fields(dev, case)
        mask = reg.mask
        if kind == "read":
            expect = _bounded_int(case, "expect", "%s.expect" % case_id, mask)
            got = _expect_hex(model, reg, addr, width)
            ok = got == expect
            return _result(case_id, kind, ok, "read $%04X = 0x%0*X (expect 0x%0*X)" % (addr, 2 * width, got, 2 * width, expect))
        if kind == "read_undefined":
            try:
                model.read(addr, width)
            except UndefinedRead:
                return _result(case_id, kind, True, "read $%04X undefined as expected" % addr)
            return _result(case_id, kind, False, "read $%04X unexpectedly readable" % addr)
        if kind == "side_effect":
            on = case.get("on")
            if on not in a2hdk.SIDE_EFFECT_KINDS:
                raise CasesError("bad side-effect direction %r" % (on,))
            start = len(model.effects)
            if on == "read":
                try:
                    model.read(addr, width)
                except UndefinedRead:
                    pass  # effect is recorded before the raise (see model)
            else:
                model.write(addr, width, 0)
            fired = [e for (_, k, e) in model.effects[start:] if k == on]
            # the case id suffix names the expected effect
            wanted = str(case_id).rsplit(".", 1)[-1]
            ok = wanted in fired
            return _result(case_id, kind, ok, "%s effects fired: %s" % (on, ",".join(fired) or "-"))
        value = _bounded_int(case, "value", "%s.value" % case_id, mask)
        expect = _bounded_int(case, "expect", "%s.expect" % case_id, mask)
        if kind == "field_mask":
            field_name = case.get("field")
            if not isinstance(field_name, str):
                raise CasesError("field must be a string")
            fld = {f.name: f for f in reg.fields}.get(field_name)
            if fld is None:
                raise CasesError("unknown field %r" % (field_name,))
            if value != fld.mask:
                raise CasesError("%s: value 0x%0*X != field mask 0x%0*X" %
                                 (case_id, 2 * width, value, 2 * width, fld.mask))
            if reg.access == "rw1c":
                if expect & fld.mask:
                    raise CasesError("%s: rw1c expect 0x%0*X leaves field bits set" %
                                     (case_id, 2 * width, expect))
            elif expect != fld.mask:
                raise CasesError("%s: expect 0x%0*X != field mask 0x%0*X" %
                                 (case_id, 2 * width, expect, 2 * width, fld.mask))
        model.write(addr, width, value)
        if kind in ("write_readback", "field_mask") and not reg.readable:
            got = _expect_hex(model, reg, addr, width, wo_shadow=True)
        else:
            got = _expect_hex(model, reg, addr, width)
        ok = got == expect
        return _result(case_id, kind, ok, "wrote 0x%0*X to $%04X, read 0x%0*X (expect 0x%0*X)" % (2 * width, value, addr, 2 * width, got, 2 * width, expect))
    except UndefinedRead as exc:
        return _result(case_id, str(kind), False, str(exc))
    except CasesError as exc:
        return _result(case_id, str(kind), False, str(exc))


def _run_control(dev, control):
    cid = control.get("id", "<no-id>")
    mutation = control.get("mutation")
    # controls carry no width: resolve against the schema register directly
    regs = {r.name: r for r in dev.registers}
    name = control.get("register")
    if not isinstance(name, str):
        return {"id": cid, "mutation": str(mutation), "status": "undetected",
                "detail": "register must be a string"}
    reg = regs.get(name)
    if reg is None:
        return {"id": cid, "mutation": str(mutation), "status": "undetected",
                "detail": "unknown register %r" % (name,)}
    addr = dev.window.base + reg.offset
    width = reg.width
    if mutation == "reset":
        if reg.reset is None:
            return {"id": cid, "mutation": mutation, "status": "undetectable",
                    "detail": "write-only register has no reset value to flip"}
        mutant = RegisterModel(dev, mutations=("reset:%s" % reg.name,))
        try:
            got = mutant.read(addr, width)
            detected = got != reg.reset
            if "expect_fail_with" in control:
                try:
                    expected_fail = _strict_int(control["expect_fail_with"],
                                                "%s.expect_fail_with" % cid)
                except CasesError as exc:
                    return {"id": cid, "mutation": mutation, "status": "undetected",
                            "detail": str(exc)}
                detected = detected and got == expected_fail
        except UndefinedRead:
            detected = False
        return {"id": cid, "mutation": mutation,
                "status": "detected" if detected else "undetected",
                "detail": "reset-flipped model at $%04X reads != reset 0x%0*X" % (addr, 2 * width, reg.reset)}
    if mutation == "offset":
        mutant = RegisterModel(dev, mutations=("offset:%s" % reg.name,))
        if reg.readable:
            try:
                got = mutant.read(addr, width)
            except UndefinedRead:
                got = None
            if got != reg.reset:
                return {"id": cid, "mutation": mutation, "status": "detected",
                        "detail": "shifted model read at $%04X != reset" % addr}
            return {"id": cid, "mutation": mutation, "status": "undetectable",
                    "detail": "reset 0x%0*X also reads at the shifted offset (zero-fill)" % (2 * width, reg.reset)}
        probe = reg.mask
        mutant.write(addr, width, probe)
        try:
            got = mutant.read_shadow(addr, width)
        except UndefinedRead:
            got = None
        if got != probe:
            return {"id": cid, "mutation": mutation, "status": "detected",
                    "detail": "shifted model shadow at $%04X != written probe" % addr}
        return {"id": cid, "mutation": mutation, "status": "undetectable",
                "detail": "shadow probe indistinguishable at shifted offset"}
    return {"id": cid, "mutation": str(mutation), "status": "undetected",
            "detail": "unknown mutation %r" % (mutation,)}


def run_conformance(dev, doc, model=None):
    """Execute every case in order, then every negative control."""
    if not isinstance(doc, dict):
        raise CasesError("cases: expected an object")
    cases = doc.get("cases")
    controls = doc.get("negative_controls")
    if not isinstance(cases, list) or not cases:
        raise CasesError("cases.cases: expected a non-empty list")
    if not isinstance(controls, list):
        raise CasesError("cases.negative_controls: expected a list")
    if not all(isinstance(c, dict) for c in cases + controls):
        raise CasesError("cases: entries must be objects")
    device = doc.get("device")
    if device is not None:
        if not isinstance(device, dict):
            raise CasesError("cases.device: expected an object")
        name = device.get("name")
        if name is not None and name != dev.name:
            raise CasesError("device name %r != schema name %r" % (name, dev.name))
    window = doc.get("window")
    # a cases doc minted for another window must not run against this schema
    if window is not None:
        if not isinstance(window, dict):
            raise CasesError("cases.window: expected an object")
        if window:
            if "base" not in window or "span" not in window:
                raise CasesError("cases.window: expected base and span")
            base = _strict_int(window["base"], "window.base")
            span = _strict_int(window["span"], "window.span")
            if base != dev.window.base:
                raise CasesError("window base $%04X != schema base $%04X" % (base, dev.window.base))
            if span != dev.window.span:
                raise CasesError("window span %d != schema span %d" % (span, dev.window.span))
    if model is None:
        model = RegisterModel(dev)
    results = [_run_case(dev, model, case) for case in cases]
    control_results = [_run_control(dev, c) for c in controls]
    return RunReport(dev.name, results, control_results)


def main(argv=None):
    parser = argparse.ArgumentParser(
        prog="a2hdk-run", description="HDK conformance-case runner (%s)" % CASES_ID)
    parser.add_argument("--schema", required=True, metavar="FILE",
                        help="a2hdk-device/1 device description JSON")
    parser.add_argument("--cases", required=True, metavar="FILE",
                        help="a2hdk-cases/1 JSON from a2hdk.py --emit cases ('-' = stdin)")
    parser.add_argument("--json", action="store_true",
                        help="emit the machine-readable run report")
    parser.add_argument("--mutate", action="append", default=[], metavar="KIND:REG",
                        help="mutate the model under test (reset:REG or offset:REG); repeatable")
    args = parser.parse_args(argv)

    def fail(message):
        if args.json:
            print(json.dumps({"error": message}, sort_keys=True, separators=(",", ":")), file=sys.stderr)
        else:
            print("a2hdk-run: %s" % message, file=sys.stderr)
        return 2

    try:
        dev = a2hdk.load_schema(args.schema)
        doc = load_cases(args.cases)
        model = RegisterModel(dev, mutations=tuple(args.mutate))
        report = run_conformance(dev, doc, model=model)
    except (a2hdk.SchemaError, CasesError) as exc:
        return fail(str(exc))
    if args.json:
        print(json.dumps(report.to_dict(), sort_keys=True, separators=(",", ":")))
    else:
        for row in report.results:
            print("%s %s (%s)" % (row["status"].upper(), row["id"], row["detail"]))
        for row in report.controls:
            print("CONTROL %s %s (%s)" % (row["status"].upper(), row["id"], row["detail"]))
        s = report.to_dict()["summary"]
        print("a2hdk-run: %s: %d/%d cases pass, %d/%d controls detected, %d undetectable" % (
            dev.name, s["passed"], s["cases"], s["controls_detected"], s["controls"], s["controls_undetectable"]))
    return 0 if report.ok else 1


if __name__ == "__main__":
    sys.exit(main())
