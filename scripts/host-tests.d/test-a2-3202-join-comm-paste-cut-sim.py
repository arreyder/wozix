#!/usr/bin/env python3
# a2-host-only: yes
"""A2-3202: shipped 65C02 /bin/{join,comm,paste,cut} differential sim suite.

Boots the real maux direct-workstation card under os/maux/a2boot/test/sim
(vrEmu6502) and drives the actual shipped /bin/{join,comm,paste,cut} binaries
from msh with fixed fixtures.  Every case checks raw stdout, raw stderr
(separate guest files), and the exit status; Apple II high-bit text and CR
($8D) line endings are asserted byte for byte.  No host-GNU utility mocks:
join/comm expected bytes come from pure-Python characterization models of the
shipped maux behavior (cases that pin implementation quirks are marked XFAIL
with explicit reasons below); cut/paste use explicit byte oracles.

Coverage: join and comm options, attached/separated args, option-after-operand
and -- quirks, -h/--help, missing-file diagnostics, stdin '-' and both-dash,
LF/CR/CRLF/high-bit/mixed decode, blank and unterminated lines, pipes and
redirection, 255-byte join line split, 4096/6000-byte comm records, join -o
field selection/order/duplicates/-e, -a/-v, comm -123 combinations and 700-line
streams.  cut/paste cover -b/-c/-f lists, ranges, single/multi-byte
delimiters/escaping, -s, -n, --fields/--delimiters/--only-delimited, stdin/
dash/pipes, low/high-bit and CRLF inputs, 1025..20000-byte line-cap
boundaries, argument/usage errors and guest exit codes.

Provenance: the four binaries are extracted from the staged workstation HDV
via build/tools/a2minix and must be byte-identical to the local build outputs
of this exact tree (third_party/src/maux-patched/build/join.bin,
build/bin/maux-llvm/comm.bin, build/bin/ports/{cut,paste}.bin).  join/comm
are the native maux tools; cut/paste are the A2-3092 sbase-promoted ports.
Missing card/emulator/toolchain or a missing local build output is a setup
failure (rc 2), never a silent pass.  A card-less checkout runs only tracked
structural/wiring invariants and reports that the binary sim stage needs the
staged card.  Sizes and sha256 hashes are printed as information only; there
are no hard-coded binary byte pins, so a legitimate SDK/liba/port/toolchain
relink does not break this behaviour suite.  Card-versus-build byte drift
still fails setup (rc 2).

Pinned known gaps (XFAIL), each asserting exact shipped bytes:
- sbase cut/paste reject -h/--help with usage on stderr (rc 1), lack GNU
  long options (--fields/--delimiter/--only-delimited/--delimiters), and
  stop option parsing at the first operand (no GNU permutation).
- paste with no file operands prints usage instead of reading stdin.
- paste rejects unknown/trailing delimiter escape sequences instead of
  treating them literally.
- cut/paste enforce a 4 KiB per-line cap ('line too long'), rejecting longer
  records instead of accepting 8000/16000/20000-byte lines.
- paste opens every input up front and fails on the sixth input at the guest
  8-fd process limit.
- join options stop at the first operand (LibaGetopt, no GNU permutation),
  use only the first byte of -t, wrap decimal option values in 16 bits
  (-a 65537 -> -a1), truncate -1/-2 field numbers to 8 bits (-1 257 -> field
  1), accept field number 0 as an empty field, cap -o output lists at 8
  entries, and cap record fields at 12 (the model mirrors the shipped cap).
- join line records split only on CR ($8D/$0D), not LF (maux text
  convention): LF-only input is read as one record and CRLF leaves a stray LF
  in the next key/output; input lines split at 255 bytes.
- comm compares raw record bytes including their trailing newline, so an
  unterminated 'a' differs from 'a\n', and it maps CRLF to two line ends
  (an extra blank line).
- cut accepts mixed -b/-c mode options (last wins) and a multi-byte -d
  delimiter instead of rejecting them.

Not run here (covered by sibling sim cases): join's shipped default-output
>2-field loop and unpaired -o/-e hang are pinned in
scripts/test-a2-3095-cmd-sim.py as
`join_default_over_two_fields_hangs_xfail` and
`join_o_e_unpaired_absent_side_hangs_xfail`; they are not run here because
an unbounded guest write loop would fill the card and obscure later cases.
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
PREFIX = "/root/a3202"
FIXDIR = PREFIX + "/p"
CR = b"\x8d"
LF = b"\x0a"
HSP = b"\xa0"
A0 = 0xA0
DELHI = 0x7F

CARD_CANDIDATES = (
    ROOT / "build" / "disks" / "maux-direct-workstation.hdv",
)

BUILD_PATHS = {
    "join": ROOT / "third_party" / "src" / "maux-patched" / "build" / "join.bin",
    "comm": ROOT / "build" / "bin" / "maux-llvm" / "comm.bin",
    "paste": ROOT / "build" / "bin" / "ports" / "paste.bin",
    "cut": ROOT / "build" / "bin" / "ports" / "cut.bin",
}


def hb(s):
    """Apple II high-bit spelling of an ASCII string or bytes."""
    if isinstance(s, str):
        s = s.encode("ascii")
    return bytes((x | 0x80) for x in s)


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
    """Model the maux input decode: bit 7 masked, CR/CRLF byte CR -> LF."""
    out = bytearray()
    for b in raw:
        c = b & 0x7f
        out.append(0x0a if c == 0x0d else c)
    return bytes(out)


def dec_cp(raw):
    """A2-3092 sbase cut/paste decode: bit 7 masked, CR -> LF, CRLF -> LF."""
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



def hi(s):
    return hb(s) + CR


text_encode = enc
text_decode = dec_in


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
    decoded = [dec_cp(d) for d in datas]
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
        "colon2": b"a::b::c\nd::e::f\n",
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
        buf.append(0x8D)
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



MODELS = {"join": join_model, "comm": comm_model}


def add_manual(cases, name, cmd, want, xfail=None):
    cases.append(Case(name, cmd, out=want[1], err=want[2], rc=want[0],
                      xfail=xfail))


def add_data_fixture(data):
    data = bytes(data)
    h = hashlib.sha256(data).hexdigest()[:10]
    name = "d" + h
    if name in FIXTURES and FIXTURES[name] != data:
        raise RuntimeError("fixture hash collision for %s" % name)
    FIXTURES[name] = data
    return name


def quote_arg(a):
    if isinstance(a, bytes):
        a = a.decode("latin1")
    if a == "":
        return "''"
    if re.fullmatch(r"[A-Za-z0-9_@%+=:,./-]+", a):
        return a
    if "'" in a or "\n" in a or "\r" in a:
        raise ValueError("cannot shell-quote guest arg %r" % a)
    return "'" + a + "'"


def make_model_adder(cases, tool, prefix):
    count = [0]

    def add(args, files=None, stdin=None, want=None, xfail=None, name=None):
        count[0] += 1
        raw_files = files or {}
        mapping = {}
        actual_files = {}
        for logical, data in raw_files.items():
            actual = add_data_fixture(data)
            mapping[logical] = actual
            actual_files[actual] = data
        actual_args = []
        for a in args:
            if isinstance(a, str) and a in mapping:
                actual_args.append(mapping[a])
            elif isinstance(a, bytes) and a.decode("latin1") in mapping:
                actual_args.append(mapping[a.decode("latin1")])
            else:
                actual_args.append(a)
        parts = ["/bin/" + tool] + [quote_arg(a) for a in actual_args]
        cmd = " ".join(parts)
        if stdin is not None:
            sf = add_data_fixture(bytes(stdin))
            cmd += " < " + sf
        if want is None:
            want = MODELS[tool](actual_args, actual_files,
                                b"" if stdin is None else bytes(stdin))
        case_name = name or ("%s_%03d" % (prefix, count[0]))
        cases.append(Case(case_name, cmd, out=want[1], err=want[2],
                          rc=want[0], xfail=xfail))
    return add


# ---- join/comm model-driven direct-boot case builders ---------------------
C_F1 = hb("alpha") + CR + hb("beta") + CR + hb("only1") + CR
C_F2 = hb("alpha") + CR + hb("beta") + CR + hb("only2") + CR
J1_2F = hb("1 a") + CR + hb("2 b") + CR
J2_2F = hb("1 X") + CR + hb("3 Y") + CR
J1_3F = hb("1 a b") + CR + hb("2 c d") + CR
J2_3F = hb("1 X Y") + CR + hb("3 Z W") + CR


def build_join_cases():
    c = []
    add = make_model_adder(c, "join", "join")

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
                 ["-1"], ["-2"], ["-2", "-1", "f1", "f2"],
                 ["f1", "-a", "1"]):
        xf = None
        if args == ["f1", "-a", "1"]:
            xf = ("shipped join options stop at the first operand "
                  "(LibaGetopt; GNU permutes)")
        add(args, files={"f1": J1_2F, "f2": J2_2F}, xfail=xf)
    # 16-bit decimal accumulation wraps; 65537 becomes 1 (valid -a1).
    add(["-a", "65537", "-o", "0", "f1", "f2"],
        files={"f1": J1_2F, "f2": J2_2F},
        xfail="shipped join 16-bit decimal option wrap (-a 65537 -> -a1)")

    add(["f1", "f2"], files={"f1": J1_2F, "f2": J2_2F})
    add(["-a1", "-a2", "f1", "f2"], files={"f1": J1_2F, "f2": J2_2F})
    add(["-a1", "f1", "f2"], files={"f1": J1_2F, "f2": J2_2F})
    add(["-a2", "f1", "f2"], files={"f1": J1_2F, "f2": J2_2F})
    j1_1 = hb("a") + CR + hb("b") + CR
    j2_1 = hb("a") + CR + hb("c") + CR
    add(["f1", "f2"], files={"f1": j1_1, "f2": j2_1})
    add(["-v1", "f1", "f2"], files={"f1": j1_1, "f2": j2_1})
    add(["-v2", "f1", "f2"], files={"f1": j1_1, "f2": j2_1})

    f1 = b"1 a\x8d2 b\x8d"
    f2 = b"1 X\x8d3 Y\x8d"
    add(["-a2", "f1", "f2"], files={"f1": f1, "f2": f2})
    add(["-a1", "-a2", "f1", "f2"], files={"f1": f1, "f2": f2})
    f1c = b"1 a\r2 b\r"
    f2c = b"1 X\r3 Y\r"
    add(["-a2", "f1", "f2"], files={"f1": f1c, "f2": f2c})

    f1 = hb("a 1") + CR + hb("b 2") + CR
    f2 = hb("X 1") + CR + hb("Y 3") + CR
    add(["-1", "2", "-2", "2", "-a2", "f1", "f2"],
        files={"f1": f1, "f2": f2})
    add(["-12", "-22", "-a2", "f1", "f2"], files={"f1": f1, "f2": f2})

    f1 = (b"\xa0\x20" + hb("1") + b"\x89\xa0" + hb("a") + CR +
          hb("2") + b"  \x89" + hb("b") + CR)
    f2 = (hb("1") + b"\xa0" + hb("X") + CR +
          hb("2") + b"\x89" + hb("Y") + CR)
    add(["f1", "f2"], files={"f1": f1, "f2": f2})
    f1 = hb("1 a") + b"\xa0\x89" + CR
    f2 = hb("1 X") + b"   " + CR
    add(["f1", "f2"], files={"f1": f1, "f2": f2})

    f1 = hb("1,a") + CR + hb("2,") + CR
    f2 = hb("1,X") + CR + hb("2,Y") + CR
    add(["-t,", "f1", "f2"], files={"f1": f1, "f2": f2})
    # -t with a space separator (passed as one quoted argument); masked input.
    add(["-t", " ", "f1", "f2"], files={"f1": J1_2F, "f2": J2_2F})
    add(["-t,extra", "f1", "f2"],
        files={"f1": hb("1,a") + CR, "f2": hb("1,X") + CR},
        xfail="shipped join -t uses only the first byte of its argument")
    f1e = hb(",a,,b,") + CR
    f2e = hb(",X,") + CR
    add(["-t,", "-o", "0,1.2,1.3,1.4,2.2,2.3,2.4",
         "-e", "EMPTY", "f1e", "f2e"],
        files={"f1e": f1e, "f2e": f2e})

    add(["-o", "0,2.2,1.2,2.1,1.1", "-a2", "f1", "f2"],
        files={"f1": J1_2F, "f2": J2_2F})
    add(["-o", "1.2,2.2,0,0", "f1", "f2"],
        files={"f1": J1_2F, "f2": J2_2F})
    add(["-o", "0,1.1,1.2,1.3,2.1,2.2,2.3",
         "-e", "MISSING", "f1", "f2"],
        files={"f1": J1_2F, "f2": J2_2F})
    add(["-o", "0,1.0,2.0,1.9", "-e", "E", "f1", "f2"],
        files={"f1": J1_2F, "f2": J2_2F})
    add(["-o", "0,1.3,2.3", "-e", "", "f1", "f2"],
        files={"f1": J1_2F, "f2": J2_2F})
    add(["-o", "0,1.3,2.3", "-e", "no field", "f1", "f2"],
        files={"f1": J1_2F, "f2": J2_2F})
    add(["-e", "E" * 63, "-o", "0,1.3,2.3", "f1", "f2"],
        files={"f1": J1_2F, "f2": J2_2F})
    add(["-e", "MISSING", "-a2", "f1", "f2"],
        files={"f1": J1_2F, "f2": J2_2F})
    add(["-e", "MISSING", "f1", "f2"],
        files={"f1": hb("1 ,") + CR, "f2": hb("1 ,") + CR})

    add(["-o", "0,0,0,0,0,0,0,0,0,0", "f1", "f2"],
        files={"f1": J1_2F, "f2": J2_2F},
        xfail="shipped join -o list caps at 8 output entries")
    add(["-o", "0,1.1,1.1,0,2.2,2.2,1.2,2.1", "f1", "f2"],
        files={"f1": J1_2F, "f2": J2_2F})
    add(["-o", "0,0,0,0,0,0,0,0,bad", "f1", "f2"],
        files={"f1": J1_2F, "f2": J2_2F})

    for flags in (["-a1"], ["-a2"], ["-a1", "-a2"], ["-v1"], ["-v2"],
                  ["-v1", "-v2"], ["-a1", "-v2"], ["-v1", "-a2"]):
        add(flags + ["f1", "f2"], files={"f1": J1_2F, "f2": J2_2F})
        add(flags + ["-o", "0,1.1,1.2,2.1,2.2", "f1", "f2"],
            files={"f1": J1_2F, "f2": J2_2F})
    add(["-a1", "f1", "f2"], files={"f1": b"", "f2": b""})
    add(["-a2", "f1", "f2"], files={"f1": b"", "f2": J2_2F})
    add(["-a1", "f1", "f2"], files={"f1": J1_2F, "f2": b""})

    for opts in (["-a1", "-a2"], ["-a", "1", "-a", "2"],
                 ["-v1"], ["-v", "1"],
                 ["-eX"], ["-e", "X"],
                 ["-t,"], ["-t", ","],
                 ["-o0,1.2"], ["-o", "0,1.2"],
                 ["-12", "-22"], ["-1", "2", "-2", "2"]):
        f1 = J1_2F
        f2 = J2_2F
        if any(o.startswith("-1") or o == "-2" for o in opts):
            f1 = hb("a 1") + CR + hb("b 2") + CR
            f2 = hb("X 1") + CR + hb("Y 3") + CR
        if any(o.startswith("-t") for o in opts):
            f1 = hb("1,a") + CR + hb("2,b") + CR
            f2 = hb("1,X") + CR + hb("3,Y") + CR
        add(opts + ["f1", "f2"], files={"f1": f1, "f2": f2})
    add(["f1", "-a", "1", "f2"], files={"f1": J1_2F, "f2": J2_2F},
        xfail="shipped join options stop at the first operand "
              "(LibaGetopt; GNU permutes)")
    add(["--", "f1", "f2"], files={"f1": J1_2F, "f2": J2_2F})

    add(["-", "f2"], files={"f2": J2_2F}, stdin=J1_2F)
    add(["f1", "-"], files={"f1": J1_2F}, stdin=J2_2F)
    add(["-a2", "-o", "0,1.2,2.2", "f1", "-"],
        files={"f1": J1_2F}, stdin=J2_2F)

    f = b"a\r\nb\r\n"
    add(["-o", "0", "f1", "f2"], files={"f1": f, "f2": f},
        xfail="shipped join splits only on CR/$8D; CRLF leaves stray LF data")
    add(["-o", "0,1.1,1.2,1.3,2.1,2.2,2.3", "-a1", "f1", "f2"],
        files={"f1": b"a 1\nb 2\n", "f2": b"a X\n"},
        xfail="shipped join splits only on CR/$8D; LF-only input is one record")
    add(["-o", "0", "f1", "f2"],
        files={"f1": b"a\x0db\x0d", "f2": b"a\x8db\x8d"})
    add(["f1", "f2"],
        files={"f1": hb("x 1") + b"\x0d" + hb("y 2") + CR,
               "f2": hb("x A") + CR + hb("y B") + b"\x0d"})

    x = b"x" * 255
    add(["-a1", "-o", "0", "f1", "f2"],
        files={"f1": x + CR, "f2": b""},
        xfail="shipped join line reader caps/splits records at 255 bytes")
    for n in (254, 256, 300, 600):
        add(["-a1", "-o", "0", "f1", "f2"],
            files={"f1": b"y" * n + CR, "f2": b""},
            xfail="shipped join line reader caps/splits records at 255 bytes")
    add(["-a1", "-o", "0", "f1", "f2"],
        files={"f1": hb("z" * 300) + CR + hb("tail") + CR, "f2": b""},
        xfail="shipped join line reader caps/splits records at 255 bytes")

    f = CR + CR
    add(["-o", "0", "f1", "f2"], files={"f1": f, "f2": f})
    add(["-o", "0,1.1,2.1", "-e", "E", "f1", "f2"],
        files={"f1": f, "f2": f})
    ws = b"\xa0\x20\x8d"
    add(["-o", "0,1.1,2.1", "-e", "E", "f1", "f2"],
        files={"f1": ws, "f2": ws})

    f1 = hb("1 a") + CR + hb("2 b") + CR
    f2 = hb("X Y") + CR + hb("P Q") + CR
    add(["-1", "0", "-2", "0", "-o",
         "0,1.0,1.1,1.2,2.0,2.1,2.2", "-e", "E", "f1", "f2"],
        files={"f1": f1, "f2": f2},
        xfail="shipped join accepts field number 0 as an empty field")
    add(["-1", "9", "-2", "9", "-o", "0,1.1,1.9,2.1,2.9",
         "-a2", "-e", "E", "f1", "f2"],
        files={"f1": f1, "f2": f2})
    add(["-1", "257", "-2", "1", "-o", "0,1.1,1.2,2.1",
         "f1", "f2"], files={"f1": f1, "f2": f2},
        xfail="shipped join truncates -1/-2 field number to 8 bits (257 -> 1)")

    f1 = hb("a 1") + CR
    f2 = b"a 1\x8d"
    add(["-o", "0,1.1,2.1", "-a1", "-a2", "f1", "f2"],
        files={"f1": f1, "f2": f2})
    f1 = hb("a") + b"\xac" + hb("b") + CR
    f2 = hb("a") + b"\x2c" + hb("c") + CR
    add(["-t,", "-o", "0,1.2,2.2", "f1", "f2"],
        files={"f1": f1, "f2": f2})
    add(["-t,", "f1", "f2"], files={"f1": f1, "f2": f2})

    # >2-field records through -o (the default-output >2-field path is a
    # pinned guest hang; -o/PRSLICE is the bounded shipped path).
    add(["-o", "0,1.1,1.2,1.3,2.1,2.2,2.3", "f1", "f2"],
        files={"f1": J1_3F, "f2": J2_3F})
    add(["-a1", "-o", "0,1.1,1.2,1.3,2.1,2.2,2.3", "f1", "f2"],
        files={"f1": J1_3F, "f2": J2_3F})
    add(["-a2", "-o", "0,1.1,1.2,1.3,2.1,2.2,2.3", "f1", "f2"],
        files={"f1": J1_3F, "f2": J2_3F})

    add(["nope", "f2"], files={"f2": J2_2F})
    add(["f1", "nope"], files={"f1": J1_2F})
    add(["nope1", "nope2"])
    add(["", "f2"], files={"f2": J2_2F})
    add(["f1", "adir"], files={"f1": J1_2F})

    # pipe: /bin/cat emits the high-bit fixture unchanged, join reads stdin.
    a1 = add_data_fixture(J1_2F)
    a2 = add_data_fixture(J2_2F)
    want = join_model(["-", a2], {a2: J2_2F}, J1_2F)
    add_manual(c, "join_pipe",
               "/bin/cat %s | /bin/join - %s" % (a1, a2), want)
    return c


def build_comm_cases():
    c = []
    add = make_model_adder(c, "comm", "comm")

    add(["-h"])
    add(["--help"])
    add(["-12", "--help"])
    add(["f1", "--help"], files={"f1": C_F1})
    for args in ([], ["f1"], ["f1", "f2", "f3"], ["--"], ["-x"], ["-4"],
                 ["-1", "-"], ["-1x", "f1", "f2"], ["-", "-", "-"]):
        add(args, files={"f1": C_F1, "f2": C_F2}, stdin=b"")

    add(["f1", "f2"], files={"f1": C_F1, "f2": C_F2})
    add(["f1", "f2"],
        files={"f1": b"a\nb\nd\n", "f2": b"a\nc\nb\n"})
    add(["f1", "f2"], files={"f1": b"a\nb\n", "f2": b"b\na\n"})

    f1 = b"a\nb\nd\n"
    f2 = b"a\nc\nb\n"
    for flags in (["-1"], ["-2"], ["-3"], ["-12"], ["-13"], ["-23"],
                  ["-123"], ["-1", "-2", "-3"], ["-3", "-3"], ["-21"]):
        add(flags + ["f1", "f2"], files={"f1": f1, "f2": f2})
    add(["f1", "-2", "f2"], files={"f1": f1, "f2": f2})

    add(["f1", "f2"],
        files={"f1": b"a\r\nb\nc\r\n", "f2": b"a\nb\r\nc\n"},
        xfail="shipped comm maps CRLF to two line ends (extra blank line)")
    add(["f1", "f2"],
        files={"f1": hb("x") + b"\x8d" + hb("y") + b"\x0d",
               "f2": hb("x") + b"\x0d" + hb("y") + b"\x8d"})
    add(["f1", "f2"],
        files={"f1": b"a\nb\r\nc\r", "f2": b"a\nb\nc\n"},
        xfail="shipped comm maps CRLF to two line ends (extra blank line)")

    for a, b in [(b"", b""), (b"\n", b"\n"), (b"\n\n", b"\n"),
                 (b"a", b"a\n"), (b"a\n", b"a"), (b"a", b"a"),
                 (b"a\nb", b"a\nb\n"), (b"\n\na\n", b"\na\n")]:
        xf = None
        if (a, b) in ((b"a", b"a\n"), (b"a\n", b"a"), (b"a", b"a")):
            xf = ("shipped comm compares raw record bytes incl trailing newline "
                  "(unterminated record quirk)")
        add(["f1", "f2"], files={"f1": a, "f2": b}, xfail=xf)
        add(["f1", "f2"], files={"f1": b, "f2": a}, xfail=xf)

    f2 = b"a\nb\nc\n"
    add(["-", "f2"], files={"f2": f2}, stdin=b"a\nb\nd\n")
    add(["f1", "-"], files={"f1": b"a\nb\nc\n"}, stdin=b"a\nc\nd\n")
    add(["-1", "-", "f2"], files={"f2": b"a\nb\n"},
        stdin=b"a\nb\n")
    add(["-", "-"], stdin=b"a\nb\n")
    add(["-2", "-", "-"], stdin=b"a\nb\n")

    add(["nope", "f2"], files={"f2": C_F2})
    add(["f1", "nope"], files={"f1": C_F1})
    add(["nope1", "nope2"])
    add(["", "f2"], files={"f2": C_F2})
    add(["/sub/NOPE", "f2"], files={"f2": C_F2})

    l1 = b"a" * 5000
    l2 = b"a" * 5000
    add(["f1", "f2"], files={"f1": l1 + b"\n", "f2": l2 + b"\n"})
    add(["f1", "f2"],
        files={"f1": b"b" * 6000 + b"\n", "f2": b"c" * 6000 + b"\n"})
    f1 = b"".join(b"L%04d\n" % i for i in range(700))
    f2 = b"".join(b"L%04d\n" % i for i in range(0, 700, 2))
    add(["f1", "f2"], files={"f1": f1, "f2": f2})
    add(["-1", "f1", "f2"], files={"f1": f1, "f2": f2})

    f1 = bytes(range(256)) + b"\x8d\x0a\x0d"
    f2 = bytes(range(255, -1, -8)) + b"\x0a"
    add(["f1", "f2"], files={"f1": f1, "f2": f2})
    filler = b"x" * 4095
    add(["f1", "f2"],
        files={"f1": filler + b"\rA\n", "f2": filler + b"\rB\n"})
    add(["f1", "f2"],
        files={"f1": b"a\r\nb\r\n", "f2": b"a\n\nb\n"},
        xfail="shipped comm maps CRLF to two line ends (extra blank line)")

    a1 = add_data_fixture(C_F1)
    a2 = add_data_fixture(C_F2)
    want = comm_model(["-", a2], {a2: C_F2}, C_F1)
    add_manual(c, "comm_pipe",
               "/bin/cat %s | /bin/comm - %s" % (a1, a2), want)
    return c


def build_cut_cases():
    c = []

    def add(name, cmd, **kw):
        c.append(Case(name, cmd, **kw))

    hi = dec_cp(FIXTURES["hi"])
    lf = dec_cp(FIXTURES["lf"])
    crlf = dec_cp(FIXTURES["crlf"])
    empty = dec_cp(FIXTURES["empty"])
    nonl = dec_cp(FIXTURES["nonl"])
    blank = dec_cp(FIXTURES["blank"])
    cols = dec_cp(FIXTURES["cols"])
    colon2 = dec_cp(FIXTURES["colon2"])
    cols_hi = dec_cp(FIXTURES["cols_hi"])
    cols_trail = dec_cp(FIXTURES["cols_trail"])
    tabs = dec_cp(FIXTURES["tabs"])
    abc = dec_cp(FIXTURES["abc"])
    binl = dec_cp(FIXTURES["bin"])
    ll1025 = dec_cp(FIXTURES["longline1025"])
    l1025 = dec_cp(FIXTURES["long1025"])
    l4096 = dec_cp(FIXTURES["long4096"])
    l4096c = dec_cp(FIXTURES["long4096c"])
    l8000 = dec_cp(FIXTURES["long8000"])
    l20000 = dec_cp(FIXTURES["long20000"])
    l600 = dec_cp(FIXTURES["long600"])

    add("cut_help", "/bin/cut -h", err=CUT_USAGE, rc=1,
        xfail="sbase cut has no -h help; prints usage on stderr with rc 1")
    add("cut_help_long", "/bin/cut --help", err=CUT_USAGE, rc=1,
        xfail="sbase cut has no --help; prints usage on stderr with rc 1")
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
        out=cut_bytes_expected(abc, [(2 * i + 1, 2 * i + 1)
                                     for i in range(65)]))
    add("cut_two_modes", "/bin/cut -b 1 -c 2 < abc",
        out=cut_bytes_expected(abc, [(1, 2)]),
        xfail="sbase cut accepts mixed -b/-c mode (last wins) instead of rejecting")
    add("cut_two_modes_att", "/bin/cut -b1 -c2 < abc",
        out=cut_bytes_expected(abc, [(1, 2)]),
        xfail="sbase cut accepts mixed -b/-c mode (last wins) instead of rejecting")
    add("cut_d_missing", "/bin/cut -f 1 -d < abc", err=CUT_USAGE, rc=1)
    add("cut_d_long_missing", "/bin/cut --fields 1 --delimiter < abc",
        err=CUT_USAGE, rc=1,
        xfail="sbase cut lacks --fields/--delimiter long options")
    add("cut_d_empty", "/bin/cut -f 1 -d '' < abc",
        err=err("/bin/cut: empty delimiter\n"), rc=1)
    add("cut_d_two", "/bin/cut -f 1 -d :: < abc",
        out=cut_fields_expected(abc, [(1, 1)], b"::"),
        xfail="sbase cut accepts a multi-byte -d delimiter string")
    add("cut_d_multi", "/bin/cut -f 1,3 -d :: colon2",
        out=cut_fields_expected(colon2, [(1, 1), (3, 3)], b"::"),
        xfail="sbase cut accepts a multi-byte -d delimiter string")
    add("cut_d_long_empty", "/bin/cut --fields 1 --delimiter '' < abc",
        err=CUT_USAGE, rc=1,
        xfail="sbase cut lacks --fields/--delimiter long options")
    add("cut_d_attached_bad", "/bin/cut -f 1 -d:: abc",
        out=cut_fields_expected(abc, [(1, 1)], b"::"),
        xfail="sbase cut accepts a multi-byte -d delimiter string")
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
        xfail="sbase cut lacks --fields/--delimiter long options")
    add("cut_f_n", "/bin/cut -f 2 -n -d : cols",
        out=cut_fields_expected(cols, [(2, 2)], b":"))
    add("cut_f_hi", "/bin/cut -f 2 -d : cols_hi",
        out=cut_fields_expected(cols_hi, [(2, 2)], b":"))
    add("cut_f_words_hi", "/bin/cut -f 2 -d ' ' words_hi",
        out=cut_fields_expected(dec_cp(FIXTURES["words_hi"]),
                                [(2, 2)], b" "))
    add("cut_f_plain", "/bin/cut -f 2 -d : cols_trail",
        out=cut_fields_expected(cols_trail, [(2, 2)], b":"))
    add("cut_f_s", "/bin/cut -f 2 -d : -s cols_trail",
        out=cut_fields_expected(cols_trail, [(2, 2)], b":", True))
    add("cut_f_s_long", "/bin/cut --fields 2 --delimiter : "
        "--only-delimited cols_trail",
        err=CUT_USAGE, rc=1,
        xfail="sbase cut lacks --fields/--delimiter/--only-delimited")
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
        + cut_fields_expected(dec_cp(FIXTURES["p2"]), [(1, 1)], b":"))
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
        xfail="4 KiB line cap rejects 8000-byte records with 'line too long'")
    add("cut_f_long20000", "/bin/cut -f 1 -d : long20000",
        out=b"", err=err("/bin/cut: line too long\n"), rc=1,
        xfail="4 KiB line cap rejects 20000-byte records with 'line too long'")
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
        xfail="sbase paste has no -h help; prints usage on stderr with rc 1")
    add("paste_help_long", "/bin/paste --help", err=PASTE_USAGE, rc=1,
        xfail="sbase paste has no --help; prints usage on stderr with rc 1")
    add("paste_badopt", "/bin/paste -x < p1", err=PASTE_USAGE, rc=1)
    add("paste_bad_long_eq", "/bin/paste --delimiters=: p1 p2",
        err=PASTE_USAGE, rc=1,
        xfail="sbase paste lacks GNU --delimiters=LIST long option")
    add("paste_d_missing", "/bin/paste -d < p1",
        err=PASTE_USAGE, rc=1)
    add("paste_d_long_missing", "/bin/paste --delimiters < p1",
        err=PASTE_USAGE, rc=1,
        xfail="sbase paste lacks --delimiters long option")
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
        out=b"", err=err("/bin/paste: fopen f06: Invalid argument\n"), rc=1,
        xfail="guest 8-fd limit fails on the sixth input operand")
    add("paste_stdin_none", "/bin/paste < p1",
        err=PASTE_USAGE, rc=1,
        xfail="sbase paste requires an operand; GNU paste defaults to stdin")
    add("paste_single", "/bin/paste p1", out=enc(dec_cp(p1)))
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
        xfail="sbase paste lacks --delimiters long option")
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
        out=b"", err=err("/bin/paste: invalid escape sequence '\\q'\n"), rc=1,
        xfail="unknown delimiter escape is rejected instead of literal q")
    add("paste_d_trailbs3", "/bin/paste -d 'x\\' p1 p2 p_nonl",
        out=b"", err=err("/bin/paste: null escape sequence\n"), rc=1,
        xfail="trailing delimiter backslash is rejected instead of literal \\")
    add("paste_dashdash", "/bin/paste -- p1 p2",
        out=paste_expected([p1, p2]))
    add("paste_after_opts", "/bin/paste p1 p2 -s",
        out=b"", err=err("/bin/paste: fopen -s: No such file or directory\n"),
        rc=1, xfail="options stop at the first operand; GNU paste permutes -s")
    add("paste_after_d", "/bin/paste p1 p2 -d :",
        out=b"", err=err("/bin/paste: fopen -d: No such file or directory\n"),
        rc=1, xfail="options stop at the first operand; GNU paste permutes -d")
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
        xfail="4 KiB line cap rejects 8000-byte records with 'line too long'")
    add("paste_long16000", "/bin/paste long16000 p2",
        out=b"", err=err("/bin/paste: line too long\n"), rc=1,
        xfail="4 KiB line cap rejects 16000-byte records with 'line too long'")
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
    add("paste_pipe", "/bin/cat p1 | /bin/paste - p2",
        out=paste_expected([p1, p2]))
    return c




JOIN_CASES = build_join_cases()
COMM_CASES = build_comm_cases()
CUT_CASES = build_cut_cases()
PASTE_CASES = build_paste_cases()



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
    for var in ("A2_3202_HDV", "A2_WORKSTATION_HDV"):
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
    for tool in ("join", "comm", "paste", "cut"):
        p = run([a2m, "cat", card, "/bin/" + tool], timeout=60)
        if p.returncode != 0 or not p.stdout:
            raise RuntimeError("cannot extract non-empty /bin/%s from %s" %
                               (tool, card))
        st = card_stat(a2m, card, "/bin/" + tool)
        if st is None or "aux: $0800" not in st:
            raise RuntimeError("unexpected card stat for /bin/%s" % tool)
        built_path = BUILD_PATHS[tool]
        if not built_path.is_file() or built_path.stat().st_size == 0:
            raise RuntimeError(
                "missing local build output for /bin/%s: %s "
                "(fail-closed provenance: build this worktree's card/tools)"
                % (tool, built_path))
        built = built_path.read_bytes()
        data = p.stdout
        got_sha = hashlib.sha256(data).hexdigest()
        if data != built:
            raise RuntimeError(
                "card /bin/%s differs from local build output %s "
                "(card %d B sha256 %s, build %d B sha256 %s; "
                "card/binary provenance drift)"
                % (tool, built_path, len(data), got_sha, len(built),
                   hashlib.sha256(built).hexdigest()))
        out[tool] = data
        print("ok   shipped  /bin/%-6s %6d B sha256 %s (matches %s)" % (
            tool, len(data), got_sha,
            built_path.relative_to(ROOT) if built_path.is_relative_to(ROOT)
            else built_path))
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
             "--replace"], timeout=300)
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
    marker = "A3202%sDONE" % stage.upper()
    typed = 'msh %s; echo A3202""%sDONE\\r' % (driver_guest, stage.upper())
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
    me = (ROOT / "scripts" / "host-tests.d" /
          "test-a2-3202-join-comm-paste-cut-sim.py")
    required = [
        ROOT / "apps" / "maux" / "comm.c",
        ROOT / "apps" / "maux" / "cut.c",
        ROOT / "apps" / "maux" / "paste.c",
        ROOT / "ports" / "sbase" / "README.md",
        ROOT / "ports" / "sbase" / "patches" / "0013-maux-wc-cut-paste-raw-io.patch",
        ROOT / "scripts" / "fetch-ports.sh",
        me,
        ROOT / "scripts" / "host-tests.d" / "README.md",
        ROOT / "scripts" / "run-host-dropins.sh",
        ROOT / "scripts" / "test-host-scripts.sh",
    ]
    for p in required:
        if not p.is_file():
            raise RuntimeError("tracked file missing: %s" % p)
    if me.is_symlink() or Path(__file__).resolve() != me.resolve():
        raise RuntimeError("drop-in is not the regular tracked file %s" % me)
    host = (ROOT / "scripts" / "test-host-scripts.sh").read_text()
    dropins = (ROOT / "scripts" / "run-host-dropins.sh").read_text()
    if "run-host-dropins.sh" not in host or "host-tests.d" not in host:
        raise RuntimeError("test-host-scripts.sh does not run scripts/host-tests.d drop-ins")
    if "a2-host-only" not in dropins:
        raise RuntimeError("run-host-dropins.sh lacks a2-host-only handling")
    src = Path(__file__).read_text()
    # Build marker strings at runtime so the checker's own literals do not
    # trip the source scan.
    forbidden_markers = []
    for tool_name in ("join", "comm", "cut", "paste"):
        forbidden_markers.append('shutil.' + 'which("%s")' % tool_name)
        forbidden_markers.append("/usr/" + "bin/" + tool_name)
    for forbidden in forbidden_markers:
        if forbidden in src:
            raise RuntimeError("host-GNU mock marker present: %s" % forbidden)
    if len(FIXTURES) < 60:
        raise RuntimeError("fixture table unexpectedly small")
    for stage, cases, min_n in (("join", JOIN_CASES, 90),
                                ("comm", COMM_CASES, 40),
                                ("cut", CUT_CASES, 50),
                                ("paste", PASTE_CASES, 35)):
        ns = [c.name for c in cases]
        if len(cases) < min_n or len(set(ns)) != len(ns):
            raise RuntimeError("case table %s is not unique/non-trivial" %
                               stage)
    xf = [c.name for c in JOIN_CASES + COMM_CASES + CUT_CASES + PASTE_CASES
          if c.xfail]
    if len(xf) < 30:
        raise RuntimeError("case tables have too few pinned gaps")
    print("note: staged workstation card absent (set A2_3202_HDV or build "
          "build/disks/maux-direct-workstation.hdv); skipped the 65C02 "
          "binary sim stage")
    print("ok   host     drop-in discovery/tracked source contracts present; "
          "fixture/case tables valid (%d staged files)" % len(FIXTURES))
    print("A2-3202: cardless structural checks PASS (0 binary cases; "
          "direct-boot sim stage requires the staged card)")
    return 0


def main():
    try:
        card = find_card()
    except RuntimeError as e:
        print("A2-3202 setup failure: %s" % e, file=sys.stderr)
        return 2
    if card is None:
        try:
            return cardless_check()
        except RuntimeError as e:
            print("A2-3202 setup failure: %s" % e, file=sys.stderr)
            return 2
    try:
        print("== A2-3202 shipped 65C02 join/comm/paste/cut sim suite ==")
        mos = mos_toolchain()
        a2m = ensure_a2minix()
        with tempfile.TemporaryDirectory(prefix="a2-3202-suite.") as td:
            work = Path(td)
            load_card_binaries(a2m, card)
            template = work / "template.hdv"
            stage_fixtures(a2m, card, template, work)
            sim, sp = compile_sim(work, mos)
            totals = {}
            grand = [0, 0, 0, 0]
            for stage, cases in (("join", JOIN_CASES),
                                 ("comm", COMM_CASES),
                                 ("cut", CUT_CASES),
                                 ("paste", PASTE_CASES)):
                n, p, x, f = run_stage(stage, cases, a2m, sim, sp,
                                       template, work)
                totals[stage] = (n, p, x, f)
                grand = [grand[0] + n, grand[1] + p, grand[2] + x,
                         grand[3] + f]
            n, p, x, f = grand
            print("A2-3202: %d/%d cases pass (%d strict contract PASS, "
                  "%d pinned XFAIL)" % (n - f, n, p, x))
            print("A2-3202: %d cases checked: %s (0 MAME boots)" % (
                n, ", ".join("%s %d/%d" % (
                    st, totals[st][0] - totals[st][3], totals[st][0])
                    for st in ("join", "comm", "cut", "paste"))))
            if f:
                print("A2-3202: FAIL %d case(s) did not match shipped oracles"
                      % f)
                return 1
            print("A2-3202: PASS")
            return 0
    except RuntimeError as e:
        print("A2-3202 setup failure: %s" % e, file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
