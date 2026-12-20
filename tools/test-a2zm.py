#!/usr/bin/env python3
"""Pure-host tests for tools/a2zm.py (A2-2163).

All story images are tiny synthesized Version 3 images built here; no
Infocom/Zork or other copyrighted story data is used.  No guest code,
emulator, serial port, or network is involved.
"""
from __future__ import annotations

import copy
import hashlib
import json
import os
import random
import subprocess
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import a2zm  # noqa: E402

TOOL = os.path.join(HERE, "a2zm.py")
PY = sys.executable or "python3"

# Synthesized story layout (all addresses < 64 KiB).
CODE_ORG = 0x1000
HIGH_BASE = 0x1000
GLOBALS = 0x0100
OBJ_TABLE = 0x0300
PROP_BASE = 0x0400
DICT_ADDR = 0x0500
ABBR_TABLE = 0x0700
STATIC_STRINGS = 0x0800
DEFAULT_LEN = 0x1800
A2_CHARS = " \n0123456789.,!?_#'\"/\\-:()"


def S(v):
    return ("small", v)


def L(v):
    return ("large", v & 0xFFFF)


def V(num):
    return ("var", num)


def dict_encode(word, entry_len=4):
    zchars = []
    for ch in word:
        if "a" <= ch <= "z":
            zchars.append(6 + ord(ch) - ord("a"))
        elif ch in A2_CHARS:
            zchars.extend((5, 6 + A2_CHARS.index(ch)))
        else:
            raise ValueError(ch)
    max_z = 3 * (entry_len // 2)
    if len(zchars) > max_z:
        zchars = zchars[:max_z]
    zchars.extend([5] * (max_z - len(zchars)))
    out = bytearray()
    words = entry_len // 2
    for wi in range(words):
        z1, z2, z3 = zchars[3 * wi:3 * wi + 3]
        w = (z1 << 10) | (z2 << 5) | z3
        if wi == words - 1:
            w |= 0x8000
        out.extend(((w >> 8) & 0xFF, w & 0xFF))
    return bytes(out)


class Story:
    """Tiny v3 story assembler for host tests only."""

    def __init__(self):
        self.mem = bytearray(DEFAULT_LEN)
        self.code = bytearray()
        self.static_cursor = STATIC_STRINGS
        self.prop_cursor = PROP_BASE
        self.static_base = DICT_ADDR + 2
        self.dict_entries = []
        self.dict_seps = b""
        self.set_dictionary([])

    # -- data tables -------------------------------------------------------
    def set_dictionary(self, entries, separators=""):
        seps = separators.encode("ascii")
        encoded = sorted(dict_encode(w) for w in entries)
        p = DICT_ADDR
        self.mem[p] = len(seps)
        p += 1
        self.mem[p:p + len(seps)] = seps
        p += len(seps)
        self.mem[p] = 4
        p += 1
        for ent in encoded:
            assert len(ent) == 4
            self.mem[p:p + 4] = ent
            p += 4
        self.static_base = p
        assert self.static_base <= ABBR_TABLE, "dictionary overlaps abbreviation table"
        self.dict_entries = encoded
        self.dict_seps = seps

    def add_string(self, text):
        data = a2zm.encode_ztext(text)
        addr = self.static_cursor
        assert addr + len(data) <= HIGH_BASE, "static strings overlap high memory"
        self.mem[addr:addr + len(data)] = data
        self.static_cursor += len(data)
        return addr

    def set_abbreviation(self, idx, text):
        assert 0 <= idx < 96
        addr = self.add_string(text)
        assert addr % 2 == 0
        p = ABBR_TABLE + 2 * idx
        self.mem[p] = (addr // 2) >> 8
        self.mem[p + 1] = (addr // 2) & 0xFF
        return addr

    def object(self, num, name="", parent=0, sibling=0, child=0, attrs=0, props=()):
        assert 1 <= num <= 20
        name_bytes = a2zm.encode_ztext(name)
        name_words = len(name_bytes) // 2
        table = bytearray([name_words])
        table.extend(name_bytes)
        last = 32
        for prop_num, data in sorted(props, key=lambda x: -x[0]):
            assert 1 <= prop_num <= 31 and prop_num < last
            assert 1 <= len(data) <= 8
            last = prop_num
            table.append(((len(data) - 1) << 5) | prop_num)
            table.extend(data)
        table.append(0)
        paddr = self.prop_cursor
        assert paddr + len(table) <= DICT_ADDR, "property tables overlap dictionary"
        self.mem[paddr:paddr + len(table)] = table
        self.prop_cursor += len(table)
        oaddr = OBJ_TABLE + 62 + (num - 1) * 9
        assert oaddr + 9 <= PROP_BASE
        self.mem[oaddr:oaddr + 4] = (attrs & 0xFFFFFFFF).to_bytes(4, "big")
        self.mem[oaddr + 4] = parent
        self.mem[oaddr + 5] = sibling
        self.mem[oaddr + 6] = child
        self.mem[oaddr + 7] = (paddr >> 8) & 0xFF
        self.mem[oaddr + 8] = paddr & 0xFF
        return paddr

    # -- code emission -----------------------------------------------------
    def addr(self):
        return CODE_ORG + len(self.code)

    def align_even(self):
        if len(self.code) % 2:
            self.code.append(0x00)

    def op0(self, op):
        self.code.append(0xB0 | op)

    def print_literal(self, text, ret=False):
        self.op0(0x03 if ret else 0x02)
        self.code.extend(a2zm.encode_ztext(text))

    def op1(self, op, spec):
        typ, val = spec
        if typ == "large":
            self.code.append(0x80 | op)
            self.code.extend(((val >> 8) & 0xFF, val & 0xFF))
        elif typ == "small":
            assert 0 <= val <= 255
            self.code.append(0x80 | (1 << 4) | op)
            self.code.append(val)
        elif typ == "var":
            self.code.append(0x80 | (2 << 4) | op)
            self.code.append(val)
        else:
            raise ValueError(typ)

    def op1_large_placeholder(self, op):
        self.code.append(0x80 | op)
        pos = len(self.code)
        self.code.extend((0, 0))
        return pos

    def op2_long(self, op, spec1, spec2):
        b = op
        if spec1[0] == "var":
            b |= 0x40
        if spec2[0] == "var":
            b |= 0x20
        self.code.append(b)
        for typ, val in (spec1, spec2):
            if typ == "small":
                assert 0 <= val <= 255
                self.code.append(val)
            elif typ == "var":
                self.code.append(val)
            else:
                raise ValueError(typ)

    def varop(self, form, op, *specs):
        assert len(specs) <= 4
        self.code.append((0xE0 if form == "VAR" else 0xC0) | op)
        types = 0
        for i in range(4):
            t = 3 if i >= len(specs) else {"large": 0, "small": 1, "var": 2}[specs[i][0]]
            types |= t << (6 - 2 * i)
        self.code.append(types)
        for typ, val in specs:
            if typ == "large":
                self.code.extend(((val >> 8) & 0xFF, val & 0xFF))
            elif typ == "small":
                assert 0 <= val <= 255
                self.code.append(val)
            elif typ == "var":
                self.code.append(val)
            else:
                raise ValueError(typ)

    def op2(self, op, spec1, spec2):
        if spec1[0] in ("small", "var") and spec2[0] in ("small", "var"):
            self.op2_long(op, spec1, spec2)
        else:
            self.varop("2OP", op, spec1, spec2)

    def emit_branch_offset(self, on_true, offset):
        off = offset & 0x3FFF
        b1 = (0x80 if on_true else 0) | ((off >> 8) & 0x3F)
        self.code.extend((b1, off & 0xFF))

    def branch_placeholder(self, on_true):
        pos = len(self.code)
        self.emit_branch_offset(on_true, 0)
        return pos

    def patch_branch(self, pos, on_true, target_addr):
        after = CODE_ORG + pos + 2
        offset = target_addr - after + 2
        assert -8192 <= offset <= 8191, offset
        off = offset & 0x3FFF
        self.code[pos] = (0x80 if on_true else 0) | ((off >> 8) & 0x3F)
        self.code[pos + 1] = off & 0xFF

    def patch_jump(self, pos, target_addr):
        after_operand = CODE_ORG + pos + 2
        offset = target_addr - after_operand + 2
        assert -32768 <= offset <= 32767, offset
        val = offset & 0xFFFF
        self.code[pos] = (val >> 8) & 0xFF
        self.code[pos + 1] = val & 0xFF

    def call_placeholder(self, arg_specs=(), store_var=16):
        specs = [L(0)] + list(arg_specs)
        start = len(self.code)
        self.varop("VAR", 0x00, *specs)
        pos = start + 2  # opcode + types byte; first operand is 2-byte word
        self.code.append(store_var)
        return pos

    def patch_call(self, pos, routine_addr):
        assert routine_addr % 2 == 0
        packed = routine_addr // 2
        self.code[pos] = (packed >> 8) & 0xFF
        self.code[pos + 1] = packed & 0xFF

    def routine_header(self, nlocals, init_values=None):
        assert 0 <= nlocals <= 15
        self.align_even()
        addr = self.addr()
        self.code.append(nlocals)
        vals = list(init_values) if init_values is not None else [0] * nlocals
        assert len(vals) == nlocals
        for v in vals:
            self.code.extend(((v >> 8) & 0xFF, v & 0xFF))
        return addr

    def finish(self):
        mem = self.mem
        code_end = CODE_ORG + len(self.code)
        if code_end > len(mem):
            mem.extend(b"\x00" * (code_end - len(mem)))
        if len(mem) % 2:
            mem.append(0)
        assert len(mem) <= a2zm.MAX_STORY_BYTES
        mem[CODE_ORG:CODE_ORG + len(self.code)] = self.code
        mem[0x00] = 3
        mem[0x01] = 0x00
        mem[0x02:0x04] = (1).to_bytes(2, "big")
        mem[0x04:0x06] = HIGH_BASE.to_bytes(2, "big")
        mem[0x06:0x08] = CODE_ORG.to_bytes(2, "big")
        mem[0x08:0x0A] = DICT_ADDR.to_bytes(2, "big")
        mem[0x0A:0x0C] = OBJ_TABLE.to_bytes(2, "big")
        mem[0x0C:0x0E] = GLOBALS.to_bytes(2, "big")
        mem[0x0E:0x10] = self.static_base.to_bytes(2, "big")
        mem[0x10:0x12] = (0).to_bytes(2, "big")
        mem[0x12:0x18] = b"A2ZM01"
        mem[0x18:0x1A] = ABBR_TABLE.to_bytes(2, "big")
        mem[0x1A:0x1C] = (len(mem) // 2).to_bytes(2, "big")
        mem[0x1C:0x1E] = (0).to_bytes(2, "big")
        mem[0x1E] = 0
        mem[0x1F] = 0
        mem[0x20] = 24
        mem[0x21] = 80
        checksum = sum(mem[0x40:]) & 0xFFFF
        mem[0x1C:0x1E] = checksum.to_bytes(2, "big")
        return bytes(mem)


def run_story(story, input_lines=None, seed=a2zm.DEFAULT_SEED, max_steps=a2zm.MAX_STEPS):
    interp = a2zm.Interpreter(story.finish(), input_lines=input_lines,
                              seed=seed, max_steps=max_steps)
    interp.run()
    return interp


def obj_entry(num):
    return OBJ_TABLE + 62 + (num - 1) * 9


def build_save_restore_story():
    """Routine-local save/restore roundtrip driven by sread commands."""
    st = Story()
    pcall = st.call_placeholder([], store_var=16)
    st.print_literal("M")
    st.varop("VAR", 0x06, V(16))
    st.op0(0x0A)

    r = st.routine_header(1, [5])
    st.print_literal("R")
    st.varop("VAR", 0x08, L(0x7777))       # stack before save
    st.op0(0x05)                              # save
    psave = st.branch_placeholder(True)
    st.print_literal("SAVE_FAIL")
    st.op0(0x0A)
    ok = st.addr()
    st.patch_branch(psave, True, ok)
    st.print_literal("O")
    st.varop("VAR", 0x07, S(100))
    st.code.append(18)                        # global18 = random 100
    st.varop("VAR", 0x06, V(18))
    st.mem[0x0200] = 10
    st.mem[0x0240] = 4
    st.varop("VAR", 0x04, L(0x0200), L(0x0240))
    st.op2(0x10, L(0x0201), S(0))
    st.code.append(17)                        # global17 = first input char
    st.varop("VAR", 0x05, V(17))
    st.op2(0x01, V(17), S(ord("q")))
    pje = st.branch_placeholder(True)
    st.op2(0x0D, S(1), S(9))                  # mutate local1
    st.varop("VAR", 0x08, L(0x8888))         # mutate stack
    st.op2(0x0D, S(20), L(0x2222))            # mutate dynamic memory
    st.op0(0x06)                              # restore
    prest = st.branch_placeholder(True)
    rfail = st.addr()
    st.patch_branch(prest, True, rfail)
    st.print_literal("RESTORE_FAIL")
    st.op0(0x0A)
    qpath = st.addr()
    st.patch_branch(pje, True, qpath)
    st.varop("VAR", 0x06, V(1))               # local1 (5 after restore)
    st.varop("VAR", 0x09, S(19))             # pull saved stack word 0x7777
    st.varop("VAR", 0x06, V(19))
    st.op1(0x0B, V(1))                        # ret 5 to main
    st.patch_call(pcall, r)
    return st


def build_restore_probe_story():
    """Restore-only story: branches on restore failure to print F."""
    st = Story()
    st.print_literal("A")
    st.op0(0x06)
    p = st.branch_placeholder(True)
    st.print_literal("BAD")
    st.op0(0x0A)
    fail = st.addr()
    st.patch_branch(p, True, fail)
    st.print_literal("F")
    st.op0(0x0A)
    return st


class TextTests(unittest.TestCase):
    def test_literal_text_alphabets_numbers_and_print_ret(self):
        st = Story()
        st.print_literal("Hello, world! 123\n")
        st.op0(0x04)
        st.varop("VAR", 0x06, L(0xFFFF))
        st.varop("VAR", 0x05, S(13))
        st.varop("VAR", 0x05, S(33))
        p2 = st.call_placeholder([], store_var=16)
        st.varop("VAR", 0x06, V(16))
        st.varop("VAR", 0x05, S(10))
        st.op0(0x0A)
        r = st.routine_header(0)
        st.print_literal("ret", ret=True)
        st.patch_call(p2, r)
        i = run_story(st)
        self.assertEqual(i.output_text, "Hello, world! 123\n-1\n!ret\n1\n")

    def test_text_addresses_abbreviations_and_codecs(self):
        st = Story()
        static_str = st.add_string("Static!")
        packed_str = st.add_string("Packed?")
        st.set_abbreviation(0, "ab")
        st.op1(0x07, L(static_str))
        st.varop("VAR", 0x05, S(32))
        st.op1(0x0D, L(packed_str // 2))
        st.varop("VAR", 0x05, S(32))
        st.op0(0x02)  # literal: abbreviation 0 + padding shift
        word = 0x8000 | (1 << 10) | (0 << 5) | 5
        st.code.extend(((word >> 8) & 0xFF, word & 0xFF))
        st.op0(0x0A)
        i = run_story(st)
        self.assertEqual(i.output_text, "Static! Packed? ab")
        mem = st.finish()
        self.assertEqual(a2zm.decode_ztext(mem, static_str), "Static!")
        self.assertEqual(a2zm.decode_ztext(a2zm.encode_ztext("Hi!"), 0), "Hi!")
        self.assertTrue(a2zm.encode_ztext("Hi!")[-2] & 0x80)
        self.assertEqual(a2zm.decode_ztext(
            b"\x00\x00" + a2zm.encode_ztext("z"), 2), "z")

    def test_screen_window_noops_and_validation(self):
        st = Story()
        st.op0(0x0C)              # show_status no-op
        st.varop("VAR", 0x0A, S(1))  # split_window no-op
        st.varop("VAR", 0x0B, S(0))  # set_window 0 no-op
        st.op0(0x04)              # nop
        st.print_literal("ok")
        st.op0(0x0A)
        self.assertEqual(run_story(st).output_text, "ok")
        bad = Story()
        bad.varop("VAR", 0x0B, S(2))
        bad.op0(0x0A)
        with self.assertRaises(a2zm.ZmError):
            run_story(bad)


class ArithmeticControlTests(unittest.TestCase):
    def test_arithmetic_logic_and_stack(self):
        st = Story()
        st.varop("VAR", 0x08, S(7))
        st.varop("VAR", 0x08, S(3))
        st.varop("VAR", 0x09, S(16))  # pop 3 -> global 16
        st.varop("VAR", 0x09, S(17))  # pop 7 -> global 17
        st.op2(0x14, V(17), V(16)); st.code.append(18); st.varop("VAR", 0x06, V(18))
        st.varop("VAR", 0x05, S(32))
        st.op2(0x15, V(17), V(16)); st.code.append(18); st.varop("VAR", 0x06, V(18))
        st.varop("VAR", 0x05, S(32))
        st.op2(0x16, S(7), S(3)); st.code.append(18); st.varop("VAR", 0x06, V(18))
        st.varop("VAR", 0x05, S(32))
        st.op2(0x17, L(0xFFF9), S(3)); st.code.append(19)
        st.varop("VAR", 0x06, V(19)); st.varop("VAR", 0x05, S(32))
        st.op2(0x18, L(0xFFF9), S(3)); st.code.append(19)
        st.varop("VAR", 0x06, V(19)); st.varop("VAR", 0x05, S(32))
        st.op2(0x08, L(0x0F0F), L(0x00F0)); st.code.append(19)
        st.op2(0x09, V(19), S(0xFF)); st.code.append(19)
        st.op1(0x0F, V(19)); st.code.append(19)
        st.varop("VAR", 0x06, V(19))
        st.varop("VAR", 0x05, S(32))
        # inc/dec and load on global 20: 5 -> 6 -> 5
        st.op2(0x0D, S(20), S(5))
        st.op1(0x05, S(20))
        st.op1(0x06, S(20))
        st.op1(0x0E, S(20)); st.code.append(19)
        st.varop("VAR", 0x06, V(19))
        st.varop("VAR", 0x05, S(10))
        st.op0(0x0A)
        i = run_story(st)
        self.assertEqual(i.output_text, "10 4 21 -2 -1 -256 5\n")

    def test_calls_locals_je_jump_and_print_ret(self):
        st = Story()
        pcall = st.call_placeholder([S(21)], store_var=16)
        st.varop("VAR", 0x06, V(16))
        st.varop("VAR", 0x05, S(32))
        # je with 4 operands in 2OPVAR form: true -> skip BAD literal
        st.varop("2OP", 0x01, S(3), S(4), S(5), S(3))
        pj = st.branch_placeholder(True)
        st.print_literal("BAD")
        tgt = st.addr()
        st.patch_branch(pj, True, tgt)
        # jump over BAD2
        jpos = st.op1_large_placeholder(0x0C)
        st.print_literal("BAD2")
        tgt2 = st.addr()
        st.patch_jump(jpos, tgt2)
        st.print_literal("OK")
        st.op0(0x0A)
        double = st.routine_header(1)
        st.op2(0x14, V(1), V(1)); st.code.append(1)  # local1 = local1 + local1
        st.op1(0x0B, V(1))  # ret local1
        st.patch_call(pcall, double)
        i = run_story(st)
        self.assertEqual(i.output_text, "42 OK")

    def test_branch_ops_and_object_branch_stores(self):
        st = Story()
        st.object(1, "Root", child=2)
        st.object(2, "Box", parent=1, child=3)
        st.object(3, "Key", parent=2, sibling=4, attrs=(1 << 31))
        st.object(4, "Coin", parent=2)
        # global 17 = 0, global 18 = 1 for inc_chk/dec_chk
        st.op2(0x0D, S(17), S(0))
        st.op2(0x0D, S(18), S(1))
        calls = []
        expected = []

        def call_print(routine, arg_specs, result, store_var=16):
            pos = st.call_placeholder(arg_specs, store_var=store_var)
            calls.append((pos, routine))
            st.varop("VAR", 0x06, V(store_var))
            st.varop("VAR", 0x05, S(32))
            expected.append(result)

        call_print(0, [S(0)], 1)       # r_jz
        call_print(0, [S(1)], 0)
        call_print(1, [L(0xFFFF), S(0)], 1)  # r_jl -1 < 0
        call_print(1, [S(1), S(0)], 0)
        call_print(2, [S(2), L(0xFFFF)], 1)  # r_jg 2 > -1
        call_print(3, [S(0x0A), S(0x02)], 1)  # test
        call_print(3, [S(0x0A), S(0x04)], 0)
        call_print(4, [], 1)  # inc_chk global17 0->1 > 0
        call_print(5, [], 1)  # dec_chk global18 1->0 < 1
        call_print(6, [S(3), S(2)], 1)  # jin 3 in 2
        call_print(6, [S(3), S(1)], 0)
        call_print(7, [S(3), S(0)], 1)  # test_attr 3 attr0
        call_print(7, [S(3), S(30)], 0)
        call_print(8, [S(3)], 1)  # get_sibling 3 -> 4
        call_print(8, [S(4)], 0)  # get_sibling 4 -> 0
        call_print(9, [S(1)], 1)  # get_child 1 -> 2
        st.op0(0x0A)

        r_jz = st.routine_header(1)
        st.op1(0x00, V(1))
        st.emit_branch_offset(True, 1)
        st.op0(0x01)
        r_jl = st.routine_header(2)
        st.op2(0x02, V(1), V(2))
        st.emit_branch_offset(True, 1)
        st.op0(0x01)
        r_jg = st.routine_header(2)
        st.op2(0x03, V(1), V(2))
        st.emit_branch_offset(True, 1)
        st.op0(0x01)
        r_test = st.routine_header(2)
        st.op2(0x07, V(1), V(2))
        st.emit_branch_offset(True, 1)
        st.op0(0x01)
        r_inc = st.routine_header(0)
        st.op2(0x05, S(17), S(0))
        st.emit_branch_offset(True, 1)
        st.op0(0x01)
        r_dec = st.routine_header(0)
        st.op2(0x04, S(18), S(1))
        st.emit_branch_offset(True, 1)
        st.op0(0x01)
        r_jin = st.routine_header(2)
        st.op2(0x06, V(1), V(2))
        st.emit_branch_offset(True, 1)
        st.op0(0x01)
        r_attr = st.routine_header(2)
        st.op2(0x0A, V(1), V(2))
        st.emit_branch_offset(True, 1)
        st.op0(0x01)
        r_sib = st.routine_header(1)
        st.op1(0x01, V(1)); st.code.append(19)  # store sibling in global 19
        st.emit_branch_offset(True, 1)
        st.op0(0x01)
        r_child = st.routine_header(1)
        st.op1(0x02, V(1)); st.code.append(19)  # store child in global 19
        st.emit_branch_offset(True, 1)
        st.op0(0x01)

        routines = [r_jz, r_jl, r_jg, r_test, r_inc, r_dec, r_jin, r_attr, r_sib, r_child]
        for pos, idx in calls:
            st.patch_call(pos, routines[idx])
        i = run_story(st)
        self.assertEqual(i.output_text, " ".join(str(x) for x in expected) + " ")
        def gword(var):
            off = GLOBALS + 2 * (var - 16)
            return (i.mem[off] << 8) | i.mem[off + 1]
        self.assertEqual(gword(17), 1)
        self.assertEqual(gword(18), 0)
        self.assertEqual(gword(19), 2)  # global19 = child of obj1

    def test_ret_popped_call_zero_and_extra_args(self):
        st = Story()
        st.varop("VAR", 0x00, S(0)); st.code.append(16)  # call 0 -> 0
        st.varop("VAR", 0x06, V(16)); st.varop("VAR", 0x05, S(32))
        p1 = st.call_placeholder([], store_var=16)
        st.varop("VAR", 0x06, V(16)); st.varop("VAR", 0x05, S(32))
        p2 = st.call_placeholder([], store_var=16)
        st.varop("VAR", 0x06, V(16)); st.varop("VAR", 0x05, S(32))
        p3 = st.call_placeholder([S(99), S(98)], store_var=16)
        st.varop("VAR", 0x06, V(16)); st.varop("VAR", 0x05, S(32))
        p4 = st.call_placeholder([], store_var=16)
        st.varop("VAR", 0x06, V(16))
        st.op0(0x0A)
        r_popped = st.routine_header(0)
        st.varop("VAR", 0x08, S(123))
        st.op0(0x08)  # ret_popped
        r_ret = st.routine_header(0)
        st.op1(0x0B, S(7))
        r_false = st.routine_header(0)
        st.op0(0x01)
        r_init = st.routine_header(1, [0x2A])
        st.op1(0x0B, V(1))  # return header initial value 42
        st.patch_call(p1, r_popped)
        st.patch_call(p2, r_ret)
        st.patch_call(p3, r_false)
        st.patch_call(p4, r_init)
        i = run_story(st)
        self.assertEqual(i.output_text, "0 123 7 0 42")


class ObjectMemoryTests(unittest.TestCase):
    def test_objects_properties_attributes_and_tree(self):
        st = Story()
        st.object(1, "Room", child=2, props=[(5, b"\x07"), (3, b"\x12\x34")])
        st.object(2, "Box", parent=1, child=3, props=[(4, b"Z")])
        st.object(3, "Key", parent=2, sibling=4, attrs=(1 << 31), props=[(2, b"A")])
        st.object(4, "Coin", parent=2)

        st.op1(0x0A, S(1)); st.varop("VAR", 0x05, S(32))
        st.op1(0x0A, S(2)); st.varop("VAR", 0x05, S(32))
        st.op1(0x0A, S(3)); st.varop("VAR", 0x05, S(32))
        st.op1(0x03, S(3)); st.code.append(16)  # get_parent 3
        st.varop("VAR", 0x06, V(16)); st.varop("VAR", 0x05, S(32))
        st.op1(0x02, S(1)); st.code.append(16)  # get_child 1 (store+branch)
        st.emit_branch_offset(True, 2)
        st.varop("VAR", 0x06, V(16)); st.varop("VAR", 0x05, S(32))
        st.op1(0x03, S(1)); st.code.append(16)
        st.varop("VAR", 0x06, V(16)); st.varop("VAR", 0x05, S(32))
        st.op2(0x11, S(1), S(5)); st.code.append(16)
        st.varop("VAR", 0x06, V(16)); st.varop("VAR", 0x05, S(32))
        st.op2(0x11, S(1), S(3)); st.code.append(16)
        st.varop("VAR", 0x06, V(16)); st.varop("VAR", 0x05, S(32))
        st.op2(0x11, S(1), S(2)); st.code.append(16)
        st.varop("VAR", 0x06, V(16)); st.varop("VAR", 0x05, S(32))
        st.op2(0x12, S(1), S(3)); st.code.append(16)  # get_prop_addr
        st.op1(0x04, V(16)); st.code.append(17)  # get_prop_len
        st.varop("VAR", 0x06, V(17)); st.varop("VAR", 0x05, S(32))
        for prop, reg in ((0, 16), (5, 16), (3, 16)):
            st.op2(0x13, S(1), S(prop)); st.code.append(reg)
            st.varop("VAR", 0x06, V(reg)); st.varop("VAR", 0x05, S(32))
        st.varop("VAR", 0x03, S(2), S(4), S(0x55))  # put_prop obj2 prop4 0x55
        st.op2(0x11, S(2), S(4)); st.code.append(16)
        st.varop("VAR", 0x06, V(16)); st.varop("VAR", 0x05, S(32))
        st.varop("VAR", 0x03, S(1), S(5), S(9))
        st.op2(0x11, S(1), S(5)); st.code.append(16)
        st.varop("VAR", 0x06, V(16)); st.varop("VAR", 0x05, S(32))
        # attributes: set/clear attr5, set attr31 on object 2
        st.op2(0x0B, S(2), S(5))
        st.op2(0x0C, S(2), S(5))
        st.op2(0x0B, S(2), S(31))
        # insert 3 into 1; print parent3, child1, sibling3
        st.op2(0x0E, S(3), S(1))
        for op1op, arg in ((0x03, S(3)), (0x02, S(1))):
            st.op1(op1op, arg); st.code.append(16)
            if op1op == 0x02:
                st.emit_branch_offset(True, 2)
            st.varop("VAR", 0x06, V(16)); st.varop("VAR", 0x05, S(32))
        st.op1(0x01, S(3)); st.code.append(16)  # get_sibling 3 (store+branch)
        st.emit_branch_offset(True, 2)
        st.varop("VAR", 0x06, V(16)); st.varop("VAR", 0x05, S(32))
        # remove 3 from 1; print parent3, child1
        st.op1(0x09, S(3))
        for op1op, arg in ((0x03, S(3)), (0x02, S(1))):
            st.op1(op1op, arg); st.code.append(16)
            if op1op == 0x02:
                st.emit_branch_offset(True, 2)
            st.varop("VAR", 0x06, V(16)); st.varop("VAR", 0x05, S(32))
        st.op0(0x0A)
        i = run_story(st)
        expected = (
            "Room Box Key 2 2 0 7 4660 0 2 5 3 0 85 9 "
            "1 3 2 0 2 "
        )
        self.assertEqual(i.output_text, expected)
        # Tree after: obj3 detached, obj1 child 2, obj2 child 4
        self.assertEqual(i.mem[obj_entry(3) + 4], 0)
        self.assertEqual(i.mem[obj_entry(3) + 5], 0)
        self.assertEqual(i.mem[obj_entry(1) + 6], 2)
        self.assertEqual(i.mem[obj_entry(2) + 6], 4)
        self.assertEqual(i.mem[obj_entry(4) + 4], 2)
        # Attr 0 on obj3; attr5 cleared on obj2; attr31 set on obj2
        self.assertEqual(i.mem[obj_entry(3)] & 0x80, 0x80)
        self.assertEqual(i.mem[obj_entry(2)] & 0x04, 0)
        self.assertEqual(i.mem[obj_entry(2) + 3] & 0x01, 0x01)

    def test_long_property_leading_word_and_put_prop_error(self):
        st = Story()
        st.object(1, "Long", props=[(6, b"WXYZ"), (2, b"x")])
        st.op2(0x11, S(1), S(6)); st.code.append(16)
        st.varop("VAR", 0x06, V(16)); st.varop("VAR", 0x05, S(32))
        st.op2(0x12, S(1), S(6)); st.code.append(16)  # prop addr
        st.op1(0x04, V(16)); st.code.append(17)      # prop len
        st.varop("VAR", 0x06, V(17)); st.varop("VAR", 0x05, S(32))
        st.op2(0x13, S(1), S(6)); st.code.append(16)  # next prop -> 2
        st.varop("VAR", 0x06, V(16))
        st.op0(0x0A)
        i = run_story(st)
        self.assertEqual(i.output_text, "22360 4 2")
        bad = Story(); bad.object(1, "Long", props=[(6, b"WXYZ")])
        bad.varop("VAR", 0x03, S(1), S(6), S(1)); bad.op0(0x0A)
        with self.assertRaises(a2zm.ZmError):
            run_story(bad)

    def test_memory_arrays_readonly_bounds_and_prop_errors(self):
        st = Story()
        st.varop("VAR", 0x01, L(0x0180), S(2), L(0x1234))  # storew
        st.varop("VAR", 0x02, L(0x0180), S(10), S(0xAB))  # storeb
        st.op2(0x0F, L(0x0180), S(2)); st.code.append(16)  # loadw
        st.varop("VAR", 0x06, V(16)); st.varop("VAR", 0x05, S(32))
        st.op2(0x10, L(0x0180), S(10)); st.code.append(16)  # loadb
        st.varop("VAR", 0x06, V(16)); st.varop("VAR", 0x05, S(32))
        st.op1(0x04, S(0)); st.code.append(16)  # get_prop_len 0 -> 0
        st.varop("VAR", 0x06, V(16))
        st.op0(0x0A)
        i = run_story(st)
        self.assertEqual(i.output_text, "4660 171 0")

        for emit in (
            lambda s: s.varop("VAR", 0x01, L(0x0900), S(0), S(1)),
            lambda s: s.op2(0x10, L(0xFFF0), L(0x0100)),
            lambda s: s.op1(0x03, S(0)),
            lambda s: s.op1(0x03, L(256)),
            lambda s: s.op2(0x0B, S(1), S(32)),
        ):
            s = Story(); emit(s); s.op0(0x0A)
            with self.assertRaises(a2zm.ZmError):
                run_story(s)
        # put_prop on a missing property is a strict error
        s = Story(); s.object(1, "A", props=[(2, b"x")])
        s.varop("VAR", 0x03, S(1), S(7), S(1)); s.op0(0x0A)
        with self.assertRaises(a2zm.ZmError):
            run_story(s)
        # put_prop on a long property (>2 bytes) is a strict error
        s = Story(); s.object(1, "A", props=[(2, b"abc")])
        s.varop("VAR", 0x03, S(1), S(2), S(1)); s.op0(0x0A)
        with self.assertRaises(a2zm.ZmError):
            run_story(s)


class InputTests(unittest.TestCase):
    def test_sread_dictionary_tokenization_and_parse_buffer(self):
        st = Story()
        st.set_dictionary(["hello", "world", "foo"], separators=".")
        st.mem[0x0200] = 40
        st.mem[0x0240] = 8
        st.varop("VAR", 0x04, L(0x0200), L(0x0240))
        st.op0(0x0A)
        i = run_story(st, input_lines=["Hello world. foo\n"])
        mem = i.mem
        self.assertEqual(bytes(mem[0x0201:0x0201 + 17]), b"hello world. foo\x00")
        self.assertEqual(mem[0x0241], 4)
        entries_start = DICT_ADDR + 2 + len(st.dict_seps)
        expected = [
            (entries_start + 4 * st.dict_entries.index(dict_encode("hello")), 5, 1),
            (entries_start + 4 * st.dict_entries.index(dict_encode("world")), 5, 7),
            (0, 1, 12),  # separator token not in dictionary
            (entries_start + 4 * st.dict_entries.index(dict_encode("foo")), 3, 14),
        ]
        got = []
        for k in range(4):
            e = 0x0242 + 4 * k
            got.append(((mem[e] << 8) | mem[e + 1], mem[e + 2], mem[e + 3]))
        self.assertEqual(got, expected)

    def test_sread_truncation_errors_and_dictionary_separator_in_dict(self):
        st = Story()
        st.set_dictionary(["hello", "world"])
        st.mem[0x0200] = 20
        st.mem[0x0240] = 1
        st.varop("VAR", 0x04, L(0x0200), L(0x0240))
        st.op0(0x0A)
        i = run_story(st, input_lines=["hello world"])
        self.assertEqual(i.mem[0x0241], 1)
        self.assertEqual(i.mem[0x0244], 5)
        # separator present in dictionary resolves to its entry address
        st2 = Story()
        st2.set_dictionary(["."], separators=".")
        st2.mem[0x0200] = 10
        st2.mem[0x0240] = 4
        st2.varop("VAR", 0x04, L(0x0200), L(0x0240))
        st2.op0(0x0A)
        i2 = run_story(st2, input_lines=["."])
        entries_start = DICT_ADDR + 2 + len(st2.dict_seps)
        self.assertEqual(((i2.mem[0x0242] << 8) | i2.mem[0x0243]), entries_start)
        # oversized input and exhausted input are strict errors
        st3 = Story(); st3.mem[0x0200] = 3; st3.mem[0x0240] = 2
        st3.varop("VAR", 0x04, L(0x0200), L(0x0240)); st3.op0(0x0A)
        with self.assertRaises(a2zm.ZmError):
            run_story(st3, input_lines=["toolong"])
        with self.assertRaises(a2zm.ZmError):
            run_story(st3, input_lines=[])
        # invalid input character
        with self.assertRaises(a2zm.ZmError):
            run_story(st3, input_lines=["a\tb"])


class RuntimeLimitTests(unittest.TestCase):
    def test_random_verify_restart_and_unsupported(self):
        st = Story()
        st.varop("VAR", 0x07, S(100)); st.code.append(16)
        st.varop("VAR", 0x07, S(100)); st.code.append(17)
        st.op0(0x0D)  # verify
        st.emit_branch_offset(True, 1)  # true -> return 1 (halt)
        st.print_literal("BAD")
        st.op0(0x0A)
        i1 = run_story(st, seed=123)
        i2 = run_story(st, seed=123)
        self.assertEqual(i1.output_text, "")
        self.assertEqual(i1.mem[GLOBALS:GLOBALS + 4], i2.mem[GLOBALS:GLOBALS + 4])
        raw = bytearray(st.finish())
        raw[0x1C] ^= 0xFF
        i3 = a2zm.Interpreter(raw)
        i3.run()
        self.assertEqual(i3.output_text, "BAD")
        # unsupported save / restore / v4 VAR opcode
        for op in (0x05, 0x06):
            bad = Story(); bad.op0(op); bad.op0(0x0A)
            with self.assertRaises(a2zm.ZmError):
                run_story(bad)
        bad = Story(); bad.varop("VAR", 0x0C, S(1)); bad.op0(0x0A)
        with self.assertRaises(a2zm.ZmError):
            run_story(bad)
        # restart resets PC; guarded by step limit
        rs = Story(); rs.op0(0x0B); rs.op0(0x07); rs.op0(0x0A)
        with self.assertRaises(a2zm.ZmError) as cm:
            run_story(rs, max_steps=7)
        self.assertIn("step limit", str(cm.exception))
        # random negative seed and 0 are deterministic/store 0
        rr = Story()
        rr.varop("VAR", 0x07, L(0xFFF9)); rr.code.append(16)
        rr.varop("VAR", 0x07, S(0)); rr.code.append(17)
        rr.op0(0x0A)
        ir = run_story(rr)
        self.assertEqual(ir.mem[GLOBALS:GLOBALS + 4], b"\x00\x00\x00\x00")

    def test_header_strict_errors_and_instruction_limits(self):
        st = Story(); st.op0(0x0A); raw = st.finish()
        bads = []
        b = bytearray(raw); b[0] = 4; bads.append(bytes(b))
        b = bytearray(raw); b[0x1A:0x1C] = (999).to_bytes(2, "big"); bads.append(bytes(b))
        b = bytearray(raw); b[0x0E:0x10] = (0x2000).to_bytes(2, "big"); bads.append(bytes(b))
        b = bytearray(raw); b[0x04:0x06] = (0x0400).to_bytes(2, "big"); bads.append(bytes(b))
        b = bytearray(raw); b[0x06:0x08] = (0x1800).to_bytes(2, "big"); bads.append(bytes(b))
        b = bytearray(raw); b[0x0C:0x0E] = (0x0500).to_bytes(2, "big"); bads.append(bytes(b))
        b = bytearray(raw); b[0x0A:0x0C] = (0x04F0).to_bytes(2, "big"); bads.append(bytes(b))
        b = bytearray(raw); b[0x18:0x1A] = (0x1790).to_bytes(2, "big"); bads.append(bytes(b))
        b = bytearray(raw); b[0x08:0x0A] = (0x0500).to_bytes(2, "big"); b[0x0501] = 3; bads.append(bytes(b))
        b = bytearray(raw); b[0x0E:0x10] = (0x0503).to_bytes(2, "big"); bads.append(bytes(b))
        for story in bads:
            with self.assertRaises(a2zm.ZmError):
                a2zm.Interpreter(story)
        with self.assertRaises(a2zm.ZmError):
            a2zm.Interpreter(b"short")
        with self.assertRaises(a2zm.ZmError):
            a2zm.Interpreter(raw + b"\x00" * 70000)
        # stack underflow / overflow
        su = Story(); su.varop("VAR", 0x09, S(1)); su.op0(0x0A)
        with self.assertRaises(a2zm.ZmError):
            run_story(su)
        so = Story()
        for i in range(a2zm.MAX_STACK + 1):
            so.varop("VAR", 0x08, S(i & 0xFF))
        so.op0(0x0A)
        with self.assertRaises(a2zm.ZmError):
            run_story(so)
        # division by zero
        dz = Story(); dz.op2(0x17, S(5), S(0)); dz.code.append(16); dz.op0(0x0A)
        with self.assertRaises(a2zm.ZmError):
            run_story(dz)
        # local variable out of range
        lr = Story(); pos = lr.call_placeholder([], store_var=16)
        lr.op0(0x0A)
        r = lr.routine_header(0)
        lr.op2(0x14, S(1), S(2)); lr.code.append(1)
        lr.op0(0x00)
        lr.patch_call(pos, r)
        with self.assertRaises(a2zm.ZmError):
            run_story(lr)
        # call depth limit via self-recursion
        cr = Story(); pos = cr.call_placeholder([], store_var=16); cr.op0(0x0A)
        r = cr.routine_header(0); pos2 = cr.call_placeholder([], store_var=16); cr.op0(0x01)
        cr.patch_call(pos, r); cr.patch_call(pos2, r)
        with self.assertRaises(a2zm.ZmError) as cm:
            run_story(cr, max_steps=1000)
        self.assertIn("call depth", str(cm.exception))
        # infinite loop hits step limit
        il = Story(); jpos = il.op1_large_placeholder(0x0C)
        il.code.append(0x00)  # padding to keep addresses
        target = CODE_ORG
        il.patch_jump(jpos, target)
        with self.assertRaises(a2zm.ZmError) as cm:
            run_story(il, max_steps=5)
        self.assertIn("step limit", str(cm.exception))
        # malformed text address / abbreviation recursion errors
        with self.assertRaises(a2zm.ZmError):
            a2zm.decode_ztext(b"\x00", 0)
        with self.assertRaises(a2zm.ZmError):
            a2zm.decode_ztext(b"\x84\x00" + b"\x00" * 10, 0, abbr_table=0)
        # self-referential abbreviation string hits expansion depth limit
        mem = bytearray(256)
        mem[0x40:0x42] = b"\x84\x00"  # string at 0x40 uses abbreviation group 0, slot 0
        mem[0x80:0x82] = (0x40 // 2).to_bytes(2, "big")
        with self.assertRaises(a2zm.ZmError):
            a2zm.decode_ztext(mem, 0x40, abbr_table=0x80)


class CliTests(unittest.TestCase):
    def _write(self, tmp, name, data):
        path = os.path.join(tmp, name)
        with open(path, "wb") as fh:
            fh.write(data)
        return path

    def test_cli_exit_codes_and_sread_input(self):
        with tempfile.TemporaryDirectory(prefix="a2zm-test-") as tmp:
            st = Story(); st.print_literal("ok"); st.op0(0x0A)
            ok = self._write(tmp, "ok.z3", st.finish())
            res = subprocess.run([PY, "-I", "-B", TOOL, ok], capture_output=True, text=True)
            self.assertEqual(res.returncode, 0, res.stderr)
            self.assertEqual(res.stdout, "ok")
            bad = bytearray(st.finish()); bad[0] = 9
            badp = self._write(tmp, "bad.z3", bytes(bad))
            res = subprocess.run([PY, "-I", "-B", TOOL, badp], capture_output=True, text=True)
            self.assertEqual(res.returncode, 1)
            self.assertIn("a2zm:", res.stderr)
            res = subprocess.run([PY, "-I", "-B", TOOL, os.path.join(tmp, "none.z3")],
                                 capture_output=True, text=True)
            self.assertEqual(res.returncode, 2)
            self.assertIn("a2zm:", res.stderr)
            res = subprocess.run([PY, "-I", "-B", TOOL], capture_output=True, text=True)
            self.assertEqual(res.returncode, 2)
            echo = Story()
            echo.set_dictionary(["hi"])
            echo.mem[0x0200] = 10
            echo.mem[0x0240] = 4
            echo.varop("VAR", 0x04, L(0x0200), L(0x0240))
            echo.op2(0x10, L(0x0201), S(0)); echo.code.append(16)
            echo.varop("VAR", 0x05, V(16))
            echo.op0(0x0A)
            ep = self._write(tmp, "echo.z3", echo.finish())
            res = subprocess.run([PY, "-I", "-B", TOOL, ep], input="HI\n",
                                 capture_output=True, text=True)
            self.assertEqual(res.returncode, 0, res.stderr)
            self.assertEqual(res.stdout, "h")
            res = subprocess.run([PY, "-I", "-B", TOOL, ep, "--input", "Yo\n"],
                                 capture_output=True, text=True)
            self.assertEqual(res.returncode, 0, res.stderr)
            self.assertEqual(res.stdout, "y")
            res = subprocess.run([PY, "-I", "-B", TOOL, ep, "--max-steps", "0"],
                                 capture_output=True, text=True)
            self.assertEqual(res.returncode, 2)


class ValidatorTests(unittest.TestCase):
    def test_story_validator_summary_and_rejections(self):
        st = Story()
        st.op0(0x0A)
        raw = st.finish()
        info = a2zm.validate_story(raw)
        self.assertEqual(info["format"], a2zm.STORY_INFO_FORMAT)
        self.assertIs(info["valid"], True)
        self.assertEqual(info["version"], 3)
        self.assertEqual(info["story_bytes"], len(raw))
        self.assertEqual(info["file_length_words"], len(raw) // 2)
        self.assertIs(info["checksum_valid"], True)
        self.assertEqual(info["high_memory_base"], HIGH_BASE)
        self.assertEqual(info["initial_pc"], CODE_ORG)
        self.assertEqual(info["dictionary_addr"], DICT_ADDR)
        self.assertEqual(info["dictionary_entry_len"], 4)
        self.assertEqual(info["dictionary_entries"], 0)
        self.assertEqual(info["object_table_addr"], OBJ_TABLE)
        self.assertEqual(info["globals_table_addr"], GLOBALS)
        self.assertEqual(info["static_base"], st.static_base)
        self.assertEqual(info["abbreviations_addr"], ABBR_TABLE)
        self.assertEqual(info["dynamic_bytes"], st.static_base)
        self.assertEqual(info["read_only_bytes"], len(raw) - st.static_base)
        self.assertEqual(info, a2zm.validate_story(raw))
        self.assertEqual(json.dumps(info, sort_keys=True),
                         json.dumps(a2zm.validate_story(raw), sort_keys=True))
        # Checksum mismatch is reported, not hidden, and stays structurally valid.
        bad_ck = bytearray(raw)
        bad_ck[0x1C] ^= 0xFF
        ck_info = a2zm.validate_story(bytes(bad_ck))
        self.assertIs(ck_info["checksum_valid"], False)
        self.assertEqual(ck_info["checksum_computed"], info["checksum_computed"])
        # Malformed headers fail closed.
        for mut in (
            lambda b: b.__setitem__(0, 4),
            lambda b: b.__setitem__(slice(0x0E, 0x10), b"\x20\x00"),
            lambda b: b.__setitem__(slice(0x06, 0x08), b"\x18\x00"),
            lambda b: b.__setitem__(slice(0x1A, 0x1C), b"\x03\xE7"),
        ):
            b = bytearray(raw)
            mut(b)
            with self.assertRaises(a2zm.ZmError):
                a2zm.validate_story(bytes(b))
        for bad in (b"short", raw + b"\x00", raw + b"\x00" * 70000):
            with self.assertRaises(a2zm.ZmError):
                a2zm.validate_story(bad)


class SaveRestoreTests(unittest.TestCase):
    def test_memory_save_restore_frames_stack_rng_output(self):
        store = a2zm.MemorySaveStore()
        st = build_save_restore_story()
        raw = st.finish()
        interp = a2zm.Interpreter(raw, input_lines=["a\n", "q\n"], save_store=store)
        interp.run()
        roll = random.Random(a2zm.DEFAULT_SEED).randint(1, 100)
        self.assertEqual(interp.output_text,
                         f"RO{roll}aO{roll}q530583M5")
        self.assertEqual((interp.saves, interp.restores, interp.restore_failures),
                         (1, 1, 0))
        self.assertEqual(interp.input_history, ["a", "q"])
        self.assertEqual(interp.stack, [])
        self.assertEqual(len(interp.frames), 1)
        off = GLOBALS + 2 * (20 - 16)
        self.assertEqual((interp.mem[off] << 8) | interp.mem[off + 1], 0)
        state = store.read()
        self.assertEqual(state["format"], a2zm.SAVE_FORMAT)
        self.assertEqual(len(state["frames"]), 2)
        self.assertEqual(state["frames"][1]["locals"], [5])
        self.assertEqual(state["stack"], [0x7777])
        self.assertEqual(state["rng_state"],
                         a2zm._jsonable(random.Random(a2zm.DEFAULT_SEED).getstate()))
        # Snapshot API roundtrip on a fresh interpreter.
        fresh = a2zm.Interpreter(raw)
        fresh.restore_state(copy.deepcopy(state))
        self.assertEqual((fresh.pc, fresh.halted, fresh.stack),
                         (state["pc"], False, [0x7777]))
        self.assertEqual(fresh.frames[-1].locals, [5])
        self.assertEqual(fresh.steps, 0)  # step guard is not reset by restore

    def test_restore_missing_state_branches_and_store_required(self):
        probe = build_restore_probe_story()
        store = a2zm.MemorySaveStore()
        interp = a2zm.Interpreter(probe.finish(), save_store=store)
        interp.run()
        self.assertEqual(interp.output_text, "AF")
        self.assertEqual((interp.restores, interp.restore_failures), (0, 1))
        with self.assertRaises(a2zm.ZmError):
            a2zm.Interpreter(probe.finish(), save_store=object())
        # Without configured storage both opcodes remain strict errors.
        for op in (0x05, 0x06):
            st = Story()
            st.op0(op)
            st.branch_placeholder(True)
            st.op0(0x0A)
            with self.assertRaises(a2zm.ZmError):
                run_story(st)

    def test_snapshot_validation_rejects_malformed_states(self):
        store = a2zm.MemorySaveStore()
        raw = build_save_restore_story().finish()
        interp = a2zm.Interpreter(raw, input_lines=["a\n", "q\n"], save_store=store)
        interp.run()
        base = store.read()
        fresh = a2zm.Interpreter(raw)
        bads = [
            ("format", "a2zm-save-v0"),
            ("version", 4),
            ("story_sha256", "0" * 64),
            ("pc", -1),
            ("pc", len(raw)),
            ("halted", 0),
            ("mem_b64", ""),
            ("mem_b64", "!!!"),
            ("stack", [0x10000]),
            ("stack", [0] * (a2zm.MAX_STACK + 1)),
            ("frames", []),
            ("frames", [{"locals": [0x10000], "return_pc": None, "result_var": None}]),
            ("frames", [{"locals": [0], "return_pc": len(raw), "result_var": None}]),
            ("frames", [{"locals": [0], "return_pc": None, "result_var": 256}]),
            ("rng_state", []),
            ("default_seed", -1),
        ]
        for key, value in bads:
            state = copy.deepcopy(base)
            state[key] = value
            with self.assertRaises(a2zm.ZmError, msg=f"{key}={value!r}"):
                fresh.restore_state(state)
        other = Story()
        other.print_literal("x")
        other.op0(0x0A)
        with self.assertRaises(a2zm.ZmError):
            a2zm.Interpreter(other.finish()).restore_state(copy.deepcopy(base))


class ZorkCliTests(unittest.TestCase):
    def _write(self, tmp, name, data, mode="wb"):
        path = os.path.join(tmp, name)
        with open(path, mode) as fh:
            fh.write(data)
        return path

    def test_cli_validate_json_and_transcript_deterministic(self):
        with tempfile.TemporaryDirectory(prefix="a2zm-test-") as tmp:
            st = Story()
            st.print_literal("ok")
            st.op0(0x0A)
            raw = st.finish()
            ok = self._write(tmp, "ok.z3", raw)
            cmd = [PY, "-I", "-B", TOOL, ok, "--validate"]
            r1 = subprocess.run(cmd, capture_output=True, text=True)
            r2 = subprocess.run(cmd, capture_output=True, text=True)
            self.assertEqual(r1.returncode, 0, r1.stderr)
            self.assertEqual(r1.stdout, r2.stdout)
            info = json.loads(r1.stdout)
            self.assertEqual(info["format"], a2zm.STORY_INFO_FORMAT)
            self.assertIs(info["valid"], True)
            self.assertIs(info["checksum_valid"], True)
            bad = bytearray(raw)
            bad[0] = 4
            badp = self._write(tmp, "bad.z3", bytes(bad))
            rb = subprocess.run([PY, "-I", "-B", TOOL, badp, "--validate"],
                                capture_output=True, text=True)
            self.assertEqual(rb.returncode, 1)
            # --validate is a JSON-emitting mode: errors are JSON objects.
            err = json.loads(rb.stderr)
            self.assertEqual(err["status"], "error")
            self.assertIn("version", err["error"])
            rm = subprocess.run([PY, "-I", "-B", TOOL, os.path.join(tmp, "no.z3"),
                                 "--validate"], capture_output=True, text=True)
            self.assertEqual(rm.returncode, 2)

            echo = Story()
            echo.set_dictionary(["hi"])
            echo.mem[0x0200] = 10
            echo.mem[0x0240] = 4
            echo.varop("VAR", 0x04, L(0x0200), L(0x0240))
            echo.op2(0x10, L(0x0201), S(0))
            echo.code.append(16)
            echo.varop("VAR", 0x05, V(16))
            echo.op0(0x0A)
            ep = self._write(tmp, "echo.z3", echo.finish())
            tcmd = [PY, "-I", "-B", TOOL, ep, "--input", "HI\n", "--json"]
            t1 = subprocess.run(tcmd, capture_output=True, text=True)
            t2 = subprocess.run(tcmd, capture_output=True, text=True)
            self.assertEqual(t1.returncode, 0, t1.stderr)
            self.assertEqual(t1.stdout, t2.stdout)
            trans = json.loads(t1.stdout)
            self.assertEqual(trans["format"], a2zm.TRANSCRIPT_FORMAT)
            self.assertEqual(trans["status"], "ok")
            self.assertEqual(trans["output"], "h")
            self.assertEqual(trans["input"], ["HI"])
            self.assertEqual(trans["output_sha256"],
                             hashlib.sha256(b"h").hexdigest())
            self.assertEqual(trans["saves"], 0)
            self.assertEqual(trans["restores"], 0)
            self.assertEqual(trans["story"], a2zm.validate_story(echo.finish()))
            tstdin = subprocess.run(
                [PY, "-I", "-B", TOOL, ep, "--json"], input="HI\n",
                capture_output=True, text=True)
            self.assertEqual(tstdin.returncode, 0, tstdin.stderr)
            self.assertEqual(tstdin.stdout, t1.stdout)
            inp = self._write(tmp, "input.txt", "HI\n", mode="w")
            rf = subprocess.run([PY, "-I", "-B", TOOL, ep, "--input-file", inp],
                                capture_output=True, text=True)
            self.assertEqual(rf.returncode, 0, rf.stderr)
            self.assertEqual(rf.stdout, "h")
            rmiss = subprocess.run(
                [PY, "-I", "-B", TOOL, ep, "--input-file",
                 os.path.join(tmp, "missing.txt")], capture_output=True, text=True)
            self.assertEqual(rmiss.returncode, 2)
            self.assertIn("a2zm:", rmiss.stderr)
            rboth = subprocess.run(
                [PY, "-I", "-B", TOOL, ep, "--input", "HI\n",
                 "--input-file", inp], capture_output=True, text=True)
            self.assertEqual(rboth.returncode, 2)

    def test_cli_save_file_roundtrip_and_restore_failures(self):
        with tempfile.TemporaryDirectory(prefix="a2zm-test-") as tmp:
            storyp = self._write(tmp, "save.z3", build_save_restore_story().finish())
            savep = os.path.join(tmp, "slot.sav")
            cmd = [PY, "-I", "-B", TOOL, storyp, "--save-file", savep,
                   "--input", "a\nq\n"]
            roll = random.Random(a2zm.DEFAULT_SEED).randint(1, 100)
            expected = f"RO{roll}aO{roll}q530583M5"
            r1 = subprocess.run(cmd, capture_output=True, text=True)
            self.assertEqual(r1.returncode, 0, r1.stderr)
            self.assertEqual(r1.stdout, expected)
            with open(savep, "rb") as fh:
                saved1 = fh.read()
            state = json.loads(saved1)
            self.assertEqual(state["format"], a2zm.SAVE_FORMAT)
            self.assertEqual(len(state["frames"]), 2)
            self.assertEqual(state["stack"], [0x7777])
            r2 = subprocess.run(cmd, capture_output=True, text=True)
            self.assertEqual(r2.returncode, 0, r2.stderr)
            self.assertEqual(r2.stdout, expected)
            with open(savep, "rb") as fh:
                self.assertEqual(fh.read(), saved1)
            rj = subprocess.run(cmd + ["--json"], capture_output=True, text=True)
            self.assertEqual(rj.returncode, 0, rj.stderr)
            trans = json.loads(rj.stdout)
            self.assertEqual((trans["output"], trans["saves"], trans["restores"],
                              trans["restore_failures"]),
                             (expected, 1, 1, 0))

            probe = self._write(tmp, "probe.z3", build_restore_probe_story().finish())
            missing = os.path.join(tmp, "missing.sav")
            r = subprocess.run([PY, "-I", "-B", TOOL, probe,
                                "--save-file", missing], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)
            self.assertEqual(r.stdout, "AF")
            corrupt = self._write(tmp, "corrupt.sav", "{not json", mode="w")
            r = subprocess.run([PY, "-I", "-B", TOOL, probe,
                                "--save-file", corrupt], capture_output=True, text=True)
            self.assertEqual(r.returncode, 1)
            self.assertIn("invalid save state JSON", r.stderr)
            r = subprocess.run([PY, "-I", "-B", TOOL, probe,
                                "--save-file", savep], capture_output=True, text=True)
            self.assertEqual(r.returncode, 1)
            self.assertIn("story image mismatch", r.stderr)
            r = subprocess.run([PY, "-I", "-B", TOOL, probe],
                               capture_output=True, text=True)
            self.assertEqual(r.returncode, 1)
            self.assertIn("restore requires configured save storage", r.stderr)
            # Save write I/O error is a strict ZmError (exit 1).
            badslot = os.path.join(tmp, "no-such-dir", "slot.sav")
            r = subprocess.run([PY, "-I", "-B", TOOL, storyp,
                                "--save-file", badslot, "--input", "a\nq\n"],
                               capture_output=True, text=True)
            self.assertEqual(r.returncode, 1)
            self.assertIn("save failed", r.stderr)


if __name__ == "__main__":
    unittest.main()
