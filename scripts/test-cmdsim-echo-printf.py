#!/usr/bin/env python3
"""A2-3199: deterministic vrEmu6502 (cmdsim) suite for the SHIPPED 65C02
/bin/echo and /bin/printf binaries on maux-direct-workstation.hdv.

Audit outcome (see A2-3199 report): sbase echo/printf were built with
-Oz -ffunction-sections -fdata-sections and measured against the native
maux 1.0 assembly tools; both were rejected.  sbase echo is 12,703 B
(vs native 1,244 B) and 10-37x slower in cmdsim cycles; sbase printf
cannot link with maux's float-less libc (estrtod -> strtod) and even a
float-stripped build is 23,570 B (vs native 3,837 B), 6-31x slower,
and turns octal \\012 (LF) into $8D.  The native tools stay; A2-3199
patch 0044 fixes native printf's one-byte PF_WIDTH/PF_PREC/PF_SLEN
cells so >255-byte %s arguments and widths/precisions print in full
instead of wrapping mod 256 (previously a 256-byte %s printed empty,
600 bytes printed 88, %300s printed 44).

Encoding spec (explicit, separate LF vs Apple CR):
  * maux argv strings are staged high-bit by spawn (and by cmdsim):
    ASCII LF in an argument becomes $8A, ASCII CR becomes $8D.
  * echo/printf copy argument bytes through unchanged; these tests
    assert the EXACT raw high-bit output bytes (no decoding pass), so
    LF ($8A) and CR ($8D) can never be conflated.
  * printf format escapes: \\012 -> $8A (LF), \\015 -> $8D (CR);
    \\n and \\r both emit $8D (documented single line-end convention).
  * CRLF/mixed bytes in format/arguments stay as the two distinct
    bytes ($8D$8A), blank lines are preserved, and printf/echo only
    terminate output where their own contract says (echo adds $8D
    unless -n; printf adds exactly what its format emits), so a final
    unterminated line is pinned.
  * echo/printf read no files and no stdin; stdin fixtures are ignored
    (Bar 5 file/stdin/pipe: their only I/O is stdout, whose exact byte
    stream is what a pipe carries; tested with stdin + env hooks).

Bar 2/3/4 evidence pinned here on the actual shipped binaries:
  * Bar 2: no input stream (argument-only tools, ARG_MAX 1024); stress
    at 1000-byte max arguments and >=16 KiB output expansion (36 x
    512-byte lines = 18,432 B) completes exact under cycle ceiling.
  * Bar 3: deterministic cmdsim cycle ceilings on echo/printf fields;
    A2-3199 report compares the same workloads against old native and
    the rejected sbase candidates.
  * Bar 4: CMDSIM_WRITE_LOG asserts the 18,432 B stress writes in
    exactly 36 x 512 B SYS_WRITE requests (fd 1 line-buffered stdio
    batch >=256..512 B) and cycle scaling 300->600 is linear (no
    O(N^2) scan).
  * Bar 6: WOZIX_NO_OFFLOAD=1 / WOZIX_OFFLOAD_TRACE=1 have no effect
    (no offload path; only SYS_WRITE).

Usage: test-cmdsim-echo-printf.py [--card HDV] [--bin-dir DIR] [--keep] [--sanitize]
"""
import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent

CR = 0x8D
LF_HI = 0x8A

CASES = []
def case(name):
    def deco(fn):
        CASES.append((name, fn))
        return fn
    return deco

def hib(s: str) -> bytes:
    return bytes((ord(c) | 0x80) for c in s)

def hi(s: str) -> bytes:
    return hib(s) + b"\x8d"

class Guest:
    def __init__(self, harness, bindir, tmp):
        self.h, self.bindir, self.tmp = harness, Path(bindir), Path(tmp)
        self.n = 0

    def run(self, tool, args, stdin=b"", env=None, write_log=False,
            maxcyc=400_000_000):
        self.n += 1
        d = self.tmp / f"c{self.n}"
        d.mkdir()
        (d / "in").write_bytes(stdin)
        toolpath = self.bindir / tool
        if not toolpath.exists():
            toolpath = self.bindir / (tool + ".bin")
        cmd = [str(self.h), str(toolpath), str(d / "in"), str(d / "out"),
               str(d / "err"), str(maxcyc)]
        for a in [tool] + list(args):
            cmd += ["--arg", a]
        for e in (env or []):
            cmd += ["--env", e]
        penv = os.environ.copy()
        if write_log:
            penv["CMDSIM_WRITE_LOG"] = "1"
        else:
            penv.pop("CMDSIM_WRITE_LOG", None)
        r = subprocess.run(cmd, capture_output=True, timeout=300, env=penv)
        out = (d / "out").read_bytes() if (d / "out").exists() else b""
        err = (d / "err").read_bytes() if (d / "err").exists() else b""
        if r.returncode == 124:
            raise AssertionError(f"{tool} {args}: harness timeout (124); stderr={r.stderr[:300]}")
        if r.returncode == 125:
            raise AssertionError(f"{tool} {args}: harness internal failure; stderr={r.stderr[:300]}")
        if b"unimplemented syscall" in r.stderr:
            raise AssertionError(f"{tool} {args}: unimplemented syscall; stderr={r.stderr[:300]}")
        m = re.search(rb"cycles=(\d+)", r.stderr)
        cycles = int(m.group(1)) if m else -1
        writes = []
        for wm in re.finditer(rb"CMDSIM_WRITE fd=(\d+) req=(\d+)", r.stderr):
            writes.append((int(wm.group(1)), int(wm.group(2))))
        return r.returncode, out, err, cycles, writes

def eq(what, got, want):
    if got != want:
        raise AssertionError(f"{what} mismatch:\n got={got!r}\n want={want!r}")

# ---------------- independent models of the native assembly ----------------
def echo_model(args):
    nl = True
    a = list(args)
    if a and a[0] == "-n":
        nl = False
        a = a[1:]
    out = b"\xa0".join(hib(x) for x in a)
    if nl:
        out += b"\x8d"
    return out

def echo_check(g, args, stdin=b"", env=None):
    st, out, err, cy, _ = g.run("echo", args, stdin=stdin, env=env)
    eq(f"status {args}", st, 0)
    eq(f"stdout {args}", out, echo_model(args))
    eq(f"stderr {args}", err, b"")
    return cy

ESC_FMT = {"\\": 0xDC, "a": 0x87, "b": 0x88, "f": 0x8C,
           "n": 0x8D, "r": 0x8D, "t": 0x89, "v": 0x8B}
ESC_B = dict(ESC_FMT)

def pf_parse_num(text):
    if text == "":
        return None
    if text[0] in ("'", '"'):
        return (ord(text[1]) & 0x7F) if len(text) > 1 else 0
    s, neg = text, False
    if s[0] == "+":
        s = s[1:]
    elif s[0] == "-":
        neg, s = True, s[1:]
    if not s or not s.isdigit() or len(s) > 6:
        return None
    mag = int(s)
    if neg:
        return ((-mag) & 0xFFFF) if mag <= 32768 else None
    return mag if mag <= 65535 else None

def pf_field(conv, val16, flags, width, hasprec, prec):
    neg = False
    mag = val16
    if conv in "di":
        if val16 & 0x8000:
            neg, mag = True, (-(val16 - 0x10000))
        digits = str(mag)
        signok = True
    elif conv == "u":
        digits = str(val16); signok = False
    elif conv == "o":
        digits = format(val16, "o"); signok = False
    elif conv == "x":
        digits = format(val16, "x"); signok = False
    elif conv == "X":
        digits = format(val16, "X"); signok = False
    else:
        raise ValueError(conv)
    digzero = (mag if conv in "di" else val16) == 0
    if hasprec and prec == 0 and digzero:
        digits = ""
    zcount = max(0, prec - len(digits)) if hasprec else 0
    sign = ""
    if signok:
        if neg:
            sign = "-"
        elif "+" in flags:
            sign = "+"
        elif " " in flags:
            sign = " "
    pfx = ""
    if conv == "o" and "#" in flags and zcount == 0 and (digits == "" or digits[0] != "0"):
        zcount = 1
    if conv in "xX" and "#" in flags and val16 != 0:
        pfx = "0x" if conv == "x" else "0X"
    inner = sign + pfx + "0" * zcount + digits
    if len(inner) < width:
        pad = width - len(inner)
        if "-" in flags:
            inner = inner + " " * pad
        elif "0" in flags and not hasprec:
            inner = sign + pfx + "0" * pad + "0" * zcount + digits
        else:
            inner = " " * pad + inner
    return hib(inner)

def pf_str_field(text, flags, width, hasprec, prec):
    n = len(text)
    if hasprec:
        n = min(n, prec)
    s = text[:n]
    if len(s) < width:
        pad = " " * (width - len(s))
        s = s + pad if "-" in flags else pad + s
    return hib(s)

def pf_char_field(text, flags, width):
    s = text[:1]
    if len(s) < width:
        pad = " " * (width - len(s))
        s = s + pad if "-" in flags else pad + s
    return hib(s)

def pf_b(text):
    out = bytearray()
    i = 0
    while i < len(text):
        c = text[i]
        if c != "\\":
            out.append(ord(c) | 0x80)
            i += 1
            continue
        i += 1
        if i >= len(text):
            out.append(0xDC)
            break
        e = text[i]
        if e == "c":
            return bytes(out), True
        if e in ESC_B:
            out.append(ESC_B[e])
            i += 1
            continue
        if e == "0":
            i += 1
            v = 0
            nd = 0
            while i < len(text) and nd < 3 and text[i] in "01234567":
                v = v * 8 + int(text[i])
                i += 1
                nd += 1
            out.append(v | 0x80)
            continue
        out.append(0xDC)
    return bytes(out), False

def pf_model(fmt, args):
    out = bytearray()
    err = bytearray()
    bad = False
    argi = 0

    def consume():
        nonlocal argi
        if argi < len(args):
            a = args[argi]
            argi += 1
            return a, True
        argi += 1
        return "", False

    hasconv = False
    i = 0
    while i < len(fmt):
        if fmt[i] == "%":
            j = i + 1
            flags = ""
            while j < len(fmt) and fmt[j] in "-+ #0":
                flags += fmt[j]; j += 1
            width = 0
            while j < len(fmt) and fmt[j].isdigit():
                width = min(65535, width * 10 + int(fmt[j])); j += 1
            hasprec = False
            prec = 0
            if j < len(fmt) and fmt[j] == ".":
                hasprec = True; j += 1
                while j < len(fmt) and fmt[j].isdigit():
                    prec = min(65535, prec * 10 + int(fmt[j])); j += 1
            if j >= len(fmt):
                err += hi("printf: unknown format character"); bad = True
                i = j
                continue
            conv = fmt[j]; j += 1
            if conv == "%":
                out.append(0xA5); i = j; continue
            if conv not in "diouxXcsb":
                err += hi("printf: unknown format character"); bad = True
                i = j; continue
            hasconv = True
            if conv in "diouxX":
                a, had = consume()
                if not had:
                    v = 0
                else:
                    v = pf_parse_num(a)
                    if v is None:
                        err += hib("printf: ") + hib(a) + hi(": expected numeric value")
                        bad = True; v = 0
                out += pf_field(conv, v, flags, width, hasprec, prec)
            elif conv == "s":
                a, _ = consume(); out += pf_str_field(a, flags, width, hasprec, prec)
            elif conv == "c":
                a, _ = consume(); out += pf_char_field(a, flags, width)
            elif conv == "b":
                a, _ = consume()
                b, stopped = pf_b(a)
                out += b
                if stopped:
                    return bytes(out), bytes(err), (1 if bad else 0), True, hasconv, argi
            i = j
            continue
        if fmt[i] == "\\":
            if i + 1 >= len(fmt):
                i += 1
                continue
            e = fmt[i + 1]
            if e in ESC_FMT:
                out.append(ESC_FMT[e]); i += 2; continue
            if e in "01234567":
                v = 0; k = i + 1; n = 0
                while k < len(fmt) and n < 3 and fmt[k] in "01234567":
                    v = (v * 8 + int(fmt[k])) & 0xFF; k += 1; n += 1
                out.append(v | 0x80); i = k; continue
            # unknown escape: backslash eaten, char emitted literally next
            out.append(ord(e) | 0x80); i += 2; continue
        out.append(ord(fmt[i]) | 0x80); i += 1
    return bytes(out), bytes(err), (1 if bad else 0), False, hasconv, argi

def pf_run(fmt, args):
    full_out = bytearray()
    full_err = bytearray()
    status = 0
    argi = 0
    while True:
        # pf_model's arg counter starts locally; pass the slice of args from argi
        o, e, s, stopped, hasconv, consumed = pf_model(fmt, list(args[argi:]))
        full_out += o
        full_err += e
        status = s
        argi += consumed
        if stopped or not hasconv or argi >= len(args):
            break
    return bytes(full_out), bytes(full_err), status

def pf_check(g, fmt, args, stdin=b"", env=None):
    st, out, err, cy, _ = g.run("printf", [fmt] + list(args), stdin=stdin, env=env)
    wo, we, ws = pf_run(fmt, list(args))
    eq(f"status {fmt!r} {args}", st, ws)
    eq(f"stdout {fmt!r} {args}", out, wo)
    eq(f"stderr {fmt!r} {args}", err, we)
    return cy

# ---------------- Bar 5: echo contract / LF-vs-CR matrix ----------------
@case("echo no args prints bare CR")
def _(g):
    echo_check(g, [])

@case("echo joins args with one high-bit space and trailing CR; blank args kept")
def _(g):
    for args in (["hello"], ["a", "b", "c"], ["hello world"], ["a", "", "b"], [""]):
        echo_check(g, args)

@case("echo -n exact first-arg rule; -n elsewhere/-nx/-- are operands")
def _(g):
    for args in (["-n"], ["-n", "prompt? "], ["-n", "a", "b"],
                 ["a", "-n"], ["-nx", "y"], ["--", "x"], ["-e", r"a\tb\nc"],
                 ["-"], ["-nn"]):
        echo_check(g, args)

@case("echo LF/CR/CRLF/mixed argument bytes pass unchanged, $8A != $8D")
def _(g):
    args = ["a\nb", "c\rd", "e\r\nf", "\n", "\r", "g\nh\ri\r\nj"]
    echo_check(g, args)
    st, out, err, _, _ = g.run("echo", args)
    eq("status", st, 0); eq("stderr", err, b"")
    want = echo_model(args)
    eq("stdout", out, want)
    if not (b"\x8a" in out and b"\x8d" in out and b"\x8d\x8a" in out):
        raise AssertionError("expected distinct $8A, $8D and $8D$8A bytes in echo output")
    eq("low LF absent", b"\x0a" in out, False)
    eq("low CR absent", b"\x0d" in out, False)

@case("echo 255/256/300/512/600/1000-byte args complete; -n final unterminated")
def _(g):
    for n in (255, 256, 300, 512, 600, 1000):
        arg = "x" * n
        st, out, err, cy, _ = g.run("echo", [arg])
        eq(f"status n={n}", st, 0)
        eq(f"stdout n={n}", out, hib(arg) + b"\x8d")
        eq(f"stderr n={n}", err, b"")
    echo_check(g, ["y" * 300, "z" * 300])
    st, out, err, _, _ = g.run("echo", ["-n", "no terminator"])
    eq("status -n", st, 0); eq("stderr -n", err, b"")
    eq("unterminated stdout", out, hib("no terminator"))

@case("echo ignores stdin LF/CR/raw fixture (no file/stdin reader)")
def _(g):
    fixture = b"ignored\nlines\r\nwith\x8dbytes\x0a\x00"
    for args in (["hi"], ["-n", "hi"], ["a", "b"]):
        echo_check(g, args, stdin=fixture)

@case("echo WOZIX_NO_OFFLOAD/TRACE env has no effect (Bar 6)")
def _(g):
    env = ["WOZIX_NO_OFFLOAD=1", "WOZIX_OFFLOAD_TRACE=1"]
    echo_check(g, ["a", "b\nc", "-n"], env=env)
    echo_check(g, ["-n", "a", "b\rc"], env=env)

# ---------------- Bar 5: printf contract / LF-vs-CR matrix ----------------
@case("printf no format argument is usage rc 1 exact stderr")
def _(g):
    st, out, err, _, _ = g.run("printf", [])
    eq("status", st, 1); eq("stdout", out, b"")
    eq("stderr", err, hi("usage: printf format [arguments ...]"))

@case("printf literal text, escapes, blank lines, final unterminated line")
def _(g):
    pf_check(g, "hello", [])
    pf_check(g, r"a\nb\rc\t", [])
    pf_check(g, r"\a\b\f\v\\", [])
    pf_check(g, r"\n\n", [])
    pf_check(g, "trail-no-newline", [])
    pf_check(g, r"tail-after-cr\nlast-line", [])
    pf_check(g, "x" * 600, [])

@case("printf LF ($8A) vs CR ($8D) escapes are distinct; \\n \\r emit $8D")
def _(g):
    st, out, err, _, _ = g.run("printf", [r"\012|\015|\n|\r"])
    eq("status", st, 0); eq("stderr", err, b"")
    eq("stdout", out, bytes([0x8A, 0xFC, 0x8D, 0xFC, 0x8D, 0xFC, 0x8D]))
    eq("low LF absent", b"\x0a" in out, False)
    eq("low CR absent", b"\x0d" in out, False)
    pf_check(g, r"a\015\012b\nc\rd\015\012", [])
    st, out, err, _, _ = g.run("printf", [r"a\015\012b\nc\rd\015\012"])
    eq("CRLF/mixed expected",
       out, bytes([0xE1, 0x8D, 0x8A, 0xE2, 0x8D, 0xE3, 0x8D, 0xE4, 0x8D, 0x8A]))

@case("printf literal LF/CR/CRLF bytes in format arg pass unchanged")
def _(g):
    for fmt in ("a\nb", "a\rb", "a\r\nb", "one\ntwo\rthree\r\nfour\nfive\rsix"):
        pf_check(g, fmt, [])
        st, out, err, _, _ = g.run("printf", [fmt])
        eq(f"literal fmt {fmt!r}", out, hib(fmt))

@case("printf octal escapes, unknown escape, trailing backslash pinned")
def _(g):
    for fmt in (r"\101\102", r"\0", r"\777", r"\08", r"a\qb", "trail\\"):
        pf_check(g, fmt, [])

@case("printf %s operand LF/CR/CRLF/mixed bytes pass unchanged")
def _(g):
    for arg in ("a\nb", "c\rd", "e\r\nf", "mixed\nCR\rCRLF\r\nend"):
        pf_check(g, "[%s]", [arg])
        st, out, err, _, _ = g.run("printf", ["[%s]", arg])
        eq(f"%s raw {arg!r}", out, hib("[") + hib(arg) + hib("]"))

@case("printf %s %d %i %u %o %x %X %c %% %b basics")
def _(g):
    for fmt, args in (
        ("%s", ["world"]), ("%s=%d", ["n", "42"]), ("%i", ["-7"]),
        ("%u", ["40000"]), ("%u", ["-1"]), ("%d", ["40000"]),
        ("%d", ["-32768"]), ("%d", ["-0"]), ("%o", ["8"]),
        ("%x", ["255"]), ("%X", ["255"]), ("%x", ["0"]),
        ("%c", ["hello"]), ("100%%", []), ("%s%%", ["a"]),
        ("%b", [r"a\nb\t\\"])):
        pf_check(g, fmt, args)

@case("printf flags width precision composition")
def _(g):
    for fmt, args in (
        ("%5d|", ["42"]), ("%-5d|", ["42"]), ("%05d", ["42"]),
        ("%05d", ["-42"]), ("%+d", ["5"]), ("%+d", ["-5"]),
        ("% d", ["5"]), ("% d", ["-5"]), ("%.3d", ["5"]),
        ("%.0d", ["0"]), ("%.0d", ["5"]), ("%5.0d|", ["0"]),
        ("%5.3d", ["5"]), ("%08.3d", ["5"]), ("%-05d|", ["5"]),
        ("%#x", ["255"]), ("%#X", ["255"]), ("%#x", ["0"]),
        ("%#o", ["8"]), ("%#o", ["0"]), ("%#o", ["1"]),
        ("%5s|", ["ab"]), ("%-5s|", ["ab"]), ("%.2s", ["abcdef"]),
        ("%5.2s|", ["abcdef"]), ("%3c|", ["x"]), ("%-3c|", ["x"])):
        pf_check(g, fmt, args)

@case("printf missing arguments are silent empty/0 exit 0")
def _(g):
    for fmt, args in (("%d", []), ("%s|", []), ("%x", []),
                      ("%c|", []), ("%d %d", ["7"])):
        pf_check(g, fmt, args)

@case("printf format reuse; no-conversion format prints once; %% not a conversion")
def _(g):
    for fmt, args in (("%s\\n", ["a", "b", "c"]),
                      ("%d-%d;", ["1", "2", "3"]),
                      ("hi\\n", ["a", "b", "c"]),
                      ("%%", ["a", "b"]), ("%s%%", ["a", "b"])):
        pf_check(g, fmt, args)

@case("printf bad numeric diagnosed, value 0, continues, exit 1")
def _(g):
    for val in ("abc", "12a", "", "-", "65536", "1000000", "-32769",
                "+12", "'A", '"A', "'"):
        pf_check(g, "%d", [val])
    pf_check(g, "%d %s", ["abc", "tail"])
    pf_check(g, "%d %d", ["1", "2x"])

@case("printf unknown conversion and trailing % give ERRCONV rc 1")
def _(g):
    for fmt, args in (("%q", ["x"]), ("%q%s", ["hi"]), ("abc%", []), ("%", [])):
        pf_check(g, fmt, args)

@case("printf %b escapes, \\0ddd, unknown, and \\c full stop")
def _(g):
    for fmt, args in (
        ("%b", [r"a\nb\t\\"]), ("%b", [r"\0101"]), ("%b", [r"\0"]),
        ("%b", [r"a\qb"]), ("%bX%s", [r"ab\cdef", "tail"]),
        ("%b", [r"ab\c", "extra1", "extra2"]),
        ("%s", [r"a\nb"]), ("%b", ["trail\\"])) :
        pf_check(g, fmt, args)
    pf_check(g, "[%b]", [r"\0012|\0015|\015"])  # $8A | $8D | $8D

@case("printf %.0s empty, %b ignores width/precision, %300b pins bypass")
def _(g):
    pf_check(g, "%.0s", ["abcdef"])
    pf_check(g, "%.2s", ["abcdef"])
    pf_check(g, "%300b", [r"ab\ncd"])

@case("printf stdin ignored with LF/CR/raw fixture (no file/stdin reader)")
def _(g):
    fixture = b"ignored\nlines\r\nwith\x8dbytes\x0a\x00"
    for fmt, args in (("hello", []), ("%s\\n", ["world"]), ("%d", ["42"])):
        pf_check(g, fmt, args, stdin=fixture)

@case("printf WOZIX_NO_OFFLOAD/TRACE env has no effect (Bar 6)")
def _(g):
    env = ["WOZIX_NO_OFFLOAD=1", "WOZIX_OFFLOAD_TRACE=1"]
    pf_check(g, "%s\\n%d", ["world", "42"], env=env)
    pf_check(g, "%b", [r"a\nb\0ccc"], env=env)

# ---------------- Bar 5: 16-bit widths/precisions/%s (A2-3199 fix) ----------------
@case("printf long %s 255/256/300/512/600/1000 no silent truncation")
def _(g):
    for n in (255, 256, 300, 512, 600, 1000):
        arg = "y" * n
        st, out, err, cy, _ = g.run("printf", ["%s", arg])
        eq(f"status n={n}", st, 0)
        eq(f"stdout len n={n}", len(out), n)
        eq(f"stdout n={n}", out, hib(arg))
        eq(f"stderr n={n}", err, b"")
    pf_check(g, "%s", ["z" * 513])
    pf_check(g, "[%s]", ["w" * 300])

@case("printf width/precision >255 for %s/%c/%d/%x/%o exact and full")
def _(g):
    pf_check(g, "%300s", ["X"])
    pf_check(g, "%-300s", ["X"])
    pf_check(g, "%.300s", ["y" * 500])
    pf_check(g, "%5.300s", ["y" * 500])
    pf_check(g, "%512s", ["X"])
    pf_check(g, "%300c", ["x"])
    pf_check(g, "%-300c", ["x"])
    pf_check(g, "%300d", ["42"])
    pf_check(g, "%-300d", ["42"])
    pf_check(g, "%0300d", ["42"])
    pf_check(g, "%.300d", ["42"])
    pf_check(g, "%300.5d", ["42"])
    pf_check(g, "%#0300x", ["255"])
    pf_check(g, "%300o", ["8"])

@case("printf >255 width keeps right/zero/left composition exact")
def _(g):
    st, out, err, _, _ = g.run("printf", ["%0300d", ["-42"][0]])
    eq("status", st, 0); eq("stderr", err, b"")
    eq("len", len(out), 300)
    eq("sign first", out[0], ord("-") | 0x80)
    eq("zeros", out[1:], bytes([0xB0]) * 297 + hib("42"))
    st, out, err, _, _ = g.run("printf", ["%-300s|", "ab"])
    eq("status", st, 0); eq("stderr", err, b"")
    eq("left stdout", out, hib("ab") + b"\xa0" * 298 + hib("|"))

# ---------------- Bar 1/2/3/4 evidence on shipped binaries ----------------
@case("shipped echo/printf binaries are compact native images under 8 KiB")
def _(g):
    esz = (g.bindir / "echo").stat().st_size
    psz = (g.bindir / "printf").stat().st_size
    if not (0 < esz <= 2048):
        raise AssertionError(f"echo size {esz} not compact native (<=2048)")
    if not (0 < psz <= 6144):
        raise AssertionError(f"printf size {psz} not compact native (<=6144)")
    if not (esz < 0xBF00 and psz < 0xBF00):
        raise AssertionError("binary exceeds process image window")

@case("Bar 2 echo max ARG_MAX 1000-byte arg + 100 tokens exact + cycle ceiling")
def _(g):
    big = "Q" * 1000
    cy = echo_check(g, [big])
    if not (0 < cy < 50_000):
        raise AssertionError(f"echo 1000 B cycles {cy} outside ceiling 50k")
    args = ["t%03d" % i for i in range(100)]   # ~900 B total, ARG_MAX 1024
    cy2 = echo_check(g, args)
    if not (0 < cy2 < 150_000):
        raise AssertionError(f"echo 100 tokens cycles {cy2} outside ceiling 150k")

@case("Bar 2/4 printf 18,432 B output stress exact + 36 x 512 B writes")
def _(g):
    fmt = "%511s\\n" * 36       # 252 B format, missing args -> 511 spaces + CR x36
    st, out, err, cy, writes = g.run("printf", [fmt], write_log=True,
                                     maxcyc=20_000_000)
    eq("status", st, 0); eq("stderr", err, b"")
    want = (b"\xa0" * 511 + b"\x8d") * 36
    eq("stdout len", len(out), 18_432)
    eq("stdout exact", out, want)
    if not (0 < cy < 6_000_000):
        raise AssertionError(f"18 KiB stress cycles {cy} outside ceiling 6M")
    stdout_writes = [req for fd, req in writes if fd == 1]
    if len(stdout_writes) != 36 or any(r != 512 for r in stdout_writes):
        raise AssertionError(f"Bar 4 writes not 36 x 512 B: {stdout_writes[:10]}...")
    eq("syscall write total", sum(stdout_writes), 18_432)

@case("Bar 4 printf field cycles scale linearly 300 -> 600 (no O(N^2))")
def _(g):
    st, o300, e300, c300, _ = g.run("printf", ["%300s", "X"])
    st2, o600, e600, c600, _ = g.run("printf", ["%600s", "X"])
    eq("status 300", st, 0); eq("status 600", st2, 0)
    eq("stderr 300", e300, b""); eq("stderr 600", e600, b"")
    eq("len 300", len(o300), 300); eq("len 600", len(o600), 600)
    if not (0 < c300 < c600):
        raise AssertionError(f"cycle ordering bad: {c300}, {c600}")
    if c600 > c300 * 2.5:
        raise AssertionError(f"superlinear field cycles: 300={c300} 600={c600}")
    st, o300, _, s300, _ = g.run("printf", ["%s", "y" * 300])
    st2, o600, _, s600, _ = g.run("printf", ["%s", "y" * 600])
    eq("status %s 300", st, 0); eq("status %s 600", st2, 0)
    eq("len %s 300", len(o300), 300); eq("len %s 600", len(o600), 600)
    if not (0 < s300 < s600):
        raise AssertionError(f"%s cycle ordering bad: {s300}, {s600}")
    if s600 > s300 * 2.5:
        raise AssertionError(f"superlinear %s cycles: 300={s300} 600={s600}")

@case("Bar 3 deterministic cmdsim cycle ceilings on native echo")
def _(g):
    ceilings = [
        (["hello"], 3_000),
        (["a", "b", "c"], 5_000),
        (["-n", "hi"], 2_000),
        (["x" * 600], 15_000),
        (["x" * 1000], 22_000),
    ]
    for args, ceil in ceilings:
        st, out, err, cy, _ = g.run("echo", args)
        eq(f"status {args[:1]}", st, 0); eq(f"stderr {args[:1]}", err, b"")
        eq(f"stdout {args[:1]}", out, echo_model(args))
        if not (0 < cy < ceil):
            raise AssertionError(f"echo {args[:1]} cycles {cy} outside ceiling {ceil}")

@case("Bar 3 deterministic cmdsim cycle ceilings on native printf")
def _(g):
    cases = [
        ("hello", [], 3_500),
        ("%s\\n", ["world"], 4_000),
        ("%d", ["42"], 4_500),
        ("%5d|", ["42"], 6_500),
        ("%d-%04x-%o\\n", ["-5", "255", "8"], 12_000),
        ("%s", ["y" * 600], 180_000),
        ("%300s", ["X"], 80_000),
        ("%300d", ["42"], 85_000),
    ]
    for fmt, args, ceil in cases:
        st, out, err, cy, _ = g.run("printf", [fmt] + args)
        wo, we, ws = pf_run(fmt, args)
        eq(f"status {fmt}", st, ws)
        eq(f"stdout {fmt}", out, wo)
        eq(f"stderr {fmt}", err, we)
        if not (0 < cy < ceil):
            raise AssertionError(f"printf {fmt!r} cycles {cy} outside ceiling {ceil}")

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--card", default=str(ROOT / "build/disks/maux-direct-workstation.hdv"))
    ap.add_argument("--bin-dir", default=None, help="pre-extracted /bin dir (skip card extraction)")
    ap.add_argument("--keep", action="store_true")
    ap.add_argument("--sanitize", action="store_true",
                    help="compile cmdsim with -fsanitize=address,undefined")
    a = ap.parse_args()
    if a.sanitize:
        os.environ.setdefault("ASAN_OPTIONS", "detect_leaks=0")
    tmp = Path(tempfile.mkdtemp(prefix="cmdsim-echo-printf-"))
    try:
        harness_src = ROOT / "os/maux/direct/test/cmdsim_a2_3199.c"
        harness = tmp / "cmdsim"
        vr = ROOT / "tools/vendor/vrEmu6502/src"
        gcc_cmd = ["gcc", "-std=gnu99", "-O2", "-Wall", "-Wextra", "-Werror",
                   "-Wno-error=maybe-uninitialized", "-DVR_EMU_6502_STATIC",
                   "-I", str(vr), "-o", str(harness),
                   str(harness_src), str(vr / "vrEmu6502.c")]
        if a.sanitize:
            gcc_cmd[1:1] = ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"]
        subprocess.run(gcc_cmd, check=True)
        if a.bin_dir:
            bindir = Path(a.bin_dir)
        else:
            card = Path(a.card)
            if not card.exists():
                print(f"FAIL: card not found: {card} (build the workstation card first)", file=sys.stderr)
                return 2
            bindir = tmp / "bin"; bindir.mkdir()
            a2minix = ROOT / "build/tools/a2minix"
            for t in ("echo", "printf"):
                with open(bindir / t, "wb") as fh:
                    subprocess.run([str(a2minix), "cat", str(card), f"/bin/{t}"],
                                   stdout=fh, check=True, stderr=subprocess.PIPE)
        for t in ("echo", "printf"):
            if not (bindir / t).is_file():
                print(f"FAIL: missing shipped tool {bindir / t}", file=sys.stderr)
                return 2
        g = Guest(harness, bindir, tmp)
        fails = 0
        for name, fn in CASES:
            try:
                fn(g)
                print(f"PASS {name}")
            except Exception as e:
                fails += 1
                print(f"FAIL {name}: {e}")
        print(f"cmdsim echo/printf suite: {len(CASES) - fails}/{len(CASES)} passed")
        return 1 if fails else 0
    finally:
        if not a.keep:
            shutil.rmtree(tmp, ignore_errors=True)
        else:
            print(f"kept {tmp}")

if __name__ == "__main__":
    sys.exit(main())
