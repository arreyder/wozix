#!/usr/bin/env python3
"""A2-3892: shipped 65C02 /bin/{seq,cksum} option/edge differential suite.

P1-COMMAND-OPTION-TEST-COVERAGE (batch-2, author mode). The shipped
maux-direct-workstation.hdv /bin/seq and /bin/cksum had no dedicated
shipped-binary option/edge host suite (seq only appeared in the host-build
test-a21822-tools.py against the host seq; cksum only as a host reference
oracle). This drop-in closes that gap against the actual 65C02 binaries,
with independent source-derived Python models:

  * seq (apps/maux/seq.c + cli_help.h CLI_H_PLAIN):
      - Help scan first: leading dash tokens only, stops at an operand or
        "--"; -h/--help anywhere in that leading run wins (even as a -s
        value), prints usage on stderr, exits 0.
      - Own option loop: -w, -s separate/attached (last wins, next token
        verbatim), "--" ends options, a dash-digit token starts the
        positional numbers, "-" alone and "" are positional, unknown dash
        options print usage on stderr + rc 1, missing -s argument has its
        own message + rc 1.
      - Numbers: strtol base 10 on a 32-bit long; empty/trailing junk/
        overflow is "seq: invalid integer argument" + rc 1; leading
        whitespace and '+' are accepted by strtol; zero increment is its
        own message + rc 1; 1/2/3 positional forms; wrong counts print
        usage + rc 1.
      - Emission: separator between values only, always a final LF;
        -w pads to max width of first and last *emitted* value (sign
        counted, '-' before zero padding); empty ranges print nothing;
        both maintained-digit fast paths (incr +/-1) and the general
        path emit identical bytes; fd1 writes go through rw.c text mode
        (LF -> $8D, bit 7 set) and a failed 512 B flush sets rc 1.
  * cksum (apps/maux/cksum.c + sdk wpu_svc software CRC):
      - No option parsing at all: every operand except "-" is a filename
        (including -h/--help/--); stdin only when argc<2 or operand "-",
        consumed once (a second "-" reads EOF: empty sum).
      - POSIX CRC (poly $04C11DB7, MSB-first, init 0, length appended
        little-endian minimal bytes, final complement) over raw file
        bytes (fd>=3); stdin goes through rw.c text mode, so bytes are
        masked to 7 bits with CR -> LF before summing.
      - Output "CRC OCTETS[ NAME]" per operand on fd1 text mode; the
        name column is omitted only for the implicit-stdin form.
        Unopenable operands print "cksum: cannot open NAME" on stderr,
        read failures print "cksum: read error: NAME" ("-" for stdin),
        both skip the CRC line, set rc 1, and processing continues.
        printf/stderr write failures do not change the exit status.
      - Log-I/O pins: file reads request 512 bytes; stdin text reads
        refill a 256-byte line buffer.

The suite extracts the actual shipped binaries from the staged
maux-direct-workstation.hdv with build/tools/a2minix, logs size + SHA-256
provenance (never fatal pins: a future rebuild legitimately changes
them), compiles the tracked $FF00 cmdsim harness
(os/maux/direct/test/cmdsim_a2_3188.c) with vendored vrEmu6502 under
-Werror, and runs every fixture under vrEmu6502. Exit status, stdout
bytes and stderr bytes are compared against the independent models.
No host GNU utility is used as an oracle. HOST simulation only
(0 MAME boots, 0 Docker, 0 physical access).

The cardless structural stage (--cardless) validates tracked wiring,
compiles the harness and self-checks the models; without a staged card
this reports SKIP (never PASS) and runs 0 guest binaries. A normal run
without a staged card fails closed (exit 2).

Usage: test-a2-A2-3892-cmd-opt.py [--card HDV] [--bin-dir DIR]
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
TOOLS = ("seq", "cksum")
# Shipped binaries are freshly built per run: size/SHA-256 is provenance
# logged by the provenance cases, never a fatal equality pin.

MAX_CYCLES = 30_000_000
USAGE_SEQ = b"usage: seq [-w] [-s sep] [first [incr]] last\n"
LONG_MIN = -(2 ** 31)
LONG_MAX = 2 ** 31 - 1


class Failure(AssertionError):
    pass


class SetupError(RuntimeError):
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
        raise Failure("%s: got %r, want %r" % (what, got, want))


def text_encode(data):
    """rw.c fd 0-2 text write: LF -> $8D, every byte OR $80."""
    if isinstance(data, str):
        data = data.encode("latin1")
    return bytes((0x0D if b == 0x0A else b) | 0x80 for b in data)


def text_stdin(data):
    """rw.c fd0 text read: mask to 7 bits, CR -> LF (line-buffered)."""
    return bytes((0x0A if (b & 0x7F) == 0x0D else (b & 0x7F)) for b in data)


# ---------------------------------------------------------------- seq model

def _clamp_long(v):
    return v < LONG_MIN or v > LONG_MAX


def parse_long_model(s):
    """seq.c parse_long: strtol(s,10) on a 32-bit long, whole token."""
    if not s:
        return None
    t = s
    i = 0
    while i < len(t) and t[i] in " \t\n\v\f\r":
        i += 1
    neg = False
    if i < len(t) and t[i] in "+-":
        neg = t[i] == "-"
        i += 1
    start = i
    val = 0
    while i < len(t) and t[i].isdigit():
        val = val * 10 + (ord(t[i]) - 48)
        i += 1
    if i == start or i != len(t):
        return None
    if neg:
        val = -val
    if _clamp_long(val):
        return None
    return val


def num_width(v):
    return len(str(v))


def seq_values(first, incr, last):
    vals = []
    cur = first
    while True:
        vals.append(cur)
        nxt = cur + incr
        if incr > 0 and nxt > last:
            break
        if incr < 0 and nxt < last:
            break
        cur = nxt
        if len(vals) > 100000:
            break
    return vals


def seq_model(args, write_error_fd=None):
    """Independent model of apps/maux/seq.c + cli_help.h + rw.c text fd1/2."""
    werr = {}
    if write_error_fd is not None:
        werr[int(write_error_fd[0])] = write_error_fd[1]

    def emit(text):
        if isinstance(text, str):
            text = text.encode("latin1")
        return b"" if 2 in werr else text_encode(text)

    # cli_help(CLI_H_PLAIN): leading dash run until operand or "--".
    for a in args:
        if not a.startswith("-") or a == "--":
            break
        if a in ("-h", "--help"):
            return 0, b"", emit(USAGE_SEQ)

    sep = "\n"
    equal = False
    first, incr, last = 1, 1, 1
    i = 0
    while i < len(args):
        a = args[i]
        if not a.startswith("-") or a == "-":
            break
        if a == "--":
            i += 1
            break
        if len(a) > 1 and a[1].isdigit():
            break
        if a == "-w":
            equal = True
            i += 1
        elif a == "-s":
            if i + 1 >= len(args):
                return 1, b"", emit(b"seq: option requires an argument -- s\n")
            sep = args[i + 1]
            i += 2
        elif a.startswith("-s"):
            sep = a[2:]
            i += 1
        else:
            return 1, b"", emit(USAGE_SEQ)

    pos = args[i:]
    if len(pos) < 1 or len(pos) > 3:
        return 1, b"", emit(USAGE_SEQ)
    vals_in = [parse_long_model(p) for p in pos]
    if any(v is None for v in vals_in):
        return 1, b"", emit(b"seq: invalid integer argument\n")
    if len(pos) == 1:
        last = vals_in[0]
    elif len(pos) == 2:
        first, last = vals_in
    else:
        first, incr, last = vals_in
    if incr == 0:
        return 1, b"", emit(b"seq: zero increment\n")
    if (incr > 0 and first > last) or (incr < 0 and first < last):
        return 0, b"", b""

    values = seq_values(first, incr, last)
    width = 0
    if equal:
        width = max(num_width(first), num_width(values[-1]))

    def fmt(v):
        s = str(abs(v))
        if equal:
            s = s.rjust(max(len(s), width - (1 if v < 0 else 0)), "0")
        return ("-" if v < 0 else "") + s

    body = sep.join(fmt(v) for v in values) + "\n"
    if 1 in werr:
        return 1, b"", b""
    return 0, text_encode(body.encode("latin1")), b""


# ------------------------------------------------------------- cksum model

def crc_posix(data):
    """wpu_crcposix_update_sw + wpu_cksum_finish (software, no device)."""
    crc = 0

    def upd(buf):
        nonlocal crc
        for b in buf:
            crc ^= b << 24
            for _ in range(8):
                if crc & 0x80000000:
                    crc = ((crc << 1) ^ 0x04C11DB7) & 0xFFFFFFFF
                else:
                    crc = (crc << 1) & 0xFFFFFFFF

    upd(data)
    lo = len(data) & 0xFFFFFFFF
    hi = (len(data) >> 32) & 0xFFFFFFFF
    tail = bytearray()
    while lo:
        tail.append(lo & 0xFF)
        lo >>= 8
    while hi:
        tail.append(hi & 0xFF)
        hi >>= 8
    upd(bytes(tail))
    return (~crc) & 0xFFFFFFFF


def _fd_error_map(spec):
    if not spec:
        return {}
    if isinstance(spec, dict):
        return dict(spec)
    fd, code = spec
    return {int(fd): int(code)}


def path_basename(arg):
    """cmdsim mli_path basename (upper-cased final segment)."""
    raw = arg.encode("latin1")
    out = bytearray()
    for c in raw:
        c7 = c & 0x7F
        if c7 == 0x2F and out and out[-1] == 0x2F:
            continue
        if len(out) == 64:
            return None, 0x40
        out.append(c7)
    if not out:
        return None, 0x40
    if len(out) > 1 and out[-1] == 0x2F:
        out.pop()
    seg = bytes(out).rsplit(b"/", 1)[-1]
    return seg.decode("latin1").upper(), 0


def cksum_model(args, stdin=b"", files=None, dirs=(), open_errors=None,
                read_errors=None, read_error_fd=None, write_error_fd=None):
    """Independent model of apps/maux/cksum.c (software CRC path)."""
    files = {k.upper(): bytes(v) for k, v in (files or {}).items()}
    dirs = {d.upper() for d in (dirs or ())}
    open_errors = {k.upper(): v for k, v in (open_errors or {}).items()}
    read_errors = {k.upper(): v for k, v in (read_errors or {}).items()}
    rerr_fd = _fd_error_map(read_error_fd)
    werr_fd = _fd_error_map(write_error_fd)
    out = bytearray()
    err = bytearray()
    rc = 0
    stdin_pos = [0]

    def emit_out(text):
        if 1 in werr_fd:
            return
        out.extend(text_encode(text.encode("latin1")))

    def emit_err(text):
        if 2 in werr_fd:
            return
        err.extend(text_encode(text.encode("latin1")))

    def sum_data(data, name, named):
        line = "%d %d" % (crc_posix(data), len(data))
        if named:
            line += " " + name
        emit_out(line + "\n")
        return 0

    def sum_stdin(name, named):
        if 0 in rerr_fd:
            emit_err("cksum: read error: -\n")
            return 1
        data = text_stdin(stdin[stdin_pos[0]:])
        stdin_pos[0] = len(stdin)
        return sum_data(data, name, named)

    if not args:
        if sum_stdin(None, False):
            rc = 1
        return rc, bytes(out), bytes(err)

    for arg in args:
        if arg == "-":
            if sum_stdin("-", True):
                rc = 1
            continue
        base, perr = path_basename(arg)
        if perr or base in dirs or base in open_errors or base not in files:
            emit_err("cksum: cannot open %s\n" % arg)
            rc = 1
            continue
        if base in read_errors:
            emit_err("cksum: read error: %s\n" % arg)
            rc = 1
            continue
        if sum_data(files[base], arg, True):
            rc = 1
    return rc, bytes(out), bytes(err)


def self_check_models():
    eq("text_encode LF", text_encode(b"hi\n"), bytes([0xE8, 0xE9, 0x8D]))
    eq("text_stdin", text_stdin(b"A\r\n\xff\x8d\x00"), b"A\n\n\x7f\n\x00")
    eq("crc empty", crc_posix(b""), 4294967295)
    eq("crc 123456789", crc_posix(b"123456789"), 930766865)
    eq("crc hello LF", crc_posix(b"hello\n"), 3015617425)
    eq("parse 5", parse_long_model("5"), 5)
    eq("parse +5", parse_long_model("+5"), 5)
    eq("parse space5", parse_long_model(" 5"), 5)
    eq("parse -0", parse_long_model("-0"), 0)
    eq("parse empty", parse_long_model(""), None)
    eq("parse junk", parse_long_model("12x"), None)
    eq("parse hex", parse_long_model("0x10"), None)
    eq("parse max", parse_long_model("2147483647"), 2147483647)
    eq("parse over", parse_long_model("2147483648"), None)
    eq("parse min", parse_long_model("-2147483648"), -2147483648)
    eq("parse under", parse_long_model("-2147483649"), None)
    eq("seq basic", seq_model(["3"]),
       (0, text_encode(b"1\n2\n3\n"), b""))
    eq("seq help", seq_model(["-h"]), (0, b"", text_encode(USAGE_SEQ)))
    eq("seq help after -s", seq_model(["-s", "-h", "3"]),
       (0, b"", text_encode(USAGE_SEQ)))
    eq("seq empty range", seq_model(["5", "1"]), (0, b"", b""))
    eq("seq zero incr", seq_model(["1", "0", "5"]),
       (1, b"", text_encode(b"seq: zero increment\n")))
    eq("seq width", seq_model(["-w", "8", "2", "20"]),
       (0, text_encode(b"08\n10\n12\n14\n16\n18\n20\n"), b""))
    eq("seq neg width", seq_model(["-w", "-9", "2", "10"]),
       (0, text_encode(b"-9\n-7\n-5\n-3\n-1\n01\n03\n05\n07\n09\n"), b""))
    eq("cksum stdin empty", cksum_model([]), (0, text_encode(b"4294967295 0\n"), b""))
    eq("cksum file", cksum_model(["f"], files={"F": b"123456789"}),
       (0, text_encode(b"930766865 9 f\n"), b""))
    eq("cksum missing", cksum_model(["miss"]),
       (1, b"", text_encode(b"cksum: cannot open miss\n")))
    eq("cksum stdin xform",
       cksum_model([], stdin=b"hello\n"),
       (0, text_encode(b"3015617425 6\n"), b""))
    eq("cksum dash twice",
       cksum_model(["-", "-"], stdin=b"a"),
       (0, text_encode(b"%d 1 -\n%d 0 -\n" % (crc_posix(b"a"), 4294967295)), b""))
    eq("cksum read err",
       cksum_model(["bad"], files={"BAD": b"x"}, read_errors={"BAD": 0x27}),
       (1, b"", text_encode(b"cksum: read error: bad\n")))


# ------------------------------------------------------------------ guest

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
        tool = self.bin.name
        d = self.work / ("%s-run%04d" % (tool, self.runs))
        d.mkdir()
        (d / "stdin").write_bytes(stdin)
        cmd = [str(self.harness), str(self.bin), str(d / "stdin"),
               str(d / "stdout"), str(d / "stderr"), str(maxcycles),
               "--arg", tool]
        for a in args:
            cmd += ["--arg", a]
        for name, data in sorted((files or {}).items()):
            p = d / ("r_" + name)
            p.write_bytes(data)
            cmd += ["--rfile", "%s=%s" % (name, p)]
        for name in dirs:
            cmd += ["--dir", name]
        for name, code in sorted((open_errors or {}).items()):
            cmd += ["--open-error", "%s:0x%02X" % (name, code)]
        for name, code in sorted((read_errors or {}).items()):
            cmd += ["--read-error", "%s:0x%02X" % (name, code)]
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
            raise Failure("%s %r: harness rc=%d stderr=%r" %
                          (tool, args, r.returncode, r.stderr[:400]))
        hs = r.stderr
        if b"unimplemented syscall" in hs:
            raise Failure("%s %r: %r" % (tool, args, hs[:400]))
        cleaned = re.sub(rb"^cmdsim: cycles=.*\n?", b"", hs, flags=re.M)
        if cleaned.strip():
            raise Failure("%s %r: harness diagnostic %r" %
                          (tool, args, hs[:400]))
        m = re.search(rb"cmdsim: cycles=(\d+) syscalls=(\d+) "
                      rb"status=(-?\d+)", hs)
        cycles = int(m.group(1)) if m else -1
        syscalls = int(m.group(2)) if m else -1
        log = ""
        if log_path is not None and log_path.exists():
            log = log_path.read_text(encoding="latin1")
        return Result(r.returncode, out, err, cycles, syscalls, log)


def parse_io_log(text):
    reads, writes = [], []
    rx = re.compile(r"^(read|write) fd=(\d+) req=(\d+) trans=(\d+)"
                    r"(?: err=0x([0-9A-Fa-f]+))?$")
    for line in text.splitlines():
        m = rx.match(line)
        if not m:
            continue
        rec = (int(m.group(2)), int(m.group(3)), int(m.group(4)),
               int(m.group(5), 16) if m.group(5) else None)
        (reads if m.group(1) == "read" else writes).append(rec)
    return reads, writes


def run_checked(g, args, **kw):
    res = g.run(list(args), **kw)
    model_kw = {k: v for k, v in kw.items()
                if k in ("stdin", "files", "dirs", "open_errors",
                         "read_errors", "read_error_fd", "write_error_fd")}
    if g.bin.name == "seq":
        mrc, mout, merr = seq_model(list(args),
                                    write_error_fd=kw.get("write_error_fd"))
    else:
        mrc, mout, merr = cksum_model(list(args), **model_kw)
    eq("%s %r rc" % (g.bin.name, args), res.rc, mrc)
    eq("%s %r stdout" % (g.bin.name, args), res.out, mout)
    eq("%s %r stderr" % (g.bin.name, args), res.err, merr)
    return res


# ------------------------------------------------------------------- cases

CASES = []


def case(name):
    def deco(fn):
        CASES.append((name, fn))
        return fn
    return deco


@case("provenance: shipped /bin/seq logged + smoke")
def _(g):
    raw = g.bin.read_bytes()
    print("  provenance /bin/seq size=%d sha256=%s" %
          (len(raw), hashlib.sha256(raw).hexdigest()))
    check(len(raw) > 0, "/bin/seq empty")
    r = run_checked(g, ["3"])
    check(r.cycles > 0 and r.syscalls > 0, "smoke run executed")
    check(all(b & 0x80 for b in r.out), "fd1 text output high-bit")
    check(0x0A not in r.out, "no raw LF in fd1 text output")


@case("seq forms: 1/2/3 args, signs, steps, empty ranges")
def _(g):
    for args in (["5"], ["0"], ["1"], ["-3"], ["2", "5"], ["5", "2"],
                 ["1", "2", "9"], ["9", "-2", "1"], ["5", "-1", "-5"],
                 ["-5", "-1", "-9"], ["5", "1"], ["5", "-1", "9"],
                 ["+"], ["5", "5"], ["0", "0"], ["-2", "-5"],
                 ["10", "3", "10"], ["100", "-1", "95"], ["95", "1", "105"]):
        run_checked(g, args)


@case("seq -w equal width: crossings, negatives, endv rule")
def _(g):
    for args in (["-w", "8", "2", "20"], ["-w", "9", "11"], ["-w", "99", "101"],
                 ["-w", "-9", "2", "10"], ["-w", "10", "-2", "-8"],
                 ["-w", "100", "-1", "98"], ["-w", "5"], ["-w", "-5"],
                 ["-w", "0"], ["-w", "98", "1", "100"], ["-w", "5", "2", "9"],
                 ["-w", "1", "1000", "3"], ["-w", "-100", "7", "-100"]):
        run_checked(g, args)


@case("seq -s separator: separate/attached/empty/repeated")
def _(g):
    for args in (["-s", ",", "3"], ["-s,", "3"], ["-s", "", "3"],
                 ["-s", "::", "1", "3", "5"], ["-s", ",", "-s", ";", "3"],
                 ["-s,", "-w", "8", "10"], ["-s", " ", "2", "4"],
                 ["-s", "-w", "3"], ["-s-w", "3"], ["-s", "--", "3"],
                 ["-w", "-s", ",", "7", "9"]):
        run_checked(g, args)


@case("seq help precedence and -- / dash-digit option stops")
def _(g):
    for args in (["-h"], ["--help"], ["-h", "5"], ["--help", "5"],
                 ["-s", "-h", "3"], ["-s", "--help", "3"], ["-w", "-h"],
                 ["-5", "-h"], ["5", "-h"], ["--", "-5"], ["--", "5"],
                 ["--", "-h"], ["-w", "--", "-3"], ["-w", "--help"]):
        run_checked(g, args)


@case("seq errors: counts, unknown, missing -s arg, bad numbers")
def _(g):
    for args in ([], ["--"], ["-w"], ["-s"], ["-w", "-s"], ["-x", "3"],
                 ["-"], [""], ["1", "2", "3", "4"], ["abc"], ["12x"],
                 ["0x10"], ["5 "], [" 5x"], ["+"], ["-"], ["1.5"],
                 ["2147483648"], ["-2147483649"], ["99999999999999999999"],
                 ["1", "0", "5"], ["0", "0", "0"], ["5", "-w"],
                 ["5", "-s", ",", "9"], ["-s"], ["-q"]):
        run_checked(g, args)


@case("seq number forms strtol accepts + long edges")
def _(g):
    for args in (["+3"], [" 3"], ["\t3"], ["+2", "+4"], ["007"],
                 ["2147483647", "2147483647"], ["2147483645", "2147483647"],
                 ["-2147483648"], ["-2147483648", "-2147483646"],
                 ["2147483647", "-1", "2147483645"], ["-0"], ["+0"],
                 ["0", "2147483647", "2147483647"]):
        run_checked(g, args)


@case("seq output volume across 512 B flush and write errors")
def _(g):
    run_checked(g, ["1", "300"])
    run_checked(g, ["-w", "1", "200"])
    run_checked(g, ["1", "511"])
    run_checked(g, ["3"], write_error_fd=(1, 0x27))
    run_checked(g, ["1", "300"], write_error_fd=(1, 0x27))
    run_checked(g, ["5", "1"], write_error_fd=(1, 0x27))
    run_checked(g, [], write_error_fd=(2, 0x27))
    run_checked(g, ["abc"], write_error_fd=(2, 0x27))
    run_checked(g, ["-h"], write_error_fd=(2, 0x27))
    run_checked(g, ["50"], write_chunk=(1, 7))


@case("provenance: shipped /bin/cksum logged + smoke")
def _(g):
    raw = g.bin.read_bytes()
    print("  provenance /bin/cksum size=%d sha256=%s" %
          (len(raw), hashlib.sha256(raw).hexdigest()))
    check(len(raw) > 0, "/bin/cksum empty")
    r = run_checked(g, [], stdin=b"hello\n")
    check(r.cycles > 0 and r.syscalls > 0, "smoke run executed")
    check(all(b & 0x80 for b in r.out), "fd1 text output high-bit")


@case("cksum stdin: empty/short/all-bytes/long, text transform")
def _(g):
    for data in (b"", b"x", b"hello\n", b"123456789", bytes(range(256)),
                 b"A\r\nB\rC\n\xff\x8d\x80\x00", b"z" * 600,
                 b"\x00\x01\x7f\x80\xff" * 40, b"no newline at end"):
        run_checked(g, [], stdin=data)
        run_checked(g, ["-"], stdin=data)


@case("cksum files: raw bytes, sizes, multiple, dash reuse")
def _(g):
    blob = bytes(range(256)) * 3
    run_checked(g, ["f1"], files={"f1": blob})
    run_checked(g, ["a", "b"], files={"a": b"one", "b": b""})
    run_checked(g, ["-", "-"], stdin=b"abc\n")
    run_checked(g, ["f", "-", "g"], files={"f": b"F", "g": b"GG"},
                stdin=b"mid")
    for n in (0, 1, 255, 256, 511, 512, 513, 1024, 2048):
        run_checked(g, ["f"], files={"f": b"q" * n})
    run_checked(g, ["sub/f"], files={"f": b"pathdata"})
    run_checked(g, ["f"], files={"f": blob}, read_chunk=(3, 13))


@case("cksum errors: missing/dir/empty/dashlike names keep going")
def _(g):
    run_checked(g, ["miss"])
    run_checked(g, ["miss", "ok", "gone"], files={"ok": b"data"})
    run_checked(g, ["d"], dirs=("d",))
    run_checked(g, [""])
    run_checked(g, ["-h"])
    run_checked(g, ["--help"])
    run_checked(g, ["--"])
    run_checked(g, ["-x"], files={"-x": b"dashfile"})
    run_checked(g, ["ok", "miss", "ok"], files={"ok": b"same"})


@case("cksum injected open/read errors and fd errors")
def _(g):
    run_checked(g, ["bad"], files={"bad": b"x"},
                open_errors={"bad": 0x27})
    run_checked(g, ["bad"], files={"bad": b"x"},
                read_errors={"bad": 0x27})
    run_checked(g, ["bad", "ok"], files={"bad": b"x", "ok": b"y"},
                read_errors={"bad": 0x27})
    run_checked(g, [], stdin=b"data", read_error_fd=(0, 0x27))
    run_checked(g, ["-"], stdin=b"data", read_error_fd=(0, 0x27))
    run_checked(g, ["f"], files={"f": b"data"}, write_error_fd=(1, 0x27))
    run_checked(g, ["miss"], write_error_fd=(2, 0x27))
    run_checked(g, ["f"], files={"f": b"data"}, write_error_fd=(2, 0x27),
                read_chunk=(3, 5))


@case("cksum log-I/O pins: file 512 B reads, stdin 256 B refills")
def _(g):
    r = run_checked(g, ["f"], files={"f": b"y" * 1500}, log_io=True)
    reads, _writes = parse_io_log(r.log)
    check(reads and all(req == 512 for _fd, req, _t, _e in reads),
          "file read requests are 512 B: %r" % (reads[:3],))
    r = run_checked(g, [], stdin=b"y" * 600, log_io=True)
    reads, _writes = parse_io_log(r.log)
    check(reads and all(req == 256 for _fd, req, _t, _e in reads),
          "stdin refill requests are 256 B: %r" % (reads[:3],))


def compile_harness(work):
    if not HARNESS.is_file():
        raise SetupError("missing harness %s" % HARNESS)
    vr = ROOT / "tools" / "vendor" / "vrEmu6502" / "src"
    exe = work / "cmdsim"
    cmd = ["gcc", "-std=gnu99", "-O2", "-Wall", "-Wextra", "-Werror",
           "-Wno-error=maybe-uninitialized", "-DVR_EMU_6502_STATIC",
           "-I", str(vr), "-o", str(exe), str(HARNESS),
           str(vr / "vrEmu6502.c")]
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
       "suite lives in scripts/host-tests.d for drop-in discovery")
    src = suite.read_text(encoding="utf-8", errors="replace")
    body = "\n".join(src.splitlines()[1:])
    ck(not re.search("/usr/" + "bin/", body),
       "no host usr-bin oracle marker")
    ck(not re.search("shutil" + r"\.which\b", body), "no which lookup")
    head10 = "\n".join(src.splitlines()[:10])
    ck(not re.search(r"^# a2-host-only:\s*yes", head10, re.M),
       "card-dependent suite does not opt into --host-only")
    ck("--cardless" in src and "A2_ALLOW_SKIP" in src,
       "cardless structural mode and explicit SKIP guard present")
    ck("def seq_model(" in src and "def cksum_model(" in src and
       "def crc_posix(" in src and "def parse_long_model(" in src,
       "independent source-derived models present")
    ck('TOOLS = ("seq", "cksum")' in src, "seq+cksum scope present")
    ck("sha256=%s" in src and "provenance" in src,
       "provenance logged, not fatal-pinned")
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
    markers = ("SYSCALL_PC 0xFF00", "SYS_OPEN", "SYS_READ", "SYS_WRITE",
               "case 0xC8:", "case 0xCA:", "case 0xCB:", "case 0xCC:",
               "--rfile", "--dir", "--open-error", "--read-error",
               "--read-error-fd", "--write-error-fd", "--read-chunk",
               "--write-chunk", "--log-io", "--log", "vrEmu6502")
    ck(HARNESS.is_file(), "tracked cmdsim harness present: %s" % HARNESS.name)
    htext = HARNESS.read_text(encoding="utf-8", errors="replace") \
        if HARNESS.is_file() else ""
    for marker in markers:
        ck(marker in htext, "cmdsim_a2_3188 marker: %s" % marker)
    work_root = ROOT / "build" / "tmp"
    work_root.mkdir(parents=True, exist_ok=True)
    work = Path(tempfile.mkdtemp(prefix="a2-3892-cardless-",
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
        print("A2-3892: FAIL (%d cardless structural failures)" % failed)
        return 1
    print("SUMMARY: %d cardless structural checks passed; shipped-binary "
          "behavioral suite SKIPPED (no staged card; 0 guest runs, "
          "0 MAME boots)" % len(checks))
    print("A2-3892: SKIP (cardless structural stage passed; shipped-binary "
          "behavioral suite skipped without a staged card)")
    # A2_ALLOW_SKIP: explicit --cardless structural-stage contract; never PASS.
    return 0


# ------------------------------------------------------------- card stage

def find_card(path):
    if path:
        p = Path(path)
        return p if p.is_file() else None
    return CARD_DEFAULT if CARD_DEFAULT.is_file() else None


def extract_bins(card, work):
    a2minix = ROOT / "build" / "tools" / "a2minix"
    if not a2minix.is_file():
        raise SetupError("missing build/tools/a2minix; build the card "
                         "tools first")
    listing = subprocess.run([str(a2minix), "ls", str(card), "/bin"],
                             capture_output=True, text=True)
    if listing.returncode != 0:
        raise SetupError("a2minix ls failed: %s" % listing.stderr.strip())
    names = set(listing.stdout.split())
    bindir = work / "bin"
    bindir.mkdir()
    bins = {}
    for tool in TOOLS:
        if tool not in names:
            raise SetupError("/bin/%s is not present on %s" % (tool, card))
        dst = bindir / tool
        with open(dst, "wb") as fh:
            r = subprocess.run([str(a2minix), "cat", str(card),
                                "/bin/" + tool], stdout=fh,
                               stderr=subprocess.PIPE)
        if r.returncode != 0:
            raise SetupError("a2minix cat /bin/%s failed: %s" %
                             (tool, r.stderr.decode("latin1")[:200]))
        bins[tool] = dst
    return bins


def main(argv=None):
    ap = argparse.ArgumentParser(
        description="A2-3892 shipped 65C02 seq/cksum option and edge suite")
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
        bins = None
        card = None
        card_sha = None
        if args.bin_dir:
            bd = Path(args.bin_dir)
            if not bd.is_dir():
                raise SetupError("--bin-dir is not a directory: %s" % bd)
            bins = {}
            for tool in TOOLS:
                p = bd / tool
                if not p.is_file():
                    raise SetupError("missing %s in --bin-dir" % p)
                bins[tool] = p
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
            print("A2-3892 card: %s size=%d sha256=%s" %
                  (card, card.stat().st_size, card_sha))
        self_check_models()
        print("A2-3892 oracle: independent source-model self-check PASS")
        work_root = ROOT / "build" / "tmp"
        work_root.mkdir(parents=True, exist_ok=True)
        work = Path(tempfile.mkdtemp(prefix="a2-3892-", dir=str(work_root)))
        try:
            if bins is None:
                bins = extract_bins(card, work)
            harness = compile_harness(work)
            guests = {t: Guest(bins[t], harness, work) for t in TOOLS}
            failures = []
            total_runs = 0
            for name, fn in CASES:
                tool = "cksum" if "cksum" in name else "seq"
                g = guests[tool]
                before = g.runs
                try:
                    fn(g)
                    print("PASS %-66s %2d runs" % (name, g.runs - before))
                except Exception as exc:
                    failures.append((name, str(exc)))
                    print("FAIL %-66s %2d runs" % (name, g.runs - before))
                    print("     %s" % str(exc).replace("\n", "\n     "))
                total_runs += g.runs - before
                if g.runs <= before:
                    failures.append((name, "case executed zero guest runs"))
            if card is not None and card_sha is not None:
                after = hashlib.sha256(card.read_bytes()).hexdigest()
                check(after == card_sha, "source card was modified")
            if failures:
                print("SUMMARY: %d cases, %d guest runs, %d failed, "
                      "0 MAME boots" % (len(CASES), total_runs,
                                        len(failures)))
                print("A2-3892: FAIL (%d failed cases)" % len(failures))
                return 1
            print("SUMMARY: %d cases, %d shipped-binary guest runs, "
                  "0 failed, 0 MAME boots" % (len(CASES), total_runs))
            print("A2-3892: PASS (%d cases, %d guest runs, 0 MAME boots; "
                  "shipped /bin/seq + /bin/cksum)" % (len(CASES), total_runs))
            return 0
        finally:
            if args.keep:
                print("work dir kept: %s" % work)
            else:
                shutil.rmtree(work, ignore_errors=True)
    except SetupError as exc:
        print("A2-3892: SETUP ERROR: %s" % exc, file=sys.stderr)
        return 2
    except Failure as exc:
        print("A2-3892: FAIL: %s" % exc, file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
