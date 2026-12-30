#!/usr/bin/env python3
"""A2-3102: shipped-65C02 /bin/{od,hexdump,strings,cksum} option/edge suite.

Runs the ACTUAL 65C02 binaries extracted from the shipped workstation card
(build/disks/maux-direct-workstation.hdv, /bin) in the real direct-boot
os/maux/a2boot/test/sim.c (vrEmu6502 + sp.S) kernel simulator.  The guest msh
matrix exercises the tools through the real kernel VFS, pipes and redirections
over staged fixtures on a disposable copy of the same card:

  * binary inputs with NUL / control / high-bit / 0xFF / 0x7F bytes;
  * LF, CR and CRLF inputs;
  * pipes (`cat F | TOOL`) and stdin redirections (`TOOL < F`);
  * truncation/limits: od -j/-N, hexdump -s/-n, strings -n min-length and the
    255-byte run cap, cksum read-chunk boundaries, short/partial rows;
  * every documented option / format and exit status (0 success, 1 missing
    file, 2 classic usage error, 1 hexdump option error/help 0);
  * output bytes are maux text (high-bit set, $8D line ends) on the wire.

Expected output/error/status come from independent Python models of the
shipped od.s/strings.s classic-asm contracts and the C hexdump/cksum contracts
(including the SDK fd0 text-mode read rule for cksum stdin).  No host GNU tool
is executed or mocked; 0 MAME boots.  Missing card/a2minix/sim compiler/binaries
or provenance drift FAIL (never SKIP).
"""
import hashlib
import os
import re
import shutil
import subprocess
import sys
import tempfile
from dataclasses import dataclass
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
TOOLS = ("od", "hexdump", "strings", "cksum")
CARD = Path(os.environ.get(
    "A2_3102_HDV", str(ROOT / "build" / "disks" / "maux-direct-workstation.hdv")))
A2MINIX = Path(os.environ.get(
    "A2_3102_A2MINIX", str(ROOT / "build" / "tools" / "a2minix")))
FIXDIR = "/root/a3102/f"
RUNROOT = "/root/a3102"

OD_USAGE = b"usage: od [-bcxdosv][-AtjN x][file]\n"
STR_USAGE = b"usage: strings [-a] [-n number] [-t d|o|x] [file...]\n"
HD_USAGE = b"usage: hexdump [-Cbcxdov] [-n len] [-s skip] [file...]\n"

# Fixture bytes staged under /root/a3102/f on the disposable card copy.
FIX = {
    "lf": b"alpha\nbeta\n",
    "cr": b"alpha\rbeta\r",
    "crlf": b"alpha\r\nbeta\r\n",
    "bin": bytes([0x00, 0x01, 0x02, 0x1f, 0x20, 0x21, 0x7e, 0x7f,
                  0x80, 0x81, 0x8d, 0x9f, 0xa0, 0xa1, 0xfe, 0xff]) +
           b"hello\x00world",
    "long": bytes(range(35)),
    "rep": b"ABCD" * 8,
    "ctrl": bytes(range(33)) + b"\x7e\x7f",
    "str": b"ABC\x00hello\x00\x20\x7e\xff\xa1\xa2\xa3\xa4\x00abc\x00abcdef\r\nxy\x00",
    "str2": b"ab\x00abc\x00abcd\x00abcdef",
    "strhi": bytes([0x9f, 0xa0, 0xa1, 0xa2, 0xa3, 0xa4, 0xff,
                    0xfe, 0xfd, 0xfc, 0xfb, 0x00, 0x1f]) +
             bytes(range(0x20, 0x26)) + b"\x7e\x7f",
    "str300": b"A" * 300 + b"\x00",
    "empty": b"",
    "digits": b"123456789",
    "nonl": b"alpha\nbeta",
    "ck512": bytes((i * 5 + 1) & 0xFF for i in range(512)),
    "ck600": bytes((i * 7 + 3) & 0xFF for i in range(600)),
}


def fixpath(name):
    return FIXDIR + "/" + name


def resolve(path):
    """Host fixture lookup for a guest path; None = missing card file."""
    if path.startswith(FIXDIR + "/"):
        return FIX.get(path[len(FIXDIR) + 1:])
    return None


def guest_norm(raw):
    """Guest maux text -> plain ASCII LF lines for model comparison."""
    out = bytearray()
    for b in raw:
        c = b & 0x7F
        out.append(0x0A if c == 0x0D else c)
    return bytes(out)


def guest_encode(norm):
    """Plain ASCII LF lines -> expected maux text wire bytes."""
    return bytes((0x0D if b == 0x0A else b) | 0x80 for b in norm)


def fail(msg):
    raise RuntimeError(msg)


def run_cmd(cmd, *, cwd=None, env=None, timeout=300, allow_fail=False):
    r = subprocess.run([str(x) for x in cmd], cwd=None if cwd is None else str(cwd),
                       env=env, capture_output=True, timeout=timeout)
    if r.returncode != 0 and not allow_fail:
        tail = (r.stderr + r.stdout)[-2400:].decode("utf-8", "replace")
        raise RuntimeError("command failed (%d): %s\n%s" % (
            r.returncode, " ".join(str(x) for x in cmd), tail))
    return r


def build_env():
    env = os.environ.copy()
    env.setdefault("PYTHONDONTWRITEBYTECODE", "1")
    env.setdefault("GOFLAGS", "-buildvcs=false")
    env.setdefault("GOCACHE", str(ROOT / "build" / "gocache"))
    env.setdefault("GOPATH", str(ROOT / "build" / "gopath"))
    return env


def ensure_a2minix():
    if os.access(str(A2MINIX), os.X_OK):
        return A2MINIX
    exe = ROOT / "build" / "tools" / "a2minix"
    if os.access(str(exe), os.X_OK):
        return exe
    run_cmd(["go", "build", "-o", str(exe), "./cmd/a2minix"],
            cwd=ROOT, env=build_env(), timeout=300)
    if not os.access(str(exe), os.X_OK):
        fail("a2minix build did not produce %s" % exe)
    return exe


# --------------------------------------------------------------- od model --
OD_ANAMES = (
    "nul", "soh", "stx", "etx", "eot", "enq", "ack", "bel",
    " bs", " ht", " nl", " vt", " ff", " cr", " so", " si",
    "dle", "dc1", "dc2", "dc3", "dc4", "nak", "syn", "etb",
    "can", " em", "sub", "esc", " fs", " gs", " rs", " us",
    " sp", "del",
)
OD_ESC = {0: "0", 7: "a", 8: "b", 9: "t", 10: "n", 11: "v", 12: "f", 13: "r"}
OD_DIGITS = {
    "x": {1: 2, 2: 4, 4: 8},
    "o": {1: 3, 2: 6, 4: 11},
    "u": {1: 3, 2: 5, 4: 10},
    "d": {1: 4, 2: 6, 4: 11},
    "a": {1: 3, 2: 3, 4: 3},
    "c": {1: 3, 2: 3, 4: 3},
    "k": {1: 1, 2: 1, 4: 1},
}
OD_SIZES = {"1": 1, "2": 2, "4": 4, "C": 1, "S": 2, "I": 4, "L": 4}


class UsageError(Exception):
    pass


def od_parse_num(s):
    if not s or any(c < "0" or c > "9" for c in s):
        raise UsageError
    v = 0
    for c in s:
        v = (v * 10 + (ord(c) - 48)) & 0xFFFF
    return v


def od_parse_type(s, add):
    if not s:
        raise UsageError
    p = 0
    n = len(s)
    while p < n:
        c = s[p]
        if c in ("a", "c"):
            add(c, 1)
            p += 1
            continue
        if c not in ("d", "o", "u", "x"):
            raise UsageError
        kind = c
        p += 1
        size = 4
        if p < n:
            c2 = s[p]
            if c2 in OD_SIZES:
                size = OD_SIZES[c2]
                p += 1
                if p < n and s[p].isdigit():
                    raise UsageError
            elif c2.isdigit():
                raise UsageError
        add(kind, size)


def od_parse(args):
    want_b = want_c = want_x = False
    vflag = 0
    align = 0
    abase = "x"
    haveskip = havelimit = 0
    skipn = limitn = 0
    extras = []

    def add_spec(kind, size):
        if len(extras) >= 8:
            raise UsageError
        extras.append((kind, size))

    i = 0
    while i < len(args):
        a = args[i]
        if not a.startswith("-") or a == "-":
            break
        if a == "--":
            i += 1
            break
        j = 1
        while j < len(a):
            ch = a[j]
            if ch == "b":
                want_b = True
                j += 1
            elif ch == "c":
                want_c = True
                j += 1
            elif ch == "x":
                want_x = True
                j += 1
            elif ch == "v":
                vflag = 1
                j += 1
            elif ch in ("d", "o", "s"):
                align = 1
                add_spec({"d": "u", "o": "o", "s": "d"}[ch], 2)
                j += 1
            elif ch in ("t", "j", "N", "A"):
                if j + 1 < len(a):
                    arg = a[j + 1:]
                    j = len(a)
                else:
                    i += 1
                    if i >= len(args):
                        raise UsageError
                    arg = args[i]
                    j = len(a)
                if ch == "t":
                    align = 1
                    od_parse_type(arg, add_spec)
                elif ch == "j":
                    skipn = od_parse_num(arg)
                    haveskip = 1
                elif ch == "N":
                    limitn = od_parse_num(arg)
                    havelimit = 1
                else:
                    if arg not in ("d", "o", "x", "n"):
                        raise UsageError
                    abase = arg
            else:
                raise UsageError
        i += 1
    operands = args[i:]
    if len(operands) > 1:
        raise UsageError
    return {
        "want_b": want_b, "want_c": want_c, "want_x": want_x,
        "vflag": vflag, "align": align, "abase": abase,
        "haveskip": haveskip, "skipn": skipn,
        "havelimit": havelimit, "limitn": limitn,
        "extras": extras, "operands": operands,
    }


def od_fmt_offset(off, abase):
    off &= 0xFFFF
    if abase == "n":
        return ""
    if abase == "d":
        return "%05d" % off
    if abase == "o":
        return "%06o" % off
    return "%04X" % off


def od_blank_offset(abase):
    return " " * {"x": 4, "d": 5, "o": 6, "n": 0}[abase]


def od_spec_field(kind, size, val, digits):
    if kind == "x":
        return "%0*X" % (digits, val)
    if kind == "o":
        return "%0*o" % (digits, val)
    if kind == "u":
        return str(val)
    if kind == "d":
        bits = size * 8
        sv = val - (1 << bits) if val >= (1 << (bits - 1)) else val
        return str(sv)
    if kind == "a":
        m = val & 0x7F
        if m < 33:
            return OD_ANAMES[m]
        if m == 127:
            return "del"
        return chr(m)
    if kind == "c":
        b = val & 0xFF
        l7 = b & 0x7F
        if l7 < 14 and l7 in OD_ESC:
            return "\\" + OD_ESC[l7]
        if 0x20 <= l7 < 0x7F:
            return chr(l7)
        return "%03o" % b
    if kind == "k":
        l7 = (val & 0xFF) & 0x7F
        return chr(l7) if 0x20 <= l7 <= 0x7E else "."
    raise RuntimeError("bad od kind %r" % kind)


def od_model(args, stdin_data, resolve_path):
    try:
        opt = od_parse(args)
    except UsageError:
        return 2, b"", OD_USAGE
    legacy = []
    if opt["want_x"]:
        legacy.append(("x", 1))
    if opt["want_b"]:
        legacy.append(("o", 1))
    if opt["want_c"]:
        legacy.append(("k", 1))
    if not legacy and not opt["extras"]:
        legacy = [("x", 1)]
    specs = legacy + opt["extras"]
    if opt["operands"]:
        p = opt["operands"][0]
        data = resolve_path(p)
        if data is None:
            return 1, b"", ("od: cannot open %s\n" % p).encode()
    else:
        data = stdin_data if stdin_data is not None else b""

    align = opt["align"]
    abase = opt["abase"]
    bigsz = max(size for _, size in specs)
    meta = []
    wblk = 0
    for kind, size in specs:
        k = bigsz // size
        digits = OD_DIGITS[kind][size]
        spn = k * (1 + digits)
        if spn > wblk:
            wblk = spn
        meta.append([kind, size, k, digits, spn, []])
    for m in meta:
        kind, size, k, digits, spn, _ = m
        w = wblk if align else spn
        acc = 0
        pb = 0
        wt = []
        for _j in range(k):
            acc += w
            boundary = (acc + k - 1) // k
            wt.append(boundary - pb)
            pb = boundary
        m[5] = wt

    out = bytearray()
    off = opt["skipn"] if opt["haveskip"] else 0
    pos = 0
    if opt["haveskip"]:
        pos = min(len(data), opt["skipn"])
    remain = opt["limitn"] if opt["havelimit"] else None
    prev = b""
    have_prev = False
    supp = False
    vflag = opt["vflag"]

    def emit_row(line, offval):
        nonlocal prev, have_prev, supp
        if len(line) == 16 and not vflag and have_prev and line == prev:
            if not supp:
                out.extend(b"*\n")
                supp = True
            return
        supp = False
        if len(line) == 16:
            prev = line
            have_prev = True
        padded = bytes(line) + b"\x00" * 4
        for si, (kind, size, k, digits, spn, wt) in enumerate(meta):
            if si == 0 or not align:
                out.extend(od_fmt_offset(offval, abase).encode())
            else:
                out.extend(od_blank_offset(abase).encode())
            n_units = (size + len(line) - 1) // size
            for u in range(n_units):
                base = u * size
                val = 0
                for t in range(size):
                    val |= padded[base + t] << (8 * t)
                fld = od_spec_field(kind, size, val, digits)
                width = wt[u & (k - 1)]
                out.extend(b" " * (width - len(fld)))
                out.extend(fld.encode("ascii"))
            out.extend(b"\n")

    while True:
        if remain is not None and remain == 0:
            break
        need = 16
        if remain is not None and remain < need:
            need = remain
        line = data[pos:pos + need]
        if not line:
            break
        pos += len(line)
        if remain is not None:
            remain -= len(line)
        emit_row(line, off)
        off = (off + len(line)) & 0xFFFF
        if len(line) < 16:
            break
    out.extend(od_fmt_offset(off, abase).encode())
    out.extend(b"\n")
    return 0, bytes(out), b""


# --------------------------------------------------------- strings model --
def strings_parse(args):
    minlen = 4
    tflag = 0
    i = 0
    while i < len(args):
        a = args[i]
        if not a.startswith("-") or a == "-":
            break
        if a == "--":
            i += 1
            break
        j = 1
        while j < len(a):
            ch = a[j]
            if ch == "a":
                j += 1
            elif ch in ("n", "t"):
                if j + 1 < len(a):
                    arg = a[j + 1:]
                    j = len(a)
                else:
                    i += 1
                    if i >= len(args):
                        raise UsageError
                    arg = args[i]
                    j = len(a)
                if ch == "n":
                    if not arg or any(c < "0" or c > "9" for c in arg):
                        raise UsageError
                    v = 0
                    for c in arg:
                        v = (v * 10 + (ord(c) - 48)) & 0xFFFF
                    if (v >> 8) != 0 or (v & 0xFF) == 0:
                        raise UsageError
                    minlen = v & 0xFF
                else:
                    if len(arg) != 1 or arg not in ("d", "o", "x"):
                        raise UsageError
                    tflag = {"d": 1, "o": 2, "x": 3}[arg]
            else:
                raise UsageError
        i += 1
    return minlen, tflag, args[i:]


def strings_printable(b):
    return (0x20 <= b <= 0x7E) or (0xA0 <= b <= 0xFE)


def strings_scan(data, minlen, tflag):
    out = bytearray()
    run = bytearray()
    runstart = 0
    stream = False
    offset = 0
    for b in data:
        if strings_printable(b):
            if stream:
                out.append(b & 0x7F)
            else:
                if not run:
                    runstart = offset
                run.append(b)
                if len(run) == minlen:
                    if tflag:
                        if tflag == 1:
                            pref = "%d" % (runstart & 0xFFFF)
                        elif tflag == 2:
                            pref = "%o" % (runstart & 0xFFFF)
                        else:
                            pref = "%x" % (runstart & 0xFFFF)
                        out.extend(pref.encode())
                        out.append(0x20)
                    for rb in run:
                        out.append(rb & 0x7F)
                    stream = True
        else:
            if stream:
                out.append(0x0A)
                stream = False
                run.clear()
            else:
                run.clear()
        offset = (offset + 1) & 0xFFFF
    if stream:
        out.append(0x0A)
    return bytes(out)


def strings_model(args, stdin_data, resolve_path):
    try:
        minlen, tflag, operands = strings_parse(args)
    except UsageError:
        return 2, b"", STR_USAGE
    out = bytearray()
    err = bytearray()
    rc = 0
    if not operands:
        out.extend(strings_scan(stdin_data if stdin_data is not None else b"",
                                minlen, tflag))
        return 0, bytes(out), bytes(err)
    for p in operands:
        data = resolve_path(p)
        if data is None:
            err.extend(("strings: cannot open %s\n" % p).encode())
            rc = 1
            continue
        out.extend(strings_scan(data, minlen, tflag))
    return rc, bytes(out), bytes(err)


# ---------------------------------------------------------- hexdump model --
def c_strtol(s, unsigned=False):
    t = s.lstrip()
    sign = 1
    if not unsigned and t.startswith("+"):
        t = t[1:]
    elif not unsigned and t.startswith("-"):
        sign = -1
        t = t[1:]
    elif unsigned and t.startswith("+"):
        t = t[1:]
    base = 10
    if t.startswith("0x") or t.startswith("0X"):
        base = 16
        t = t[2:]
    elif t.startswith("0") and len(t) > 1:
        base = 8
    digits = "0123456789abcdef"
    val = 0
    any_d = False
    for ch in t.lower():
        if ch not in digits[:base]:
            break
        val = val * base + digits.index(ch)
        any_d = True
    if not any_d:
        return 0
    val = val * sign
    if unsigned:
        val &= 0xFFFFFFFF
    return val


def hexdump_help(args):
    for a in args:
        if not a.startswith("-"):
            break
        if a == "--":
            break
        if a == "--help" or a == "-h":
            return True
    return False


def hexdump_parse(args):
    mode = "DEF"
    verbose = 0
    max_len = -1
    skip_off = 0
    i = 0
    while i < len(args):
        a = args[i]
        if not a.startswith("-") or a == "-":
            break
        if a == "--":
            i += 1
            break
        j = 1
        while j < len(a):
            ch = a[j]
            if ch == "-" and a[0] == "-":
                # getopt treats a "--x" word as option char '-'
                raise ValueError("hexdump: illegal option -- -\n")
            if ch in ("C", "b", "c", "x", "d", "o", "v"):
                if ch == "C":
                    mode = "C"
                elif ch == "b":
                    mode = "B"
                elif ch == "c":
                    mode = "CH"
                elif ch == "x":
                    mode = "X"
                elif ch == "d":
                    mode = "D"
                elif ch == "o":
                    mode = "O"
                else:
                    verbose = 1
                j += 1
            elif ch in ("n", "s"):
                if j + 1 < len(a):
                    arg = a[j + 1:]
                    j = len(a)
                else:
                    i += 1
                    if i >= len(args):
                        raise ValueError(
                            "hexdump: option requires an argument -- %s\n" % ch)
                    arg = args[i]
                    j = len(a)
                if ch == "n":
                    max_len = c_strtol(arg, unsigned=False)
                else:
                    skip_off = c_strtol(arg, unsigned=True)
            else:
                raise ValueError("hexdump: illegal option -- %s\n" % ch)
        i += 1
    return mode, verbose, max_len, skip_off, args[i:]


def hexmin(v, minw):
    s = "%x" % (v & 0xFFFFFFFF)
    if len(s) < minw:
        s = s.zfill(minw)
    return s


def hexdump_row(off, row, mode):
    b = bytearray()
    n = len(row)
    if mode == "C":
        b.extend(hexmin(off, 8).encode())
        b.append(0x20)
        for i in range(16):
            if i == 8:
                b.append(0x20)
            if i < n:
                b.append(0x20)
                b.extend(("%02x" % row[i]).encode())
            else:
                b.extend(b"   ")
        b.extend(b"  |")
        for i in range(n):
            b.append(row[i] if 0x20 <= row[i] <= 0x7E else 0x2E)
        b.extend(b"|\n")
        return bytes(b)
    b.extend(hexmin(off, 7).encode())
    if mode == "B":
        for c in row:
            b.extend((" %03o" % c).encode())
    elif mode == "CH":
        for c in row:
            esc = {0: "0", 7: "a", 8: "b", 9: "t", 10: "n",
                   11: "v", 12: "f", 13: "r"}
            if c in esc:
                b.extend(("  \\" + esc[c]).encode())
            elif 0x20 <= c <= 0x7E:
                b.extend(b"   ")
                b.append(c)
            else:
                b.extend((" %03o" % c).encode())
    elif mode == "DEF":
        for i in range(0, n, 2):
            w = row[i] | ((row[i + 1] << 8) if i + 1 < n else 0)
            b.extend((" %04x" % w).encode())
    elif mode == "X":
        for i in range(0, n, 2):
            w = row[i] | ((row[i + 1] << 8) if i + 1 < n else 0)
            b.extend(("    %04x" % w).encode())
    elif mode == "D":
        for i in range(0, n, 2):
            w = row[i] | ((row[i + 1] << 8) if i + 1 < n else 0)
            b.extend(("   %05d" % w).encode())
    else:  # O
        for i in range(0, n, 2):
            w = row[i] | ((row[i + 1] << 8) if i + 1 < n else 0)
            b.extend(("  %06o" % w).encode())
    if n < 16:
        if mode in ("B", "CH"):
            pad = (16 - n) * 4
        else:
            pad = (8 - (n + 1) // 2) * (5 if mode == "DEF" else 8)
        b.extend(b" " * pad)
    b.append(0x0A)
    return bytes(b)


class HexReader:
    def __init__(self, operands, stdin_data, resolve_path):
        self.files = operands
        self.idx = 0
        self.nfiles = len(operands)
        self.stdin = stdin_data if stdin_data is not None else b""
        self.resolve = resolve_path
        self.cur = self.stdin if not operands else None
        self.cur_pos = 0
        self.err = bytearray()
        self.rc = 0

    def next_file(self):
        while self.idx < self.nfiles:
            p = self.files[self.idx]
            self.idx += 1
            if p == "-":
                self.cur = self.stdin
                self.cur_pos = 0
                return True
            data = self.resolve(p)
            if data is None:
                self.err.extend(
                    ("hexdump: %s: No such file or directory\n" % p).encode())
                self.rc = 1
                continue
            self.cur = data
            self.cur_pos = 0
            return True
        self.cur = None
        return False

    def read_chunk(self, want):
        got = bytearray()
        while len(got) < want:
            if self.cur is None:
                if self.nfiles == 0 or self.idx >= self.nfiles:
                    break
                if not self.next_file():
                    break
            if self.cur_pos >= len(self.cur):
                if self.nfiles == 0:
                    self.cur = None
                    break
                self.cur = None
                continue
            take = min(want - len(got), len(self.cur) - self.cur_pos)
            got.extend(self.cur[self.cur_pos:self.cur_pos + take])
            self.cur_pos += take
        return bytes(got)


def hexdump_model(args, stdin_data, resolve_path):
    if hexdump_help(args):
        return 0, b"", HD_USAGE
    try:
        mode, verbose, max_len, skip_off, operands = hexdump_parse(args)
    except ValueError as e:
        return 1, b"", str(e).encode() + HD_USAGE
    rd = HexReader(operands, stdin_data, resolve_path)
    out = bytearray()
    off = 0
    any_b = 0
    rem_skip = skip_off
    while rem_skip > 0:
        chunk = min(rem_skip, 64)
        got = rd.read_chunk(chunk)
        if not got:
            break
        any_b = 1
        off += len(got)
        rem_skip -= len(got)
    left = max_len
    prev = b""
    have_prev = False
    starred = False
    while True:
        if left == 0:
            break
        want = 16
        if left > 0 and left < want:
            want = left
        row = rd.read_chunk(want)
        if not row:
            break
        any_b = 1
        if left > 0:
            left -= len(row)
        if (not verbose and have_prev and len(row) == 16 and row == prev):
            if not starred:
                out.extend(b"*\n")
                starred = True
        else:
            out.extend(hexdump_row(off, row, mode))
            prev = row
            have_prev = (len(row) == 16)
            starred = False
        off += len(row)
    if any_b and max_len != 0:
        out.extend(hexmin(off, 8 if mode == "C" else 7).encode())
        out.append(0x0A)
    return rd.rc, bytes(out), bytes(rd.err)


# ------------------------------------------------------------ cksum model --
def crcposix(data):
    crc = 0

    def upd(c, b):
        c ^= b << 24
        for _ in range(8):
            c = ((c << 1) ^ 0x04C11DB7) & 0xFFFFFFFF if (c & 0x80000000) \
                else (c << 1) & 0xFFFFFFFF
        return c

    for b in data:
        crc = upd(crc, b)
    ln = len(data)
    while ln:
        crc = upd(crc, ln & 0xFF)
        ln >>= 8
    return (~crc) & 0xFFFFFFFF


def cksum_stdin_transform(data):
    return bytes(0x0A if (b & 0x7F) == 0x0D else (b & 0x7F) for b in data)


def cksum_model(args, stdin_data, resolve_path):
    stdin_data = stdin_data if stdin_data is not None else b""
    out = bytearray()
    err = bytearray()
    rc = 0

    def emit(data, name, named):
        out.extend(("%d %d" % (crcposix(data), len(data))).encode())
        if named:
            out.extend((" %s" % name).encode())
        out.append(0x0A)

    if not args:
        emit(cksum_stdin_transform(stdin_data), None, False)
        return 0, bytes(out), bytes(err)
    for p in args:
        if p == "-":
            emit(cksum_stdin_transform(stdin_data), "-", True)
            continue
        data = resolve_path(p)
        if data is None:
            err.extend(("cksum: cannot open %s\n" % p).encode())
            rc = 1
            continue
        emit(data, p, True)
    return rc, bytes(out), bytes(err)


# --------------------------------------------------------------- case list --
@dataclass
class Case:
    cid: str
    tool: str
    cmd: str
    out: bytes
    err: bytes
    rc: int
    note: str


CASES = []
_SEEN = set()


def shell_cmd(prog, args):
    return prog + ((" " + " ".join(args)) if args else "")


def register(cid, tool, cmd, res, note):
    if cid in _SEEN:
        fail("duplicate case id %s" % cid)
    _SEEN.add(cid)
    rc, out, err = res
    CASES.append(Case(cid, tool, cmd, out, err, rc, note))


def od_case(cid, args, note, stdin_data=b"", cmd=None):
    if cmd is None:
        cmd = shell_cmd("od", args)
    register(cid, "od", cmd, od_model(args, stdin_data, resolve), note)


def od_stdin_case(cid, args, fixture, note, via="pipe"):
    if via == "pipe":
        cmd = "cat %s | %s" % (fixpath(fixture), shell_cmd("od", args))
    else:
        cmd = "%s < %s" % (shell_cmd("od", args), fixpath(fixture))
    register(cid, "od", cmd, od_model(args, FIX[fixture], resolve), note)


def strings_case(cid, args, note, stdin_data=b"", cmd=None):
    if cmd is None:
        cmd = shell_cmd("strings", args)
    register(cid, "strings", cmd,
             strings_model(args, stdin_data, resolve), note)


def strings_stdin_case(cid, args, fixture, note, via="pipe"):
    if via == "pipe":
        cmd = "cat %s | %s" % (fixpath(fixture), shell_cmd("strings", args))
    else:
        cmd = "%s < %s" % (shell_cmd("strings", args), fixpath(fixture))
    register(cid, "strings", cmd,
             strings_model(args, FIX[fixture], resolve), note)


def hexdump_case(cid, args, note, stdin_data=b"", cmd=None):
    if cmd is None:
        cmd = shell_cmd("hexdump", args)
    register(cid, "hexdump", cmd,
             hexdump_model(args, stdin_data, resolve), note)


def hexdump_stdin_case(cid, args, fixture, note, via="pipe"):
    if via == "pipe":
        cmd = "cat %s | %s" % (fixpath(fixture), shell_cmd("hexdump", args))
    else:
        cmd = "%s < %s" % (shell_cmd("hexdump", args), fixpath(fixture))
    register(cid, "hexdump", cmd,
             hexdump_model(args, FIX[fixture], resolve), note)


def cksum_case(cid, args, note, stdin_data=b"", cmd=None):
    if cmd is None:
        cmd = shell_cmd("cksum", args)
    register(cid, "cksum", cmd,
             cksum_model(args, stdin_data, resolve), note)


def cksum_stdin_case(cid, args, fixture, note, via="pipe"):
    if via == "pipe":
        cmd = "cat %s | %s" % (fixpath(fixture), shell_cmd("cksum", args))
    else:
        cmd = "%s < %s" % (shell_cmd("cksum", args), fixpath(fixture))
    register(cid, "cksum", cmd,
             cksum_model(args, FIX[fixture], resolve), note)


def build_cases():
    F = fixpath
    # --- od: formats, binary/LF/CR/CRLF, options, truncation, exit codes ---
    od_case("od01", [F("lf")], "default hex on LF")
    od_case("od02", ["-x", F("cr")], "hex bytes on CR")
    od_case("od03", ["-x", F("crlf")], "hex bytes on CRLF")
    od_case("od04", ["-x", F("bin")], "raw binary bytes incl high-bit/0xFF")
    od_case("od05", ["-b", F("bin")], "octal bytes on binary")
    od_case("od06", ["-c", F("crlf")], "legacy -c dots for CR/LF")
    od_case("od07", ["-c", F("bin")], "legacy -c high-bit/printable ruling")
    od_case("od08", ["-t", "c", F("ctrl")], "-t c C escapes/octal on controls")
    od_case("od09", ["-t", "a", F("ctrl")], "-t a named chars 0..32/del/~")
    od_case("od10", ["-t", "x1", "-t", "o1", "-t", "c", F("bin")],
            "multiple -t aligned with blank later offsets")
    od_case("od11", ["-bcx", F("lf")], "combined legacy -bcx fixed order")
    od_case("od12", ["-d", F("bin")], "-d signed 16-bit decimal words")
    od_case("od13", ["-o", F("bin")], "-o 16-bit octal words")
    od_case("od14", ["-s", F("bin")], "-s signed 16-bit decimal words")
    od_case("od15", ["-t", "u1", F("bin")], "-t u1 unsigned decimal bytes")
    od_case("od16", ["-t", "x2", F("bin")], "-t x2 16-bit LE hex words")
    od_case("od17", ["-t", "d4", F("bin")], "-t d4 32-bit signed decimal")
    od_case("od18", ["-t", "o4", F("bin")], "-t o4 32-bit octal")
    od_case("od19", ["-t", "u4", F("bin")], "-t u4 32-bit unsigned decimal")
    od_case("od20", ["-t", "x1", "-t", "x2", "-t", "x4", F("long")],
            "mixed sizes stretched widths")
    od_case("od21", ["-t", "x1", "-t", "d2", F("long")],
            "-t x1+d2 stretched field alternation")
    od_case("od22", ["-t", "dC", F("bin")], "-t size letter C (signed 1)")
    od_case("od23", ["-t", "uS", F("bin")], "-t size letter S (unsigned 2)")
    od_case("od24", ["-t", "oI", "-t", "xL", F("bin")],
            "-t size letters I/L multiple aligned")
    od_case("od25", ["-A", "d", F("lf")], "-A d decimal offset column")
    od_case("od26", ["-A", "o", F("lf")], "-A o octal offset column")
    od_case("od27", ["-A", "x", F("lf")], "-A x hex offset column")
    od_case("od28", ["-A", "n", F("lf")], "-A n no offset column")
    od_case("od29", ["-A", "d", "-t", "u1", "-N", "5", F("long")],
            "-A d + -t u1 + -N 5")
    od_case("od30", ["-j", "5", F("long")], "-j skip partial row offset")
    od_case("od31", ["-j", "4", "-N", "5", F("long")],
            "-j/-N partial row truncation")
    od_case("od32", ["-N", "0", F("long")], "-N 0 no rows trailing offset")
    od_case("od33", ["-N", "100", "-j", "30", F("long")],
            "-N past EOF with -j")
    od_case("od34", ["-j", "100", F("long")], "-j past EOF seeds offset")
    od_case("od35", ["-N", "32", F("rep")], "duplicate full row collapse *")
    od_case("od36", ["-v", "-N", "32", F("rep")], "-v disables * collapse")
    od_case("od37", ["-N", "24", F("rep")], "short row never collapsed")
    od_case("od38", ["-t", "x2", "-N", "3", F("long")],
            "short unit zero-padded to size")
    od_case("od39", ["-bcx", "-A", "n", F("lf")],
            "combined legacy with -A n no offset")
    od_case("od40", ["-bcxN5", F("long")],
            "clustered legacy flags + attached -N5")
    od_case("od41", ["-t", "x8", F("bin")], "bad -t size -> usage rc2")
    od_case("od42", ["-A", "q", F("lf")], "bad -A base -> usage rc2")
    od_case("od43", ["-z", F("lf")], "unknown option -> usage rc2")
    od_case("od44", ["-N"], "missing option arg -> usage rc2")
    od_case("od45", ["-j", "x", F("lf")], "non-numeric -j -> usage rc2")
    od_case("od46", [F("nope")], "missing file -> rc1")
    od_case("od47", [F("lf"), F("cr")], "two operands -> usage rc2")
    od_case("od48", [F("empty")], "empty file -> trailing 0000")
    od_stdin_case("od49", ["-b"], "bin", "stdin redirect binary", via="redir")
    od_stdin_case("od50", ["-c"], "bin", "pipe binary", via="pipe")
    od_case("od51", ["--", F("lf")], "-- ends options before file")

    # --- hexdump: modes, binary/LF/CR/CRLF, pipes, limits, errors ---
    hexdump_case("hd01", [F("lf")], "default DEF mode on LF")
    hexdump_case("hd02", ["-x", F("lf")], "-x mode on LF")
    hexdump_case("hd03", ["-C", F("bin")], "-C canonical binary/ascii")
    hexdump_case("hd04", ["-b", F("bin")], "-b octal bytes on binary")
    hexdump_case("hd05", ["-c", F("ctrl")], "-c C escapes on controls")
    hexdump_case("hd06", ["-d", F("bin")], "-d decimal words")
    hexdump_case("hd07", ["-o", F("bin")], "-o octal words")
    hexdump_case("hd08", ["-C", F("cr")], "-C CR byte is dot/0d")
    hexdump_case("hd09", ["-C", F("crlf")], "-C CRLF bytes are 0d 0a dots")
    hexdump_case("hd10", ["-n", "5", F("long")],
                 "-n 5 partial row truncation + padding")
    hexdump_case("hd11", ["-s", "4", "-n", "5", F("long")],
                 "-s 4 -n 5 skip+truncate")
    hexdump_case("hd12", ["-s", "10", F("long")], "-s 10 full+partial rows")
    hexdump_case("hd13", ["-s", "100", F("long")],
                 "-s past EOF prints trailing offset")
    hexdump_case("hd14", ["-s", "35", F("long")],
                 "-s exactly EOF prints trailing offset")
    hexdump_case("hd15", ["-s", "100", F("empty")],
                 "-s past EOF on empty: no output")
    hexdump_case("hd16", ["-n", "0", F("long")], "-n 0 no output")
    hexdump_case("hd17", ["-n", "0", "-s", "4", F("long")],
                 "-n 0 suppresses trailing after skip")
    hexdump_case("hd18", ["-n", "3", "-s", "4", F("long")],
                 "-s/-n odd short row")
    hexdump_case("hd19", ["-n", "32", F("rep")],
                 "duplicate rows collapse * in default mode")
    hexdump_case("hd20", ["-v", "-n", "32", F("rep")], "-v shows duplicate rows")
    hexdump_case("hd21", ["-C", "-n", "20", F("rep")],
                 "-C short row ascii/padding")
    hexdump_case("hd22", ["-C", "-s", "4", "-n", "12", F("bin")],
                 "-C skip+limit partial row")
    hexdump_case("hd23", ["-C", F("ctrl")], "-C controls/del ~ ascii")
    hexdump_case("hd24", ["-c", F("bin")], "-c octal escapes for high bytes")
    hexdump_case("hd25", ["-C", "-x", F("lf")], "last mode flag wins -x")
    hexdump_case("hd26", ["-x", "-C", F("lf")], "last mode flag wins -C")
    hexdump_case("hd27", [F("lf"), F("cr")],
                 "multiple files continuous offsets")
    hexdump_case("hd28", [F("nope")], "missing file -> message + rc1")
    hexdump_case("hd29", [F("lf"), F("nope"), F("cr")],
                 "missing file in sequence continues")
    hexdump_case("hd30", ["-h"], "-h help usage rc0")
    hexdump_case("hd31", ["--help"], "--help usage rc0")
    hexdump_case("hd32", ["-z", F("lf")], "illegal option + usage rc1")
    hexdump_case("hd33", ["-n"], "missing -n argument + usage rc1")
    hexdump_case("hd34", ["-n", "abc", F("lf")],
                 "strtol('abc')=0 -> no output rc0")
    hexdump_case("hd35", ["-s", "abc", F("lf")],
                 "strtoul('abc')=0 normal dump rc0")
    hexdump_case("hd36", ["-n", "0x5", F("long")], "-n base-0 hex length")
    hexdump_case("hd37", ["-s", "010", "-n", "4", F("long")],
                 "-s base-0 octal skip + limit")
    hexdump_case("hd38", ["-n", "1", F("long")],
                 "-n 1 odd single byte DEF padding")
    hexdump_case("hd39", ["-n", "17", F("long")],
                 "-n 17 full row + 1 byte partial")
    hexdump_case("hd40", ["-n", "16", F("long")],
                 "-n 16 exact full row no padding")
    hexdump_stdin_case("hd41", ["-C"], "bin", "pipe binary stdin", via="pipe")
    hexdump_stdin_case("hd42", ["-b"], "bin", "stdin redirect binary",
                       via="redir")
    hexdump_stdin_case("hd43", ["-C", "-"], "bin",
                       "explicit - stdin operand", via="redir")

    # --- strings: options, high-bit, min length, pipes, errors ---
    strings_case("st01", [F("lf")], "default min4 on LF")
    strings_case("st02", [F("cr")], "default min4 on CR")
    strings_case("st03", [F("crlf")], "default min4 on CRLF")
    strings_case("st04", [F("bin")], "binary printable runs hello/world")
    strings_case("st05", [F("str")], "default min4 filters 3-char runs")
    strings_case("st06", ["-n", "3", F("str2")],
                 "min=3 boundary and EOF-terminated run")
    strings_case("st07", ["-n", "4", F("str2")], "min=4 boundary")
    strings_case("st08", ["-n", "3", "-t", "d", F("str")],
                 "-t d bare decimal offsets")
    strings_case("st09", ["-n", "3", "-t", "o", F("str")],
                 "-t o bare octal offsets")
    strings_case("st10", ["-n", "3", "-t", "x", F("str")],
                 "-t x bare lowercase hex offsets")
    strings_case("st11", ["-n", "6", F("strhi")],
                 "high-bit runs below min dropped; 0x9f/0xff nonprintable")
    strings_case("st12", ["-n", "4", F("strhi")],
                 "high-bit 0xa0..0xfe printable runs kept")
    strings_case("st13", ["-n", "255", F("str300")],
                 "-n 255 accepted, 300-byte streamed run")
    strings_case("st14", ["-n", "1", F("str2")], "-n 1 tiny runs")
    strings_case("st15", ["-n", "7", F("str2")], "no run meets min7")
    strings_case("st16", ["-a", F("str")], "-a accepted no-op")
    strings_case("st17", ["-n", "3", "-t", "d", F("lf"), F("cr")],
                 "multiple files reset offsets per file")
    strings_case("st18", [F("nope")], "missing file alone rc1")
    strings_case("st19", [F("nope"), F("lf")],
                 "missing file then valid continues rc1")
    strings_case("st20", [F("lf"), F("nope")],
                 "valid then missing continues rc1")
    strings_case("st21", ["-n", "0", F("lf")], "-n 0 -> usage rc2")
    strings_case("st22", ["-n", "256", F("lf")], "-n 256 > cap -> usage rc2")
    strings_case("st23", ["-n", "abc", F("lf")], "non-numeric -n -> usage rc2")
    strings_case("st24", ["-n", "-4", F("lf")], "negative -n -> usage rc2")
    strings_case("st25", ["-t", "q", F("lf")], "bad -t -> usage rc2")
    strings_case("st26", ["-t", "dx", F("lf")],
                 "multi-char -t -> usage rc2")
    strings_case("st27", ["-t"], "missing -t arg -> usage rc2")
    strings_case("st28", ["-z", F("lf")], "unknown option -> usage rc2")
    strings_case("st29", ["--help"], "--help unsupported -> usage rc2")
    strings_case("st30", ["-n", "3", "-t", "x", F("str2")],
                 "-t x offsets with EOF final run")
    strings_stdin_case("st31", ["-n", "3", "-t", "x"], "str",
                       "pipe strings with offsets", via="pipe")
    strings_stdin_case("st32", ["-n", "4"], "strhi",
                       "stdin redirect high-bit", via="redir")
    strings_stdin_case("st33", [], "lf", "pipe default LF", via="pipe")
    strings_stdin_case("st34", [], "empty", "empty stdin no output", via="redir")

    # --- cksum: binary/LF/CR/CRLF, pipes, chunk boundaries, errors ---
    cksum_case("ck01", [F("digits")], "canonical POSIX CRC 123456789")
    cksum_case("ck02", [F("empty")], "empty file CRC 4294967295 0")
    cksum_case("ck03", [F("lf"), F("cr"), F("crlf")],
               "LF/CR/CRLF files counted raw")
    cksum_case("ck04", [F("bin")], "binary file raw incl NUL/high-bit")
    cksum_case("ck05", [F("nonl")], "truncated final line (no newline)")
    cksum_case("ck06", [F("ck512")], "exact 512-byte read boundary")
    cksum_case("ck07", [F("ck600")], "600-byte multi-read file")
    cksum_case("ck08", [], "implicit stdin redirect no NAME", stdin_data=FIX["lf"],
               cmd="cksum < " + F("lf"))
    cksum_stdin_case("ck09", [], "lf", "pipe LF stdin no NAME", via="pipe")
    cksum_stdin_case("ck10", [], "bin",
                     "pipe binary stdin uses SDK fd0 text mode", via="pipe")
    cksum_stdin_case("ck11", ["-"], "lf",
                     "explicit - stdin named '-'", via="redir")
    cksum_stdin_case("ck12", [], "crlf",
                     "pipe CRLF stdin text mode", via="pipe")
    cksum_stdin_case("ck13", [], "str300",
                     "pipe 301-byte stdin multi-chunk", via="pipe")
    cksum_stdin_case("ck14", [], "ck600",
                     "pipe 600-byte stdin multi-chunk transform", via="pipe")
    cksum_case("ck15", [F("lf"), F("lf")], "repeated operand reopened")
    cksum_case("ck16", [F("nope"), F("lf")],
               "missing file stderr + continue rc1")
    cksum_case("ck17", [F("nope")], "missing file alone rc1")
    cksum_case("ck18", ["-h"], "optionless -h treated as filename rc1")
    cksum_case("ck19", ["--", F("lf")],
               "optionless -- treated as filename rc1")
    cksum_stdin_case("ck21", ["-"], "empty",
                     "explicit - empty stdin named", via="redir")


def self_check_models():
    # Independent pinned vectors from the guest contracts / earlier probes.
    if crcposix(b"") != 4294967295:
        fail("cksum model empty vector")
    if crcposix(b"123456789") != 930766865:
        fail("cksum model canonical vector")
    if crcposix(cksum_stdin_transform(FIX["bin"])) != 4090449624:
        fail("cksum model fd0 transform vector")
    probe_od = od_model(["@lf"], b"", lambda p: FIX["lf"] if p == "@lf" else None)
    want_od = (b"0000 61 6C 70 68 61 0A 62 65 74 61 0A\n"
               b"000B\n")
    if probe_od != (0, want_od, b""):
        fail("od model probe vector mismatch: %r" % (probe_od,))
    probe_hd = hexdump_model(["-C", "@bin"], b"",
                             lambda p: FIX["bin"] if p == "@bin" else None)
    want_hd = (b"00000000  00 01 02 1f 20 21 7e 7f  80 81 8d 9f a0 a1 fe ff  "
               b"|.... !~.........|\n"
               b"00000010  68 65 6c 6c 6f 00 77 6f  72 6c 64                 "
               b"|hello.world|\n0000001b\n")
    if probe_hd != (0, want_hd, b""):
        fail("hexdump model probe vector mismatch: %r" % (probe_hd,))
    probe_st = strings_model(["-n", "3", "-t", "x", "@str"], b"",
                             lambda p: FIX["str"] if p == "@str" else None)
    want_st = b"0 ABC\n4 hello\nd !\"#$\n12 abc\n16 abcdef\n"
    if probe_st != (0, want_st, b""):
        fail("strings model probe vector mismatch: %r" % (probe_st,))
    ck_bin = cksum_model([], FIX["bin"], resolve)
    want_ck = b"4090449624 27\n"
    if ck_bin != (0, want_ck, b""):
        fail("cksum model pipe vector mismatch: %r" % (ck_bin,))


# ------------------------------------------------------------ guest stage --
MAX_CHUNK = 2200


def script_for_chunk(chunk, idx):
    lines = [
        "L=%s/l%d" % (RUNROOT, idx),
        "O=%s/o%d" % (RUNROOT, idx),
        "true > $L",
        "true > $O",
    ]
    for c in chunk:
        lines.append("echo A3102X:%s >> $O" % c.cid)
        lines.append("echo A3102X:%s >> $L" % c.cid)
        lines.append("%s >> $O 2>> $L" % c.cmd)
        lines.append("echo A3102R:%s=$? >> $L" % c.cid)
        lines.append("echo A3102Y:%s >> $O" % c.cid)
    lines.append("sync")
    for ln in lines:
        if len(ln) > 250:
            fail("msh script line > 250 chars: %r" % ln)
    return ("\n".join(lines) + "\n").encode("ascii")


def chunk_cases(cases):
    chunks = []
    cur = []
    for c in cases:
        trial = cur + [c]
        if cur and len(script_for_chunk(trial, len(chunks))) > MAX_CHUNK:
            chunks.append(cur)
            cur = [c]
        else:
            cur = trial
    if cur:
        chunks.append(cur)
    for i, ch in enumerate(chunks):
        s = script_for_chunk(ch, i)
        if len(s) > MAX_CHUNK + 300 or len(s) >= 3000:
            fail("chunk %d too large: %d B" % (i, len(s)))
    return chunks


def check_card_tools(a2m, card):
    listing = run_cmd([a2m, "ls", card, "/bin"]).stdout.decode("latin-1").split()
    for t in TOOLS:
        if t not in listing:
            fail("/bin/%s missing from card /bin" % t)
    bins = {}
    expected = {
        "od": ROOT / "third_party" / "src" / "maux-patched" / "build" / "od.bin",
        "strings": ROOT / "third_party" / "src" / "maux-patched" / "build" / "strings.bin",
        "cksum": ROOT / "build" / "bin" / "maux-llvm" / "cksum.bin",
        "hexdump": ROOT / "build" / "bin" / "maux-llvm" / "hexdump.bin",
    }
    for t in TOOLS:
        p = "/bin/" + t
        data = run_cmd([a2m, "cat", card, p]).stdout
        if not data:
            fail("a2minix cat card %s returned empty" % p)
        st = run_cmd([a2m, "stat", card, p]).stdout.decode()
        m = re.search(r"mode:\s*([0-7]+)", st)
        if not m or not (int(m.group(1), 8) & 0o111):
            fail("card %s is not executable: %r" % (p, st))
        exp = expected[t]
        if exp.exists() and exp.read_bytes() != data:
            fail("provenance drift: card %s differs from %s" % (p, exp))
        bins[t] = data
        print("  card /bin/%-7s %5d B sha256=%s%s" % (
            t, len(data), hashlib.sha256(data).hexdigest()[:16],
            " (matches local target)" if exp.exists() else " (no local target)"))
    return bins


def compile_sim(tmp):
    vr = Path(os.environ.get(
        "A2_VRCPU",
        "~/wozix/tools/vendor/vrEmu6502/src"))
    if not (vr / "vrEmu6502.c").exists():
        fail("vrEmu6502 source not found at %s (set A2_VRCPU)" % vr)
    sim = tmp / "sim"
    run_cmd(["gcc", "-std=gnu99", "-O2", "-DVR_EMU_6502_STATIC",
             "-I", vr, "-o", sim,
             ROOT / "os" / "maux" / "a2boot" / "test" / "sim.c",
             vr / "vrEmu6502.c"], timeout=120)
    mos = ROOT / "toolchains" / ".install" / "llvm-mos-repaired" / "bin" / "mos-common-clang"
    if not os.access(str(mos), os.X_OK):
        fail("missing pinned llvm-mos compiler: %s" % mos)
    sp = tmp / "sp.bin"
    run_cmd([mos, "-mcpu=mos65c02", "-nostdlib", "-T",
             ROOT / "os" / "maux" / "direct" / "test" / "sp.ld",
             "-o", sp, ROOT / "os" / "maux" / "direct" / "test" / "sp.S"],
            timeout=120)
    return sim, sp


def stage_fixtures(a2m, card, tmp):
    run_cmd([a2m, "mkdir", card, RUNROOT, "--mode", "0755"])
    run_cmd([a2m, "mkdir", card, FIXDIR, "--mode", "0755"])
    fxdir = tmp / "fixtures"
    fxdir.mkdir()
    for name in sorted(FIX):
        p = fxdir / name
        p.write_bytes(FIX[name])
        run_cmd([a2m, "put", card, p, fixpath(name), "--mode", "0644"])


def run_guest(a2m, card, sim, sp, tmp, chunks):
    if RUNROOT in run_cmd([a2m, "ls", card, "/root"]).stdout.decode("latin-1").split():
        fail("card already contains %s; use a fresh card" % RUNROOT)
    base = tmp / "base.hdv"
    shutil.copyfile(str(card), str(base))
    stage_fixtures(a2m, base, tmp)
    run_card = tmp / "run.hdv"
    shutil.copyfile(str(base), str(run_card))
    script_paths = []
    for ci, ch in enumerate(chunks):
        src = tmp / ("s%d.msh" % ci)
        src.write_bytes(script_for_chunk(ch, ci))
        dst = "%s/s%d.msh" % (RUNROOT, ci)
        run_cmd([a2m, "put", run_card, src, dst, "--mode", "0755"])
        script_paths.append(dst)
    master = tmp / "master.msh"
    master_bytes = ("\n".join("msh %s" % p for p in script_paths) + "\nsync\n").encode()
    if len(master_bytes) >= 2800:
        fail("master script too large: %d B" % len(master_bytes))
    master.write_bytes(master_bytes)
    run_cmd([a2m, "put", run_card, master, RUNROOT + "/master.msh", "--mode", "0755"])
    boot = tmp / "boot.bin"
    boot.write_bytes(card.read_bytes()[:512])
    saved = tmp / "after.hdv"
    r = run_cmd([
        sim, boot, sp, run_card, "--mockingboard",
        "--settle", "12000000", "--max", "2500000000",
        "--save", saved,
        "--on", "a2e0$", 'msh /root/a3102/master.msh; echo A""3102DONE\\r',
        "--until", "A3102DONE",
    ], timeout=300)
    if b"A3102DONE" not in r.stdout:
        fail("sim did not reach A3102DONE; tail=%r" % r.stdout[-400:])
    os.replace(str(saved), str(run_card))
    return run_card


def verify_chunks(a2m, run_card, chunks):
    fails = 0
    ran = 0
    for ci, chunk in enumerate(chunks):
        raw_out = run_cmd([a2m, "cat", run_card, "%s/o%d" % (RUNROOT, ci)]).stdout
        raw_log = run_cmd([a2m, "cat", run_card, "%s/l%d" % (RUNROOT, ci)]).stdout
        if raw_out != guest_encode(guest_norm(raw_out)):
            fails += 1
            print("FAIL [sim] chunk %d stdout not maux text (high-bit/CR): %r" % (
                ci, raw_out[:120]))
        if raw_log != guest_encode(guest_norm(raw_log)):
            fails += 1
            print("FAIL [sim] chunk %d stderr/control not maux text: %r" % (
                ci, raw_log[:120]))
        out = guest_norm(raw_out)
        log = guest_norm(raw_log)
        pos_o = 0
        pos_l = 0
        for c in chunk:
            ran += 1
            hdr_o = ("A3102X:%s\n" % c.cid).encode()
            hdr_l = ("A3102X:%s\n" % c.cid).encode()
            if not out.startswith(hdr_o, pos_o):
                fails += 1
                print("FAIL [sim] %s missing stdout header at %d: %r" % (
                    c.cid, pos_o, out[pos_o:pos_o + 120]))
                break
            pos_o += len(hdr_o)
            tail_o = ("A3102Y:%s\n" % c.cid).encode()
            end_o = out.find(tail_o, pos_o)
            if end_o < 0:
                fails += 1
                print("FAIL [sim] %s missing stdout trailer" % c.cid)
                break
            got_out = out[pos_o:end_o]
            pos_o = end_o + len(tail_o)
            if not log.startswith(hdr_l, pos_l):
                fails += 1
                print("FAIL [sim] %s missing log header at %d: %r" % (
                    c.cid, pos_l, log[pos_l:pos_l + 120]))
                break
            pos_l += len(hdr_l)
            rmk = ("A3102R:%s=" % c.cid).encode()
            end_l = log.find(rmk, pos_l)
            if end_l < 0:
                fails += 1
                print("FAIL [sim] %s missing rc marker" % c.cid)
                break
            eol = log.find(b"\n", end_l)
            if eol < 0:
                fails += 1
                print("FAIL [sim] %s unterminated rc marker" % c.cid)
                break
            got_err = log[pos_l:end_l]
            got_rc_s = log[end_l + len(rmk):eol]
            pos_l = eol + 1
            ok = True
            if got_rc_s != str(c.rc).encode():
                ok = False
                fails += 1
                print("FAIL [sim] %s rc got %r want %d (%s)" % (
                    c.cid, got_rc_s, c.rc, c.note))
            if got_out != c.out:
                ok = False
                fails += 1
                print("FAIL [sim] %s stdout mismatch (%d B != %d B) (%s)" % (
                    c.cid, len(got_out), len(c.out), c.note))
                print("  got  %r" % (got_out[:300],))
                print("  want %r" % (c.out[:300],))
            if got_err != c.err:
                ok = False
                fails += 1
                print("FAIL [sim] %s stderr mismatch (%d B != %d B) (%s)" % (
                    c.cid, len(got_err), len(c.err), c.note))
                print("  got  %r" % (got_err[:300],))
                print("  want %r" % (c.err[:300],))
            if ok:
                print("ok   [sim] %-5s rc=%d out=%4dB err=%3dB  %s" % (
                    c.cid, c.rc, len(c.out), len(c.err), c.note))
        if pos_o != len(out):
            fails += 1
            print("FAIL [sim] chunk %d trailing stdout at %d: %r" % (
                ci, pos_o, out[pos_o:pos_o + 120]))
        if pos_l != len(log):
            fails += 1
            print("FAIL [sim] chunk %d trailing log at %d: %r" % (
                ci, pos_l, log[pos_l:pos_l + 120]))
        print("  chunk %d: %d cases, stdout %d B, log %d B" % (
            ci, len(chunk), len(raw_out), len(raw_log)))
    return fails, ran


def main():
    if not CARD.is_file() or CARD.stat().st_size == 0:
        fail("workstation card missing/empty: %s (build scripts/build-direct-workstation-image.sh)" % CARD)
    card_sha = hashlib.sha256(CARD.read_bytes()).hexdigest()
    a2m = ensure_a2minix()
    print("A2-3102 card: %s sha256=%s" % (CARD, card_sha))
    print("A2-3102 binaries:")
    bins = check_card_tools(a2m, CARD)
    if len(bins) != len(TOOLS):
        fail("not all shipped tools extracted")
    self_check_models()
    print("A2-3102 oracle: independent model vectors self-check PASS")
    build_cases()
    chunks = chunk_cases(CASES)
    print("A2-3102 matrix: %d cases in %d msh chunks (direct-boot sim)" % (
        len(CASES), len(chunks)))
    tmp_base = ROOT / "build" / "tmp"
    tmp_base.mkdir(parents=True, exist_ok=True)
    tmp = Path(tempfile.mkdtemp(prefix="a2-3102-", dir=str(tmp_base)))
    try:
        sim, sp = compile_sim(tmp)
        run_card = run_guest(a2m, CARD, sim, sp, tmp, chunks)
        fails, ran = verify_chunks(a2m, run_card, chunks)
        # Original card untouched and disposable card tools/fs intact.
        after_card_sha = hashlib.sha256(CARD.read_bytes()).hexdigest()
        if after_card_sha != card_sha:
            fails += 1
            print("FAIL [sim] source card was modified")
        for t in TOOLS:
            got = run_cmd([a2m, "cat", run_card, "/bin/" + t]).stdout
            if got != bins[t]:
                fails += 1
                print("FAIL [sim] run card /bin/%s changed during suite" % t)
        fsck = run_cmd([a2m, "fsck", run_card], allow_fail=True)
        if fsck.returncode != 0 or b"clean" not in fsck.stdout:
            fails += 1
            print("FAIL [sim] run card fsck rc=%d out=%r" % (
                fsck.returncode, fsck.stdout[:200]))
        if fails:
            print("A2-3102: FAIL (%d checks, %d cases on card)" % (fails, ran))
            return 1
        print("A2-3102: PASS (%d cases, %d chunks; shipped /bin/{od,hexdump,strings,cksum} on %s)" % (
            ran, len(chunks), CARD))
        return 0
    finally:
        shutil.rmtree(str(tmp), ignore_errors=True)


if __name__ == "__main__":
    try:
        sys.exit(main())
    except Exception as exc:
        print("A2-3102: FAIL: %s" % exc)
        if os.environ.get("A2_3102_DEBUG"):
            raise
        sys.exit(1)
