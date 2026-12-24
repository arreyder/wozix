#!/usr/bin/env python3
"""A2-3639: shipped 65C02 command option/edge suite for /bin/tee and
/bin/od on maux-direct-workstation.hdv (P1-COMMAND-OPTION-TEST-COVERAGE).

New dedicated coverage for od (previously uncovered) and extended
option/edge coverage for tee beyond the basic A2-3051 cases in
scripts/test-cmdsim.py (copy/two-files/truncate/append/usage/cap/-i/
bad-destination/empty):
  * tee  -- binary stdin copy to stdout + each named file, -a append
            vs default truncate, -i, clusters (-ai/-ia/-ax), --,
            exactly-5 boundary, usage/too-many (5-file cap), '-'
            literal operand, -h/--help pins, regular-file stdin,
            and per-file open failure (both modes, incl. all-fail)
            that keeps the copy to stdout/other files with exit 1.
  * od   -- default hex bytes, legacy -b/-c/-x rows in fixed x,b,c
            order, -A d/o/n/x offset bases, -j skip / -N limit
            (attached and separate, bad/missing operands), -t type
            specs (x1/o1/x2/u1/d1, -d/-o/-s), repeated-row `*`
            collapse and -v, stdin vs file, usage exits.

The suite extracts the actual shipped binaries from the workstation
card with build/tools/a2minix, pins size + SHA-256 provenance,
compiles the tracked cmdsim harness
(os/maux/direct/test/cmdsim_a2_3204.c), and executes every fixture
under vrEmu6502.  Stdout/stderr/exit status and the final virtual
file set are compared against independent source-derived Python
models (tee.s / od.s+odrow.s+odtype.s contracts); no host tee/od is
used as an oracle.  CMDSIM_STDIN_PIPE models pipe stdin.

Pinned quirks (a correct native fix must update these deliberately):
  * OD-NUM-16BIT-WRAP -- -j/-N parse into 16 bits (odrow.s
    OD_PARSENUM/OD_MUL10ADD), so -j 65536 wraps to skip 0.
  * OD-DASH-OPERAND -- "-" is not stdin for od: getopt stops and
    "-" is opened as a file, failing "od: cannot open -" rc 1.
  * TEE-NO-HELP -- tee has no -h/--help: both are usage rc 2.

The cardless structural stage (--cardless) validates tracked wiring,
compiles the cmdsim harness and self-checks the models; without a
staged card it reports SKIP (never PASS) and runs 0 guest binaries
and 0 MAME boots.

Usage: test-a2-3639-cmd-opt.py [--card HDV] [--bin-dir DIR]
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
HARNESS = ROOT / "os" / "maux" / "direct" / "test" / "cmdsim_a2_3204.c"
TOOLS = ("tee", "od")

PINNED = {
    "tee": (2757, "4a422d24e64fd62587660ba78dfbdee6e285d7351995772d379e52a618d8c022"),
    "od": (4024, "563c9abc7a486740ac70327529ed825f160ec86e4a6c92346b8cbcf7a73005c8"),
}

KNOWN_GAPS = (
    ("OD-NUM-16BIT-WRAP", "-j/-N values wrap modulo 65536 in OD_PARSENUM"),
    ("OD-DASH-OPERAND", "od '-' operand is opened as a file, not stdin"),
    ("TEE-NO-HELP", "tee -h/--help are usage errors rc 2"),
)


class Failure(AssertionError):
    pass


class SetupError(RuntimeError):
    pass


class Result:
    def __init__(self, rc, out, err, files, wfiles, cycles):
        self.rc = rc
        self.out = out
        self.err = err
        self.files = files
        self.wfiles = wfiles
        self.cycles = cycles


def check(cond, msg):
    if not cond:
        raise Failure(msg)


def eq(what, got, want):
    if got != want:
        raise Failure("%s mismatch:\n  got  %r\n  want %r" % (what, got, want))


def maux_encode(text):
    """Model liba text output: bit 7 set, LF/CR -> $8D."""
    if isinstance(text, str):
        text = text.encode("ascii")
    return bytes(0x8D if c in (0x0A, 0x0D) else (c | 0x80) for c in text)


def maux_line(text):
    return maux_encode(text) + b"\x8D"


def final_segment(name):
    """cmdsim mli_path(): final path segment, 7-bit ProDOS, uppercased
    lookup; dump files surface under the supplied (lower) name."""
    if isinstance(name, bytes):
        raw = bytes(b & 0x7F for b in name)
        return raw.split(b"/")[-1].upper().decode("latin1")
    seg = name.split("/")[-1]
    seg = "".join(chr(ord(ch) & 0x7F) for ch in seg)
    return seg.upper()


# ------------------------------------------------------------------- tee

TEE_USAGE = maux_line("usage: tee [-ai] file...")
TEE_TOO_MANY = maux_line("tee: too many files (max 5)")


def tee_model(args, stdin=b"", files=None, wfiles=None, dirs=()):
    files = files or {}
    wfiles = wfiles or {}
    final = {}
    for mapping in (files, wfiles):
        for name, data in mapping.items():
            final[name] = bytes(data)
    append = False
    operands = []
    i = 0
    end_opts = False
    while i < len(args):
        a = args[i]
        if end_opts or not a.startswith("-") or a == "-":
            operands.extend(args[i:])
            break
        if a == "--":
            end_opts = True
            i += 1
            continue
        body = a[1:]
        if not body or any(c not in "ai" for c in body):
            return 2, b"", TEE_USAGE, final
        if "a" in body:
            append = True
        i += 1
    if not operands:
        return 2, b"", TEE_USAGE, final
    if len(operands) > 5:
        return 2, b"", TEE_TOO_MANY, final
    dirsegs = {final_segment(d).lower() for d in dirs}
    err = b""
    status = 0
    for name in operands:
        seg = final_segment(name)
        key = seg.lower()
        if key in dirsegs:
            err += maux_encode("tee: cannot open " + name) + b"\x8D"
            status = 1
            continue
        if append and key in final:
            final[key] = final[key] + stdin
        else:
            final[key] = bytes(stdin)
    return status, bytes(stdin), err, final


# -------------------------------------------------------------------- od

OD_USAGE = maux_line("usage: od [-bcxdosv][-AtjN x][file]")
OD_SIZES = {"1": 1, "2": 2, "4": 4, "C": 1, "S": 2, "I": 4, "L": 4}
OD_DIGITS = {  # (kind, size) -> digits, odtype.s OD_DIGITS widths
    ("x", 1): 2, ("x", 2): 4, ("x", 4): 8,
    ("o", 1): 3, ("o", 2): 6, ("o", 4): 11,
    ("u", 1): 3, ("u", 2): 5, ("u", 4): 10,
    ("d", 1): 4, ("d", 2): 6, ("d", 4): 11,
    ("a", 1): 3, ("c", 1): 3, ("k", 1): 1,
}


def od_parse_num(text):
    """odrow.s OD_PARSENUM: unsigned decimal only, 16-bit wrap."""
    if not text or any(c < "0" or c > "9" for c in text):
        return None
    value = 0
    for c in text:
        value = (value * 10 + (ord(c) - 48)) & 0xFFFF
    return value


def od_parse_type(text, specs):
    """odtype.s OD_TPARSE grammar; appends (kind, size) to specs."""
    if not text:
        return False
    i = 0
    while i < len(text):
        kind = text[i]
        i += 1
        if kind in "ac":
            specs.append((kind, 1))
            continue
        if kind not in "xdou":
            return False
        size = 4
        if i < len(text) and text[i] in OD_SIZES:
            size = OD_SIZES[text[i]]
            i += 1
            if i < len(text) and "0" <= text[i] <= "9":
                return False
        elif i < len(text) and "0" <= text[i] <= "9":
            return False
        specs.append((kind, size))
    return len(specs) > 0


def od_format_value(kind, size, chunk):
    """One unit, little-endian, zero-extended; d is signed."""
    chunk = chunk + b"\x00" * (size - len(chunk))
    value = int.from_bytes(chunk[:size], "little")
    if kind == "x":
        return "%0*X" % (OD_DIGITS[(kind, size)], value)
    if kind == "o":
        return ("%0" + str(OD_DIGITS[(kind, size)]) + "o") % value
    if kind == "u":
        return str(value)
    if kind == "d":
        bits = size * 8
        if value >= (1 << (bits - 1)):
            value -= 1 << bits
        return str(value)
    if kind == "k":
        b = chunk[0] & 0x7F
        return chr(b) if 0x20 <= b <= 0x7E else "."
    if kind == "c":
        return od_c_escape(chunk[0])
    return od_a_escape(chunk[0])


OD_ESCTAB = {0: "0", 7: "a", 8: "b", 9: "t", 10: "n", 11: "v",
             12: "f", 13: "r"}
OD_ANAMES = (
    "nul", "soh", "stx", "etx", "eot", "enq", "ack", "bel", " bs",
    " ht", " nl", " vt", " ff", " cr", " so", " si", "dle", "dc1",
    "dc2", "dc3", "dc4", "nak", "syn", "etb", "can", " em", "sub",
    "esc", " fs", " gs", " rs", " us", " sp", "del",
)


def od_c_escape(b):
    """odtype.s OD_FCHAR: C escapes on the stripped byte, printable
    as itself, else three octal digits of the RAW byte."""
    lo = b & 0x7F
    if lo < 14 and lo in OD_ESCTAB:
        return "\\" + OD_ESCTAB[lo]
    if 0x20 <= lo <= 0x7E:
        return chr(lo)
    return "%03o" % b


def od_a_escape(b):
    """odtype.s OD_FNAME: XCU names for stripped 0-32 and 127."""
    lo = b & 0x7F
    if lo <= 32:
        return OD_ANAMES[lo]
    if lo == 127:
        return OD_ANAMES[33]
    return chr(lo)


def od_offset(base, offset):
    if base == "n":
        return ""
    if base == "d":
        return "%05d" % offset
    if base == "o":
        return "%06o" % offset
    return "%04X" % (offset & 0xFFFF)


def od_model(args, stdin=b"", files=None, wfiles=None, dirs=()):
    files = files or {}
    final = {name: bytes(data) for name, data in files.items()}
    want = {"b": False, "c": False, "x": False}
    specs = []          # -t / -d / -o / -s specs, argv order
    align = False
    verbose = False
    abase = "x"
    skip = 0
    limit = None
    operands = []
    i = 0
    end_opts = False
    while i < len(args):
        a = args[i]
        if end_opts or not a.startswith("-") or a == "-":
            operands.extend(args[i:])
            break
        if a == "--":
            end_opts = True
            i += 1
            continue
        body = a[1:]
        if not body:
            return 2, b"", OD_USAGE, final
        j = 0
        consumed_next = False
        bad = False
        while j < len(body):
            c = body[j]
            if c in "bcx":
                want[c] = True
                j += 1
            elif c == "v":
                verbose = True
                j += 1
            elif c in "dos":
                kind = {"d": "u", "o": "o", "s": "d"}[c]
                specs.append((kind, 2))
                align = True
                j += 1
            elif c in "AtjN":
                if j + 1 < len(body):
                    optarg = body[j + 1:]
                elif i + 1 < len(args):
                    optarg = args[i + 1]
                    consumed_next = True
                else:
                    optarg = None
                if optarg is None:
                    bad = True
                    break
                if c == "A":
                    if len(optarg) != 1 or optarg not in "doxn":
                        bad = True
                        break
                    abase = optarg
                elif c == "t":
                    align = True
                    if not od_parse_type(optarg, specs):
                        bad = True
                        break
                elif c == "j":
                    value = od_parse_num(optarg)
                    if value is None:
                        bad = True
                        break
                    skip = value
                else:
                    value = od_parse_num(optarg)
                    if value is None:
                        bad = True
                        break
                    limit = value
                j = len(body)
            else:
                bad = True
                break
        if bad:
            return 2, b"", OD_USAGE, final
        i += 2 if consumed_next else 1
    if len(operands) > 1:
        return 2, b"", OD_USAGE, final
    # Resolve input bytes.
    if operands:
        name = operands[0]
        seg = final_segment(name)
        data = None
        for key, value in files.items():
            if final_segment(key) == seg:
                data = value
                break
        if data is None:
            err = maux_encode("od: cannot open " + name) + b"\x8D"
            return 1, b"", err, final
    else:
        data = bytes(stdin)
    # Spec list: legacy letters (fixed x,b,c order) unless any
    # align spec was given; default alone is -x.
    if align:
        layout = specs
    else:
        layout = []
        if want["x"] or not (want["b"] or want["c"] or want["x"]):
            layout.append(("x", 1))
        if want["b"]:
            layout.append(("o", 1))
        if want["c"]:
            layout.append(("k", 1))
    # odtype.s OD_TSETUP widths: natural block width per spec is
    # k*(1+digits) with k = BIGSZ/size; under ALIGN every spec is
    # stretched to the widest natural block (WBLK) distributed at
    # ceil(WBLK*j/k) boundaries, cycling per block.
    bigsz = max((size for _k, size in layout), default=1)
    spec_widths = []
    natural = []
    for kind, size in layout:
        kk = bigsz // size
        natural.append(kk * (1 + OD_DIGITS[(kind, size)]))
    wblk = max(natural) if natural else 0
    for si, (kind, size) in enumerate(layout):
        kk = bigsz // size
        total = wblk if align else natural[si]
        bounds = []
        acc = 0
        prev = 0
        for j in range(1, kk + 1):
            acc += total
            boundary = -(-acc // kk)
            bounds.append(boundary - prev)
            prev = boundary
        spec_widths.append(bounds)
    offset = skip
    if skip:
        data = data[skip:] if skip <= len(data) else b""
    if limit is not None:
        data = data[:limit]
    lines = []
    prevrow = None
    suppressed = False
    pos = 0
    while pos < len(data):
        row = data[pos:pos + 16]
        if len(row) == 16 and prevrow is not None and row == prevrow \
                and not verbose:
            if not suppressed:
                lines.append("*")
                suppressed = True
            pos += 16
            offset += 16
            continue
        if len(row) == 16:
            prevrow = row
            suppressed = False
        for si, (kind, size) in enumerate(layout):
            if align and si > 0:
                off = " " * len(od_offset(abase, offset)) \
                    if abase != "n" else ""
                # blank offset column keeps the base width
                if abase == "x":
                    off = "    "
                elif abase == "d":
                    off = "     "
                elif abase == "o":
                    off = "      "
            else:
                off = od_offset(abase, offset)
            fields = ""
            n = len(row)
            widths = spec_widths[si]
            for ui in range(0, (n + size - 1) // size):
                width = widths[ui % len(widths)]
                fields += od_format_value(
                    kind, size, row[ui * size:(ui + 1) * size]).rjust(width)
            lines.append(off + fields)
        pos += len(row)
        offset += len(row)
    lines.append(od_offset(abase, offset))
    out = maux_encode("".join(line + "\n" for line in lines))
    return 0, out, b"", final


MODELS = {"tee": tee_model, "od": od_model}


# ------------------------------------------------------------------ guest

class Guest:
    def __init__(self, bins, harness, work):
        self.bins = bins
        self.harness = harness
        self.work = work
        self.runs = 0

    def run(self, tool, args, stdin=b"", files=None, wfiles=None, dirs=(),
            pipe=True, maxcycles=200000000):
        self.runs += 1
        d = self.work / ("run%04d-%s" % (self.runs, tool))
        d.mkdir()
        (d / "stdin").write_bytes(stdin)
        cmd = [
            str(self.harness), str(self.bins[tool]), str(d / "stdin"),
            str(d / "stdout"), str(d / "stderr"), str(maxcycles),
        ]
        for a in [tool] + list(args):
            cmd += ["--arg", a]
        for name, data in sorted((files or {}).items()):
            p = d / ("r_" + name)
            p.write_bytes(data)
            cmd += ["--rfile", "%s=%s" % (name, p)]
        wpaths = {}
        for name, data in sorted((wfiles or {}).items()):
            p = d / ("w_" + name)
            p.write_bytes(data)
            wpaths[name] = p
            cmd += ["--wfile", "%s=%s" % (name, p)]
        for name in dirs:
            cmd += ["--dir", name]
        dumpdir = d / "dump"
        dumpdir.mkdir()
        cmd += ["--dumpdir", str(dumpdir)]
        env = dict(os.environ)
        env.pop("CMDSIM_TRACE", None)
        if pipe:
            env["CMDSIM_STDIN_PIPE"] = "1"
        else:
            env.pop("CMDSIM_STDIN_PIPE", None)
        r = subprocess.run(cmd, capture_output=True, timeout=120, env=env)
        out = (d / "stdout").read_bytes() if (d / "stdout").exists() else b""
        err = (d / "stderr").read_bytes() if (d / "stderr").exists() else b""
        if r.returncode in (124, 125):
            raise Failure("%s %r: harness rc=%d stderr=%r" %
                          (tool, args, r.returncode, r.stderr[:400]))
        if b"unimplemented syscall" in r.stderr or b"cmdsim:" in r.stderr.replace(
                b"cmdsim: cycles=", b""):
            raise Failure("%s %r: harness diagnostic: %r" %
                          (tool, args, r.stderr[:400]))
        m = re.search(rb"cmdsim: cycles=(\d+)", r.stderr)
        cycles = int(m.group(1)) if m else -1
        wout = {}
        for name, p in wpaths.items():
            wout[name] = p.read_bytes() if p.exists() else None
        files_out = {}
        for p in sorted(dumpdir.iterdir()):
            if p.is_file():
                files_out[p.name] = p.read_bytes()
        return Result(r.returncode, out, err, files_out, wout, cycles)


def run_checked(g, tool, args, stdin=b"", files=None, wfiles=None, dirs=(),
                pipe=True):
    files = files or {}
    wfiles = wfiles or {}
    res = g.run(tool, list(args), stdin=stdin, files=files, wfiles=wfiles,
                dirs=dirs, pipe=pipe)
    mrc, mout, merr, mfiles = MODELS[tool](
        list(args), stdin=stdin, files=files, wfiles=wfiles, dirs=dirs)
    eq("%s %r exit status" % (tool, list(args)), res.rc, mrc)
    eq("%s %r stdout" % (tool, list(args)), res.out, mout)
    eq("%s %r stderr" % (tool, list(args)), res.err, merr)
    eq("%s %r final files" % (tool, list(args)), res.files, mfiles)
    for name in wfiles:
        eq("%s %r wfile %s" % (tool, list(args), name),
           res.wfiles[name], mfiles.get(name))
    return res


# -------------------------------------------------------------- self-check

def self_check_models():
    rc, out, err, fl = tee_model(["out"], stdin=b"hi\n",
                                  wfiles={"out": b"OLDLONGER"})
    eq("tee truncate self-check", (rc, out, err, fl),
       (0, b"hi\n", b"", {"out": b"hi\n"}))
    rc, out, err, fl = tee_model(["-a", "out"], stdin=b"new\n",
                                  wfiles={"out": b"OLD\n"})
    eq("tee append self-check", fl, {"out": b"OLD\nnew\n"})
    rc, out, err, fl = tee_model(["a", "b", "c", "d", "e", "f"],
                                  stdin=b"x\n")
    eq("tee too-many self-check", (rc, err), (2, TEE_TOO_MANY))
    rc, out, err, fl = tee_model(["out", "ok"], stdin=b"d\n", dirs=("out",),
                                  wfiles={"ok": b""})
    eq("tee open-fail self-check", (rc, out, err, fl),
       (1, b"d\n", maux_encode("tee: cannot open out") + b"\x8D",
        {"ok": b"d\n"}))
    rc, out, err, fl = od_model([], stdin=b"AB")
    eq("od default self-check", (rc, out, err),
       (0, maux_encode("0000 41 42\n0002\n"), b""))
    rc, out, err, fl = od_model(["-b"], stdin=b"\x00\xff")
    eq("od -b self-check", out, maux_encode("0000 000 377\n0002\n"))
    rc, out, err, fl = od_model(["-c"], stdin=b"A\x00\xc1")
    eq("od -c self-check", out, maux_encode("0000 A . A\n0003\n"))
    rc, out, err, fl = od_model(["-A", "n"], stdin=b"A")
    eq("od -A n self-check", out, maux_encode(" 41\n\n"))
    rc, out, err, fl = od_model(["-j", "65536"], stdin=b"A")
    eq("od num-wrap self-check", out, maux_encode("0000 41\n0001\n"))
    rc, out, err, fl = od_model(["-"], stdin=b"A")
    eq("od dash self-check", (rc, err),
       (1, maux_encode("od: cannot open -") + b"\x8D"))
    rc, out, err, fl = od_model([], stdin=b"A" * 32)
    eq("od collapse self-check", out,
       maux_encode("0000" + " 41" * 16 + "\n*\n0020\n"))


# ------------------------------------------------------------------- cases

CASES = []


def case(name, tool):
    def deco(fn):
        CASES.append((name, tool, fn))
        return fn
    return deco


@case("provenance: shipped /bin/{tee,od}", "all")
def _(g):
    for t in TOOLS:
        p = g.bins[t]
        check(p.is_file(), "missing extracted /bin/%s" % t)
        raw = p.read_bytes()
        sha = hashlib.sha256(raw).hexdigest()
        n, h = PINNED[t]
        check(len(raw) == n and sha == h,
              "/bin/%s provenance mismatch: size=%d sha256=%s" %
              (t, len(raw), sha))
        print("  provenance /bin/%-4s size=%-5d sha256=%s" % (t, len(raw), sha))


@case("tee: copy to stdout+file, binary and CR/LF/$8D bytes raw", "tee")
def _(g):
    run_checked(g, "tee", ["out"], stdin=b"hello\n",
                wfiles={"out": b""})
    run_checked(g, "tee", ["out"], stdin=b"a\x00b\xff\x8d\r\n\x01",
                wfiles={"out": b"OLD"})
    run_checked(g, "tee", ["out"], stdin=b"no newline at end",
                wfiles={"out": b""})
    run_checked(g, "tee", ["out"], stdin=b"", wfiles={"out": b"OLDLONGER"})


@case("tee: truncate default vs -a append (separate/cluster/-i)", "tee")
def _(g):
    run_checked(g, "tee", ["-a", "out"], stdin=b"new\n",
                wfiles={"out": b"OLD\n"})
    run_checked(g, "tee", ["-a", "out"], stdin=b"new\n",
                files={"out": b"OLD\n"})
    run_checked(g, "tee", ["-a", "fresh"], stdin=b"x\n")
    run_checked(g, "tee", ["-i", "out"], stdin=b"x\n",
                wfiles={"out": b""})
    run_checked(g, "tee", ["-ai", "out"], stdin=b"x\n",
                wfiles={"out": b"O"})
    run_checked(g, "tee", ["-ia", "out"], stdin=b"x\n",
                wfiles={"out": b"O"})


@case("tee: multiple files, exactly 5 ok, -- and '-' literal operand", "tee")
def _(g):
    run_checked(g, "tee", ["outx", "outy"], stdin=b"multi\n",
                wfiles={"outx": b"", "outy": b"OLD"})
    run_checked(g, "tee", ["a", "b", "c", "d", "e"], stdin=b"five\n",
                wfiles={n: b"" for n in "abcde"})
    run_checked(g, "tee", ["--", "out"], stdin=b"dash\n",
                wfiles={"out": b""})
    run_checked(g, "tee", ["-"], stdin=b"dashfile\n", wfiles={"-": b""})


@case("tee: usage rc 2 (none, -a only, unknown, -h/--help pin)", "tee")
def _(g):
    for args in ([], ["-a"], ["-i"], ["-x", "out"], ["-h"], ["--help"],
                 ["-ai"], ["-ax", "out"]):
        r = run_checked(g, "tee", args, stdin=b"x\n",
                        wfiles={"out": b""})
        eq("tee usage %r" % (args,), (r.rc, r.out, r.err),
           (2, b"", TEE_USAGE))


@case("tee: >5 files rc 2 too-many, no copy; 600-byte no-truncation", "tee")
def _(g):
    r = run_checked(g, "tee", ["a", "b", "c", "d", "e", "f"],
                    stdin=b"x\n", wfiles={n: b"" for n in "abcdef"})
    eq("tee too-many", (r.rc, r.out, r.err), (2, b"", TEE_TOO_MANY))
    big = b"x" * 600 + b"\n"
    run_checked(g, "tee", ["out"], stdin=big, wfiles={"out": b""})


@case("tee: open failure keeps stdout+other files, rc 1 (both modes)",
      "tee")
def _(g):
    run_checked(g, "tee", ["out", "ok"], stdin=b"data\n",
                wfiles={"ok": b""}, dirs=("out",))
    run_checked(g, "tee", ["-a", "out", "ok"], stdin=b"data\n",
                wfiles={"ok": b"O"}, dirs=("out",))
    run_checked(g, "tee", ["out"], stdin=b"data\n", dirs=("out",))


@case("tee: regular-file stdin (pipe=False) copies identically", "tee")
def _(g):
    run_checked(g, "tee", ["out"], stdin=b"hi\n", wfiles={"out": b""},
                pipe=False)


@case("od: default/-x hex rows, 16-per-line, empty, stdin=file", "od")
def _(g):
    run_checked(g, "od", [], stdin=b"")
    run_checked(g, "od", [], stdin=b"AB")
    run_checked(g, "od", ["-x"], stdin=b"AB")
    run_checked(g, "od", [], stdin=b"Hello, World!\n1234567")
    run_checked(g, "od", ["f"], files={"f": b"Hi\n"})
    run_checked(g, "od", [], stdin=b"AB", pipe=False)
    run_checked(g, "od", [], stdin=bytes(range(256)))


@case("od: -b octal and -c dot rows; high-bit stripped for -c", "od")
def _(g):
    run_checked(g, "od", ["-b"], stdin=b"AB\x00\xff")
    run_checked(g, "od", ["-c"], stdin=b"AB\x00\x01\x7f\x80\xc1\n\x8d")
    run_checked(g, "od", ["-b"], stdin=b"")


@case("od: combined legacy flags print fixed x,b,c order any argv order",
      "od")
def _(g):
    for args in (["-bc"], ["-cb"], ["-cbx"], ["-xbc"], ["-b", "-c"],
                 ["-c", "-x"]):
        run_checked(g, "od", args, stdin=b"AB")


@case("od: -A d/o/n/x widths, attached form, trailing offset line", "od")
def _(g):
    for args in (["-A", "d"], ["-Ad"], ["-A", "o"], ["-A", "n"],
                 ["-A", "x"], ["-bcx", "-A", "n"]):
        run_checked(g, "od", args, stdin=b"AB")
    run_checked(g, "od", ["-A", "d"], stdin=b"A" * 17)


@case("od: usage rc 2 (-A bad/empty/long, missing/bad -j/-N/-t, unknown)",
      "od")
def _(g):
    for args in (["-A", "q"], ["-A", ""], ["-A", "dd"], ["-A"],
                 ["-j"], ["-j", "x"], ["-j", ""], ["-j", "-1"],
                 ["-N"], ["-N", "2x"], ["-t"], ["-t", ""], ["-t", "x8"],
                 ["-t", "x3"], ["-t", "x14"], ["-t", "q"], ["-z"],
                 ["-h"], ["--help"], ["--bad"]):
        r = run_checked(g, "od", args, stdin=b"AB")
        eq("od usage %r" % (args,), (r.rc, r.out, r.err),
           (2, b"", OD_USAGE))


@case("od: -j/-N attached+separate, skip past EOF offset, N after skip",
      "od")
def _(g):
    run_checked(g, "od", ["-j", "2"], stdin=b"ABCD")
    run_checked(g, "od", ["-j2"], stdin=b"ABCD")
    run_checked(g, "od", ["-j", "99"], stdin=b"AB")
    run_checked(g, "od", ["-j", "0"], stdin=b"AB")
    run_checked(g, "od", ["-N", "2"], stdin=b"ABCD")
    run_checked(g, "od", ["-N2"], stdin=b"ABCD")
    run_checked(g, "od", ["-N", "0"], stdin=b"ABCD")
    run_checked(g, "od", ["-N", "99"], stdin=b"AB")
    run_checked(g, "od", ["-j", "1", "-N", "2"], stdin=b"ABCD")
    run_checked(g, "od", ["-N", "2", "-j", "1"], stdin=b"ABCD")


@case("od: -j wrap pin (65536->0, 65537->1); operands/missing/dash/--",
      "od")
def _(g):
    run_checked(g, "od", ["-j", "65536"], stdin=b"AB")
    run_checked(g, "od", ["-j", "65537"], stdin=b"AB")
    r = run_checked(g, "od", ["nope"])
    eq("od missing", (r.rc, r.err), (1, maux_encode(
        "od: cannot open nope") + b"\x8D"))
    r = run_checked(g, "od", ["-"], stdin=b"AB")
    eq("od dash operand pin", (r.rc, r.err), (1, maux_encode(
        "od: cannot open -") + b"\x8D"))
    r = run_checked(g, "od", ["a", "b"], files={"a": b"AB", "b": b"CD"})
    eq("od two operands", (r.rc, r.err), (2, OD_USAGE))
    # getopt stops at first operand: trailing -b is a second operand
    r = run_checked(g, "od", ["f", "-b"], files={"f": b"AB"})
    eq("od operand-then-option", (r.rc, r.err), (2, OD_USAGE))
    run_checked(g, "od", ["--", "f"], files={"f": b"Hi\n"})
    run_checked(g, "od", ["-b", "f"], files={"f": b"AB"})


@case("od: repeated full rows collapse to *, -v disables (legacy+-t)",
      "od")
def _(g):
    run_checked(g, "od", [], stdin=b"A" * 32)
    run_checked(g, "od", [], stdin=b"A" * 48)
    run_checked(g, "od", ["-v"], stdin=b"A" * 32)
    # short final row after identical full row never collapses
    run_checked(g, "od", [], stdin=b"A" * 16 + b"B" * 8)
    run_checked(g, "od", ["-t", "x1"], stdin=b"A" * 32)


@case("od: -t numeric specs and -d/-o/-s (LE units, short-row pad)", "od")
def _(g):
    run_checked(g, "od", ["-t", "x1"], stdin=b"AB")
    run_checked(g, "od", ["-tx1"], stdin=b"AB")
    run_checked(g, "od", ["-t", "o1"], stdin=b"AB")
    run_checked(g, "od", ["-t", "x2"], stdin=b"\x01\x02\x03")
    run_checked(g, "od", ["-t", "u1"], stdin=b"\x01\xff")
    run_checked(g, "od", ["-t", "d1"], stdin=b"\x01\xff")
    run_checked(g, "od", ["-t", "x"], stdin=b"\x01\x02\x03\x04\x05")
    run_checked(g, "od", ["-d"], stdin=b"\x01\x00\xff\xff")
    run_checked(g, "od", ["-o"], stdin=b"\x01\x00")
    run_checked(g, "od", ["-s"], stdin=b"\x01\x00\xff\xff")


@case("od: multiple -t specs, later lines blank offset", "od")
def _(g):
    run_checked(g, "od", ["-t", "x1", "-t", "o1"], stdin=b"AB")
    run_checked(g, "od", ["-t", "x1c"], stdin=b"AB")
    run_checked(g, "od", ["-t", "c"], stdin=b"AB\x00")
    run_checked(g, "od", ["-t", "c"], stdin=b"\x01\x07\xff\n")
    run_checked(g, "od", ["-t", "a"], stdin=b"AB\x00")
    run_checked(g, "od", ["-t", "a"], stdin=b"\x01\x1f\x7f A")


# --------------------------------------------------------------- cardless

def compile_harness(work):
    if not HARNESS.is_file():
        raise SetupError("missing harness %s" % HARNESS)
    vr = ROOT / "tools" / "vendor" / "vrEmu6502" / "src"
    exe = work / "cmdsim"
    cmd = [
        "gcc", "-std=gnu99", "-O2", "-Wall", "-Wextra", "-Werror",
        "-Wno-error=maybe-uninitialized", "-DVR_EMU_6502_STATIC",
        "-I", str(vr), "-o", str(exe), str(HARNESS),
        str(vr / "vrEmu6502.c"),
    ]
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode != 0:
        raise SetupError("cmdsim harness compile failed:\n%s" %
                         r.stderr[-1000:])
    return exe


def cardless_check():
    checks = []

    def ck(cond, name, detail=""):
        checks.append((name, bool(cond), detail))

    suite = Path(__file__).resolve()
    ck(suite.is_file(), "tracked suite present: %s" % suite.name)
    ck(HARNESS.is_file(), "tracked cmdsim harness present: %s" % HARNESS.name)
    hc = HARNESS.read_text(encoding="utf-8", errors="replace") \
        if HARNESS.is_file() else ""
    for marker in ("SYSCALL_PC 0xFF00", "SYS_FDSTAT", "CMDSIM_STDIN_PIPE",
                   "case 0xC0:", "case 0xC1:", "case 0xC4:",
                   "case 0xC8:", "case 0xCA:", "case 0xCB:",
                   "case 0xCC:", "case 0xD0:", "--rfile", "--wfile",
                   "--dir", "--dumpdir", "vrEmu6502"):
        ck(marker in hc, "cmdsim harness marker: %s" % marker)
    src = suite.read_text(encoding="utf-8", errors="replace")
    bad_patterns = [
        ("usr-bin-path", re.compile("/usr/" + "bin/")),
        ("which-lookup", re.compile("shutil" + r"\.which\b")),
        ("system-shell", re.compile("os" + r"\.system\(")),
        ("host-tool-subprocess", re.compile(
            "subprocess" + r"\.(?:run|call|check_output)\(\s*\[[^\]]*"
            r"['\"](?:tee|od)['\"]")),
    ]
    body = "\n".join(src.splitlines()[1:])
    for label, rx in bad_patterns:
        ck(not rx.search(body), "no host-tool oracle marker: %s" % label)
    head10 = "\n".join(src.splitlines()[:10])
    ck(not re.search(r"^# a2-host-only:\s*yes", head10, re.M),
       "card-dependent suite does not opt into --host-only")
    work_root = ROOT / "build" / "tmp"
    work_root.mkdir(parents=True, exist_ok=True)
    work = Path(tempfile.mkdtemp(prefix="a2-3639-cardless-",
                                 dir=str(work_root)))
    try:
        compile_harness(work)
        ck(True, "cmdsim harness compiles (-Werror, vendored vrEmu6502)")
    except SetupError as exc:
        ck(False, "cmdsim harness compiles (-Werror, vendored vrEmu6502)",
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
        print("A2-3639: FAIL (%d cardless structural failures)" % failed)
        return 1
    print("KNOWN GAP/DEFECT pins: " + ", ".join(ref for ref, _ in KNOWN_GAPS))
    print("SUMMARY: %d cardless structural checks passed; shipped-binary "
          "behavioral suite SKIPPED (no staged card; 0 guest runs, "
          "0 MAME boots)" % len(checks))
    print("A2-3639: SKIP (cardless structural stage passed; shipped-binary "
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
    for t in TOOLS:
        if t not in names:
            raise SetupError("/bin/%s is not present on %s" % (t, card))
        dst = bindir / t
        with open(dst, "wb") as fh:
            r = subprocess.run([str(a2minix), "cat", str(card),
                                "/bin/" + t], stdout=fh,
                               stderr=subprocess.PIPE)
        if r.returncode != 0:
            raise SetupError("a2minix cat /bin/%s failed: %s" %
                             (t, r.stderr.decode("latin1")[:200]))
        bins[t] = dst
    return bins


def verify_binaries(bins, source):
    for t in TOOLS:
        raw = bins[t].read_bytes()
        sha = hashlib.sha256(raw).hexdigest()
        n, h = PINNED[t]
        check(len(raw) == n and sha == h,
              "%s /bin/%s provenance mismatch: size=%d sha256=%s" %
              (source, t, len(raw), sha))


def main(argv=None):
    ap = argparse.ArgumentParser(
        description="A2-3639 shipped 65C02 tee/od option and edge suite")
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
        if args.bin_dir:
            bd = Path(args.bin_dir)
            if not bd.is_dir():
                raise SetupError("--bin-dir is not a directory: %s" % bd)
            bins = {t: bd / t for t in TOOLS}
            for t, p in bins.items():
                if not p.is_file():
                    raise SetupError("missing %s in --bin-dir" % p)
            verify_binaries(bins, "bin-dir %s" % bd)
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
            print("A2-3639 card: %s size=%d sha256=%s" %
                  (card, card.stat().st_size, card_sha))
        self_check_models()
        print("ok   independent source models self-check")
        work_root = ROOT / "build" / "tmp"
        work_root.mkdir(parents=True, exist_ok=True)
        work = Path(tempfile.mkdtemp(prefix="a2-3639-", dir=str(work_root)))
        try:
            harness = compile_harness(work)
            if bins is None:
                bins = extract_bins(card, work)
            verify_binaries(bins, "card %s" % card)
            g = Guest(bins, harness, work)
            fails = 0
            for name, _tool, fn in CASES:
                try:
                    fn(g)
                    print("PASS %s" % name)
                except Exception as exc:
                    fails += 1
                    print("FAIL %s: %s" % (name, exc))
            print("SUMMARY: %d/%d cases passed; %d guest runs; "
                  "0 MAME boots" % (len(CASES) - fails, len(CASES), g.runs))
            print("KNOWN GAP/DEFECT pins: " +
                  ", ".join(ref for ref, _ in KNOWN_GAPS))
            if fails:
                print("A2-3639: FAIL (%d cases)" % fails)
                return 1
            print("A2-3639: PASS")
            return 0
        finally:
            if not args.keep:
                shutil.rmtree(work, ignore_errors=True)
            else:
                print("kept %s" % work)
    except (Failure, SetupError) as exc:
        print("FAIL: %s" % exc, file=sys.stderr)
        return 2 if isinstance(exc, SetupError) else 1


if __name__ == "__main__":
    sys.exit(main())

