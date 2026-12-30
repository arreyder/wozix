#!/usr/bin/env python3
"""a2zm -- minimal Z-machine (Version 3) host reference for a 64K-class guest.

Host reference interpreter for docs/architecture/a2zm.md.  It reads a
self-contained Version 3 story image (maximum 64 KiB, the 64K-class story
budget), executes a deliberately bounded subset of the Version 3 instruction
set, and buffers text output.  It is an oracle for a future 6502/65C02 guest
implementation, not a complete Infocom interpreter.

Supported core:
    * Version 3 header/story validation, dynamic/static/high memory model
    * 16-bit stack, local/global variables, routine calls and returns
    * branches, jumps, signed/unsigned arithmetic, bitwise logic
    * Z-text decoding (A0/A1/A2 alphabets, abbreviations, inline strings)
    * Version 3 objects: attributes, parent/sibling/child tree, properties
    * byte/word arrays (loadb/loadw/storeb/storew)
    * line input (sread) with Version 3 dictionary tokenisation/parse buffer
    * deterministic random (seedable), text-only screen model, verify/restart
    * host-backed v3 save/restore snapshots (MemorySaveStore/FileSaveStore)
    * story header/layout validator (validate_story / --validate) and
      deterministic headless JSON transcripts (--json, --input-file)

Unsupported Version 3 instructions and save/restore without a configured save
store raise ZmError; there is no silent no-op for an unknown opcode.  Strict
errors are always ZmError.  CLI exit codes: 0 = normal story end or valid
story validation, 1 = ZmError runtime/strict error or invalid story,
2 = usage or story/input file I/O error.

Run tests:  python3 tools/test-a2zm.py
"""
from __future__ import annotations

import argparse
import base64
import hashlib
import json
import os
import random
import sys
import tempfile
from dataclasses import dataclass, field

__all__ = [
    "ZmError", "Interpreter", "decode_ztext", "encode_ztext",
    "validate_story", "MemorySaveStore", "FileSaveStore",
    "STORY_INFO_FORMAT", "SAVE_FORMAT", "TRANSCRIPT_FORMAT",
    "MAX_STORY_BYTES", "HEADER_SIZE", "MAX_STACK", "MAX_CALL_DEPTH",
    "MAX_STEPS", "MAX_OUTPUT_CHARS", "MAX_TEXT_DEPTH", "MAX_TEXT_CHARS",
    "DEFAULT_SEED", "V3_DICT_ENTRY_BYTES", "A0", "A1", "A2",
]

# ---------------------------------------------------------------------------
# 64K-class sizing limits.  A Version 3 story is byte-addressed with 16-bit
# direct addresses; this reference caps the story image at 64 KiB and fails
# closed on stack/call/output/step overruns.
# ---------------------------------------------------------------------------
MAX_STORY_BYTES = 65536
HEADER_SIZE = 64
MAX_STACK = 1024             # 1024 x 16-bit cells = 2 KiB
MAX_CALL_DEPTH = 64          # active routines including top level
MAX_STEPS = 100000           # deterministic execution guard
MAX_OUTPUT_CHARS = 65536     # captured host output cap (64 KiB)
MAX_TEXT_DEPTH = 16          # nested abbreviation expansion depth
MAX_TEXT_CHARS = 65536       # decoded text cap per string (64 KiB)
DEFAULT_SEED = 0xA2
V3_DICT_ENTRY_BYTES = 4      # conventional v3 entry: 6 z-chars / 2 words
STORY_INFO_FORMAT = "a2zm-story-v1"
SAVE_FORMAT = "a2zm-save-v1"
TRANSCRIPT_FORMAT = "a2zm-transcript-v1"

A0 = "abcdefghijklmnopqrstuvwxyz"
A1 = "ABCDEFGHIJKLMNOPQRSTUVWXYZ"
A2 = " \n0123456789.,!?_#'\"/\\-:()"
assert len(A0) == 26 and len(A1) == 26 and len(A2) == 26
ALPHABETS = (A0, A1, A2)


class ZmError(Exception):
    """Any malformed story, strict runtime violation, or unsupported op."""


def _jsonable(value):
    """Convert nested tuples (random.getstate) to JSON-serializable lists."""
    if isinstance(value, tuple):
        return [_jsonable(v) for v in value]
    if isinstance(value, list):
        return [_jsonable(v) for v in value]
    return value


def _tuplize(value):
    """Inverse of _jsonable for random.setstate()."""
    if isinstance(value, list):
        return tuple(_tuplize(v) for v in value)
    return value


class MemorySaveStore:
    """Single-slot in-memory save store for tests and host embedding."""

    def __init__(self):
        self._state = None

    def write(self, state) -> None:
        try:
            self._state = json.loads(
                json.dumps(state, sort_keys=True, separators=(",", ":")))
        except (TypeError, ValueError) as exc:
            raise ZmError(f"save state is not serializable: {exc}")

    def read(self):
        if self._state is None:
            return None
        return json.loads(json.dumps(self._state))


class FileSaveStore:
    """Single-slot deterministic JSON save store for the headless CLI.

    Writes atomically in the destination directory.  A missing file is a
    restore failure (None); malformed JSON or I/O errors are strict ZmError.
    """

    def __init__(self, path):
        if not isinstance(path, (str, os.PathLike)) or not os.fspath(path):
            raise ZmError("save path must be a non-empty path")
        self.path = os.fspath(path)

    def write(self, state) -> None:
        data = json.dumps(state, sort_keys=True, indent=2) + "\n"
        parent = os.path.dirname(os.path.abspath(self.path))
        tmp = None
        try:
            fd, tmp = tempfile.mkstemp(
                prefix="." + os.path.basename(self.path) + ".", dir=parent)
            with os.fdopen(fd, "w", encoding="utf-8") as fh:
                fh.write(data)
                fh.flush()
                os.fsync(fh.fileno())
            os.replace(tmp, self.path)
            tmp = None
        except OSError as exc:
            raise ZmError(f"save failed: {exc}")
        finally:
            if tmp is not None:
                try:
                    os.unlink(tmp)
                except OSError:
                    pass

    def read(self):
        try:
            with open(self.path, "r", encoding="utf-8") as fh:
                raw = fh.read()
        except FileNotFoundError:
            return None
        except OSError as exc:
            raise ZmError(f"restore failed reading save state: {exc}")
        try:
            state = json.loads(raw)
        except (TypeError, ValueError) as exc:
            raise ZmError(f"restore failed: invalid save state JSON: {exc}")
        if not isinstance(state, dict):
            raise ZmError("restore failed: save state is not a JSON object")
        return state


# ---------------------------------------------------------------------------
# Z-text decoding
# ---------------------------------------------------------------------------
def _ztext_decode(mem, addr: int, abbr_table: int, depth: int = 0) -> tuple[str, int]:
    """Decode a Z-text string at byte address addr.

    Returns (text, next_addr), where next_addr is the first byte after the
    last 16-bit word (the end bit is the top bit of each word).  Version 3
    packed abbreviation string addresses are word addresses (value * 2).
    """
    if depth > MAX_TEXT_DEPTH:
        raise ZmError("abbreviation expansion depth exceeded")
    if addr < 0 or addr + 2 > len(mem):
        raise ZmError(f"Z-text address out of bounds: 0x{addr:04x}")
    zchars: list[int] = []
    p = addr
    while True:
        if p + 2 > len(mem):
            raise ZmError("unterminated Z-text string")
        word = (mem[p] << 8) | mem[p + 1]
        p += 2
        zchars.extend(((word >> 10) & 0x1F, (word >> 5) & 0x1F, word & 0x1F))
        if word & 0x8000:
            break
        if len(zchars) > MAX_TEXT_CHARS:
            raise ZmError("Z-text string exceeds text limit")
    out: list[str] = []
    out_len = 0
    shift = 0
    i = 0
    while i < len(zchars):
        z = zchars[i]
        i += 1
        if z == 0:
            out.append(" ")
            out_len += 1
            shift = 0
        elif z in (1, 2, 3):
            if i >= len(zchars):
                raise ZmError("truncated abbreviation escape in Z-text")
            idx = (z - 1) * 32 + zchars[i]
            i += 1
            if abbr_table == 0:
                raise ZmError("abbreviation used without an abbreviations table")
            if idx < 0 or idx >= 96:
                raise ZmError("abbreviation index out of range")
            entry = abbr_table + 2 * idx
            if entry + 2 > len(mem):
                raise ZmError("abbreviation table entry out of bounds")
            word_addr = (mem[entry] << 8) | mem[entry + 1]
            sub, _unused = _ztext_decode(mem, word_addr * 2, abbr_table, depth + 1)
            out.append(sub)
            out_len += len(sub)
            shift = 0
        elif z == 4:
            shift = 1
        elif z == 5:
            shift = 2
        else:
            out.append(ALPHABETS[shift][z - 6])
            out_len += 1
            shift = 0
        if out_len > MAX_TEXT_CHARS:
            raise ZmError("decoded Z-text exceeds text limit")
    return "".join(out), p


def decode_ztext(mem, addr: int, abbr_table: int = 0) -> str:
    """Public helper: decode Z-text at byte address addr into a string."""
    return _ztext_decode(mem, addr, abbr_table)[0]


def _encode_zchars(text: str) -> list[int]:
    """Encode ASCII text into Z-characters (no abbreviations)."""
    zchars: list[int] = []
    for ch in text:
        if ch == " ":
            zchars.append(0)
        elif "a" <= ch <= "z":
            zchars.append(6 + ord(ch) - ord("a"))
        elif "A" <= ch <= "Z":
            zchars.extend((4, 6 + ord(ch) - ord("A")))
        elif ch in A2:
            zchars.extend((5, 6 + A2.index(ch)))
        else:
            raise ZmError(f"character not encodable in Z-text: {ch!r}")
        if len(zchars) > MAX_TEXT_CHARS:
            raise ZmError("encoded Z-text exceeds text limit")
    return zchars


def encode_ztext(text: str) -> bytes:
    """Encode ASCII text as an end-marked Z-text string (even byte count)."""
    zchars = _encode_zchars(text)
    if not zchars:
        zchars = [5, 5, 5]
    pad = (-len(zchars)) % 3
    zchars.extend([5] * pad)
    out = bytearray()
    for i in range(0, len(zchars), 3):
        word = (zchars[i] << 10) | (zchars[i + 1] << 5) | zchars[i + 2]
        if i + 3 == len(zchars):
            word |= 0x8000
        out.extend(((word >> 8) & 0xFF, word & 0xFF))
    return bytes(out)


def _signed16(value: int) -> int:
    value &= 0xFFFF
    return value - 0x10000 if value & 0x8000 else value


# ---------------------------------------------------------------------------
# Interpreter
# ---------------------------------------------------------------------------
@dataclass
class _Frame:
    locals: list[int] = field(default_factory=list)
    return_pc: int | None = None
    result_var: int | None = None


# Instruction metadata: (form, opcode) -> (stores?, branches?)
_STORE_1OP = {0x01, 0x02, 0x03, 0x04, 0x0E, 0x0F}
_BRANCH_1OP = {0x00, 0x01, 0x02}
_SUPPORTED_1OP = {
    0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07,
    0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F,
}
_STORE_2OP = {
    0x08, 0x09, 0x0F, 0x10, 0x11, 0x12, 0x13,
    0x14, 0x15, 0x16, 0x17, 0x18,
}
_BRANCH_2OP = {0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x0A}
_SUPPORTED_2OP = set(range(0x01, 0x19))
_SUPPORTED_0OP = {
    0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07,
    0x08, 0x09, 0x0A, 0x0B, 0x0C, 0x0D,
}
_BRANCH_0OP = {0x05, 0x06, 0x0D}
_SUPPORTED_VAR = set(range(0x00, 0x0C))
_STORE_VAR = {0x00, 0x07}


class Interpreter:
    """Minimal Z-machine Version 3 host interpreter."""

    def __init__(self, story, input_lines=None, seed: int = DEFAULT_SEED,
                 max_steps: int = MAX_STEPS, save_store=None):
        if not isinstance(story, (bytes, bytearray, memoryview)):
            raise ZmError("story must be bytes-like")
        data = bytes(story)
        if len(data) < HEADER_SIZE:
            raise ZmError("story shorter than 64-byte header")
        if len(data) > MAX_STORY_BYTES:
            raise ZmError(f"story exceeds 64 KiB 64K-class limit ({len(data)} bytes)")
        if len(data) % 2:
            raise ZmError("story length must be even for Version 3")
        if not isinstance(max_steps, int) or max_steps <= 0:
            raise ZmError("max_steps must be a positive integer")
        if save_store is not None and not (
                callable(getattr(save_store, "write", None))
                and callable(getattr(save_store, "read", None))):
            raise ZmError("save_store must provide write(state) and read()")
        self.mem = bytearray(data)
        self.initial_mem = bytes(data)
        self.story_len = len(data)
        self._story_sha256 = hashlib.sha256(self.initial_mem).hexdigest()
        self._max_steps = max_steps
        self.save_store = save_store
        self.default_seed = seed & 0xFFFFFFFF
        self.rng = random.Random(self.default_seed)

        # Memory map from the Version 3 header.
        self.version = self.mem[0]
        self.high_memory_base = self._u16(self.mem, 0x04)
        self.initial_pc = self._u16(self.mem, 0x06)
        self.dictionary_addr = self._u16(self.mem, 0x08)
        self.object_table_addr = self._u16(self.mem, 0x0A)
        self.globals_table_addr = self._u16(self.mem, 0x0C)
        self.static_base = self._u16(self.mem, 0x0E)
        self.abbrev_table = self._u16(self.mem, 0x18)
        self.file_length_words = self._u16(self.mem, 0x1A)
        self.stored_checksum = self._u16(self.mem, 0x1C)
        self._validate_header()

        # Execution state.
        self.pc = self.initial_pc
        self.stack: list[int] = []
        self.frames: list[_Frame] = [_Frame(locals=[], return_pc=None, result_var=None)]
        self.halted = False
        self.steps = 0
        self._output: list[str] = []
        self._output_len = 0
        self.input_history: list[str] = []
        self.saves = 0
        self.restores = 0
        self.restore_failures = 0
        self._init_input(input_lines)

    # -- header / memory ---------------------------------------------------
    @staticmethod
    def _u16(mem, addr: int) -> int:
        return (mem[addr] << 8) | mem[addr + 1]

    def _validate_header(self) -> None:
        if self.version != 3:
            raise ZmError(f"unsupported Z-machine version {self.version}; only v3")
        if self.file_length_words * 2 != self.story_len:
            raise ZmError(
                "header file length mismatch: word=%d bytes=%d story=%d"
                % (self.file_length_words, self.file_length_words * 2, self.story_len)
            )
        if not (HEADER_SIZE <= self.static_base <= self.high_memory_base <= self.story_len):
            raise ZmError(
                "invalid memory layout: require 0x40 <= static 0x%04x <= high 0x%04x <= length 0x%04x"
                % (self.static_base, self.high_memory_base, self.story_len)
            )
        if self.initial_pc < self.high_memory_base or self.initial_pc >= self.story_len:
            raise ZmError(f"initial PC 0x{self.initial_pc:04x} outside high memory")
        if self.globals_table_addr < HEADER_SIZE or self.globals_table_addr + 480 > self.static_base:
            raise ZmError("globals table outside writable dynamic memory")
        if self.object_table_addr < HEADER_SIZE or self.object_table_addr + 62 > self.static_base:
            raise ZmError("object table defaults outside writable dynamic memory")
        if self.abbrev_table != 0:
            if self.abbrev_table < HEADER_SIZE or self.abbrev_table + 192 > self.story_len:
                raise ZmError("abbreviations table out of bounds")
        # Dictionary must be present and its entry area must end at static base.
        self._dict_info()

    def _dict_info(self):
        """Return (separators: bytes, entry_len, entries_start, count)."""
        d = self.dictionary_addr
        if d < HEADER_SIZE or d + 2 > self.story_len:
            raise ZmError("dictionary address out of bounds")
        nsep = self.mem[d]
        p = d + 1
        if p + nsep + 1 > self.story_len:
            raise ZmError("dictionary separator list truncated")
        seps = bytes(self.mem[p:p + nsep])
        entry_len = self.mem[p + nsep]
        entries_start = p + nsep + 1
        if entry_len == 0 or entry_len % 2:
            raise ZmError("dictionary entry length must be positive and even")
        if entry_len > 12:
            raise ZmError("dictionary entry length exceeds 12-byte limit")
        if entries_start > self.static_base:
            raise ZmError("dictionary header extends past static memory base")
        span = self.static_base - entries_start
        if span % entry_len:
            raise ZmError("dictionary entry area does not end at static memory base")
        return seps, entry_len, entries_start, span // entry_len

    def _rd_byte(self, addr: int) -> int:
        if addr < 0 or addr >= self.story_len:
            raise ZmError(f"memory read out of bounds at 0x{addr & 0xFFFF:04x}")
        return self.mem[addr]

    def _rd_word(self, addr: int) -> int:
        if addr < 0 or addr + 2 > self.story_len:
            raise ZmError(f"word read out of bounds at 0x{addr & 0xFFFF:04x}")
        return (self.mem[addr] << 8) | self.mem[addr + 1]

    def _wr_byte(self, addr: int, value: int) -> None:
        if addr < 0 or addr >= self.story_len:
            raise ZmError(f"memory write out of bounds at 0x{addr & 0xFFFF:04x}")
        if addr >= self.static_base:
            raise ZmError(f"write to read-only memory at 0x{addr:04x}")
        self.mem[addr] = value & 0xFF

    def _wr_word(self, addr: int, value: int) -> None:
        if addr < 0 or addr + 2 > self.story_len:
            raise ZmError(f"word write out of bounds at 0x{addr & 0xFFFF:04x}")
        if addr >= self.static_base or addr + 1 >= self.static_base:
            raise ZmError(f"write to read-only memory at 0x{addr:04x}")
        value &= 0xFFFF
        self.mem[addr] = (value >> 8) & 0xFF
        self.mem[addr + 1] = value & 0xFF

    # -- input / output ----------------------------------------------------
    def _init_input(self, input_lines) -> None:
        if input_lines is None:
            self._input_kind = "iter"
            self._input_iter = iter([])
        elif isinstance(input_lines, str):
            self._input_kind = "iter"
            self._input_iter = iter(input_lines.splitlines())
        elif callable(input_lines):
            self._input_kind = "callable"
            self._input_source = input_lines
        else:
            self._input_kind = "iter"
            self._input_iter = iter(list(input_lines))

    def _next_line(self) -> str:
        if self._input_kind == "callable":
            line = self._input_source()
            if line is None:
                raise ZmError("input EOF")
            if not isinstance(line, str):
                raise ZmError("input callback did not return str")
            return line
        try:
            return next(self._input_iter)
        except StopIteration:
            raise ZmError("input exhausted")

    @property
    def output_text(self) -> str:
        return "".join(self._output)

    def _emit(self, text: str) -> None:
        if not text:
            return
        if self._output_len + len(text) > MAX_OUTPUT_CHARS:
            raise ZmError("output limit exceeded")
        self._output.append(text)
        self._output_len += len(text)

    # -- variables / stack / calls ---------------------------------------
    def _get_var(self, var: int) -> int:
        if var < 0 or var > 255:
            raise ZmError(f"invalid variable number {var}")
        if var == 0:
            raise ZmError("variable 0 (stack) is not readable")
        if var <= 15:
            if not self.frames:
                raise ZmError("no active call frame")
            locals_ = self.frames[-1].locals
            if var > len(locals_):
                raise ZmError(f"local variable {var} out of range ({len(locals_)} locals)")
            return locals_[var - 1]
        return self._rd_word(self.globals_table_addr + 2 * (var - 16))

    def _set_var(self, var: int, value: int) -> None:
        if var < 0 or var > 255:
            raise ZmError(f"invalid variable number {var}")
        value &= 0xFFFF
        if var == 0:
            return  # store to variable 0 discards
        if var <= 15:
            if not self.frames:
                raise ZmError("no active call frame")
            locals_ = self.frames[-1].locals
            if var > len(locals_):
                raise ZmError(f"local variable {var} out of range ({len(locals_)} locals)")
            locals_[var - 1] = value
            return
        self._wr_word(self.globals_table_addr + 2 * (var - 16), value)

    def _push(self, value: int) -> None:
        if len(self.stack) >= MAX_STACK:
            raise ZmError("stack overflow")
        self.stack.append(value & 0xFFFF)

    def _pop(self) -> int:
        if not self.stack:
            raise ZmError("stack underflow")
        return self.stack.pop()

    def _do_return(self, value: int) -> None:
        frame = self.frames.pop() if self.frames else None
        if frame is None or not self.frames:
            # Returning from top-level main routine ends execution normally.
            self.halted = True
            return
        if frame.result_var is not None and frame.result_var != 0:
            self._set_var(frame.result_var, value & 0xFFFF)
        if frame.return_pc is None:
            raise ZmError("missing return PC")
        self.pc = frame.return_pc

    # -- branches ----------------------------------------------------------
    def _apply_branch(self, taken: bool, branch, pc_after: int) -> None:
        if branch is None:
            raise ZmError("internal error: branch data missing")
        on_true, offset = branch
        if taken != on_true:
            self.pc = pc_after
            return
        if offset == 0:
            self._do_return(0)
        elif offset == 1:
            self._do_return(1)
        else:
            target = pc_after + offset - 2
            if target < 0 or target >= self.story_len:
                raise ZmError(f"branch target out of bounds: 0x{target & 0xFFFF:04x}")
            self.pc = target

    # -- objects / properties ---------------------------------------------
    def _obj_addr(self, obj: int) -> int:
        if obj < 1 or obj > 255:
            raise ZmError(f"invalid object number {obj}")
        addr = self.object_table_addr + 62 + (obj - 1) * 9
        if addr + 9 > self.story_len or addr + 9 > self.static_base:
            raise ZmError(f"object {obj} entry out of bounds")
        return addr

    def _parse_props(self, obj: int):
        """Return (short_name_addr, [(prop_num, data_addr, length), ...])."""
        oaddr = self._obj_addr(obj)
        paddr = self._rd_word(oaddr + 7)
        if paddr < HEADER_SIZE or paddr >= self.story_len:
            raise ZmError(f"object {obj} property table address out of bounds")
        name_words = self._rd_byte(paddr)
        name_addr = paddr + 1
        prop_addr = name_addr + 2 * name_words
        if prop_addr >= self.story_len:
            raise ZmError(f"object {obj} property table truncated")
        props = []
        p = prop_addr
        prev = 32
        while True:
            if p >= self.story_len:
                raise ZmError(f"object {obj} property table unterminated")
            size_byte = self.mem[p]
            p += 1
            if size_byte == 0:
                break
            num = size_byte & 0x1F
            length = ((size_byte >> 5) & 0x07) + 1
            if num == 0 or num > 31:
                raise ZmError(f"invalid property number {num} on object {obj}")
            if num >= prev:
                raise ZmError(f"object {obj} properties not strictly descending")
            prev = num
            if p + length > self.story_len:
                raise ZmError(f"object {obj} property {num} data out of bounds")
            props.append((num, p, length))
            p += length
        return name_addr, props

    def _attr_addr_mask(self, obj: int, attr: int):
        oaddr = self._obj_addr(obj)
        if attr < 0 or attr > 31:
            raise ZmError(f"attribute number {attr} out of range (0..31)")
        return oaddr + (attr // 8), 1 << (7 - (attr % 8))

    # -- dictionary / input ------------------------------------------------
    def _encode_dict_word(self, word: str, entry_len: int):
        max_zchars = 3 * (entry_len // 2)
        zchars: list[int] = []
        for ch in word:
            if "a" <= ch <= "z":
                zchars.append(6 + ord(ch) - ord("a"))
            elif ch in A2:
                zchars.extend((5, 6 + A2.index(ch)))
            else:
                return None
            if len(zchars) > max_zchars:
                return None
        if not zchars:
            return None
        zchars.extend([5] * (max_zchars - len(zchars)))
        out = bytearray()
        words = entry_len // 2
        for wi in range(words):
            base = 3 * wi
            z1, z2, z3 = zchars[base], zchars[base + 1], zchars[base + 2]
            wordval = (z1 << 10) | (z2 << 5) | z3
            if wi == words - 1:
                wordval |= 0x8000
            out.extend(((wordval >> 8) & 0xFF, wordval & 0xFF))
        return bytes(out)

    def _dict_lookup(self, word: str, seps, entry_len: int, entries_start: int,
                     count: int) -> int:
        encoded = self._encode_dict_word(word, entry_len)
        if encoded is None:
            return 0
        for i in range(count):
            addr = entries_start + i * entry_len
            if bytes(self.mem[addr:addr + entry_len]) == encoded:
                return addr
        return 0

    def _tokenize(self, line: str, seps: bytes):
        sep_set = {chr(b) for b in seps}
        tokens = []
        i = 0
        n = len(line)
        while i < n:
            ch = line[i]
            if ch == " ":
                i += 1
                continue
            if ch in sep_set:
                tokens.append((ch, i + 1))
                i += 1
                continue
            start = i
            chars = []
            while i < n and line[i] != " " and line[i] not in sep_set:
                chars.append(line[i])
                i += 1
            if chars:
                tokens.append(("".join(chars), start + 1))
        return tokens

    def _op_sread(self, operands) -> None:
        if len(operands) != 2:
            raise ZmError("sread expects 2 operands")
        text_buf, parse_buf = operands
        if text_buf < 0 or text_buf + 2 > self.story_len:
            raise ZmError("text buffer out of bounds")
        max_chars = self._rd_byte(text_buf)
        if text_buf + max_chars + 2 > self.story_len:
            raise ZmError("text buffer bounds exceed memory")
        raw = self._next_line().rstrip("\r\n")
        self.input_history.append(raw)
        chars = []
        for ch in raw:
            code = ord(ch)
            if code < 32 or code > 126:
                raise ZmError(f"invalid input character 0x{code:02x}")
            if "A" <= ch <= "Z":
                ch = chr(code + 32)
            chars.append(ch)
        if len(chars) > max_chars:
            raise ZmError("input line exceeds text buffer maximum")
        for idx, ch in enumerate(chars):
            self._wr_byte(text_buf + 1 + idx, ord(ch))
        self._wr_byte(text_buf + 1 + len(chars), 0)

        seps, entry_len, entries_start, count = self._dict_info()
        if parse_buf < 0 or parse_buf + 2 > self.story_len:
            raise ZmError("parse buffer out of bounds")
        max_words = self._rd_byte(parse_buf)
        if parse_buf + 2 + 4 * max_words > self.story_len:
            raise ZmError("parse buffer bounds exceed memory")
        self._wr_byte(parse_buf + 1, 0)
        line = "".join(chars)
        parsed = 0
        for token, pos in self._tokenize(line, seps):
            if parsed >= max_words:
                break
            if len(token) > 255 or pos > 255:
                raise ZmError("token length/position exceeds parse buffer byte limit")
            daddr = self._dict_lookup(token, seps, entry_len, entries_start, count)
            entry = parse_buf + 2 + 4 * parsed
            self._wr_byte(entry, (daddr >> 8) & 0xFF)
            self._wr_byte(entry + 1, daddr & 0xFF)
            self._wr_byte(entry + 2, len(token))
            self._wr_byte(entry + 3, pos)
            parsed += 1
        self._wr_byte(parse_buf + 1, parsed)

    # -- instruction decoding / execution ----------------------------------
    def _fetch_byte(self) -> int:
        if self.pc < 0 or self.pc >= self.story_len:
            raise ZmError(f"PC out of bounds fetching at 0x{self.pc & 0xFFFF:04x}")
        b = self.mem[self.pc]
        self.pc += 1
        return b

    def _fetch_word(self) -> int:
        hi = self._fetch_byte()
        lo = self._fetch_byte()
        return (hi << 8) | lo

    def _decode_instruction(self):
        opbyte = self._fetch_byte()
        operands: list[int] = []
        if (opbyte & 0x80) == 0:
            # Long form 2OP: 0 t1 t2 ooooo
            form = "2OP"
            op = opbyte & 0x1F
            for is_var in (bool(opbyte & 0x40), bool(opbyte & 0x20)):
                if is_var:
                    operands.append(self._get_var(self._fetch_byte()))
                else:
                    operands.append(self._fetch_byte())
        elif (opbyte & 0xC0) == 0x80:
            # Short form 1OP/0OP: 10 tt oooo
            typ = (opbyte >> 4) & 0x03
            op = opbyte & 0x0F
            if typ == 3:
                form = "0OP"
            else:
                form = "1OP"
                if typ == 0:
                    operands.append(self._fetch_word())
                elif typ == 1:
                    operands.append(self._fetch_byte())
                else:
                    operands.append(self._get_var(self._fetch_byte()))
        else:
            # Variable form: 11 f ooooo, followed by 2-bit operand types.
            if opbyte & 0x20:
                form = "VAR"
            else:
                form = "2OPVAR"
            op = opbyte & 0x1F
            tbyte = self._fetch_byte()
            omitted = False
            for i in range(4):
                typ = (tbyte >> (6 - 2 * i)) & 0x03
                if typ == 3:
                    omitted = True
                    continue
                if omitted:
                    raise ZmError("operand type after omitted operand")
                if typ == 0:
                    operands.append(self._fetch_word())
                elif typ == 1:
                    operands.append(self._fetch_byte())
                else:
                    operands.append(self._get_var(self._fetch_byte()))

        # Check opcode support before reading store/branch data.
        key = (form, op)
        if form == "0OP":
            if op not in _SUPPORTED_0OP:
                raise ZmError(f"unsupported v3 0OP opcode 0x{op:02x}")
            stores = False
            branches = op in _BRANCH_0OP
        elif form == "1OP":
            if op not in _SUPPORTED_1OP:
                raise ZmError(f"unsupported v3 1OP opcode 0x{op:02x}")
            stores = op in _STORE_1OP
            branches = op in _BRANCH_1OP
        elif form == "2OP":
            if op not in _SUPPORTED_2OP:
                raise ZmError(f"unsupported v3 2OP opcode 0x{op:02x}")
            stores = op in _STORE_2OP
            branches = op in _BRANCH_2OP
        else:  # 2OPVAR / VAR
            if form == "VAR":
                if op not in _SUPPORTED_VAR:
                    raise ZmError(f"unsupported v3 VAR opcode 0x{op:02x}")
                stores = op in _STORE_VAR
                branches = False
            else:
                if op not in _SUPPORTED_2OP:
                    raise ZmError(f"unsupported v3 2OP variable opcode 0x{op:02x}")
                stores = op in _STORE_2OP
                branches = op in _BRANCH_2OP

        store_var = self._fetch_byte() if stores else None
        branch = None
        if branches:
            b1 = self._fetch_byte()
            on_true = bool(b1 & 0x80)
            if b1 & 0x40:
                offset = b1 & 0x3F
            else:
                b2 = self._fetch_byte()
                offset = ((b1 & 0x3F) << 8) | b2
                if offset & 0x2000:
                    offset -= 0x4000
            branch = (on_true, offset)
        return form, op, operands, store_var, branch, self.pc

    def _step(self) -> None:
        if self.steps >= self._max_steps:
            raise ZmError(f"step limit exceeded ({self._max_steps})")
        self.steps += 1
        form, op, args, store_var, branch, pc_after = self._decode_instruction()

        def store(value: int) -> None:
            if store_var is None:
                raise ZmError("internal error: no store destination")
            self._set_var(store_var, value & 0xFFFF)

        def branch_if(cond: bool) -> None:
            self._apply_branch(cond, branch, pc_after)

        def need(n: int, exact: bool = True) -> None:
            if exact:
                if len(args) != n:
                    raise ZmError(f"opcode expects {n} operands, got {len(args)}")
            elif len(args) < n:
                raise ZmError(f"opcode expects at least {n} operands, got {len(args)}")

        # ------------------------------ 0OP ------------------------------
        if form == "0OP":
            if op == 0x00:      # rtrue
                self._do_return(1)
            elif op == 0x01:    # rfalse
                self._do_return(0)
            elif op in (0x02, 0x03):  # print / print_ret
                text, next_pc = _ztext_decode(self.mem, self.pc, self.abbrev_table)
                self._emit(text)
                self.pc = next_pc
                if op == 0x03:
                    self._emit("\n")
                    self._do_return(1)
            elif op == 0x04:    # nop
                pass
            elif op == 0x05:    # save (host-backed; branches on success)
                if self.save_store is None:
                    raise ZmError("save requires configured save storage")
                self._apply_branch(True, branch, pc_after)
                self.save_store.write(self.snapshot_state())
                self.saves += 1
            elif op == 0x06:    # restore (host-backed; branches on failure)
                if self.save_store is None:
                    raise ZmError("restore requires configured save storage")
                state = self.save_store.read()
                if state is None:
                    self.restore_failures += 1
                    self._apply_branch(True, branch, pc_after)
                else:
                    self.restore_state(state)
                    self.restores += 1
            elif op == 0x07:    # restart
                self.mem[:] = self.initial_mem
                self.stack.clear()
                self.frames = [_Frame(locals=[], return_pc=None, result_var=None)]
                self.pc = self.initial_pc
            elif op == 0x08:    # ret_popped
                self._do_return(self._pop())
            elif op == 0x09:    # pop
                self._pop()
            elif op == 0x0A:    # quit
                self.halted = True
            elif op == 0x0B:    # new_line
                self._emit("\n")
            elif op == 0x0C:    # show_status (text-only no-op)
                pass
            elif op == 0x0D:    # verify
                calc = sum(self.initial_mem[0x40:]) & 0xFFFF
                branch_if(calc == self.stored_checksum)
            else:
                raise ZmError(f"unsupported v3 0OP opcode 0x{op:02x}")
            return

        # ------------------------------ 1OP ------------------------------
        if form == "1OP":
            need(1)
            a = args[0]
            if op == 0x00:      # jz
                branch_if(a == 0)
            elif op == 0x01:    # get_sibling
                oaddr = self._obj_addr(a)
                sib = self._rd_byte(oaddr + 5)
                store(sib)
                branch_if(sib != 0)
            elif op == 0x02:    # get_child
                oaddr = self._obj_addr(a)
                child = self._rd_byte(oaddr + 6)
                store(child)
                branch_if(child != 0)
            elif op == 0x03:    # get_parent
                store(self._rd_byte(self._obj_addr(a) + 4))
            elif op == 0x04:    # get_prop_len
                if a == 0:
                    store(0)
                else:
                    if a < 1 or a >= self.story_len:
                        raise ZmError("get_prop_len address out of bounds")
                    sz = self.mem[a - 1]
                    if sz == 0:
                        raise ZmError("get_prop_len points at zero size byte")
                    store(((sz >> 5) & 0x07) + 1)
            elif op == 0x05:    # inc
                if a > 255:
                    raise ZmError("inc variable number out of range")
                val = self._get_var(a)
                self._set_var(a, (val + 1) & 0xFFFF)
            elif op == 0x06:    # dec
                if a > 255:
                    raise ZmError("dec variable number out of range")
                val = self._get_var(a)
                self._set_var(a, (val - 1) & 0xFFFF)
            elif op == 0x07:    # print_addr
                text, _ = _ztext_decode(self.mem, a, self.abbrev_table)
                self._emit(text)
            elif op == 0x09:    # remove_obj
                self._remove_obj(a)
            elif op == 0x0A:    # print_obj
                name_addr, _props = self._parse_props(a)
                text, _ = _ztext_decode(self.mem, name_addr, self.abbrev_table)
                self._emit(text)
            elif op == 0x0B:    # ret
                self._do_return(a)
            elif op == 0x0C:    # jump (signed 16-bit offset)
                offset = _signed16(a)
                target = pc_after + offset - 2
                if target < 0 or target >= self.story_len:
                    raise ZmError(f"jump target out of bounds: 0x{target & 0xFFFF:04x}")
                self.pc = target
            elif op == 0x0D:    # print_paddr
                paddr = a * 2
                text, _ = _ztext_decode(self.mem, paddr, self.abbrev_table)
                self._emit(text)
            elif op == 0x0E:    # load
                if a > 255:
                    raise ZmError("load variable number out of range")
                store(self._get_var(a))
            elif op == 0x0F:    # not (v1-4)
                store(~a & 0xFFFF)
            else:
                raise ZmError(f"unsupported v3 1OP opcode 0x{op:02x}")
            return

        # --------------------------- 2OP / 2OPVAR -------------------------
        if form in ("2OP", "2OPVAR"):
            if op == 0x01:      # je: 2..4 operands in variable form
                need(2, exact=False)
                if len(args) > 4:
                    raise ZmError("je supports at most 4 operands")
                branch_if(any((args[0] & 0xFFFF) == (x & 0xFFFF) for x in args[1:]))
                return
            need(2)
            a, b = args[0], args[1]
            if op == 0x02:      # jl (signed)
                branch_if(_signed16(a) < _signed16(b))
            elif op == 0x03:    # jg (signed)
                branch_if(_signed16(a) > _signed16(b))
            elif op in (0x04, 0x05):  # dec_chk / inc_chk
                if a > 255:
                    raise ZmError("dec_chk/inc_chk variable number out of range")
                old = self._get_var(a)
                new = (old - 1) if op == 0x04 else (old + 1)
                new &= 0xFFFF
                self._set_var(a, new)
                if op == 0x04:
                    branch_if(_signed16(new) < _signed16(b))
                else:
                    branch_if(_signed16(new) > _signed16(b))
            elif op == 0x06:    # jin (direct parent test)
                self._obj_addr(a)
                self._obj_addr(b)
                branch_if(self._rd_byte(self._obj_addr(a) + 4) == b)
            elif op == 0x07:    # test: all bits of b set in a
                branch_if((a & b) == b)
            elif op == 0x08:    # or
                store(a | b)
            elif op == 0x09:    # and
                store(a & b)
            elif op == 0x0A:    # test_attr
                addr, mask = self._attr_addr_mask(a, b)
                branch_if(bool(self._rd_byte(addr) & mask))
            elif op == 0x0B:    # set_attr
                addr, mask = self._attr_addr_mask(a, b)
                self._wr_byte(addr, self._rd_byte(addr) | mask)
            elif op == 0x0C:    # clear_attr
                addr, mask = self._attr_addr_mask(a, b)
                self._wr_byte(addr, self._rd_byte(addr) & ~mask)
            elif op == 0x0D:    # store
                if a > 255:
                    raise ZmError("store variable number out of range")
                self._set_var(a, b)
            elif op == 0x0E:    # insert_obj
                self._insert_obj(a, b)
            elif op == 0x0F:    # loadw
                addr = a + 2 * b
                store(self._rd_word(addr))
            elif op == 0x10:    # loadb
                addr = a + b
                store(self._rd_byte(addr))
            elif op == 0x11:    # get_prop
                _name, props = self._parse_props(a)
                found = next((p for p in props if p[0] == b), None)
                if found is None:
                    store(0)
                else:
                    _num, paddr, plen = found
                    if plen == 1:
                        store(self._rd_byte(paddr))
                    else:
                        store(self._rd_word(paddr))
            elif op == 0x12:    # get_prop_addr
                _name, props = self._parse_props(a)
                found = next((p for p in props if p[0] == b), None)
                store(found[1] if found is not None else 0)
            elif op == 0x13:    # get_next_prop
                _name, props = self._parse_props(a)
                if b == 0:
                    store(props[0][0] if props else 0)
                else:
                    for idx, p in enumerate(props):
                        if p[0] == b:
                            store(props[idx + 1][0] if idx + 1 < len(props) else 0)
                            break
                    else:
                        store(0)
            elif op == 0x14:    # add
                store(a + b)
            elif op == 0x15:    # sub
                store(a - b)
            elif op == 0x16:    # mul
                store(a * b)
            elif op in (0x17, 0x18):  # div / mod (signed, trunc toward zero)
                sa = _signed16(a)
                sb = _signed16(b)
                if sb == 0:
                    raise ZmError("division by zero")
                q = abs(sa) // abs(sb)
                if (sa < 0) != (sb < 0):
                    q = -q
                if op == 0x17:
                    store(q)
                else:
                    store(sa - q * sb)
            else:
                raise ZmError(f"unsupported v3 2OP opcode 0x{op:02x}")
            return

        # ------------------------------ VAR ------------------------------
        if op == 0x00:          # call
            need(1, exact=False)
            if len(args) > 4:
                raise ZmError("call supports at most 3 arguments in v3")
            packed = args[0]
            if packed == 0:
                store(0)
                return
            raddr = packed * 2
            if raddr < self.high_memory_base or raddr + 1 > self.story_len:
                raise ZmError(f"call routine address out of bounds: 0x{raddr:04x}")
            if len(self.frames) >= MAX_CALL_DEPTH:
                raise ZmError("call depth limit exceeded")
            nlocals = self._rd_byte(raddr)
            if nlocals > 15:
                raise ZmError(f"routine locals {nlocals} exceeds v3 max 15")
            code_start = raddr + 1 + 2 * nlocals
            if code_start >= self.story_len:
                raise ZmError("routine body out of bounds")
            locals_ = [self._rd_word(raddr + 1 + 2 * i) for i in range(nlocals)]
            for idx, arg in enumerate(args[1:]):
                if idx < nlocals:
                    locals_[idx] = arg & 0xFFFF
            frame = _Frame(locals=locals_, return_pc=pc_after, result_var=store_var)
            self.frames.append(frame)
            self.pc = code_start
        elif op == 0x01:        # storew
            need(3)
            self._wr_word(args[0] + 2 * args[1], args[2])
        elif op == 0x02:        # storeb
            need(3)
            self._wr_byte(args[0] + args[1], args[2])
        elif op == 0x03:        # put_prop
            need(3)
            obj, prop, value = args
            _name, props = self._parse_props(obj)
            found = next((p for p in props if p[0] == prop), None)
            if found is None:
                raise ZmError(f"put_prop: property {prop} not found on object {obj}")
            _num, paddr, plen = found
            if plen == 1:
                self._wr_byte(paddr, value & 0xFF)
            elif plen == 2:
                self._wr_word(paddr, value)
            else:
                raise ZmError(f"put_prop: property {prop} length {plen} > 2")
        elif op == 0x04:        # sread
            self._op_sread(args)
        elif op == 0x05:        # print_char
            need(1)
            code = args[0] & 0xFF
            self._emit("\n" if code == 13 else chr(code))
        elif op == 0x06:        # print_num
            need(1)
            self._emit(str(_signed16(args[0])))
        elif op == 0x07:        # random (deterministic, seedable)
            need(1)
            n = _signed16(args[0])
            if n > 0:
                store(self.rng.randint(1, n))
            elif n < 0:
                self.rng.seed((-n) & 0xFFFFFFFF)
                store(0)
            else:
                self.rng.seed(self.default_seed)
                store(0)
        elif op == 0x08:        # push
            need(1)
            self._push(args[0])
        elif op == 0x09:        # pull
            need(1)
            var = args[0]
            if var > 255:
                raise ZmError("pull variable number out of range")
            self._set_var(var, self._pop())
        elif op == 0x0A:        # split_window (text-only no-op)
            need(1)
        elif op == 0x0B:        # set_window (text-only no-op)
            need(1)
            if args[0] not in (0, 1):
                raise ZmError("set_window expects window 0 or 1 in v3")
        else:
            raise ZmError(f"unsupported v3 VAR opcode 0x{op:02x}")

    # -- object tree -------------------------------------------------------
    def _remove_obj(self, obj: int) -> None:
        oaddr = self._obj_addr(obj)
        parent = self._rd_byte(oaddr + 4)
        if parent == 0:
            return
        paddr = self._obj_addr(parent)
        child = self._rd_byte(paddr + 6)
        if child == obj:
            self._wr_byte(paddr + 6, self._rd_byte(oaddr + 5))
        else:
            prev = child
            found = False
            while prev:
                prev_addr = self._obj_addr(prev)
                sib = self._rd_byte(prev_addr + 5)
                if sib == obj:
                    self._wr_byte(prev_addr + 5, self._rd_byte(oaddr + 5))
                    found = True
                    break
                prev = sib
            if not found:
                raise ZmError(f"object tree corrupt: object {obj} not in parent {parent}")
        self._wr_byte(oaddr + 4, 0)
        self._wr_byte(oaddr + 5, 0)

    def _insert_obj(self, obj: int, dest: int) -> None:
        if obj == dest:
            raise ZmError("insert_obj: object cannot contain itself")
        # Reject inserting an ancestor below its own descendant.
        p = dest
        while p:
            if p == obj:
                raise ZmError("insert_obj: would create object tree cycle")
            p = self._rd_byte(self._obj_addr(p) + 4)
        self._remove_obj(obj)
        oaddr = self._obj_addr(obj)
        daddr = self._obj_addr(dest)
        old_child = self._rd_byte(daddr + 6)
        self._wr_byte(oaddr + 4, dest)
        self._wr_byte(oaddr + 5, old_child)
        self._wr_byte(daddr + 6, obj)

    # -- save-state snapshots ---------------------------------------------
    def snapshot_state(self) -> dict:
        """Return a deterministic JSON-serializable host save snapshot.

        The snapshot covers dynamic memory, evaluation stack, call frames,
        PC/halted state, deterministic RNG state and default seed.  Output,
        input-stream position and the cumulative instruction counter are not
        part of the snapshot: output/input stay live across a restore and
        steps cannot be reset to evade --max-steps.
        """
        return {
            "format": SAVE_FORMAT,
            "version": 3,
            "story_sha256": self._story_sha256,
            "pc": self.pc,
            "halted": self.halted,
            "mem_b64": base64.b64encode(
                bytes(self.mem[:self.static_base])).decode("ascii"),
            "stack": list(self.stack),
            "frames": [
                {
                    "locals": list(frame.locals),
                    "return_pc": frame.return_pc,
                    "result_var": frame.result_var,
                }
                for frame in self.frames
            ],
            "rng_state": _jsonable(self.rng.getstate()),
            "default_seed": self.default_seed,
        }

    def restore_state(self, state) -> None:
        """Validate and load a snapshot from snapshot_state(), strictly."""
        def bad(msg: str):
            raise ZmError(f"invalid save state: {msg}")

        if not isinstance(state, dict):
            bad("not a JSON object")
        if state.get("format") != SAVE_FORMAT:
            bad("format mismatch")
        if state.get("version") != 3:
            bad("version mismatch")
        if state.get("story_sha256") != self._story_sha256:
            bad("story image mismatch")
        pc = state.get("pc")
        if type(pc) is not int or not (0 <= pc < self.story_len):
            bad("PC out of bounds")
        halted = state.get("halted")
        if type(halted) is not bool:
            bad("halted must be a boolean")
        mem_b64 = state.get("mem_b64")
        if not isinstance(mem_b64, str):
            bad("dynamic memory missing")
        try:
            mem = base64.b64decode(mem_b64.encode("ascii"), validate=True)
        except (ValueError, UnicodeError) as exc:
            bad(f"dynamic memory base64 invalid: {exc}")
        if len(mem) != self.static_base:
            bad("dynamic memory length mismatch")
        stack = state.get("stack")
        if not isinstance(stack, list) or len(stack) > MAX_STACK:
            bad("bad evaluation stack")
        for value in stack:
            if type(value) is not int or not (0 <= value <= 0xFFFF):
                bad("stack value out of 16-bit range")
        frames_raw = state.get("frames")
        if not isinstance(frames_raw, list) or not (
                1 <= len(frames_raw) <= MAX_CALL_DEPTH):
            bad("bad call frames")
        frames = []
        for idx, raw in enumerate(frames_raw):
            if not isinstance(raw, dict):
                bad(f"frame {idx} is not an object")
            locs = raw.get("locals")
            ret_pc = raw.get("return_pc")
            result_var = raw.get("result_var")
            if not isinstance(locs, list) or len(locs) > 15:
                bad(f"frame {idx} locals invalid")
            for value in locs:
                if type(value) is not int or not (0 <= value <= 0xFFFF):
                    bad(f"frame {idx} local value out of 16-bit range")
            if ret_pc is not None and (
                    type(ret_pc) is not int or not (0 <= ret_pc < self.story_len)):
                bad(f"frame {idx} return PC out of bounds")
            if result_var is not None and (
                    type(result_var) is not int or not (0 <= result_var <= 255)):
                bad(f"frame {idx} result variable out of range")
            frames.append(_Frame(locals=list(locs), return_pc=ret_pc,
                                 result_var=result_var))
        default_seed = state.get("default_seed")
        if type(default_seed) is not int or not (0 <= default_seed <= 0xFFFFFFFF):
            bad("default_seed out of range")
        rng_raw = state.get("rng_state")
        if not isinstance(rng_raw, list):
            bad("rng_state missing")
        try:
            rng = random.Random()
            rng.setstate(_tuplize(rng_raw))
        except (TypeError, ValueError, IndexError, RecursionError) as exc:
            bad(f"rng_state invalid: {exc}")

        self.mem[:self.static_base] = mem
        self.stack = list(stack)
        self.frames = frames
        self.pc = pc
        self.halted = halted
        self.rng = rng
        self.default_seed = default_seed

    # -- execution ---------------------------------------------------------
    def run(self) -> int:
        while not self.halted:
            self._step()
        return 0


def validate_story(story) -> dict:
    """Validate a Version 3 story header/layout and return a JSON summary.

    Raises ZmError for any malformed header/table; checksum mismatch is
    reported as checksum_valid=false (verify branches on it at runtime).
    """
    interp = Interpreter(story)
    seps, entry_len, _entries_start, count = interp._dict_info()
    computed = sum(interp.initial_mem[0x40:]) & 0xFFFF
    return {
        "format": STORY_INFO_FORMAT,
        "valid": True,
        "version": interp.version,
        "story_bytes": interp.story_len,
        "file_length_words": interp.file_length_words,
        "checksum_stored": interp.stored_checksum,
        "checksum_computed": computed,
        "checksum_valid": computed == interp.stored_checksum,
        "high_memory_base": interp.high_memory_base,
        "initial_pc": interp.initial_pc,
        "dictionary_addr": interp.dictionary_addr,
        "dictionary_separators": len(seps),
        "dictionary_entry_len": entry_len,
        "dictionary_entries": count,
        "object_table_addr": interp.object_table_addr,
        "globals_table_addr": interp.globals_table_addr,
        "static_base": interp.static_base,
        "abbreviations_addr": interp.abbrev_table,
        "dynamic_bytes": interp.static_base,
        "read_only_bytes": interp.story_len - interp.static_base,
    }


# ---------------------------------------------------------------------------
# CLI
# ---------------------------------------------------------------------------
def _positive_int(text: str) -> int:
    try:
        value = int(text, 0)
    except ValueError:
        raise argparse.ArgumentTypeError(f"invalid integer: {text}")
    if value <= 0:
        raise argparse.ArgumentTypeError("must be positive")
    return value


def _seed_int(text: str) -> int:
    try:
        return int(text, 0) & 0xFFFFFFFF
    except ValueError:
        raise argparse.ArgumentTypeError(f"invalid integer: {text}")


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(
        prog="a2zm.py",
        description="minimal Z-machine v3 host reference interpreter (HOST-only)",
    )
    parser.add_argument("story", help="Version 3 story file")
    input_group = parser.add_mutually_exclusive_group()
    input_group.add_argument("--input", dest="input_text", default=None,
                             help="literal input text for sread (newline-separated)")
    input_group.add_argument("--input-file", dest="input_file", default=None,
                             metavar="FILE",
                             help="read sread input lines from FILE")
    parser.add_argument("--seed", type=_seed_int, default=DEFAULT_SEED,
                        help="deterministic random seed (default: 0x%x)" % DEFAULT_SEED)
    parser.add_argument("--max-steps", type=_positive_int, default=MAX_STEPS,
                        help="instruction limit (default: %d)" % MAX_STEPS)
    parser.add_argument("--save-file", dest="save_file", default=None,
                        metavar="FILE",
                        help="host-backed v3 save/restore JSON state file")
    parser.add_argument("--json", action="store_true",
                        help="emit deterministic JSON transcript instead of raw output")
    parser.add_argument("--validate", action="store_true",
                        help="validate header/layout and emit JSON summary; do not run")
    args = parser.parse_args(argv)

    json_mode = bool(args.json or args.validate)

    def fail(message, code):
        if json_mode:
            print(json.dumps({"error": message, "status": "error"},
                             sort_keys=True, separators=(",", ":")),
                  file=sys.stderr)
        else:
            print(f"a2zm: {message}", file=sys.stderr)
        return code

    try:
        with open(args.story, "rb") as fh:
            data = fh.read()
    except OSError as exc:
        return fail(str(exc), 2)

    if args.validate:
        try:
            info = validate_story(data)
        except ZmError as exc:
            return fail(str(exc), 1)
        sys.stdout.write(json.dumps(info, sort_keys=True, indent=2) + "\n")
        sys.stdout.flush()
        return 0

    if args.input_text is not None:
        input_src = args.input_text.splitlines()
    elif args.input_file is not None:
        try:
            with open(args.input_file, "r", encoding="utf-8") as fh:
                input_src = fh.read().splitlines()
        except (OSError, UnicodeError) as exc:
            return fail(str(exc), 2)
    else:
        def _stdin_line():
            line = sys.stdin.readline()
            if line == "":
                raise ZmError("input EOF")
            return line
        input_src = _stdin_line

    save_store = None
    if args.save_file is not None:
        try:
            save_store = FileSaveStore(args.save_file)
        except ZmError as exc:
            return fail(str(exc), 2)

    try:
        interp = Interpreter(data, input_lines=input_src, seed=args.seed,
                             max_steps=args.max_steps, save_store=save_store)
        interp.run()
    except ZmError as exc:
        return fail(str(exc), 1)
    if args.json:
        info = validate_story(data)
        transcript = {
            "format": TRANSCRIPT_FORMAT,
            "status": "ok",
            "story": info,
            "seed": args.seed,
            "input": list(interp.input_history),
            "steps": interp.steps,
            "pc": interp.pc,
            "halted": interp.halted,
            "output": interp.output_text,
            "output_sha256": hashlib.sha256(
                interp.output_text.encode("utf-8")).hexdigest(),
            "saves": interp.saves,
            "restores": interp.restores,
            "restore_failures": interp.restore_failures,
        }
        sys.stdout.write(json.dumps(transcript, sort_keys=True, indent=2) + "\n")
    else:
        sys.stdout.write(interp.output_text)
    sys.stdout.flush()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
