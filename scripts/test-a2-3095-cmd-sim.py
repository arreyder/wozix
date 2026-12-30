#!/usr/bin/env python3
"""A2-3095: deterministic HOST option/edge-case suite for the SHIPPED 65C02
/bin/{comm,join,expand,tr} binaries extracted from the maux direct
workstation card (build/disks/maux-direct-workstation.hdv).

No host-GNU mocks: the actual shipped 65C02 binaries run under
os/maux/direct/test/cmdsim_a2_3095.c (vrEmu6502 + $FF00 syscall shim, host
gcc build), with maux's startup ABI (argc $0200, argv pointers $0201,
high-bit strings $0300+).  C tools (comm, tr) get the libc startup wrappers
that clear bit 7 of argv; assembly liba tools (join, expand) see the raw
high-bit argv.  Every case compares exact stdout bytes, exact stderr bytes
and the guest exit status.

Coverage:
  * comm: -123 column suppression combinations, option-after-operand and
    -- quirks, -h/--help, missing-file diagnostics, stdin/dash and both-dash,
    LF/CR/CRLF/high-bit/mixed decode, blank and unterminated lines, 6000-byte
    lines across the 4 KiB read block, >512-byte output flushing and 700-line
    streams (no silent truncation).
  * join: default blank-run splitting and -t separator runs (including empty
    fields and masked polarity), -1/-2 join fields, -o lists/order/duplicates,
    -e substitution only through -o, -a/-v paired/unpaired combinations,
    attached/separated option args, stdin operand, CR/$8D-only line ends and
    LF-as-data, CRLF, forced 255-byte line split (including the exact-255
    empty-line quirk), clear diagnostics and the shipped XFAILs (PRSLICE
    clobbers X, so default output loops forever once a side has >2 fields;
    unpaired -o with -e calls PREMPTY->PUTS without saving X and loops).
  * expand: default periodic stops, -t periodic/list forms, attached and
    repeated -t, 16-stop and 1..120 limits with the shipped 259-wrap quirk,
    tab polarity, backspace clamping, CR/LF/CRLF bytes, column carry across
    operands, missing-file continuation/status, >512-byte and >4096-byte
    total input preservation across <=512-byte lines, the shipped
    COL>=250 periodic wrap quirk, and the XFAIL where a >1.6 KiB single
    line overflows liba's 1024-byte SIO_STAGE and corrupts BSS/exit status.
  * tr: -c/-C/-d/-s/-t long and short options, operand-count errors, exact
    invalid option/extra operand diagnostics, classes (valid + invalid),
    ranges/escapes/octal, reverse-range and [c*] errors, set2 empty rules,
    duplicate/expansion-order pairing, truncate set1, squeeze semantics,
    LF/CR/CRLF/NUL/high-bit input decode and high-bit $8D output, >1024-byte
    fused and general streams, and the shipped XFAIL where a range ending at
    \377 wraps the unsigned loop forever.

Known shipped limitations are pinned as XFAIL findings (the suite passes
only when the observed bytes/status equal the pinned gap; if a later fix
makes the contract hold, the case turns into a normal PASS; --strict fails
while any XFAIL remains).

Provenance: the four binaries are extracted from the staged card via
build/tools/a2minix and checked against their exact expected sizes and
SHA-256 sums (base-b833be58, with tr updated for A2-3132's -Oz build),
plus the seeded/built worktree outputs when present. A fresh
card-less --host-only checkout runs only tracked structural/wiring checks
and reports that the binary stage needs the staged card; an explicitly
requested missing card/bin-dir is a setup failure (rc 2), never a pass.

Usage: test-a2-3095-cmd-sim.py [--card HDV] [--bin-dir DIR] [--strict]
                               [--keep]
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
TOOLS = ("comm", "join", "expand", "tr")
CARD_CANDIDATES = (ROOT / "build" / "disks" / "maux-direct-workstation.hdv",)
DEFAULT_CYCLES = 20_000_000
HANG_CYCLES = 250_000

EXPECTED = {
    "comm": (11634, "ce6fed28b4f655280f476d32098412ce8b30a3d309fe3b47a133156e098754a8"),
    "join": (3764, "d79dd115f7eaea8b805bc7b52950879a080a463f90b13c13eea99b32a8aa6b0a"),
    "expand": (2264, "41613b9c512a41547a9ed19fa64841679f8b9b909f4a8e307cb9620771a1e9d0"),
    "tr": (16193, "49a277cf46996c7bf14513dfd912c50753416935fd9117f6ee682f1c64fb3beb"),  # pin-ok: A2-3132 -Oz shipped build
}
BUILD_PATHS = {
    "comm": ROOT / "build" / "bin" / "maux-llvm" / "comm.bin",
    "tr": ROOT / "build" / "bin" / "maux-llvm" / "tr.bin",
    "join": ROOT / "third_party" / "src" / "maux-patched" / "build" / "join.bin",
    "expand": ROOT / "third_party" / "src" / "maux-patched" / "build" / "expand.bin",
}

CR = 0x8D
LF = 0x0A
A0 = 0xA0
TABHI = 0x89
DELHI = 0x7F


# ---------------------------------------------------------------------------
# encoding helpers and independent pure-Python oracles
# ---------------------------------------------------------------------------
def hb(s) -> bytes:
    """ASCII/text bytes -> maux high-bit bytes (bit 7 set on each byte)."""
    if isinstance(s, str):
        s = s.encode("ascii")
    return bytes((x | 0x80) for x in s)


def hi(s) -> bytes:
    """One high-bit line: high-bit text terminated by Apple II CR ($8D)."""
    return hb(s) + bytes([CR])


def text_encode(data: bytes) -> bytes:
    """rw.c write(1/2) maux text mode: LF -> $8D, then bit 7 set."""
    return bytes(((0x0D if b == 0x0A else b) | 0x80) for b in data)


def text_decode(data: bytes) -> bytes:
    """rw.c read(0) maux text mode: clear bit 7, $0D/$8D -> LF."""
    return bytes((0x0A if (b & DELHI) == 0x0D else (b & DELHI)) for b in data)


def guest_arg_bytes(a) -> bytes:
    if isinstance(a, bytes):
        return a
    return a.encode("latin1")


def guest_basename(path: bytes) -> str:
    """Harness mli_path: last path component, ProDOS-uppercased."""
    part = bytearray()
    for b in path:
        c = b & DELHI
        if c == 0x2F:
            part.clear()
        else:
            part.append(c)
    return bytes(part).upper().decode("latin1")


def lookup_file(files, guest_path: bytes):
    """files is {guest-name: bytes}; harness matches by basename, uppercase."""
    key = guest_basename(guest_path)
    norm = {str(k).upper(): v for k, v in files.items()}
    return norm.get(key)


# ---- comm model -----------------------------------------------------------
COMM_USAGE = "usage: comm [-123] file1 file2\n"
COMM_HELP = hi("usage: comm [-123] file1 file2")


def comm_lines(data: bytes):
    return [b for b in _split_newline_keep(data)]


def _split_newline_keep(data: bytes):
    out = []
    cur = bytearray()
    for b in data:
        cur.append(b)
        if b == 0x0A:
            out.append(bytes(cur))
            cur.clear()
    if cur:
        out.append(bytes(cur))
    return out


def comm_model(args, files, stdin: bytes):
    raw = [guest_arg_bytes(a) for a in args]
    # cli_help(argc, argv, CLI_H_PLAIN): stops at first operand or --
    for a in raw:
        if not a.startswith(b"-"):
            break
        if a == b"--":
            break
        if a == b"--help" or a == b"-h":
            return 0, text_encode(COMM_USAGE.encode()), b""
    shown = 7
    paths = []
    for a in raw:
        if a.startswith(b"-") and len(a) >= 2 and a != b"-":
            for ch in a[1:]:
                if ch == ord("1"):
                    shown &= ~1
                elif ch == ord("2"):
                    shown &= ~2
                elif ch == ord("3"):
                    shown &= ~4
                else:
                    return 1, b"", text_encode(COMM_USAGE.encode())
        else:
            if len(paths) == 2:
                return 1, b"", text_encode(COMM_USAGE.encode())
            paths.append(a)
    if len(paths) != 2:
        return 1, b"", text_encode(COMM_USAGE.encode())

    both_stdin = paths[0] == b"-" and paths[1] == b"-"
    datas = []
    for idx, p in enumerate(paths):
        if p == b"-":
            datas.append(stdin if (idx == 0 or not both_stdin) else b"")
            continue
        data = lookup_file(files, p)
        if data is None:
            msg = b"comm: fopen " + p + b": No such file or directory\n"
            return 1, b"", text_encode(msg)
        datas.append(data)

    l0 = _split_newline_keep(text_decode(datas[0]))
    l1 = _split_newline_keep(text_decode(datas[1]))
    out = bytearray()

    def emit(pos, line):
        if not ((shown >> pos) & 1):
            return
        for i in range(pos):
            if (shown >> i) & 1:
                out.append(0x09)
        out.extend(line)

    i = j = 0
    while i < len(l0) and j < len(l1):
        if l0[i] == l1[j]:
            emit(2, l0[i])
            i += 1
            j += 1
        elif l0[i] < l1[j]:
            emit(0, l0[i])
            i += 1
        else:
            emit(1, l1[j])
            j += 1
    while i < len(l0):
        emit(0, l0[i])
        i += 1
    while j < len(l1):
        emit(1, l1[j])
        j += 1
    return 0, text_encode(bytes(out)), b""


# ---- tr model -------------------------------------------------------------
TR_USAGE_TEXT = (
    "usage: tr [-cCds] set1 [set2]\n"
    "  -c, -C, --complement         use the complement of set1\n"
    "  -d, --delete                 delete characters in set1\n"
    "  -s, --squeeze-repeats        replace runs of set1 (or set2) char\n"
    "  -t, --truncate-set1          truncate set1 to the length of set2\n"
)
TR_USAGE_ERR = text_encode(TR_USAGE_TEXT.encode())


class TrError(Exception):
    pass


class TrParseHang(Exception):
    pass


def _tr_is_alpha(c):
    return 0x61 <= (c | 0x20) <= 0x7A


def _tr_is_digit(c):
    return 0x30 <= c <= 0x39


def tr_class_test(name: bytes, c: int):
    if len(name) == 5:
        if name == b"alnum":
            return _tr_is_alpha(c) or _tr_is_digit(c)
        if name == b"alpha":
            return _tr_is_alpha(c)
        if name == b"blank":
            return c == 0x20 or c == 0x09
        if name == b"cntrl":
            return c < 0x20 or c == 0x7F
        if name == b"digit":
            return _tr_is_digit(c)
        if name == b"graph":
            return c > 0x20 and c < 0x7F
        if name == b"lower":
            return 0x61 <= c <= 0x7A
        if name == b"print":
            return 0x20 <= c < 0x7F
        if name == b"punct":
            return (c > 0x20 and c < 0x7F and
                    not _tr_is_alpha(c) and not _tr_is_digit(c))
        if name == b"space":
            return c == 0x20 or 0x09 <= c <= 0x0D
        if name == b"upper":
            return 0x41 <= c <= 0x5A
    elif len(name) == 6:
        if name == b"xdigit":
            lc = c | 0x20
            return _tr_is_digit(c) or 0x61 <= lc <= 0x66
    return -1


def tr_set_char(p: bytes, i: int):
    """set_char(p+i) -> (byte, consumed); trailing backslash is literal \\."""
    if i >= len(p):
        return 0, 1
    if p[i] != 0x5C or i + 1 >= len(p):
        return p[i], 1
    e = p[i + 1]
    simple = {ord("a"): 7, ord("b"): 8, ord("f"): 12, ord("n"): 10,
              ord("r"): 13, ord("t"): 9, ord("v"): 11, ord("\\"): 92}
    if e in simple:
        return simple[e], 2
    if ord("0") <= e <= ord("7"):
        v = 0
        j = i + 1
        while j < len(p) and j < i + 4 and ord("0") <= p[j] <= ord("7"):
            v = (v * 8 + (p[j] - ord("0"))) & 0xFF
            j += 1
        return v, j - i
    return e, 2


def tr_parse_set(s: bytes, is_set1: bool, set1len: int):
    v = []
    has = [False] * 256

    def add(c):
        c &= 0xFF
        has[c] = True
        if len(v) < 1024:
            v.append(c)

    i = 0
    n = len(s)
    while i < n:
        handled = False
        if s[i] == ord("[") and i + 1 < n and s[i + 1] in (ord(":"), ord("=")):
            kind = s[i + 1]
            j = s.find(bytes([kind]), i + 2)
            if j >= 0 and j + 1 < n and s[j + 1] == ord("]"):
                if kind == ord("="):
                    if j - (i + 2) == 1:
                        add(s[i + 2])
                        i = j + 2
                        handled = True
                else:
                    if j == i + 2:
                        raise TrError(b"tr: invalid character class\n")
                    name = s[i + 2:j]
                    for c in range(256):
                        hit = tr_class_test(name, c)
                        if hit < 0:
                            raise TrError(b"tr: invalid character class\n")
                        if hit:
                            add(c)
                    i = j + 2
                    handled = True
                if handled:
                    continue
        if s[i] == ord("[") and i + 1 < n:
            c, used = tr_set_char(s, i + 1)
            r = i + 1 + used
            if r < n and s[r] == ord("*"):
                d = r + 1
                if d < n and s[d] == ord("]"):
                    if is_set1:
                        raise TrError(b"tr: the [c*] repeat construct may "
                                      b"not appear in string1\n")
                    count = max(set1len - len(v), 0)
                    count = min(count, 1024)
                    for _ in range(count):
                        add(c)
                    i = d + 1
                    continue
                k = d
                count = 0
                while k < n and ord("0") <= s[k] <= ord("9"):
                    count = count * 10 + (s[k] - ord("0"))
                    k += 1
                if k < n and s[k] == ord("]"):
                    count = min(count, 1024)
                    for _ in range(count):
                        add(c)
                    i = k + 1
                    continue
        c, used = tr_set_char(s, i)
        if i + used < n and s[i + used] == ord("-") and i + used + 1 < n:
            end, used2 = tr_set_char(s, i + used + 1)
            if end < c:
                raise TrError(b"tr: range-endpoints of '" + bytes([c]) +
                              b"-" + bytes([end]) +
                              b"' are in reverse collating sequence order\n")
            if end == 0xFF:
                raise TrParseHang()
            for x in range(c, end + 1):
                add(x)
            i += used + 1 + used2
            continue
        add(c)
        i += used
    return v, has


def tr_model(args, files, stdin: bytes):
    raw = [guest_arg_bytes(a) for a in args]
    for a in raw:
        if not a.startswith(b"-"):
            break
        if a == b"--":
            break
        if a == b"--help" or a == b"-h":
            return 0, text_encode(TR_USAGE_TEXT.encode()), b""

    cflag = dflag = sflag = tflag = False
    i = 0
    while i < len(raw):
        a = raw[i]
        if len(a) >= 2 and a.startswith(b"-"):
            if a == b"--":
                i += 1
                break
            if a == b"--complement":
                cflag = True
                i += 1
                continue
            if a == b"--delete":
                dflag = True
                i += 1
                continue
            if a == b"--squeeze-repeats":
                sflag = True
                i += 1
                continue
            if a == b"--truncate-set1":
                tflag = True
                i += 1
                continue
            for ch in a[1:]:
                if ch in (ord("c"), ord("C")):
                    cflag = True
                elif ch == ord("d"):
                    dflag = True
                elif ch == ord("s"):
                    sflag = True
                elif ch == ord("t"):
                    tflag = True
                else:
                    msg = (b"tr: invalid option -- " + bytes([ch]) + b"\n" +
                           TR_USAGE_TEXT.encode())
                    return 1, b"", text_encode(msg)
            i += 1
            continue
        break

    sets = []
    while i < len(raw):
        if len(sets) == 2:
            msg = b"tr: extra operand '" + raw[i] + b"'\n"
            return 1, b"", text_encode(msg)
        sets.append(raw[i])
        i += 1

    nset = len(sets)
    bad = (nset == 0 or
           (dflag and sflag and nset != 2) or
           (dflag and not sflag and nset != 1) or
           (not dflag and not sflag and nset != 2) or
           (not dflag and sflag and nset > 2))
    if bad:
        return 1, b"", TR_USAGE_ERR

    try:
        s1v, s1has = tr_parse_set(sets[0], True, 0)
        s2v, s2has = [], [False] * 256
        if len(sets) > 1:
            s2v, s2has = tr_parse_set(sets[1], False, len(s1v))
    except TrError as e:
        return 1, b"", text_encode(bytes(e.args[0]))
    except TrParseHang:
        raise

    if len(sets) > 1 and len(s2v) == 0 and not tflag:
        return 1, b"", text_encode(
            b"tr: when not truncating set1, string2 must be non-empty\n")

    map_tab = list(range(256))
    del_tab = [False] * 256
    sqz_tab = [False] * 256
    if cflag:
        n = 0
        for c in range(256):
            if s1has[c]:
                continue
            if dflag:
                del_tab[c] = True
            n += 1
            if len(sets) > 1 and len(s2v) > 0:
                if n <= len(s2v):
                    map_tab[c] = s2v[n - 1]
                elif not tflag:
                    map_tab[c] = s2v[-1]
    else:
        for k, c in enumerate(s1v):
            if dflag:
                del_tab[c] = True
                continue
            if len(sets) > 1 and len(s2v) > 0:
                if k < len(s2v):
                    map_tab[c] = s2v[k]
                elif not tflag:
                    map_tab[c] = s2v[-1]
    if sflag:
        if len(sets) > 1:
            sqz_tab = list(s2has)
        else:
            for c in range(256):
                sqz_tab[c] = (not s1has[c]) if cflag else s1has[c]

    decoded = text_decode(stdin)
    out = bytearray()
    fast = (len(sets) > 1 and not dflag and not sflag)
    if fast:
        for c in decoded:
            out.append(map_tab[c])
        return 0, text_encode(bytes(out)), b""

    have_last = False
    last = 0
    for c in decoded:
        if dflag:
            if del_tab[c]:
                continue
            if sflag and sqz_tab[c] and have_last and last == c:
                continue
            have_last = True
            last = c
            out.append(c)
            continue
        if len(sets) > 1:
            m = map_tab[c]
            if sflag and sqz_tab[m] and have_last and last == m:
                continue
            have_last = True
            last = m
            out.append(m)
        else:
            if sflag and sqz_tab[c] and have_last and last == c:
                continue
            have_last = True
            last = c
            out.append(c)
    return 0, text_encode(bytes(out)), b""


# ---- liba GETOPT model (join, expand) -------------------------------------
class LibaGetopt:
    """Exact model of src/liba/getopt.s over high-bit guest argv strings."""

    def __init__(self, argv, optstring):
        self.argv = argv
        self.opts = optstring
        self.optind = 1
        self.optpos = 0
        self.optopt = 0
        self.optarg = None

    def _word(self, idx):
        return self.argv[idx] if idx < len(self.argv) else None

    def next(self):
        while True:
            if self.optpos == 0:
                w = self._word(self.optind)
                if w is None:
                    return ("done", None)
                if len(w) == 0 or w[0] != 0xAD:
                    return ("done", None)
                c1 = w[1] if len(w) > 1 else 0
                if c1 == 0:
                    return ("done", None)
                if c1 == 0xAD:
                    c2 = w[2] if len(w) > 2 else 0
                    if c2 == 0:
                        self.optind += 1
                        return ("done", None)
                self.optpos = 1
            w = self._word(self.optind)
            if w is None:
                return ("done", None)
            ch = w[self.optpos] if self.optpos < len(w) else 0
            if ch == 0:
                self.optind += 1
                self.optpos = 0
                continue
            self.optpos += 1
            self.optopt = ch
            found = None
            for k, b in enumerate(self.opts):
                if ((b ^ ch) & DELHI) == 0:
                    found = k
                    break
            if found is None:
                return ("?", None)
            nxt = self.opts[found + 1] if found + 1 < len(self.opts) else 0
            if (nxt & DELHI) == 0x3A:
                if self.optpos < len(w):
                    self.optarg = w[self.optpos:]
                    self.optind += 1
                    self.optpos = 0
                    return (ch, self.optarg)
                self.optind += 1
                w2 = self._word(self.optind)
                if w2 is None:
                    return ("?", None)
                self.optarg = w2
                self.optind += 1
                self.optpos = 0
                return (ch, self.optarg)
            return (ch, None)


def liba_argv(tool, args):
    return [hb(tool)] + [hb(guest_arg_bytes(a)) for a in args]


# ---- join model -----------------------------------------------------------
JOIN_USAGE = hi("usage: join [-a n|-v n] [-e s] [-o list] [-t c] "
                "[-1 n] [-2 n] file1 file2")
JOIN_CANTOPEN = hi("join: cannot open input file")


def join_parse_dec(arg: bytes):
    acc = 0
    y = 0
    while y < len(arg):
        c = arg[y] & DELHI
        if not (ord("0") <= c <= ord("9")):
            break
        acc = (acc * 10 + (c - ord("0"))) & 0xFFFF
        y += 1
    return acc, y


def join_parse_olist(arg: bytes):
    out = []
    y = 0
    n = len(arg)

    def at(k):
        return arg[k] if k < n else 0

    while True:
        c = at(y) & DELHI
        if not (ord("0") <= c <= ord("9")):
            return None
        side = c - ord("0")
        y += 1
        if at(y) == 0xAE:  # high-bit '.'
            if side not in (1, 2):
                return None
            y += 1
            fc = at(y) & DELHI
            if not (ord("0") <= fc <= ord("9")):
                return None
            fld = fc - ord("0")
            y += 1
            if len(out) < 8:
                out.append((side, fld))
        else:
            if side != 0:
                return None
            if len(out) < 8:
                out.append((0, 0))
        sep = at(y)
        if sep == 0:
            return out
        if sep == 0xAC:  # high-bit ','
            y += 1
            continue
        return None


def join_is_blank(b):
    return b in (0xA0, 0x89, 0x20, 0x09)


def join_lines(data: bytes):
    res = []
    pos = 0
    n = len(data)
    while True:
        buf = bytearray()
        terminated = False
        while True:
            if len(buf) == 255:
                break
            if pos >= n:
                break
            b = data[pos]
            pos += 1
            if b in (0x8D, 0x0D):
                terminated = True
                break
            buf.append(b)
        if len(buf) > 0 or terminated:
            res.append(bytes(buf))
        else:
            break
    return res


def join_fields(line: bytes, tmode: bool, sepch: int):
    fields = []
    if not tmode:
        i = 0
        n = len(line)
        while i < n:
            while i < n and join_is_blank(line[i]):
                i += 1
            if i >= n:
                break
            start = i
            while i < n and not join_is_blank(line[i]):
                i += 1
            if len(fields) < 12:
                fields.append((start, i - start))
    else:
        start = 0
        n = len(line)
        while True:
            y = start
            while y < n and (line[y] & DELHI) != sepch:
                y += 1
            if len(fields) < 12:
                fields.append((start, y - start))
            if y >= n:
                break
            start = y + 1
    return fields


def join_field(line: bytes, fields, jf: int) -> bytes:
    if 1 <= jf <= len(fields):
        off, ln = fields[jf - 1]
        return line[off:off + ln]
    return b""


def join_state(args):
    argv = liba_argv("join", args)
    g = LibaGetopt(argv, b"a:v:e:o:t:1:2:")
    st = {
        "jf1": 1, "jf2": 1, "tmode": 0, "sepch": 0,
        "haveo": False, "olist": [], "havee": False, "estr": b"",
        "wanta1": False, "wanta2": False,
        "wantv1": False, "wantv2": False,
    }
    while True:
        letter, arg = g.next()
        if letter == "done":
            break
        if letter == "?":
            return "usage", None, None
        if letter == 0xE1:  # 'a'
            val, used = join_parse_dec(arg)
            if used == 0 or used != len(arg) or val not in (1, 2):
                return "usage", None, None
            st["wanta1" if val == 1 else "wanta2"] = True
        elif letter == 0xF6:  # 'v'
            val, used = join_parse_dec(arg)
            if used == 0 or used != len(arg) or val not in (1, 2):
                return "usage", None, None
            st["wantv1" if val == 1 else "wantv2"] = True
        elif letter == 0xE5:  # 'e'
            st["havee"] = True
            st["estr"] = bytes(arg)
        elif letter == 0xEF:  # 'o'
            ol = join_parse_olist(arg)
            if ol is None:
                return "usage", None, None
            st["haveo"] = True
            st["olist"] = ol
        elif letter == 0xF4:  # 't'
            if len(arg) == 0:
                return "usage", None, None
            st["tmode"] = 1
            st["sepch"] = arg[0] & DELHI
        elif letter == 0xB1:  # '1'
            val, used = join_parse_dec(arg)
            if used == 0 or used != len(arg):
                return "usage", None, None
            st["jf1"] = val & 0xFF
        elif letter == 0xB2:  # '2'
            val, used = join_parse_dec(arg)
            if used == 0 or used != len(arg):
                return "usage", None, None
            st["jf2"] = val & 0xFF
        else:
            return "usage", None, None
    operands = argv[g.optind:]
    if len(operands) != 2:
        return "usage", None, None
    return "ok", st, operands


def join_model(args, files, stdin: bytes, contract=True):
    kind, st, operands = join_state(args)
    if kind == "usage":
        return 2, b"", JOIN_USAGE

    paths = []
    side_stdin = []
    both_stdin = operands[0] == b"\xad" and operands[1] == b"\xad"
    for idx, op in enumerate(operands):
        if len(op) == 1 and op[0] == 0xAD:  # high-bit '-'
            paths.append(None)
            side_stdin.append(idx)
            continue
        data = lookup_file(files, op)
        if data is None:
            return 1, b"", JOIN_CANTOPEN
        paths.append(data)
    # resolve stdin operand bytes
    for idx in range(2):
        if paths[idx] is None:
            if both_stdin and idx == 1:
                paths[idx] = b""
            else:
                paths[idx] = stdin

    l1 = join_lines(paths[0])
    l2 = join_lines(paths[1])
    out = bytearray()
    sephigh = bytes([st["sepch"]]) if st["tmode"] else bytes([A0])

    def field_slice(side, idx1, fields, line, empty_e=False):
        # idx1 is 1-based field number
        val = join_field(line, fields, idx1)
        if empty_e and (not (1 <= idx1 <= len(fields)) or len(val) == 0):
            return st["estr"] if st["havee"] else b""
        return val

    def render(curside, line1, f1, line2, f2):
        buf = bytearray()
        if st["haveo"]:
            for k, (os, of) in enumerate(st["olist"]):
                if k != 0:
                    buf.extend(sephigh)
                if os == 0:
                    if curside == 2:
                        buf.extend(join_field(line2, f2, st["jf2"]))
                    else:
                        buf.extend(join_field(line1, f1, st["jf1"]))
                elif os == 1:
                    if curside == 2:
                        buf.extend(st["estr"] if st["havee"] else b"")
                    else:
                        buf.extend(field_slice(1, of, f1, line1, True))
                else:
                    if curside == 1:
                        buf.extend(st["estr"] if st["havee"] else b"")
                    else:
                        buf.extend(field_slice(2, of, f2, line2, True))
        else:
            if curside == 2:
                buf.extend(join_field(line2, f2, st["jf2"]))
            else:
                buf.extend(join_field(line1, f1, st["jf1"]))
            if curside != 2:
                for idx1 in range(1, len(f1) + 1):
                    if idx1 == st["jf1"]:
                        continue
                    buf.extend(sephigh)
                    buf.extend(field_slice(1, idx1, f1, line1))
            if curside != 1:
                for idx1 in range(1, len(f2) + 1):
                    if idx1 == st["jf2"]:
                        continue
                    buf.extend(sephigh)
                    buf.extend(field_slice(2, idx1, f2, line2))
        buf.append(CR)
        return buf

    i = j = 0
    while i < len(l1) or j < len(l2):
        if i >= len(l1):
            line2 = l2[j]
            f2 = join_fields(line2, st["tmode"], st["sepch"])
            if st["wanta2"] or st["wantv2"]:
                out.extend(render(2, None, None, line2, f2))
            j += 1
        elif j >= len(l2):
            line1 = l1[i]
            f1 = join_fields(line1, st["tmode"], st["sepch"])
            if st["wanta1"] or st["wantv1"]:
                out.extend(render(1, line1, f1, None, None))
            i += 1
        else:
            line1, line2 = l1[i], l2[j]
            f1 = join_fields(line1, st["tmode"], st["sepch"])
            f2 = join_fields(line2, st["tmode"], st["sepch"])
            a = join_field(line1, f1, st["jf1"])
            b = join_field(line2, f2, st["jf2"])
            if a == b:
                if not (st["wantv1"] or st["wantv2"]):
                    out.extend(render(0, line1, f1, line2, f2))
                i += 1
                j += 1
            elif a > b:
                if st["wanta2"] or st["wantv2"]:
                    out.extend(render(2, None, None, line2, f2))
                j += 1
            else:
                if st["wanta1"] or st["wantv1"]:
                    out.extend(render(1, line1, f1, None, None))
                i += 1
    return 0, bytes(out), b""


# ---- expand model ---------------------------------------------------------
EXPAND_USAGE = hi("usage: expand [-t tablist] [file ...]")
EXPAND_CANTOPEN = hb("expand: cannot open ")


def expand_parse_tablist(arg: bytes):
    stops = []
    y = 0
    n = len(arg)
    while True:
        while y < n:
            c = arg[y] & DELHI
            if c == 0x20 or c == 0x2C:
                y += 1
            else:
                break
        if y >= n:
            if not stops:
                return None
            return stops
        tacc = 0
        thave = False
        while y < n:
            c = arg[y] & DELHI
            if not (ord("0") <= c <= ord("9")):
                break
            if tacc >= 26:
                return None
            tacc = (tacc * 10 + (c - ord("0"))) & 0xFF
            thave = True
            y += 1
        if not thave or tacc == 0 or tacc >= 121:
            return None
        if stops:
            if len(stops) >= 16 or stops[-1] >= tacc:
                return None
        stops.append(tacc)


def expand_nextstop(col, stops):
    if len(stops) == 1:
        n = stops[0]
        rem = col
        while rem >= n:
            rem -= n
        return (n - rem + col) & 0xFF
    for s in stops:
        if s < col or s == col:
            continue
        return s
    return (col + 1) & 0xFF


def expand_process(data: bytes, stops, col, out: bytearray):
    crseen = False
    for b in data:
        if crseen and b in (0x0A, 0x8A):
            crseen = False
            continue
        crseen = False
        if b in (0x8D, 0x0D):
            crseen = True
            out.append(0x8D)
            col = 0
        elif b in (0x0A, 0x8A):
            out.append(0x8D)
            col = 0
        elif b in (0x89, 0x09):
            newcol = expand_nextstop(col, stops)
            while col < newcol:
                out.append(A0)
                col += 1
            col = newcol
        elif b in (0x88, 0x08):
            out.append(0x88)
            if col != 0:
                col -= 1
        else:
            out.append(b)
            if col < 250:
                col += 1
    return col


def expand_model(args, files, stdin: bytes):
    argv = liba_argv("expand", args)
    g = LibaGetopt(argv, b"t:")
    stops = []
    while True:
        letter, arg = g.next()
        if letter == "done":
            break
        if letter != 0xF4:  # 't' only; '?' and everything else -> usage
            return 2, b"", EXPAND_USAGE
        parsed = expand_parse_tablist(arg)
        if parsed is None:
            return 2, b"", EXPAND_USAGE
        stops = parsed
    if not stops:
        stops = [8]

    col = 0
    out = bytearray()
    err = bytearray()
    errflag = 0
    if g.optind >= len(argv):
        col = expand_process(stdin, stops, col, out)
    else:
        for idx in range(g.optind, len(argv)):
            arg = argv[idx]
            data = lookup_file(files, arg)
            if data is None:
                errflag = 1
                err.extend(EXPAND_CANTOPEN)
                err.extend(arg)
                err.append(CR)
                continue
            col = expand_process(data, stops, col, out)
    return errflag, bytes(out), bytes(err)


MODELS = {
    "comm": comm_model,
    "tr": tr_model,
    "join": join_model,
    "expand": expand_model,
}


# ---------------------------------------------------------------------------
# guest runner / checks
# ---------------------------------------------------------------------------
class Guest:
    def __init__(self, harness, bindir, tmp):
        self.harness = harness
        self.bindir = Path(bindir)
        self.tmp = Path(tmp)
        self.n = 0
        self.checks = 0

    def run(self, tool, args, files=None, stdin=b"", max_cycles=DEFAULT_CYCLES,
            allow_timeout=False):
        self.n += 1
        d = self.tmp / ("c%d" % self.n)
        d.mkdir()
        inp = d / "in"
        out = d / "out"
        err = d / "err"
        if isinstance(stdin, str):
            stdin = stdin.encode("latin1")
        inp.write_bytes(stdin)
        cmd = [self.harness, self.bindir / tool, inp, out, err,
               str(max_cycles)]
        for a in [tool] + list(args):
            cmd += [b"--arg", guest_arg_bytes(a)]
        for name, data in (files or {}).items():
            p = d / ("r_" + str(name))
            p.write_bytes(data)
            cmd += [b"--rfile", (str(name) + "=" + str(p)).encode()]
        bcmd = [c if isinstance(c, bytes) else os.fsencode(str(c))
                for c in cmd]
        try:
            r = subprocess.run(bcmd, capture_output=True, timeout=120)
        except subprocess.TimeoutExpired:
            raise AssertionError("%s %r: host subprocess timed out" %
                                 (tool, args))
        if b"unimplemented syscall" in r.stderr:
            raise AssertionError("%s %r: unimplemented syscall stderr=%r" %
                                 (tool, args, r.stderr[:400]))
        if r.returncode == 125:
            raise AssertionError("%s %r: harness failure rc=125 stderr=%r" %
                                 (tool, args, r.stderr[:400]))
        if r.returncode == 124 and not allow_timeout:
            raise AssertionError("%s %r: guest cycle timeout (124) stderr=%r" %
                                 (tool, args, r.stderr[-200:]))
        ob = out.read_bytes() if out.exists() else b""
        eb = err.read_bytes() if err.exists() else b""
        self.checks += 1
        return r.returncode, ob, eb


CASES = []
class XFail(Exception):
    pass


def case(name, tool):
    def deco(fn):
        CASES.append((name, tool, fn))
        return fn
    return deco


def eq(what, got, want):
    if got != want:
        raise AssertionError("%s mismatch:\n got =%r\n want=%r" %
                             (what, got, want))


def verify(g, tool, args, stdin=b"", files=None, want=None, model=True):
    files = files or {}
    rc, out, err = g.run(tool, args, files=files, stdin=stdin)
    if want is None:
        want = MODELS[tool](args, files, stdin)
    wrc, wout, werr = want
    eq("rc %s %r" % (tool, args), rc, wrc)
    eq("stdout %s %r" % (tool, args), out, wout)
    eq("stderr %s %r" % (tool, args), err, werr)


def verify_contract_xfail(g, tool, args, contract, gap, **kw):
    """PASS if the contract holds; XFAIL if the observed pinned gap holds;
    otherwise FAIL.  gap is either the exact (rc, out, err) tuple or a
    predicate over (rc, out, err) for looping hangs whose partial stdout
    keeps growing."""
    rc, out, err = g.run(tool, args, allow_timeout=True, **kw)
    got = (rc, out, err)
    if got == contract:
        return
    if (gap(got) if callable(gap) else got == gap):
        raise XFail("pinned gap observed: rc=%r out[:24]=%r out_len=%d "
                    "err=%r" % (rc, out[:24], len(out), err))
    raise AssertionError(
        "neither contract nor pinned gap:\n"
        " got     =%r\n contract=%r\n gap     =%r" % (got, contract, gap))


# ---------------------------------------------------------------------------
# comm cases
# ---------------------------------------------------------------------------
COMM_F1 = hb("alpha") + b"\x8d" + hb("beta") + b"\x8d" + hb("only1") + b"\x8d"
COMM_F2 = hb("alpha") + b"\x8d" + hb("beta") + b"\x8d" + hb("only2") + b"\x8d"


@case("comm_help_and_help_stops_at_operand", "comm")
def _(g):
    want = (0, hi("usage: comm [-123] file1 file2"), b"")
    verify(g, "comm", ["-h"], want=want)
    verify(g, "comm", ["--help"], want=want)
    verify(g, "comm", ["-12", "--help"], want=want)
    # cli_help stops at the first operand: --help after f1 is not help.
    usage = (1, b"", hi("usage: comm [-123] file1 file2"))
    verify(g, "comm", ["f1", "--help"], files={"f1": COMM_F1}, want=usage)


@case("comm_usage_errors", "comm")
def _(g):
    usage = (1, b"", hi("usage: comm [-123] file1 file2"))
    for args in ([], ["f1"], ["f1", "f2", "f3"], ["--"], ["-x"], ["-4"],
                 ["-1", "-"], ["-1x", "f1", "f2"], ["-", "-", "-"]):
        verify(g, "comm", args, files={"f1": COMM_F1, "f2": COMM_F2},
               stdin=b"", want=usage)


@case("comm_basic_three_columns", "comm")
def _(g):
    want = (0, hi("only1") + hi("only2"), b"")
    # default: only1 prints col1 (no tab), only2 prints col2 (tab+line)
    verify(g, "comm", ["f1", "f2"], files={"f1": COMM_F1, "f2": COMM_F2})
    # normal sorted example with common line (col3 tab-tab)
    f1 = b"a\nb\nd\n"
    f2 = b"a\nc\nb\n"
    # comm expects sorted input; unsorted still merges deterministically
    verify(g, "comm", ["f1", "f2"], files={"f1": f1, "f2": f2})
    verify(g, "comm", ["f1", "f2"], files={"f1": b"a\nb\n", "f2": b"b\na\n"})


@case("comm_column_flag_combinations", "comm")
def _(g):
    f1 = b"a\nb\nd\n"
    f2 = b"a\nc\nb\n"
    for flags in (["-1"], ["-2"], ["-3"], ["-12"], ["-13"], ["-23"],
                  ["-123"], ["-1", "-2", "-3"], ["-3", "-3"], ["-21"]):
        verify(g, "comm", flags + ["f1", "f2"],
               files={"f1": f1, "f2": f2})
    # option after operands is still parsed by comm's own argv loop
    verify(g, "comm", ["f1", "-2", "f2"], files={"f1": f1, "f2": f2})


@case("comm_lf_cr_crlf_mixed", "comm")
def _(g):
    # comm decodes bit 7 off and maps both $0D/$8D to LF; $0A is already LF,
    # so CRLF becomes two newlines (an extra blank line).
    verify(g, "comm", ["f1", "f2"],
           files={"f1": b"a\r\nb\nc\r\n", "f2": b"a\nb\r\nc\n"})
    verify(g, "comm", ["f1", "f2"],
           files={"f1": hb("x") + b"\x8d" + hb("y") + b"\x0d",
                  "f2": hb("x") + b"\x0d" + hb("y") + b"\x8d"})
    # explicit simple LF/CR/CRLF case: all normalize to LF; CRLF blank line
    got = g.run("comm", ["f1", "f2"],
                files={"f1": b"a\nb\r\nc\r", "f2": b"a\nb\nc\n"})
    # f1 lines: "a\n", "b\n", "\n", "c\n"; f2: "a\n","b\n","c\n"
    # common: a, b; f1 only: "\n"; common: c
    want_out = text_encode(b"\t\ta\n\t\tb\n\n\t\tc\n")
    eq("crlf model", comm_model(["f1", "f2"],
                                {"f1": b"a\nb\r\nc\r",
                                 "f2": b"a\nb\nc\n"}, b""),
       (0, want_out, b""))
    eq("crlf bytes", got, (0, want_out, b""))


@case("comm_blank_unterminated_prefix", "comm")
def _(g):
    cases = [
        (b"", b""),
        (b"\n", b"\n"),
        (b"\n\n", b"\n"),
        (b"a", b"a\n"),
        (b"a\n", b"a"),
        (b"a", b"a"),
        (b"a\nb", b"a\nb\n"),
        (b"\n\na\n", b"\na\n"),
    ]
    for a, b in cases:
        verify(g, "comm", ["f1", "f2"], files={"f1": a, "f2": b})
        verify(g, "comm", ["f1", "f2"], files={"f1": b, "f2": a})


@case("comm_stdin_dash", "comm")
def _(g):
    f2 = b"a\nb\nc\n"
    verify(g, "comm", ["-", "f2"], stdin=b"a\nb\nd\n",
           files={"f2": f2})
    verify(g, "comm", ["f1", "-"], stdin=b"a\nc\nd\n",
           files={"f1": b"a\nb\nc\n"})
    verify(g, "comm", ["-1", "-", "f2"], stdin=b"a\nb\n",
           files={"f2": b"a\nb\n"})
    # both '-' share fd 0: reader0's initial read drains the small stdin,
    # reader1 sees EOF, so both lines are side-1 only (column 1).
    verify(g, "comm", ["-", "-"], stdin=b"a\nb\n",
           want=(0, hi("a") + hi("b"), b""))
    verify(g, "comm", ["-2", "-", "-"], stdin=b"a\nb\n",
           want=(0, hi("a") + hi("b"), b""))


@case("comm_missing_file_errors", "comm")
def _(g):
    err = lambda p: (1, b"", hi("comm: fopen " + p +
                               ": No such file or directory"))
    verify(g, "comm", ["nope", "f2"], files={"f2": COMM_F2},
           want=err("nope"))
    verify(g, "comm", ["f1", "nope"], files={"f1": COMM_F1},
           want=err("nope"))
    verify(g, "comm", ["nope1", "nope2"], want=err("nope1"))
    verify(g, "comm", ["f1", "nope2"], files={"f1": COMM_F1},
           want=err("nope2"))
    # empty path maps to ENOENT too
    verify(g, "comm", ["", "f2"], files={"f2": COMM_F2},
           want=(1, b"", hi("comm: fopen : No such file or directory")))
    # path spelling is echoed verbatim
    verify(g, "comm", ["/sub/NOPE", "f2"], files={"f2": COMM_F2},
           want=(1, b"", hi("comm: fopen /sub/NOPE: No such file or directory")))


@case("comm_long_lines_and_many_records", "comm")
def _(g):
    # 5000-byte line crosses the 4096-byte block boundary; no truncation.
    l1 = b"a" * 5000
    l2 = b"a" * 5000
    verify(g, "comm", ["f1", "f2"],
           files={"f1": l1 + b"\n", "f2": l2 + b"\n"},
           want=(0, text_encode(b"\t\t" + l1 + b"\n"), b""))
    # 6000-byte differing lines force output >512 obuf flushes
    verify(g, "comm", ["f1", "f2"],
           files={"f1": b"b" * 6000 + b"\n", "f2": b"c" * 6000 + b"\n"})
    # 700 lines: output flush boundary across many lines
    f1 = b"".join(b"L%04d\n" % i for i in range(700))
    f2 = b"".join(b"L%04d\n" % i for i in range(0, 700, 2))
    verify(g, "comm", ["f1", "f2"], files={"f1": f1, "f2": f2})
    verify(g, "comm", ["-1", "f1", "f2"], files={"f1": f1, "f2": f2})


@case("comm_highbit_and_binary_masking", "comm")
def _(g):
    # masked bytes: 0x00..0xFF folded to 7 bits; CR/CRLF/LF all newline;
    # NUL and controls are data and output high-bit.
    f1 = bytes(range(256)) + b"\x8d\x0a\x0d"
    f2 = bytes(range(255, -1, -8)) + b"\x0a"
    verify(g, "comm", ["f1", "f2"], files={"f1": f1, "f2": f2})
    # CR exactly at 4096-byte block boundary (chunk decode is per byte)
    filler = b"x" * 4095
    verify(g, "comm", ["f1", "f2"],
           files={"f1": filler + b"\rA\n", "f2": filler + b"\rB\n"})
    verify(g, "comm", ["f1", "f2"],
           files={"f1": b"a\r\nb\r\n", "f2": b"a\n\nb\n"})


# ---------------------------------------------------------------------------
# tr cases
# ---------------------------------------------------------------------------
@case("tr_help_and_help_scope", "tr")
def _(g):
    want = (0, text_encode(TR_USAGE_TEXT.encode()), b"")
    verify(g, "tr", ["-h"], want=want)
    verify(g, "tr", ["--help"], want=want)
    verify(g, "tr", ["-d", "--help"], want=want)
    # cli_help stops at -- and at the first operand
    verify(g, "tr", ["--", "--help"],
           want=(1, b"", TR_USAGE_ERR))
    # a, --help are two ordinary operands: map 'a' to '-' (first set2 char)
    verify(g, "tr", ["a", "--help"], stdin=b"a\n",
           want=(0, b"\xad\x8d", b""))
    verify(g, "tr", ["a", "--help", "b"],
           want=(1, b"", text_encode(b"tr: extra operand 'b'\n")))


@case("tr_usage_and_operand_errors", "tr")
def _(g):
    for args in ([], ["-s"], ["-d"], ["-d", "a", "b"], ["-ds"],
                 ["-d", "-s", "a"], ["-t", "a"]):
        verify(g, "tr", args, want=(1, b"", TR_USAGE_ERR))
    for args, ch in ((["-x", "a", "b"], "x"),
                     (["-dx", "a"], "x"),
                     (["-Cq", "a", "b"], "q"),
                     (["--complementx", "a", "b"], "-")):
        msg = (b"tr: invalid option -- " + ch.encode() + b"\n" +
               TR_USAGE_TEXT.encode())
        verify(g, "tr", args, want=(1, b"", text_encode(msg)))
    # '-' is an operand, not an option, so tr '-' a b has 3 operands.
    verify(g, "tr", ["-", "a", "b"],
           want=(1, b"", text_encode(b"tr: extra operand 'b'\n")))
    for args in (["a", "b", "c"], ["-t", "a", "b", "c"],
                 ["-ds", "a", "b", "c"],
                 ["--delete", "a", "b", "c"],
                 ["--", "a", "b", "c"]):
        verify(g, "tr", args,
               want=(1, b"", text_encode(b"tr: extra operand 'c'\n")))


@case("tr_translate_and_text_decode", "tr")
def _(g):
    # LF/CR/CRLF/high-bit input decode; output always high-bit with $8D.
    verify(g, "tr", ["a-z", "A-Z"],
           stdin=b"abc\x0ddef\x8dghi\njkl\r\nxyz")
    verify(g, "tr", ["a-z", "A-Z"],
           stdin=b"abc\x8d\x0adef\r\n\x00\x7f\x80\xff")
    # Input decode clears bit 7 BEFORE set mapping: 0xC1 -> 'A', 0xE1 -> 'a'.
    verify(g, "tr", ["a", "b"], stdin=b"aA\xc1\xe1\n",
           want=(0, hb("bAAb") + b"\x8d", b""))
    # basic explicit expected
    verify(g, "tr", ["abc", "xyz"], stdin=b"aabbcc\n",
           want=(0, hi("xxyyzz"), b""))
    # no mapping when set1 charset absent still decodes/re-encodes
    verify(g, "tr", ["Q", "Z"], stdin=b"abc\r\n",
           want=(0, hb("abc") + b"\x8d\x8d", b""))


@case("tr_delete_squeeze_combinations", "tr")
def _(g):
    verify(g, "tr", ["-d", "aeiou"], stdin=b"the quick brown fox\n")
    verify(g, "tr", ["--delete", "aeiou"], stdin=b"the quick brown fox\n")
    verify(g, "tr", ["-s", "a"], stdin=b"baaaabbbaaa\n")
    verify(g, "tr", ["--squeeze-repeats", " "], stdin=b"a   b  c\n")
    verify(g, "tr", ["-ds", "a", "b"], stdin=b"aaabbbbaacccb\n")
    verify(g, "tr", ["-d", "-s", "x", "y"], stdin=b"xxxyyyxy\n")
    verify(g, "tr", ["-c", "-d", "a-z"], stdin=b"abc123xyz\n")
    verify(g, "tr", ["-cd", "a-z"], stdin=b"abc123xyz\n")
    verify(g, "tr", ["-cs", "a"], stdin=b"aaabbbccc\n")
    verify(g, "tr", ["-c", "-s", "a"], stdin=b"aaabbbccc\n")
    verify(g, "tr", ["-s", "a", "b"], stdin=b"abbaaabbb\n")
    verify(g, "tr", ["-s", "a-z", "0-9"], stdin=b"aa11bb22\n")
    # squeeze runs of translated output chars in set2
    verify(g, "tr", ["-s", "abc", "xxx"], stdin=b"aabbccx\n")
    verify(g, "tr", ["-ds", "x", "a"], stdin=b"aaaxxaaaxa\n")


@case("tr_complement_and_truncate", "tr")
def _(g):
    verify(g, "tr", ["-c", "a-z", "0-9"], stdin=b"abcXYZ123\n")
    verify(g, "tr", ["-C", "a-z", "0-9"], stdin=b"abcXYZ123\n")
    verify(g, "tr", ["--complement", "a-z", "0-9"], stdin=b"abcXYZ123\n")
    verify(g, "tr", ["-t", "abc", "XY"], stdin=b"abcd\n")
    verify(g, "tr", ["--truncate-set1", "abc", "XY"], stdin=b"abcd\n")
    verify(g, "tr", ["abc", "XY"], stdin=b"abcd\n")
    verify(g, "tr", ["-tc", "a-z", "0"], stdin=b"abcA0\x01\n")
    verify(g, "tr", ["-ct", "a-z", "0"], stdin=b"abcA0\x01\n")
    verify(g, "tr", ["-t", "", ""], stdin=b"abc\x8d\x0a")
    verify(g, "tr", ["-t", "a", ""], stdin=b"abc\n")


@case("tr_duplicates_last_pairing_and_expansion_order", "tr")
def _(g):
    verify(g, "tr", ["abca", "1234"], stdin=b"abc\n")
    verify(g, "tr", ["aabb", "XYZW"], stdin=b"ab\n")
    verify(g, "tr", ["a-z", "b-z"], stdin=b"abcxyz\n")
    # expansion order for duplicated class entries
    verify(g, "tr", ["[:lower:]", "[:upper:]"], stdin=b"Hello, World!\n")
    verify(g, "tr", ["[:digit:]", "abcdefghij"], stdin=b"0123456789\n")
    verify(g, "tr", ["[:alpha:]", "*"], stdin=b"aZ9!\n")


@case("tr_classes", "tr")
def _(g):
    checks = [
        ("[:alnum:]", "x"),
        ("[:alpha:]", "x"),
        ("[:blank:]", "_"),
        ("[:cntrl:]", "x"),
        ("[:digit:]", "d"),
        ("[:graph:]", "x"),
        ("[:lower:]", "x"),
        ("[:print:]", "x"),
        ("[:punct:]", "x"),
        ("[:space:]", "_"),
        ("[:upper:]", "x"),
        ("[:xdigit:]", "x"),
    ]
    data = bytes(range(128))
    for cls, repl in checks:
        verify(g, "tr", [cls, repl], stdin=data)
    for bad in ("[::]", "[:nope:]", "[:ALPHA:]"):
        verify(g, "tr", [bad, "x"], stdin=b"abc\n",
               want=(1, b"", text_encode(
                   b"tr: invalid character class\n")))
    # malformed class header with no closing ':]' is literal text
    verify(g, "tr", ["[:lower:junk]", "x"], stdin=b"abcdef:[]\n")
    # [=c=] equivalence singleton; malformed falls back to literal
    verify(g, "tr", ["[=a=]", "Z"], stdin=b"ab\n")
    verify(g, "tr", ["[=ab=]", "Z"], stdin=b"ab[=]\n")


@case("tr_ranges_escapes_octal", "tr")
def _(g):
    verify(g, "tr", ["a-z", "A-Z"], stdin=b"hello-123\n")
    verify(g, "tr", ["\\141-\\143", "XYZ"], stdin=b"abcd\n")
    verify(g, "tr", ["\\a\\b\\f\\n\\r\\t\\v\\\\", "!"], stdin=b"a\n")
    verify(g, "tr", ["\\000-\\007", "x"], stdin=b"a\x01b\n")
    verify(g, "tr", ["\\101", "Z"], stdin=b"ABC\n")
    verify(g, "tr", ["\\12", "Z"], stdin=b"a\nb\n")
    verify(g, "tr", ["a-", "X"], stdin=b"a-.\n")
    verify(g, "tr", ["-a", "X"], stdin=b"a-.\n")
    verify(g, "tr", ["\\q", "X"], stdin=b"qabc\n")
    verify(g, "tr", ["x\\", "X"], stdin=b"x\\\n")
    verify(g, "tr", ["\\", "X"], stdin=b"\\abc\n")
    verify(g, "tr", ["a-\\143", "X"], stdin=b"abcd\n")
    verify(g, "tr", ["z-a", "X"], stdin=b"a\n",
           want=(1, b"", text_encode(
               b"tr: range-endpoints of 'z-a' are in reverse collating "
               b"sequence order\n")))
    verify(g, "tr", ["\\172-\\141", "X"], stdin=b"a\n",
           want=(1, b"", text_encode(
               b"tr: range-endpoints of 'z-a' are in reverse collating "
               b"sequence order\n")))


@case("tr_repeat_constructs", "tr")
def _(g):
    verify(g, "tr", ["a", "[b*3]"], stdin=b"aa\n")
    verify(g, "tr", ["abc", "[x*2]y"], stdin=b"abc\n")
    verify(g, "tr", ["a", "[b*0]c"], stdin=b"a\n")
    verify(g, "tr", ["ab", "x[b*]"], stdin=b"ab\n")
    verify(g, "tr", ["abc", "[x*100]"], stdin=b"abc\n")
    verify(g, "tr", ["abc", "[x*2000]"], stdin=b"abc\n")
    verify(g, "tr", ["[a*3]", "XYZ"], stdin=b"a\n")
    verify(g, "tr", ["[a*]", "X"], stdin=b"a\n",
           want=(1, b"", text_encode(
               b"tr: the [c*] repeat construct may not appear in "
               b"string1\n")))
    verify(g, "tr", ["[a*3", "X"], stdin=b"[a*3\n")
    verify(g, "tr", ["[a*x]", "X"], stdin=b"[a*x]\n")
    verify(g, "tr", ["-s", "[a*3]"], stdin=b"aaaa\n")


@case("tr_empty_sets_and_set2_rule", "tr")
def _(g):
    msg = text_encode(
        b"tr: when not truncating set1, string2 must be non-empty\n")
    verify(g, "tr", ["", ""], stdin=b"abc\n", want=(1, b"", msg))
    verify(g, "tr", ["a", ""], stdin=b"abc\n", want=(1, b"", msg))
    verify(g, "tr", ["a", "[b*0]"], stdin=b"abc\n", want=(1, b"", msg))
    verify(g, "tr", ["-t", "a", ""], stdin=b"abc\n")
    verify(g, "tr", ["-t", "", ""], stdin=b"abc\n")
    verify(g, "tr", ["-s", ""], stdin=b"abc\n")
    verify(g, "tr", ["-d", ""], stdin=b"abc\n")


@case("tr_long_stream_fused_and_general", "tr")
def _(g):
    data = bytes((i * 37 + 11) & 0x7F for i in range(5000))
    verify(g, "tr", ["a-z", "A-Z"], stdin=data)       # fused fast path
    verify(g, "tr", ["-t", "a-z", "A-Z"], stdin=data)  # fused + -t
    verify(g, "tr", ["-s", "a-z", "A-Z"], stdin=data)  # general -s
    verify(g, "tr", ["-d", "a-z"], stdin=data)        # general -d
    verify(g, "tr", ["-c", "a-z", "0-9"], stdin=data)
    # exact 1024-byte and 1025-byte input chunks around ibuf
    for n in (255, 256, 1023, 1024, 1025, 2048, 4096):
        blob = (b"a" * (n // 2) + b"B" * (n - n // 2))
        verify(g, "tr", ["aB", "XY"], stdin=blob)
        verify(g, "tr", ["-s", "a", "X"], stdin=blob)


@case("tr_option_parsing_long_short_ddash", "tr")
def _(g):
    verify(g, "tr", ["--delete", "--squeeze-repeats", "a", "b"],
           stdin=b"aaabbb\n")
    verify(g, "tr", ["-cCd", "a"], stdin=b"abc123\n")
    verify(g, "tr", ["-Cts", "a", "b"], stdin=b"aaabbb\n")
    verify(g, "tr", ["-sC", "a"], stdin=b"aaabbb\n")
    verify(g, "tr", ["-", "-", "X"], stdin=b"-\n")
    verify(g, "tr", ["--", "-d", "X"], stdin=b"-d\n")
    verify(g, "tr", ["--", "-a", "-b"], stdin=b"-aab-\n")
    verify(g, "tr", ["-d", "--", "-a"], stdin=b"-aab-\n")
    # After the first operand, --squeeze-repeats is just a second operand;
    # with -d that is the wrong operand count -> usage banner.
    verify(g, "tr", ["--delete", "a", "--squeeze-repeats"],
           want=(1, b"", TR_USAGE_ERR))
    verify(g, "tr", ["--delete", "a", "b", "--squeeze-repeats"],
           want=(1, b"", text_encode(
               b"tr: extra operand '--squeeze-repeats'\n")))


@case("tr_range_end_ff_hangs_xfail", "tr")
def _(g):
    # Shipped parse_set: `for (; c <= end; c++)` with unsigned char end=0xFF
    # wraps c to 0 forever.  Contract (if fixed) maps all 256 bytes 0..255 to
    # 'X' (set2 last repeat), so "abc\n" becomes XXXX (no LF left to CR-map).
    contract = (0, b"\xd8" * 4, b"")
    gap = (124, b"", b"")
    verify_contract_xfail(
        g, "tr", ["\\000-\\377", "X"], stdin=b"abc\n",
        contract=contract, gap=gap, max_cycles=HANG_CYCLES)


# ---------------------------------------------------------------------------
# join cases
# ---------------------------------------------------------------------------
J1_2F = hb("1 a") + b"\x8d" + hb("2 b") + b"\x8d"
J2_2F = hb("1 X") + b"\x8d" + hb("3 Y") + b"\x8d"
J1_3F = hb("1 a b") + b"\x8d" + hb("2 c d") + b"\x8d"
J2_3F = hb("1 X Y") + b"\x8d" + hb("3 Z W") + b"\x8d"


@case("join_usage_errors", "join")
def _(g):
    u = (2, b"", JOIN_USAGE)
    for args in ([], ["f1"], ["f1", "f2", "f3"], ["-h"], ["--help"],
                 ["-x", "f1", "f2"], ["-a"], ["-a", "0", "f1", "f2"],
                 ["-a", "3", "f1", "f2"], ["-a", "1x", "f1", "f2"],
                 ["-a", "+1", "f1", "f2"], ["-v", "0", "f1", "f2"],
                 ["-v", "3", "f1", "f2"], ["-v", "1x", "f1", "f2"],
                 ["-e"], ["-o"], ["-o", "", "f1", "f2"],
                 ["-o", ",", "f1", "f2"], ["-o", "0,", "f1", "f2"],
                 ["-o", "3.1", "f1", "f2"], ["-o", "1.", "f1", "f2"],
                 ["-o", "1.10", "f1", "f2"], ["-o", "1.2x", "f1", "f2"],
                 ["-o", "a", "f1", "f2"], ["-t"], ["-t", "", "f1", "f2"],
                 ["-1"], ["-2"], ["-1", "1x", "f1", "f2"],
                 ["-2", "-1", "f1", "f2"], ["f1", "-a", "1"]):
        verify(g, "join", args, files={"f1": J1_2F, "f2": J2_2F}, want=u)
    # 16-bit decimal accumulation wraps; 65537 becomes 1 (not a usage error)
    verify(g, "join", ["-a", "65537", "-o", "0", "f1", "f2"],
           files={"f1": J1_2F, "f2": J2_2F})


@case("join_default_two_fields_highbit", "join")
def _(g):
    # paired record: join field, side1 extra, side2 extra; separators $A0.
    verify(g, "join", ["f1", "f2"], files={"f1": J1_2F, "f2": J2_2F},
           want=(0, hb("1 a X") + b"\x8d", b""))
    verify(g, "join", ["-a1", "-a2", "f1", "f2"],
           files={"f1": J1_2F, "f2": J2_2F})
    verify(g, "join", ["-a1", "f1", "f2"], files={"f1": J1_2F, "f2": J2_2F})
    verify(g, "join", ["-a2", "f1", "f2"], files={"f1": J1_2F, "f2": J2_2F})
    # single-field records (no PREXTRA calls)
    f1 = hb("a") + b"\x8d" + hb("b") + b"\x8d"
    f2 = hb("a") + b"\x8d" + hb("c") + b"\x8d"
    verify(g, "join", ["f1", "f2"], files={"f1": f1, "f2": f2},
           want=(0, hb("a") + b"\x8d", b""))
    verify(g, "join", ["-v1", "f1", "f2"], files={"f1": f1, "f2": f2},
           want=(0, hb("b") + b"\x8d", b""))
    verify(g, "join", ["-v2", "f1", "f2"], files={"f1": f1, "f2": f2},
           want=(0, hb("c") + b"\x8d", b""))


@case("join_default_two_fields_lowbit", "join")
def _(g):
    # low-bit fields stay low-bit; separator is $A0, terminator $8D.
    f1 = b"1 a\x8d2 b\x8d"
    f2 = b"1 X\x8d3 Y\x8d"
    verify(g, "join", ["-a2", "f1", "f2"], files={"f1": f1, "f2": f2},
           want=(0, b"1\xa0a\xa0X\x8d3\xa0Y\x8d", b""))
    verify(g, "join", ["-a1", "-a2", "f1", "f2"],
           files={"f1": f1, "f2": f2})
    # low-bit CR (0x0D) terminates input lines; output CR is always $8D.
    f1c = b"1 a\x0d2 b\x0d"
    f2c = b"1 X\x0d3 Y\x0d"
    verify(g, "join", ["-a2", "f1", "f2"], files={"f1": f1c, "f2": f2c},
           want=(0, b"1\xa0a\xa0X\x8d3\xa0Y\x8d", b""))


@case("join_default_jf2_two_fields", "join")
def _(g):
    # -1 2 -2 2 on two-field records: join field is field2, other is field1.
    f1 = hb("a 1") + b"\x8d" + hb("b 2") + b"\x8d"
    f2 = hb("X 1") + b"\x8d" + hb("Y 3") + b"\x8d"
    verify(g, "join", ["-1", "2", "-2", "2", "-a2", "f1", "f2"],
           files={"f1": f1, "f2": f2},
           want=(0, hb("1 a X") + b"\x8d" + hb("3 Y") + b"\x8d", b""))
    verify(g, "join", ["-12", "-22", "-a2", "f1", "f2"],
           files={"f1": f1, "f2": f2})


@case("join_default_blank_runs_and_tabs", "join")
def _(g):
    # default separators: $A0, $89, $20, $09; leading/runs collapse.
    f1 = (b"\xa0\x20" + hb("1") + b"\x89\xa0" + hb("a") + b"\x8d" +
          hb("2") + b"  \x89" + hb("b") + b"\x8d")
    f2 = (hb("1") + b"\xa0" + hb("X") + b"\x8d" +
          hb("2") + b"\x89" + hb("Y") + b"\x8d")
    verify(g, "join", ["f1", "f2"], files={"f1": f1, "f2": f2},
           want=(0, hb("1 a X") + b"\x8d" + hb("2 b Y") + b"\x8d", b""))
    # trailing blanks produce no extra field
    f1 = hb("1 a") + b"\xa0\x89" + b"\x8d"
    f2 = hb("1 X") + b"   \x8d"
    verify(g, "join", ["f1", "f2"], files={"f1": f1, "f2": f2},
           want=(0, hb("1 a X") + b"\x8d", b""))


@case("join_t_mode_default_two_fields", "join")
def _(g):
    # -t applies to both sides and output; empty counted fields; matching
    # masks file polarity while field bytes stay raw.
    f1 = hb("1,a") + b"\x8d" + hb("2,") + b"\x8d"
    f2 = hb("1,X") + b"\x8d" + hb("2,Y") + b"\x8d"
    verify(g, "join", ["-t,", "f1", "f2"], files={"f1": f1, "f2": f2},
           want=(0, hb("1") + b"," + hb("a") + b"," + hb("X") + b"\x8d" +
                hb("2") + b",," + hb("Y") + b"\x8d", b""))
    # tab separator: acceptable as low or high bit in input, output low $09
    f1t = hb("1") + b"\x89" + hb("a") + b"\x8d"
    f2t = hb("1") + b"\x09" + hb("X") + b"\x8d"
    verify(g, "join", ["-t\t", "f1t", "f2t"],
           files={"f1t": f1t, "f2t": f2t},
           want=(0, hb("1") + b"\x09" + hb("a") + b"\x09" +
                hb("X") + b"\x8d", b""))
    # -t uses only the first character of its argument
    f1x = hb("1,a") + b"\x8d"
    f2x = hb("1,X") + b"\x8d"
    verify(g, "join", ["-t,extra", "f1x", "f2x"],
           files={"f1x": f1x, "f2x": f2x},
           want=(0, hb("1") + b"," + hb("a") + b"," + hb("X") +
                b"\x8d", b""))
    # -t empty counted fields through -o
    f1e = hb(",a,,b,") + b"\x8d"
    f2e = hb(",X,") + b"\x8d"
    verify(g, "join", ["-t,", "-o", "0,1.2,1.3,1.4,2.2,2.3,2.4",
                       "-e", "EMPTY", "f1e", "f2e"],
           files={"f1e": f1e, "f2e": f2e})


@case("join_o_selection_order_and_e", "join")
def _(g):
    verify(g, "join", ["-o", "0,2.2,1.2,2.1,1.1", "-a2", "f1", "f2"],
           files={"f1": J1_2F, "f2": J2_2F})
    verify(g, "join", ["-o", "1.2,2.2,0,0", "f1", "f2"],
           files={"f1": J1_2F, "f2": J2_2F})
    # Out-of-range/empty fields on PAIRED records go through PRF1BYIDX/
    # PRF2BYIDX, whose caller saves X across PREMPTY->PUTS; -e only here.
    # (Unpaired records with -e take the un-preserved direct PREMPTY
    # branch and loop forever -- pinned in
    # join_o_e_unpaired_absent_side_hangs_xfail below.)
    verify(g, "join", ["-o", "0,1.1,1.2,1.3,2.1,2.2,2.3",
                       "-e", "MISSING", "f1", "f2"],
           files={"f1": J1_2F, "f2": J2_2F})
    verify(g, "join", ["-o", "0,1.0,2.0,1.9", "-e", "E", "f1", "f2"],
           files={"f1": J1_2F, "f2": J2_2F})
    verify(g, "join", ["-o", "0,1.3,2.3", "-e", "", "f1", "f2"],
           files={"f1": J1_2F, "f2": J2_2F})
    # -e with spaces/punctuation/high-bit text, and 63-char maximum fit
    verify(g, "join", ["-o", "0,1.3,2.3", "-e", "no field", "f1", "f2"],
           files={"f1": J1_2F, "f2": J2_2F})
    long_e = "E" * 63
    verify(g, "join", ["-e", long_e, "-o", "0,1.3,2.3", "f1", "f2"],
           files={"f1": J1_2F, "f2": J2_2F})
    # -e without -o has no effect on default output
    verify(g, "join", ["-e", "MISSING", "-a2", "f1", "f2"],
           files={"f1": J1_2F, "f2": J2_2F})
    verify(g, "join", ["-e", "MISSING", "f1", "f2"],
           files={"f1": hb("1 ,") + b"\x8d",
                  "f2": hb("1 ,") + b"\x8d"})


@case("join_o_list_cap_and_duplicates", "join")
def _(g):
    # only the first 8 -o entries are kept; extras ignored, still parsed.
    verify(g, "join", ["-o", "0,0,0,0,0,0,0,0,0,0", "f1", "f2"],
           files={"f1": J1_2F, "f2": J2_2F})
    verify(g, "join", ["-o", "0,1.1,1.1,0,2.2,2.2,1.2,2.1", "f1", "f2"],
           files={"f1": J1_2F, "f2": J2_2F})
    # invalid token past the cap still fails OPARSE
    verify(g, "join", ["-o", "0,0,0,0,0,0,0,0,bad", "f1", "f2"],
           files={"f1": J1_2F, "f2": J2_2F}, want=(2, b"", JOIN_USAGE))


@case("join_a_v_semantics", "join")
def _(g):
    for flags in (["-a1"], ["-a2"], ["-a1", "-a2"], ["-v1"], ["-v2"],
                  ["-v1", "-v2"], ["-a1", "-v2"], ["-v1", "-a2"]):
        verify(g, "join", flags + ["f1", "f2"],
               files={"f1": J1_2F, "f2": J2_2F})
        # no -e: PREMPTY's absent-side path is just an rts and preserves X
        verify(g, "join", flags + ["-o", "0,1.1,1.2,2.1,2.2",
                                   "f1", "f2"],
               files={"f1": J1_2F, "f2": J2_2F})
    # both files empty / one empty
    verify(g, "join", ["-a1", "f1", "f2"],
           files={"f1": b"", "f2": b""}, want=(0, b"", b""))
    verify(g, "join", ["-a2", "f1", "f2"],
           files={"f1": b"", "f2": J2_2F},
           want=(0, hb("1 X") + b"\x8d" + hb("3 Y") + b"\x8d", b""))
    verify(g, "join", ["-a1", "f1", "f2"],
           files={"f1": J1_2F, "f2": b""},
           want=(0, hb("1 a") + b"\x8d" + hb("2 b") + b"\x8d", b""))


@case("join_attached_and_separated_options", "join")
def _(g):
    for opts in (["-a1", "-a2"], ["-a", "1", "-a", "2"],
                 ["-v1"], ["-v", "1"],
                 ["-eX"], ["-e", "X"],
                 ["-t,"], ["-t", ","],
                 ["-o0,1.2"], ["-o", "0,1.2"],
                 ["-12", "-22"], ["-1", "2", "-2", "2"]):
        f1 = J1_2F
        f2 = J2_2F
        if any(o.startswith("-1") or o == "-2" for o in opts):
            f1 = hb("a 1") + b"\x8d" + hb("b 2") + b"\x8d"
            f2 = hb("X 1") + b"\x8d" + hb("Y 3") + b"\x8d"
        if any(o.startswith("-t") for o in opts):
            f1 = hb("1,a") + b"\x8d" + hb("2,b") + b"\x8d"
            f2 = hb("1,X") + b"\x8d" + hb("3,Y") + b"\x8d"
        verify(g, "join", opts + ["f1", "f2"],
               files={"f1": f1, "f2": f2})
    # options after the first operand are operands -> wrong count -> usage
    verify(g, "join", ["f1", "-a", "1", "f2"],
           files={"f1": J1_2F, "f2": J2_2F}, want=(2, b"", JOIN_USAGE))
    verify(g, "join", ["--", "f1", "f2"],
           files={"f1": J1_2F, "f2": J2_2F})


@case("join_stdin_dash_operand", "join")
def _(g):
    verify(g, "join", ["-", "f2"], stdin=J1_2F,
           files={"f2": J2_2F})
    verify(g, "join", ["f1", "-"], stdin=J2_2F,
           files={"f1": J1_2F})
    verify(g, "join", ["-a2", "-o", "0,1.2,2.2", "f1", "-"],
           stdin=J2_2F, files={"f1": J1_2F})


@case("join_line_endings_lf_crlf", "join")
def _(g):
    # LF is data (not a terminator); CRLF leaves LF as the next line's first
    # byte; both low CR and high $8D terminate lines.
    f = b"a\r\nb\r\n"
    verify(g, "join", ["-o", "0", "f1", "f2"],
           files={"f1": f, "f2": f})
    f1 = b"a 1\nb 2\n"
    f2 = b"a X\n"
    verify(g, "join", ["-o", "0,1.1,1.2,1.3,2.1,2.2,2.3", "-a1", "f1", "f2"],
           files={"f1": f1, "f2": f2})
    # CR-only low-bit input terminates; output lines use high-bit $8D.
    verify(g, "join", ["-o", "0", "f1", "f2"],
           files={"f1": b"a\x0db\x0d", "f2": b"a\x8db\x8d"},
           want=(0, b"a\x8db\x8d", b""))
    # mixed $8D/$0D/high-bit text
    f1 = hb("x 1") + b"\x0d" + hb("y 2") + b"\x8d"
    f2 = hb("x A") + b"\x8d" + hb("y B") + b"\x0d"
    verify(g, "join", ["f1", "f2"], files={"f1": f1, "f2": f2})


@case("join_forced_255_line_split", "join")
def _(g):
    # GETLN forces a 255-byte line without consuming the following
    # terminator, so an exact 255-byte line followed by CR also yields an
    # empty line.  Use -o 0 + -a1 + empty file2 to bypass default PREXTRA.
    x = b"x" * 255
    verify(g, "join", ["-a1", "-o", "0", "f1", "f2"],
           files={"f1": x + b"\x8d", "f2": b""},
           want=(0, x + b"\x8d\x8d", b""))
    for n in (254, 255, 256, 300, 600):
        data = b"y" * n + b"\x8d"
        verify(g, "join", ["-a1", "-o", "0", "f1", "f2"],
               files={"f1": data, "f2": b""})
    # high-bit 300-byte line preserves every byte across split records
    data = hb("z" * 300) + b"\x8d" + hb("tail") + b"\x8d"
    verify(g, "join", ["-a1", "-o", "0", "f1", "f2"],
           files={"f1": data, "f2": b""})


@case("join_t_and_o_empty_blank_lines", "join")
def _(g):
    # blank lines have zero fields in default mode; -o 0 prints empty join
    # field + CR, with -e not applied to bare 0 (PRJF has no PREMPTY).
    f = b"\x8d\x8d"
    verify(g, "join", ["-o", "0", "f1", "f2"],
           files={"f1": f, "f2": f},
           want=(0, b"\x8d\x8d", b""))
    verify(g, "join", ["-o", "0,1.1,2.1", "-e", "E", "f1", "f2"],
           files={"f1": f, "f2": f})
    # whitespace-only line => zero default fields; -t makes empty fields
    ws = b"\xa0\x20\x8d"
    verify(g, "join", ["-o", "0,1.1,2.1", "-e", "E", "f1", "f2"],
           files={"f1": ws, "f2": ws})


@case("join_jf_field0_and_out_of_range", "join")
def _(g):
    # field number 0 / >12 resolve to empty join field (all lines compare
    # equal), with no -o and 2-field safe PREXTRA.
    f1 = hb("1 a") + b"\x8d" + hb("2 b") + b"\x8d"
    f2 = hb("X Y") + b"\x8d" + hb("P Q") + b"\x8d"
    verify(g, "join", ["-1", "0", "-2", "0", "-o",
                       "0,1.0,1.1,1.2,2.0,2.1,2.2",
                       "-e", "E", "f1", "f2"],
           files={"f1": f1, "f2": f2})
    verify(g, "join", ["-1", "9", "-2", "9", "-o",
                       "0,1.1,1.9,2.1,2.9",
                       "-a2", "-e", "E", "f1", "f2"],
           files={"f1": f1, "f2": f2})
    # 256 wraps to 0 in the single-byte ACCLO store
    verify(g, "join", ["-1", "257", "-2", "1", "-o", "0,1.1,1.2,2.1",
                       "f1", "f2"], files={"f1": f1, "f2": f2})


@case("join_polarity_and_t_masking", "join")
def _(g):
    # join-field comparison is raw bytes: high-bit vs low-bit differs.
    f1 = hb("a 1") + b"\x8d"
    f2 = b"a 1\x8d"
    verify(g, "join", ["-o", "0,1.1,2.1", "-a1", "-a2", "f1", "f2"],
           files={"f1": f1, "f2": f2})
    verify(g, "join", ["-o", "0,1.1,2.1", "-a1", "-a2", "f1", "f2"],
           files={"f1": f1, "f2": f2})
    # -t separator matching masks polarity, but field bytes remain raw.
    f1 = hb("a") + b"\xac" + hb("b") + b"\x8d"
    f2 = hb("a") + b"\x2c" + hb("c") + b"\x8d"
    verify(g, "join", ["-t,", "-o", "0,1.2,2.2", "f1", "f2"],
           files={"f1": f1, "f2": f2})
    verify(g, "join", ["-t,", "f1", "f2"],
           files={"f1": f1, "f2": f2})


@case("join_open_errors", "join")
def _(g):
    verify(g, "join", ["nope", "f2"], files={"f2": J2_2F},
           want=(1, b"", JOIN_CANTOPEN))
    verify(g, "join", ["f1", "nope"], files={"f1": J1_2F},
           want=(1, b"", JOIN_CANTOPEN))
    verify(g, "join", ["nope1", "nope2"], want=(1, b"", JOIN_CANTOPEN))
    verify(g, "join", ["", "f2"], files={"f2": J2_2F},
           want=(1, b"", JOIN_CANTOPEN))
    # directory and missing are indistinguishable in join's diagnostic
    verify(g, "join", ["f1", "adir"], files={"f1": J1_2F},
           want=(1, b"", JOIN_CANTOPEN))


@case("join_default_over_two_fields_hangs_xfail", "join")
def _(g):
    # Shipped joinout.s: PREXTRA1/2 do not save X across RAWFLD1/2, and
    # PRSLICE sets X=PSFD(1) before returning.  With >2 fields the loop's
    # `inx` keeps landing back on 2, so the default output path never
    # terminates.  Contract (<=2-field-equivalent fixed behavior): one
    # joined record "1 a b X Y\r".
    contract = (0, hb("1 a b X Y") + b"\x8d", b"")
    gap = (124, b"", b"")
    verify_contract_xfail(
        g, "join", ["f1", "f2"], files={"f1": J1_3F, "f2": J2_3F},
        contract=contract, gap=gap, max_cycles=HANG_CYCLES)


@case("join_o_e_unpaired_absent_side_hangs_xfail", "join")
def _(g):
    # Shipped joinout.s VIAOLIST :s1/:s2 call PREMPTY directly (no phx)
    # when CURSIDE makes the whole side absent.  With -e set, PREMPTY
    # tail-jumps to PUTS, which clobbers X; the following inx lands on 1
    # instead of the next output column, so the record loops forever
    # (without -e, :rt rts leaves X intact and the same call exits 0).
    f1 = hb("2 b") + b"\x8d"
    f2 = b""
    contract = (0, hb("2") + b"\xa0" + hb("2") + b"\xa0" + hb("E") +
                b"\x8d", b"")
    prefix = hb("2") + b"\xa0" + hb("2") + b"\xa0" + hb("E") + b"\xa0"
    gap = lambda t: (t[0] == 124 and t[2] == b"" and
                     t[1].startswith(prefix))
    verify_contract_xfail(
        g, "join", ["-a1", "-o", "0,1.1,2.1", "-e", "E",
                     "f1", "f2"],
        files={"f1": f1, "f2": f2},
        contract=contract, gap=gap, max_cycles=HANG_CYCLES)


# ---------------------------------------------------------------------------
# expand cases
# ---------------------------------------------------------------------------
@case("expand_usage_errors", "expand")
def _(g):
    u = (2, b"", EXPAND_USAGE)
    for args in (["-h"], ["--help"], ["-x"], ["-t"], ["-t0"], ["-t121"],
                 ["-t-1"], ["-t,"], ["-t4,4"], ["-t8,4"], ["-t4x"],
                 ["-t", ""], ["-t", "4,,4"], ["-t", "1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17"],
                 ["-t4", "-t0"], ["-tt4"], ["-t4x,8"]):
        verify(g, "expand", args, stdin=b"", want=u)


@case("expand_default_stdin_explicit", "expand")
def _(g):
    # default stops every 8; LF/CR/CRLF are line ends (CRLF folds), tab -> $A0.
    verify(g, "expand", [], stdin=b"a\tb\r\nc\n",
           want=(0, b"a" + b"\xa0" * 7 + b"b\x8dc\x8d", b""))
    verify(g, "expand", [], stdin=b"\t\t\r",
           want=(0, b"\xa0" * 16 + b"\x8d", b""))
    verify(g, "expand", [], stdin=b"1234567\tX\r",
           want=(0, b"1234567\xa0X\x8d", b""))
    verify(g, "expand", [], stdin=b"",
           want=(0, b"", b""))


@case("expand_tab_polarity_backspace", "expand")
def _(g):
    # 0x89 tab at col0 -> 8 spaces, col8; 0x09 tab at col8 -> 8 more
    verify(g, "expand", [], stdin=b"\x89\x09",
           want=(0, b"\xa0" * 16, b""))
    verify(g, "expand", [], stdin=b"ab\x08\x88\t\r",
           want=(0, b"ab\x88\x88" + b"\xa0" * 8 + b"\x8d", b""))
    verify(g, "expand", [], stdin=b"\x88\x08\t\r",
           want=(0, b"\x88\x88" + b"\xa0" * 8 + b"\x8d", b""))
    verify(g, "expand", [], stdin=b"abc\t\x88\x08X\r")


@case("expand_t_periodic", "expand")
def _(g):
    verify(g, "expand", ["-t4"], stdin=b"a\tb\r",
           want=(0, b"a" + b"\xa0" * 3 + b"b\x8d", b""))
    verify(g, "expand", ["-t", "4"], stdin=b"a\tb\r",
           want=(0, b"a" + b"\xa0" * 3 + b"b\x8d", b""))
    verify(g, "expand", ["-t4"], stdin=b"abcd\tX\r",
           want=(0, b"abcd" + b"\xa0" * 4 + b"X\x8d", b""))
    verify(g, "expand", ["-t1"], stdin=b"a\tb\tc\r",
           want=(0, b"a\xa0b\xa0c\x8d", b""))
    verify(g, "expand", ["-t", "8", "-t", "3"], stdin=b"a\tb\r",
           want=(0, b"a\xa0\xa0b\x8d", b""))
    verify(g, "expand", ["-t3", "-t8"], stdin=b"a\tb\r",
           want=(0, b"a" + b"\xa0" * 7 + b"b\x8d", b""))
    verify(g, "expand", ["-t120"], stdin=b"a\tb\r")
    verify(g, "expand", ["-t259"], stdin=b"a\tb\r",
           want=(0, b"a\xa0\xa0b\x8d", b""))


@case("expand_t_list", "expand")
def _(g):
    verify(g, "expand", ["-t4,8"], stdin=b"a\tb\tc\tX\r",
           want=(0, b"a\xa0\xa0\xa0b\xa0\xa0\xa0c\xa0X\x8d", b""))
    verify(g, "expand", ["-t", "4,8"], stdin=b"a\tb\tc\tX\r")
    verify(g, "expand", ["-t", "4 8"], stdin=b"a\tb\tc\tX\r")
    verify(g, "expand", ["-t", ",4,,8,"], stdin=b"a\tb\r")
    verify(g, "expand", ["-t", "4,10"], stdin=b"\t\t\t\t\tX\r")
    verify(g, "expand", ["-t", "1,2,3"], stdin=b"a\tb\tc\tX\r")
    # jump over several stops with one tab: only to first stop > col
    verify(g, "expand", ["-t", "2,4,8"], stdin=b"a\tb\tc\tX\r")
    # backspace across explicit stops
    verify(g, "expand", ["-t", "4,8"], stdin=b"ab\t\x88\tX\r")


@case("expand_t_list_limits_and_16_stops", "expand")
def _(g):
    stops16 = ",".join(str(i) for i in range(1, 17))
    verify(g, "expand", ["-t", stops16], stdin=b"a\tb\r")
    verify(g, "expand", ["-t", stops16 + ",17"], stdin=b"a\r",
           want=(2, b"", EXPAND_USAGE))
    verify(g, "expand", ["-t", "1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16"],
           stdin=b"\t\tX\r")
    # Two-digit 26 is accepted (the TACC>=26 guard only fires when a third
    # digit follows); 257..259 wrap in the 8-bit multiply by 10 and are
    # accepted as 1..3.
    for good in ("26", "99", "100", "120", "257", "259"):
        verify(g, "expand", ["-t", good], stdin=b"a\tb\r")
    for bad in ("0", "121", "120,121", "260", "256", "255", "251"):
        verify(g, "expand", ["-t", bad], stdin=b"a\r",
               want=(2, b"", EXPAND_USAGE))


@case("expand_crlf_mixed_and_column", "expand")
def _(g):
    verify(g, "expand", [], stdin=b"a\r\nb\r\n",
           want=(0, b"a\x8db\x8d", b""))
    verify(g, "expand", [], stdin=b"abc\r\tX\r",
           want=(0, b"abc\x8d" + b"\xa0" * 8 + b"X\x8d", b""))
    verify(g, "expand", [], stdin=b"ab\t\r\tX\r",
           want=(0, b"ab" + b"\xa0" * 6 + b"\x8d" + b"\xa0" * 8 + b"X\x8d",
                b""))
    verify(g, "expand", ["-t4"], stdin=b"\x8d\x0d\x8d\x0d")


@case("expand_multiple_files_column_carry", "expand")
def _(g):
    # column state carries across operands (not reset per file)
    verify(g, "expand", ["f1", "f2"],
           files={"f1": b"ab", "f2": b"\tX\r"},
           want=(0, b"ab" + b"\xa0" * 6 + b"X\x8d", b""))
    verify(g, "expand", ["f1", "f2", "f3"],
           files={"f1": b"a\r", "f2": b"b\t", "f3": b"X\r"})
    # missing files are reported and skipped; status 1
    verify(g, "expand", ["f1", "missing", "f2"],
           files={"f1": b"a\t\r", "f2": b"b\r"},
           want=(1, b"a" + b"\xa0" * 7 + b"\x8d" + b"b\x8d",
                hb("expand: cannot open ") + hb("missing") + b"\x8d"))
    verify(g, "expand", ["missing1", "missing2"],
           want=(1, b"",
                hb("expand: cannot open missing1") + b"\x8d" +
                hb("expand: cannot open missing2") + b"\x8d"))
    # '-' is an operand filename, not stdin; empty operand echoed empty
    verify(g, "expand", ["-"], stdin=b"ignored",
           want=(1, b"", hb("expand: cannot open -") + b"\x8d"))
    verify(g, "expand", [""], stdin=b"",
           want=(1, b"", hb("expand: cannot open ") + b"\x8d"))


@case("expand_stdin_files_and_ddash", "expand")
def _(g):
    verify(g, "expand", ["--"], stdin=b"a\tb",
           want=(0, b"a" + b"\xa0" * 7 + b"b", b""))
    verify(g, "expand", ["-t4", "--"],
           stdin=b"a\tb", want=(0, b"a\xa0\xa0\xa0b", b""))
    # with operands stdin is not read
    verify(g, "expand", ["f1"], stdin=b"STDIN\x89",
           files={"f1": b"F\t\r"},
           want=(0, b"F" + b"\xa0" * 7 + b"\x8d", b""))
    verify(g, "expand", ["f1", "f2"], stdin=b"",
           files={"f1": b"", "f2": b""},
           want=(0, b"", b""))
    # -- stops option parsing, so -t is a filename here
    verify(g, "expand", ["--", "-t"], stdin=b"a",
           want=(1, b"", hb("expand: cannot open -t") + b"\x8d"))


@case("expand_long_lines_and_column_cap", "expand")
def _(g):
    # Long TOTAL input across many CR-terminated lines, each expanded line
    # kept under the 512-byte stdio stage size (the shipped stage-overflow
    # bug for >~1.6 KiB single lines is pinned XFAIL below).
    line = (b"a" * 100 + b"\t" + b"b" * 50 + b"\x08" + b"d" * 100 +
            b"\r")
    verify(g, "expand", [], stdin=line * 10)
    verify(g, "expand", [], stdin=(b"a" * 150 + b"\t" + b"b" * 40 +
                                   b"\r") * 30)
    # maximum safe single line: exactly 512 output bytes
    verify(g, "expand", [], stdin=b"q" * 511 + b"\r",
           want=(0, b"q" * 511 + b"\x8d", b""))
    # 250 chars + tab: COL saturates at 250; periodic 8 computes 256->0,
    # so the tab emits nothing and resets COL to 0 (shipped quirk).
    verify(g, "expand", [], stdin=b"a" * 250 + b"\tZ\r")
    # no CR at all: liba stdio line buffer still flushes on EXIT
    verify(g, "expand", [], stdin=b"x\t" * 40)
    verify(g, "expand", ["-t", "4,8"], stdin=b"z" * 300 + b"\t\tQ\r")
    # explicit tab at COL 250 with periodic 120 wraps NEWCOL to 104
    verify(g, "expand", ["-t", "120"], stdin=b"a" * 250 + b"\tB\r")


@case("expand_long_line_stage_overflow_xfail", "expand")
def _(g):
    # Shipped liba stdio line mode has no 512-byte buffer cap (it only
    # flushes on CR) and SIO_FLUSH copies the full 16-bit count from the
    # $D200 LC buffer into the 1024-byte SIO_STAGE, overflowing into liba
    # and program BSS.  On this shipped expand build a 2000-byte line
    # overwrites ERRFLAG with the last line byte ('a'=0x61=97), so a
    # successful run exits 97 even though the emitted bytes are intact.
    data = b"a" * 2000 + b"\r"
    out = b"a" * 2000 + b"\x8d"
    contract = (0, out, b"")
    gap = (97, out, b"")
    verify_contract_xfail(g, "expand", [], stdin=data,
                          contract=contract, gap=gap)


@case("expand_tab_after_cr_and_highbit", "expand")
def _(g):
    verify(g, "expand", [],
           stdin=hb("A\tB") + b"\x8d" + b"\x89C\x0d")
    verify(g, "expand", [], stdin=b"\xff\x80\x01\x7f\t\r")
    verify(g, "expand", ["-t", "3,9"], stdin=b"ab\t\tX\x0d")


@case("expand_attached_and_repeated_t", "expand")
def _(g):
    verify(g, "expand", ["-t4,12", "-t", "5"], stdin=b"a\tb\r",
           want=(0, b"a\xa0\xa0\xa0\xa0b\x8d", b""))
    verify(g, "expand", ["-t5", "-t4,12"], stdin=b"a\tb\tc\r")
    verify(g, "expand", ["-t", "4", "f1"], files={"f1": b"a\tb\r"},
           want=(0, b"a\xa0\xa0\xa0b\x8d", b""))
    # separate numeric operand after -t is a filename, not a second stop
    verify(g, "expand", ["-t", "4", "5"], stdin=b"",
           want=(1, b"", hb("expand: cannot open 5") + b"\x8d"))


# ---------------------------------------------------------------------------
# structural (cardless) checks, setup and main
# ---------------------------------------------------------------------------
def cardless_check():
    failures = []
    checks = []

    def ck(cond, name, detail=""):
        checks.append((name, cond, detail))
        if not cond:
            failures.append(name + (": " + detail if detail else ""))

    script = ROOT / "scripts" / "test-a2-3095-cmd-sim.py"
    harness = ROOT / "os" / "maux" / "direct" / "test" / "cmdsim_a2_3095.c"
    ck(script.is_file(), "suite script tracked")
    ck(harness.is_file(), "cmdsim_a2_3095.c harness tracked")
    htext = harness.read_text(errors="replace") if harness.is_file() else ""
    for need in ("SYSCALL_PC 0xFF00", "SYS_FDSTAT", "case 0xC8",
                 "case 0xCA", "case 0xCB", "case 2", "cmdsim_a2_3095"):
        ck(need in htext, "harness shim marker %r" % need)
    for rel in ("apps/maux/comm.c", "apps/maux/tr.c",
                "third_party/patches/maux/0010-kernel-sys-poll.patch"):
        ck((ROOT / rel).is_file(), "tracked source %s" % rel)
    src = script.read_text(errors="replace") if script.is_file() else ""
    for marker in ("maux-direct-workstation.hdv", "a2minix",
                   "EXPECTED =", "cardless_check", "JOIN_USAGE",
                   "EXPAND_USAGE", "TR_USAGE_TEXT", "COMM_USAGE"):
        ck(marker in src, "suite wiring marker %r" % marker)
    # no host GNU mocks: the suite must not locate/invoke host comm/tr/etc.
    # Assemble marker strings at runtime so the checker's own literals do not
    # trip the source scan.
    forbidden_markers = ["shutil." + "which(\"%s\")" % t for t in
                         ("comm", "tr", "join", "expand")]
    forbidden_markers += ["shutil." + "which('%s')" % t for t in
                          ("comm", "tr", "join", "expand")]
    forbidden_markers += ["host" + "-gnu", "/usr/bin/" + "tr",
                          "/usr/bin/" + "comm"]
    for forbidden in forbidden_markers:
        ck(forbidden not in src, "no host-GNU mock marker %r" % forbidden)
    host_sh = ROOT / "scripts" / "test-host-scripts.sh"
    hh = host_sh.read_text(errors="replace") if host_sh.is_file() else ""
    ck("test-a2-3095-cmd-sim.py" in hh,
       "suite wired into scripts/test-host-scripts.sh")
    # patched maux assembly sources when the seed is present
    mp = ROOT / "third_party" / "src" / "maux-patched"
    for rel in ("src/bin/join.s", "src/bin/joinio.s", "src/bin/joinopt.s",
                "src/bin/joinout.s", "src/bin/expand.s"):
        p = mp / rel
        if p.parent.is_dir():
            ck(p.is_file(), "patched maux source %s" % rel)
    for name, cond, detail in checks:
        if cond:
            print("ok   structure %s" % name)
        else:
            print("FAIL structure %s %s" % (name, detail))
    if failures:
        print("A2-3095: FAIL (%d structural failures)" % len(failures))
        return 1
    print("SUMMARY: %d structural checks passed (cardless; binary sim "
          "stage skipped: no staged card)" % len(checks))
    print("A2-3095: PASS (cardless structural stage, 0 MAME boots; stage "
          "build/disks/maux-direct-workstation.hdv to run the shipped "
          "binary suite)")
    return 0


def run_cmd(cmd, cwd=None, env=None, timeout=300):
    try:
        return subprocess.run([str(c) for c in cmd],
                              cwd=None if cwd is None else str(cwd),
                              env=env, capture_output=True, timeout=timeout)
    except subprocess.TimeoutExpired:
        raise RuntimeError("command timed out: %s" % " ".join(map(str, cmd)))


def find_card(arg):
    if arg:
        p = Path(arg)
        if not p.is_file() or p.stat().st_size == 0:
            raise RuntimeError("--card is not a non-empty file: %s" % p)
        return p.resolve()
    envval = os.environ.get("A2_3095_HDV")
    if envval:
        p = Path(envval)
        if not p.is_file() or p.stat().st_size == 0:
            raise RuntimeError("A2_3095_HDV is not a non-empty file: %s" % p)
        return p.resolve()
    for p in CARD_CANDIDATES:
        if p.is_file() and p.stat().st_size > 0:
            return p.resolve()
    return None


def ensure_a2minix():
    exe = ROOT / "build" / "tools" / "a2minix"
    if os.access(str(exe), os.X_OK):
        return exe
    go = shutil.which("go") or os.path.expanduser("~/.local/bin/go")
    if not os.path.exists(go):
        raise RuntimeError("go toolchain not found; cannot build a2minix")
    env = os.environ.copy()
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
        raise RuntimeError("build a2minix failed: %s" %
                           ((r.stderr + r.stdout)[-1000:]
                            .decode("utf-8", "replace")))
    return exe


def compile_harness(work):
    src = ROOT / "os" / "maux" / "direct" / "test" / "cmdsim_a2_3095.c"
    vr = ROOT / "tools" / "vendor" / "vrEmu6502" / "src"
    for p in (src, vr / "vrEmu6502.c", vr / "vrEmu6502.h"):
        if not p.is_file():
            raise RuntimeError("missing harness source: %s" % p)
    gcc = shutil.which("gcc")
    if not gcc:
        raise RuntimeError("gcc is required to build the cmdsim harness")
    out = work / "cmdsim_a2_3095"
    r = run_cmd([gcc, "-std=gnu99", "-O2", "-Wall", "-Wextra",
                 "-Werror", "-Wno-error=maybe-uninitialized",
                 "-DVR_EMU_6502_STATIC", "-I", str(vr), "-o", str(out),
                 str(src), str(vr / "vrEmu6502.c")], timeout=180)
    if r.returncode != 0:
        raise RuntimeError("harness compile failed:\n%s" %
                           ((r.stderr + r.stdout)[-3000:]
                            .decode("utf-8", "replace")))
    return out


def verify_binaries(bindir, card_note=""):
    print("binaries: %s" % (card_note or bindir))
    for tool in TOOLS:
        p = bindir / tool
        if not p.is_file():
            raise RuntimeError("missing shipped binary: %s" % p)
        data = p.read_bytes()
        want_size, want_sha = EXPECTED[tool]
        got_sha = hashlib.sha256(data).hexdigest()
        if len(data) != want_size or got_sha != want_sha:
            raise RuntimeError(
                "/bin/%s provenance drift: got %d B sha256 %s, want %d B %s"
                % (tool, len(data), got_sha, want_size, want_sha))
        print("ok   shipped  /bin/%-6s %6d B sha256 %s" %
              (tool, len(data), got_sha))
        built = BUILD_PATHS[tool]
        if built.is_file() and built.read_bytes() != data:
            raise RuntimeError("card /bin/%s differs from worktree build %s" %
                               (tool, built))


def extract_binaries(card, bindir, work):
    a2m = ensure_a2minix()
    raw = card.read_bytes()
    print("binaries: HDV %s (staged workstation card)" % card)
    print("ok   card     %s %d B sha256 %s" %
          (card, len(raw), hashlib.sha256(raw).hexdigest()))
    bindir.mkdir(parents=True, exist_ok=True)
    for tool in TOOLS:
        r = run_cmd([a2m, "cat", card, "/bin/" + tool], timeout=60)
        if r.returncode != 0 or not r.stdout:
            raise RuntimeError("cannot extract non-empty /bin/%s from %s" %
                               (tool, card))
        st_r = run_cmd([a2m, "stat", card, "/bin/" + tool], timeout=30)
        if (st_r.returncode != 0 or
                "aux: $0800" not in st_r.stdout.decode("utf-8", "replace")):
            raise RuntimeError("unexpected card stat for /bin/%s" % tool)
        (bindir / tool).write_bytes(r.stdout)
    return bindir


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--card", default=None,
                    help="workstation HDV (default "
                         "build/disks/maux-direct-workstation.hdv)")
    ap.add_argument("--bin-dir", default=None,
                    help="pre-extracted /bin directory (still hash-verified)")
    ap.add_argument("--strict", action="store_true",
                    help="fail if any pinned XFAIL is still present")
    ap.add_argument("--keep", action="store_true", help="keep temp work dir")
    a = ap.parse_args()

    if not a.card and not a.bin_dir and not os.environ.get("A2_3095_HDV"):
        card = find_card(None)
        if card is None:
            print("== A2-3095 shipped 65C02 comm/join/expand/tr cmdsim suite ==")
            return cardless_check()
    tmp = Path(tempfile.mkdtemp(prefix="a2-3095-cmdsim."))
    try:
        print("== A2-3095 shipped 65C02 comm/join/expand/tr cmdsim suite ==")
        try:
            harness = compile_harness(tmp)
            if a.bin_dir:
                bindir = Path(a.bin_dir)
                verify_binaries(bindir, "pre-extracted %s" % bindir)
            else:
                card = find_card(a.card)
                if card is None:
                    print("FAIL: workstation card not found (build "
                          "build/disks/maux-direct-workstation.hdv or pass "
                          "--card); require the real shipped binaries",
                          file=sys.stderr)
                    return 2
                bindir = extract_binaries(card, tmp / "bin", tmp)
                verify_binaries(bindir, "HDV %s (staged card)" % card)
        except Exception as e:
            print("FAIL: setup: %s" % e, file=sys.stderr)
            return 2

        g = Guest(harness, bindir, tmp)
        passed = failed = xfailed = 0
        per_tool = {t: 0 for t in TOOLS}
        xfail_notes = []
        for name, tool, fn in CASES:
            try:
                fn(g)
                passed += 1
                per_tool[tool] += 1
                print("PASS %s" % name)
            except XFail as e:
                xfailed += 1
                xfail_notes.append((name, str(e)))
                print("XFAIL %s (%s)" % (name, e))
            except Exception as e:
                failed += 1
                print("FAIL %s: %s" % (name, e))
        total_cases = passed + xfailed + failed
        print("SUMMARY: %d passed, %d xfail, %d failed "
              "(%d cases, %d guest runs)" %
              (passed, xfailed, failed, total_cases, g.checks))
        print("per-tool: " + ", ".join("%s %d" % (t, per_tool[t])
                                       for t in TOOLS))
        if failed:
            print("A2-3095: FAIL")
            return 1
        if a.strict and xfailed:
            print("STRICT: %d known limitations still present" % xfailed)
            return 1
        print("A2-3095: PASS (%d cases, %d guest runs, %d pinned XFAIL, "
              "0 failed, 0 MAME boots)" % (total_cases, g.checks, xfailed))
        return 0
    finally:
        if not a.keep:
            shutil.rmtree(tmp, ignore_errors=True)
        else:
            print("kept %s" % tmp)


if __name__ == "__main__":
    sys.exit(main())
