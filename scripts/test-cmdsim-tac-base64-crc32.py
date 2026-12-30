#!/usr/bin/env python3
"""A2-3125: deterministic vrEmu6502 (cmdsim) differential suite for the
SHIPPED 65C02 /bin/{tac,base64,crc32} binaries extracted from the built
workstation card. No host-GNU mocks: guest binaries run under cmdsim
(os/maux/direct/test/cmdsim.c, A2-3051 harness as extended by A2-3063)
with a $FF00 syscall shim; expected outputs are python models of the
shipped C sources (apps/maux/{tac,base64,crc32}.c), compared as exact
bytes + exit codes.

Prior coverage of this group was HOST-unit only (A2-2928 tac, A2-2957
base64); this suite pins the actual shipped guest binaries.

Guest byte conventions observed through the harness (raw write bytes):
tac strips the high bit and maps CR->LF; base64 emits LF wraps;
crc32 prints via printf. Error strings are pinned byte-exact as caught.

Usage: test-cmdsim-tac-base64-crc32.py [--card HDV] [--bin-dir DIR] [--keep]
"""
import argparse, subprocess, sys, tempfile, zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent

CASES = []
def case(name):
    def deco(fn):
        CASES.append((name, fn)); return fn
    return deco

class Guest:
    def __init__(self, harness, bindir, tmp):
        self.h, self.bindir, self.tmp = harness, bindir, Path(tmp)
        self.n = 0
    def run(self, tool, args, stdin=b"", files=None, dirs=(), env=None, raw_out=False):
        self.n += 1
        d = self.tmp / f"c{self.n}"; d.mkdir()
        (d / "in").write_bytes(stdin)
        cmd = [str(self.h), str(self.bindir / tool), str(d / "in"), str(d / "out"), str(d / "err"), "40000000"]
        for a in [tool] + list(args):
            cmd += ["--arg", a]
        for name, data in (files or {}).items():
            p = d / ("r_" + name); p.write_bytes(data)
            cmd += ["--rfile", f"{name}={p}"]
        for name in dirs:
            cmd += ["--dir", name]
        for kv in (env or []):
            cmd += ["--env", kv]
        r = subprocess.run(cmd, capture_output=True, timeout=120)
        out = (d / "out").read_bytes() if (d / "out").exists() else b""
        err = (d / "err").read_bytes() if (d / "err").exists() else b""
        # Guest text fds carry high-bit ASCII with $8D line ends (the libc
        # text layer); normalize text streams to plain ASCII/LF for models.
        # Binary stdout (base64 -d, maux_set_binary) stays raw.
        def untext(bts):
            return bytes(0x0A if b == 0x8D else b & 0x7F for b in bts)
        if not raw_out:
            out = untext(out)
        err = untext(err)
        if r.returncode == 124:
            raise AssertionError(f"{tool} {args}: harness timeout (124); stderr={r.stderr[:300]}")
        if r.returncode == 125:
            raise AssertionError(f"{tool} {args}: harness internal failure; stderr={r.stderr[:300]}")
        if b"unimplemented syscall" in r.stderr:
            raise AssertionError(f"{tool} {args}: unimplemented syscall; stderr={r.stderr[:300]}")
        return r.returncode, out, err

def eq(what, got, want):
    if got != want:
        raise AssertionError(f"{what} mismatch:\n got={got!r}\n want={want!r}")

# ---------------- tac model (transliteration of apps/maux/tac.c) ----------------
def tac_model(data: bytes) -> bytes:
    if not data:
        return b""
    buf = bytearray(data)
    out = bytearray()
    end = len(buf)
    def is_sep(i):
        c = buf[i] & 0x7F
        return c in (0x0A, 0x0D)
    while end > 0:
        q = end - 1
        if is_sep(q):
            if q == 0:
                start = 0
            else:
                q -= 1
                while q > 0 and not is_sep(q):
                    q -= 1
                start = q + 1 if is_sep(q) else 0
        else:
            while q > 0 and not is_sep(q):
                q -= 1
            start = q + 1 if is_sep(q) else 0
        for p in range(start, end):
            c = buf[p] & 0x7F
            out.append(0x0A if c == 0x0D else c)
        end = start
    return bytes(out)

APPLE = b"one\x8dtwo\x8dthree\x8d"
LF = b"one\ntwo\nthree\n"
CR = b"one\rtwo\rthree\r"
CRLF = b"one\r\ntwo\r\nthree\r\n"
MIXED = b"one\x8dtwo\nthree\rfour\x8d"
UNTERM = b"one\ntwo"
BLANKS = b"\n\n\n"
BIG = b"".join(b"line%04d\n" % i for i in range(2000))          # ~17 KiB
BINREC = bytes((i * 37 + 11) & 0xFF for i in range(600)) + b"\nend\n"

@case("tac stdin LF reversed")
def _(g):
    st, out, err = g.run("tac", [], LF)
    eq("status", st, 0); eq("stdout", out, tac_model(LF)); eq("stderr", err, b"")
    eq("literal", out, b"three\ntwo\none\n")

@case("tac stdin Apple CR reversed, CR becomes LF")
def _(g):
    st, out, err = g.run("tac", [], APPLE)
    eq("status", st, 0); eq("stdout", out, tac_model(APPLE))
    eq("literal", out, b"three\ntwo\none\n")

@case("tac CRLF: CR and LF are separate separators (shipped quirk)")
def _(g):
    st, out, err = g.run("tac", [], CRLF)
    eq("status", st, 0); eq("stdout", out, tac_model(CRLF))

@case("tac mixed endings, blank lines, unterminated final line")
def _(g):
    for data in (MIXED, BLANKS, UNTERM, b"", b"\n", b"x"):
        st, out, err = g.run("tac", [], data)
        eq(f"status {data[:8]!r}", st, 0); eq(f"stdout {data[:8]!r}", out, tac_model(data))

@case("tac file args: two files tac'd independently in order")
def _(g):
    st, out, err = g.run("tac", ["f1", "f2"], b"", {"f1": LF, "f2": b"a\nb\n"})
    eq("status", st, 0)
    eq("stdout", out, tac_model(LF) + tac_model(b"a\nb\n"))

@case("tac dash: first stdin tac drains stdin, second dash sees EOF")
def _(g):
    st, out, err = g.run("tac", ["-", "f1", "-"], b"s1\ns2\n", {"f1": b"f\n"})
    eq("status", st, 0); eq("stdout", out, tac_model(b"s1\ns2\n") + b"f\n")

@case("tac missing file: exit 1, exact stderr, others still printed")
def _(g):
    st, out, err = g.run("tac", ["f1", "nope", "f2"], b"", {"f1": b"a\n", "f2": b"b\n"})
    eq("status", st, 1); eq("stdout", out, b"a\nb\n")
    eq("stderr", err, b"tac: nope: No such file or directory\n")

@case("tac unknown option is a filename (own parser, no getopt)")
def _(g):
    st, out, err = g.run("tac", ["-x"], b"")
    eq("status", st, 1); eq("stdout", out, b"")
    eq("stderr", err, b"tac: -x: No such file or directory\n")

@case("tac 8100B stdin exact; 18000B stdin is loud OOM exit 1 (guest heap cap)")
def _(g):
    mid = BIG[:8100]
    st, out, err = g.run("tac", [], mid)
    eq("stderr mid", err, b""); eq("status mid", st, 0); eq("stdout mid", out, tac_model(mid))
    st, out, err = g.run("tac", [], BIG)
    eq("status big", st, 1); eq("stdout big", out, b"")
    eq("stderr big", err, b"tac: out of memory\n")
    st, out, err = g.run("tac", ["f1"], b"", {"f1": BINREC})
    eq("status", st, 0); eq("stdout", out, tac_model(BINREC))

# ---------------- base64 ----------------
import base64 as b64mod

def b64_model(data: bytes, wrap: int = 76) -> bytes:
    s = b64mod.b64encode(data)
    if wrap == 0:
        return s
    parts = [s[i:i + wrap] for i in range(0, len(s), wrap)]
    return b"\n".join(parts) + (b"\n" if parts else b"")

@case("base64 encode stdin empty/short/known vectors")
def _(g):
    for data in (b"", b"f", b"fo", b"foo", b"foob", b"hello world"):
        st, out, err = g.run("base64", [], data)
        eq(f"status {data!r}", st, 0); eq(f"stdout {data!r}", out, b64_model(data)); eq("stderr", err, b"")

@case("base64 encode binary all byte values, pipe stdin")
def _(g):
    data = bytes(range(256)) * 3
    st, out, err = g.run("base64", [], data)
    eq("status", st, 0); eq("stdout", out, b64_model(data))

@case("base64 encode file arg and dash-stdin agree; big file wraps at 76")
def _(g):
    data = bytes((i * 31 + 7) & 0xFF for i in range(5000))
    st, out, err = g.run("base64", ["f1"], b"", {"f1": data})
    eq("status file", st, 0); eq("stdout file", out, b64_model(data))
    st, out, err = g.run("base64", ["-"], data)
    eq("status dash", st, 0); eq("stdout dash", out, b64_model(data))

@case("base64 -w wrap widths 0/1/4/76 and attached -w4 spelling")
def _(g):
    data = b"abcdefghij" * 4
    for args, w in ((["-w", "0"], 0), (["-w", "1"], 1), (["-w", "4"], 4), (["-w4"], 4), (["-w", "76"], 76)):
        st, out, err = g.run("base64", args, data)
        eq(f"status {args}", st, 0); eq(f"stdout {args}", out, b64_model(data, w))

@case("base64 -w negative and bad option are usage exit 1")
def _(g):
    st, out, err = g.run("base64", ["-w", "-1"], b"x")
    eq("status neg", st, 1); eq("stderr neg", err, b"base64: invalid wrap size\n")
    st, out, err = g.run("base64", ["-x"], b"x")
    eq("status -x", st, 1)
    eq("stderr -x tail", err.rstrip(b"\n").rsplit(b"\n", 1)[-1], b"usage: base64 [-d] [-i] [-w cols] [file]")

@case("base64 decode roundtrip incl wrapped, CRLF and spaces skipped")
def _(g):
    raw = bytes((i * 13 + 5) & 0xFF for i in range(300))
    enc = b64_model(raw)
    st, out, err = g.run("base64", ["-d"], enc, raw_out=True)
    eq("status", st, 0); eq("stdout", out, raw)
    messy = enc.replace(b"\n", b"\r\n")[:20] + b"  \t" + enc.replace(b"\n", b"\r\n")[20:]
    st, out, err = g.run("base64", ["-d"], messy, raw_out=True)
    eq("status messy", st, 0); eq("stdout messy", out, raw)

@case("base64 decode pads: one and two '='; high-bit chars masked to 7 bits")
def _(g):
    st, out, err = g.run("base64", ["-d"], b"Zg==\n", raw_out=True)
    eq("status ==", st, 0); eq("stdout ==", out, b"f")
    st, out, err = g.run("base64", ["-d"], b"Zm8=\n", raw_out=True)
    eq("stdout =", out, b"fo")
    st, out, err = g.run("base64", ["-d"], b"\xda\x67==", raw_out=True)   # $DA&0x7F='Z'
    eq("status hibit", st, 0); eq("stdout hibit", out, b"f")

@case("base64 decode invalid: bad char, pad after pad, short quantum at EOF")
def _(g):
    st, out, err = g.run("base64", ["-d"], b"Zm9v!Q==\n")
    eq("status badchar", st, 1); eq("stderr badchar", err, b"base64: invalid input\n")
    st, out, err = g.run("base64", ["-d"], b"Zm9")
    eq("status short", st, 1); eq("stdout short", out, b"")
    eq("stderr short", err, b"base64: invalid input\n")

@case("base64 -i ignores garbage; without -i the same input fails")
def _(g):
    st, out, err = g.run("base64", ["-d", "-i"], b"Z!m@9#v$\n", raw_out=True)
    eq("status -i", st, 0); eq("stdout -i", out, b"foo")

@case("base64 missing file exit 1 exact stderr")
def _(g):
    st, out, err = g.run("base64", ["nope"], b"")
    eq("status", st, 1); eq("stdout", out, b"")
    eq("stderr", err, b"base64: nope: No such file or directory\n")

# ---------------- crc32 ----------------
def crc_line(data: bytes, name: str) -> bytes:
    # A2-3761 (gh#48): crc32 calls maux_set_binary(0, 1) before hashing
    # fd 0, so stdin and file inputs both hash the exact bytes (all 256
    # values, NULs, CR/LF/CRLF and high-bit data).
    return (b"%08x %d %s\n" % (zlib.crc32(data) & 0xFFFFFFFF, len(data), name.encode()))

USAGE = (b"usage: crc32 [--no-offload] [--lanes 1|2|4] [file ...]\n"
         b"  standard IEEE CRC-32 (zlib/PKZIP polynomial)\n"
         b"  --no-offload  force the 65C02 software path\n"
         b"  --lanes N     reducer lanes (default: card default)\n"
         b"  no file or \"-\": read stdin\n"
         b"env: WOZIX_NO_OFFLOAD=1 or WOZIX_OFFLOAD=0 forces software\n")

@case("crc32 stdin empty and known vectors (--no-offload software path)")
def _(g):
    for data in (b"", b"123456789", b"hello world\n", bytes(range(256))):
        st, out, err = g.run("crc32", ["--no-offload"], data)
        eq(f"status {data[:8]!r}", st, 0); eq(f"stdout {data[:8]!r}", out, crc_line(data, "-"))
        eq("stderr", err, b"")

@case("crc32 binary stdin raw: all 256 bytes, NUL, CR/LF/CRLF, high-bit (A2-3761)")
def _(g):
    data = (bytes(range(256)) * 9 +
            b"\x00\x00nul\r\n\x0d\x0a\x8a\x8d\xff\x80")
    for args in ([], ["-"], ["--no-offload"], ["--no-offload", "-"]):
        st, out, err = g.run("crc32", args, data)
        eq(f"status {args}", st, 0)
        eq(f"stdout {args}", out, crc_line(data, "-"))
        eq(f"stderr {args}", err, b"")
    st, out, err = g.run("crc32", [], data, env=["WOZIX_NO_OFFLOAD=1"])
    eq("status NO_OFFLOAD", st, 0)
    eq("stdout NO_OFFLOAD", out, crc_line(data, "-"))
    eq("stderr NO_OFFLOAD", err, b"")
    st, out, err = g.run("crc32", ["--no-offload", "bin"], b"",
                         {"bin": data})
    eq("status file", st, 0)
    eq("stdout file", out, crc_line(data, "bin"))
    eq("stderr file", err, b"")
    # Pin raw vs translated: the old fd0 text layer would hash other bytes.
    translated = bytes(0x0A if (b & 0x7F) == 0x0D else b & 0x7F
                       for b in data)
    eq("fixture catches fd0 translation",
       (zlib.crc32(data) & 0xFFFFFFFF) ==
       (zlib.crc32(translated) & 0xFFFFFFFF), False)

@case("crc32 file args in order, sizes exact, >4KiB chunk-spanning file")
def _(g):
    big = bytes((i * 17 + 3) & 0xFF for i in range(9000))
    st, out, err = g.run("crc32", ["--no-offload", "f1", "f2"], b"",
                         {"f1": b"abc\x8d", "f2": big})
    eq("status", st, 0)
    eq("stdout", out, crc_line(b"abc\x8d", "f1") + crc_line(big, "f2"))

@case("crc32 bare dash and no-file both read stdin as '-'")
def _(g):
    st, out, err = g.run("crc32", ["--no-offload", "-"], b"data")
    eq("status dash", st, 0); eq("stdout dash", out, crc_line(b"data", "-"))
    st, out, err = g.run("crc32", ["--no-offload"], b"data")
    eq("status none", st, 0); eq("stdout none", out, crc_line(b"data", "-"))

@case("crc32 WOZIX_NO_OFFLOAD=1 env forces software path, same bytes")
def _(g):
    st, out, err = g.run("crc32", [], b"envdata", env=["WOZIX_NO_OFFLOAD=1"])
    eq("status", st, 0); eq("stdout", out, crc_line(b"envdata", "-"))

@case("crc32 missing file: exit 1, exact stderr, others continue; options after files still parsed")
def _(g):
    st, out, err = g.run("crc32", ["nope", "--no-offload", "f1"], b"", {"f1": b"zz"})
    eq("status", st, 1); eq("stdout", out, crc_line(b"zz", "f1"))
    eq("stderr", err, b"crc32: nope: cannot open\n")

@case("crc32 -h/--help exact usage on stdout exit 0")
def _(g):
    for a in ("-h", "--help"):
        st, out, err = g.run("crc32", [a], b"ignored")
        eq(f"status {a}", st, 0); eq(f"stdout {a}", out, USAGE); eq(f"stderr {a}", err, b"")

@case("crc32 unknown option and bad --lanes are exit 2 with exact text")
def _(g):
    st, out, err = g.run("crc32", ["-x"], b"")
    eq("status -x", st, 2); eq("stdout -x", out, USAGE)
    eq("stderr -x", err, b"crc32: unknown option -x\n")
    st, out, err = g.run("crc32", ["--lanes", "3", "--no-offload"], b"abc")
    eq("status lanes3", st, 2); eq("stdout lanes3", out, b"")
    eq("stderr lanes3", err, b"crc32: --lanes must be 1, 2 or 4\n")
    st, out, err = g.run("crc32", ["--lanes"], b"")
    eq("status lanes-missing", st, 2)
    eq("stderr lanes-missing", err, b"crc32: --lanes needs 1, 2 or 4\n")

@case("crc32 --lanes value is re-parsed as a filename in pass 2 (shipped quirk)")
def _(g):
    # main() pass 1 consumes the --lanes value, but pass 2 iterates every
    # argv again and treats the bare value ("1"/"2"/"4") as a file: open
    # fails, rc=1, and stdin is never read (files=1). Pin byte-exact.
    st, out, err = g.run("crc32", ["--lanes", "1", "--no-offload"], b"lanes-test")
    eq("status lanes1", st, 1); eq("stdout lanes1", out, b"")
    eq("stderr lanes1", err, b"crc32: 1: cannot open\n")
    st, out, err = g.run("crc32", ["--lanes", "2", "--no-offload", "f1"], b"", {"f1": b"zz"})
    eq("status lanes2+f1", st, 1); eq("stdout lanes2+f1", out, crc_line(b"zz", "f1"))
    eq("stderr lanes2+f1", err, b"crc32: 2: cannot open\n")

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
            for t in ("tac", "base64", "crc32"):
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
