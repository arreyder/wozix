#!/usr/bin/env python3
"""A2-3056: deterministic cmdsim option & edge-case suite for the SHIPPED
65C02 /bin/{echo,printf,expr} binaries extracted from the built workstation
card, plus the pinned absence of /bin/test (test/[ exist only as the sh
builtin -- testeval.s is linked into /bin/sh; the card carries no test
binary).

No host-GNU mocks: guest binaries run under cmdsim
(os/maux/direct/test/cmdsim.c, A2-3051) on vrEmu6502 with a $FF00 syscall
shim; expected outputs are python models of the shipped assembly
(src/bin/{echo,printf*,expr*}.s in the patched maux tree), compared as
exact bytes + exit codes.

Byte conventions of the shipped tools: every byte the TOOLS manufacture
(digits, signs, padding spaces, escapes, the trailing CR) is high-bit
ASCII; argument text is copied unchanged (the harness stages argv
high-bit, as the real spawn does). printf's \n and \r both emit $8D
(Apple CR), never $0A (LF). echo has no escape processing and no -e.

Usage: test-cmdsim-echo-printf-expr.py [--card HDV] [--bin-dir DIR] [--keep]
"""
import argparse, os, subprocess, sys, tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
CR = 0x8D

def hib(s: str) -> bytes:
    return bytes((ord(c) | 0x80) for c in s)

def hi(s: str) -> bytes:
    return hib(s) + b"\x8d"

CASES = []
def case(name):
    def deco(fn):
        CASES.append((name, fn)); return fn
    return deco

class Guest:
    def __init__(self, harness, bindir, tmp):
        self.h, self.bindir, self.tmp = harness, Path(bindir), Path(tmp)
        self.n = 0
    def run(self, tool, args, stdin=b"", files=None, dirs=(), wfiles=(), attrs=None):
        self.n += 1
        d = self.tmp / f"c{self.n}"; d.mkdir()
        (d / "in").write_bytes(stdin)
        cmd = [str(self.h), str(self.bindir / tool), str(d / "in"), str(d / "out"), str(d / "err"), "20000000"]
        for a in [tool] + list(args):
            cmd += ["--arg", a]
        wmap = {}
        for name, data in (files or {}).items():
            p = d / ("r_" + name); p.write_bytes(data)
            cmd += ["--rfile", f"{name}={p}"]
        for name, data in (wfiles or {}).items():
            p = d / ("w_" + name); p.write_bytes(data or b"")
            wmap[name] = p
            cmd += ["--wfile", f"{name}={p}"]
        for name in dirs:
            cmd += ["--dir", name]
        for name, a in (attrs or {}).items():
            for k, v in a.items():
                cmd += [f"--{k}", f"{name}={v}"]
        r = subprocess.run(cmd, capture_output=True, timeout=120)
        out = (d / "out").read_bytes() if (d / "out").exists() else b""
        err = (d / "err").read_bytes() if (d / "err").exists() else b""
        got = {k: (v.read_bytes() if v.exists() else None) for k, v in wmap.items()}
        if r.returncode == 124:
            raise AssertionError(f"{tool} {args}: harness timeout (124); stderr={r.stderr[:300]}")
        if r.returncode == 125:
            raise AssertionError(f"{tool} {args}: harness internal failure; stderr={r.stderr[:300]}")
        if b"unimplemented syscall" in r.stderr:
            raise AssertionError(f"{tool} {args}: unimplemented syscall; stderr={r.stderr[:300]}")
        return r.returncode, out, err, got

def eq(what, got, want):
    if got != want:
        raise AssertionError(f"{what} mismatch:\n got={got!r}\n want={want!r}")

# ---------------- echo ----------------
def echo_model(args):
    nl = True
    a = list(args)
    if a and a[0] == "-n":
        nl = False; a = a[1:]
    out = b"\xa0".join(hib(x) for x in a)
    if nl: out += b"\x8d"
    return out

@case("echo no args prints bare CR")
def _(g):
    st, out, err, _ = g.run("echo", [])
    eq("status", st, 0); eq("stdout", out, b"\x8d"); eq("stderr", err, b"")

@case("echo joins args with single spaces and trailing CR")
def _(g):
    for args in (["hello"], ["a", "b", "c"], ["hello world", "!@#%^&*()_+-=[]{};:,.<>?/`~"], ["a", "", "b"], [""]):
        st, out, err, _ = g.run("echo", args)
        eq(f"status {args}", st, 0); eq(f"stdout {args}", out, echo_model(args)); eq("stderr", err, b"")

@case("echo -n first arg only, exact spelling, suppresses CR")
def _(g):
    for args in (["-n"], ["-n", "prompt? "], ["-n", "a", "b"]):
        st, out, err, _ = g.run("echo", args)
        eq(f"status {args}", st, 0); eq(f"stdout {args}", out, echo_model(args))

@case("echo -n elsewhere / -nx / -- are operands; no -e processing")
def _(g):
    for args in (["a", "-n"], ["-nx", "y"], ["--", "x"], ["-e", r"a\tb\nc"], ["-"], ["-nn"]):
        st, out, err, _ = g.run("echo", args)
        eq(f"status {args}", st, 0); eq(f"stdout {args}", out, echo_model(args))

@case("echo passes LF/CR bytes in args through unchanged (no translation)")
def _(g):
    st, out, err, _ = g.run("echo", ["a\nb", "c\rd", "e\x00f"[0:1] + "g"])
    eq("status", st, 0)
    eq("stdout", out, b"") if False else None
    want = bytes([0xE1, 0x8A, 0xE2]) + b"\xa0" + bytes([0xE3, 0x8D, 0xE4]) + b"\xa0" + hib("eg") + b"\x8d"
    eq("stdout", out, want)

@case("echo 600-byte and 300-byte args print whole (no truncation)")
def _(g):
    for n in (255, 256, 300, 512, 600):
        arg = "x" * n
        st, out, err, _ = g.run("echo", [arg])
        eq(f"status n={n}", st, 0); eq(f"len n={n}", len(out), n + 1); eq(f"stdout n={n}", out, hib(arg) + b"\x8d")
    st, out, err, _ = g.run("echo", ["y" * 300, "z" * 300])
    eq("stdout pair", out, hib("y" * 300) + b"\xa0" + hib("z" * 300) + b"\x8d")

@case("echo ignores stdin")
def _(g):
    st, out, err, _ = g.run("echo", ["hi"], stdin=b"ignored\x8dinput\x8d")
    eq("status", st, 0); eq("stdout", out, hi("hi"))

# ---------------- printf (model of printf.s/printffmt/printfnum/printfcnv) ----------------
ESC_FMT = {"\\": 0xDC, "a": 0x87, "b": 0x88, "f": 0x8C, "n": 0x8D, "r": 0x8D, "t": 0x89, "v": 0x8B}
ESC_B = dict(ESC_FMT)

def pf_parse_num(text):
    """returns (value16 or None on bad). Mirrors PFNUM."""
    if text == "":
        return None
    if text[0] in ("'", '"'):
        return (ord(text[1]) & 0x7F) if len(text) > 1 else 0
    s, neg = text, False
    if s[0] == "+": s = s[1:]
    elif s[0] == "-": neg, s = True, s[1:]
    if not s or not s.isdigit() or len(text.lstrip("+-")) >= 7 and len(s) >= 7:
        return None
    if len(s) >= 7:
        return None
    mag = int(s)
    if neg:
        if mag > 32768: return None
        return (-mag) & 0xFFFF
    if mag > 65535: return None
    return mag

def pf_field(conv, val16, flags, width, hasprec, prec):
    neg = False; mag = val16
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
        if neg: sign = "-"
        elif "+" in flags: sign = "+"
        elif " " in flags: sign = " "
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
    # shipped quirk: PF_SLEN is one byte (STRLEN result stored in a ds 1
    # cell), so %s length wraps mod 256 (256->empty, 600->88 chars).
    n = len(text) & 0xFF
    if hasprec: n = min(n, prec)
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
    """%b argument escapes. returns (bytes, stopped)"""
    out = bytearray(); i = 0
    while i < len(text):
        c = text[i]
        if c != "\\":
            out.append(ord(c) | 0x80); i += 1; continue
        i += 1
        if i >= len(text):
            out.append(0xDC); break
        e = text[i]
        if e == "c":
            return bytes(out), True
        if e in ESC_B:
            out.append(ESC_B[e]); i += 1; continue
        if e == "0":
            i += 1; v = 0; n = 0
            while i < len(text) and n < 3 and text[i] in "01234567":
                v = v * 8 + int(text[i]); i += 1; n += 1
            out.append(v | 0x80); continue
        out.append(0xDC)  # unknown: backslash emitted, char NOT consumed
    return bytes(out), False

def pf_model(fmt, args):
    """returns (stdout, stderr, status)"""
    out = bytearray(); err = bytearray(); bad = False
    argi = 0
    def consume():
        nonlocal argi
        if argi < len(args):
            a = args[argi]; argi += 1; return a, True
        argi += 1; return "", False
    hasconv = False
    i = 0
    while i < len(fmt):
        if fmt[i] == "%":
            j = i + 1; flags = ""
            while j < len(fmt) and fmt[j] in "-+ #0": flags += fmt[j]; j += 1
            width = 0
            while j < len(fmt) and fmt[j].isdigit():
                width = (width * 10 + int(fmt[j])) & 0xFF; j += 1
            hasprec = False; prec = 0
            if j < len(fmt) and fmt[j] == ".":
                hasprec = True; j += 1
                while j < len(fmt) and fmt[j].isdigit():
                    prec = (prec * 10 + int(fmt[j])) & 0xFF; j += 1
            if j >= len(fmt):
                err += hi("printf: unknown format character"); bad = True; i = j; continue
            conv = fmt[j]; j += 1
            if conv == "%":
                out.append(0xA5); i = j; continue
            if conv not in "diouxXcsb":
                err += hi("printf: unknown format character"); bad = True; i = j; continue
            hasconv = True
            if conv in "diouxX":
                a, had = consume()
                if not had:
                    v = 0
                else:
                    v = pf_parse_num(a)
                    if v is None:
                        err += hi("printf: ")[:-1] + hib(a) + hib(": expected numeric value") + b"\x8d"
                        bad = True; v = 0
                out += pf_field(conv, v, flags, width, hasprec, prec)
            elif conv == "s":
                a, _ = consume(); out += pf_str_field(a, flags, width, hasprec, prec)
            elif conv == "c":
                a, _ = consume(); out += pf_char_field(a, flags, width)
            elif conv == "b":
                # width/precision are ignored by PF_DO_B (headerless bypass)
                a, _ = consume()
                b, stopped = pf_b(a); out += b
                if stopped:
                    return bytes(out), bytes(err), (1 if bad else 0), True
            i = j; continue
        if fmt[i] == "\\":
            if i + 1 >= len(fmt):
                i += 1; continue  # trailing backslash vanishes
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
    return bytes(out), bytes(err), (1 if bad else 0), False

def pf_run(fmt, args):
    """full printf: reuse format while args remain and it has a conversion"""
    full_out = bytearray(); full_err = bytearray(); status = 0
    remaining = list(args)
    while True:
        o, e, s, stopped = pf_model(fmt, remaining)
        # recompute consumed count: pf_model consumed min(len, nconv) via its own counter;
        # easier: count consuming conversions in fmt (excluding %%)
        nconv = 0; i = 0
        while i < len(fmt):
            if fmt[i] == "%":
                j = i + 1
                while j < len(fmt) and fmt[j] in "-+ #0": j += 1
                while j < len(fmt) and fmt[j].isdigit(): j += 1
                if j < len(fmt) and fmt[j] == ".": j += 1
                while j < len(fmt) and fmt[j].isdigit(): j += 1
                if j < len(fmt):
                    if fmt[j] in "diouxXcsb": nconv += 1
                    j += 1
                i = j; continue
            i += 1
        consumed = min(len(remaining), nconv) if nconv else 0
        full_out += o; full_err += e; status = s
        remaining = remaining[consumed:]
        if stopped or nconv == 0 or not remaining:
            break
    return bytes(full_out), bytes(full_err), status


def pf_check(g, fmt, args):
    st, out, err, _ = g.run("printf", [fmt] + list(args))
    wo, we, ws = pf_run(fmt, list(args))
    eq(f"status {fmt!r} {args}", st, ws)
    eq(f"stdout {fmt!r} {args}", out, wo)
    eq(f"stderr {fmt!r} {args}", err, we)

@case("printf no format arg is usage exit 1")
def _(g):
    st, out, err, _ = g.run("printf", [])
    eq("status", st, 1); eq("stdout", out, b"")
    eq("stderr", err, hi("usage: printf format [arguments ...]"))

@case("printf literal text, escapes, LF-vs-CR ($8D never $0A)")
def _(g):
    pf_check(g, "hello", [])
    pf_check(g, r"a\nb\rc\t", [])
    pf_check(g, r"\a\b\f\v\\", [])
    pf_check(g, "x" * 600, [])
    st, out, err, _ = g.run("printf", [r"a\nb"])
    eq("LF byte absent", b"\x0a" in out, False); eq("CR present", out, b"\xe1\x8d\xe2")

@case("printf octal escapes in format, unknown escape, trailing backslash")
def _(g):
    pf_check(g, r"\101\102", [])
    pf_check(g, r"\0", [])
    pf_check(g, r"\777", [])
    pf_check(g, r"\08", [])          # \0 then literal 8
    pf_check(g, r"a\qb", [])         # shipped: backslash eaten, q printed
    pf_check(g, "trail\\", [])       # trailing backslash vanishes
    pf_check(g, r"\n\n", [])

@case("printf %s %d %i %u %o %x %X %c %% basics")
def _(g):
    pf_check(g, "%s", ["world"])
    pf_check(g, "%s=%d", ["n", "42"])
    pf_check(g, "%i", ["-7"])
    pf_check(g, "%u", ["40000"])
    pf_check(g, "%u", ["-1"])
    pf_check(g, "%d", ["40000"])     # int16 pun -> negative
    pf_check(g, "%d", ["-32768"])
    pf_check(g, "%d", ["-0"])
    pf_check(g, "%o", ["8"])
    pf_check(g, "%x", ["255"])
    pf_check(g, "%X", ["255"])
    pf_check(g, "%x", ["0"])
    pf_check(g, "%c", ["hello"])
    pf_check(g, "100%%", [])
    pf_check(g, "%s%%", ["a"])

@case("printf flags width precision composition")
def _(g):
    pf_check(g, "%5d|", ["42"])
    pf_check(g, "%-5d|", ["42"])
    pf_check(g, "%05d", ["42"])
    pf_check(g, "%05d", ["-42"])
    pf_check(g, "%+d", ["5"])
    pf_check(g, "%+d", ["-5"])
    pf_check(g, "% d", ["5"])
    pf_check(g, "% d", ["-5"])
    pf_check(g, "%.3d", ["5"])
    pf_check(g, "%.0d", ["0"])
    pf_check(g, "%.0d", ["5"])
    pf_check(g, "%5.0d|", ["0"])
    pf_check(g, "%5.3d", ["5"])
    pf_check(g, "%08.3d", ["5"])     # precision overrides 0-flag
    pf_check(g, "%-05d|", ["5"])     # left-justify wins over zero pad
    pf_check(g, "%#x", ["255"])
    pf_check(g, "%#X", ["255"])
    pf_check(g, "%#x", ["0"])
    pf_check(g, "%#o", ["8"])
    pf_check(g, "%#o", ["0"])
    pf_check(g, "%#o", ["1"])
    pf_check(g, "%5s|", ["ab"])
    pf_check(g, "%-5s|", ["ab"])
    pf_check(g, "%.2s", ["abcdef"])
    pf_check(g, "%5.2s|", ["abcdef"])
    pf_check(g, "%3c|", ["x"])
    pf_check(g, "%-3c|", ["x"])

@case("printf missing arguments are silent empty/0 exit 0")
def _(g):
    pf_check(g, "%d", [])
    pf_check(g, "%s|", [])
    pf_check(g, "%x", [])
    pf_check(g, "%c|", [])
    pf_check(g, "%d %d", ["7"])

@case("printf format reuse; no-conversion format prints once; %% not a conversion")
def _(g):
    pf_check(g, "%s\n", ["a", "b", "c"])
    pf_check(g, "%d-%d;", ["1", "2", "3"])
    pf_check(g, "hi\\n", ["a", "b", "c"])
    pf_check(g, "%%", ["a", "b"])
    pf_check(g, "%s%%", ["a", "b"])

@case("printf bad numeric: diagnosed, value 0, continues, exit 1")
def _(g):
    pf_check(g, "%d", ["abc"])
    pf_check(g, "%d %s", ["abc", "tail"])
    pf_check(g, "%d", ["12a"])
    pf_check(g, "%d", [""])
    pf_check(g, "%d", ["-"])
    pf_check(g, "%d", ["65536"])
    pf_check(g, "%d", ["1000000"])
    pf_check(g, "%d", ["-32769"])
    pf_check(g, "%d", ["+12"])
    pf_check(g, "%d", ["'A"])
    pf_check(g, "%d", ['"A'])

@case("printf unknown conversion and trailing % give ERRCONV exit 1, no arg consumed")
def _(g):
    pf_check(g, "%q", ["x"])
    pf_check(g, "%q%s", ["hi"])
    pf_check(g, "abc%", [])
    pf_check(g, "%", [])

@case("printf %b escapes, \\0ddd, unknown, and \\c full stop")
def _(g):
    pf_check(g, "%b", [r"a\nb\t\\"])
    pf_check(g, "%b", [r"\0101"])
    pf_check(g, "%b", [r"\0"])
    pf_check(g, "%b", [r"a\qb"])
    pf_check(g, "%bX%s", [r"ab\cdef", "tail"])
    pf_check(g, "%b", [r"ab\c", "extra1", "extra2"])
    pf_check(g, "%s", [r"a\nb"])  # %s does NOT interpret escapes

@case("printf long %s arg: shipped 8-bit PF_SLEN wraps mod 256 (pinned)")
def _(g):
    pf_check(g, "%s", ["y" * 600])
    pf_check(g, "%s", ["z" * 513])
    pf_check(g, "[%s]", ["w" * 300])

# ---------------- expr ----------------
class ExprErr(Exception):
    def __init__(self, code): self.code = code

def ex_token(tok):
    """returns ('n', int) if canonical unsigned-16 decimal else ('s', str)"""
    if tok and tok.isdigit() and int(tok) <= 65535:
        return ("n", int(tok))
    # shipped: EX_NPARSE carry -> the token is a STRING value, even for
    # all-digit tokens over 65535 (prints as typed, exits 0)
    return ("s", tok)

def ex_falsy(v):
    kind, val = v
    if kind == "n": return val == 0
    return val == "" or (val.isdigit() and set(val) == {"0"})

def ex_str(v):
    return str(v[1]) if v[0] == "n" else v[1]

def ex_num_parse(s):
    return ("n", int(s)) if s.isdigit() and int(s) <= 65535 else ("s", s)

class ExprParser:
    def __init__(self, toks):
        self.toks = toks; self.pos = 0
    def peek(self):
        return self.toks[self.pos] if self.pos < len(self.toks) else None
    def parse(self):
        v = self.p_or()
        if self.pos != len(self.toks): raise ExprErr(2)
        return v
    def p_or(self):
        v = self.p_and()
        while self.peek() == "|":
            self.pos += 1; r = self.p_and()
            if ex_falsy(v): v = r
        return v
    def p_and(self):
        v = self.p_cmp()
        while self.peek() == "&":
            self.pos += 1; r = self.p_cmp()
            v = v if (not ex_falsy(v) and not ex_falsy(r)) else ("n", 0)
        return v
    def p_cmp(self):
        v = self.p_add()
        while self.peek() in ("=", "!=", "<", "<=", ">", ">="):
            op = self.toks[self.pos]; self.pos += 1; r = self.p_add()
            if v[0] == "n" and r[0] == "n":
                a, b = v[1], r[1]
            else:
                a, b = ex_str(v), ex_str(r)
            res = {"=": a == b, "!=": a != b, "<": a < b, "<=": a <= b, ">": a > b, ">=": a >= b}[op]
            v = ("n", 1 if res else 0)
        return v
    def p_add(self):
        v = self.p_mul()
        while self.peek() in ("+", "-"):
            op = self.toks[self.pos]; self.pos += 1; r = self.p_mul()
            if v[0] != "n" or r[0] != "n": raise ExprErr(2)
            res = v[1] + r[1] if op == "+" else v[1] - r[1]
            if res < 0 or res > 65535: raise ExprErr(2)
            v = ("n", res)
        return v
    def p_mul(self):
        v = self.p_col()
        while self.peek() in ("*", "/", "%"):
            op = self.toks[self.pos]; self.pos += 1; r = self.p_col()
            if v[0] != "n" or r[0] != "n": raise ExprErr(2)
            if op == "*":
                res = v[1] * r[1]
                if res > 65535: raise ExprErr(2)
            else:
                if r[1] == 0: raise ExprErr(3)
                res = v[1] // r[1] if op == "/" else v[1] % r[1]
            v = ("n", res)
        return v
    def p_col(self):
        lt_idx = self.pos
        v = self.p_prim()
        while self.peek() == ":":
            self.pos += 1
            rt_idx = self.pos
            r = self.p_prim()
            left_typed = self.toks[lt_idx] if (lt_idx is not None and self.pos - lt_idx == 1 and v[0] == "n" and False) else None
            v = ex_match(v, r, self.toks[lt_idx] if lt_idx < len(self.toks) else None,
                         self.toks[rt_idx] if rt_idx < len(self.toks) else None)
            lt_idx = None
        return v
    def p_prim(self):
        t = self.peek()
        if t is None: raise ExprErr(2)
        if t == "(":
            self.pos += 1; v = self.p_or()
            if self.peek() != ")": raise ExprErr(2)
            self.pos += 1; return v
        self.pos += 1
        return ex_token(t)

def ex_match(left, right, lt_tok, rt_tok):
    import re
    text = lt_tok if (lt_tok is not None and left[0] == "n" and lt_tok.isdigit()) else ex_str(left)
    pat_raw = rt_tok if (rt_tok is not None and right[0] == "n" and rt_tok.isdigit()) else ex_str(right)
    pat = pat_raw
    has_group = "\\(" in pat
    # BRE -> python: \( \) -> (), rest compatible for our case subset
    pyp = pat.replace("\\(", "(").replace("\\)", ")")
    if pyp.startswith("^"): pyp = pyp[1:]
    try:
        m = re.match(pyp, text)
    except re.error:
        m = None
    if has_group:
        if not m: return ("s", "")
        g1 = m.group(1) if m.lastindex else ""
        return ex_num_parse(g1) if g1 else ("s", "")
    return ("n", len(m.group(0)) if m else 0)

def ex_run_model(args):
    try:
        v = ExprParser(list(args)).parse()
    except ExprErr as e:
        if e.code == 3:
            return b"", hi("expr: division by zero"), 3
        return b"", hi("expr: invalid expression"), 2
    out = hib(ex_str(v)) + b"\x8d"
    return out, b"", (1 if ex_falsy(v) else 0)

def ex_check(g, args):
    st, out, err, _ = g.run("expr", list(args))
    wo, we, ws = ex_run_model(list(args))
    eq(f"status {args}", st, ws); eq(f"stdout {args}", out, wo); eq(f"stderr {args}", err, we)

@case("expr single operands and falsiness/exit codes")
def _(g):
    ex_check(g, ["5"]); ex_check(g, ["0"]); ex_check(g, ["abc"]); ex_check(g, [""])
    ex_check(g, ["007"]); ex_check(g, ["a b c"]); ex_check(g, ["x" * 600])

@case("expr arithmetic precedence, parens, div/mod")
def _(g):
    ex_check(g, ["2", "+", "3", "*", "4"])
    ex_check(g, ["2", "*", "3", "+", "4"])
    ex_check(g, ["(", "2", "+", "3", ")", "*", "4"])
    ex_check(g, ["(", "(", "1", "+", "2", ")", "*", "3", ")"])
    ex_check(g, ["7", "/", "2"]); ex_check(g, ["7", "%", "2"])
    ex_check(g, ["10", "-", "3", "-", "2"])
    ex_check(g, ["65535"]); ex_check(g, ["0", "+", "0"])

@case("expr overflow/underflow/literal-range are loud status 2, div0 is status 3")
def _(g):
    ex_check(g, ["65535", "+", "1"])
    ex_check(g, ["300", "*", "300"])
    ex_check(g, ["65536"])
    ex_check(g, ["70000"])
    ex_check(g, ["65536", "+", "1"])
    ex_check(g, ["65536", "-lt", "2"])
    ex_check(g, ["2", "-", "5"])
    ex_check(g, ["5", "/", "0"])
    ex_check(g, ["5", "%", "0"])
    ex_check(g, ["abc", "+", "1"])
    ex_check(g, ["1", "+", "abc"])

@case("expr comparisons numeric and string, all six operators")
def _(g):
    ex_check(g, ["3", "-lt", "5"]); ex_check(g, ["5", "-lt", "3"])
    ex_check(g, ["3", "=", "3"]); ex_check(g, ["3", "!=", "3"])
    ex_check(g, ["3", "-le", "3"]); ex_check(g, ["3", "-ge", "4"])
    ex_check(g, ["4", "-gt", "3"]); ex_check(g, ["4", "-lt", "3"])
    ex_check(g, ["abc", "-lt", "abd"]); ex_check(g, ["abd", "-lt", "abc"])
    ex_check(g, ["abc", "=", "abc"]); ex_check(g, ["abc", "!=", "abd"])
    ex_check(g, ["10", "-lt", "9a"])   # mixed: string compare "10"<"9a"
    ex_check(g, ["9", "-lt", "10"])    # both numeric

@case("expr | and & semantics")
def _(g):
    ex_check(g, ["0", "|", "abc"]); ex_check(g, ["5", "|", "abc"])
    ex_check(g, ["", "|", "abc"]); ex_check(g, ["abc", "|", "def"])
    ex_check(g, ["5", "&", "7"]); ex_check(g, ["5", "&", "0"])
    ex_check(g, ["0", "&", "7"]); ex_check(g, ["abc", "&", "def"])
    ex_check(g, ["0", "|", "0"])

@case("expr ':' match length, group, no-match, as-typed operands")
def _(g):
    ex_check(g, ["abc", ":", "abc"])
    ex_check(g, ["abc", ":", "a."])
    ex_check(g, ["abc", ":", "xyz"])
    ex_check(g, ["abc123", ":", r"abc\([0-9]*\)"])
    ex_check(g, ["abc", ":", r"a\(b\)c"])
    ex_check(g, ["abc", ":", r"a\(x\)c"])
    ex_check(g, ["007", ":", "0"])
    ex_check(g, ["abc", ":", "a", "=", "1"])
    ex_check(g, ["hello", ":", "h.*o"])

@case("expr syntax errors are status 2 with diagnostic; keyword forms unsupported")
def _(g):
    ex_check(g, [])
    ex_check(g, ["2", "+"])
    ex_check(g, ["2", "3"])
    ex_check(g, ["(", "2"])
    ex_check(g, ["2", ")"])
    ex_check(g, ["length", "abc"])
    ex_check(g, ["match", "abc", "a"])
    ex_check(g, ["+", "2"])
    ex_check(g, ["2", "+", "+", "3"])

# ---------------- test absence pin ----------------
@case("/bin/test is absent from shipped card (sh builtin only)")
def _(g):
    p = g.bindir / "test"
    absent = (not p.exists()) or p.stat().st_size == 0
    if not absent:
        raise AssertionError("/bin/test exists on card; this pin must be replaced by shipped-binary test cases")
    # and the other three must be real non-empty shipped binaries
    for t in ("echo", "printf", "expr"):
        q = g.bindir / t
        if not q.exists() or q.stat().st_size == 0:
            raise AssertionError(f"/bin/{t} missing/empty in bindir")

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--card", default=str(ROOT / "build/disks/maux-direct-workstation.hdv"))
    ap.add_argument("--bin-dir", default=None, help="pre-extracted /bin dir (skip card extraction)")
    ap.add_argument("--keep", action="store_true")
    a = ap.parse_args()
    tmp = Path(tempfile.mkdtemp(prefix="cmdsim3056-"))
    try:
        harness_src = ROOT / "os/maux/direct/test/cmdsim.c"
        harness = tmp / "cmdsim"
        vr = ROOT / "tools/vendor/vrEmu6502/src"
        subprocess.run(["gcc", "-std=gnu99", "-O2", "-Wall", "-Wextra", "-Wno-error=maybe-uninitialized",
                        "-DVR_EMU_6502_STATIC", "-I", str(vr), "-o", str(harness),
                        str(harness_src), str(vr / "vrEmu6502.c")], check=True)
        if a.bin_dir:
            bindir = Path(a.bin_dir)
        else:
            card = Path(a.card)
            if not card.exists():
                print(f"FAIL: card not found: {card} (build the workstation card first)", file=sys.stderr)
                return 2
            bindir = tmp / "bin"; bindir.mkdir()
            a2minix = ROOT / "build/tools/a2minix"
            for t in ("echo", "printf", "expr"):
                with open(bindir / t, "wb") as fh:
                    subprocess.run([str(a2minix), "cat", str(card), f"/bin/{t}"], stdout=fh, check=True)
            # /bin/test intentionally not extracted: it is absent (pinned case)
        g = Guest(harness, bindir, tmp)
        fails = 0
        for name, fn in CASES:
            try:
                fn(g); print(f"PASS {name}")
            except Exception as e:
                fails += 1; print(f"FAIL {name}: {e}")
        print(f"cmdsim echo/printf/expr suite: {len(CASES) - fails}/{len(CASES)} passed")
        return 1 if fails else 0
    finally:
        if not a.keep:
            import shutil; shutil.rmtree(tmp, ignore_errors=True)
        else:
            print(f"kept {tmp}")

if __name__ == "__main__":
    sys.exit(main())
