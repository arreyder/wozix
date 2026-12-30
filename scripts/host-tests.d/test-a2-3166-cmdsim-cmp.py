#!/usr/bin/env python3
"""A2-3166: deterministic vrEmu6502 (cmdsim) suite for the SHIPPED 65C02
/bin/cmp binary.

Audit outcome (see A2-3166 report): the sbase cmp port was measured and
rejected — 16,657 B vs native 9,016 B, 20.9M vs 4.15M cycles on the
matched 2,000-line/22 KB corpus, a 16-bit size_t position counter that
wraps past byte 65,535 (reports byte 4465 for a difference at 70001),
no maux text decode (LF vs CR files differ at byte 6), and no
-h/--help rc 0.  The native tool (apps/maux/cmp.c, A2-1839 line) reads
4 KiB blocks, skips equal spans with memcmp, applies the pinned maux
text decode (& 0x7F, CR/$8D -> LF) on every block, and batches its
-l output.  This suite pins it bar-by-bar (Bar 5 matrix + Bar 2 stress
+ Bar 3 cycle ceilings) on the actual built 65C02 binary, including
the A2-3166 "--" end-of-options fix.

Usage: test-a2-3166-cmdsim-cmp.py [--card HDV] [--bin-dir DIR] [--keep]
"""
import argparse, re, subprocess, sys, tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]

CASES = []
def case(name):
    def deco(fn):
        CASES.append((name, fn)); return fn
    return deco

class Guest:
    def __init__(self, harness, bindir, tmp):
        self.h, self.bindir, self.tmp = harness, bindir, Path(tmp)
        self.n = 0
    def run(self, tool, args, stdin=b"", files=None, env=None):
        self.n += 1
        d = self.tmp / f"c{self.n}"; d.mkdir()
        (d / "in").write_bytes(stdin)
        toolpath = self.bindir / tool
        if not toolpath.exists():
            toolpath = self.bindir / (tool + ".bin")
        cmd = [str(self.h), str(toolpath), str(d / "in"), str(d / "out"),
               str(d / "err"), "400000000"]
        for a in [tool] + list(args):
            cmd += ["--arg", a]
        for name, data in (files or {}).items():
            p = d / ("r_" + name); p.write_bytes(data)
            cmd += ["--rfile", f"{name}={p}"]
        for e in (env or []):
            cmd += ["--env", e]
        r = subprocess.run(cmd, capture_output=True, timeout=300)
        out = (d / "out").read_bytes() if (d / "out").exists() else b""
        err = (d / "err").read_bytes() if (d / "err").exists() else b""
        def untext(bts):
            return bytes(0x0A if b == 0x8D else b & 0x7F for b in bts)
        out, err = untext(out), untext(err)
        if r.returncode == 124:
            raise AssertionError(f"{tool} {args}: harness timeout (124); stderr={r.stderr[:300]}")
        if r.returncode == 125:
            raise AssertionError(f"{tool} {args}: harness internal failure; stderr={r.stderr[:300]}")
        if b"unimplemented syscall" in r.stderr:
            raise AssertionError(f"{tool} {args}: unimplemented syscall; stderr={r.stderr[:300]}")
        m = re.search(rb"cycles=(\d+)", r.stderr)
        cycles = int(m.group(1)) if m else -1
        return r.returncode, out, err, cycles

def eq(what, got, want):
    if got != want:
        raise AssertionError(f"{what} mismatch:\n got={got!r}\n want={want!r}")

USAGE = b"usage: cmp [-l | -s] file1 file2\n"
BIG = b"".join(b"line%05d\n" % i for i in range(2000))          # 22,000 B
BIGDIFF = BIG[:15000] + b"Z" + BIG[15001:]

def cmp2(g, args, stdin=b"", files=None, env=None):
    return g.run("cmp", args, stdin, files, env)

def two(g, args, a, b, stdin=b""):
    st, out, err, cy = cmp2(g, args, stdin, {"a": a, "b": b})
    eq("stderr", err, b"") if st == 0 else None
    return st, out, err, cy

# ---------------- Bar 5: line-ending / decode matrix ----------------
@case("cmp identical LF files rc 0 silent")
def _(g):
    st, out, err, _ = two(g, ["a", "b"], b"hello\nworld\n", b"hello\nworld\n")
    eq("status", st, 0); eq("stdout", out, b""); eq("stderr", err, b"")

@case("cmp identical CR and $8D files rc 0 (decode before compare)")
def _(g):
    for data in (b"hello\rworld\r", b"hello\x8dworld\x8d"):
        st, out, err, _ = two(g, ["a", "b"], data, data)
        eq("status", st, 0); eq("stdout", out, b""); eq("stderr", err, b"")

@case("cmp LF vs CR vs $8D same text compare equal (maux text rule)")
def _(g):
    st, out, err, _ = two(g, ["a", "b"], b"hello\nworld\n", b"hello\rworld\r")
    eq("status", st, 0); eq("stdout", out, b""); eq("stderr", err, b"")
    st, out, err, _ = two(g, ["a", "b"], b"hello\nworld\n", b"hello\x8dworld\x8d")
    eq("status", st, 0)

@case("cmp LF vs CRLF: CRLF decodes to extra LF, EOF on a rc 1 (pinned decode)")
def _(g):
    st, out, err, _ = two(g, ["a", "b"], b"hello\n", b"hello\r\n")
    eq("status", st, 1); eq("stdout", out, b""); eq("stderr", err, b"cmp: EOF on a\n")

@case("cmp identical CRLF files rc 0")
def _(g):
    st, out, err, _ = two(g, ["a", "b"], b"hello\r\n", b"hello\r\n")
    eq("status", st, 0); eq("stdout", out, b""); eq("stderr", err, b"")

@case("cmp mixed endings decode equal line by line")
def _(g):
    st, out, err, _ = two(g, ["a", "b"], b"a\nb\rc\x8dd\n", b"a\rb\nc\nd\r")
    eq("status", st, 0); eq("stderr", err, b"")

@case("cmp high-bit bytes mask to 7-bit before compare (pinned decode)")
def _(g):
    st, out, err, _ = two(g, ["a", "b"], b"\xe1\n", b"a\n")
    eq("status", st, 0)
    st, out, err, _ = two(g, ["a", "b"], b"\xff", b"\x7f")
    eq("status", st, 0)

# ---------------- Bar 5: differ reports, -l, -s, EOF ----------------
@case("cmp differ byte 5 line 1 exact stdout rc 1")
def _(g):
    st, out, err, _ = two(g, ["a", "b"], b"hello\n", b"hellx\n")
    eq("status", st, 1); eq("stdout", out, b"a b differ: byte 5, line 1\n"); eq("stderr", err, b"")

@case("cmp differ on line 2 reports byte 6 line 2")
def _(g):
    st, out, err, _ = two(g, ["a", "b"], b"one\ntwo\nthree\n", b"one\ntxo\nthree\n")
    eq("status", st, 1); eq("stdout", out, b"a b differ: byte 6, line 2\n")

@case("cmp differ at the newline byte reports line 1")
def _(g):
    st, out, err, _ = two(g, ["a", "b"], b"ab\ncd\n", b"abXcd\n")
    eq("status", st, 1); eq("stdout", out, b"a b differ: byte 3, line 1\n")

@case("cmp differ after blank lines reports line 3")
def _(g):
    st, out, err, _ = two(g, ["a", "b"], b"\n\nx\n", b"\n\ny\n")
    eq("status", st, 1); eq("stdout", out, b"a b differ: byte 3, line 3\n")

@case("cmp -l lists every differing byte octal then EOF rc 1")
def _(g):
    st, out, err, _ = two(g, ["-l", "a", "b"], b"ab\ncd\nef\n", b"axXceX\n")
    eq("status", st, 1)
    eq("stdout", out, b"2 142 170\n3 12 130\n5 144 145\n6 12 130\n7 145 12\n")
    eq("stderr", err, b"cmp: EOF on b\n")

@case("cmp -l single differ exact")
def _(g):
    st, out, err, _ = two(g, ["-l", "a", "b"], b"hello\n", b"hellx\n")
    eq("status", st, 1); eq("stdout", out, b"5 157 170\n"); eq("stderr", err, b"")

@case("cmp NUL bytes compare and differ at byte 3")
def _(g):
    st, out, err, _ = two(g, ["a", "b"], b"a\x00b", b"a\x00c")
    eq("status", st, 1); eq("stdout", out, b"a b differ: byte 3, line 1\n")

@case("cmp EOF on shorter side names it rc 1 (both directions)")
def _(g):
    st, out, err, _ = two(g, ["a", "b"], b"abcd", b"abc")
    eq("status", st, 1); eq("stdout", out, b""); eq("stderr", err, b"cmp: EOF on b\n")
    st, out, err, _ = two(g, ["a", "b"], b"abc", b"abcd")
    eq("status", st, 1); eq("stderr", err, b"cmp: EOF on a\n")

@case("cmp -s silences differ and EOF reports, rc 1 kept")
def _(g):
    st, out, err, _ = two(g, ["-s", "a", "b"], b"abcd", b"abc")
    eq("status", st, 1); eq("stdout", out, b""); eq("stderr", err, b"")
    st, out, err, _ = two(g, ["-s", "a", "b"], b"hello\n", b"hellx\n")
    eq("status", st, 1); eq("stdout", out, b""); eq("stderr", err, b"")

@case("cmp -l EOF on shorter side rc 1")
def _(g):
    st, out, err, _ = two(g, ["-l", "a", "b"], b"abcd", b"ab")
    eq("status", st, 1); eq("stdout", out, b""); eq("stderr", err, b"cmp: EOF on b\n")

@case("cmp both empty rc 0; empty vs nonempty EOF rc 1")
def _(g):
    st, out, err, _ = two(g, ["a", "b"], b"", b"")
    eq("status", st, 0); eq("stdout", out, b""); eq("stderr", err, b"")
    st, out, err, _ = two(g, ["a", "b"], b"", b"x")
    eq("status", st, 1); eq("stderr", err, b"cmp: EOF on a\n")

@case("cmp unterminated final line equal rc 0")
def _(g):
    st, out, err, _ = two(g, ["a", "b"], b"abc", b"abc")
    eq("status", st, 0)

@case("cmp 600 B record differ at byte 600 (no 255 B truncation)")
def _(g):
    st, out, err, _ = two(g, ["a", "b"], b"x" * 599 + b"a\n", b"x" * 599 + b"b\n")
    eq("status", st, 1); eq("stdout", out, b"a b differ: byte 600, line 1\n")

# ---------------- Bar 5: errors, usage, help, stdin, -- ----------------
@case("cmp missing file rc 2 exact stderr; -s silent rc 2")
def _(g):
    st, out, err, _ = cmp2(g, ["a", "nope"], files={"a": b"x"})
    eq("status", st, 2); eq("stdout", out, b"")
    eq("stderr", err, b"cmp: nope: No such file or directory\n")
    st, out, err, _ = cmp2(g, ["-s", "a", "nope"], files={"a": b"x"})
    eq("status", st, 2); eq("stdout", out, b""); eq("stderr", err, b"")

@case("cmp usage errors rc 2 exact stderr (none/one/three/bad-opt/-ls)")
def _(g):
    for args in ([], ["a"], ["a", "b", "c"], ["-Z", "a", "b"], ["-ls", "a", "b"]):
        st, out, err, _ = cmp2(g, args, files={"a": b"x", "b": b"y", "c": b"z"})
        eq(f"status {args}", st, 2); eq("stdout", out, b""); eq("stderr", err, USAGE)

@case("cmp -h and --help print usage to stdout rc 0")
def _(g):
    for args in (["-h"], ["--help"]):
        st, out, err, _ = cmp2(g, args)
        eq(f"status {args}", st, 0); eq("stdout", out, USAGE); eq("stderr", err, b"")

@case("cmp stdin vs file equal rc 0 and differ names <stdin>")
def _(g):
    st, out, err, _ = cmp2(g, ["-", "b"], b"abc\n", {"b": b"abc\n"})
    eq("status", st, 0); eq("stderr", err, b"")
    st, out, err, _ = cmp2(g, ["-", "b"], b"abc\n", {"b": b"abd\n"})
    eq("status", st, 1); eq("stdout", out, b"<stdin> b differ: byte 3, line 1\n")

@case("cmp file vs stdin EOF names <stdin> on stderr")
def _(g):
    st, out, err, _ = cmp2(g, ["a", "-"], b"ab", {"a": b"abc"})
    eq("status", st, 1); eq("stderr", err, b"cmp: EOF on <stdin>\n")

@case("cmp both operands stdin: shared stream EOF pinned rc 1")
def _(g):
    st, out, err, _ = cmp2(g, ["-", "-"], b"abcd")
    eq("status", st, 1); eq("stdout", out, b""); eq("stderr", err, b"cmp: EOF on <stdin>\n")

@case("cmp options after files accepted (permissive cluster scan)")
def _(g):
    st, out, err, _ = two(g, ["a", "b", "-l"], b"hello\n", b"hellx\n")
    eq("status", st, 1); eq("stdout", out, b"5 157 170\n")

@case("cmp -- separator ends options (A2-3166 fix)")
def _(g):
    st, out, err, _ = two(g, ["--", "a", "b"], b"x\n", b"x\n")
    eq("status", st, 0); eq("stdout", out, b""); eq("stderr", err, b"")
    st, out, err, _ = two(g, ["--", "a", "b"], b"hello\n", b"hellx\n")
    eq("status", st, 1); eq("stdout", out, b"a b differ: byte 5, line 1\n")
    st, out, err, _ = cmp2(g, ["--"])
    eq("status", st, 2); eq("stderr", err, USAGE)

@case("cmp WOZIX_NO_OFFLOAD/TRACE env has no effect (Bar 6, no offload path)")
def _(g):
    env = ["WOZIX_NO_OFFLOAD=1", "WOZIX_OFFLOAD_TRACE=1"]
    st, out, err, _ = cmp2(g, ["a", "b"], files={"a": b"hello\n", "b": b"hellx\n"}, env=env)
    eq("status", st, 1); eq("stdout", out, b"a b differ: byte 5, line 1\n"); eq("stderr", err, b"")

# ---------------- Bar 2/3: stress + cycle ceilings ----------------
@case("cmp 2000-line identical stress rc 0 + cycle ceiling (Bar 2/3)")
def _(g):
    st, out, err, cy = two(g, ["a", "b"], BIG, BIG)
    eq("status", st, 0); eq("stdout", out, b""); eq("stderr", err, b"")
    if not (0 < cy < 10_000_000):
        raise AssertionError(f"cmp big identical cycles {cy} outside ceiling 10M")

@case("cmp 2000-line differ mid byte 15001 line 1501 + ceiling (Bar 3)")
def _(g):
    st, out, err, cy = two(g, ["a", "b"], BIG, BIGDIFF)
    eq("status", st, 1); eq("stdout", out, b"a b differ: byte 15001, line 1501\n")
    if not (0 < cy < 10_000_000):
        raise AssertionError(f"cmp big differ cycles {cy} outside ceiling 10M")

@case("cmp 2000-line -l differ mid + ceiling (Bar 3)")
def _(g):
    st, out, err, cy = two(g, ["-l", "a", "b"], BIG, BIGDIFF)
    eq("status", st, 1); eq("stdout", out, b"15001 154 132\n"); eq("stderr", err, b"")
    if not (0 < cy < 12_000_000):
        raise AssertionError(f"cmp big -l cycles {cy} outside ceiling 12M")

@case("cmp differ past byte 65535 reports 70001 not wrapped (Bar 5)")
def _(g):
    st, out, err, cy = two(g, ["a", "b"], b"x" * 70000 + b"a", b"x" * 70000 + b"b")
    eq("status", st, 1); eq("stdout", out, b"a b differ: byte 70001, line 1\n")
    if not (0 < cy < 40_000_000):
        raise AssertionError(f"cmp past-64k cycles {cy} outside ceiling 40M")

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--card", default=str(ROOT / "build/disks/maux-direct-workstation.hdv"))
    ap.add_argument("--bin-dir", default=None, help="pre-extracted /bin dir (skip card extraction)")
    ap.add_argument("--keep", action="store_true")
    a = ap.parse_args()
    tmp = Path(tempfile.mkdtemp(prefix="cmdsim-cmp-"))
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
            for t in ("cmp",):
                with open(bindir / t, "wb") as fh:
                    subprocess.run([str(a2minix), "cat", str(card), f"/bin/{t}"], stdout=fh, check=True, stderr=subprocess.PIPE)
        g = Guest(harness, bindir, tmp)
        fails = 0
        for name, fn in CASES:
            try:
                fn(g); print(f"PASS {name}")
            except Exception as e:
                fails += 1; print(f"FAIL {name}: {e}")
        print(f"cmdsim cmp suite: {len(CASES) - fails}/{len(CASES)} passed")
        return 1 if fails else 0
    finally:
        if not a.keep:
            import shutil; shutil.rmtree(tmp, ignore_errors=True)
        else:
            print(f"kept {tmp}")

if __name__ == "__main__":
    sys.exit(main())
