#!/usr/bin/env python3
"""A2-3728: shipped 65C02 /bin/jq option/edge-case host suite.

Covers the shipped /bin/jq on maux-direct-workstation.hdv (previously only
host-build differential tests in scripts/test-a21819-tools.py /
scripts/test-a21785-equivalence.sh, a MAME smoke script, and incidental
mentions -- no shipped-binary option/edge suite):
  * cli_help + jq_run option parser: -r/-c exact two-character flags,
    repeated flags, flags after operands, -h/--help (both cli_help and the
    jq_run -h branch, including after an operand), unknown flags returning
    2 (retaining prior file output), "--" as an unknown flag (the first
    two-character dash branch catches it before the dead dashdash branch),
    lone "-" as a filter (not stdin), multi-char "-rc" as filter/file,
    empty filter arg, first bare word as filter, remaining operands as
    files, and cmd-relative/typed-case path echo.
  * JSON parser + printer: all value kinds, opaque number lexemes,
    whitespace (LF/CR/CRLF/$8D), string escapes including \\uXXXX,
    duplicate keys, pretty vs compact formatting, parser error messages
    and precedence, trailing garbage, empty/whitespace input.
  * filter chain semantics: fields, indexes, iteration, pipes, keys
    (sorted object keys / array indices), length (string/array/object/
    null, error on numbers/booleans), missing keys / out-of-range indexes
    yielding null, type errors, bare word/bracket filters, stage/name
    limits (32 stages, 256 name bytes).
  * LF $0A vs CR $8D / high-bit input decode on fd 0 and fd >= 3 file
    operands, and rw.c text-mode output encoding ($8D line ends, every
    byte high-bit set, including raw -r newlines/tabs and NUL).
  * bounded no-silent-truncation: exact 4096/4097 input limit, 255/256
    node boundary, depth 24/25, output buffer flush boundaries
    (511/512/513/1024/2048/4094 bytes), chunked reads, chunked writes
    with transfer accounting, multi-file continuation and exit codes,
    open/read errors, and fd1/fd2 write-error behavior.

The suite extracts the actual shipped 65C02 /bin/jq from the staged
maux-direct-workstation.hdv with build/tools/a2minix, pins size + SHA-256
provenance, compiles the tracked $FF00 cmdsim harness
(os/maux/direct/test/cmdsim_a2_3188.c) with vendored vrEmu6502 under
-Werror, and runs every fixture under vrEmu6502. Exit status, stdout and
stderr bytes are compared against independent source-derived Python models
of apps/maux/jq.c, apps/maux/jq_core.h, apps/maux/cli_help.h,
sdk/maux/llvm-mos/rw.c and sdk/maux/include/tinyfmt.h. No host GNU
utility is used as an oracle. HOST simulation only (0 MAME boots, 0 Docker,
0 physical-host access).

The cardless structural stage (--cardless) validates tracked wiring,
compiles the cmdsim harness and self-checks the models; without a staged
card this mode reports SKIP (never PASS) and runs 0 guest binaries. A normal
run without a staged card fails closed (exit 2).

Usage: test-a2-A2-3728-cmd-opt.py [--card HDV] [--bin-dir DIR]
                                  [--cardless] [--keep]
"""
import argparse
import hashlib
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
CARD_DEFAULT = ROOT / "build" / "disks" / "maux-direct-workstation.hdv"
HARNESS = ROOT / "os" / "maux" / "direct" / "test" / "cmdsim_a2_3188.c"
TOOL = "jq"

# Shipped binary on the staged workstation card (size, sha256). This is
# a provenance pin, not the behavioral oracle.
PINNED = {
    TOOL: (
        28852,
        "bf717b329c153515e793d4694319568e4dd0eaa5298608f30b607494d1a562cd",
    ),
}

MAX_CYCLES = 80_000_000
JQ_IN_MAX = 4096
JQ_MAX_NODES = 256
JQ_MAX_DEPTH = 24
JQ_MAX_RESULTS = 256
JQ_MAX_STAGES = 32
JQ_NAMEBUF = 256
JQ_USAGE = b"usage: jq [-r] [-c] [filter] [file ...]\n"

(JQ_NULL, JQ_FALSE, JQ_TRUE, JQ_NUM, JQ_STR, JQ_ARR, JQ_OBJ,
 JQ_MEMBER, JQ_INT) = range(9)


class Failure(AssertionError):
    pass


class SetupError(RuntimeError):
    pass


class JqFail(Exception):
    pass


class Result:
    def __init__(self, rc, out, err, cycles, syscalls, log):
        self.rc = rc
        self.out = out
        self.err = err
        self.cycles = cycles
        self.syscalls = syscalls
        self.log = log


def check(cond, msg):
    if not cond:
        raise Failure(msg)


def eq(what, got, want):
    if got != want:
        raise Failure("%s mismatch:\n  got  %r\n  want %r" %
                      (what, got, want))


# --------------------------------------------------------------- byte model

def maux_decode(data):
    """rw.c fd0 decode + jq read_all decode (both mask bit 7, CR -> LF)."""
    if isinstance(data, str):
        data = data.encode("latin1")
    return bytes((0x0A if (b & 0x7F) == 0x0D else (b & 0x7F)) for b in data)


def text_out(data):
    """rw.c text-mode write on fd 0-2: LF -> $8D, every byte OR $80."""
    if isinstance(data, str):
        data = data.encode("latin1")
    return bytes(((0x0D if b == 0x0A else b) | 0x80) & 0xFF for b in data)


def norm_name(name):
    """cmdsim mli_path: mask bit 7, final '/' segment, uppercase."""
    raw = name.encode("latin1") if isinstance(name, str) else bytes(name)
    out = bytearray()
    for b in raw:
        b &= 0x7F
        if b == 0x2F:
            out.clear()
        else:
            out.append(b)
    return bytes(out).upper().decode("latin1")


def crt0_argv(arg):
    """Stage an argv string like cmdsim + maux crt0.S.

    cmdsim writes each byte as b | 0x80.  crt0.S strips bit 7 with an
    8-bit Y loop per argument, so only bytes 0..255 are cleared; any
    trailing bytes of an argv string >= 256 bytes stay high-bit.
    """
    raw = arg.encode("latin1") if isinstance(arg, str) else bytes(arg)
    staged = bytes((b | 0x80) for b in raw)
    return bytes((staged[i] & 0x7F) if i < 256 else staged[i]
                 for i in range(len(staged)))


# ------------------------------------------------------------- jq core model

class JqNode:
    __slots__ = ("type", "val", "children", "members", "intval", "key",
                 "mval")

    def __init__(self, typ):
        self.type = typ
        self.val = b""
        self.children = []
        self.members = []
        self.intval = 0
        self.key = b""
        self.mval = -1


class JqCtx:
    def __init__(self):
        self.nodes = []
        self.err = ""

    def fail(self, msg):
        self.err = msg
        raise JqFail(msg)

    def new_node(self, typ):
        if len(self.nodes) >= JQ_MAX_NODES:
            return -1
        self.nodes.append(JqNode(typ))
        return len(self.nodes) - 1


def is_digit(b):
    return 0x30 <= b <= 0x39


def jq_parse(ctx, buf):
    """Mirror jq_core.h parser (p == index into immutable decoded bytes)."""
    n = len(buf)
    p = [0]
    depth = [0]

    def skip_ws():
        while p[0] < n and buf[p[0]] in (0x20, 0x09, 0x0A, 0x0D):
            p[0] += 1

    def hex4():
        v = 0
        for _ in range(4):
            if p[0] >= n:
                return -2
            ch = buf[p[0]]
            p[0] += 1
            v <<= 4
            if 0x30 <= ch <= 0x39:
                v |= ch - 0x30
            elif 0x61 <= ch <= 0x66:
                v |= ch - 0x61 + 10
            elif 0x41 <= ch <= 0x46:
                v |= ch - 0x41 + 10
            else:
                return -2
        return v

    def parse_string():
        p[0] += 1
        ni = ctx.new_node(JQ_STR)
        if ni < 0:
            ctx.fail("too many nodes")
        out = bytearray()
        while True:
            if p[0] >= n:
                ctx.fail("unterminated string")
            ch = buf[p[0]]
            p[0] += 1
            if ch == 0x22:
                break
            if ch == 0x5C:
                if p[0] >= n:
                    ctx.fail("unterminated escape")
                ch = buf[p[0]]
                p[0] += 1
                if ch == 0x6E:
                    ch = 0x0A
                elif ch == 0x74:
                    ch = 0x09
                elif ch == 0x72:
                    ch = 0x0D
                elif ch == 0x62:
                    ch = 0x08
                elif ch == 0x66:
                    ch = 0x0C
                elif ch not in (0x22, 0x5C, 0x2F, 0x75):
                    ctx.fail("bad escape")
                if ch == 0x75:
                    cp = hex4()
                    if cp < 0:
                        ctx.fail("bad \\u escape")
                    if (0xD800 <= cp <= 0xDBFF and p[0] + 5 < n and
                            buf[p[0]] == 0x5C and buf[p[0] + 1] == 0x75):
                        p[0] += 2
                        lo = hex4()
                        if 0xDC00 <= lo <= 0xDFFF:
                            cp = 0x10000 + ((cp - 0xD800) << 10) + \
                                (lo - 0xDC00)
                        else:
                            cp = ord("?")
                    ch = cp if 0 <= cp < 128 else ord("?")
                    out.append(ch)
                    continue
            elif ch < 0x20:
                ctx.fail("unescaped control character")
            out.append(ch)
        ctx.nodes[ni].val = bytes(out)
        return ni

    def parse_number():
        start = p[0]
        q = p[0]
        if q < n and buf[q] == 0x2D:
            q += 1
        intpart = q
        while q < n and is_digit(buf[q]):
            q += 1
        if q == intpart:
            ctx.fail("bad number")
        if q < n and buf[q] == 0x2E:
            q += 1
            frac = q
            while q < n and is_digit(buf[q]):
                q += 1
            if q == frac:
                ctx.fail("bad number")
        if q < n and buf[q] in (0x65, 0x45):
            r = q + 1
            if r < n and buf[r] in (0x2B, 0x2D):
                r += 1
            if r < n and is_digit(buf[r]):
                q = r
                while q < n and is_digit(buf[q]):
                    q += 1
        lex = buf[start:q]
        if not lex:
            ctx.fail("bad value")
        ni = ctx.new_node(JQ_NUM)
        if ni < 0:
            ctx.fail("too many nodes")
        ctx.nodes[ni].val = lex
        p[0] = q
        return ni

    def parse_array():
        depth[0] += 1
        if depth[0] > JQ_MAX_DEPTH:
            ctx.fail("too deep")
        p[0] += 1
        ni = ctx.new_node(JQ_ARR)
        if ni < 0:
            ctx.fail("too many nodes")
        kids = []
        skip_ws()
        if p[0] < n and buf[p[0]] == 0x5D:
            p[0] += 1
            depth[0] -= 1
            ctx.nodes[ni].children = kids
            return ni
        while True:
            skip_ws()
            kid = parse_value()
            if kid < 0:
                depth[0] -= 1
                return -1
            kids.append(kid)
            skip_ws()
            if p[0] >= n:
                ctx.fail("unterminated array")
            if buf[p[0]] == 0x2C:
                p[0] += 1
                continue
            if buf[p[0]] == 0x5D:
                p[0] += 1
                break
            ctx.fail("expected , or ]")
        ctx.nodes[ni].children = kids
        depth[0] -= 1
        return ni

    def parse_object():
        depth[0] += 1
        if depth[0] > JQ_MAX_DEPTH:
            ctx.fail("too deep")
        p[0] += 1
        ni = ctx.new_node(JQ_OBJ)
        if ni < 0:
            ctx.fail("too many nodes")
        members = []
        skip_ws()
        if p[0] < n and buf[p[0]] == 0x7D:
            p[0] += 1
            depth[0] -= 1
            ctx.nodes[ni].members = members
            return ni
        while True:
            skip_ws()
            if p[0] >= n or buf[p[0]] != 0x22:
                ctx.fail("expected string key")
            key = parse_string()
            if key < 0:
                depth[0] -= 1
                return -1
            skip_ws()
            if p[0] >= n or buf[p[0]] != 0x3A:
                ctx.fail("expected :")
            p[0] += 1
            skip_ws()
            val = parse_value()
            if val < 0:
                depth[0] -= 1
                return -1
            kn = ctx.nodes[key]
            kn.type = JQ_MEMBER
            kn.key = kn.val
            kn.val = b""
            kn.mval = val
            members.append(key)
            skip_ws()
            if p[0] >= n:
                ctx.fail("unterminated object")
            if buf[p[0]] == 0x2C:
                p[0] += 1
                continue
            if buf[p[0]] == 0x7D:
                p[0] += 1
                break
            ctx.fail("expected , or }")
        ctx.nodes[ni].members = members
        depth[0] -= 1
        return ni

    def parse_value():
        skip_ws()
        if p[0] >= n:
            ctx.fail("unexpected end")
        ch = buf[p[0]]
        if ch == 0x22:
            return parse_string()
        if ch == 0x5B:
            return parse_array()
        if ch == 0x7B:
            return parse_object()
        if ch == 0x2D or is_digit(ch):
            return parse_number()
        if ch == 0x74:
            if n - p[0] >= 4 and buf[p[0] + 1:p[0] + 4] == b"rue":
                ni = ctx.new_node(JQ_TRUE)
                if ni < 0:
                    ctx.fail("too many nodes")
                p[0] += 4
                return ni
        elif ch == 0x66:
            if n - p[0] >= 5 and buf[p[0] + 1:p[0] + 5] == b"alse":
                ni = ctx.new_node(JQ_FALSE)
                if ni < 0:
                    ctx.fail("too many nodes")
                p[0] += 5
                return ni
        elif ch == 0x6E:
            if n - p[0] >= 4 and buf[p[0] + 1:p[0] + 4] == b"ull":
                ni = ctx.new_node(JQ_NULL)
                if ni < 0:
                    ctx.fail("too many nodes")
                p[0] += 4
                return ni
        ctx.fail("bad value")

    root = parse_value()
    skip_ws()
    if p[0] != n:
        ctx.fail("trailing characters")
    return root


def jq_parse_filter(ctx, f):
    """Mirror jq_parse_filter/jq_parse_stage/jq_parse_bracket."""
    if isinstance(f, str):
        f = f.encode("latin1")
    stages = []  # (op, arg, len)
    names = bytearray()
    nexts = []

    def stage_new(op):
        if len(stages) >= JQ_MAX_STAGES:
            return -1
        stages.append([op, 0, 0])
        nexts.append(-1)
        return len(stages) - 1

    def parse_bracket(s, pos, flen):
        i = pos + 1
        if i < flen and s[i] == 0x5D:
            i += 1
            st = stage_new("EACH")
        else:
            val = 0
            digits = 0
            while i < flen and 0x30 <= s[i] <= 0x39:
                val = val * 10 + (s[i] - 0x30)
                i += 1
                digits += 1
            if not digits or val > 0xFFFF or i >= flen or s[i] != 0x5D:
                ctx.fail("bad index")
            i += 1
            st = stage_new("INDEX")
            if st >= 0:
                stages[st][1] = val
        if st < 0:
            ctx.fail("filter too long")
        return st, i

    def parse_field(s, pos, flen):
        start = pos
        i = start
        while i < flen and (
                (0x61 <= s[i] <= 0x7A) or (0x41 <= s[i] <= 0x5A) or
                (0x30 <= s[i] <= 0x39) or s[i] == 0x5F):
            i += 1
        if i == start:
            ctx.fail("bad field name")
        st = stage_new("KEY")
        if st < 0:
            ctx.fail("filter too long")
        length = i - start
        if len(names) + length > JQ_NAMEBUF:
            ctx.fail("filter too long")
        stages[st][1] = len(names)
        stages[st][2] = length
        names.extend(s[start:i])
        return st, i

    def parse_stage(s, start, end):
        plen = end - start
        if not plen:
            ctx.fail("empty filter")
        if s[start] != 0x2E:
            piece = s[start:end]
            if piece == b"keys":
                st = stage_new("KEYS")
            elif piece == b"length":
                st = stage_new("LENGTH")
            else:
                ctx.fail("bad filter (fields need a leading dot)")
            if st < 0:
                ctx.fail("filter too long")
            return st
        i = start
        first = -1
        prev = -1
        while i < end:
            if s[i] == 0x2E:
                i += 1
                if i < end and s[i] == 0x5B:
                    st, i = parse_bracket(s, i, end)
                elif i >= end:
                    st = stage_new("IDENT")
                    if st < 0:
                        # C trailing-dot branch omits jq_fail: ctx.err stays
                        # empty and run_one prints "jq: \n".
                        raise JqFail("")
                elif s[i] == 0x2E:
                    ctx.fail("bad filter (want .key, .[n], [n] or .[])")
                else:
                    st, i = parse_field(s, i, end)
            elif s[i] == 0x5B:
                st, i = parse_bracket(s, i, end)
            else:
                ctx.fail("bad filter (want .key, .[n], [n] or .[])")
            if st < 0:
                ctx.fail("filter too long")
            if prev >= 0:
                nexts[prev] = st
            else:
                first = st
            prev = st
        return first

    n = 0
    flen = len(f)
    first = -1
    prev = -1
    while True:
        start = n
        in_str = False
        while n < flen and (in_str or f[n] != 0x7C):
            if f[n] == 0x22:
                in_str = not in_str
            n += 1
        s = start
        while s < n and f[s] in (0x20, 0x09):
            s += 1
        e = n
        while e > s and f[e - 1] in (0x20, 0x09):
            e -= 1
        st = parse_stage(f, s, e)
        if prev >= 0:
            nexts[prev] = st
        else:
            first = st
        prev = len(stages) - 1
        if n >= flen:
            break
        n += 1
    return first, stages, bytes(names)


def jq_print_quoted(out, data):
    hx = b"0123456789abcdef"
    out.append(0x22)
    for ch in data:
        if ch == 0x22:
            out.extend(b'\\"')
        elif ch == 0x5C:
            out.extend(b"\\\\")
        elif ch == 0x0A:
            out.extend(b"\\n")
        elif ch == 0x09:
            out.extend(b"\\t")
        elif ch == 0x0D:
            out.extend(b"\\r")
        elif ch == 0x08:
            out.extend(b"\\b")
        elif ch == 0x0C:
            out.extend(b"\\f")
        elif ch < 0x20:
            out.extend(b"\\u00")
            out.append(hx[(ch >> 4) & 15])
            out.append(hx[ch & 15])
        else:
            out.append(ch)
    out.append(0x22)


def jq_indent(out, depth, pretty):
    if not pretty:
        return
    out.append(0x0A)
    out.extend(b"  " * depth)


def jq_print(ctx, idx, pretty, depth, out):
    node = ctx.nodes[idx]
    t = node.type
    if t == JQ_NULL:
        out.extend(b"null")
    elif t == JQ_TRUE:
        out.extend(b"true")
    elif t == JQ_FALSE:
        out.extend(b"false")
    elif t == JQ_INT:
        out.extend(str(node.intval).encode("ascii"))
    elif t == JQ_STR:
        jq_print_quoted(out, node.val)
    elif t == JQ_NUM:
        out.extend(node.val)
    elif t == JQ_ARR:
        out.append(0x5B)
        n = 0
        for kid in node.children:
            if n:
                out.append(0x2C)
            n += 1
            jq_indent(out, depth + 1, pretty)
            if depth + 1 < 32:
                jq_print(ctx, kid, pretty, depth + 1, out)
        if n:
            jq_indent(out, depth, pretty)
        out.append(0x5D)
    elif t == JQ_OBJ:
        out.append(0x7B)
        n = 0
        for m in node.members:
            if n:
                out.append(0x2C)
            n += 1
            jq_indent(out, depth + 1, pretty)
            mn = ctx.nodes[m]
            jq_print_quoted(out, mn.key)
            out.append(0x3A)
            if pretty:
                out.append(0x20)
            if depth + 1 < 32:
                jq_print(ctx, mn.mval, pretty, depth + 1, out)
        if n:
            jq_indent(out, depth, pretty)
        out.append(0x7D)
    else:
        out.extend(b"null")


def jq_query(ctx, root, filter_bytes):
    first, stages, names = jq_parse_filter(ctx, filter_bytes)
    cur = [root]
    for st, arg, slen in stages:
        op = st
        out = []
        if op == "IDENT":
            for idx in cur:
                if len(out) >= JQ_MAX_RESULTS:
                    ctx.fail("too many results")
                out.append(idx)
        elif op == "KEY":
            key = names[arg:arg + slen]
            for idx in cur:
                node = ctx.nodes[idx]
                if node.type != JQ_OBJ:
                    ctx.fail("cannot index non-object with a field")
                if len(out) >= JQ_MAX_RESULTS:
                    ctx.fail("too many results")
                found = -1
                for m in node.members:
                    if ctx.nodes[m].key == key:
                        found = ctx.nodes[m].mval
                        break
                if found < 0:
                    z = ctx.new_node(JQ_NULL)
                    if z < 0:
                        ctx.fail("too many nodes")
                    out.append(z)
                else:
                    out.append(found)
        elif op == "INDEX":
            for idx in cur:
                node = ctx.nodes[idx]
                if node.type != JQ_ARR:
                    ctx.fail("cannot index non-array with a number")
                if len(out) >= JQ_MAX_RESULTS:
                    ctx.fail("too many results")
                if arg < len(node.children):
                    out.append(node.children[arg])
                else:
                    z = ctx.new_node(JQ_NULL)
                    if z < 0:
                        ctx.fail("too many nodes")
                    out.append(z)
        elif op == "EACH":
            for idx in cur:
                node = ctx.nodes[idx]
                if node.type != JQ_ARR:
                    ctx.fail("cannot iterate a non-array")
                for kid in node.children:
                    if len(out) >= JQ_MAX_RESULTS:
                        ctx.fail("too many results")
                    out.append(kid)
        elif op == "KEYS":
            for idx in cur:
                node = ctx.nodes[idx]
                if node.type not in (JQ_OBJ, JQ_ARR):
                    ctx.fail("keys needs an object or array")
                arr = ctx.new_node(JQ_ARR)
                if arr < 0:
                    ctx.fail("too many nodes")
                kids = []
                if node.type == JQ_OBJ:
                    order = sorted(
                        node.members,
                        key=lambda m: ctx.nodes[m].key)
                    for m in order:
                        sn = ctx.new_node(JQ_STR)
                        if sn < 0:
                            ctx.fail("too many nodes")
                        ctx.nodes[sn].val = ctx.nodes[m].key
                        kids.append(sn)
                else:
                    for k in range(len(node.children)):
                        s = ctx.new_node(JQ_INT)
                        if s < 0:
                            ctx.fail("too many nodes")
                        ctx.nodes[s].intval = k
                        kids.append(s)
                ctx.nodes[arr].children = kids
                if len(out) >= JQ_MAX_RESULTS:
                    ctx.fail("too many results")
                out.append(arr)
        elif op == "LENGTH":
            for idx in cur:
                node = ctx.nodes[idx]
                if node.type == JQ_STR:
                    v = len(node.val)
                elif node.type in (JQ_ARR, JQ_OBJ):
                    v = len(node.children if node.type == JQ_ARR
                            else node.members)
                elif node.type == JQ_NULL:
                    v = 0
                else:
                    ctx.fail("length of a number or boolean")
                if v > 0xFFFF:
                    ctx.fail("length too long")
                s = ctx.new_node(JQ_INT)
                if s < 0:
                    ctx.fail("too many nodes")
                ctx.nodes[s].intval = v
                if len(out) >= JQ_MAX_RESULTS:
                    ctx.fail("too many results")
                out.append(s)
        else:
            ctx.fail("internal filter op")
        cur = out
    return cur


def jq_run_one(buf, filter_bytes, raw, pretty):
    """Return (rc, stdout_raw, stderr_raw)."""
    ctx = JqCtx()
    try:
        root = jq_parse(ctx, buf)
        results = jq_query(ctx, root, filter_bytes)
    except JqFail:
        return 1, b"", b"jq: " + ctx.err.encode("ascii", "replace") + b"\n"
    out = bytearray()
    for idx in results:
        node = ctx.nodes[idx]
        if raw and node.type == JQ_STR:
            out.extend(node.val)
        else:
            jq_print(ctx, idx, pretty, 0, out)
        out.append(0x0A)
    return 0, bytes(out), b""


def jq_read_input(data, read_error=False):
    """Return (rc_error, decoded) mirroring jq read_all/run_file checks."""
    if read_error:
        data = b""
    if len(data) > JQ_IN_MAX:
        return "too_large", b""
    decoded = maux_decode(data)
    if not decoded:
        return "empty", b""
    return "ok", decoded


def cli_help(args_b):
    for a in args_b:
        if not a.startswith(b"-"):
            break
        if a == b"--":
            break
        if a == b"--help":
            return True
        if a == b"-h":
            return True
    return False


def jq_model(args, stdin=b"", files=None, dirs=(), open_errors=None,
             read_errors=None, read_error_fd=None, write_error_fd=None):
    """Independent model: returns (rc, stdout_encoded, stderr_encoded)."""
    fm = {norm_name(k): bytes(v) for k, v in (files or {}).items()}
    ds = {norm_name(n) for n in (dirs or ())}
    oe = {norm_name(k) for k in (open_errors or {})}
    re_set = {norm_name(k) for k in (read_errors or ())}

    out_raw = bytearray()
    err_raw = bytearray()

    def err_msg(msg):
        err_raw.extend(b"jq: " + msg.encode("latin1") + b"\n")

    def run_stdin(filter_b, raw, pretty):
        if read_error_fd is not None and read_error_fd[0] == 0:
            status, decoded = jq_read_input(stdin, read_error=True)
        else:
            status, decoded = jq_read_input(stdin)
        if status == "too_large":
            err_msg("input too large (max 4096 bytes)")
            return 1, b"", b""
        if status == "empty":
            err_msg("empty input")
            return 1, b"", b""
        return jq_run_one(decoded, filter_b, raw, pretty)

    def run_file(path_b, filter_b, raw, pretty):
        canon = norm_name(path_b)
        if canon in oe or canon in ds or canon not in fm:
            err_raw.extend(b"jq: cannot open " + path_b + b"\n")
            return 1, b"", b""
        rerr = canon in re_set
        status, decoded = jq_read_input(fm[canon], read_error=rerr)
        if status == "too_large":
            err_msg("input too large (max 4096 bytes)")
            return 1, b"", b""
        if status == "empty":
            err_msg("empty input")
            return 1, b"", b""
        return jq_run_one(decoded, filter_b, raw, pretty)

    def finish(rc):
        out = b""
        err = b""
        if not (write_error_fd is not None and write_error_fd[0] == 1):
            out = text_out(bytes(out_raw))
        if not (write_error_fd is not None and write_error_fd[0] == 2):
            err = text_out(bytes(err_raw))
        return rc, out, err

    argv_b = [crt0_argv(a) for a in args]
    if cli_help(argv_b):
        err_raw.extend(JQ_USAGE)
        return finish(0)

    raw = 0
    pretty = 1
    rc = 0
    nfiles = 0
    dashdash = 0
    fset = 0
    filter_arg = None

    for ab in argv_b:
        # First branch catches EVERY exactly-two-character dash argument,
        # including "--" itself (which makes the dashdash branch dead).
        if (not dashdash) and len(ab) == 2 and ab[0] == 0x2D:
            c = ab[1]
            if c == ord("r"):
                raw = 1
            elif c == ord("c"):
                pretty = 0
            elif c == ord("h"):
                err_raw.extend(JQ_USAGE)
                return finish(0)
            else:
                err_raw.extend(b"jq: unknown flag " + ab + b"\n")
                return finish(2)
        elif (not dashdash) and ab == b"--":
            dashdash = 1
        elif (not fset) and (not dashdash):
            filter_arg = ab
            fset = 1
        else:
            rc |= 0  # placeholder, replaced below
            f = filter_arg if filter_arg is not None else b"."
            r1, o1, e1 = run_file(ab, f, raw, pretty)
            out_raw.extend(o1)
            err_raw.extend(e1)
            rc |= r1
            nfiles += 1
    if filter_arg is None:
        filter_arg = b"."
    if nfiles == 0:
        r1, o1, e1 = run_stdin(filter_arg, raw, pretty)
        out_raw.extend(o1)
        err_raw.extend(e1)
        rc |= r1
    return finish(1 if rc else 0)


# --------------------------------------------------------------- self-check

def self_check_models():
    eq("decode CR", maux_decode(b"a\rb"), b"a\nb")
    eq("decode high CR", maux_decode(b"a\x8db"), b"a\nb")
    eq("decode high LF", maux_decode(b"a\x8ab"), b"a\nb")
    eq("decode mask", maux_decode(b"\xc1\xff"), b"A\x7f")
    eq("text_out LF", text_out(b"A\n\t"), b"\xc1\x8d\x89")
    eq("text_out SFD", text_out(b"\r"), b"\x8d")

    USAGE = text_out(JQ_USAGE)
    eq("model identity pretty",
       jq_model(["."], stdin=b'{"a":1}'),
       (0, text_out(b'{\n  "a": 1\n}\n'), b""))
    eq("model compact",
       jq_model(["-c", "."], stdin=b'{"a":1}'),
       (0, text_out(b'{"a":1}\n'), b""))
    eq("model raw",
       jq_model(["-r", ".s"], stdin=b'{"s":"x\\ny"}'),
       (0, text_out(b"x\ny\n"), b""))
    eq("model help", jq_model(["-h"]), (0, b"", USAGE))
    eq("model --help", jq_model(["--help"]), (0, b"", USAGE))
    eq("model unknown flag", jq_model(["-x"]),
       (2, b"", text_out(b"jq: unknown flag -x\n")))
    eq("model -- unknown flag", jq_model(["--"]),
       (2, b"", text_out(b"jq: unknown flag --\n")))
    eq("model . --help open",
       jq_model([".", "--help"], stdin=b"{}"),
       (1, b"", text_out(b"jq: cannot open --help\n")))
    eq("model . -h help",
       jq_model([".", "-h"], stdin=b"{}"),
       (0, b"", USAGE))
    eq("model lone dash filter",
       jq_model(["-"], stdin=b"{}"),
       (1, b"", text_out(
           b"jq: bad filter (fields need a leading dot)\n")))
    eq("model CR input", jq_model(["."], stdin=b'{\r"a":1\r}'),
       jq_model(["."], stdin=b'{\n"a":1\n}'))
    eq("model high CR input", jq_model(["."], stdin=b'{\x8d"a":1\x8d}'),
       jq_model(["."], stdin=b'{\n"a":1\n}'))
    eq("model empty", jq_model(["."], stdin=b""),
       (1, b"", text_out(b"jq: empty input\n")))
    eq("model 4096 ok",
       jq_model(["-r", "."], stdin=b'"' + b"a" * 4094 + b'"')[0], 0)
    eq("model 4097 too large",
       jq_model(["."], stdin=b'"' + b"a" * 4095 + b'"'),
       (1, b"", text_out(b"jq: input too large (max 4096 bytes)\n")))
    eq("model trailing", jq_model(["."], stdin=b"1 2"),
       (1, b"", text_out(b"jq: trailing characters\n")))
    eq("model keys", jq_model(["keys"], stdin=b'{"b":1,"a":2}'),
       (0, text_out(b'[\n  "a",\n  "b"\n]\n'), b""))
    eq("model length", jq_model(["length"], stdin=b"[1,2,3]"),
       (0, text_out(b"3\n"), b""))
    eq("model missing key", jq_model([".x"], stdin=b"{}"),
       (0, text_out(b"null\n"), b""))
    eq("model bare bracket", jq_model(["[0]"], stdin=b"[1]"),
       (1, b"", text_out(
           b"jq: bad filter (fields need a leading dot)\n")))
    eq("model path echo", jq_model([".", "sub/NoFile"], stdin=b"{}"),
       (1, b"", text_out(b"jq: cannot open sub/NoFile\n")))
    eq("model node 255", jq_model(["."], stdin=(
        b"[" + b",".join([b"null"] * 255) + b"]"))[0], 0)
    eq("model node 256", jq_model(["."], stdin=(
        b"[" + b",".join([b"null"] * 256) + b"]")),
       (1, b"", text_out(b"jq: too many nodes\n")))
    eq("model depth 24", jq_model(["."], stdin=(
        b"[" * 24 + b"1" + b"]" * 24))[0], 0)
    eq("model depth 25", jq_model(["."], stdin=(
        b"[" * 25 + b"1" + b"]" * 25)),
       (1, b"", text_out(b"jq: too deep\n")))
    eq("model 33 stages trailing-dot empty diagnostic",
       jq_model(["|".join(["."] * 33)], stdin=b"1"),
       (1, b"", text_out(b"jq: \n")))
    eq("model 32 stages ok",
       jq_model(["|".join(["."] * 32)], stdin=b"1"),
       (0, text_out(b"1\n"), b""))
    eq("model field name 255 ok",
       jq_model(["." + "a" * 255], stdin=b"{}"),
       (0, text_out(b"null\n"), b""))
    eq("model field name 256 hits crt0 256-byte argv loop",
       jq_model(["." + "a" * 256], stdin=b"{}"),
       (1, b"", text_out(
           b"jq: bad filter (want .key, .[n], [n] or .[])\n")))
    eq("model write err fd1", jq_model(["."], stdin=b"1",
                                       write_error_fd=(1, 0x27)),
       (0, b"", b""))
    eq("model write err fd2", jq_model(["-h"], write_error_fd=(2, 0x27)),
       (0, b"", b""))
    eq("model read err fd0", jq_model(["."], stdin=b"1",
                                      read_error_fd=(0, 0x27)),
       (1, b"", text_out(b"jq: empty input\n")))
    eq("model file struct",
       jq_model([".", "f"], files={"F": b'{"a":1}'}),
       (0, text_out(b'{\n  "a": 1\n}\n'), b""))


# ------------------------------------------------------------------- guest

class Guest:
    def __init__(self, bin_path, harness, work):
        self.bin = bin_path
        self.harness = harness
        self.work = work
        self.runs = 0

    def run(self, args, stdin=b"", files=None, dirs=(), open_errors=None,
            read_errors=None, read_error_fd=None, write_error_fd=None,
            read_chunk=None, write_chunk=None, log_io=False,
            maxcycles=MAX_CYCLES):
        self.runs += 1
        d = self.work / ("run%04d" % self.runs)
        d.mkdir()
        (d / "stdin").write_bytes(stdin)
        cmd = [
            str(self.harness), str(self.bin), str(d / "stdin"),
            str(d / "stdout"), str(d / "stderr"), str(maxcycles),
            "--arg", TOOL,
        ]
        for a in args:
            cmd += ["--arg", a]
        for name, data in sorted((files or {}).items()):
            p = d / ("r_" + name)
            p.write_bytes(data)
            cmd += ["--rfile", "%s=%s" % (name, p)]
        for name in dirs:
            cmd += ["--dir", name]
        for name in open_errors or ():
            cmd += ["--open-error", "%s:0x27" % name]
        for name in read_errors or ():
            cmd += ["--read-error", "%s:0x27" % name]
        if read_error_fd is not None:
            cmd += ["--read-error-fd", "%d:0x%02X" % read_error_fd]
        if write_error_fd is not None:
            cmd += ["--write-error-fd", "%d:0x%02X" % write_error_fd]
        if read_chunk is not None:
            cmd += ["--read-chunk", "%d:%d" % read_chunk]
        if write_chunk is not None:
            cmd += ["--write-chunk", "%d:%d" % write_chunk]
        log_path = None
        if log_io:
            log_path = d / "log"
            cmd += ["--log-io", "--log", str(log_path)]
        env = dict(os.environ)
        env.pop("CMDSIM_TRACE", None)
        r = subprocess.run(cmd, capture_output=True, timeout=120, env=env)
        out = (d / "stdout").read_bytes() if (d / "stdout").exists() else b""
        err = (d / "stderr").read_bytes() if (d / "stderr").exists() else b""
        if r.returncode in (124, 125):
            raise Failure("jq %r: harness rc=%d stderr=%r" %
                          (list(args), r.returncode, r.stderr[:400]))
        hs = r.stderr
        if b"unimplemented syscall" in hs:
            raise Failure("jq %r: %r" % (list(args), hs[:400]))
        cleaned = re.sub(rb"^cmdsim: cycles=.*\n?", b"", hs, flags=re.M)
        if cleaned.strip():
            raise Failure("jq %r: harness diagnostic %r" %
                          (list(args), hs[:400]))
        m = re.search(rb"cmdsim: cycles=(\d+) syscalls=(\d+) "
                      rb"status=(-?\d+)", hs)
        cycles = int(m.group(1)) if m else -1
        syscalls = int(m.group(2)) if m else -1
        log = ""
        if log_path is not None and log_path.exists():
            log = log_path.read_text(encoding="latin1")
        return Result(r.returncode, out, err, cycles, syscalls, log)


def parse_io_log(text):
    reads = []
    writes = []
    rx = re.compile(r"^(read|write) fd=(\d+) req=(\d+) trans=(\d+)"
                    r"(?: err=0x([0-9A-Fa-f]+))?$")
    for line in text.splitlines():
        m = rx.match(line)
        if not m:
            continue
        kind, fd, req, trans, err = m.groups()
        rec = (int(fd), int(req), int(trans),
               int(err, 16) if err is not None else None)
        (reads if kind == "read" else writes).append(rec)
    return reads, writes


def run_checked(g, args, **kw):
    res = g.run(list(args), **kw)
    model_kw = {k: v for k, v in kw.items()
                if k in ("stdin", "files", "dirs", "open_errors",
                         "read_errors", "read_error_fd", "write_error_fd")}
    mrc, mout, merr = jq_model(list(args), **model_kw)
    eq("jq %r rc" % (list(args),), res.rc, mrc)
    eq("jq %r stdout" % (list(args),), res.out, mout)
    eq("jq %r stderr" % (list(args),), res.err, merr)
    return res


# ------------------------------------------------------------------- cases

CASES = []


def case(name):
    def deco(fn):
        CASES.append((name, fn))
        return fn
    return deco


T_DOC = b'{"a":{"b":1},"c":[1,2,3],"s":"x"}'
T_FILES = {
    "D": T_DOC,
    "ONE": b'{"one":1}',
    "TWO": b'[1,2]',
    "BAD": b"{",
    "EMPTY": b"",
    "BIG": b'"' + b"z" * 4094 + b'"',
    "HUGE": b'"' + b"z" * 4095 + b'"',
}


@case("provenance: shipped /bin/jq pin + smoke")
def _(g):
    raw = g.bin.read_bytes()
    sha = hashlib.sha256(raw).hexdigest()
    n, h = PINNED[TOOL]
    eq("/bin/jq size", len(raw), n)
    eq("/bin/jq sha256", sha, h)
    run_checked(g, ["-c", "."], stdin=T_DOC)


@case("CLI/help option parser, flags anywhere, unknown rc2, dead --")
def _(g):
    for label, args, stdin in (
        ("-h", ["-h"], b""),
        ("--help", ["--help"], b""),
        ("-r --help", ["-r", "--help"], b""),
        ("-x --help suppressed", ["-x", "--help"], b""),
        ("-c -r -h", ["-c", "-r", "-h"], b""),
        ("after filter . -h", [".", "-h"], b"{}"),
        ("after filter -r . -h", ["-r", ".", "-h"], b"{}"),
    ):
        run_checked(g, args, stdin=stdin)
    for label, args, stdin in (
        ("-x", ["-x"], b"{}"),
        ("-z", ["-z"], b"{}"),
        ("-- caught as flag", ["--"], b"{}"),
        ("-- then -h", ["--", "-h"], b"{}"),
        ("unknown after filter", [".", "-x"], b"{}"),
        ("unknown before help after operand", [".", "-x", "-h"], b"{}"),
    ):
        run_checked(g, args, stdin=stdin)
    run_checked(g, [".", "--help"], stdin=b"{}")
    run_checked(g, ["-"], stdin=b"{}")
    run_checked(g, ["-rc"], stdin=b"{}")
    run_checked(g, [".", "-rc"], stdin=b"{}")
    run_checked(g, [""], stdin=b"{}")
    run_checked(g, [".", ""], stdin=b"{}")
    run_checked(g, ["--help", "."], stdin=b"{}")
    # Repeated/after-operand flags still take effect.
    run_checked(g, ["-r", "-r", ".s"], stdin=T_DOC)
    run_checked(g, ["-c", "-c", "."], stdin=T_DOC)
    run_checked(g, [".", "-r"], stdin=b'"x"')
    run_checked(g, [".", "-c"], stdin=T_DOC)
    run_checked(g, ["-r", ".", "-c"], stdin=b'"x"')
    run_checked(g, [".", "-c", "-r"], stdin=b'"x"')
    # Unknown flag after a good file keeps its output and returns 2.
    run_checked(g, [".", "one", "-x"], files=T_FILES)
    run_checked(g, [".", "missing", "-x"], files=T_FILES)
    # -h after a failed file still returns 0 (jq_run early return).
    run_checked(g, [".", "missing", "-h"], files=T_FILES)


@case("JSON values, opaque numbers, whitespace, escapes and duplicate keys")
def _(g):
    for doc in (
        b'{"a":1,"b":[true,false,null],"c":"x"}',
        b"{}", b"[]", b"null", b"true", b"false", b"0", b"-0",
        b"1e3", b"1E+3", b"1.0", b"01", b"-01.50e-2",
        b'  { "a" : 1 }  ',
        b'{\n\t"a" : [ 1 , 2 ]\r\n}',
        b'{"a":1,"a":2}',
        b'{"a":{"b":{"c":7}}}',
        b'"hello"',
        b'[1,"x",null,true,false]',
    ):
        run_checked(g, ["."], stdin=doc)
        run_checked(g, ["-c", "."], stdin=doc)
    for doc in (
        b'{"a":"\\u0041\\n\\t\\"\\\\\\/"}',
        b'{"a":"\\b\\f\\r"}',
        b'{"a":"\\u0000\\u001f\\u007f"}',
        b'{"a":"\\u0080\\u00ff"}',
        b'{"a":"\\ud83d\\ude00"}',
        b'{"a":"\\ud83d"}',
        b'{"a":"\\ude00"}',
        b'{"a":"\\u0041\\u0042"}',
        b'{"a":"\\u123"}',
        b'{"a":"\\u12zz"}',
        b'{"a":"\\q"}',
        b'{"a":"unterminated',
        b'{"a":"\\',
        b'{"a":"raw\tcontrol"}',
        b'{"a":"raw\ncontrol"}',
        b'{"a":"\\ud83d\\u12zz"}',
        b'{"\\u0061":1}',
    ):
        run_checked(g, ["."], stdin=doc)
        run_checked(g, ["-c", "."], stdin=doc)
    run_checked(g, ["-r", ".a"], stdin=b'{"a":"x\\ny\\tz\\r"}')
    run_checked(g, ["-r", ".a"], stdin=b'{"a":"\\u0000\\u0001\\u001f"}')
    run_checked(g, [".a"], stdin=b'{"a":1,"a":2}')
    run_checked(g, ["-c", ".a"], stdin=b'{"a":1,"a":2}')
    run_checked(g, ["keys"], stdin=b'{"b":1,"a":2,"A":3,"_":4}')


@case("parser errors, precedence, trailing garbage, empty input")
def _(g):
    for label, doc in (
        ("empty", b""),
        ("whitespace only", b" \t\n\r"),
        ("open array", b"["),
        ("comma eof", b"[1,"),
        ("trailing comma array", b"[1,]"),
        ("unterminated array", b"[1"),
        ("open object", b"{"),
        ("object missing colon", b'{"a"}'),
        ("object missing value", b'{"a":}'),
        ("object trailing comma", b'{"a":1,}'),
        ("object unterminated", b'{"a":1'),
        ("object non-string key", b"{1:2}"),
        ("object bad sep", b'{"a":1 "b":2}'),
        ("array bad sep", b"[1 2]"),
        ("trailing garbage", b"1 2"),
        ("true false", b"truefalse"),
        ("bare word", b"nope"),
        ("plus number", b"+1"),
        ("dot number", b".5"),
        ("minus only", b"-"),
        ("bad frac", b"1."),
        ("bad exponent leaves trailing", b"1e"),
        ("bad exponent plus", b"1e+"),
        ("bad exponent dash", b"1e-"),
        ("truncated true", b"tru"),
        ("truncated false", b"fals"),
        ("truncated null", b"nul"),
        ("multi document", b'{"a":1}\n{"b":2}'),
        ("unescaped string control", b'"a\nb"'),
    ):
        run_checked(g, ["."], stdin=doc)


@case("filters: paths, pipes, keys, length, missing and type errors")
def _(g):
    for args, doc in (
        ([".a"], T_DOC),
        ([".a.b"], T_DOC),
        ([".c[1]"], T_DOC),
        ([".[0]"], b"[1,2,3]"),
        ([".[5]"], b"[1,2,3]"),
        ([".[65535]"], b"[1]"),
        ([".[]"], b"[1,2,3]"),
        ([".[]"], b"[]"),
        ([".c | .[]"], T_DOC),
        ([".a | .b"], T_DOC),
        (["keys"], b'{"b":1,"a":2}'),
        (["keys"], b"[]"),
        (["keys"], b"[10,20]"),
        (["length"], b'"abc"'),
        (["length"], b"[1,2,3]"),
        (["length"], b'{"a":1}'),
        (["length"], b"null"),
        (["length"], b"true"),
        (["length"], b"42"),
        (["length | length"], b"[1,2]"),
        (["keys | .[0]"], b'{"b":1,"a":2}'),
        (["keys | .[]"], b'{"b":1,"a":2}'),
        (["keys | length"], b'{"b":1,"a":2}'),
        ([".missing"], b"{}"),
        ([".missing.sub"], b"{}"),
        ([".a"], b"[]"),
        ([".[0]"], b'{"a":1}'),
        ([".[]"], b'{"a":1}'),
        (["keys"], b"null"),
        (["keys"], b"42"),
        ([".[]"], b'"x"'),
        ([".a."], b'{"a":1}'),
        ([".a | .b."], b'{"a":{"b":2}}'),
        ([" . a "], b'{"a":1}'),
        ([".a   |   .b"], b'{"a":{"b":2}}'),
        ([".keys"], b'{"keys":1}'),
        ([".keys"], b'{"keys":1,"a":2}'),
        (["keys"], b'{"keys":1}'),
        ([".[0].a"], b'[{"a":7}]'),
        ([".[0][1]"], b"[[11,12]]"),
        ([".[][]"], b"[[1,2],[3]]"),
    ):
        run_checked(g, list(args), stdin=doc)
    for args, doc in (
        (["[0]"], b"[1]"),
        (["."], b"1"),
        (["foo"], b"{}"),
        ([""], b"{}"),
        ([".a..b"], T_DOC),
        ([".a["], T_DOC),
        ([".a[1x]"], T_DOC),
        ([".a[-1]"], T_DOC),
        ([".a[65536]"], b"[1]"),
        ([".a b"], T_DOC),
        (["."], b"{}"),
        ([".|."], b"{}"),
        ([". |"], b"{}"),
        (["| ."], b"{}"),
        ([".a\t|\t.b"], b'{"a":{"b":1}}'),
    ):
        if args == ["."] and doc == b"{}":
            continue
        run_checked(g, list(args), stdin=doc)
    # Field-name length: 255-byte name (256-byte argv string) is accepted;
    # a 256-byte name (257-byte argv) hits the crt0 256-byte argv bit-7
    # strip limit, leaving the tail byte high-bit and failing as bad filter.
    name_ok = "." + "a" * 255
    name_255 = "." + "a" * 256
    run_checked(g, [name_ok], stdin=b"{}")
    run_checked(g, [name_255], stdin=b"{}")
    # Filter stage limit: exactly 32 stages accepted, 33 rejected.
    pipes_ok = "|".join(["."] * 32)
    pipes_bad = "|".join(["."] * 33)
    run_checked(g, [pipes_ok], stdin=b"1")
    run_checked(g, [pipes_bad], stdin=b"1")


@case("LF $0A vs CR $8D and high-bit decode on stdin and files")
def _(g):
    plain = b'{\n  "a": 1,\n  "s": "hi",\n  "arr": [1, 2]\n}\n'
    variants = {
        "LF": plain,
        "CR only": plain.replace(b"\n", b"\r"),
        "CRLF": plain.replace(b"\n", b"\r\n"),
        "high-bit LF": bytes(ch | 0x80 for ch in plain),
        "high-bit CR": plain.replace(b"\n", b"\x8d"),
        "high-bit mixed": bytes((ch | 0x80) for ch in
                                plain.replace(b"\n", b"\r")),
    }
    for label, data in variants.items():
        for args in (["."], ["-c", "."], [".a"], ["-r", ".s"],
                     ["keys"], ["length"]):
            res = run_checked(g, args, stdin=data)
            base = run_checked(g, args, stdin=plain)
            eq("%s %r same bytes" % (label, args), (res.rc, res.out, res.err),
               (base.rc, base.out, base.err))
        res = run_checked(g, [".", "f"], files={"F": data})
        base = run_checked(g, [".", "f"], files={"F": plain})
        eq("%s file same bytes" % label, (res.rc, res.out, res.err),
           (base.rc, base.out, base.err))
    # High-bit ASCII data decodes to 7-bit ASCII before parsing.
    run_checked(g, [".", "f"], files={"F": maux_decode(b'{"a":"\xff"}')})
    run_checked(g, ["-r", ".a"], stdin=b'{"a":"\xc1\xc2"}')
    # High-bit CR inside a string decodes to raw LF -> control char error.
    run_checked(g, [".a"], stdin=b'{"a":"x\x8dy"}')
    run_checked(g, [".a"], stdin=b'{"a":"x\x89y"}')
    # High-bit space/tab outside strings decodes to whitespace.
    run_checked(g, ["."], stdin=b'\xa0\xdb\xa0\xdd')
    # Raw string output text transform (newlines/tabs/CR/NUL high-bit).
    run_checked(g, ["-r", ".s"], stdin=b'{"s":"a\\nb\\tc\\rd"}')
    run_checked(g, ["-r", ".a"], stdin=b'{"a":"\\u0000\\u0001\\u007f"}')
    run_checked(g, ["-r", ".[]"], stdin=b'["a","b","c"]')
    run_checked(g, ["-r", "."], stdin=b'"line1\\nline2"')


@case("files, multiple operands, path echo, continuation, open/read errors")
def _(g):
    run_checked(g, [".", "f"], files={"F": T_DOC})
    run_checked(g, [".", "sub/f"], files={"F": T_DOC})
    run_checked(g, [".", "F"], files={"F": T_DOC})
    run_checked(g, [".", "f", "f"], files={"F": T_DOC})
    run_checked(g, [".", "one", "two"], files=T_FILES)
    run_checked(g, [".", "missing", "one", "missing2", "two"],
                files=T_FILES)
    run_checked(g, [".", "one", "missing", "two"], files=T_FILES)
    run_checked(g, ["-c", ".", "one", "two"], files=T_FILES)
    run_checked(g, ["-r", ".", "F"], stdin=b"ignored",
                files={"F": b'"raw"'})
    run_checked(g, [".", "one", "-"], files=T_FILES)
    run_checked(g, [".", "-"], files=T_FILES)
    run_checked(g, [".", "missing"], stdin=b'{"a":1}')
    run_checked(g, [".", "d"], dirs=("d",))
    run_checked(g, [".", "one"], files=T_FILES, open_errors=("ONE",))
    run_checked(g, [".", "one"], files=T_FILES, read_errors=("ONE",))
    run_checked(g, [".", "bad"], files={"BAD": b"{"})
    run_checked(g, [".", "empty"], files={"EMPTY": b""})
    run_checked(g, [".", "one", "bad", "missing", "two"],
                files=T_FILES, read_errors=("ONE",))
    run_checked(g, [".", "one", "two"], files=T_FILES,
                read_errors=("ONE",), open_errors=("TWO",))
    # "." and "--help" after filter are files, not special syntax.
    run_checked(g, [".", "one", "."], files=T_FILES)
    run_checked(g, [".", ".", "one"], files=T_FILES)
    run_checked(g, [".", "one", "two"], files=T_FILES)


@case("input size 4096/4097, node 255/256, depth 24/25, no truncation")
def _(g):
    # Exact input-size boundary for stdin and file operands, chunked too.
    run_checked(g, ["-r", "."], stdin=b'"' + b"a" * 4094 + b'"')
    run_checked(g, [".", "big"], files=T_FILES)
    run_checked(g, ["."], stdin=b'"' + b"a" * 4095 + b'"')
    run_checked(g, [".", "huge"], files=T_FILES)
    for label, data in (
        ("CR padded", b'"' + b"a" * 4094 + b'"'),
        ("high-bit padded", bytes(ch | 0x80 for ch in
                                  (b'"' + b"a" * 4094 + b'"'))),
    ):
        run_checked(g, ["-r", "."], stdin=data)
        run_checked(g, [".", "f"], files={"F": data})
    run_checked(g, ["-r", "."], stdin=b'"' + b"a" * 4094 + b'"',
                read_chunk=(0, 7))
    run_checked(g, ["-r", "."], stdin=b'"' + b"a" * 4095 + b'"',
                read_chunk=(0, 7))
    run_checked(g, [".", "big"], files=T_FILES, read_chunk=(3, 7))
    run_checked(g, [".", "big"], files=T_FILES, read_chunk=(3, 255))
    run_checked(g, [".", "huge"], files=T_FILES, read_chunk=(3, 7))
    # Nested depth 24 accepted, 25 rejected, with pretty/compact output.
    d24 = b"[" * 24 + b"1" + b"]" * 24
    d25 = b"[" * 25 + b"1" + b"]" * 25
    run_checked(g, ["."], stdin=d24)
    run_checked(g, ["-c", "."], stdin=d24)
    run_checked(g, ["."], stdin=d25)
    # Node count: 255 children accepted, 256 children rejected.
    a255 = b"[" + b",".join([b"null"] * 255) + b"]"
    a256 = b"[" + b",".join([b"null"] * 256) + b"]"
    run_checked(g, ["-c", "."], stdin=a255)
    run_checked(g, [".", "a255"], files={"A255": a255})
    run_checked(g, ["."], stdin=a256)
    run_checked(g, ["."], stdin=(
        b"{ " + b",".join([b'"k%03d":0' % i for i in range(127)]) + b" }"))
    run_checked(g, ["."], stdin=(
        b"{ " + b",".join([b'"k%03d":0' % i for i in range(128)]) + b" }"))
    # Output buffer flush boundaries (jbuf 512) in raw and quoted modes.
    for n in (0, 1, 254, 255, 256, 510, 511, 512, 513, 1023, 1024, 1025,
              2047, 2048, 2049):
        if n == 0:
            run_checked(g, ["-r", "."], stdin=b'""')
        else:
            run_checked(g, ["-r", "."], stdin=b'"' + b"x" * n + b'"')
        run_checked(g, [".", "f"], files={"F": b'"' + b"y" * n + b'"'})
    # Escape-heavy long output and multi-element pretty output.
    run_checked(g, ["."], stdin=b'"' + b"\\n" * 1000 + b'"')
    run_checked(g, ["-r", "."], stdin=b'"' + b"\\t" * 1000 + b'"')
    run_checked(g, ["."], stdin=(
        b"[" + b",".join([b'{"k%d":%d}' % (i, i) for i in range(40)]) + b"]"))
    run_checked(g, ["-c", "."], stdin=(
        b"[" + b",".join([b"[%d]" % i for i in range(120)]) + b"]"))


@case("write errors fd1/fd2, chunks and transfer accounting")
def _(g):
    run_checked(g, ["."], stdin=b'{"a":1}', write_error_fd=(1, 0x27))
    run_checked(g, ["-r", "."], stdin=b'"x"', write_error_fd=(1, 0x27))
    run_checked(g, ["."], stdin=b"{", write_error_fd=(1, 0x27))
    run_checked(g, ["."], stdin=b"{", write_error_fd=(2, 0x27))
    run_checked(g, ["-h"], write_error_fd=(2, 0x27))
    run_checked(g, ["-x"], write_error_fd=(2, 0x27))
    run_checked(g, ["-h"], write_error_fd=(1, 0x27))
    run_checked(g, ["."], stdin=b'{"a":1}', write_error_fd=(2, 0x27))
    # Chunked writes must not truncate; transfer total equals output bytes.
    doc = b"[" + b",".join([b'{"n":%d,"s":"abcdefghij"}' % i
                            for i in range(30)]) + b"]"
    expected = run_checked(g, ["."], stdin=doc)
    for cap in (1, 2, 7, 254, 255, 256, 1024):
        r = run_checked(g, ["."], stdin=doc, write_chunk=(1, cap),
                        log_io=True)
        eq("write-chunk %d output" % cap, r.out, expected.out)
        _reads, writes = parse_io_log(r.log)
        fw = [x for x in writes if x[0] == 1]
        check(len(fw) > 0, "write-chunk %d: fd1 writes present" % cap)
        check(all(x[1] <= 255 for x in fw),
              "write-chunk %d: text write request <= 255" % cap)
        check(all(x[2] <= cap for x in fw),
              "write-chunk %d: cap respected" % cap)
        eq("write-chunk %d transfer total" % cap,
           sum(x[2] for x in fw), len(r.out))
        eq("write-chunk %d errors" % cap,
           [x for x in fw if x[3] is not None], [])
    r = run_checked(g, ["-r", "."], stdin=b'"' + b"q" * 1200 + b'"',
                    log_io=True)
    reads, writes = parse_io_log(r.log)
    fw = [x for x in writes if x[0] == 1]
    eq("long text write total", sum(x[2] for x in fw), len(r.out))
    check(any(x[1] == 255 for x in fw),
          "text write requests reach 255 bytes")
    check(not any(x[1] == 1 for x in fw),
          "text write never falls back to 1-byte requests")
    # Chunked stdin/file reads still produce identical decoded documents.
    run_checked(g, ["."], stdin=doc, read_chunk=(0, 7))
    run_checked(g, [".", "f"], files={"F": doc}, read_chunk=(3, 7))
    run_checked(g, [".", "f"], files={"F": doc}, read_chunk=(3, 255))
    # Read error on fd0 over non-empty stdin becomes empty input.
    run_checked(g, ["."], stdin=b'{"a":1}', read_error_fd=(0, 0x27))


# --------------------------------------------------------------- cardless

def compile_harness(work):
    if not HARNESS.is_file():
        raise SetupError("missing harness %s" % HARNESS)
    vr = ROOT / "tools" / "vendor" / "vrEmu6502" / "src"
    exe = work / "cmdsim_3188"
    cmd = [
        "gcc", "-std=gnu99", "-O2", "-Wall", "-Wextra", "-Werror",
        "-Wno-error=maybe-uninitialized", "-DVR_EMU_6502_STATIC",
        "-I", str(vr), "-o", str(exe), str(HARNESS),
        str(vr / "vrEmu6502.c"),
    ]
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode != 0:
        raise SetupError("cmdsim_a2_3188 compile failed:\n%s" %
                         r.stderr[-1500:])
    return exe


def cardless_check():
    checks = []

    def ck(cond, name, detail=""):
        checks.append((name, bool(cond), detail))

    suite = Path(__file__).resolve()
    ck(suite.is_file(), "tracked suite present: %s" % suite.name)
    ck(suite.parent == ROOT / "scripts" / "host-tests.d",
       "suite lives in scripts/host-tests.d")
    src = suite.read_text(encoding="utf-8", errors="replace")
    body = "\n".join(src.splitlines()[1:])
    bad_patterns = [
        ("usr-bin-path", re.compile("/usr/" + "bin/")),
        ("which-lookup", re.compile("shutil" + r"\.which\b")),
        ("system-shell", re.compile("os" + r"\.system\(")),
        ("host-tool-subprocess", re.compile(
            "subprocess" + r"\.(?:run|call|check_output)\(\s*\[[^\]]*"
            r"['\"](?:jq)['\"]")),
    ]
    for label, rx in bad_patterns:
        ck(not rx.search(body), "no host-tool oracle marker: %s" % label)
    head10 = "\n".join(src.splitlines()[:10])
    ck(not re.search(r"^# a2-host-only:\s*yes", head10, re.M),
       "card-dependent suite does not opt into --host-only")
    ck("--cardless" in src and "A2_ALLOW_SKIP" in src,
       "cardless structural mode and explicit SKIP guard present")
    ck("def jq_model(" in src and "def jq_parse(" in src and
       "def jq_query(" in src and "def jq_parse_filter(" in src and
       "def jq_print(" in src and "def maux_decode(" in src and
       "def text_out(" in src and "def cli_help(" in src,
       "independent source-derived models present")
    ck('TOOL = "jq"' in src and PINNED[TOOL][0] == 28852 and
       PINNED[TOOL][1] ==
       "bf717b329c153515e793d4694319568e4dd0eaa5298608f30b607494d1a562cd",
       "shipped /bin/jq provenance pin present")
    ck(not re.search(r"shutil\.which|os\.system|subprocess\.getoutput",
                     body),
       "no host PATH/GNU shim markers")
    runner = ROOT / "scripts" / "run-host-dropins.sh"
    trunk = ROOT / "scripts" / "test-trunk-ci.sh"
    scope = ROOT / "scripts" / "check-pr-qualify-scope.py"
    ck(runner.is_file() and 'find "$DIR"' in runner.read_text() and
       "python3 -I -B" in runner.read_text(),
       "run-host-dropins discovers .py drop-ins")
    ck(trunk.is_file() and 'run-host-dropins.sh" "$ROOT/scripts/'
       'host-tests.d" host-only' in trunk.read_text(),
       "trunk-ci --host-only invokes drop-ins with the staged card")
    ck(scope.is_file() and "scripts/host-tests.d" in scope.read_text() and
       "cmd-opt-fast" in scope.read_text(),
       "PR scope classifier accepts host-tests.d drop-ins")
    markers = (
        "SYSCALL_PC 0xFF00", "SYS_OPEN", "SYS_READ", "SYS_WRITE",
        "case 0xC8:", "case 0xCA:", "case 0xCB:", "case 0xCC:",
        "--rfile", "--dir", "--open-error", "--read-error",
        "--read-error-fd", "--write-error-fd", "--read-chunk",
        "--write-chunk", "--log-io", "--log", "vrEmu6502",
    )
    ck(HARNESS.is_file(),
       "tracked cmdsim harness present: %s" % HARNESS.name)
    htext = HARNESS.read_text(encoding="utf-8", errors="replace") \
        if HARNESS.is_file() else ""
    for marker in markers:
        ck(marker in htext, "cmdsim_a2_3188 marker: %s" % marker)
    work_root = ROOT / "build" / "tmp"
    work_root.mkdir(parents=True, exist_ok=True)
    work = Path(tempfile.mkdtemp(prefix="a2-3728-cardless-",
                                 dir=str(work_root)))
    try:
        try:
            compile_harness(work)
            ck(True, "cmdsim_a2_3188 compiles (-Werror, vrEmu6502)")
        except SetupError as exc:
            ck(False, "cmdsim_a2_3188 compiles (-Werror, vrEmu6502)",
               str(exc))
    finally:
        shutil.rmtree(work, ignore_errors=True)
    model_err = ""
    try:
        self_check_models()
    except Exception as exc:
        model_err = "%s: %s" % (type(exc).__name__, exc)
    ck(not model_err, "independent source models self-check", model_err)
    failed = 0
    for name, ok, detail in checks:
        if ok:
            print("ok   structure %s" % name)
        else:
            failed += 1
            print("FAIL structure %s %s" % (name, detail))
    if failed:
        print("A2-3728: FAIL (%d cardless structural failures)" % failed)
        return 1
    print("SUMMARY: %d cardless structural checks passed; shipped-binary "
          "behavioral suite SKIPPED (no staged card; 0 guest runs, "
          "0 MAME boots)" % len(checks))
    print("A2-3728: SKIP (cardless structural stage passed; shipped-binary "
          "behavioral suite skipped without a staged card)")
    # A2_ALLOW_SKIP: explicit --cardless structural-stage contract; never PASS.
    return 0


# ------------------------------------------------------------- card stage

def find_card(path):
    if path:
        p = Path(path)
        return p if p.is_file() else None
    return CARD_DEFAULT if CARD_DEFAULT.is_file() else None


def extract_bin(card, work):
    a2minix = ROOT / "build" / "tools" / "a2minix"
    if not a2minix.is_file():
        raise SetupError("missing build/tools/a2minix; build the card "
                         "tools first")
    listing = subprocess.run([str(a2minix), "ls", str(card), "/bin"],
                             capture_output=True, text=True)
    if listing.returncode != 0:
        raise SetupError("a2minix ls failed: %s" %
                         listing.stderr.strip())
    names = set(listing.stdout.split())
    if TOOL not in names:
        raise SetupError("/bin/%s is not present on %s" % (TOOL, card))
    bindir = work / "bin"
    bindir.mkdir()
    dst = bindir / TOOL
    with open(dst, "wb") as fh:
        r = subprocess.run([str(a2minix), "cat", str(card),
                            "/bin/" + TOOL], stdout=fh,
                           stderr=subprocess.PIPE)
        if r.returncode != 0:
            raise SetupError("a2minix cat /bin/%s failed: %s" %
                             (TOOL, r.stderr.decode("latin1")[:200]))
    return dst


def verify_binary(bin_path, source):
    raw = bin_path.read_bytes()
    sha = hashlib.sha256(raw).hexdigest()
    n, h = PINNED[TOOL]
    check(len(raw) == n and sha == h,
          "%s /bin/%s provenance mismatch: size=%d sha256=%s" %
          (source, TOOL, len(raw), sha))


def main(argv=None):
    ap = argparse.ArgumentParser(
        description="A2-3728 shipped 65C02 jq option and edge suite")
    ap.add_argument("--card", help="workstation card HDV (default "
                    "build/disks/maux-direct-workstation.hdv)")
    ap.add_argument("--bin-dir", help="pre-extracted /bin dir")
    ap.add_argument("--cardless", action="store_true",
                    help="run tracked structural/model checks only")
    ap.add_argument("--keep", action="store_true",
                    help="keep temporary harness/fixture directory")
    args = ap.parse_args(argv)
    if args.cardless:
        return cardless_check()
    try:
        bin_path = None
        card = None
        card_sha = None
        if args.bin_dir:
            bd = Path(args.bin_dir)
            if not bd.is_dir():
                raise SetupError("--bin-dir is not a directory: %s" % bd)
            bin_path = bd / TOOL
            if not bin_path.is_file():
                raise SetupError("missing %s in --bin-dir" % bin_path)
            verify_binary(bin_path, "bin-dir %s" % bd)
        else:
            card = find_card(args.card)
            if card is None:
                if args.card:
                    raise SetupError("--card not found: %s" % args.card)
                raise SetupError(
                    "workstation card missing: %s (build it with "
                    "scripts/build-direct-workstation-image.sh or pass "
                    "--cardless for the structural stage)" % CARD_DEFAULT)
            card_sha = hashlib.sha256(card.read_bytes()).hexdigest()
            print("A2-3728 card: %s size=%d sha256=%s" %
                  (card, card.stat().st_size, card_sha))
        self_check_models()
        print("A2-3728 oracle: independent source-model self-check PASS")
        work_root = ROOT / "build" / "tmp"
        work_root.mkdir(parents=True, exist_ok=True)
        work = Path(tempfile.mkdtemp(prefix="a2-3728-",
                                     dir=str(work_root)))
        try:
            if bin_path is None:
                bin_path = extract_bin(card, work)
                verify_binary(bin_path, "card %s" % card)
            harness = compile_harness(work)
            g = Guest(bin_path, harness, work)
            failures = []
            for name, fn in CASES:
                before = g.runs
                try:
                    fn(g)
                    print("PASS %-66s %2d runs" %
                          (name, g.runs - before))
                except Exception as exc:
                    failures.append((name, str(exc)))
                    print("FAIL %-66s %2d runs" %
                          (name, g.runs - before))
                    print("     %s" % str(exc).replace("\n", "\n     "))
                if g.runs <= before:
                    failures.append((name, "case executed zero guest runs"))
            if card is not None and card_sha is not None:
                after = hashlib.sha256(card.read_bytes()).hexdigest()
                check(after == card_sha, "source card was modified")
            if failures:
                print("SUMMARY: %d cases, %d guest runs, %d failed, "
                      "0 MAME boots" % (len(CASES), g.runs, len(failures)))
                print("A2-3728: FAIL (%d failed cases)" % len(failures))
                return 1
            print("SUMMARY: %d cases, %d shipped-binary guest runs, "
                  "0 failed, 0 MAME boots" % (len(CASES), g.runs))
            print("A2-3728: PASS (%d cases, %d guest runs, 0 MAME boots; "
                  "shipped /bin/jq)" % (len(CASES), g.runs))
            return 0
        finally:
            if args.keep:
                print("work dir kept: %s" % work)
            else:
                shutil.rmtree(work, ignore_errors=True)
    except SetupError as exc:
        print("A2-3728: SETUP ERROR: %s" % exc, file=sys.stderr)
        return 2
    except Failure as exc:
        print("A2-3728: FAIL: %s" % exc, file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
