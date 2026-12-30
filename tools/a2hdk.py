#!/usr/bin/env python3
"""a2hdk -- minimal stdlib-only HDK device register schema reference (A2-2173).

Host reference for the declarative register schema of the Wozix Hardware
Development Kit (GitHub issue #11, HDK-P1 "Declarative register schema").
It turns one versioned JSON device description into deterministic C and
ca65/llvm-mos headers, a Markdown register map, and a register conformance
case list with negative controls.

Nothing here touches hardware, sockets, or the guest: the schema is an
allowlist, reads of side-effecting registers are annotated (never probed),
and every emission is a pure function of the parsed description.

Schema: ``a2hdk-device/1`` (see docs/architecture/a2hdk.md).

Run tests:  python3 tools/test-a2hdk.py
"""
from __future__ import annotations

import argparse
import json
import re
import sys
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any

__all__ = [
    "SchemaError", "Field", "Register", "Window", "DeviceDescription",
    "parse_schema", "load_schema",
    "emit_c", "emit_asm", "emit_map", "emit_cases", "emit_all",
    "SCHEMA_ID", "CASES_ID", "ACCESS_MODES", "SIDE_EFFECT_KINDS",
    "MMIO_LO", "MMIO_HI", "MAX_WINDOW_SPAN",
]

SCHEMA_ID = "a2hdk-device/1"
CASES_ID = "a2hdk-cases/1"
ACCESS_MODES = ("ro", "wo", "rw", "rw1c")
SIDE_EFFECT_KINDS = ("read", "write")
MMIO_LO = 0xC000
MMIO_HI = 0xD000
MAX_WINDOW_SPAN = 256

_NAME_RE = re.compile(r"^[A-Z][A-Z0-9_]*$")
_DEVICE_RE = re.compile(r"^[a-z][a-z0-9-]*$")
_EFFECT_RE = re.compile(r"^[A-Za-z][A-Za-z0-9_-]*$")


class SchemaError(ValueError):
    """Invalid device description (schema, register, or field level)."""


def _parse_int(value: Any, what: str) -> int:
    """Parse a JSON int or an ``$C080`` / ``0xC080`` / ``C080`` / ``128`` string."""
    if isinstance(value, bool):
        raise SchemaError("%s: booleans are not integers" % what)
    if isinstance(value, int):
        return value
    if isinstance(value, str):
        text = value.strip()
        if text.startswith("$"):
            digits = text[1:]
            if re.match(r"^[0-9A-Fa-f]+$", digits):
                return int(digits, 16)
        elif text.lower().startswith("0x"):
            digits = text[2:]
            if re.match(r"^[0-9A-Fa-f]+$", digits):
                return int(digits, 16)
        elif re.match(r"^[0-9]+$", text):
            return int(text, 10)
        elif re.match(r"^[0-9A-Fa-f]+$", text):
            return int(text, 16)
    raise SchemaError("%s: not an integer: %r" % (what, value))


def _require_int(value: Any, what: str, lo: int, hi: int) -> int:
    number = _parse_int(value, what)
    if not lo <= number <= hi:
        raise SchemaError("%s: %d out of range %d..%d" % (what, number, lo, hi))
    return number


def _require_ident(value: Any, what: str, pattern: re.Pattern) -> str:
    if not isinstance(value, str) or not pattern.match(value):
        raise SchemaError("%s: bad identifier: %r" % (what, value))
    return value


def _require_keys(obj: dict, allowed: set, what: str) -> None:
    extra = sorted((key for key in obj if key not in allowed), key=str)
    if extra:
        raise SchemaError("%s: unknown key(s): %s" %
                          (what, ", ".join(repr(key) for key in extra)))


def _require_text(value: Any, what: str, allow_empty: bool = False,
                  comment_safe: bool = False) -> str:
    if not isinstance(value, str) or (not allow_empty and not value.strip()):
        if allow_empty:
            raise SchemaError("%s: expected a string" % what)
        raise SchemaError("%s: expected a non-empty string" % what)
    if any(ord(ch) < 0x20 or ord(ch) == 0x7F for ch in value):
        raise SchemaError("%s: control characters are not allowed" % what)
    if comment_safe and "*/" in value:
        raise SchemaError("%s: must not contain '*/'" % what)
    return value


def _require_str(value: Any, what: str, comment_safe: bool = False) -> str:
    return _require_text(value, what, allow_empty=False,
                         comment_safe=comment_safe)


@dataclass(frozen=True)
class Field:
    """One bit field inside a register."""

    name: str
    lsb: int
    width: int

    @property
    def mask(self) -> int:
        return ((1 << self.width) - 1) << self.lsb

    @property
    def shift(self) -> int:
        return self.lsb


@dataclass(frozen=True)
class Register:
    """One register in the window (offset is relative to the window base)."""

    name: str
    offset: int
    width: int
    access: str
    reset: "int | None"
    fields: tuple = ()
    side_effects: dict = field(default_factory=dict)
    desc: str = ""

    @property
    def end(self) -> int:
        return self.offset + self.width

    @property
    def mask(self) -> int:
        return (1 << (8 * self.width)) - 1

    @property
    def readable(self) -> bool:
        return self.access in ("ro", "rw", "rw1c")

    @property
    def writable(self) -> bool:
        return self.access in ("wo", "rw", "rw1c")


@dataclass(frozen=True)
class Window:
    """The card's slot-relative MMIO window: base address plus span."""

    base: int
    span: int
    slot: "int | None" = None

    @property
    def end(self) -> int:
        return self.base + self.span


@dataclass(frozen=True)
class DeviceDescription:
    """A parsed, validated ``a2hdk-device/1`` description."""

    name: str
    title: str
    evidence: str
    model: str
    window: Window
    registers: tuple

    @property
    def registers_by_offset(self) -> tuple:
        return tuple(sorted(self.registers, key=lambda r: (r.offset, r.name)))

    @property
    def guard(self) -> str:
        return "A2HDK_%s_H" % self.name.upper().replace("-", "_")

    @property
    def prefix(self) -> str:
        return self.name.upper().replace("-", "_")


def _parse_fields(raw: Any, reg_name: str, width: int) -> tuple:
    if raw is None:
        return ()
    if not isinstance(raw, list):
        raise SchemaError("%s.fields: expected a list" % reg_name)
    fields = []
    seen = set()
    for index, item in enumerate(raw):
        what = "%s.fields[%d]" % (reg_name, index)
        if not isinstance(item, dict):
            raise SchemaError("%s: expected an object" % what)
        _require_keys(item, {"name", "lsb", "width"}, what)
        name = _require_ident(item.get("name"), what + ".name", _NAME_RE)
        if name in seen:
            raise SchemaError("%s: duplicate field name %s" % (reg_name, name))
        seen.add(name)
        bits = 8 * width
        lsb = _require_int(item.get("lsb"), what + ".lsb", 0, bits - 1)
        fwidth = _require_int(item.get("width"), what + ".width", 1, bits)
        if lsb + fwidth > bits:
            raise SchemaError("%s: field %s spans bits %d..%d outside %d-bit "
                              "register" % (reg_name, name, lsb, lsb + fwidth - 1, bits))
        fields.append(Field(name=name, lsb=lsb, width=fwidth))
    for i, left in enumerate(fields):
        for right in fields[i + 1:]:
            if left.mask & right.mask:
                raise SchemaError("%s: fields %s and %s overlap" %
                                  (reg_name, left.name, right.name))
    return tuple(fields)


def _parse_side_effects(raw: Any, reg_name: str) -> dict:
    if raw is None:
        return {}
    if not isinstance(raw, dict):
        raise SchemaError("%s.side_effects: expected an object" % reg_name)
    effects = {}
    for kind, items in raw.items():
        if kind not in SIDE_EFFECT_KINDS:
            raise SchemaError("%s.side_effects: unknown kind %r (allowed: %s)" %
                              (reg_name, kind, ", ".join(SIDE_EFFECT_KINDS)))
        if (not isinstance(items, list) or not items or
                not all(isinstance(i, str) and i for i in items)):
            raise SchemaError("%s.side_effects.%s: expected a non-empty list of names" %
                              (reg_name, kind))
        names = []
        seen = set()
        for item in items:
            if not _EFFECT_RE.match(item):
                raise SchemaError("%s.side_effects.%s: bad effect name: %r" %
                                  (reg_name, kind, item))
            if item in seen:
                raise SchemaError("%s.side_effects.%s: duplicate effect name %s" %
                                  (reg_name, kind, item))
            seen.add(item)
            names.append(item)
        effects[kind] = tuple(names)
    return effects


def parse_schema(doc: Any) -> DeviceDescription:
    """Validate a decoded ``a2hdk-device/1`` object and normalize it."""
    if not isinstance(doc, dict):
        raise SchemaError("schema: expected an object")
    _require_keys(doc, {"schema", "device", "window", "registers"}, "schema")
    if doc.get("schema") != SCHEMA_ID:
        raise SchemaError("schema: expected %r, got %r" % (SCHEMA_ID, doc.get("schema")))

    device = doc.get("device")
    if not isinstance(device, dict):
        raise SchemaError("device: expected an object")
    _require_keys(device, {"name", "title", "evidence", "model"}, "device")
    name = _require_ident(device.get("name"), "device.name", _DEVICE_RE)
    title = _require_str(device.get("title"), "device.title", comment_safe=True)
    evidence = device.get("evidence", "HOST")
    if evidence not in ("HOST", "EMU", "PHYSICAL"):
        raise SchemaError("device.evidence: expected HOST, EMU or PHYSICAL")
    model = device.get("model", "")
    if not isinstance(model, str):
        raise SchemaError("device.model: expected a string")
    if model:
        model = _require_text(model, "device.model")

    raw_window = doc.get("window")
    if not isinstance(raw_window, dict):
        raise SchemaError("window: expected an object")
    _require_keys(raw_window, {"base", "span", "slot"}, "window")
    base = _require_int(raw_window.get("base"), "window.base", MMIO_LO, MMIO_HI - 1)
    span = _require_int(raw_window.get("span"), "window.span", 1, MAX_WINDOW_SPAN)
    if base + span > MMIO_HI:
        raise SchemaError("window: base $%04X + span %d leaves the $C000-$CFFF "
                          "page" % (base, span))
    slot = raw_window.get("slot")
    if slot is not None:
        slot = _require_int(slot, "window.slot", 1, 7)
    window = Window(base=base, span=span, slot=slot)

    raw_registers = doc.get("registers")
    if not isinstance(raw_registers, list) or not raw_registers:
        raise SchemaError("registers: expected a non-empty list")
    registers = []
    seen = set()
    for index, item in enumerate(raw_registers):
        what = "registers[%d]" % index
        if not isinstance(item, dict):
            raise SchemaError("%s: expected an object" % what)
        reg_name = _require_ident(item.get("name"), what + ".name", _NAME_RE)
        _require_keys(item, {"name", "offset", "width", "access", "reset",
                             "fields", "side_effects", "desc"}, reg_name)
        if reg_name in seen:
            raise SchemaError("registers: duplicate register name %s" % reg_name)
        seen.add(reg_name)
        offset = _require_int(item.get("offset"), reg_name + ".offset", 0, span - 1)
        width = _require_int(item.get("width"), reg_name + ".width", 1, 2)
        if offset + width > span:
            raise SchemaError("%s: register at offset %d (width %d) leaves the "
                              "%d-byte window" % (reg_name, offset, width, span))
        access = item.get("access")
        if access not in ACCESS_MODES:
            raise SchemaError("%s.access: expected one of %s, got %r" %
                              (reg_name, ", ".join(ACCESS_MODES), access))
        bits = 8 * width
        raw_reset = item.get("reset")
        if raw_reset is None:
            if access != "wo":
                raise SchemaError("%s.reset: required for a readable register" % reg_name)
            reset = None
        else:
            reset = _require_int(raw_reset, reg_name + ".reset", 0, (1 << bits) - 1)
        if "fields" in item and item["fields"] is None:
            raise SchemaError("%s.fields: expected a list" % reg_name)
        if "side_effects" in item and item["side_effects"] is None:
            raise SchemaError("%s.side_effects: expected an object" % reg_name)
        fields = _parse_fields(item.get("fields"), reg_name, width)
        effects = _parse_side_effects(item.get("side_effects"), reg_name)
        desc = item.get("desc", "")
        if not isinstance(desc, str):
            raise SchemaError("%s.desc: expected a string" % reg_name)
        desc = _require_text(desc, reg_name + ".desc", allow_empty=True)
        registers.append(Register(name=reg_name, offset=offset, width=width,
                                  access=access, reset=reset, fields=fields,
                                  side_effects=effects, desc=desc))

    ordered = sorted(registers, key=lambda r: (r.offset, r.name))
    for left, right in zip(ordered, ordered[1:]):
        if right.offset < left.end:
            raise SchemaError("registers: %s at offset %d (width %d) overlaps %s "
                              "at offset %d" % (left.name, left.offset, left.width,
                                                right.name, right.offset))
    return DeviceDescription(name=name, title=title, evidence=evidence, model=model,
                             window=window, registers=tuple(ordered))


def _reject_duplicate_keys(pairs):
    obj = {}
    for key, value in pairs:
        if key in obj:
            raise SchemaError("duplicate key %r" % key)
        obj[key] = value
    return obj


def load_schema(path: "str | Path") -> DeviceDescription:
    """Read and validate a device description file."""
    try:
        text = Path(path).read_text(encoding="utf-8")
    except (OSError, UnicodeError, TypeError, ValueError) as exc:
        raise SchemaError("cannot read %s: %s" % (path, exc)) from exc
    try:
        doc = json.loads(text, object_pairs_hook=_reject_duplicate_keys)
    except json.JSONDecodeError as exc:
        raise SchemaError("cannot parse %s: %s" % (path, exc)) from exc
    except SchemaError as exc:
        raise SchemaError("cannot parse %s: %s" % (path, exc)) from exc
    return parse_schema(doc)


def _comment(dev: DeviceDescription) -> str:
    return ("generated by tools/a2hdk.py from a %s description -- do not edit" %
            SCHEMA_ID)


def emit_c(dev: DeviceDescription) -> str:
    """Emit a C header (registers sorted by offset)."""
    lines = ["/* a2hdk: %s (%s) -- %s */" % (dev.name, dev.title, _comment(dev)),
             "#ifndef %s" % dev.guard,
             "#define %s" % dev.guard,
             "",
             "#define %s_WINDOW_BASE 0x%04Xu" % (dev.prefix, dev.window.base),
             "#define %s_WINDOW_SPAN %du" % (dev.prefix, dev.window.span)]
    if dev.window.slot is not None:
        lines.append("#define %s_SLOT %du" % (dev.prefix, dev.window.slot))
    lines.append("")
    for reg in dev.registers_by_offset:
        note = "%s, %d byte(s)" % (reg.access, reg.width)
        if reg.reset is not None:
            note += ", reset 0x%0*X" % (2 * reg.width, reg.reset)
        lines.append("#define %s_%s (%s_WINDOW_BASE + 0x%02Xu)  /* %s */" %
                     (dev.prefix, reg.name, dev.prefix, reg.offset, note))
        for fld in reg.fields:
            lines.append("#define %s_%s_%s 0x%0*Xu  /* bits %d..%d */" %
                         (dev.prefix, reg.name, fld.name, 2 * reg.width, fld.mask,
                          fld.lsb, fld.lsb + fld.width - 1))
            lines.append("#define %s_%s_%s_SHIFT %d" %
                         (dev.prefix, reg.name, fld.name, fld.shift))
        for kind in SIDE_EFFECT_KINDS:
            for effect in reg.side_effects.get(kind, ()):
                lines.append("/* side effect (%s): %s */" % (kind, effect))
    lines += ["", "#endif /* %s */" % dev.guard, ""]
    return "\n".join(lines)


def emit_asm(dev: DeviceDescription) -> str:
    """Emit a ca65/llvm-mos include file (registers sorted by offset)."""
    lines = ["; a2hdk: %s (%s) -- %s" % (dev.name, dev.title, _comment(dev)),
             "%s_WINDOW_BASE = $%04X" % (dev.prefix, dev.window.base),
             "%s_WINDOW_SPAN = %d" % (dev.prefix, dev.window.span)]
    if dev.window.slot is not None:
        lines.append("%s_SLOT = %d" % (dev.prefix, dev.window.slot))
    lines.append("")
    for reg in dev.registers_by_offset:
        lines.append("%s_%s = %s_WINDOW_BASE + $%02X  ; %s, %d byte(s)" %
                     (dev.prefix, reg.name, dev.prefix, reg.offset, reg.access, reg.width))
        for fld in reg.fields:
            lines.append("%s_%s_%s = $%0*X  ; bits %d..%d" %
                         (dev.prefix, reg.name, fld.name, 2 * reg.width, fld.mask,
                          fld.lsb, fld.lsb + fld.width - 1))
    lines.append("")
    return "\n".join(lines)


def emit_map(dev: DeviceDescription) -> str:
    """Emit a Markdown register map."""
    lines = ["# %s device register map (generated by tools/a2hdk.py)" % dev.name,
             "",
             "- **Device:** %s" % dev.title,
             "- **Schema:** `%s`" % SCHEMA_ID,
             "- **Evidence tier:** %s" % dev.evidence,
             "- **Window:** `$%04X-$%04X` (%d bytes%s)" %
             (dev.window.base, dev.window.end - 1, dev.window.span,
              ", slot %d" % dev.window.slot if dev.window.slot is not None else ""),
             "",
             "| Offset | Addr | Name | Width | Access | Reset | Side effects | Fields |",
             "|---:|---|---|---:|---|---:|---|---|"]
    for reg in dev.registers_by_offset:
        effects = ", ".join("%s:%s" % (kind, "/".join(reg.side_effects[kind]))
                            for kind in SIDE_EFFECT_KINDS if kind in reg.side_effects)
        fields = ", ".join("%s(%d..%d)" % (f.name, f.lsb, f.lsb + f.width - 1)
                           for f in reg.fields)
        reset = "-" if reg.reset is None else "`$%0*X`" % (2 * reg.width, reg.reset)
        lines.append("| %d | `$%04X` | `%s` | %d | %s | %s | %s | %s |" %
                     (reg.offset, dev.window.base + reg.offset, reg.name, reg.width,
                      reg.access, reset, effects or "-", fields or "-"))
    if dev.model:
        lines += ["", "Model: `%s`." % dev.model]
    lines.append("")
    return "\n".join(lines)


def _hex(value: int, width: int) -> str:
    return "0x%0*X" % (2 * width, value)


def emit_cases(dev: DeviceDescription) -> str:
    """Emit a deterministic register conformance case list (JSON text).

    Cases are the allowlisted reads/writes a future model or firmware can
    execute; negative controls are single-field mutations that must fail a
    correct implementation.  Side-effecting registers only ever appear as
    annotated cases -- the generator never produces a blind probe.
    """
    cases = []
    controls = []
    for reg in dev.registers_by_offset:
        addr = _hex(dev.window.base + reg.offset, 2)
        base_id = "%s.%s" % (dev.prefix, reg.name)
        if reg.readable:
            cases.append({
                "id": base_id + ".read_reset",
                "kind": "read",
                "register": reg.name,
                "addr": addr,
                "width": reg.width,
                "expect": _hex(reg.reset, reg.width),
                "note": "reset value",
            })
        if reg.access == "rw1c":
            # Write-1-to-clear can only clear bits already set, never set
            # them. Test each field while the reset bits are still present,
            # tracking the expected cell, then clear the remaining set bits.
            state = reg.reset
            for fld in reg.fields:
                after = state & ~fld.mask & reg.mask
                cases.append({
                    "id": "%s.%s.field_mask" % (base_id, fld.name),
                    "kind": "field_mask",
                    "register": reg.name,
                    "field": fld.name,
                    "addr": addr,
                    "width": reg.width,
                    "value": _hex(fld.mask, reg.width),
                    "expect": _hex(after, reg.width),
                    "note": "bits %d..%d; rw1c clears written-1 bits" %
                            (fld.lsb, fld.lsb + fld.width - 1),
                })
                state = after
            cases.append({
                "id": base_id + ".write_readback",
                "kind": "write_readback",
                "register": reg.name,
                "addr": addr,
                "width": reg.width,
                "value": _hex(state, reg.width),
                "expect": _hex(0, reg.width),
                "note": "rw1c write-1-to-clear remaining bits",
            })
        else:
            if reg.writable:
                value = ((~reg.reset) & reg.mask) if reg.reset is not None else reg.mask
                cases.append({
                    "id": base_id + ".write_readback",
                    "kind": "write_readback",
                    "register": reg.name,
                    "addr": addr,
                    "width": reg.width,
                    "value": _hex(value, reg.width),
                    "expect": _hex(value, reg.width),
                    "note": "rw round-trip" if reg.access != "wo" else "write strobe",
                })
            if not reg.writable:
                cases.append({
                    "id": base_id + ".write_ignored",
                    "kind": "write_ignored",
                    "register": reg.name,
                    "addr": addr,
                    "width": reg.width,
                    "value": _hex(reg.mask, reg.width),
                    "expect": _hex(reg.reset, reg.width),
                    "note": "read-only register must ignore writes",
                })
            if not reg.readable:
                cases.append({
                    "id": base_id + ".read_undefined",
                    "kind": "read_undefined",
                    "register": reg.name,
                    "addr": addr,
                    "width": reg.width,
                    "note": "write-only register: no read case is generated",
                })
            for fld in reg.fields:
                if not reg.writable:
                    continue
                cases.append({
                    "id": "%s.%s.field_mask" % (base_id, fld.name),
                    "kind": "field_mask",
                    "register": reg.name,
                    "field": fld.name,
                    "addr": addr,
                    "width": reg.width,
                    "value": _hex(fld.mask, reg.width),
                    "expect": _hex(fld.mask, reg.width),
                    "note": "bits %d..%d" % (fld.lsb, fld.lsb + fld.width - 1),
                })
        for kind in SIDE_EFFECT_KINDS:
            for effect in reg.side_effects.get(kind, ()):
                cases.append({
                    "id": "%s.%s.%s" % (base_id, kind, effect),
                    "kind": "side_effect",
                    "register": reg.name,
                    "addr": addr,
                    "width": reg.width,
                    "on": kind,
                    "note": "allowlisted side effect: %s" % effect,
                })
        if reg.readable:
            flipped = reg.reset ^ 1
            controls.append({
                "id": base_id + ".reset_mismatch",
                "register": reg.name,
                "addr": addr,
                "mutation": "reset",
                "expect_fail_with": _hex(flipped, reg.width),
                "note": "a model that uses reset^1 must not match the conformance run",
            })
        controls.append({
            "id": base_id + ".alias_mismatch",
            "register": reg.name,
            "addr": _hex(dev.window.base + reg.offset + 1, 2),
            "mutation": "offset",
            "note": "a model at the aliased offset must not match %s" % addr,
        })
    doc = {
        "schema": CASES_ID,
        "device": {"name": dev.name, "title": dev.title, "evidence": dev.evidence},
        "window": {"base": _hex(dev.window.base, 2), "span": dev.window.span},
        "cases": cases,
        "negative_controls": controls,
    }
    return json.dumps(doc, indent=2, sort_keys=True) + "\n"


EMITTERS = {
    "c": emit_c,
    "asm": emit_asm,
    "map": emit_map,
    "cases": emit_cases,
}

EMIT_FILENAMES = {
    "c": "a2hdk-%s.h",
    "asm": "a2hdk-%s.inc",
    "map": "a2hdk-%s.md",
    "cases": "a2hdk-%s.cases.json",
}


def _summary(dev: DeviceDescription) -> dict:
    return {
        "schema": SCHEMA_ID,
        "status": "ok",
        "device": {
            "name": dev.name,
            "title": dev.title,
            "evidence": dev.evidence,
            "model": dev.model,
        },
        "window": {
            "base": _hex(dev.window.base, 2),
            "span": dev.window.span,
            "slot": dev.window.slot,
        },
        "registers": [
            {
                "name": reg.name,
                "offset": reg.offset,
                "width": reg.width,
                "access": reg.access,
                "reset": None if reg.reset is None else _hex(reg.reset, reg.width),
            }
            for reg in dev.registers_by_offset
        ],
    }


def emit_all(dev: DeviceDescription) -> dict:
    """Return the four canonical emissions keyed by file name."""
    return {
        "a2hdk-%s.h" % dev.name: emit_c(dev),
        "a2hdk-%s.inc" % dev.name: emit_asm(dev),
        "a2hdk-%s.md" % dev.name: emit_map(dev),
        "a2hdk-%s.cases.json" % dev.name: emit_cases(dev),
    }


def main(argv: "list | None" = None) -> int:
    parser = argparse.ArgumentParser(
        prog="a2hdk", description="HDK device register schema reference (%s)" % SCHEMA_ID)
    parser.add_argument("--schema", required=True, metavar="FILE",
                        help="device description JSON")
    parser.add_argument("--json", action="store_true",
                        help="emit machine-readable JSON (summary, emissions, errors)")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--check", action="store_true",
                      help="validate only (default)")
    mode.add_argument("--emit", choices=sorted(EMITTERS), metavar="FORMAT",
                      help="emit one format to stdout")
    mode.add_argument("--emit-all", metavar="DIR",
                      help="write the four canonical files into DIR")
    args = parser.parse_args(argv)

    def emit_json(obj):
        print(json.dumps(obj, sort_keys=True, separators=(",", ":")))

    def fail(message):
        if args.json:
            print(json.dumps({"error": message}, sort_keys=True,
                             separators=(",", ":")), file=sys.stderr)
        else:
            print("a2hdk: %s" % message, file=sys.stderr)
        return 2

    try:
        dev = load_schema(args.schema)
    except SchemaError as exc:
        return fail(str(exc))
    if args.emit:
        text = EMITTERS[args.emit](dev)
        if args.json:
            emit_json({"status": "ok", "schema": SCHEMA_ID,
                       "device": dev.name, "format": args.emit,
                       "filename": EMIT_FILENAMES[args.emit] % dev.name,
                       "content": text})
        else:
            sys.stdout.write(text)
        return 0
    if args.emit_all:
        out = Path(args.emit_all)
        try:
            out.mkdir(parents=True, exist_ok=True)
            files = emit_all(dev)
            for name, text in sorted(files.items()):
                (out / name).write_text(text, encoding="utf-8")
        except (OSError, ValueError, TypeError) as exc:
            return fail("cannot write %s: %s" % (out, exc))
        if args.json:
            emit_json({"status": "ok", "schema": SCHEMA_ID,
                       "device": dev.name, "directory": str(out),
                       "files": sorted(files)})
        return 0
    if args.json:
        emit_json(_summary(dev))
    else:
        print("a2hdk: %s ok: %d register(s) in $%04X-$%04X, %s" %
              (dev.name, len(dev.registers), dev.window.base, dev.window.end - 1,
               dev.evidence))
    return 0


if __name__ == "__main__":
    sys.exit(main())
