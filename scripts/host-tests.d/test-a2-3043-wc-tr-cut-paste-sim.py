#!/usr/bin/env python3
# a2-host-only: yes
"""A2-3043: shipped 65C02 /bin/{wc,tr,cut,paste} differential sim suite.

Boots the real maux direct-workstation card under os/maux/a2boot/test/sim
(vrEmu6502) and drives the actual shipped /bin binaries from msh with fixed
fixtures.  Every case checks raw stdout, raw stderr (separate guest files),
and the exit status; Apple II high-bit text and CR ($8D) line endings are
asserted byte for byte.  Inputs cover low ASCII LF, Apple II high-bit CR,
CRLF/mixed line endings, pipes and redirection, stdin operands, files, and
records beyond the 255/512-byte legacy limits (up to the shipped 4 KiB line
cap for cut/paste).

Provenance: the four binaries are extracted from the workstation HDV via
build/tools/a2minix and, when the build tree is present, cross-checked against
the local build outputs (sbase ports build/bin/ports/{wc,cut,paste}.bin and
native build/bin/maux-llvm/tr.bin).  Missing card/emulator/toolchain is a setup
failure (rc 2), never a silent pass.  A card-less checkout (for example a
fresh --host-only tier1 clone) runs only tracked structural/wiring invariants
and reports that the binary sim stage needs the staged card.

Current shipped /bin/wc, /bin/cut and /bin/paste are the A2-3092 sbase
ports (LF/CR/CRLF text decode, batched I/O); /bin/tr is the native maux
tool at -Oz (A2-3132).

Pinned known gaps (XFAIL), each asserting exact shipped bytes:
- sbase wc, cut and paste reject -h/--help with usage on stderr (rc 1);
  sbase wc and cut lack GNU long options, and all three stop option parsing
  at the first operand (no GNU permutation).
- sbase cut accepts mixed -b/-c modes (last mode wins, ranges merge) and
  multi-byte -d delimiters; sbase paste lacks --delimiters and requires a
  file operand instead of defaulting to stdin.
- sbase paste rejects unknown delimiter escape sequences and a trailing
  backslash instead of treating them literally.
- sbase cut and paste enforce a 4 KiB per-line cap ("line too long") instead
  of accepting 8000/16000/20000-byte records, and paste opens every input
  up front so the sixth operand fails at the guest 8-fd limit.
- native tr decodes CRLF as two LFs, caps set expansion at 1024 bytes and
  accepts malformed [=ab=].
"""
import hashlib
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
PREFIX = "/root/a3043"
FIXDIR = PREFIX + "/p"
CR = b"\x8d"
LF = b"\x0a"
HSP = b"\xa0"

CARD_CANDIDATES = (
    ROOT / "build" / "disks" / "maux-direct-workstation.hdv",
)


def hb(s):
    """Apple II high-bit spelling of an ASCII string."""
    return bytes((ord(c) | 0x80) for c in s)


def hcr(lines):
    """High-bit lines each terminated by guest CR."""
    return b"".join(hb(x) + CR for x in lines)


def enc(data):
    """Encode logical tool output bytes as the maux fd-1/2 wire bytes.

    The SDK text layer sets bit 7 on every byte and turns LF into high-bit
    CR ($8D); logical NUL/DEL/tab/etc. keep their low seven bits.
    """
    if isinstance(data, str):
        data = data.encode("ascii")
    out = bytearray()
    for b in data:
        if b > 0x7f:
            raise ValueError("logical output byte is not 7-bit: %r" % b)
        out.append(0x8d if b == 0x0a else (b | 0x80))
    return bytes(out)


def dec_in(raw):
    """Model the legacy maux input decode: bit 7 masked, CR -> LF."""
    out = bytearray()
    for b in raw:
        c = b & 0x7f
        out.append(0x0a if c == 0x0d else c)
    return bytes(out)


def dec_text(raw):
    """Model the sbase wc/cut/paste decode: bit 7 masked, CR -> LF, and a
    CRLF pair (across read boundaries) collapsed into one LF."""
    out = bytearray()
    prev_cr = False
    for b in raw:
        c = b & 0x7f
        if prev_cr:
            prev_cr = False
            if c == 0x0a:
                continue
        if c == 0x0d:
            c = 0x0a
            prev_cr = True
        out.append(c)
    return bytes(out)


def err(msg):
    return enc(msg)


def lines_of(data):
    """Lines split like the guest read_line loops (LF delimiters)."""
    if not data:
        return []
    parts = data.split(b"\n")
    if parts and parts[-1] == b"":
        parts = parts[:-1]
    return parts


def wc_count(raw):
    """Count one raw operand exactly like the shipped sbase wc: -c is raw
    input bytes, -m/-l/-w count the decoded text (CRLF collapsed)."""
    data = dec_text(raw)
    words = 0
    inword = False
    for b in data:
        if b == 0x20 or 0x09 <= b <= 0x0d:
            if inword:
                words += 1
                inword = False
        else:
            inword = True
    if inword:
        words += 1
    return data.count(b"\n"), words, len(raw), len(data)


def wc_fmt(rows, flags=("l", "w", "c"), width=None, total=False):
    """rows = [(name-or-None, logical_input_bytes), ...]"""
    items = [(name, wc_count(data)) for name, data in rows]
    idx = {"l": 0, "w": 1, "c": 2, "m": 3}
    order = [f for f in ("l", "w", "c", "m") if f in flags]
    totals = [0, 0, 0, 0]
    for _name, cnt in items:
        for k in range(4):
            totals[k] += cnt[k]
    if width is None:
        width = 1
        for _name, cnt in items:
            for f in order:
                width = max(width, len(str(cnt[idx[f]])))
        if total:
            for f in order:
                width = max(width, len(str(totals[idx[f]])))
    out = []

    def one(cnt, name):
        s = " ".join(str(cnt[idx[f]]).rjust(width) for f in order)
        if name is not None:
            s += " " + name
        out.append(s + "\n")

    for name, cnt in items:
        one(cnt, name)
    if total:
        one(totals, "total")
    return enc("".join(out))


def translate(data, mapping, squeeze=None):
    out = bytearray()
    have_last = False
    last = 0
    for b in data:
        m = mapping.get(b, b)
        if squeeze is not None and m in squeeze and have_last and last == m:
            continue
        out.append(m)
        have_last = True
        last = m
    return bytes(out)


def filter_bytes(data, delete):
    return bytes(b for b in data if b not in delete)


def cut_cols(line, ranges):
    out = bytearray()
    for n, b in enumerate(line, 1):
        for lo, hi in ranges:
            if n >= lo and (hi is None or n <= hi):
                out.append(b)
                break
    return bytes(out)


def cut_bytes_expected(logical, ranges):
    out = bytearray()
    for line in lines_of(logical):
        out += cut_cols(line, ranges)
        out += b"\n"
    return enc(out)


def in_ranges(n, ranges):
    for lo, hi in ranges:
        if n >= lo and (hi is None or n <= hi):
            return True
    return False


def cut_fields_expected(logical, ranges, delim, sflag=False):
    out = bytearray()
    for line in lines_of(logical):
        if delim not in line:
            if not sflag:
                out += line + b"\n"
        else:
            fields = line.split(delim)
            selected = [f for i, f in enumerate(fields, 1)
                        if in_ranges(i, ranges)]
            out += delim.join(selected) + b"\n"
    return enc(out)


def paste_expected(datas, serial=False, delims=b"\t"):
    decoded = [dec_text(d) for d in datas]
    out = bytearray()
    if serial:
        for data in decoded:
            first = True
            k = 0
            for line in lines_of(data):
                if not first:
                    d = delims[k % len(delims)]
                    k += 1
                    if d:
                        out.append(d)
                out += line
                first = False
            out += b"\n"
    else:
        if not decoded:
            return b""
        split = [lines_of(d) for d in decoded]
        rows = max(len(x) for x in split)
        for r in range(rows):
            for i, ls in enumerate(split):
                if i:
                    d = delims[(i - 1) % len(delims)]
                    if d:
                        out.append(d)
                if r < len(ls):
                    out += ls[r]
            out += b"\n"
    return enc(out)


def fixture_data():
    raw = {
        "hi": hcr(["one two", "three"]),
        "lf": b"one two\nthree\n",
        "crlf": b"one two\r\nthree\r\n",
        "mixed": hb("one two") + CR + LF + hb("three") + LF,
        "empty": b"",
        "nonl": b"abc",
        "blank": b"\n\n",
        "spaces": b"  a   b  \n\t c \t\n",
        "tabs": b"a\tb\tc\nd\te\tf\n",
        "cols": b"a:b:c\nd:e:f\ng:h:i\n",
        "cols_hi": hcr(["a:b:c", "d:e:f"]),
        "cols_trail": b"a:b:\n:only\nplain\n\nd:e:f:g\n",
        "abc": b"abc abc\n",
        "a": b"abc abc\n",
        "abc_cr": hcr(["abc abc"]),
        "alpha": b"aAbBcC0 9\n",
        "digits": b"a1b2c3\n",
        "q": b"qXq\n",
        "x": b"x y z\n",
        "bslash": b"a\\b\\c\n",
        "words_hi": hcr(["red green blue"]),
        "bin": b"A\x00B\xff\x80C\r\nD\tE\n",
        "longline1025": b"A" * 1023 + b"BC\n",
        "long1025": (b"ab cd\n" * 206)[:1025],
        "long3000": (b"x" * 99 + b"\n") * 30,
        "long600": b"A" * 600 + b"\n" + b"B" * 300 + b"\n",
        "long4096": b"A" * 4096 + b"\n",
        "long4096c": b"A" * 2000 + b":" + b"B" * 2000 + b"\n",
        "long8000": b"A" * 8000 + b"\n",
        "long16000": b"A" * 16000 + b"\n",
        "long20000": b"A" * 20000 + b"\n",
        "p1": b"L1\nL2\nL3\n",
        "p2": b"R1\nR2\n",
        "p_nonl": b"N1\nN2",
        "p_empty": b"",
        "p_hi": hcr(["H1", "H2"]),
        "p_crlf": b"C1\r\nC2\r\n",
        "p_long600": b"P" * 600 + b"\n" + b"Q" * 700 + b"\n",
        "manylines": b"".join(b"L%03d\n" % i for i in range(1, 131)),
    }
    for i in range(1, 18):
        raw["f%02d" % i] = b"F%02d\n" % i
    return raw


FIXTURES = fixture_data()

WC_USAGE = enc("usage: /bin/wc [-c | -m] [-lw] [file ...]\n")
TR_USAGE = enc(
    "usage: tr [-cCds] set1 [set2]\n"
    "  -c, -C, --complement         use the complement of set1\n"
    "  -d, --delete                 delete characters in set1\n"
    "  -s, --squeeze-repeats        replace runs of set1 (or set2) char\n"
    "  -t, --truncate-set1          truncate set1 to the length of set2\n"
)
CUT_USAGE = enc(
    "usage: /bin/cut -b list [-n] [file ...]\n"
    "       /bin/cut -c list [file ...]\n"
    "       /bin/cut -f list [-d delim] [-s] [file ...]\n"
)
PASTE_USAGE = enc("usage: /bin/paste [-s] [-d list] file ...\n")


class Case:
    __slots__ = ("name", "cmd", "out", "err", "rc", "xfail")

    def __init__(self, name, cmd, out=b"", err=b"", rc=0, xfail=None):
        name = name.lower()
        if len(name) > 28 or not re.fullmatch(r"[a-z0-9_]+", name):
            raise ValueError("bad case name: %r" % name)
        if not cmd or "\n" in cmd or "\r" in cmd:
            raise ValueError("bad case command: %r" % cmd)
        self.name = name
        self.cmd = cmd
        self.out = out
        self.err = err
        self.rc = rc
        self.xfail = xfail


def build_wc_cases():
    c = []

    def add(name, cmd, **kw):
        c.append(Case(name, cmd, **kw))

    hi = FIXTURES["hi"]
    lf = FIXTURES["lf"]
    crlf = FIXTURES["crlf"]
    mixed = FIXTURES["mixed"]
    empty = FIXTURES["empty"]
    nonl = FIXTURES["nonl"]
    blank = FIXTURES["blank"]
    spaces = FIXTURES["spaces"]
    tabs = FIXTURES["tabs"]
    binl = FIXTURES["bin"]
    l1025 = FIXTURES["long1025"]
    l3000 = FIXTURES["long3000"]

    add("wc_help", "/bin/wc -h", err=WC_USAGE, rc=1,
        xfail="sbase wc rejects -h/--help with usage on stderr (rc 1)")
    add("wc_help_long", "/bin/wc --help", err=WC_USAGE, rc=1,
        xfail="sbase wc rejects -h/--help with usage on stderr (rc 1)")
    add("wc_badopt", "/bin/wc -x", err=WC_USAGE, rc=1)
    add("wc_badlong", "/bin/wc --bogus", err=WC_USAGE, rc=1)
    add("wc_after_opt", "/bin/wc hi -h",
        out=wc_fmt([("hi", hi)], total=True),
        err=err("/bin/wc: fopen -h: No such file or directory\n"), rc=1,
        xfail="sbase wc stops option parsing at the first operand; "
              "-h is a file operand")
    add("wc_stdin_empty", "/bin/wc < empty",
        out=wc_fmt([(None, empty)], width=7))
    add("wc_stdin_default", "/bin/wc < lf",
        out=wc_fmt([(None, lf)], width=7))
    add("wc_stdin_hi", "/bin/wc < hi",
        out=wc_fmt([(None, hi)], width=7))
    add("wc_lwm", "/bin/wc -lwm hi",
        out=wc_fmt([("hi", hi)], flags=("l", "w", "m")))
    add("wc_longopts", "/bin/wc --lines --words --bytes lf",
        err=WC_USAGE, rc=1,
        xfail="sbase wc lacks GNU --lines/--words/--bytes long options")
    add("wc_m", "/bin/wc -m hi",
        out=wc_fmt([("hi", hi)], flags=("m",)))
    add("wc_lc", "/bin/wc -l -c hi",
        out=wc_fmt([("hi", hi)], flags=("l", "c")))
    add("wc_cm", "/bin/wc -c -m hi",
        out=wc_fmt([("hi", hi)], flags=("m",)))
    add("wc_bundle", "/bin/wc -clw hi",
        out=wc_fmt([("hi", hi)], flags=("l", "w", "c")))
    add("wc_after_operand", "/bin/wc hi -l",
        out=wc_fmt([("hi", hi)], total=True),
        err=err("/bin/wc: fopen -l: No such file or directory\n"), rc=1,
        xfail="sbase wc stops option parsing at the first operand; "
              "-l is a file operand")
    add("wc_dashdash", "/bin/wc -- hi",
        out=wc_fmt([("hi", hi)]))
    add("wc_dashdash_dash", "/bin/wc -- - < hi",
        out=wc_fmt([("-", hi)], width=7))
    add("wc_stdin_operand", "/bin/wc - < lf",
        out=wc_fmt([("-", lf)], width=7))
    add("wc_stdin_l", "/bin/wc -l - < lf",
        out=wc_fmt([("-", lf)], flags=("l",)))
    add("wc_two", "/bin/wc hi lf",
        out=wc_fmt([("hi", hi), ("lf", lf)], total=True))
    add("wc_same", "/bin/wc hi hi",
        out=wc_fmt([("hi", hi), ("hi", hi)], total=True))
    add("wc_missing", "/bin/wc nope",
        err=err("/bin/wc: fopen nope: No such file or directory\n"), rc=1)
    add("wc_missing_two", "/bin/wc nope nope2",
        out=wc_fmt([], total=True),
        err=err("/bin/wc: fopen nope: No such file or directory\n"
                "/bin/wc: fopen nope2: No such file or directory\n"), rc=1)
    add("wc_missing_mix", "/bin/wc nope hi",
        out=wc_fmt([("hi", hi)], total=True),
        err=err("/bin/wc: fopen nope: No such file or directory\n"), rc=1)
    add("wc_stdin_file", "/bin/wc - hi < lf",
        out=wc_fmt([("-", lf), ("hi", hi)], width=7, total=True))
    add("wc_file_stdin", "/bin/wc hi - < lf",
        out=wc_fmt([("hi", hi), ("-", lf)], width=7, total=True))
    add("wc_stdin_missing", "/bin/wc - nope < lf",
        out=wc_fmt([("-", lf)], width=7, total=True),
        err=err("/bin/wc: fopen nope: No such file or directory\n"), rc=1)
    add("wc_dash_twice", "/bin/wc - - < lf",
        out=wc_fmt([("-", lf), ("-", empty)], width=7, total=True))
    add("wc_crlf", "/bin/wc crlf",
        out=wc_fmt([("crlf", crlf)]))
    add("wc_mixed", "/bin/wc mixed",
        out=wc_fmt([("mixed", mixed)]))
    add("wc_nonl", "/bin/wc nonl",
        out=wc_fmt([("nonl", nonl)]))
    add("wc_empty", "/bin/wc empty",
        out=wc_fmt([("empty", empty)]))
    add("wc_blank", "/bin/wc blank",
        out=wc_fmt([("blank", blank)]))
    add("wc_spaces", "/bin/wc spaces",
        out=wc_fmt([("spaces", spaces)]))
    add("wc_tabs", "/bin/wc tabs",
        out=wc_fmt([("tabs", tabs)]))
    add("wc_long1025", "/bin/wc long1025",
        out=wc_fmt([("long1025", l1025)]))
    add("wc_long3000", "/bin/wc long3000",
        out=wc_fmt([("long3000", l3000)]))
    add("wc_pipe", "/bin/cat lf | /bin/wc",
        out=wc_fmt([(None, lf)], width=7))
    add("wc_pipe_l", "/bin/cat hi | /bin/wc -l",
        out=wc_fmt([(None, hi)], flags=("l",)))
    add("wc_bin", "/bin/wc bin",
        out=wc_fmt([("bin", binl)]))
    add("wc_bin_pipe", "/bin/cat bin | /bin/wc",
        out=wc_fmt([(None, binl)], width=7))
    add("wc_lwm_stdin", "/bin/wc -lwm < hi",
        out=wc_fmt([(None, hi)], flags=("l", "w", "m"), width=7))
    add("wc_only_l_stdin", "/bin/wc -l < lf",
        out=wc_fmt([(None, lf)], flags=("l",)))
    return c


def build_tr_cases():
    c = []

    def add(name, cmd, **kw):
        c.append(Case(name, cmd, **kw))

    abc = dec_in(FIXTURES["abc"])
    abc_cr = dec_in(FIXTURES["abc_cr"])
    lf = dec_in(FIXTURES["lf"])
    hi = dec_in(FIXTURES["hi"])
    crlf = dec_in(FIXTURES["crlf"])
    spaces = dec_in(FIXTURES["spaces"])
    blank = dec_in(FIXTURES["blank"])
    tabs = dec_in(FIXTURES["tabs"])
    binl = dec_in(FIXTURES["bin"])
    digits = dec_in(FIXTURES["digits"])
    alpha = dec_in(FIXTURES["alpha"])
    cols = dec_in(FIXTURES["cols"])
    long3000 = dec_in(FIXTURES["long3000"])

    add("tr_help", "/bin/tr -h", out=TR_USAGE)
    add("tr_help_long", "/bin/tr --help", out=TR_USAGE)
    add("tr_badopt", "/bin/tr -x < abc",
        err=err("tr: invalid option -- x\n") + TR_USAGE, rc=1)
    add("tr_badlong", "/bin/tr --bogus < abc",
        err=err("tr: invalid option -- -\n") + TR_USAGE, rc=1)
    add("tr_noargs", "/bin/tr < abc", err=TR_USAGE, rc=1)
    add("tr_one_set", "/bin/tr a < abc", err=TR_USAGE, rc=1)
    add("tr_set2_empty", "/bin/tr a '' < abc",
        err=err("tr: when not truncating set1, string2 must be "
                "non-empty\n"), rc=1)
    add("tr_t_empty", "/bin/tr -t a '' < abc", out=enc(abc))
    add("tr_d_two", "/bin/tr -d a b < abc", err=TR_USAGE, rc=1)
    add("tr_s_zero", "/bin/tr -s < abc", err=TR_USAGE, rc=1)
    add("tr_ds_one", "/bin/tr -ds a < abc", err=TR_USAGE, rc=1)
    add("tr_c_noargs", "/bin/tr -c < abc", err=TR_USAGE, rc=1)
    add("tr_delete", "/bin/tr -d aeiou < lf",
        out=enc(filter_bytes(lf, set(b"aeiou"))))
    add("tr_delete_range", "/bin/tr -d a-z < lf",
        out=enc(filter_bytes(lf, set(range(ord("a"), ord("z") + 1)))))
    add("tr_delete_hi", "/bin/tr -d a-z < hi",
        out=enc(filter_bytes(hi, set(range(ord("a"), ord("z") + 1)))))
    add("tr_delete_class", "/bin/tr -d '[:digit:]' < digits",
        out=enc(filter_bytes(digits, set(range(ord("0"), ord("9") + 1)))))
    add("tr_squeeze_space", "/bin/tr -s ' ' < spaces",
        out=enc(translate(spaces, {}, squeeze={0x20})))
    add("tr_squeeze_space_class", "/bin/tr -s '[:space:]' < spaces",
        out=enc(translate(spaces, {}, squeeze=set(b" \t\n\v\f\r"))))
    add("tr_squeeze_blank", "/bin/tr -s '[:space:]' < blank",
        out=enc(translate(blank, {}, squeeze=set(b" \t\n\v\f\r"))))
    add("tr_squeeze_nl", "/bin/tr -s '\\n' < blank",
        out=enc(translate(blank, {}, squeeze={0x0a})))
    add("tr_st", "/bin/tr -s '[:lower:]' '[:upper:]' < lf",
        out=enc(translate(lf, {b: b - 32 for b in range(ord("a"),
                                                        ord("z") + 1)},
                          squeeze=set(range(ord("A"), ord("Z") + 1)))))
    add("tr_classes_digit", "/bin/tr '[:digit:]' '#' < digits",
        out=enc(translate(digits, {b: ord("#") for b in range(ord("0"),
                                                               ord("9") + 1)})))
    add("tr_classes_upper", "/bin/tr '[:upper:]' '[:lower:]' < alpha",
        out=enc(translate(alpha, {b: b + 32 for b in range(ord("A"),
                                                           ord("Z") + 1)})))
    add("tr_classes_space", "/bin/tr '[:space:]' '_' < spaces",
        out=enc(translate(spaces, {b: ord("_")
                                   for b in b" \t\n\v\f\r"})))
    add("tr_classes_blank", "/bin/tr '[:blank:]' '_' < spaces",
        out=enc(translate(spaces, {0x20: ord("_"), 0x09: ord("_")})))
    add("tr_classes_punct", "/bin/tr '[:punct:]' '?' < cols",
        out=enc(translate(cols, {b: ord("?") for b in range(0x21, 0x7f)
                                 if not chr(b).isalnum()})))
    add("tr_classes_cntrl", "/bin/tr '[:cntrl:]' '?' < bin",
        out=enc(translate(binl, {b: ord("?") for b in range(256)
                                 if b < 0x20 or b == 0x7f})))
    add("tr_escape_nl", "/bin/tr '\\n' '|' < lf",
        out=enc(lf.replace(b"\n", b"|")))
    add("tr_escape_tab", "/bin/tr '\\t' '_' < tabs",
        out=enc(tabs.replace(b"\t", b"_")))
    add("tr_escape_bs", "/bin/tr '\\\\' '|' < bslash",
        out=enc(dec_in(FIXTURES["bslash"]).replace(b"\\", b"|")))
    add("tr_escape_octal", "/bin/tr '\\101' B < alpha",
        out=enc(alpha.replace(b"A", b"B")))
    add("tr_escape_unknown", "/bin/tr '\\q' Q < q",
        out=enc(dec_in(FIXTURES["q"]).replace(b"q", b"Q")))
    add("tr_range", "/bin/tr a-z A-Z < lf",
        out=enc(lf.translate(bytes.maketrans(
            b"abcdefghijklmnopqrstuvwxyz", b"ABCDEFGHIJKLMNOPQRSTUVWXYZ"))))
    add("tr_range_hi", "/bin/tr a-z A-Z < hi",
        out=enc(hi.translate(bytes.maketrans(
            b"abcdefghijklmnopqrstuvwxyz", b"ABCDEFGHIJKLMNOPQRSTUVWXYZ"))))
    add("tr_crlf", "/bin/tr a-z A-Z < crlf",
        out=enc(crlf.translate(bytes.maketrans(
            b"abcdefghijklmnopqrstuvwxyz", b"ABCDEFGHIJKLMNOPQRSTUVWXYZ"))),
        xfail="CRLF decodes to two LFs; contract maps two lines")
    add("tr_range_rev", "/bin/tr z-a X < lf",
        err=err("tr: range-endpoints of 'z-a' are in reverse "
                "collating sequence order\n"), rc=1)
    add("tr_badclass", "/bin/tr '[:bogus:]' X < lf",
        err=err("tr: invalid character class\n"), rc=1)
    add("tr_emptyclass", "/bin/tr '[::]' X < lf",
        err=err("tr: invalid character class\n"), rc=1)
    add("tr_equiv", "/bin/tr '[=a=]' A < abc",
        out=enc(abc.replace(b"a", b"A")))
    add("tr_equiv_bad", "/bin/tr '[=ab=]' X < abc",
        out=enc(abc.replace(b"a", b"X").replace(b"b", b"X")),
        xfail="malformed [=ab=] is accepted as a literal set; "
              "contract rejects invalid equivalence classes")
    add("tr_repeat_set1", "/bin/tr '[a*]' X < abc",
        err=err("tr: the [c*] repeat construct may not appear in "
                "string1\n"), rc=1)
    add("tr_repeat_set2", "/bin/tr a '[x*3]' < abc",
        out=enc(abc.replace(b"a", b"x")))
    add("tr_repeat_three", "/bin/tr abc '[x*3]' < abc",
        out=enc(abc.replace(b"a", b"x").replace(b"b", b"x")
                .replace(b"c", b"x")))
    add("tr_repeat_t", "/bin/tr -t abc '[x*2]' < abc",
        out=enc(abc.replace(b"a", b"x").replace(b"b", b"x")))
    add("tr_repeat_zero", "/bin/tr abc '[x*0]' < abc",
        err=err("tr: when not truncating set1, string2 must be "
                "non-empty\n"), rc=1)
    add("tr_repeat_zero_t", "/bin/tr -t abc '[x*0]' < abc",
        out=enc(abc))
    add("tr_repeat_unbounded", "/bin/tr x '[a*]' < x",
        out=enc(dec_in(FIXTURES["x"]).replace(b"x", b"a")))
    add("tr_setmax", "/bin/tr '[a*2000]b' X < abc",
        out=enc(b"Xbc Xbc\n"),
        xfail="SETMAX=1024 silently drops set1 entry b from [a*2000]b; "
              "contract maps b too")
    add("tr_pad", "/bin/tr abc X < abc",
        out=enc(b"XXX XXX\n"))
    add("tr_truncate", "/bin/tr -t abc X < abc",
        out=enc(b"Xbc Xbc\n"))
    add("tr_repeat_char", "/bin/tr aab XYZ < abc",
        out=enc(b"YZc YZc\n"))
    add("tr_ds", "/bin/tr -ds a ' ' < spaces",
        out=enc(translate(filter_bytes(spaces, {ord("a")}),
                          {}, squeeze={0x20})))
    add("tr_complement", "/bin/tr -c a-z X < lf",
        out=enc(bytes(b if ord("a") <= b <= ord("z") else ord("X")
                      for b in lf)))
    add("tr_complement_t", "/bin/tr -ct a-z X < lf",
        out=enc(lf))
    add("tr_cs", "/bin/tr -cs a-z X < lf",
        out=enc(translate(bytes(b if ord("a") <= b <= ord("z")
                               else ord("X") for b in lf),
                          {}, squeeze={ord("X")})))
    add("tr_cd", "/bin/tr -cd a-z < lf",
        out=enc(bytes(b for b in lf if ord("a") <= b <= ord("z"))))
    add("tr_bin_pass", "/bin/tr X Y < bin",
        out=enc(binl))
    add("tr_delete_nul", "/bin/tr -d '\\0' < bin",
        out=enc(filter_bytes(binl, {0})))
    add("tr_pipe", "/bin/cat abc | /bin/tr a A",
        out=enc(abc.replace(b"a", b"A")))
    add("tr_dashdash", "/bin/tr -- a A < abc",
        out=enc(abc.replace(b"a", b"A")))
    add("tr_after_opt", "/bin/tr a A -d < abc",
        err=err("tr: extra operand '-d'\n"), rc=1)
    add("tr_extra", "/bin/tr a A B < abc",
        err=err("tr: extra operand 'B'\n"), rc=1)
    add("tr_long_delete", "/bin/tr --delete a < abc",
        out=enc(b"bc bc\n"))
    add("tr_long_squeeze", "/bin/tr --squeeze-repeats ' ' < spaces",
        out=enc(translate(spaces, {}, squeeze={0x20})))
    add("tr_long_trunc", "/bin/tr --truncate-set1 abc X < abc",
        out=enc(b"Xbc Xbc\n"))
    add("tr_long_comp", "/bin/tr --complement a X < abc",
        out=enc(b"aXXXaXXX"))
    add("tr_C_complement", "/bin/tr -C a X < abc",
        out=enc(b"aXXXaXXX"))
    add("tr_delete_class_lower", "/bin/tr -cd '[:lower:]' < abc",
        out=enc(b"abcabc"))
    add("tr_long", "/bin/tr a-z A-Z < long3000",
        out=enc(long3000.translate(bytes.maketrans(
            b"abcdefghijklmnopqrstuvwxyz", b"ABCDEFGHIJKLMNOPQRSTUVWXYZ"))))
    return c


def build_cut_cases():
    c = []

    def add(name, cmd, **kw):
        c.append(Case(name, cmd, **kw))

    hi = dec_text(FIXTURES["hi"])
    lf = dec_text(FIXTURES["lf"])
    crlf = dec_text(FIXTURES["crlf"])
    empty = dec_text(FIXTURES["empty"])
    nonl = dec_text(FIXTURES["nonl"])
    blank = dec_text(FIXTURES["blank"])
    cols = dec_text(FIXTURES["cols"])
    cols_hi = dec_text(FIXTURES["cols_hi"])
    cols_trail = dec_text(FIXTURES["cols_trail"])
    tabs = dec_text(FIXTURES["tabs"])
    abc = dec_text(FIXTURES["abc"])
    binl = dec_text(FIXTURES["bin"])
    ll1025 = dec_text(FIXTURES["longline1025"])
    l1025 = dec_text(FIXTURES["long1025"])
    l4096 = dec_text(FIXTURES["long4096"])
    l4096c = dec_text(FIXTURES["long4096c"])
    l8000 = dec_text(FIXTURES["long8000"])
    l20000 = dec_text(FIXTURES["long20000"])
    l600 = dec_text(FIXTURES["long600"])

    add("cut_help", "/bin/cut -h", err=CUT_USAGE, rc=1,
        xfail="sbase cut rejects -h/--help with usage on stderr (rc 1)")
    add("cut_help_long", "/bin/cut --help", err=CUT_USAGE, rc=1,
        xfail="sbase cut rejects -h/--help with usage on stderr (rc 1)")
    add("cut_badopt", "/bin/cut -x < abc", err=CUT_USAGE, rc=1)
    add("cut_noargs", "/bin/cut < abc", err=CUT_USAGE, rc=1)
    add("cut_b_missing", "/bin/cut -b < abc", err=CUT_USAGE, rc=1)
    add("cut_c_missing", "/bin/cut -c < abc", err=CUT_USAGE, rc=1)
    add("cut_f_missing", "/bin/cut -f < abc", err=CUT_USAGE, rc=1)
    add("cut_b0", "/bin/cut -b 0 < abc",
        err=err("/bin/cut: bad list value\n"), rc=1)
    add("cut_c0", "/bin/cut -c 0 < abc",
        err=err("/bin/cut: bad list value\n"), rc=1)
    add("cut_f0", "/bin/cut -f 0 < abc",
        err=err("/bin/cut: bad list value\n"), rc=1)
    add("cut_b_reverse", "/bin/cut -b 3-1 < abc",
        err=err("/bin/cut: bad list value\n"), rc=1)
    add("cut_b_alpha", "/bin/cut -b a < abc",
        err=err("/bin/cut: bad list value\n"), rc=1)
    add("cut_b_trailcomma", "/bin/cut -b 1, < abc",
        err=err("/bin/cut: bad list value\n"), rc=1)
    add("cut_b_doublecomma", "/bin/cut -b 1,,2 < abc",
        err=err("/bin/cut: bad list value\n"), rc=1)
    add("cut_b_empty", "/bin/cut -b '' < abc",
        err=err("/bin/cut: empty list\n"), rc=1)
    add("cut_f_empty_list", "/bin/cut -f '' < abc",
        err=err("/bin/cut: empty list\n"), rc=1)
    odd65 = ",".join(str(2 * i + 1) for i in range(65))
    add("cut_b_toomany", "/bin/cut -b " + odd65 + " < a",
        out=enc(b"acac\n"))
    add("cut_two_modes", "/bin/cut -b 1 -c 2 < abc",
        out=enc(b"ab\n"),
        xfail="sbase cut accepts mixed -b/-c modes (last mode wins, "
              "ranges merge)")
    add("cut_two_modes_att", "/bin/cut -b1 -c2 < abc",
        out=enc(b"ab\n"),
        xfail="sbase cut accepts mixed -b/-c modes (last mode wins, "
              "ranges merge)")
    add("cut_d_missing", "/bin/cut -f 1 -d < abc", err=CUT_USAGE, rc=1)
    add("cut_d_long_missing", "/bin/cut --fields 1 --delimiter < abc",
        err=CUT_USAGE, rc=1,
        xfail="sbase cut lacks --fields/--delimiter/--only-delimited "
              "long options")
    add("cut_d_empty", "/bin/cut -f 1 -d '' < abc",
        err=err("/bin/cut: empty delimiter\n"), rc=1)
    add("cut_d_two", "/bin/cut -f 1 -d :: < abc",
        out=enc(b"abc abc\n"),
        xfail="sbase cut accepts a multi-byte -d delimiter instead of "
              "rejecting it")
    add("cut_d_long_empty", "/bin/cut --fields 1 --delimiter '' < abc",
        err=CUT_USAGE, rc=1,
        xfail="sbase cut lacks --fields/--delimiter/--only-delimited "
              "long options")
    add("cut_d_attached_bad", "/bin/cut -f 1 -d:: abc",
        out=enc(b"abc abc\n"),
        xfail="sbase cut accepts a multi-byte -d delimiter instead of "
              "rejecting it")
    add("cut_d_only", "/bin/cut -d : < abc", err=CUT_USAGE, rc=1)
    add("cut_s_only", "/bin/cut -s < abc", err=CUT_USAGE, rc=1)
    add("cut_after", "/bin/cut -c 1 abc -n",
        out=enc(b"a\n"),
        err=err("/bin/cut: fopen -n: No such file or directory\n"), rc=1,
        xfail="options stop at the first operand; GNU cut permutes -n and -c")
    add("cut_dashdash", "/bin/cut -c 1 -- abc",
        out=enc(b"a\n"))
    add("cut_binary", "/bin/cut -b 1- < bin", out=enc(binl))
    add("cut_c13_hi", "/bin/cut -c 1-3 < hi",
        out=cut_bytes_expected(hi, [(1, 3)]))
    add("cut_c13_lf", "/bin/cut -c 1-3 < lf",
        out=cut_bytes_expected(lf, [(1, 3)]))
    add("cut_b13_hi", "/bin/cut -b 1-3 < hi",
        out=cut_bytes_expected(hi, [(1, 3)]))
    add("cut_bn_hi", "/bin/cut -b 1-3 -n < hi",
        out=cut_bytes_expected(hi, [(1, 3)]))
    add("cut_b_attached_file", "/bin/cut -b1-3 hi",
        out=cut_bytes_expected(hi, [(1, 3)]))
    add("cut_c_attached_file", "/bin/cut -c1-3 hi",
        out=cut_bytes_expected(hi, [(1, 3)]))
    add("cut_merge", "/bin/cut -b 5,1-3,4 < lf",
        out=cut_bytes_expected(lf, [(1, 5)]))
    add("cut_open_to", "/bin/cut -b 4- < lf",
        out=cut_bytes_expected(lf, [(4, None)]))
    add("cut_open_from", "/bin/cut -b -5 < lf",
        out=cut_bytes_expected(lf, [(1, 5)]))
    add("cut_all_dash", "/bin/cut -b - < lf",
        out=cut_bytes_expected(lf, [(1, None)]))
    add("cut_past_end", "/bin/cut -b 100-200 < lf",
        out=cut_bytes_expected(lf, [(100, 200)]))
    add("cut_nonl", "/bin/cut -c 2-3 nonl",
        out=cut_bytes_expected(nonl, [(2, 3)]))
    add("cut_nonl_past", "/bin/cut -c 4 nonl",
        out=cut_bytes_expected(nonl, [(4, 4)]))
    add("cut_empty", "/bin/cut -c 1 empty",
        out=cut_bytes_expected(empty, [(1, 1)]))
    add("cut_blank", "/bin/cut -c 1 blank",
        out=cut_bytes_expected(blank, [(1, 1)]))
    add("cut_crlf_c", "/bin/cut -c 1-3 < crlf",
        out=cut_bytes_expected(crlf, [(1, 3)]))
    add("cut_boundary1025", "/bin/cut -c 1-2,1023-1025 < longline1025",
        out=cut_bytes_expected(ll1025, [(1, 2), (1023, 1025)]))
    add("cut_long1025", "/bin/cut -c 1-5,1023-1025 long1025",
        out=cut_bytes_expected(l1025, [(1, 5), (1023, 1025)]))
    add("cut_c_4096", "/bin/cut -c 1-5,4090-4096 long4096",
        out=cut_bytes_expected(l4096, [(1, 5), (4090, 4096)]))
    add("cut_f1", "/bin/cut -f 1 -d : cols",
        out=cut_fields_expected(cols, [(1, 1)], b":"))
    add("cut_f2", "/bin/cut -f 2 -d : cols",
        out=cut_fields_expected(cols, [(2, 2)], b":"))
    add("cut_f13", "/bin/cut -f 1,3 -d : cols",
        out=cut_fields_expected(cols, [(1, 1), (3, 3)], b":"))
    add("cut_f2open", "/bin/cut -f 2- -d : cols",
        out=cut_fields_expected(cols, [(2, None)], b":"))
    add("cut_f_from2", "/bin/cut -f -2 -d : cols",
        out=cut_fields_expected(cols, [(1, 2)], b":"))
    add("cut_f9", "/bin/cut -f 9 -d : cols",
        out=cut_fields_expected(cols, [(9, 9)], b":"))
    add("cut_f_merge", "/bin/cut -f 3,1-2 -d : cols",
        out=cut_fields_expected(cols, [(1, 3)], b":"))
    add("cut_f_tabs", "/bin/cut -f 2 tabs",
        out=cut_fields_expected(tabs, [(2, 2)], b"\t"))
    add("cut_f_d_attached", "/bin/cut -f 2 -d: cols",
        out=cut_fields_expected(cols, [(2, 2)], b":"))
    add("cut_f_d_long", "/bin/cut --fields 2 --delimiter : cols",
        err=CUT_USAGE, rc=1,
        xfail="sbase cut lacks --fields/--delimiter/--only-delimited "
              "long options")
    add("cut_f_n", "/bin/cut -f 2 -n -d : cols",
        out=cut_fields_expected(cols, [(2, 2)], b":"))
    add("cut_f_hi", "/bin/cut -f 2 -d : cols_hi",
        out=cut_fields_expected(cols_hi, [(2, 2)], b":"))
    add("cut_f_words_hi", "/bin/cut -f 2 -d ' ' words_hi",
        out=cut_fields_expected(dec_in(FIXTURES["words_hi"]),
                                [(2, 2)], b" "))
    add("cut_f_plain", "/bin/cut -f 2 -d : cols_trail",
        out=cut_fields_expected(cols_trail, [(2, 2)], b":"))
    add("cut_f_s", "/bin/cut -f 2 -d : -s cols_trail",
        out=cut_fields_expected(cols_trail, [(2, 2)], b":", True))
    add("cut_f_s_long", "/bin/cut --fields 2 --delimiter : "
        "--only-delimited cols_trail",
        err=CUT_USAGE, rc=1,
        xfail="sbase cut lacks --fields/--delimiter/--only-delimited "
              "long options")
    add("cut_f_trail13", "/bin/cut -f 1,3 -d : cols_trail",
        out=cut_fields_expected(cols_trail, [(1, 1), (3, 3)], b":"))
    add("cut_f_s_trail13", "/bin/cut -f 1,3 -d : -s cols_trail",
        out=cut_fields_expected(cols_trail, [(1, 1), (3, 3)], b":", True))
    add("cut_f_empty", "/bin/cut -f 1 -d : empty",
        out=cut_fields_expected(empty, [(1, 1)], b":"))
    add("cut_f_blank", "/bin/cut -f 1 -d : blank",
        out=cut_fields_expected(blank, [(1, 1)], b":"))
    add("cut_f_blank_s", "/bin/cut -f 1 -d : -s blank",
        out=cut_fields_expected(blank, [(1, 1)], b":", True))
    add("cut_f_multiple", "/bin/cut -f 1 -d : cols p2",
        out=cut_fields_expected(cols, [(1, 1)], b":")
        + cut_fields_expected(dec_in(FIXTURES["p2"]), [(1, 1)], b":"))
    add("cut_f_missing_mix", "/bin/cut -f 2 -d : nope cols",
        out=cut_fields_expected(cols, [(2, 2)], b":"),
        err=err("/bin/cut: fopen nope: No such file or directory\n"), rc=1)
    add("cut_f_stdin_dash", "/bin/cut -f 2 -d : - < cols",
        out=cut_fields_expected(cols, [(2, 2)], b":"))
    add("cut_f_pipe", "/bin/cat cols | /bin/cut -f 2 -d :",
        out=cut_fields_expected(cols, [(2, 2)], b":"))
    add("cut_f_crlf", "/bin/cut -f 2 -d : < crlf",
        out=cut_fields_expected(crlf, [(2, 2)], b":"))
    add("cut_f_long600", "/bin/cut -f 1 -d : long600",
        out=cut_fields_expected(l600, [(1, 1)], b":"))
    add("cut_f_long4096", "/bin/cut -f 1 -d : long4096",
        out=cut_fields_expected(l4096, [(1, 1)], b":"))
    add("cut_f_long4096c", "/bin/cut -f 2 -d : long4096c",
        out=cut_fields_expected(l4096c, [(2, 2)], b":"))
    add("cut_f_long8000", "/bin/cut -f 1 -d : long8000",
        out=b"", err=err("/bin/cut: line too long\n"), rc=1,
        xfail="sbase cut enforces a 4 KiB line cap instead of accepting "
              "8000-byte records")
    add("cut_f_long20000", "/bin/cut -f 1 -d : long20000",
        out=b"", err=err("/bin/cut: line too long\n"), rc=1,
        xfail="sbase cut enforces a 4 KiB line cap instead of accepting "
              "20000-byte records")
    add("cut_b_stdin_dash", "/bin/cut -c 1 - < hi",
        out=cut_bytes_expected(hi, [(1, 1)]))
    add("cut_pipe", "/bin/cat lf | /bin/cut -c 1-3",
        out=cut_bytes_expected(lf, [(1, 3)]))
    return c


def build_paste_cases():
    c = []

    def add(name, cmd, **kw):
        c.append(Case(name, cmd, **kw))

    p1 = FIXTURES["p1"]
    p2 = FIXTURES["p2"]
    p_empty = FIXTURES["p_empty"]
    p_nonl = FIXTURES["p_nonl"]
    p_hi = FIXTURES["p_hi"]
    p_crlf = FIXTURES["p_crlf"]
    p_long600 = FIXTURES["p_long600"]
    p_empty_log = dec_in(p_empty)

    add("paste_help", "/bin/paste -h", err=PASTE_USAGE, rc=1,
        xfail="sbase paste rejects -h/--help with usage on stderr (rc 1)")
    add("paste_help_long", "/bin/paste --help", err=PASTE_USAGE, rc=1,
        xfail="sbase paste rejects -h/--help with usage on stderr (rc 1)")
    add("paste_badopt", "/bin/paste -x < p1", err=PASTE_USAGE, rc=1)
    add("paste_bad_long_eq", "/bin/paste --delimiters=: p1 p2",
        err=PASTE_USAGE, rc=1,
        xfail="sbase paste lacks GNU --delimiters long option")
    add("paste_d_missing", "/bin/paste -d < p1",
        err=PASTE_USAGE, rc=1)
    add("paste_d_long_missing", "/bin/paste --delimiters < p1",
        err=PASTE_USAGE, rc=1,
        xfail="sbase paste lacks GNU --delimiters long option")
    add("paste_d_empty", "/bin/paste -d '' p1 p2",
        err=PASTE_USAGE, rc=1)
    add("paste_missing", "/bin/paste nope p1",
        err=err("/bin/paste: fopen nope: No such file or directory\n"),
        rc=1)
    add("paste_missing_second", "/bin/paste p1 nope",
        err=err("/bin/paste: fopen nope: No such file or directory\n"),
        rc=1)
    add("paste_17", "/bin/paste " + " ".join(
        "f%02d" % i for i in range(1, 18)),
        err=err("/bin/paste: fopen f06: Invalid argument\n"), rc=1,
        xfail="paste opens every input up front and fails at the guest "
              "8-fd limit on the sixth operand")
    add("paste_stdin_none", "/bin/paste < p1", err=PASTE_USAGE, rc=1,
        xfail="sbase paste requires a file operand; prints usage instead "
              "of reading stdin")
    add("paste_single", "/bin/paste p1", out=enc(dec_in(p1)))
    add("paste_two", "/bin/paste p1 p2", out=paste_expected([p1, p2]))
    add("paste_three", "/bin/paste p1 p2 p_nonl",
        out=paste_expected([p1, p2, p_nonl]))
    add("paste_serial", "/bin/paste -s p1 p2",
        out=paste_expected([p1, p2], serial=True))
    add("paste_serial_one", "/bin/paste -s p1",
        out=paste_expected([p1], serial=True))
    add("paste_serial_empty", "/bin/paste -s p1 p_empty",
        out=paste_expected([p1, p_empty], serial=True))
    add("paste_empty_par", "/bin/paste p_empty p1",
        out=paste_expected([p_empty, p1]))
    add("paste_empty_ser", "/bin/paste -s p_empty p1",
        out=paste_expected([p_empty, p1], serial=True))
    add("paste_both_empty", "/bin/paste p_empty p_empty",
        out=paste_expected([p_empty, p_empty]))
    add("paste_s_both_empty", "/bin/paste -s p_empty p_empty",
        out=paste_expected([p_empty, p_empty], serial=True))
    add("paste_d_attached", "/bin/paste -d: p1 p2",
        out=paste_expected([p1, p2], delims=b":"))
    add("paste_d_sep", "/bin/paste -d : p1 p2",
        out=paste_expected([p1, p2], delims=b":"))
    add("paste_d_long", "/bin/paste --delimiters : p1 p2",
        err=PASTE_USAGE, rc=1,
        xfail="sbase paste lacks GNU --delimiters long option")
    add("paste_d_cycle", "/bin/paste -d ':.' p1 p2 p_nonl",
        out=paste_expected([p1, p2, p_nonl], delims=b":."))
    add("paste_d_s_cycle", "/bin/paste -s -d ':.' p1 p2",
        out=paste_expected([p1, p2], serial=True, delims=b":."))
    add("paste_d_s_null", "/bin/paste -s -d '\\0' p1 p2",
        out=paste_expected([p1, p2], serial=True, delims=b"\0"))
    add("paste_d_null", "/bin/paste -d '\\0' p1 p2",
        out=paste_expected([p1, p2], delims=b"\0"))
    add("paste_d_tab", "/bin/paste -d '\\t' p1 p2",
        out=paste_expected([p1, p2], delims=b"\t"))
    add("paste_d_nl", "/bin/paste -d '\\n' p1 p2",
        out=paste_expected([p1, p2], delims=b"\n"))
    add("paste_d_bs", "/bin/paste -d '\\\\' p1 p2",
        out=paste_expected([p1, p2], delims=b"\\"))
    add("paste_d_unknown", "/bin/paste -d '\\q' p1 p2",
        err=err("/bin/paste: invalid escape sequence '\\q'\n"), rc=1,
        xfail="sbase paste rejects unknown delimiter escape sequences "
              "instead of treating them literally")
    add("paste_d_trailbs3", "/bin/paste -d 'x\\' p1 p2 p_nonl",
        err=err("/bin/paste: null escape sequence\n"), rc=1,
        xfail="sbase paste rejects a trailing delimiter backslash "
              "instead of treating it literally")
    add("paste_dashdash", "/bin/paste -- p1 p2",
        out=paste_expected([p1, p2]))
    add("paste_after_opts", "/bin/paste p1 p2 -s",
        err=err("/bin/paste: fopen -s: No such file or directory\n"), rc=1,
        xfail="sbase paste stops option parsing at the first operand "
              "(no GNU permutation)")
    add("paste_after_d", "/bin/paste p1 p2 -d :",
        err=err("/bin/paste: fopen -d: No such file or directory\n"), rc=1,
        xfail="sbase paste stops option parsing at the first operand "
              "(no GNU permutation)")
    add("paste_stdin_dash", "/bin/paste - p2 < p1",
        out=paste_expected([p1, p2]))
    add("paste_twodash", "/bin/paste - - < p1",
        out=enc(b"L1\tL2\nL3\t\n"))
    add("paste_hi", "/bin/paste p_hi p2",
        out=paste_expected([p_hi, p2]))
    add("paste_crlf", "/bin/paste p_crlf p2",
        out=paste_expected([p_crlf, p2]))
    add("paste_nonl", "/bin/paste p_nonl p2",
        out=paste_expected([p_nonl, p2]))
    add("paste_bin", "/bin/paste bin p1",
        out=paste_expected([FIXTURES["bin"], p1]))
    add("paste_long600", "/bin/paste p_long600 p2",
        out=paste_expected([p_long600, p2]))
    add("paste_long8000", "/bin/paste long8000 p2",
        out=b"", err=err("/bin/paste: line too long\n"), rc=1,
        xfail="sbase paste enforces a 4 KiB per-source line cap instead "
              "of accepting 8000-byte records")
    add("paste_long16000", "/bin/paste long16000 p2",
        out=b"", err=err("/bin/paste: line too long\n"), rc=1,
        xfail="sbase paste enforces a 4 KiB per-source line cap instead "
              "of accepting 16000-byte records")
    alphabet = "abcdefghijklmnopqrstuvwxyz"
    del128 = (alphabet * 5)[:128]
    del129 = (alphabet * 5)[:129]
    add("paste_delim128", "/bin/paste -s -d " + del128 + " manylines",
        out=paste_expected([FIXTURES["manylines"]], serial=True,
                           delims=del128.encode()))
    add("paste_delim129", "/bin/paste -s -d " + del129 + " manylines",
        out=paste_expected([FIXTURES["manylines"]], serial=True,
                           delims=del129.encode()))
    add("paste_six_open", "/bin/paste f01 f02 f03 f04 f05 f06",
        out=b"", err=err("/bin/paste: fopen f06: Invalid argument\n"), rc=1,
        xfail="paste opens every input up front and fails on the sixth "
              "file at the guest 8-fd process limit")
    return c


def run(cmd, cwd=None, env=None, timeout=300):
    try:
        p = subprocess.run([str(c) for c in cmd], cwd=None if cwd is None
                           else str(cwd), env=env, capture_output=True,
                           timeout=timeout)
    except subprocess.TimeoutExpired:
        raise RuntimeError("command timed out: %s" % " ".join(map(str, cmd)))
    return p


def check(p, what):
    if p.returncode != 0:
        tail = (p.stderr + p.stdout)[-3000:].decode("utf-8", "replace")
        raise RuntimeError("%s failed (rc %d): %s\n%s" % (
            what, p.returncode, " ".join(map(str, p.args)), tail))
    return p


def find_card():
    for var in ("A2_3043_HDV", "A2_WORKSTATION_HDV"):
        val = os.environ.get(var)
        if val:
            p = Path(val)
            if not p.is_file() or p.stat().st_size == 0:
                raise RuntimeError("%s is not a non-empty file: %s" % (var, p))
            return p.resolve()
    for p in CARD_CANDIDATES:
        if p.is_file() and p.stat().st_size > 0:
            return p.resolve()
    return None


def ensure_a2minix():
    exe = ROOT / "build" / "tools" / "a2minix"
    if os.access(str(exe), os.X_OK):
        return exe
    env = os.environ.copy()
    env.setdefault("PYTHONDONTWRITEBYTECODE", "1")
    env.setdefault("GOFLAGS", "-buildvcs=false")
    env.setdefault("GOCACHE", str(ROOT / "build" / "gocache"))
    env.setdefault("GOPATH", str(ROOT / "build" / "gopath"))
    env.setdefault("GOTMPDIR", str(ROOT / "build" / "gotmp"))
    for key in ("GOCACHE", "GOPATH", "GOTMPDIR"):
        Path(env[key]).mkdir(parents=True, exist_ok=True)
    (ROOT / "build" / "tools").mkdir(parents=True, exist_ok=True)
    check(run(["go", "build", "-o", str(exe), "./cmd/a2minix"],
              cwd=ROOT, env=env, timeout=600), "build a2minix")
    if not os.access(str(exe), os.X_OK):
        raise RuntimeError("a2minix build produced no executable")
    return exe


def mos_toolchain():
    tc = ROOT / "toolchains" / ".install"
    mos = tc / "llvm-mos-repaired" / "bin" / "mos-common-clang"
    if not os.access(str(mos), os.X_OK):
        check(run(["bash", "-c",
                   '. "$1/scripts/lib/stage-preflight.sh"; '
                   'stage_preflight_link_toolchain "$1"', "_", str(ROOT)],
                  cwd=ROOT, timeout=300), "stage toolchain")
    if not os.access(str(mos), os.X_OK):
        raise RuntimeError("missing pinned toolchain executable: %s" % mos)
    return mos


def card_stat(a2m, card, guest):
    r = run([a2m, "stat", card, guest], timeout=30)
    if r.returncode != 0:
        return None
    return r.stdout.decode("utf-8", "replace")


def load_card_binaries(a2m, card):
    print("binaries: HDV %s (staged workstation card)" % card)
    raw = card.read_bytes()
    print("ok   card     %s %d B sha256 %s" % (
        card, len(raw), hashlib.sha256(raw).hexdigest()))
    out = {}
    for tool in ("wc", "tr", "cut", "paste"):
        p = run([a2m, "cat", card, "/bin/" + tool], timeout=60)
        if p.returncode != 0 or not p.stdout:
            raise RuntimeError("cannot extract non-empty /bin/%s from %s" %
                               (tool, card))
        st = card_stat(a2m, card, "/bin/" + tool)
        if st is None or "aux: $0800" not in st:
            raise RuntimeError("unexpected card stat for /bin/%s" % tool)
        data = p.stdout
        out[tool] = data
        print("ok   shipped  /bin/%-6s %6d B sha256 %s" % (
            tool, len(data), hashlib.sha256(data).hexdigest()))
    built_paths = {
        "wc": ROOT / "build" / "bin" / "ports" / "wc.bin",
        "cut": ROOT / "build" / "bin" / "ports" / "cut.bin",
        "paste": ROOT / "build" / "bin" / "ports" / "paste.bin",
        "tr": ROOT / "build" / "bin" / "maux-llvm" / "tr.bin",
    }
    for tool in ("wc", "tr", "cut", "paste"):
        built = built_paths[tool]
        if built.is_file() and built.read_bytes() != out[tool]:
            raise RuntimeError("card /bin/%s differs from %s "
                               "(card/binary provenance drift)" % (tool, built))
    return out


def build_fixture_host(work):
    root = work / "fixtures"
    (root / "p").mkdir(parents=True)
    for name in sorted(FIXTURES):
        p = root / "p" / name
        p.write_bytes(FIXTURES[name])
        os.chmod(p, 0o644)
    return root


def stage_fixtures(a2m, card, template, work):
    host = build_fixture_host(work)
    shutil.copyfile(str(card), str(template))
    p = run([a2m, "populate", str(template), str(host), "--dest", PREFIX,
             "--replace"], timeout=180)
    check(p, "populate fixture tree")
    for name in ("hi", "bin", "p1", "manylines"):
        if card_stat(a2m, template, FIXDIR + "/" + name) is None:
            raise RuntimeError("staged fixture %s missing" % name)
    check(run([a2m, "mkdir", str(template), PREFIX + "/o"], timeout=60),
          "mkdir guest output")


def compile_sim(work, mos):
    vr = ROOT / "tools" / "vendor" / "vrEmu6502" / "src"
    for p in (vr / "vrEmu6502.c", vr / "vrEmu6502.h",
              ROOT / "os" / "maux" / "a2boot" / "test" / "sim.c",
              ROOT / "os" / "maux" / "direct" / "test" / "sp.S",
              ROOT / "os" / "maux" / "direct" / "test" / "sp.ld"):
        if not p.is_file():
            raise RuntimeError("missing direct-boot sim source: %s" % p)
    gcc = shutil.which("gcc")
    if not gcc:
        raise RuntimeError("gcc is required to build the direct-boot sim")
    sim = work / "sim"
    sp = work / "sp.bin"
    check(run([gcc, "-std=gnu99", "-O2", "-DVR_EMU_6502_STATIC",
               "-I", str(vr), "-o", str(sim),
               str(ROOT / "os" / "maux" / "a2boot" / "test" / "sim.c"),
               str(vr / "vrEmu6502.c")], timeout=180), "compile sim")
    check(run([mos, "-mcpu=mos65c02", "-nostdlib", "-T",
               str(ROOT / "os" / "maux" / "direct" / "test" / "sp.ld"),
               "-o", str(sp),
               str(ROOT / "os" / "maux" / "direct" / "test" / "sp.S")],
              timeout=120), "compile sp.bin")
    return sim, sp


def put_bytes(a2m, card, host_work, guest_path, data, mode="0644"):
    tag = hashlib.sha256(guest_path.encode("ascii") + b"|" +
                        data).hexdigest()[:16]
    host = host_work / ("stage-%s.bin" % tag)
    host.write_bytes(data)
    p = run([a2m, "put", card, host, guest_path, "--mode", mode], timeout=60)
    check(p, "put %s" % guest_path)
    got = check(run([a2m, "cat", card, guest_path], timeout=60),
                "read-back %s" % guest_path).stdout
    if got != data:
        raise RuntimeError("staged %s drifted (%d B != %d B)" %
                           (guest_path, len(got), len(data)))


def cat_guest(a2m, card, guest):
    p = run([a2m, "cat", card, guest], timeout=60)
    if p.returncode != 0:
        return None
    return p.stdout


def validate_case(case, out, errb, rc):
    ok = out == case.out and errb == case.err and rc == case.rc
    if ok:
        if case.xfail:
            return True, "XFAIL %s" % case.xfail, True
        return True, "out %d B err %d B rc %d" % (
            len(out), len(errb), rc), False
    return False, (
        "mismatch: out %d/%d B err %d/%d B rc %d/%d\n"
        "  got out=%r err=%r rc=%d\n"
        "  want out=%r err=%r rc=%d" % (
            len(out), len(case.out), len(errb), len(case.err), rc, case.rc,
            out[:240], errb[:240], rc,
            case.out[:240], case.err[:240], case.rc)), False


def run_stage(stage, cases, a2m, sim, sp, template, work):
    print("== stage %s: %d cases ==" % (stage, len(cases)))
    names = [x.name for x in cases]
    if len(set(names)) != len(names):
        dup = sorted(n for n in set(names) if names.count(n) > 1)
        raise RuntimeError("duplicate case names in %s: %s" % (stage, dup))
    card = work / ("%s.hdv" % stage)
    shutil.copyfile(str(template), str(card))
    chunks = []
    cur = ["cd " + FIXDIR]
    for idx, c in enumerate(cases):
        if idx >= 256:
            raise RuntimeError("too many cases for two-hex output base")
        base = "%02x" % idx
        lines = [
            "%s > ../o/%s 2> ../o/%s.e" % (c.cmd, base, base),
            "echo $? > ../o/%s.r" % base,
        ]
        for line in lines:
            if len(line.encode("ascii")) > 254:
                raise RuntimeError("msh line exceeds 254 B: %r (%d)" %
                                   (line, len(line.encode("ascii"))))
        cand = cur + lines
        if cur != ["cd " + FIXDIR] and len(
                ("\n".join(cand) + "\n").encode("ascii")) > 1800:
            chunks.append(cur)
            cur = ["cd " + FIXDIR] + lines
        else:
            cur = cand
    if cur:
        chunks.append(cur)
    chunk_paths = []
    for i, clines in enumerate(chunks):
        data = ("\n".join(clines) + "\n").encode("ascii")
        if len(data) > 2200:
            raise RuntimeError("%s chunk %d exceeds 2200 B" % (stage, i))
        guest = "%s/%s-p%d.msh" % (PREFIX, stage, i)
        put_bytes(a2m, card, work, guest, data, "0755")
        chunk_paths.append(guest)
    driver = ("\n".join("msh " + p for p in chunk_paths) +
              "\nsync\n").encode("ascii")
    if len(driver) > 3000:
        raise RuntimeError("%s driver exceeds 3000 B" % stage)
    driver_guest = "%s/%s-driver.msh" % (PREFIX, stage)
    put_bytes(a2m, card, work, driver_guest, driver, "0755")
    boot = work / ("%s.boot" % stage)
    boot.write_bytes(card.read_bytes()[:512])
    saved = work / ("%s-after.hdv" % stage)
    if saved.exists():
        saved.unlink()
    marker = "A3043%sDONE" % stage.upper()
    typed = 'msh %s; echo A3043""%sDONE\\r' % (driver_guest, stage.upper())
    try:
        p = run([sim, boot, sp, card, "--mockingboard",
                 "--settle", "12000000", "--max", "4000000000",
                 "--save", saved, "--on", "a2e0$", typed,
                 "--until", marker], timeout=300)
    except RuntimeError as e:
        raise RuntimeError("sim %s: %s" % (stage, e))
    if p.returncode != 0:
        raise RuntimeError("sim %s exited %d: %s" % (
            stage, p.returncode,
            (p.stdout + p.stderr)[-2000:].decode("utf-8", "replace")))
    if marker.encode("ascii") not in p.stdout:
        tail = p.stdout[-2000:].decode("utf-8", "replace")
        raise RuntimeError("sim %s did not reach marker %s (possible hang "
                           "or guest crash):\n%s" % (stage, marker, tail))
    if not saved.is_file():
        raise RuntimeError("sim %s produced no saved card" % stage)
    passed = xfails = failed = 0
    for idx, c in enumerate(cases):
        base = "%02x" % idx
        out = cat_guest(a2m, saved, "%s/o/%s" % (PREFIX, base))
        errb = cat_guest(a2m, saved, "%s/o/%s.e" % (PREFIX, base))
        rcraw = cat_guest(a2m, saved, "%s/o/%s.r" % (PREFIX, base))
        if out is None or errb is None or rcraw is None:
            print("FAIL [%s] %-24s missing guest output file(s)" % (
                stage, c.name))
            failed += 1
            continue
        try:
            rctxt = bytes(b & 0x7f for b in rcraw).replace(
                b"\r", b"").replace(b"\n", b"").strip()
            if not re.fullmatch(rb"-?[0-9]+", rctxt):
                raise ValueError("non-numeric rc %r" % rctxt)
            rc = int(rctxt)
        except ValueError as e:
            print("FAIL [%s] %-24s bad rc file: %s" % (stage, c.name, e))
            failed += 1
            continue
        ok, msg, xfp = validate_case(c, out, errb, rc)
        if ok:
            if xfp:
                xfails += 1
                print("XFAIL [%s] %-24s %s" % (stage, c.name, msg))
            else:
                passed += 1
                print("ok   [%s] %-24s %s" % (stage, c.name, msg))
        else:
            failed += 1
            print("FAIL [%s] %-24s %s" % (stage, c.name, msg))
    print("stage %-5s: %d cases, %d strict PASS, %d pinned XFAIL, %d failed"
          % (stage, len(cases), passed, xfails, failed))
    return len(cases), passed, xfails, failed


def cardless_check():
    script = ROOT / "scripts" / "host-tests.d" / (
        "test-a2-3043-wc-tr-cut-paste-sim.py")
    required = [
        ROOT / "apps" / "maux" / "tr.c",
        ROOT / "ports" / "sbase" / "patches" / (
            "0013-maux-wc-cut-paste-raw-io.patch"),
        ROOT / "scripts" / "build-direct-workstation-image.sh",
        script,
        ROOT / "scripts" / "run-host-dropins.sh",
        ROOT / "scripts" / "test-host-scripts.sh",
    ]
    for p in required:
        if not p.is_file():
            raise RuntimeError("tracked file missing: %s" % p)
    if (ROOT / "scripts" / "test-a2-wc-tr-cut-paste-sim.py").exists():
        raise RuntimeError("stale scripts/test-a2-wc-tr-cut-paste-sim.py "
                           "present")
    host = (ROOT / "scripts" / "test-host-scripts.sh").read_text()
    dropins = (ROOT / "scripts" / "run-host-dropins.sh").read_text()
    if "run-host-dropins.sh" not in host or "host-tests.d" not in host:
        raise RuntimeError("test-host-scripts.sh does not run scripts/host-tests.d drop-ins")
    if "a2-host-only" not in dropins:
        raise RuntimeError("run-host-dropins.sh lacks a2-host-only support")
    if len(FIXTURES) < 40:
        raise RuntimeError("fixture table unexpectedly small")
    for stage, fn, min_n in (("wc", build_wc_cases, 30),
                             ("tr", build_tr_cases, 40),
                             ("cut", build_cut_cases, 50),
                             ("paste", build_paste_cases, 35)):
        cs = fn()
        ns = [c.name for c in cs]
        if len(cs) < min_n or len(set(ns)) != len(ns):
            raise RuntimeError("case table %s is not unique/non-trivial" %
                               stage)
        xf = [c.name for c in cs if c.xfail]
        if not xf:
            raise RuntimeError("case table %s has no pinned gap cases" % stage)
    print("note: staged workstation card absent (set A2_3043_HDV or build "
          "build/disks/maux-direct-workstation.hdv); skipped the 65C02 "
          "binary sim stage")
    print("ok   host     tracked suite/wiring/source contracts present; "
          "fixture/case tables valid (%d staged files)" % len(FIXTURES))
    print("A2-3043: cardless structural checks PASS (0 binary cases; "
          "direct-boot sim stage requires the staged card)")
    return 0


def main():
    card = find_card()
    if card is None:
        try:
            return cardless_check()
        except RuntimeError as e:
            print("A2-3043 setup failure: %s" % e, file=sys.stderr)
            return 2
    try:
        print("== A2-3043 shipped 65C02 wc/tr/cut/paste sim suite ==")
        mos = mos_toolchain()
        a2m = ensure_a2minix()
        with tempfile.TemporaryDirectory(prefix="a2-3043-suite.") as td:
            work = Path(td)
            load_card_binaries(a2m, card)
            template = work / "template.hdv"
            stage_fixtures(a2m, card, template, work)
            sim, sp = compile_sim(work, mos)
            totals = {}
            grand = [0, 0, 0, 0]
            for stage, fn in (("wc", build_wc_cases),
                              ("tr", build_tr_cases),
                              ("cut", build_cut_cases),
                              ("paste", build_paste_cases)):
                cases = fn()
                n, p, x, f = run_stage(stage, cases, a2m, sim, sp,
                                       template, work)
                totals[stage] = (n, p, x, f)
                grand = [grand[0] + n, grand[1] + p, grand[2] + x,
                         grand[3] + f]
            n, p, x, f = grand
            print("A2-3043: %d/%d cases pass (%d strict contract PASS, "
                  "%d pinned XFAIL)" % (n - f, n, p, x))
            print("A2-3043: %d cases checked: %s (0 MAME boots)" % (
                n, ", ".join("%s %d/%d" % (
                    st, totals[st][0] - totals[st][3], totals[st][0])
                    for st in ("wc", "tr", "cut", "paste"))))
            if f:
                print("A2-3043: FAIL %d case(s) did not match shipped oracles"
                      % f)
                return 1
            print("A2-3043: PASS")
            return 0
    except RuntimeError as e:
        print("A2-3043 setup failure: %s" % e, file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
