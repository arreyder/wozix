#!/usr/bin/env python3
"""A2-3051: deterministic a2emu65/vrEmu6502 option & edge-case suite for the
SHIPPED 65C02 /bin/{head,tail,tee,cat} binaries extracted from the built
workstation card. No host-GNU mocks: the guest binaries run under cmdsim
(os/maux/direct/test/cmdsim.c) with a $FF00 syscall shim; expected outputs
are python models of the shipped assembly semantics (src/bin/{cat,head,
tail,tee}.s in the patched maux tree), compared as exact bytes + exit codes.

Guest byte conventions (shipped): messages are high-bit ASCII with $8D
terminators; tool.file/stdin bytes are raw. head/tail count BOTH $8D and
$0D as line terminators; tail normalizes each output line with a trailing
$8D and truncates stored lines at 255 bytes and at embedded NUL on output
(PUTS); head copies bytes verbatim through the Nth terminator.

Usage: test-cmdsim.py [--card HDV] [--bin-dir DIR] [--keep]
  Default card: build/disks/maux-direct-workstation.hdv in the repo root
  (build it first: os/maux/build.sh patched + scripts/
  build-direct-workstation-image.sh). Binaries are extracted with
  build/tools/a2minix; the harness is compiled from
  os/maux/direct/test/cmdsim.c with the vendored vrEmu6502.
"""
import argparse, os, subprocess, sys, tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
CR = 0x8D
LF = 0x0A
TERM = (0x8D, 0x0D)

def hi(s: str) -> bytes:
    return bytes((ord(c) | 0x80) for c in s) + b"\x8d"

def lines_of(data: bytes):
    """tail RDLINE model: split on $8D/$0D (consumed), 255-byte forced
    breaks, final unterminated partial line counts if non-empty."""
    out, cur = [], bytearray()
    for b in data:
        if b in TERM:
            out.append(bytes(cur)); cur = bytearray()
        else:
            cur.append(b)
            if len(cur) == 255:
                out.append(bytes(cur)); cur = bytearray()
    if cur:
        out.append(bytes(cur))
    return out

def tail_model(data: bytes, n: int) -> bytes:
    ls = lines_of(data)
    sel = ls[-n:] if n else []
    return b"".join(l.split(b"\x00")[0] + b"\x8d" for l in sel)

def head_model(data: bytes, n: int, count_bytes: bool = False) -> bytes:
    if count_bytes:
        return data[:n]
    out, seen = bytearray(), 0
    for b in data:
        out.append(b)
        if b in TERM:
            seen += 1
            if seen >= n:
                break
    return bytes(out)

CASES = []  # (name, fn) filled below; fn(run) -> None, raises on mismatch

def case(name):
    def deco(fn):
        CASES.append((name, fn)); return fn
    return deco

class Guest:
    def __init__(self, harness, bindir, tmp):
        self.h, self.bindir, self.tmp = harness, bindir, Path(tmp)
        self.n = 0
    def run(self, tool, args, stdin=b"", files=None, dirs=(), wfiles=()):
        """files: {guestname: bytes} read-only; wfiles: {guestname: bytes|None}
        preloaded writable. Returns (status, stdout, stderr, {wfile: bytes})."""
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

APPLE = b"one\x8dtwo\x8dthree\x8d"
MIXED = b"one\x8dtwo\x0dthree\x8d"          # CR and LF-style CR both terminate
CRLF = b"one\x0d\ntwo\x0d\nthree\x0d\n"     # $0D terminates; $0A is data
LFONLY = b"one\ntwo\nthree\n"               # $0A never terminates for head/tail
BLANKS = b"\x8d\x8d\x8d"
UNTERM = b"one\x8dtwo"                      # no final terminator
LONG300 = b"x" * 300 + b"\x8d" + b"tail\x8d"
BIN600 = bytes((i * 37 + 11) & 0xFF for i in range(600))
TWELVE = b"".join(b"L%d\x8d" % i for i in range(1, 13))

# ---------------- cat ----------------
@case("cat stdin empty")
def _(g):
    st, out, err, _ = g.run("cat", [], b"")
    eq("status", st, 0); eq("stdout", out, b""); eq("stderr", err, b"")

@case("cat stdin binary 600B verbatim")
def _(g):
    st, out, err, _ = g.run("cat", [], BIN600)
    eq("status", st, 0); eq("stdout", out, BIN600); eq("stderr", err, b"")

@case("cat file verbatim (LF bytes are data)")
def _(g):
    st, out, err, _ = g.run("cat", ["f1"], b"", {"f1": CRLF + BIN600})
    eq("status", st, 0); eq("stdout", out, CRLF + BIN600)

@case("cat missing in middle: skips, exit 1, exact stderr")
def _(g):
    st, out, err, _ = g.run("cat", ["f1", "nope", "f2"], b"", {"f1": APPLE, "f2": b"z\x8d"})
    eq("status", st, 1); eq("stdout", out, APPLE + b"z\x8d")
    eq("stderr", err, hi("cat: cannot open nope") + hi("cat: nope: Is a directory"))

@case("cat lone dash splices stdin repeatedly")
def _(g):
    st, out, err, _ = g.run("cat", ["f1", "-", "-", "f2"], b"IN\x8d", {"f1": b"A", "f2": b"B"})
    eq("status", st, 0); eq("stdout", out, b"AIN\x8dB")

@case("cat -u leading accepted; -u after file is a filename")
def _(g):
    st, out, err, _ = g.run("cat", ["-u", "f1"], b"", {"f1": APPLE})
    eq("status", st, 0); eq("stdout", out, APPLE)
    st, out, err, _ = g.run("cat", ["f1", "-u"], b"", {"f1": APPLE})
    eq("status", st, 1); eq("stdout", out, APPLE)
    eq("stderr", err, hi("cat: cannot open -u") + hi("cat: -u: Is a directory"))

@case("cat -u alone copies stdin")
def _(g):
    st, out, err, _ = g.run("cat", ["-u"], b"xy\x8d")
    eq("status", st, 0); eq("stdout", out, b"xy\x8d")

@case("cat -- is a filename (own parser, no GETOPT)")
def _(g):
    st, out, err, _ = g.run("cat", ["--"], b"")
    eq("status", st, 1); eq("stderr", err, hi("cat: cannot open --") + hi("cat: --: Is a directory"))

@case("cat directory refused via GFI, exit 1")
def _(g):
    st, out, err, _ = g.run("cat", ["adir"], b"", {}, dirs=("adir",))
    eq("status", st, 1); eq("stdout", out, b"")
    eq("stderr", err, hi("cat: adir: Is a directory"))

@case("cat two files concatenated in order, >512B record intact")
def _(g):
    st, out, err, _ = g.run("cat", ["f1", "f2"], b"", {"f1": BIN600[:512], "f2": BIN600[512:]})
    eq("status", st, 0); eq("stdout", out, BIN600)

# ---------------- head ----------------
@case("head default 10 of 12 lines")
def _(g):
    st, out, err, _ = g.run("head", ["f1"], b"", {"f1": TWELVE})
    eq("status", st, 0); eq("stdout", out, head_model(TWELVE, 10))

@case("head -n 2, -n2, -2 spellings agree")
def _(g):
    for args in (["-n", "2"], ["-n2"], ["-2"]):
        st, out, err, _ = g.run("head", args + ["f1"], b"", {"f1": APPLE})
        eq(f"status {args}", st, 0); eq(f"stdout {args}", out, b"one\x8dtwo\x8d")

@case("head -c 5 counts bytes, attached and separate")
def _(g):
    for args in (["-c", "5"], ["-c5"]):
        st, out, err, _ = g.run("head", args + ["f1"], b"", {"f1": APPLE})
        eq(f"stdout {args}", out, b"one\x8dt")

@case("head -n 0 and -c 0 copy nothing")
def _(g):
    for args in (["-n", "0"], ["-c", "0"]):
        st, out, err, _ = g.run("head", args + ["f1"], b"", {"f1": APPLE})
        eq(f"status {args}", st, 0); eq(f"stdout {args}", out, b"")

@case("head stdin mixed terminators; CRLF is one line, kept whole")
def _(g):
    st, out, err, _ = g.run("head", ["-n", "2"], MIXED)
    eq("stdout", out, b"one\x8dtwo\x0d")
    st, out, err, _ = g.run("head", ["-n", "1"], CRLF)
    eq("stdout CRLF", out, b"one\x0d\x0a")
    st, out, err, _ = g.run("head", ["-n", "1"], b"one\x8d\x0atwo")
    eq("stdout $8D last line: no look-ahead", out, b"one\x8d")

@case("head LF-only input: $0A ends a line, bytes kept")
def _(g):
    st, out, err, _ = g.run("head", ["-n", "1", "f1"], b"", {"f1": LFONLY})
    eq("status", st, 0); eq("stdout", out, LFONLY[:LFONLY.index(b"\x0a") + 1])

@case("head unterminated final line copied as-is, no synthesized CR")
def _(g):
    st, out, err, _ = g.run("head", ["-n", "5", "f1"], b"", {"f1": UNTERM})
    eq("stdout", out, UNTERM)

@case("head blank lines")
def _(g):
    st, out, err, _ = g.run("head", ["-n", "2", "f1"], b"", {"f1": BLANKS})
    eq("stdout", out, b"\x8d\x8d")

@case("head long 300B line: no line cap, copies through terminator")
def _(g):
    st, out, err, _ = g.run("head", ["-n", "1", "f1"], b"", {"f1": LONG300})
    eq("stdout", out, b"x" * 300 + b"\x8d")

@case("head multi-file headers, blank-line separated")
def _(g):
    st, out, err, _ = g.run("head", ["-n", "1", "f1", "f2"], b"", {"f1": APPLE, "f2": b"z\x8dy\x8d"})
    eq("status", st, 0)
    eq("stdout", out, hi("==> f1 <==")[:-1] + b"\x8d" + b"one\x8d" + b"\x8d" + hi("==> f2 <==")[:-1] + b"\x8d" + b"z\x8d")

@case("head multi-file with missing middle: no header/blank charged")
def _(g):
    st, out, err, _ = g.run("head", ["-n", "1", "f1", "nope", "f2"], b"", {"f1": APPLE, "f2": b"z\x8d"})
    eq("status", st, 1)
    eq("stdout", out, hi("==> f1 <==")[:-1] + b"\x8d" + b"one\x8d" + b"\x8d" + hi("==> f2 <==")[:-1] + b"\x8d" + b"z\x8d")
    eq("stderr", err, hi("head: cannot open nope"))

@case("head -n 0 multi-file still prints headers")
def _(g):
    st, out, err, _ = g.run("head", ["-n", "0", "f1", "f2"], b"", {"f1": APPLE, "f2": APPLE})
    eq("stdout", out, hi("==> f1 <==")[:-1] + b"\x8d\x8d" + hi("==> f2 <==")[:-1] + b"\x8d")

@case("head usage errors exit 2: -n x, -n empty, unknown -z")
def _(g):
    for args in (["-n", "x"], ["-n", ""], ["-z"]):
        st, out, err, _ = g.run("head", args, b"")
        eq(f"status {args}", st, 2)
        eq(f"stderr {args}", err, hi("usage: head [-n N | -N] [file ...]"))

@case("head -c/-n share one accumulator and -c mode is sticky (shipped quirk)")
def _(g):
    data = bytes(range(1, 200))
    st, out, err, _ = g.run("head", ["-c", "5", "-n", "2", "f1"], b"", {"f1": data})
    eq("stdout -c5 -n2 (52 bytes)", out, data[:52])
    st, out, err, _ = g.run("head", ["-n", "2", "-c", "5", "f1"], b"", {"f1": data})
    eq("stdout -n2 -c5 (25 bytes)", out, data[:25])

@case("head empty stdin and empty file")
def _(g):
    st, out, err, _ = g.run("head", [], b"")
    eq("stdin", (st, out), (0, b""))
    st, out, err, _ = g.run("head", ["f1"], b"", {"f1": b""})
    eq("file", (st, out), (0, b""))

# ---------------- tail ----------------
@case("tail default 10 of 12 lines")
def _(g):
    st, out, err, _ = g.run("tail", ["f1"], b"", {"f1": TWELVE})
    eq("status", st, 0); eq("stdout", out, tail_model(TWELVE, 10))

@case("tail -n 2, -n2, -2 spellings agree")
def _(g):
    for args in (["-n", "2"], ["-n2"], ["-2"]):
        st, out, err, _ = g.run("tail", args + ["f1"], b"", {"f1": APPLE})
        eq(f"stdout {args}", out, b"two\x8dthree\x8d")

@case("tail -c 5 raw last bytes, no CR framing")
def _(g):
    st, out, err, _ = g.run("tail", ["-c", "5", "f1"], b"", {"f1": APPLE})
    eq("status", st, 0); eq("stdout", out, APPLE[-5:])

@case("tail -n 0 and -c 0 print nothing, exit 0")
def _(g):
    for args in (["-n", "0"], ["-c", "0"]):
        st, out, err, _ = g.run("tail", args + ["f1"], b"", {"f1": APPLE})
        eq(f"status {args}", st, 0); eq(f"stdout {args}", out, b"")

@case("tail stdin Apple lines")
def _(g):
    st, out, err, _ = g.run("tail", ["-n", "1"], APPLE)
    eq("stdout", out, b"three\x8d")

@case("tail unterminated final line normalized with trailing CR")
def _(g):
    st, out, err, _ = g.run("tail", ["-n", "2", "f1"], b"", {"f1": UNTERM})
    eq("stdout", out, b"one\x8dtwo\x8d")

@case("tail LF-only input is one unterminated line")
def _(g):
    st, out, err, _ = g.run("tail", ["-n", "1", "f1"], b"", {"f1": LFONLY})
    eq("stdout", out, LFONLY + b"\x8d")

@case("tail CRLF: $0D terminates, $0A starts next line")
def _(g):
    st, out, err, _ = g.run("tail", ["-n", "2", "f1"], b"", {"f1": CRLF})
    eq("stdout", out, tail_model(CRLF, 2))

@case("tail blank lines")
def _(g):
    st, out, err, _ = g.run("tail", ["-n", "2", "f1"], b"", {"f1": BLANKS})
    eq("stdout", out, b"\x8d\x8d")

@case("tail 300B line forced-split at 255 (no silent truncation)")
def _(g):
    st, out, err, _ = g.run("tail", ["-n", "2", "f1"], b"", {"f1": LONG300})
    eq("stdout -n2", out, b"x" * 45 + b"\x8d" + b"tail\x8d")
    st, out, err, _ = g.run("tail", ["-n", "3", "f1"], b"", {"f1": LONG300})
    eq("stdout -n3", out, b"x" * 255 + b"\x8d" + b"x" * 45 + b"\x8d" + b"tail\x8d")

@case("tail bounds are loud exit 2: -n 65, -c 256")
def _(g):
    st, out, err, _ = g.run("tail", ["-n", "65"], b"")
    eq("status -n65", st, 2); eq("stderr -n65", err, hi("tail: -N too large (max 64)"))
    st, out, err, _ = g.run("tail", ["-c", "256"], b"")
    eq("status -c256", st, 2); eq("stderr -c256", err, hi("tail: -c count too large (max 255)"))

@case("tail -n 64 accepted on 70-line file")
def _(g):
    data = b"".join(b"L%d\x8d" % i for i in range(70))
    st, out, err, _ = g.run("tail", ["-n", "64", "f1"], b"", {"f1": data})
    eq("status", st, 0); eq("stdout", out, tail_model(data, 64))

@case("tail two operands is usage exit 2; missing file exit 1")
def _(g):
    st, out, err, _ = g.run("tail", ["f1", "f2"], b"", {"f1": APPLE, "f2": APPLE})
    eq("status 2ops", st, 2); eq("stderr 2ops", err, hi("usage: tail [-f] [-n N | -N | -c N] [file]"))
    st, out, err, _ = g.run("tail", ["nope"], b"")
    eq("status missing", st, 1); eq("stderr missing", err, hi("tail: cannot open nope"))

@case("tail embedded NUL truncates output line at PUTS (shipped)")
def _(g):
    data = b"ab\x00cd\x8def\x8d"
    st, out, err, _ = g.run("tail", ["-n", "2", "f1"], b"", {"f1": data})
    eq("stdout", out, b"ab\x8def\x8d")

@case("tail -c/-n sticky byte mode with shared accumulator (shipped quirk)")
def _(g):
    data = bytes(range(1, 200))
    st, out, err, _ = g.run("tail", ["-c", "5", "-n", "2", "f1"], b"", {"f1": data})
    eq("stdout -c5 -n2 (last 52)", out, data[-52:])
    st, out, err, _ = g.run("tail", ["-n", "2", "-c", "5", "f1"], b"", {"f1": data})
    eq("stdout -n2 -c5 (last 25)", out, data[-25:])

@case("tail -f on stdin is ignored (normal exit)")
def _(g):
    st, out, err, _ = g.run("tail", ["-f", "-n", "1"], APPLE)
    eq("status", st, 0); eq("stdout", out, b"three\x8d")

@case("tail empty inputs")
def _(g):
    st, out, err, _ = g.run("tail", [], b"")
    eq("stdin", (st, out), (0, b""))
    st, out, err, _ = g.run("tail", ["-c", "5", "f1"], b"", {"f1": b""})
    eq("file -c", (st, out), (0, b""))

# ---------------- tee ----------------
@case("tee stdin to stdout and one file, binary-safe")
def _(g):
    st, out, err, got = g.run("tee", ["out1"], BIN600, {}, wfiles={"out1": None})
    eq("status", st, 0); eq("stdout", out, BIN600); eq("file", got["out1"], BIN600)

@case("tee to two files")
def _(g):
    st, out, err, got = g.run("tee", ["o1", "o2"], APPLE, {}, wfiles={"o1": None, "o2": None})
    eq("status", st, 0); eq("o1", got["o1"], APPLE); eq("o2", got["o2"], APPLE)

@case("tee default truncates existing longer file")
def _(g):
    st, out, err, got = g.run("tee", ["o1"], b"new\x8d", {}, wfiles={"o1": b"oldcontent\x8dmore\x8d"})
    eq("status", st, 0); eq("file", got["o1"], b"new\x8d")

@case("tee -a appends to existing file")
def _(g):
    st, out, err, got = g.run("tee", ["-a", "o1"], b"new\x8d", {}, wfiles={"o1": b"old\x8d"})
    eq("status", st, 0); eq("file", got["o1"], b"old\x8dnew\x8d"); eq("stdout", out, b"new\x8d")

@case("tee no file and unknown option are usage exit 2")
def _(g):
    st, out, err, _ = g.run("tee", [], b"x")
    eq("status none", st, 2); eq("stderr none", err, hi("usage: tee [-ai] file..."))
    st, out, err, _ = g.run("tee", ["-x", "o1"], b"x", {}, wfiles={"o1": None})
    eq("status -x", st, 2); eq("stderr -x", err, hi("usage: tee [-ai] file..."))

@case("tee six files is loud usage exit 2 (cap 5)")
def _(g):
    names = [f"o{i}" for i in range(6)]
    st, out, err, _ = g.run("tee", names, b"x", {}, wfiles={n: None for n in names})
    eq("status", st, 2); eq("stderr", err, hi("tee: too many files (max 5)"))

@case("tee -i accepted")
def _(g):
    st, out, err, got = g.run("tee", ["-i", "o1"], b"hi\x8d", {}, wfiles={"o1": None})
    eq("status", st, 0); eq("file", got["o1"], b"hi\x8d")

@case("tee bad destination skipped, others continue, exit 1")
def _(g):
    st, out, err, got = g.run("tee", ["o1", "badir", "o2"], APPLE, {},
                               wfiles={"o1": None, "o2": None}, dirs=("badir",))
    eq("status", st, 1); eq("stdout", out, APPLE)
    eq("o1", got["o1"], APPLE); eq("o2", got["o2"], APPLE)
    eq("stderr", err, hi("tee: cannot open badir"))

@case("tee empty stdin creates empty file, exit 0")
def _(g):
    st, out, err, got = g.run("tee", ["o1"], b"", {}, wfiles={"o1": None})
    eq("status", st, 0); eq("stdout", out, b""); eq("file", got["o1"], b"")

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--card", default=str(ROOT / "build/disks/maux-direct-workstation.hdv"))
    ap.add_argument("--bin-dir", default=None, help="pre-extracted /bin dir (skip card extraction)")
    ap.add_argument("--keep", action="store_true")
    a = ap.parse_args()
    tmp = Path(tempfile.mkdtemp(prefix="cmdsim-"))
    try:
        harness_src = ROOT / "os/maux/direct/test/cmdsim.c"
        harness = tmp / "cmdsim"
        vr = ROOT / "tools/vendor/vrEmu6502/src"
        subprocess.run(["gcc", "-std=gnu99", "-O2", "-Wall", "-Wextra", "-Werror", "-Wno-error=maybe-uninitialized",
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
            for t in ("head", "tail", "tee", "cat"):
                with open(bindir / t, "wb") as fh:
                    subprocess.run([str(a2minix), "cat", str(card), f"/bin/{t}"], stdout=fh, check=True)
        g = Guest(harness, bindir, tmp)
        fails = 0
        for name, fn in CASES:
            try:
                fn(g); print(f"PASS {name}")
            except Exception as e:
                fails += 1; print(f"FAIL {name}: {e}")
        print(f"cmdsim suite: {len(CASES) - fails}/{len(CASES)} passed")
        return 1 if fails else 0
    finally:
        if not a.keep:
            import shutil; shutil.rmtree(tmp, ignore_errors=True)
        else:
            print(f"kept {tmp}")

if __name__ == "__main__":
    sys.exit(main())
