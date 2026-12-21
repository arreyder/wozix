#!/usr/bin/env python3
"""A2-3062: deterministic option & byte-contract suite for the SHIPPED 65C02
/bin/{echo,printf,true,false} binaries extracted from
build/disks/maux-direct-workstation.hdv.

No host-GNU mocks: the actual shipped 65C02 binaries run under
os/maux/direct/test/cmdsim_a2_3062.c (vrEmu6502 + $FF00 syscall shim, host
compiled) with the maux startup argv staging (high-bit bytes from $0300).
Every case compares exact stdout bytes, exact stderr bytes and the guest exit
status (0/1). The Python models mirror the shipped assembly
(src/bin/{echo,printf*}.s and true.s/false.s in the patched maux tree).

Coverage:
  * echo: no args, joining, exact first-arg `-n` only, `-e`/`--`/`-nx`
    operands (no escape processing), empty/long args, raw LF/CR/CRLF/mixed
    bytes, stdin ignored, exit 0.
  * printf: no-format usage (exit 1), escapes (\\ \\a \\b \\f \\n \\r \\t \\v
    and octal \\ddd), \\n/\\r both emit $8D never $0A, raw LF/CR/CRLF/mixed
    format bytes, option-like formats (`-n`, `-e`, `--`), %s/%d/%i/%o/%u/
    %x/%X/%c/%%/%b, flags -+ #0, width and .precision, format reuse, missing
    vs empty args, bad numeric/unknown conversion diagnostics (exit 1),
    16-bit signed/unsigned range, long format/args, trailing backslash and
    trailing `%` (unterminated), and the shipped 8-bit %s length / width
    wrap quirks pinned byte-exact.
  * true/false: no output, exact exit 0/1, all arguments/stdin ignored
    (option-like, empty, long, LF/CR/CRLF/mixed).
"""
import argparse
import hashlib
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
TOOLS = ("echo", "printf", "true", "false")
CARD_CANDIDATES = (
    ROOT / "build" / "disks" / "maux-direct-workstation.hdv",
)
EXPECTED = {
    "echo": (1244, "aef7ecea5e20e56a1a43f7d2d9e19ed1860d4b6bb363d5b06c4665cd226676dc"),
    "printf": (3837, "b333b480b94bdd331e48506e0c606f1fca9277f63b31329ffcf8f5ecdedc328e"),
    "true": (123, "def62da271b0edb48e6be75dd0ffb73c6e328866d9f1b9015b05ea69e6363f15"),
    "false": (123, "1583b5b4b948cd440495a7fab0c98872ea0ed3486e8adf607d1e14e88e7723de"),
}

CR = 0x8D
SP = 0xA0
BS = 0xDC
PCT = 0xA5
DOT = 0xAE
DIG0 = 0xB0
DIG7 = 0xB7
DIG9 = 0xB9


def hib(s: str) -> bytes:
    """ASCII -> maux high-bit text."""
    return bytes(ord(ch) | 0x80 for ch in s)


def hi(s: str) -> bytes:
    return hib(s) + bytes([CR])


def st(b) -> bytes:
    """Stage raw host argv bytes as maux startup passes them (bit 7 set)."""
    if isinstance(b, str):
        b = b.encode("ascii")
    return bytes(x | 0x80 for x in b)


# ---------------------------------------------------------------------------
# independent pure-Python oracles of the shipped assembly
# ---------------------------------------------------------------------------
def echo_model(args, tool="echo"):
    a = [st(x) for x in args]
    nl = True
    if a and a[0] == bytes([0xAD, 0xEE]):  # exactly "-n" in argv[1]
        nl = False
        a = a[1:]
    out = bytes([SP]).join(a)
    if nl:
        out += bytes([CR])
    return out


# printf format-string escapes: byte after backslash -> emitted byte
ESC_FMT = {
    0xDC: 0xDC,  # \\
    0xE1: 0x87,  # a
    0xE2: 0x88,  # b
    0xE6: 0x8C,  # f
    0xEE: 0x8D,  # n -> Apple CR
    0xF2: 0x8D,  # r -> Apple CR
    0xF4: 0x89,  # t
    0xF6: 0x8B,  # v
}
ESC_B = dict(ESC_FMT)
FLAGS = (0xAD, 0xAB, 0xA0, 0xA3, 0xB0)  # - + space # 0
NUM_CONV = (0xE4, 0xE9, 0xEF, 0xF5, 0xF8, 0xD8)  # d i o u x X
CONV_SET = NUM_CONV + (0xE3, 0xF3, 0xE2)  # c s b
ERRCONV = hi("printf: unknown format character")
USAGE = hi("usage: printf format [arguments ...]")


def pfnums(a: bytes):
    """PFNUM on staged argument bytes -> 16-bit value or None (bad)."""
    if len(a) == 0:
        return None
    if a[0] in (0xA7, 0xA2):  # 'c / "c
        if len(a) > 1:
            return a[1] & 0x7F
        return 0  # source reads the NUL terminator, & $7F
    i = 0
    neg = False
    if a[0] == 0xAB:  # +
        i = 1
    elif a[0] == 0xAD:  # -
        neg = True
        i = 1
    val = 0
    ndig = 0
    while i < len(a):
        b = a[i]
        if not (DIG0 <= b <= DIG9):
            return None
        if ndig >= 6:
            return None
        val = val * 10 + (b & 0x0F)
        ndig += 1
        i += 1
    if ndig == 0:
        return None
    if neg:
        if val > 0x8000:
            return None
        return (-val) & 0xFFFF
    if val > 0xFFFF:
        return None
    return val


def pf_num_field(conv, val, flneg, flplus, flspc, flhash, flzero,
                 width, hasprec, prec):
    """PF_EMITNUM plus the d/i/u/o/x/X handler facts for one value."""
    if conv in (0xE4, 0xE9):  # d / i
        neg = bool(val & 0x8000)
        mag = (-val) & 0xFFFF if neg else val
        digits = str(mag).encode("ascii")
        signok = True
    elif conv == 0xF5:  # u
        neg = False
        mag = val
        digits = str(mag).encode("ascii")
        signok = False
    elif conv == 0xEF:  # o
        neg = False
        mag = val
        digits = format(val, "o").encode("ascii")
        signok = False
    elif conv == 0xF8:  # x
        neg = False
        mag = val
        digits = format(val, "x").encode("ascii")
        signok = False
    elif conv == 0xD8:  # X
        neg = False
        mag = val
        digits = format(val, "X").encode("ascii")
        signok = False
    else:
        raise ValueError(conv)
    digits = bytes(c | 0x80 for c in digits)
    digzero = (mag == 0)
    if hasprec and prec == 0 and digzero:
        digits = b""
    zcount = max(0, prec - len(digits)) if hasprec else 0
    signch = 0
    if signok:
        if neg:
            signch = 0xAD
        elif flplus:
            signch = 0xAB
        elif flspc:
            signch = SP
    pfx = b""
    if conv == 0xEF:  # octal # forces leading 0
        if flhash and zcount == 0 and (len(digits) == 0 or digits[0] != DIG0):
            zcount = 1
    elif conv in (0xF8, 0xD8):  # hex # prefixes non-zero
        if flhash and not digzero:
            pfx = bytes([DIG0, 0xF8 if conv == 0xF8 else 0xD8])
    innerlen = (1 if signch else 0) + len(pfx) + zcount + len(digits)
    wpadz = 0
    wpads = 0
    if width > innerlen:
        pad = (width - innerlen) & 0xFF
        if flneg:
            wpads = pad
        elif flzero and not hasprec:
            wpadz = pad
        else:
            wpads = pad
    out = bytearray()
    if not flneg:
        out += bytes([SP]) * wpads
    if signch:
        out.append(signch)
    out += pfx
    out += bytes([DIG0]) * wpadz
    out += bytes([DIG0]) * zcount
    out += digits
    if flneg:
        out += bytes([SP]) * wpads
    return bytes(out)


def pf_str_field(arg, flneg, width, hasprec, prec):
    slen = len(arg) & 0xFF  # PF_SLEN is one byte: shipped length wrap
    if hasprec and prec < slen:
        slen = prec
    pad = width - slen if width > slen else 0
    chunk = arg[:slen]
    if flneg:
        return chunk + bytes([SP]) * pad
    return bytes([SP]) * pad + chunk


def pf_char_field(arg, flneg, width):
    clen = 1 if len(arg) else 0
    ch = arg[:1]
    pad = width - clen if width > clen else 0
    if flneg:
        return ch + bytes([SP]) * pad
    return bytes([SP]) * pad + ch


def pf_b_field(arg: bytes):
    """%b argument escapes -> (bytes, stopped_by_backslash_c)."""
    out = bytearray()
    i = 0
    while i < len(arg):
        b = arg[i]
        if b != BS:
            out.append(b)
            i += 1
            continue
        i += 1
        if i >= len(arg):
            out.append(BS)  # trailing backslash: emitted, then NUL ends
            break
        e = arg[i]
        if e in ESC_B:
            out.append(ESC_B[e])
            i += 1
        elif e == 0xE3:  # \c: full stop, no output for it
            return bytes(out), True
        elif e == 0xB0:  # \0ddd: literal 0 then up to 3 octal digits
            i += 1
            oval = 0
            cnt = 0
            while cnt < 3 and i < len(arg) and DIG0 <= arg[i] <= DIG7:
                oval = ((oval << 3) + (arg[i] & 7)) & 0xFF
                i += 1
                cnt += 1
            out.append(oval | 0x80)
        else:
            out.append(BS)  # unknown: emit backslash, do not consume e
    return bytes(out), False


def pf_prescan(fmt: bytes) -> bool:
    hasconv = False
    i = 0
    while i < len(fmt):
        b = fmt[i]
        if b != PCT:
            i += 1
            continue
        i += 1
        while i < len(fmt) and fmt[i] in FLAGS:
            i += 1
        while i < len(fmt) and DIG0 <= fmt[i] <= DIG9:
            i += 1
        if i < len(fmt) and fmt[i] == DOT:
            i += 1
            while i < len(fmt) and DIG0 <= fmt[i] <= DIG9:
                i += 1
        if i >= len(fmt):
            break
        c = fmt[i]
        i += 1
        if c in CONV_SET:
            hasconv = True
    return hasconv


def pf_pass(fmt: bytes, args, argidx):
    out = bytearray()
    err = bytearray()
    bad = False
    stop = False
    total = 2 + len(args)
    i = 0

    def consume():
        nonlocal argidx
        if argidx < total:
            v = args[argidx - 2]
            argidx += 1
            return v, True
        argidx += 1
        return b"", False

    while i < len(fmt):
        b = fmt[i]
        if b == BS:
            i += 1
            if i >= len(fmt):
                break  # trailing format backslash vanishes
            e = fmt[i]
            if e in ESC_FMT:
                out.append(ESC_FMT[e])
                i += 1
            elif DIG0 <= e <= DIG7:
                oval = 0
                cnt = 0
                while cnt < 3 and i < len(fmt) and DIG0 <= fmt[i] <= DIG7:
                    oval = ((oval << 3) + (fmt[i] & 7)) & 0xFF
                    i += 1
                    cnt += 1
                out.append(oval | 0x80)
            # unknown escape: backslash already eaten; let next byte be literal
            continue
        if b != PCT:
            out.append(b)
            i += 1
            continue
        i += 1
        flneg = flplus = flspc = flhash = flzero = False
        while i < len(fmt) and fmt[i] in FLAGS:
            c = fmt[i]
            if c == 0xAD:
                flneg = True
            elif c == 0xAB:
                flplus = True
            elif c == 0xA0:
                flspc = True
            elif c == 0xA3:
                flhash = True
            elif c == DIG0:
                flzero = True
            i += 1
        width = 0
        while i < len(fmt) and DIG0 <= fmt[i] <= DIG9:
            width = (width * 10 + (fmt[i] & 0x0F)) & 0xFF
            i += 1
        hasprec = False
        prec = 0
        if i < len(fmt) and fmt[i] == DOT:
            hasprec = True
            i += 1
            while i < len(fmt) and DIG0 <= fmt[i] <= DIG9:
                prec = (prec * 10 + (fmt[i] & 0x0F)) & 0xFF
                i += 1
        if i >= len(fmt):
            err += ERRCONV
            bad = True
            break
        conv = fmt[i]
        i += 1
        if conv == PCT:
            out.append(PCT)
            continue
        if conv in NUM_CONV:
            arg, had = consume()
            if not had:
                val = 0
            else:
                val = pfnums(arg)
                if val is None:
                    err += hib("printf: ") + arg + hi(": expected numeric value")
                    bad = True
                    val = 0
            out += pf_num_field(conv, val, flneg, flplus, flspc, flhash,
                                flzero, width, hasprec, prec)
        elif conv == 0xE3:  # c
            arg, _ = consume()
            out += pf_char_field(arg, flneg, width)
        elif conv == 0xF3:  # s
            arg, _ = consume()
            out += pf_str_field(arg, flneg, width, hasprec, prec)
        elif conv == 0xE2:  # b
            arg, _ = consume()
            data, stopped = pf_b_field(arg)
            out += data
            if stopped:
                stop = True
                return bytes(out), bytes(err), bad, argidx, True
        else:
            err += ERRCONV
            bad = True
            # no argument consumed
    return bytes(out), bytes(err), bad, argidx, stop


def pf_model(fmt, args):
    """Full printf: returns (stdout, stderr, exit_status)."""
    if fmt is None:
        # argv has only the program name -> ARGC == 1 -> usage, exit 1
        return b"", USAGE, 1
    if isinstance(fmt, str):
        fmt = fmt.encode("ascii")
    f = st(fmt)
    a = [st(x) for x in args]
    hasconv = pf_prescan(f)
    out = bytearray()
    err = bytearray()
    bad = False
    argidx = 2
    while True:
        po, pe, pb, argidx, stopped = pf_pass(f, a, argidx)
        out += po
        err += pe
        bad = bad or pb
        if stopped or not hasconv or argidx >= 2 + len(a):
            break
    return bytes(out), bytes(err), (1 if bad else 0)


# ---------------------------------------------------------------------------
# guest runner
# ---------------------------------------------------------------------------
class Guest:
    def __init__(self, harness, bindir, tmp):
        self.h = Path(harness)
        self.bindir = Path(bindir)
        self.tmp = Path(tmp)
        self.n = 0

    def run(self, tool, args, stdin=b""):
        self.n += 1
        d = self.tmp / ("c%d" % self.n)
        d.mkdir()
        inp = d / "in"
        out = d / "out"
        err = d / "err"
        if isinstance(stdin, str):
            stdin = stdin.encode("ascii")
        inp.write_bytes(stdin)
        cmd = [self.h, self.bindir / tool, inp, out, err, "20000000"]
        for a in [tool] + list(args):
            if isinstance(a, str):
                a = a.encode("ascii")
            cmd += [b"--arg", a]
        bcmd = [c if isinstance(c, bytes) else os.fsencode(str(c)) for c in cmd]
        r = subprocess.run(bcmd, capture_output=True, timeout=60)
        if r.returncode in (124, 125):
            raise AssertionError(
                "%s %r: harness failure rc=%d stderr=%r" % (
                    tool, args, r.returncode, r.stderr[:300]))
        if b"unimplemented syscall" in r.stderr:
            raise AssertionError(
                "%s %r: unimplemented syscall stderr=%r" % (
                    tool, args, r.stderr[:300]))
        return (r.returncode,
                out.read_bytes() if out.exists() else b"",
                err.read_bytes() if err.exists() else b"")


def eq(what, got, want):
    if got != want:
        raise AssertionError("%s mismatch:\n got=%r\n want=%r" % (
            what, got, want))


def check_run(g, tool, args, want_out, want_err=b"", want_rc=0, stdin=b""):
    rc, out, err = g.run(tool, args, stdin=stdin)
    eq("rc %s %r" % (tool, args), rc, want_rc)
    eq("stdout %s %r" % (tool, args), out, want_out)
    eq("stderr %s %r" % (tool, args), err, want_err)


def pf_check(g, fmt, args):
    wo, we, ws = pf_model(fmt, args)
    check_run(g, "printf", [fmt] + list(args), wo, we, ws)


# ---------------------------------------------------------------------------
# case registry
# ---------------------------------------------------------------------------
CASES = []


def case(name, tool):
    def deco(fn):
        CASES.append((name, tool, fn))
        return fn
    return deco


# ---- echo ----------------------------------------------------------------
@case("echo_no_args_bare_cr", "echo")
def _(g):
    check_run(g, "echo", [], bytes([CR]), b"", 0)
    eq("model", echo_model([]), bytes([CR]))


@case("echo_join_spaces_and_punctuation", "echo")
def _(g):
    for args in (["hello"], ["a", "b", "c"],
                 ["hello world", "!@#%^&*()_+-=[]{};:,.<>?/`~"],
                 ["-", "--", "-x", "-N"]):
        check_run(g, "echo", args, echo_model(args), b"", 0)


@case("echo_n_exact_first_arg_only", "echo")
def _(g):
    for args in (["-n"], ["-n", "prompt? "], ["-n", "a", "b"],
                 ["-n", "-n"], ["-n", ""], ["-n", "-e", r"a\tb"]):
        check_run(g, "echo", args, echo_model(args), b"", 0)
    # -n elsewhere or with extra bytes is an ordinary operand
    for args in (["a", "-n"], ["-nx", "y"], ["-nn"], ["-N", "x"],
                 ["-n x"], [""], ["", "x"]):
        check_run(g, "echo", args, echo_model(args), b"", 0)


@case("echo_no_e_processing_option_like_operands", "echo")
def _(g):
    cases = [
        (["-e"], hib("-e") + bytes([CR])),
        (["-e", "foo"], hib("-e foo") + bytes([CR])),
        (["-e", r"a\tb\nc"], st(b"-e a\\tb\\nc") + bytes([CR])),
        (["--", "x"], hib("-- x") + bytes([CR])),
        (["-E", "x"], hib("-E x") + bytes([CR])),
    ]
    for args, want in cases:
        check_run(g, "echo", args, want, b"", 0)
        eq("model", echo_model(args), want)


@case("echo_empty_and_blank_args", "echo")
def _(g):
    cases = [
        ([], bytes([CR])),
        ([""], bytes([CR])),
        (["", ""], bytes([SP, CR])),
        (["a", "", "b"], hib("a") + bytes([SP, SP]) + hib("b") + bytes([CR])),
        (["", "a", ""], bytes([SP]) + hib("a") + bytes([SP, CR])),
    ]
    for args, want in cases:
        check_run(g, "echo", args, want, b"", 0)
        eq("model", echo_model(args), want)


@case("echo_lf_cr_crlf_mixed_args_unchanged", "echo")
def _(g):
    args = [b"a\nb", b"c\rd", b"e\r\nf", b"g\n\rh", b"\n", b"\r", b"\r\n"]
    want = b"\xa0".join(st(a) for a in args) + bytes([CR])
    check_run(g, "echo", args, want, b"", 0)
    # explicitly: LF/CR are staged high-bit, never translated/merged
    eq("no raw LF", 0x0A in want, False)
    eq("staged LF present", 0x8A in want, True)
    eq("staged CR present", 0x8D in want, True)
    for a in (b"a\nb", b"a\rb", b"a\r\nb", b"a\n\rb"):
        check_run(g, "echo", [a], st(a) + bytes([CR]), b"", 0)


@case("echo_long_args_no_truncation", "echo")
def _(g):
    for n in (255, 256, 257, 300, 512, 600, 1000):
        a = b"x" * n
        check_run(g, "echo", [a], st(a) + bytes([CR]), b"", 0)
    pair = [b"y" * 300, b"z" * 300]
    check_run(g, "echo", pair, st(pair[0]) + bytes([SP]) + st(pair[1]) +
              bytes([CR]), b"", 0)
    triple = [b"a" * 200, b"b" * 200, b"c" * 200]
    check_run(g, "echo", triple,
              bytes([SP]).join(st(x) for x in triple) + bytes([CR]), b"", 0)


@case("echo_stdin_ignored_exit0", "echo")
def _(g):
    check_run(g, "echo", ["hi"], hib("hi") + bytes([CR]), b"", 0,
              stdin=b"ignored\r\ninput\n\x8d")
    check_run(g, "echo", ["-n", "x"], hib("x"), b"", 0,
              stdin=b"any bytes \x00\xff")


# ---- true / false --------------------------------------------------------
def check_noop(g, tool, rc, args, stdin=b""):
    check_run(g, tool, args, b"", b"", rc, stdin=stdin)


@case("true_no_args_exit0", "true")
def _(g):
    check_noop(g, "true", 0, [])


@case("true_args_ignored", "true")
def _(g):
    for args in (["-n"], ["-e"], ["--"], ["x"], ["a", "b", "c"],
                 ["", "x"], [b"a\nb", b"c\rd", b"e\r\nf"],
                 [b"x" * 600], [b"y" * 300, b"z" * 300]):
        check_noop(g, "true", 0, args)


@case("true_stdin_ignored_exit0", "true")
def _(g):
    check_noop(g, "true", 0, ["ignored"], stdin=b"stdin\r\n\x00data")


@case("false_no_args_exit1", "false")
def _(g):
    check_noop(g, "false", 1, [])


@case("false_args_ignored_exit1", "false")
def _(g):
    for args in (["-n"], ["-e"], ["--"], ["x"], ["a", "b", "c"],
                 ["", "x"], [b"a\nb", b"c\rd", b"e\r\nf"],
                 [b"x" * 600], [b"y" * 300, b"z" * 300]):
        check_noop(g, "false", 1, args)


@case("false_stdin_ignored_exit1", "false")
def _(g):
    check_noop(g, "false", 1, ["ignored"], stdin=b"stdin\r\n\x00data")


# ---- printf --------------------------------------------------------------
@case("printf_no_format_usage_exit1", "printf")
def _(g):
    check_run(g, "printf", [], b"", USAGE, 1)
    eq("model", pf_model(None, []), (b"", USAGE, 1))
    eq("usage bytes", USAGE, hib("usage: printf format [arguments ...]") + bytes([CR]))


@case("printf_empty_format_exit0", "printf")
def _(g):
    for args in ([], ["ignored"], ["a", "b"]):
        pf_check(g, b"", args)
        check_run(g, "printf", [b""] + list(args), b"", b"", 0)
    pf_check(g, b"   ", [])
    pf_check(g, b"literal only no newline", [])


@case("printf_literal_escapes_exact", "printf")
def _(g):
    # explicit expectations independent of the model
    check_run(g, "printf", [r"hello"], hib("hello"), b"", 0)
    check_run(g, "printf", [r"a\nb\rc"], hib("a") + bytes([CR]) + hib("b") +
              bytes([CR]) + hib("c"), b"", 0)
    check_run(g, "printf", [r"\a\b\f\t\v\\"], bytes([0x87, 0x88, 0x8C, 0x89, 0x8B, 0xDC]),
              b"", 0)
    check_run(g, "printf", [r"\101\102"], bytes([0xC1, 0xC2]), b"", 0)
    check_run(g, "printf", [r"\101\102"], st(b"AB"), b"", 0)
    # LF byte never emitted from \n/\r; both are $8D
    rc, out, err = g.run("printf", [r"a\nb\rc"])
    eq("rc", rc, 0)
    eq("stderr", err, b"")
    eq("CR not LF", out, hib("a") + bytes([CR]) + hib("b") + bytes([CR]) + hib("c"))
    eq("no 0x0a", 0x0A in out, False)
    for fmt in (r"\n", r"\r", r"\t", r"\v", r"\a", r"\b", r"\f", r"\\",
                r"\0", r"\7", r"\400", r"\777", r"\08", r"\1234",
                r"a\qb", r"\%", b"trail\\", r"\n\n"):
        pf_check(g, fmt, [])


@case("printf_raw_lf_cr_crlf_mixed_format", "printf")
def _(g):
    for fmt in (b"a\nb", b"a\rb", b"a\r\nb", b"a\n\rb",
                b"l1\nl2\rl3\r\nl4", b"\n", b"\r", b"\r\n"):
        want = st(fmt)
        check_run(g, "printf", [fmt], want, b"", 0)
        eq("model", pf_model(fmt, [])[0], want)
    # raw line endings mixed with backslash escapes: raw bytes staged as-is,
    # \\n and \\r decode to the single Apple CR $8D
    mixed = b"mixed\n\\n\r\\r\r\n"
    want = st(b"mixed") + bytes([0x8A, 0x8D, 0x8D, 0x8D, 0x8D, 0x8A])
    check_run(g, "printf", [mixed], want, b"", 0)
    eq("model", pf_model(mixed, [])[0], want)
    # trailing/unterminated format text gets no synthetic newline
    check_run(g, "printf", [b"abc"], hib("abc"), b"", 0)
    check_run(g, "printf", [b"abc\r"], hib("abc") + bytes([CR]), b"", 0)


@case("printf_option_like_formats_literal", "printf")
def _(g):
    for fmt, args, want in (
            (b"-n", [], hib("-n")),
            (b"-e", [], hib("-e")),
            (b"--", [], hib("--")),
            (b"-e", ["ignored"], hib("-e")),
            (b"--", ["%s", "x"], hib("--")),
            (b"-n%s", ["v"], hib("-n") + hib("v")),
            (b"-e\\n", [], hib("-e") + bytes([CR])),
            (b"-v %s", ["x"], hib("-v ") + hib("x")),
    ):
        check_run(g, "printf", [fmt] + args, want, b"", 0)
        eq("model", pf_model(fmt, args), (want, b"", 0))


@case("printf_percent_s_basics", "printf")
def _(g):
    for fmt, args in (
            ("%s", ["world"]),
            ("%s", [""]),
            ("%s=%s", ["a", "b"]),
            ("%s", ["hello world"]),
            ("%s", [r"a\nb"]),  # %s does not interpret escapes
            ("[%s]", ["x"]),
            ("%s", []),  # missing arg -> empty, silent exit 0
            ("%s|", [],),
            ("%s%s", ["one"]),
    ):
        pf_check(g, fmt, args)
    check_run(g, "printf", ["%s", b"a\nb\rc\r\nd"],
              st(b"a\nb\rc\r\nd"), b"", 0)
    check_run(g, "printf", ["%s", "world"], hib("world"), b"", 0)


@case("printf_percent_s_width_precision", "printf")
def _(g):
    for fmt, args in (
            ("%5s|", ["ab"]), ("%-5s|", ["ab"]), ("%.2s", ["abcdef"]),
            ("%5.2s|", ["abcdef"]), ("%.0s|", ["abc"]), ("%1s", [""]),
            ("%05s|", ["ab"]), ("%.255s", ["a" * 100]),
            ("%255s|", ["x"]),
    ):
        pf_check(g, fmt, args)


@case("printf_percent_s_long_arg_length_wrap_pinned", "printf")
def _(g):
    # shipped PF_SLEN is one byte: length wraps mod 256 (pinned exact)
    for n in (255, 256, 257, 300, 512, 600):
        a = b"y" * n
        wo, we, ws = pf_model(b"%s", [a])
        eq("model wrap %d" % n, len(wo), n & 0xFF)
        check_run(g, "printf", [b"%s", a], wo, we, ws)
        check_run(g, "printf", [b"[%s]", a], st(b"[") + wo + st(b"]"), b"", 0)
    # precision is capped after the 8-bit length wrap
    check_run(g, "printf", [b"%.200s", b"z" * 300], st(b"z" * 44), b"", 0)
    check_run(g, "printf", [b"%.10s", b"z" * 300], st(b"z" * 10), b"", 0)


@case("printf_percent_d_i_signed_basics", "printf")
def _(g):
    for fmt, arg, want in (
            ("%d", "0", hib("0")),
            ("%d", "1", hib("1")),
            ("%d", "-1", hib("-1")),
            ("%i", "42", hib("42")),
            ("%i", "-32768", hib("-32768")),
            ("%d", "32767", hib("32767")),
            ("%d", "32768", hib("-32768")),
            ("%d", "40000", hib("-25536")),
            ("%d", "65535", hib("-1")),
            ("%d", "+12", hib("12")),
            ("%d", "007", hib("7")),
            ("%d", "-0", hib("0")),
            ("%d", "000000", hib("0")),
            ("%d", "'A", hib("65")),
            ('%d', '"A', hib("65")),
            ("%d", "'", hib("0")),
    ):
        pf_check(g, fmt, [arg])
        check_run(g, "printf", [fmt, arg], want, b"", 0)


@case("printf_percent_u_o_x_X_basics", "printf")
def _(g):
    for fmt, arg, want in (
            ("%u", "0", hib("0")),
            ("%u", "40000", hib("40000")),
            ("%u", "-1", hib("65535")),
            ("%u", "65535", hib("65535")),
            ("%o", "0", hib("0")),
            ("%o", "8", hib("10")),
            ("%o", "65535", hib("177777")),
            ("%x", "0", hib("0")),
            ("%x", "255", hib("ff")),
            ("%x", "40000", hib("9c40")),
            ("%x", "65535", hib("ffff")),
            ("%X", "255", hib("FF")),
            ("%X", "40000", hib("9C40")),
    ):
        pf_check(g, fmt, [arg])
        check_run(g, "printf", [fmt, arg], want, b"", 0)


@case("printf_flags_width_precision_composition", "printf")
def _(g):
    for fmt, arg in (
            ("%5d|", "42"), ("%-5d|", "42"), ("%05d", "42"),
            ("%05d", "-42"), ("%+d", "5"), ("%+d", "-5"),
            ("% d", "5"), ("% d", "-5"), ("%-+5d|", "5"),
            ("%.3d", "5"), ("%.0d", "0"), ("%.0d", "5"),
            ("%5.0d|", "0"), ("%5.3d", "5"), ("%08.3d", "5"),
            ("%-05d|", "5"), ("%#x", "255"), ("%#X", "255"),
            ("%#x", "0"), ("%#X", "0"), ("%#o", "8"), ("%#o", "0"),
            ("%#o", "1"), ("%#5o", "8"), ("%#05x", "255"),
            ("%8.4x|", "255"), ("%8.4o|", "8"),
            ("%5s|", "ab"), ("%-5s|", "ab"),
            ("%5.2s|", "abcdef"), ("%3c|", "x"), ("%-3c|", "x"),
            ("%%", "ignored"), ("100%%", "ignored"), ("%s%%", "a"),
    ):
        if fmt in ("%%", "100%%"):
            pf_check(g, fmt, [])
        else:
            pf_check(g, fmt, [arg])


@case("printf_width_precision_8bit_wrap_pinned", "printf")
def _(g):
    # width/precision accumulate in one byte (mod 256) in the shipped asm
    check_run(g, "printf", [b"%256d", b"7"], st(b"7"), b"", 0)       # width 0
    check_run(g, "printf", [b"%300d", b"7"], st(b" " * 43 + b"7"), b"", 0)
    check_run(g, "printf", [b"%.256d", b"0"], b"", b"", 0)           # prec 0
    check_run(g, "printf", [b"%5.256d", b"0"], st(b"     "), b"", 0)
    for fmt in ("%255d", "%256d", "%300d", "%.256d", "%5.256d"):
        pf_check(g, fmt, ["7"])


@case("printf_percent_c_behavior", "printf")
def _(g):
    for fmt, arg in (
            ("%c", "hello"), ("%c", ""), ("%3c|", "x"),
            ("%-3c|", "x"), ("%c", "0"),
    ):
        pf_check(g, fmt, [arg])
    pf_check(g, "%c|", [])  # missing arg -> nothing
    check_run(g, "printf", ["%c", b"\nrest"], bytes([0x8A]), b"", 0)


@case("printf_format_reuse_rules", "printf")
def _(g):
    for fmt, args in (
            ("%s\\n", ["a", "b", "c"]),
            ("%d-%d;", ["1", "2", "3"]),
            ("%s", ["a", "b", "c", "d"]),
            ("hi\\n", ["a", "b", "c"]),  # no conversion -> once
            ("%%", ["a", "b"]),  # %% is not an argument conversion
            ("%s%%", ["a", "b"]),
            ("%s|%x;", ["a", "10", "b", "ff", "c"]),
            ("%d %d", ["7"]),  # missing second arg is silent 0
    ):
        pf_check(g, fmt, args)
    check_run(g, "printf", ["%s\\n", "a", "b"], hib("a") + bytes([CR]) +
              hib("b") + bytes([CR]), b"", 0)


@case("printf_bad_numeric_diagnosed_continues_exit1", "printf")
def _(g):
    for arg in ("abc", "12a", "", "-", "+", "65536", "1000000",
                "-32769", "0000000", " 5", "3.9"):
        pf_check(g, "%d", [arg])
    # explicit exact diagnostic bytes and continued processing
    check_run(g, "printf", ["%d", "abc"],
              hib("0"),
              hib("printf: abc: expected numeric value") + bytes([CR]), 1)
    check_run(g, "printf", ["%d %s|", "abc", "tail"],
              hib("0 ") + hib("tail|"),
              hib("printf: abc: expected numeric value") + bytes([CR]), 1)
    check_run(g, "printf", ["%d-%d", "abc", "5"],
              hib("0-5"),
              hib("printf: abc: expected numeric value") + bytes([CR]), 1)
    check_run(g, "printf", ["%d %d", "abc", "xyz"],
              hib("0 0"),
              hib("printf: abc: expected numeric value") + bytes([CR]) +
              hib("printf: xyz: expected numeric value") + bytes([CR]), 1)
    # missing argument is silent 0, exit 0 (not an error)
    check_run(g, "printf", ["%d"], hib("0"), b"", 0)


@case("printf_unknown_conversion_and_trailing_percent", "printf")
def _(g):
    for fmt, args in (
            ("%q", ["x"]), ("%q%s", ["hi"]), ("abc%", []), ("%", []),
            ("%q", []), ("%!", ["a"]), ("abc%q", []),
    ):
        pf_check(g, fmt, args)
    check_run(g, "printf", ["%q", "x"], b"", ERRCONV, 1)
    check_run(g, "printf", ["abc%"], hib("abc"), ERRCONV, 1)
    check_run(g, "printf", ["%q%s", "hi"], hib("hi"), ERRCONV, 1)
    check_run(g, "printf", ["%d%q", "5"], hib("5"), ERRCONV, 1)
    check_run(g, "printf", ["%q", "x"], b"", ERRCONV, 1)


@case("printf_percent_b_escapes_and_stop", "printf")
def _(g):
    for fmt, args in (
            ("%b", [r"a\nb\t\\"]),
            ("%b", [r"\a\b\f\n\r\t\v\\"]),
            ("%b", [r"\0101"]),
            ("%b", [r"\0"]),
            ("%b", [r"\012"]),
            ("%b", [r"\0777"]),
            ("%b", [r"\08"]),
            ("%b", [r"a\qb"]),
            ("%b", ["trail\\"]),
            ("%b", [b"a\nb\rc\r\nd"]),  # raw bytes pass through in %b
            ("%bX%s", [r"ab\cdef", "tail"]),
            ("%b", [r"ab\c", "extra1", "extra2"]),
            ("%b", []),
            ("%5b|", [r"a\nb"]),  # width/precision ignored by %b
            ("%.1b|", [r"a\nb"]),
    ):
        pf_check(g, fmt, args)
    check_run(g, "printf", [r"%b", r"a\nb"], hib("a") + bytes([CR]) + hib("b"),
              b"", 0)
    check_run(g, "printf", [r"%bX%s", r"ab\cdef", "tail"], hib("ab"), b"", 0)
    check_run(g, "printf", [r"%b", "trail\\"], st(b"trail") + bytes([BS]), b"", 0)
    check_run(g, "printf", [r"%b", r"\0"], bytes([0x80]), b"", 0)


@case("printf_percent_b_long_argument_no_wrap", "printf")
def _(g):
    # PF_BLOOP scans to NUL rather than using the 8-bit %s length cell
    a = b"q" * 300
    check_run(g, "printf", [b"%b", a], st(a), b"", 0)
    a2 = b"r" * 600
    check_run(g, "printf", [b"%b", a2], st(a2), b"", 0)


@case("printf_long_literal_format_no_truncation", "printf")
def _(g):
    for n in (255, 256, 300, 512, 600, 1000):
        fmt = b"f" * n
        check_run(g, "printf", [fmt], st(fmt), b"", 0)
    fmt = b"L" * 600 + b"|%s|"
    check_run(g, "printf", [fmt, "ok"], st(b"L" * 600 + b"|ok|"), b"", 0)


@case("printf_unterminated_and_trailing_forms", "printf")
def _(g):
    # format ending in backslash vanishes; format ending in % is ERRCONV
    check_run(g, "printf", [b"abc\\"], hib("abc"), b"", 0)
    check_run(g, "printf", [b"abc\\\\"], hib("abc") + bytes([BS]), b"", 0)
    check_run(g, "printf", [b"abc%"], hib("abc"), ERRCONV, 1)
    check_run(g, "printf", [b"%d", b"12"], hib("12"), b"", 0)
    for fmt, args in (
            (b"abc\\", []), (b"abc\\\\", []), (b"abc%", []),
            (b"%b", [b"x\\"]), (b"%s", [b"x"]),
            (b"%d %s", [b"5"]),
    ):
        pf_check(g, fmt, args)


@case("printf_mixed_errors_and_reuse", "printf")
def _(g):
    # bad numeric continues, format reuse continues, error status sticks
    pf_check(g, "%d %s\n", ["bad", "ok", "7", "next"])
    pf_check(g, "%q %d %s", ["bad", "ok"])
    # \c full stop still exits 1 if an earlier directive set BADNUM
    pf_check(g, "%d %b %s", ["bad", r"ab\cdef", "tail"])


# ---------------------------------------------------------------------------
# setup / main
# ---------------------------------------------------------------------------
def run_cmd(cmd, cwd=None, env=None, timeout=300):
    try:
        return subprocess.run([str(c) for c in cmd], cwd=None if cwd is None
                              else str(cwd), env=env, capture_output=True,
                              timeout=timeout)
    except subprocess.TimeoutExpired:
        raise RuntimeError("command timed out: %s" % " ".join(map(str, cmd)))


def find_card(arg):
    if arg:
        p = Path(arg)
        if not p.is_file() or p.stat().st_size == 0:
            raise RuntimeError("--card is not a non-empty file: %s" % p)
        return p.resolve()
    envval = os.environ.get("A2_3062_HDV")
    if envval:
        p = Path(envval)
        if not p.is_file() or p.stat().st_size == 0:
            raise RuntimeError("A2_3062_HDV is not a non-empty file: %s" % p)
        return p.resolve()
    for p in CARD_CANDIDATES:
        if p.is_file() and p.stat().st_size > 0:
            return p.resolve()
    return None


def ensure_a2minix():
    exe = ROOT / "build" / "tools" / "a2minix"
    if os.access(str(exe), os.X_OK):
        return exe
    go = shutil.which("go") or "~/.local/bin/go"
    if not os.path.exists(go):
        raise RuntimeError("go toolchain not found; cannot build a2minix")
    env = os.environ.copy()
    env.setdefault("PYTHONDONTWRITEBYTECODE", "1")
    env.setdefault("GOFLAGS", "-buildvcs=false")
    env.setdefault("GOCACHE", str(ROOT / "build" / "gocache"))
    env.setdefault("GOPATH", str(ROOT / "build" / "gopath"))
    env.setdefault("GOTMPDIR", str(ROOT / "build" / "gotmp"))
    for key in ("GOCACHE", "GOPATH", "GOTMPDIR"):
        Path(env[key]).mkdir(parents=True, exist_ok=True)
    (ROOT / "build" / "tools").mkdir(parents=True, exist_ok=True)
    r = run_cmd([go, "build", "-o", str(exe), "./cmd/a2minix"], cwd=ROOT,
                env=env, timeout=600)
    if r.returncode != 0 or not os.access(str(exe), os.X_OK):
        raise RuntimeError("build a2minix failed: %s" % (
            (r.stderr + r.stdout)[-1000:].decode("utf-8", "replace")))
    return exe


def compile_harness(work):
    src = ROOT / "os" / "maux" / "direct" / "test" / "cmdsim_a2_3062.c"
    vr = ROOT / "tools" / "vendor" / "vrEmu6502" / "src"
    for p in (src, vr / "vrEmu6502.c", vr / "vrEmu6502.h"):
        if not p.is_file():
            raise RuntimeError("missing harness source: %s" % p)
    gcc = shutil.which("gcc")
    if not gcc:
        raise RuntimeError("gcc is required to build the cmdsim harness")
    out = work / "cmdsim_a2_3062"
    r = run_cmd([gcc, "-std=gnu99", "-O2", "-Wall", "-Wextra",
                 "-DVR_EMU_6502_STATIC", "-I", str(vr), "-o", str(out),
                 str(src), str(vr / "vrEmu6502.c")], timeout=180)
    if r.returncode != 0:
        raise RuntimeError("harness compile failed:\n%s" % (
            (r.stderr + r.stdout)[-3000:].decode("utf-8", "replace")))
    return out


def extract_binaries(card, bindir, work):
    a2m = ensure_a2minix()
    raw = card.read_bytes()
    print("binaries: HDV %s (staged workstation card)" % card)
    print("ok   card     %s %d B sha256 %s" % (
        card, len(raw), hashlib.sha256(raw).hexdigest()))
    bindir.mkdir(parents=True, exist_ok=True)
    for tool in TOOLS:
        r = run_cmd([a2m, "cat", card, "/bin/" + tool], timeout=60)
        if r.returncode != 0 or not r.stdout:
            raise RuntimeError("cannot extract non-empty /bin/%s from %s" %
                               (tool, card))
        st_r = run_cmd([a2m, "stat", card, "/bin/" + tool], timeout=30)
        if st_r.returncode != 0 or "aux: $0800" not in st_r.stdout.decode(
                "utf-8", "replace"):
            raise RuntimeError("unexpected card stat for /bin/%s" % tool)
        (bindir / tool).write_bytes(r.stdout)
    return bindir


def verify_binaries(bindir, card_note=""):
    print("binaries: %s" % (card_note or bindir))
    counts = {}
    for tool in TOOLS:
        p = bindir / tool
        if not p.is_file():
            raise RuntimeError("missing shipped binary: %s" % p)
        data = p.read_bytes()
        want_size, want_sha = EXPECTED[tool]
        got_sha = hashlib.sha256(data).hexdigest()
        if len(data) != want_size or got_sha != want_sha:
            raise RuntimeError(
                "/bin/%s provenance drift: got %d B sha256 %s, want %d B %s" %
                (tool, len(data), got_sha, want_size, want_sha))
        print("ok   shipped  /bin/%-6s %6d B sha256 %s" % (
            tool, len(data), got_sha))
        built = ROOT / "third_party" / "src" / "maux-patched" / "build" / (
            tool + ".bin")
        if built.is_file() and built.read_bytes() != data:
            raise RuntimeError("card /bin/%s differs from seeded build %s" %
                               (tool, built))
        counts[tool] = 0
    return counts


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--card", default=None,
                    help="workstation HDV (default build/disks/maux-direct-workstation.hdv)")
    ap.add_argument("--bin-dir", default=None,
                    help="pre-extracted /bin directory (still hash-verified)")
    ap.add_argument("--keep", action="store_true", help="keep temp work dir")
    a = ap.parse_args()
    tmp = Path(tempfile.mkdtemp(prefix="a2-3062-cmdsim."))
    try:
        print("== A2-3062 shipped 65C02 echo/printf/true/false cmdsim suite ==")
        try:
            harness = compile_harness(tmp)
            if a.bin_dir:
                bindir = Path(a.bin_dir)
                counts = verify_binaries(bindir, "pre-extracted %s" % bindir)
            else:
                card = find_card(a.card)
                if card is None:
                    print("FAIL: workstation card not found (build "
                          "build/disks/maux-direct-workstation.hdv or pass "
                          "--card); require the real shipped binaries",
                          file=sys.stderr)
                    return 2
                bindir = extract_binaries(card, tmp / "bin", tmp)
                counts = verify_binaries(bindir, "HDV %s (staged card)" % card)
        except Exception as e:
            print("FAIL: setup: %s" % e, file=sys.stderr)
            return 2

        g = Guest(harness, bindir, tmp)
        passed = failed = 0
        for name, tool, fn in CASES:
            try:
                fn(g)
                passed += 1
                counts[tool] += 1
                print("PASS %s" % name)
            except Exception as e:
                failed += 1
                print("FAIL %s: %s" % (name, e))
        total = passed + failed
        print("SUMMARY: %d passed, %d failed (%d cases)" % (
            passed, failed, total))
        print("per-tool: " + ", ".join(
            "%s %d" % (t, counts[t]) for t in TOOLS))
        if failed:
            print("A2-3062: FAIL")
            return 1
        print("A2-3062: PASS (%d cases, 0 failed, 0 host-GNU mocks)" % total)
        return 0
    finally:
        if not a.keep:
            shutil.rmtree(tmp, ignore_errors=True)
        else:
            print("kept %s" % tmp)


if __name__ == "__main__":
    sys.exit(main())
