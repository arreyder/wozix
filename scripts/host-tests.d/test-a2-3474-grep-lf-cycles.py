#!/usr/bin/env python3
"""A2-3474: shipped-binary differential + cold/warm cycle suite for the
compact native 65C02 /bin/grep LF/CR/CRLF conformance patch.

Exercises the actual card /bin/grep (and the incumbent base b951861e build
reassembled from the pre-A2-3474 grepbody.s for cycle/differential
comparison) under cmdsim_a2_3170.c / vrEmu6502 with the deterministic host
$FF00 syscall shim.  No MAME.

Coverage:
  * LF, CR and CRLF in both polarities (including high-bit $8A/$8D pairs),
    mixed line endings, blank lines, empty input, unterminated final lines,
    long/truncated lines, NUL bytes, 255-byte read boundaries and 1-byte
    read chunks (--read-chunk 3:1), on files, stdin and multiple operands.
  * Flags -i, -v, -n, -c, -l, -q, -x, -F, -f, -s, -e and option errors.
  * Directory operands (grep alpha DIR, grep -f DIR, -s DIR, DIR + FILE)
    diagnose "grep: <name>: Is a directory" with exit 2 and never read
    directory bytes as text; option error precedence (-f DIR before -Z).
  * Byte-for-byte differential agreement with the incumbent grep on native
    $8D corpora (identical stdout/stderr/exit status, including stress and
    multi-file inputs).
  * Cold (first invocation, fresh RAM/fds) and warm (second invocation with
    sticky BSS + fresh argv/fds/output, maux warm-respawn semantics via
    --warm-rerun) cycles on >=64 KiB native corpora, asserting <= +10%
    cold and warm cycle delta (or faster) against the incumbent.  LF/CR/CRLF
    inputs are correctness-gated separately because the incumbent truncates
    a foreign-EOL file into one 255-byte line, so its cycle count is not a
    like-for-like baseline for the same output.
  * Binary provenance/size gate: incumbent 6216 B sha256 13c17c69...,
    patched 6469 B sha256 020578d6..., <= 7.5 KiB (7680 B).

Usage:
  test-a2-3474-grep-lf-cycles.py [--card HDV] [--old-grep FILE]
                                 [--new-grep FILE] [--keep]
"""
from __future__ import annotations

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
OLD_SIZE, OLD_SHA = (
    6216,
    # A2-3765: re-pinned -- the incumbent reassembles against liba
    # with the $DC wide-door state (libabss RD_GD* cells), shifting
    # arena addresses; size and behavior unchanged, candidate pin
    # above/below unaffected (020578d6... still verifies).
    "13c17c69abcf04c6a749dcdccf92f359799332ced8f3f49393917df6e53b946b",
)
NEW_SIZE, NEW_SHA = (
    6469,
    "020578d64bf5574fbf6f61d3ed49651d3bc06130dbb66ce1320bcf69f87f54d0",
)
SIZE_CAP = 7680  # 7.5 KiB
MAX_DELTA = 1.10
CR = b"\x8d"


def hb(s) -> bytes:
    if isinstance(s, str):
        s = s.encode("ascii")
    return bytes(b | 0x80 for b in s)


def hbs(s: str) -> bytes:
    return hb(s)


def native_lines(lines) -> bytes:
    return b"".join(hb(x) + CR for x in lines)


def gout(lines) -> bytes:
    """Native grep stdout: raw matched line bytes + one $8D each."""
    return b"".join(l + CR for l in lines)


# Independent line-ending reference model (CR, LF, or CRLF either polarity).
def split_lines(data: bytes):
    out = []
    cur = bytearray()
    i = 0
    n = len(data)
    while i < n:
        b = data[i]
        if b in (0x0D, 0x8D):
            out.append(bytes(cur))
            cur = bytearray()
            if i + 1 < n and data[i + 1] in (0x0A, 0x8A):
                i += 2
            else:
                i += 1
        elif b in (0x0A, 0x8A):
            out.append(bytes(cur))
            cur = bytearray()
            i += 1
        else:
            cur.append(b)
            i += 1
    if cur:
        out.append(bytes(cur))
    return out


def eff_line(line: bytes) -> bytes:
    """What native grep stores/prints: 255-byte cap, C-string stops at NUL."""
    return line[:255].split(b"\x00", 1)[0]


def norm_line(eff: bytes) -> bytes:
    return bytes(b | 0x80 for b in eff)


def fold_bytes(b: bytes) -> bytes:
    return bytes((x | 0x20) if 0x41 <= (x & 0x7F) <= 0x5A else x for x in b)


# The BRE engine sees high-bit text; patterns are expanded here only for the
# literal / empty / ^ shapes used by this suite.
def pat_matches(pat: bytes, norm: bytes, flags=()) -> bool:
    if "-i" in flags:
        pat = fold_bytes(pat)
        norm = fold_bytes(norm)
    if "-F" in flags:
        hit = pat in norm
    elif pat in (b"", hb("^")):
        hit = True
    else:
        hit = pat in norm
    if "-x" in flags:
        if pat in (b"", hb("^")):
            hit = (norm == b"")
        else:
            hit = (norm == pat)
    return hit


def grep_lines(data: bytes, pat, flags=()):
    """pat is the raw CLI argument (staged high-bit by mux argv)."""
    p = hb(pat)
    lines = split_lines(data)
    invert = "-v" in flags
    sel = []
    for line in lines:
        eff = eff_line(line)
        hit = pat_matches(p, norm_line(eff), flags)
        if hit != invert:
            sel.append(eff)
    return sel, lines


def patfile_patterns(data: bytes):
    plines = split_lines(data)
    if not plines:
        return [b""]
    return [bytes(b | 0x80 for b in eff_line(pl)) for pl in plines]


FIXTURES = {
    "lf_lo": b"alpha\nBeta\n\ngamma\n",
    "lf_hi": hb(b"alpha\nBeta\n\ngamma\n"),
    "cr_lo": b"alpha\rBeta\r\rgamma\r",
    "cr_hi": hb(b"alpha\rBeta\r\rgamma\r"),
    "crlf_lo": b"alpha\r\nBeta\r\n\r\ngamma\r\n",
    "crlf_hi": hb(b"alpha\r\nBeta\r\n\r\ngamma\r\n"),
    "mix": (hb("alpha") + b"\r\n" + b"Beta" + b"\x8d\x8a" + b"\r" +
            b"\x8d" + hb("gamma")),
    "mix_hi": (hb("alpha") + b"\x8d\x8a" + hb("Beta") + b"\x8d\x8a" +
               CR + CR + hb("gamma")),
    "blank": b"\n\r\n\r\r\nalpha\n\n",
    "empty": b"",
    "unterm_lf": b"one\ntwo",
    "unterm_cr": b"one\rtwo",
    "unterm_crlf": b"one\r\ntwo",
    "splitcrlf": b"x" * 254 + b"\r\n" + b"y" * 253 + b"\r\n" + b"tail\n",
    "long": b"A" * 300 + b"\n" + b"tail\n",
    "nul": b"alpha\x00junk\nbeta\n",
    "pat_lf": b"alpha\nBeta\n",
    "pat_cr": b"alpha\rBeta\r",
    "pat_crlf": b"alpha\r\nBeta\r\n",
    "pat_hi": hb(b"alpha\r\nBeta\r\n"),
    "one": b"alpha\r",
}


def mk_stress(nlines=2000, seed="stress"):
    lines = []
    for i in range(nlines):
        if i % 400 == 7:
            token = "NEEDLE_TOKEN"
        elif i % 97 == 0:
            token = "other needle case"
        else:
            token = "filler line"
        lines.append("%05d %s alpha beta gamma delta" % (i, token))
    return native_lines(lines)


NATIVE_LINES = [
    hb("alpha"), hb("Beta"), b"", hb("gamma"),
]
NATIVE_FIX = {
    "nat": native_lines(["alpha", "Beta", "", "gamma"]),
    "nat2": native_lines(["gamma", "beta", "alpha"]),
    "nat_unterm": hb("alpha") + CR + hb("Beta"),
    "nat_blank": CR + hb("alpha") + CR + CR,
    "nat_long": hb("A" * 300) + CR + hb("tail") + CR,
    "nat512": hb("x" * 512) + CR + hb("tail") + CR,
    "nat_pat": native_lines(["alpha", "Beta"]),
    "nat_dot": native_lines([".", "a.c", "abc", "aXc"]),
}

USAGE = hbs("usage: grep [-cFilnqsvx][-e RE][-f F] RE..") + CR


class SetupError(Exception):
    pass


class Failure(Exception):
    pass


CASES = []


def case(name):
    def deco(fn):
        CASES.append((name, fn))
        return fn
    return deco


def check(cond, msg):
    if not cond:
        raise Failure(msg)


def eq(what, got, want):
    if got != want:
        raise Failure("%s mismatch:\n got=%r\n want=%r" % (what, got, want))


class Sim:
    def __init__(self, harness: Path, tmp: Path):
        self.harness = harness
        self.tmp = tmp
        self.n = 0

    def run(self, binpath: Path, argv, files=None, dirs=(), stdin=b"",
            read_chunk=None, fdstat=None, warm=False, cycle_limit=400_000_000):
        self.n += 1
        d = self.tmp / ("r%05d" % self.n)
        d.mkdir(parents=True, exist_ok=True)
        inp = d / "stdin"
        inp.write_bytes(stdin)
        cmd = [str(self.harness), str(binpath), str(inp), str(d / "out"),
               str(d / "err"), str(cycle_limit)]
        for a in argv:
            cmd += ["--arg", a]
        for name, data in (files or {}).items():
            p = d / ("f_" + name.replace("/", "_"))
            p.write_bytes(data)
            cmd += ["--rfile", "%s=%s" % (name, p)]
        for name in dirs:
            cmd += ["--dir", name]
        for fd, typ in (fdstat or {}).items():
            cmd += ["--fdstat", "%d:%d" % (fd, typ)]
        for fd, val in (read_chunk or {}).items():
            cmd += ["--read-chunk", "%d:%d" % (fd, val)]
        if warm:
            cmd.append("--warm-rerun")
        p = subprocess.run(cmd, capture_output=True, timeout=180)
        if b"unimplemented syscall" in p.stderr:
            raise Failure("unimplemented syscall: %s" %
                          p.stderr.decode("utf-8", "replace")[-400:])
        if p.returncode == 124:
            raise Failure("guest timeout: %s %r" % (argv, p.stderr[-300:]))
        if p.returncode == 125:
            raise SetupError("harness failure: %s" %
                             p.stderr.decode("utf-8", "replace")[-500:])
        out = (d / "out").read_bytes() if (d / "out").exists() else b""
        err = (d / "err").read_bytes() if (d / "err").exists() else b""
        se = p.stderr.decode("latin-1", "replace")
        m = re.search(r"cycles=(\d+) syscalls=(\d+) status=(\d+)", se)
        if not m:
            raise SetupError("harness stderr missing cycles: %s" % se[-500:])
        cold, sysc, cold_status = map(int, m.groups())
        rec = dict(rc=p.returncode, out=out, err=err, cold=cold,
                   cold_syscalls=sysc, cold_status=cold_status,
                   warm=None, warm_identical=None, warm_status=None,
                   warm_syscalls=None)
        if warm:
            mw = re.search(
                r"warm_cycles=(-?\d+) warm_syscalls=(-?\d+) "
                r"warm_status=(-?\d+) warm_identical=(-?\d+)", se)
            if not mw:
                raise SetupError("harness stderr missing warm fields: %s" % se[-500:])
            rec["warm"], rec["warm_syscalls"], rec["warm_status"], \
                rec["warm_identical"] = map(int, mw.groups())
            if rec["warm_identical"] != 1:
                raise Failure("warm pass diverged from cold pass for %r" % (argv,))
            if rec["warm_status"] != rec["cold_status"]:
                raise Failure("warm status differs from cold status %r" % (argv,))
        return rec


class Suite:
    def __init__(self, sim: Sim, old: Path, new: Path):
        self.sim = sim
        self.old = old
        self.new = new
        self.new_runs = 0
        self.old_runs = 0
        self.cycle_rows = []

    def newgrep(self, argv, **kw):
        r = self.sim.run(self.new, argv, **kw)
        self.new_runs += 1
        return r

    def oldgrep(self, argv, **kw):
        r = self.sim.run(self.old, argv, **kw)
        self.old_runs += 1
        return r


# ---------------- correctness cases ----------------
@case("line-ending matrix: file operands")
def _(s):
    for name, data in FIXTURES.items():
        if name.startswith("pat_"):
            continue
        lines = split_lines(data)
        nlines = len(lines)
        # count
        r = s.newgrep(["grep", "-c", "", "F"], files={"F": data},
                      warm=(name in ("lf_hi", "cr_hi", "crlf_hi", "mix")))
        eq("%s -c '' status" % name, r["rc"], 0 if nlines else 1)
        eq("%s -c '' out" % name, r["out"], hb(str(nlines)) + CR)
        # -v alpha: raw selected lines + $8D
        sel, _ = grep_lines(data, b"alpha", ("-v",))
        r = s.newgrep(["grep", "-v", "alpha", "F"], files={"F": data})
        eq("%s -v alpha out" % name, r["out"], gout(sel))
        eq("%s -v alpha rc" % name, r["rc"], 0 if sel else 1)
        # -x whole line alpha
        sel, _ = grep_lines(data, b"alpha", ("-x",))
        r = s.newgrep(["grep", "-x", "alpha", "F"], files={"F": data})
        eq("%s -x alpha out" % name, r["out"], gout(sel))
        eq("%s -x alpha rc" % name, r["rc"], 0 if sel else 1)
        # -i beta
        sel, _ = grep_lines(data, b"beta", ("-i",))
        r = s.newgrep(["grep", "-i", "beta", "F"], files={"F": data})
        eq("%s -i beta out" % name, r["out"], gout(sel))
        eq("%s -i beta rc" % name, r["rc"], 0 if sel else 1)
        # -F alpha
        sel, _ = grep_lines(data, b"alpha", ("-F",))
        r = s.newgrep(["grep", "-F", "alpha", "F"], files={"F": data})
        eq("%s -F alpha out" % name, r["out"], gout(sel))
        eq("%s -F alpha rc" % name, r["rc"], 0 if sel else 1)
        # -n alpha: high-bit line number + ':' ($BA) + raw line + $8D
        sel_idx = []
        for i, l in enumerate(lines):
            eff = eff_line(l)
            if pat_matches(hb("alpha"), norm_line(eff), ()):
                sel_idx.append(i + 1)
        want = b"".join(hb(str(n)) + b"\xba" + eff_line(lines[n - 1]) + CR
                        for n in sel_idx)
        r = s.newgrep(["grep", "-n", "alpha", "F"], files={"F": data})
        eq("%s -n alpha out" % name, r["out"], want)
        eq("%s -n alpha rc" % name, r["rc"], 0 if sel_idx else 1)
        # -l alpha: filename as typed, once
        r = s.newgrep(["grep", "-l", "alpha", "F"], files={"F": data})
        if sel_idx:
            eq("%s -l alpha out" % name, r["out"], hb("F") + CR)
            eq("%s -l alpha rc" % name, r["rc"], 0)
        else:
            eq("%s -l alpha out" % name, r["out"], b"")
            eq("%s -l alpha rc" % name, r["rc"], 1)
        # -q alpha/miss
        r = s.newgrep(["grep", "-q", "alpha", "F"], files={"F": data})
        eq("%s -q alpha out" % name, r["out"], b"")
        eq("%s -q alpha err" % name, r["err"], b"")
        eq("%s -q alpha rc" % name, r["rc"], 0 if sel_idx else 1)
        r = s.newgrep(["grep", "-q", "absent_zz", "F"], files={"F": data})
        eq("%s -q miss rc" % name, r["rc"], 1)
        eq("%s -q miss out" % name, r["out"], b"")


@case("mixed/blank/unterminated expected outputs")
def _(s):
    cases = [
        ("mix", ["grep", "-c", "", "F"], hb("5") + CR, 0),
        ("mix", ["grep", "gamma", "F"], hb("gamma") + CR, 0),
        ("mix", ["grep", "Beta", "F"], b"Beta" + CR, 0),
        ("blank", ["grep", "-c", "^", "F"], hb("6") + CR, 0),
        ("blank", ["grep", "-x", "", "F"], CR * 5, 0),
        ("blank", ["grep", "alpha", "F"], b"alpha" + CR, 0),
        ("unterm_lf", ["grep", "two", "F"], b"two" + CR, 0),
        ("unterm_cr", ["grep", "one", "F"], b"one" + CR, 0),
        ("unterm_lf", ["grep", "-n", "two", "F"],
         hb("2") + b"\xba" + b"two" + CR, 0),
        ("unterm_crlf", ["grep", "-n", "two", "F"],
         hb("2") + b"\xba" + b"two" + CR, 0),
        ("empty", ["grep", "a", "F"], b"", 1),
        ("empty", ["grep", "-c", "", "F"], hb("0") + CR, 1),
        ("nul", ["grep", "alpha", "F"], b"alpha" + CR, 0),
        ("nul", ["grep", "-c", "junk", "F"], hb("0") + CR, 1),
        ("long", ["grep", "A", "F"], b"A" * 255 + CR, 0),
        ("long", ["grep", "tail", "F"], b"tail" + CR, 0),
        ("splitcrlf", ["grep", "tail", "F"], b"tail" + CR, 0),
        ("splitcrlf", ["grep", "-c", "x", "F"], hb("1") + CR, 0),
        ("splitcrlf", ["grep", "-c", "y", "F"], hb("1") + CR, 0),
    ]
    for name, argv, want, rc in cases:
        r = s.newgrep(argv, files={"F": FIXTURES[name]},
                      warm=(name in ("mix", "blank", "splitcrlf")))
        eq("%s %r out" % (name, argv), r["out"], want)
        eq("%s %r rc" % (name, argv), r["rc"], rc)


@case("read boundaries: 1-byte chunks and 254/255 cuts split CRLF")
def _(s):
    for name in ("crlf_lo", "crlf_hi", "mix", "mix_hi", "splitcrlf",
                 "unterm_crlf"):
        data = FIXTURES[name]
        want_lines, _ = grep_lines(data, b"alpha", ())
        # alpha only appears in some fixtures; use empty pattern for line counts
        nlines = len(split_lines(data))
        for chunk in (1, 2, 3, 7):
            r = s.newgrep(["grep", "-c", "", "F"], files={"F": data},
                          read_chunk={3: chunk},
                          warm=(chunk == 7 and name in ("crlf_hi", "mix")))
            eq("%s chunk=%d count" % (name, chunk), r["out"], hb(str(nlines)) + CR)
            eq("%s chunk=%d rc" % (name, chunk), r["rc"], 0)
            r = s.newgrep(["grep", "alpha", "F"], files={"F": data},
                          read_chunk={3: chunk})
            eq("%s chunk=%d alpha out" % (name, chunk), r["out"],
               gout(want_lines))
            eq("%s chunk=%d alpha rc" % (name, chunk), r["rc"],
               0 if want_lines else 1)
    # CRLF straddling the 255-byte buffer boundary in both polarities
    for eol, tag in ((b"\r\n", "lo"), (b"\x8d\x8a", "hi")):
        data = b"a" * 254 + eol + hb("tail") + eol
        r = s.newgrep(["grep", "-n", "tail", "F"], files={"F": data})
        eq("split255 %s out" % tag, r["out"], hb("2") + b"\xba" + hb("tail") + CR)


@case("stdin, stdin pipe fdstat and pattern files")
def _(s):
    # stdin LF/CR/CRLF/mixed
    for name in ("lf_lo", "cr_lo", "crlf_lo", "mix", "crlf_hi", "blank"):
        data = FIXTURES[name]
        sel, _ = grep_lines(data, b"alpha", ())
        for typ in (0, 1):
            r = s.newgrep(["grep", "alpha"], stdin=data,
                          fdstat={0: typ} if typ else None)
            eq("%s stdin fd=%d out" % (name, typ), r["out"], gout(sel))
            eq("%s stdin fd=%d rc" % (name, typ), r["rc"],
               0 if sel else 1)
        r = s.newgrep(["grep", "-n", "alpha"], stdin=data,
                      read_chunk={0: 3})
        want = b"".join(
            hb(str(i + 1)) + b"\xba" + eff_line(l) + CR
            for i, l in enumerate(split_lines(data))
            if pat_matches(hb("alpha"), norm_line(eff_line(l)), ()))
        eq("%s stdin -n out" % name, r["out"], want)
    # pattern files in LF/CR/CRLF and either polarity, matching LF/CR/CRLF
    # input files in either polarity: -f lines are normalized like argv.
    for p in ("pat_lf", "pat_cr", "pat_crlf", "pat_hi"):
        pats = patfile_patterns(FIXTURES[p])
        for f in ("lf_lo", "cr_lo", "crlf_lo", "lf_hi", "cr_hi", "crlf_hi"):
            r = s.newgrep(["grep", "-f", "P", "F"],
                          files={"P": FIXTURES[p], "F": FIXTURES[f]})
            lines = split_lines(FIXTURES[f])
            sel = [eff_line(l) for l in lines
                   if any(pat_matches(pp, norm_line(eff_line(l)), ())
                          for pp in pats)]
            eq("%s %s out" % (p, f), r["out"], gout(sel))
            eq("%s %s rc" % (p, f), r["rc"], 0 if sel else 1)
    # -e option
    r = s.newgrep(["grep", "-e", "gamma", "F"], files={"F": FIXTURES["crlf_lo"]})
    eq("-e gamma out", r["out"], b"gamma" + CR)
    # missing file + valid file continues and exits 2
    r = s.newgrep(["grep", "alpha", "NOFILE", "F"],
                  files={"F": FIXTURES["lf_lo"]})
    eq("missing+valid out", r["out"], hb("F:") + b"alpha" + CR)
    eq("missing+valid err", r["err"],
       hb("grep: cannot open NOFILE") + CR)
    eq("missing+valid rc", r["rc"], 2)


@case("multi-file operands and prefixes")
def _(s):
    files = {"F": FIXTURES["lf_lo"], "G": FIXTURES["crlf_hi"]}
    r = s.newgrep(["grep", "alpha", "F", "G"], files=files)
    eq("multi out", r["out"],
       hb("F:") + b"alpha" + CR + hb("G:") + hb("alpha") + CR)
    eq("multi rc", r["rc"], 0)
    r = s.newgrep(["grep", "-n", "gamma", "F", "G"], files=files)
    eq("multi -n out", r["out"],
       hb("F:4:") + b"gamma" + CR + hb("G:4:") + hb("gamma") + CR)
    r = s.newgrep(["grep", "-l", "alpha", "F", "G"], files=files)
    eq("multi -l out", r["out"], hb("F") + CR + hb("G") + CR)
    r = s.newgrep(["grep", "-c", "alpha", "F", "G"], files=files)
    eq("multi -c out", r["out"],
       hb("F") + b"\xba" + hb("1") + CR + hb("G") + b"\xba" + hb("1") + CR)


@case("directory operands and option error precedence")
def _(s):
    want_dir = hb("grep: DIR: Is a directory") + CR
    r = s.newgrep(["grep", "alpha", "DIR"], dirs=["DIR"])
    eq("dir out", r["out"], b"")
    eq("dir err", r["err"], want_dir)
    eq("dir rc", r["rc"], 2)
    r = s.newgrep(["grep", "-s", "alpha", "DIR"], dirs=["DIR"])
    eq("dir -s out", r["out"], b"")
    eq("dir -s err", r["err"], b"")
    eq("dir -s rc", r["rc"], 2)
    r = s.newgrep(["grep", "-f", "DIR", "F"], files={"F": FIXTURES["lf_lo"]},
                  dirs=["DIR"])
    eq("dir -f out", r["out"], b"")
    eq("dir -f err", r["err"], want_dir)
    eq("dir -f rc", r["rc"], 2)
    r = s.newgrep(["grep", "-f", "DIR", "-Z", "F"],
                  files={"F": FIXTURES["lf_lo"]}, dirs=["DIR"])
    eq("dir -f precedence err", r["err"], want_dir)
    eq("dir -f precedence rc", r["rc"], 2)
    r = s.newgrep(["grep", "alpha", "DIR", "F"],
                  files={"F": FIXTURES["lf_lo"]}, dirs=["DIR"])
    eq("dir+file out", r["out"], hb("F:") + b"alpha" + CR)
    eq("dir+file err", r["err"], want_dir)
    eq("dir+file rc", r["rc"], 2)
    r = s.newgrep(["grep", "-q", "alpha", "DIR"], dirs=["DIR"])
    eq("dir -q out", r["out"], b"")
    eq("dir -q err", r["err"], want_dir)
    eq("dir -q rc", r["rc"], 2)
    r = s.newgrep(["grep", "-q", "alpha", "DIR", "F"],
                  files={"F": FIXTURES["lf_lo"]}, dirs=["DIR"])
    eq("dir+file -q out", r["out"], b"")
    eq("dir+file -q err", r["err"], want_dir)
    # -q exits 0 on the first selected line even after an earlier open error.
    eq("dir+file -q rc", r["rc"], 0)
    r = s.newgrep(["grep", "-E", "alpha", "F"],
                  files={"F": FIXTURES["lf_lo"]})
    eq("-E err", r["err"], USAGE)
    eq("-E rc", r["rc"], 2)
    r = s.newgrep(["grep", "-Z", "alpha", "F"],
                  files={"F": FIXTURES["lf_lo"]})
    eq("-Z err", r["err"], USAGE)
    eq("-Z rc", r["rc"], 2)


@case("incumbent differential on native $8D corpora")
def _(s):
    files = {k: v for k, v in NATIVE_FIX.items()}
    files["stress"] = mk_stress(2000)
    files["stress2"] = mk_stress(1000, "s2")
    matrix = [
        ["grep", "alpha", "F"],
        ["grep", "-n", "-i", "beta", "F"],
        ["grep", "-c", "", "F"],
        ["grep", "-v", "NEEDLE", "F"],
        ["grep", "-x", "gamma", "F"],
        ["grep", "-F", "alpha", "F"],
        ["grep", "-l", "alpha", "F"],
        ["grep", "-q", "alpha", "F"],
        ["grep", "-q", "absent", "F"],
        ["grep", "alpha", "F", "G"],
        ["grep", "-n", "alpha", "F", "G"],
        ["grep", "-c", "alpha", "F", "G"],
        ["grep", "-f", "P", "F"],
        ["grep", "alpha", "MISSING", "F"],
        ["grep", "-i", "needle", "F"],
        ["grep", "-s", "alpha", "MISSING", "F"],
    ]
    for argv in matrix:
        for f in ("nat", "nat2", "nat_unterm", "nat_blank", "nat_long",
                  "nat512", "nat_pat", "nat_dot", "stress"):
            fvals = {"F": files[f], "P": files["nat_pat"],
                     "G": files["nat2"]}
            ro = s.oldgrep(argv, files=fvals)
            rn = s.newgrep(argv, files=fvals)
            eq("differential %s %r rc" % (f, argv), rn["rc"], ro["rc"])
            eq("differential %s %r out" % (f, argv), rn["out"], ro["out"])
            eq("differential %s %r err" % (f, argv), rn["err"], ro["err"])
    # warm identical on native fixtures
    for f in ("nat", "nat_unterm", "stress"):
        ro = s.oldgrep(["grep", "-n", "alpha", "F"], files={"F": files[f]},
                       warm=True)
        rn = s.newgrep(["grep", "-n", "alpha", "F"], files={"F": files[f]},
                       warm=True)
        eq("warm differential %s out" % f, rn["out"], ro["out"])
        eq("warm differential %s rc" % f, rn["rc"], ro["rc"])


@case("cold/warm cycles <= +10% on native $8D corpora")
def _(s):
    stress = mk_stress(2000)
    stress2 = mk_stress(1000, "s2")
    workloads = [
        ("stress_c", ["grep", "-c", "NEEDLE_TOKEN", "F"],
         {"F": stress}),
        ("stress_v", ["grep", "-v", "NEEDLE_TOKEN", "F"],
         {"F": stress}),
        ("stress_n", ["grep", "-n", "NEEDLE_TOKEN", "F"],
         {"F": stress}),
        ("stress_i", ["grep", "-i", "needle_token", "F"],
         {"F": stress}),
        ("stress_F", ["grep", "-F", "NEEDLE_TOKEN", "F"],
         {"F": stress}),
        ("stress_x", ["grep", "-x", "00007 NEEDLE_TOKEN alpha beta gamma delta",
                      "F"], {"F": stress}),
        ("stress_q", ["grep", "-q", "NEEDLE_TOKEN", "F"],
         {"F": stress}),
        ("stress_multi", ["grep", "-c", "NEEDLE_TOKEN", "F", "G"],
         {"F": stress, "G": stress2}),
    ]
    rows = []
    for name, argv, files in workloads:
        ro = s.oldgrep(argv, files=files, warm=True)
        rn = s.newgrep(argv, files=files, warm=True)
        eq("%s rc" % name, rn["rc"], ro["rc"])
        eq("%s out" % name, rn["out"], ro["out"])
        eq("%s err" % name, rn["err"], ro["err"])
        for phase in ("cold", "warm"):
            o = ro[phase]
            n = rn[phase]
            check(o > 0 and n > 0, "%s %s missing cycles" % (name, phase))
            delta = n / o - 1.0
            check(n <= o * MAX_DELTA,
                  "%s %s cycles %d vs incumbent %d (%+.2f%%) exceeds +10%%"
                  % (name, phase, n, o, delta * 100.0))
            rows.append((name, phase, o, n, delta))
    s.cycle_rows = rows


def find_merlin():
    cand = ROOT / "toolchains/.install/maux-tools/bin/merlin32"
    if cand.is_file() and os.access(str(cand), os.X_OK):
        return cand
    w = shutil.which("merlin32")
    if w:
        return Path(w)
    return None


def ensure_a2minix():
    a2m = ROOT / "build/tools/a2minix"
    if a2m.is_file() and os.access(str(a2m), os.X_OK):
        return a2m
    go = shutil.which("go")
    if not go:
        raise SetupError("a2minix missing and go not found")
    env = os.environ.copy()
    env.update(GOCACHE=str(ROOT / "build/gocache"),
               GOPATH=str(ROOT / "build/gopath"),
               GOFLAGS="-buildvcs=false")
    subprocess.run([go, "build", "-o", str(a2m), "./cmd/a2minix"],
                   cwd=str(ROOT), env=env, check=True)
    return a2m


def materialize_old_source(work: Path) -> Path:
    """Write pre-A2-3474 src/bin/{grep.s,grepbody.s} + symlink liba/inc."""
    maux = ROOT / "third_party/src/maux-patched"
    srcdir = work / "oldsrc"
    (srcdir / "src/bin").mkdir(parents=True, exist_ok=True)
    (srcdir / "build").mkdir(parents=True, exist_ok=True)
    rev = ""
    try:
        rev = subprocess.check_output(
            ["git", "-C", str(maux), "log", "-1", "--format=%H",
             "--grep=A2-3474", "--", "src/bin/grepbody.s"],
            text=True, stderr=subprocess.DEVNULL).strip()
    except Exception:
        rev = ""
    if rev:
        for rel in ("src/bin/grep.s", "src/bin/grepbody.s"):
            data = subprocess.check_output(
                ["git", "-C", str(maux), "show", rev + "^:" + rel])
            (srcdir / rel).write_bytes(data)
    else:
        # Fallback: copy current files and reverse the 0045 patch.
        for rel in ("src/bin/grep.s", "src/bin/grepbody.s"):
            src = maux / rel
            if not src.is_file():
                raise SetupError("missing %s to derive old source" % src)
            (srcdir / rel).write_bytes(src.read_bytes())
        patches = sorted((ROOT / "third_party/patches/maux").glob(
            "*A2-3474*.patch"))
        if not patches:
            raise SetupError("cannot locate A2-3474 patch to reverse")
        p = subprocess.run(
            ["patch", "-R", "-p1", "-d", str(srcdir), "-i", str(patches[0])],
            capture_output=True, text=True)
        if p.returncode != 0:
            raise SetupError("reverse patch failed: %s" % p.stdout + p.stderr)
    for rel, target in (("inc", maux / "inc"),
                         ("src/liba", maux / "src/liba")):
        dst = srcdir / rel
        if not dst.exists():
            os.symlink(str(target), str(dst))
    return srcdir


def build_old_grep(work: Path) -> Path:
    merlin = find_merlin()
    if not merlin:
        raise SetupError("merlin32 not found; pass --old-grep FILE")
    srcdir = materialize_old_source(work)
    p = subprocess.run([str(merlin), "src/bin/grep.s"], cwd=str(srcdir),
                       capture_output=True, text=True, timeout=120)
    outbin = srcdir / "build/grep.bin"
    if p.returncode != 0 or not outbin.is_file():
        raise SetupError("old grep assemble failed:\n%s\n%s" %
                         (p.stdout, p.stderr))
    return outbin


def verify_bin(path: Path, want_size: int, want_sha: str, label: str):
    data = path.read_bytes()
    if len(data) != want_size or hashlib.sha256(data).hexdigest() != want_sha:
        raise SetupError(
            "%s binary provenance mismatch: size=%d sha256=%s "
            "(want %d %s)" % (label, len(data),
                              hashlib.sha256(data).hexdigest(),
                              want_size, want_sha))
    return data


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--card", default=str(
        ROOT / "build/disks/maux-direct-workstation.hdv"))
    ap.add_argument("--old-grep", default=None)
    ap.add_argument("--new-grep", default=None)
    ap.add_argument("--keep", action="store_true")
    a = ap.parse_args()
    tmp = Path(tempfile.mkdtemp(prefix="a2-3474-suite-"))
    try:
        # Compile the cmdsim_a2_3170 harness (has --dir and --warm-rerun).
        harness = tmp / "cmdsim"
        vr = ROOT / "tools/vendor/vrEmu6502/src"
        subprocess.run(
            ["gcc", "-std=gnu99", "-O2", "-Wall", "-Wextra", "-Werror",
             "-Wno-error=maybe-uninitialized", "-DVR_EMU_6502_STATIC",
             "-I", str(vr), "-o", str(harness),
             str(ROOT / "os/maux/direct/test/cmdsim_a2_3170.c"),
             str(vr / "vrEmu6502.c")], check=True)

        if a.new_grep:
            newp = Path(a.new_grep)
        else:
            card = Path(a.card)
            if not card.is_file() or card.stat().st_size == 0:
                raise SetupError(
                    "card not found: %s (build the workstation card first "
                    "or pass --new-grep)" % card)
            a2m = ensure_a2minix()
            newp = tmp / "grep.shipped"
            with open(newp, "wb") as fh:
                subprocess.run([str(a2m), "cat", str(card), "/bin/grep"],
                               stdout=fh, check=True)
        verify_bin(newp, NEW_SIZE, NEW_SHA, "candidate /bin/grep")
        built = ROOT / "third_party/src/maux-patched/build/grep.bin"
        if built.is_file():
            verify_bin(built, NEW_SIZE, NEW_SHA,
                       "third_party/src/maux-patched/build/grep.bin")
            if newp.read_bytes() != built.read_bytes():
                raise SetupError("shipped /bin/grep differs from "
                                 "maux-patched/build/grep.bin")
        if a.new_grep:
            pass
        else:
            # Provenance: card /bin/grep must equal the patched build output.
            if not built.is_file():
                raise SetupError("missing %s" % built)

        if a.old_grep:
            oldp = Path(a.old_grep)
        else:
            oldp = build_old_grep(tmp)
        verify_bin(oldp, OLD_SIZE, OLD_SHA, "incumbent b951861e grep")

        if NEW_SIZE > SIZE_CAP:
            raise SetupError("new grep %d B exceeds %d B cap" %
                             (NEW_SIZE, SIZE_CAP))

        sim = Sim(harness, tmp)
        suite = Suite(sim, oldp, newp)
        fails = 0
        passed = 0
        for name, fn in CASES:
            try:
                fn(suite)
                passed += 1
                print("PASS %s" % name)
            except Failure as e:
                fails += 1
                print("FAIL %s: %s" % (name, e))
            except Exception as e:
                fails += 1
                print("FAIL %s: %s: %s" % (name, type(e).__name__, e))
                import traceback
                traceback.print_exc()
        print("size: incumbent=%d B sha256=%s" % (OLD_SIZE, OLD_SHA))
        print("size: patched  =%d B sha256=%s (+%d B, +%.2f%%, cap %d B)"
              % (NEW_SIZE, NEW_SHA, NEW_SIZE - OLD_SIZE,
                 100.0 * (NEW_SIZE - OLD_SIZE) / OLD_SIZE, SIZE_CAP))
        if suite.cycle_rows:
            print("cold/warm cycles (cmdsim_a2_3170 --warm-rerun, "
                  "native $8D corpus, <= +10% gate):")
            print("  %-13s %-4s %12s %12s %9s"
                  % ("workload", "phase", "incumbent", "patched", "delta"))
            for name, phase, o, n, d in suite.cycle_rows:
                print("  %-13s %-4s %12d %12d %+8.2f%%"
                      % (name, phase, o, n, d * 100.0))
        print("SUMMARY: %d cases, %d new-grep runs, %d old-grep runs, "
              "%d failed, 0 MAME boots"
              % (len(CASES), suite.new_runs, suite.old_runs, fails))
        if fails:
            print("A2-3474: FAIL (%d failed cases)" % fails)
            return 1
        print("A2-3474: PASS (%d cases, %d new + %d incumbent guest runs, "
              "0 MAME boots; native grep %d B <= %d B, cold/warm <= +10%%)"
              % (passed, suite.new_runs, suite.old_runs, NEW_SIZE, SIZE_CAP))
        return 0
    except SetupError as e:
        print("A2-3474: SETUP ERROR: %s" % e, file=sys.stderr)
        return 2
    finally:
        if a.keep:
            print("kept %s" % tmp)
        else:
            shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
