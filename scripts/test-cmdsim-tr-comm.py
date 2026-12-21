#!/usr/bin/env python3
"""A2-3132: deterministic vrEmu6502 (cmdsim) suite for the SHIPPED 65C02
/bin/tr and /bin/comm binaries extracted from the built workstation card.

Audit outcome (see A2-3132 report): the sbase ports were measured and
rejected — sbase comm is 19,944 B vs native 11,576 B, runs 37.7M vs
22.5M cycles on the 2,000-line corpus, and is CR-broken (getline on
raw fds splits only on LF); sbase tr does not link on the 65C02
without rune-macro shims and is a per-rune stdio loop vs the native
table loop. The native tools (`apps/maux/{tr,comm}.c`) already decode
maux text (bit 7 mask, CR/$8D -> LF), read in multi-KiB blocks, and
batch output. This suite pins them bar-by-bar (Bar 5 matrix + Bar 2
stress + Bar 3 cycle ceilings) on the actual shipped binaries.
`/bin/join` is pinned and tested by scripts/test-a2-3095-cmd-sim.py;
this suite covers /bin/tr and /bin/comm.

Usage: test-cmdsim-tr-comm.py [--card HDV] [--bin-dir DIR] [--keep]
"""
import argparse, re, subprocess, sys, tempfile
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
    def run(self, tool, args, stdin=b"", files=None):
        self.n += 1
        d = self.tmp / f"c{self.n}"; d.mkdir()
        (d / "in").write_bytes(stdin)
        cmd = [str(self.h), str(self.bindir / tool), str(d / "in"), str(d / "out"),
               str(d / "err"), "200000000"]
        for a in [tool] + list(args):
            cmd += ["--arg", a]
        for name, data in (files or {}).items():
            p = d / ("r_" + name); p.write_bytes(data)
            cmd += ["--rfile", f"{name}={p}"]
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

TR_USAGE = (b"usage: tr [-cCds] set1 [set2]\n"
            b"  -c, -C, --complement         use the complement of set1\n"
            b"  -d, --delete                 delete characters in set1\n"
            b"  -s, --squeeze-repeats        replace runs of set1 (or set2) char\n"
            b"  -t, --truncate-set1          truncate set1 to the length of set2\n")
COMM_USAGE = b"usage: comm [-123] file1 file2\n"
BIG = b"".join(b"line%05d\n" % i for i in range(2000))          # 20,000 B
BIG_EVEN = b"".join(b"line%05d\n" % i for i in range(0, 2000, 2))

def tr(g, args, stdin):
    st, out, err, cy = g.run("tr", args, stdin)
    eq(f"stderr {args}", err, b"")
    return st, out, cy

# ---------------- tr ----------------
@case("tr translate LF stdin to stdout")
def _(g):
    st, out, _ = tr(g, ["a-z", "A-Z"], b"hello World\n")
    eq("status", st, 0); eq("stdout", out, b"HELLO WORLD\n")

@case("tr CR and $8D stdin decode to LF (maux text rule)")
def _(g):
    for data in (b"hello\rworld\r", b"hello\x8dworld\x8d"):
        st, out, _ = tr(g, ["a-z", "A-Z"], data)
        eq("status", st, 0); eq("stdout", out, b"HELLO\nWORLD\n")

@case("tr CRLF: CR decodes to LF and LF passes through (blank line pinned)")
def _(g):
    st, out, _ = tr(g, ["a-z", "A-Z"], b"hello\r\nworld\r\n")
    eq("status", st, 0); eq("stdout", out, b"HELLO\n\nWORLD\n\n")

@case("tr high-bit bytes mask to 7-bit before mapping")
def _(g):
    st, out, _ = tr(g, ["a-z", "A-Z"], b"a\xe1\n")
    eq("status", st, 0); eq("stdout", out, b"AA\n")

@case("tr -d deletes set1 bytes")
def _(g):
    st, out, _ = tr(g, ["-d", "aeiou"], b"hello\n")
    eq("status", st, 0); eq("stdout", out, b"hll\n")

@case("tr -s squeezes repeated set1 bytes")
def _(g):
    st, out, _ = tr(g, ["-s", "a"], b"baaad\n")
    eq("status", st, 0); eq("stdout", out, b"bad\n")

@case("tr -cd deletes complement of set1")
def _(g):
    st, out, _ = tr(g, ["-cd", "aeiou"], b"hello\n")
    eq("status", st, 0); eq("stdout", out, b"eo")

@case("tr ranges in both sets translate positionally")
def _(g):
    st, out, _ = tr(g, ["a-c", "xyz"], b"abcabc\n")
    eq("status", st, 0); eq("stdout", out, b"xyzxyz\n")

@case("tr short set2 pads with its last char (GNU pairing)")
def _(g):
    st, out, _ = tr(g, ["a-c", "x"], b"abc\n")
    eq("status", st, 0); eq("stdout", out, b"xxx\n")

@case("tr -t truncates set1 to set2 length, rest identity")
def _(g):
    st, out, _ = tr(g, ["-t", "a-c", "x"], b"abc\n")
    eq("status", st, 0); eq("stdout", out, b"xbc\n")

@case("tr [:class:] sets translate (upper -> lower)")
def _(g):
    st, out, _ = tr(g, ["[:upper:]", "[:lower:]"], b"AbC\n")
    eq("status", st, 0); eq("stdout", out, b"abc\n")

@case("tr backslash escapes \\n and octal \\141 resolve in sets")
def _(g):
    st, out, _ = tr(g, ["\\n", "X"], b"a\nb\n")
    eq("status", st, 0); eq("stdout", out, b"aXbX")
    st, out, _ = tr(g, ["\\141", "A"], b"banana\n")
    eq("status", st, 0); eq("stdout", out, b"bAnAnA\n")

@case("tr usage errors: no args / one set exit 1 with exact usage on stderr")
def _(g):
    for args in ([], ["abc"]):
        st, out, err, _ = g.run("tr", args, b"x\n")
        eq(f"status {args}", st, 1); eq("stdout", out, b""); eq("stderr", err, TR_USAGE)

@case("tr invalid option -Z: exact error + usage, exit 1")
def _(g):
    st, out, err, _ = g.run("tr", ["-Z", "a", "b"], b"x\n")
    eq("status", st, 1); eq("stdout", out, b"")
    eq("stderr", err, b"tr: invalid option -- Z\n" + TR_USAGE)

@case("tr -h prints usage on stdout exit 0")
def _(g):
    st, out, err, _ = g.run("tr", ["-h"], b"")
    eq("status", st, 0); eq("stdout", out, TR_USAGE); eq("stderr", err, b"")

@case("tr empty set2 without -t exits 1 with exact message")
def _(g):
    st, out, err, _ = g.run("tr", ["a", ""], b"banana\n")
    eq("status", st, 1); eq("stdout", out, b"")
    eq("stderr", err, b"tr: when not truncating set1, string2 must be non-empty\n")

@case("tr empty stdin rc 0; unterminated final line preserved without newline")
def _(g):
    st, out, _ = tr(g, ["a-z", "A-Z"], b"")
    eq("status", st, 0); eq("stdout", out, b"")
    st, out, _ = tr(g, ["a-z", "A-Z"], b"abc")
    eq("status", st, 0); eq("stdout", out, b"ABC")

@case("tr 600-byte record passes through untruncated")
def _(g):
    st, out, _ = tr(g, ["a-z", "A-Z"], b"a" * 600 + b"\n")
    eq("status", st, 0); eq("stdout", out, b"A" * 600 + b"\n")

@case("tr 2000-line / 20,000 B stress (Bar 2) exact output + cycle ceiling (Bar 3)")
def _(g):
    st, out, cy = tr(g, ["a-z", "A-Z"], BIG)
    eq("status", st, 0)
    eq("stdout", out, BIG.upper())
    if not (0 < cy < 6_500_000):
        raise AssertionError(f"tr big cycles {cy} outside ceiling 6.5M")

# ---------------- comm ----------------
LF1 = b"a\nb\nc\n"; LF2 = b"b\nc\nd\n"
COMM_WANT = b"a\n\t\tb\n\t\tc\n\td\n"

def comm(g, args, files, stdin=b""):
    st, out, err, cy = g.run("comm", args, stdin, files)
    return st, out, err, cy

@case("comm LF files: three-column merge exact")
def _(g):
    st, out, err, _ = comm(g, ["f1", "f2"], {"f1": LF1, "f2": LF2})
    eq("status", st, 0); eq("stderr", err, b""); eq("stdout", out, COMM_WANT)

@case("comm CR, $8D and mixed-ending files decode identically to LF")
def _(g):
    variants = (
        (LF1.replace(b"\n", b"\r"), LF2.replace(b"\n", b"\r")),
        (LF1.replace(b"\n", b"\x8d"), LF2.replace(b"\n", b"\x8d")),
        (LF1, LF2.replace(b"\n", b"\r")),
        (LF1.replace(b"\n", b"\r"), LF2),
    )
    for f1, f2 in variants:
        st, out, err, _ = comm(g, ["f1", "f2"], {"f1": f1, "f2": f2})
        eq("status", st, 0); eq("stderr", err, b""); eq("stdout", out, COMM_WANT)

@case("comm CRLF: CR decodes to LF making blank lines (shipped decode pinned)")
def _(g):
    st, out, err, _ = comm(g, ["f1", "f2"],
        {"f1": LF1.replace(b"\n", b"\r\n"), "f2": LF2.replace(b"\n", b"\r\n")})
    eq("status", st, 0); eq("stderr", err, b"")
    eq("stdout", out, b"a\n\n\t\tb\n\t\t\n\t\tc\n\t\t\n\td\n\t\n")

@case("comm column suppression -1 -2 -3 and combos")
def _(g):
    want = {"-1": b"\tb\n\tc\nd\n", "-2": b"a\n\tb\n\tc\n",
            "-3": b"a\n\td\n", "-12": b"b\nc\n", "-13": b"d\n",
            "-23": b"a\n", "-123": b""}
    for opt, exp in want.items():
        st, out, err, _ = comm(g, [opt, "f1", "f2"], {"f1": LF1, "f2": LF2})
        eq(f"status {opt}", st, 0); eq(f"stderr {opt}", err, b"")
        eq(f"stdout {opt}", out, exp)

@case("comm dash operand reads stdin (either side)")
def _(g):
    st, out, err, _ = comm(g, ["-", "f2"], {"f2": LF2}, stdin=LF1)
    eq("status", st, 0); eq("stderr", err, b""); eq("stdout", out, COMM_WANT)
    st, out, err, _ = comm(g, ["f1", "-"], {"f1": LF1}, stdin=LF2)
    eq("status", st, 0); eq("stderr", err, b""); eq("stdout", out, COMM_WANT)

@case("comm missing file: exact stderr, rc 1, no stdout")
def _(g):
    st, out, err, _ = comm(g, ["f1", "nofile"], {"f1": LF1})
    eq("status", st, 1); eq("stdout", out, b"")
    eq("stderr", err, b"comm: fopen nofile: No such file or directory\n")

@case("comm usage errors: one arg and bad option exit 1")
def _(g):
    st, out, err, _ = comm(g, ["f1"], {"f1": LF1})
    eq("status 1arg", st, 1); eq("stdout", out, b""); eq("stderr", err, COMM_USAGE)
    st, out, err, _ = comm(g, ["-9", "f1", "f2"], {"f1": LF1, "f2": LF2})
    eq("status -9", st, 1); eq("stdout", out, b""); eq("stderr", err, COMM_USAGE)

@case("comm unterminated final lines in both files (pinned, no added newline)")
def _(g):
    st, out, err, _ = comm(g, ["f1", "f2"], {"f1": b"a\nb\nc", "f2": b"b\nc\nd"})
    eq("status", st, 0); eq("stderr", err, b"")
    eq("stdout", out, b"a\n\t\tb\nc\tc\n\td")

@case("comm blank lines are comparable lines")
def _(g):
    st, out, err, _ = comm(g, ["f1", "f2"], {"f1": b"\n\na\n", "f2": b"\na\n\n"})
    eq("status", st, 0); eq("stderr", err, b"")
    eq("stdout", out, b"\t\t\n\n\t\ta\n\t\n")

@case("comm 600-byte record compares whole, no truncation")
def _(g):
    st, out, err, _ = comm(g, ["f1", "f2"],
        {"f1": b"x" * 600 + b"\nshared\n", "f2": b"shared\n"})
    eq("status", st, 0); eq("stderr", err, b"")
    eq("stdout", out, b"\tshared\n" + b"x" * 600 + b"\nshared\n")

@case("comm 2000-line stress (Bar 2) exact merge + cycle ceiling (Bar 3)")
def _(g):
    # Independent python merge model of sorted comm on the two corpora.
    l1 = [b"line%05d\n" % i for i in range(2000)]
    l2 = [b"line%05d\n" % i for i in range(0, 2000, 2)]
    want = bytearray(); i = j = 0
    while i < len(l1) or j < len(l2):
        if j >= len(l2) or (i < len(l1) and l1[i] < l2[j]):
            want += l1[i]; i += 1
        elif i >= len(l1) or l2[j] < l1[i]:
            want += b"\t" + l2[j]; j += 1
        else:
            want += b"\t\t" + l1[i]; i += 1; j += 1
    st, out, err, cy = comm(g, ["f1", "f2"], {"f1": BIG, "f2": BIG_EVEN})
    eq("status", st, 0); eq("stderr", err, b""); eq("stdout", out, bytes(want))
    if not (0 < cy < 27_000_000):
        raise AssertionError(f"comm big cycles {cy} outside ceiling 27M")

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--card", default=str(ROOT / "build/disks/maux-direct-workstation.hdv"))
    ap.add_argument("--bin-dir", default=None, help="pre-extracted /bin dir (skip card extraction)")
    ap.add_argument("--keep", action="store_true")
    a = ap.parse_args()
    tmp = Path(tempfile.mkdtemp(prefix="cmdsim-trcomm-"))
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
            for t in ("tr", "comm"):
                with open(bindir / t, "wb") as fh:
                    subprocess.run([str(a2minix), "cat", str(card), f"/bin/{t}"], stdout=fh, check=True, stderr=subprocess.PIPE)
        g = Guest(harness, bindir, tmp)
        fails = 0
        for name, fn in CASES:
            try:
                fn(g); print(f"PASS {name}")
            except Exception as e:
                fails += 1; print(f"FAIL {name}: {e}")
        print(f"cmdsim tr/comm suite: {len(CASES) - fails}/{len(CASES)} passed")
        return 1 if fails else 0
    finally:
        if not a.keep:
            import shutil; shutil.rmtree(tmp, ignore_errors=True)
        else:
            print(f"kept {tmp}")

if __name__ == "__main__":
    sys.exit(main())
