#!/usr/bin/env python3
"""A2-1839: host differential + ASan/UBSan audit for the native cmp/comm.

Ports the A2-1759/A2-1782 native file-comparison pair onto the A2-1816
cycle-opt line and re-audits it.  Each case runs twice:

  * the host build of the guest tool (plain host cc or ASan/UBSan; the same
    C the guest runs), and
  * the GNU coreutils oracle (LC_ALL=C) on the *decoded* input.

The maux text model (A2-1782/A2-1793): a file read delivers each byte with
bit 7 set and CR (0x0D/0x8D) for LF.  The tools must decode every chunk
exactly as rw.c does for fds 0-2 -- mask 0x7F, 0x0D -> 0x0A.  Raw-ASCII
fixtures decode to themselves, so the oracle is GNU on the same bytes; a
`stored` fixture is maux-encoded and the oracle is GNU on its decode.

GNU differences handled here:
  * `cmp -l` pads the two octal byte columns to width 3 (`%3o`); the tools
    print them unpadded.  `norm_cmp_l` parses both sides into the same
    decimal/octal triple before comparing.
  * the default-mode differ line names a stdin operand `<stdin>` here and
    `-` in GNU; stdin cases use `-s`/`-l`, whose streams are name-free.
  * GNU `comm` rejects unsorted input (rc 1); cases use sorted fixtures
    only, matching the tools' documented "input must be sorted" contract.

Cases cover empty/identical/differing/truncated inputs, first/middle/last
byte differences, equal spans crossing the 4 KiB read block, `-q`-less
message modes `-s`/`-l`, octal formatting (byte value 1), binary/NUL and
high-bit bytes, CR-vs-LF storage equivalence, fd>=3 operands, stdin mixes,
open/usage errors, comm -1/-2/-3 combinations, long lines through the
256 B grow path and the 4 KiB block boundary, many lines, missing trailing
newlines, and `-h`.

  python3 -I -B scripts/test-a21839-tools.py [--variant plain|asan|both]
                                            [--keep] [--filter SUBSTR]

Exit 0 only if every tool matches the oracle in every case (stdout bytes,
after the documented `-l` normalization, and exit status), error cases keep
a non-empty stderr, and the sanitizer build reports no ASan/UBSan
diagnostic anywhere.
"""
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
TOOLS = ("cmp", "comm")
HOST_CC = os.environ.get("CC", "cc")
PLAIN_FLAGS = ["-O2", "-Wall", "-Wextra", "-I", str(ROOT / "apps/maux")]
SAN_FLAGS = ["-O1", "-g", "-fno-sanitize-recover=all",
             "-fsanitize=address,undefined", "-I", str(ROOT / "apps/maux")]
SAN_ENV = dict(os.environ, ASAN_OPTIONS="detect_leaks=0",
               UBSAN_OPTIONS="print_stacktrace=0")


def maux_decode(data):
    """rw.c's decode: mask the high bit, CR (0x0D/0x8D) -> LF."""
    return bytes(0x0A if (b & 0x7F) == 0x0D else (b & 0x7F) for b in data)


def maux_encode(data):
    """The storage encoding: every byte | 0x80, LF -> CR (0x0D) first."""
    return bytes(((0x0D if b == 0x0A else b) | 0x80) for b in data)


CASES = []


def add(tool, argv, stdin=b"", files=None, rc="match", note=""):
    CASES.append(dict(tool=tool, argv=list(argv), stdin=stdin,
                      files=files or [], rc=rc, note=note))


def norm_cmp_line(data):
    """GNU 9.x says `differ: char N`, sbase (and this port) `byte N`;
    normalize the wording on both sides."""
    return re.sub(rb" differ: char ", b" differ: byte ", data)


def norm_cmp_l(data):
    """Canonical `cmp -l` stream: GNU pads the octal columns to width 3,
    the tools do not; compare the parsed triples instead."""
    out = []
    for ln in data.split(b"\n"):
        m = re.match(rb"^\s*(\d+)\s+([0-7]+)\s+([0-7]+)$", ln)
        if m:
            ln = b"%d %o %o" % (int(m.group(1)), int(m.group(2), 8),
                                int(m.group(3), 8))
        out.append(ln)
    return b"\n".join(out)


# ------------------------------------------------------------ fixtures -----
F_EQ = b"alpha\nbeta\ngamma\n"
F_DELTA = b"alpha\nbeta\ndelta\n"
F_FIRST = b"xalpha\n"
F_FIRST2 = b"yalpha\n"
F_MID1 = b"a" * 100 + b"X" + b"b" * 100 + b"\n"
F_MID2 = b"a" * 100 + b"Y" + b"b" * 100 + b"\n"
F_TAIL1 = b"tail\x01"
F_TAIL2 = b"tail\x02"
F_SHORT = b"abc\n"
F_LONG = b"abc\ndefgh\n"
F_BIG = b"L" * 4095 + b"X" + b"M" * 200 + b"\n"      # diff across the block
F_BIGN = b"L" * 4095 + b"Y" + b"M" * 200 + b"\n"
F_NUL1 = b"ab\x00cd\n"
F_NUL2 = b"ab\x00ce\n"
F_HI1 = b"h\xe9llo\n"                                  # masked to 'hello'
F_HI2 = b"h\xe9lli\n"
F_LOW1 = b"x\x01y\n"                                   # octal width case
F_LOW2 = b"x\x02y\n"
F_CR = b"alpha\rbeta\ngamma\n"                         # decodes to F_EQ

STORED_EQ = maux_encode(F_EQ)
STORED_DELTA = maux_encode(F_DELTA)
STORED_FIRST = maux_encode(F_FIRST)
STORED_FIRST2 = maux_encode(F_FIRST2)
STORED_MID1 = maux_encode(F_MID1)
STORED_MID2 = maux_encode(F_MID2)
STORED_TAIL1 = maux_encode(F_TAIL1)
STORED_TAIL2 = maux_encode(F_TAIL2)
STORED_SHORT = maux_encode(F_SHORT)
STORED_LONG = maux_encode(F_LONG)
STORED_BIG = maux_encode(F_BIG)
STORED_BIGN = maux_encode(F_BIGN)
STORED_NUL1 = maux_encode(F_NUL1)
STORED_NUL2 = maux_encode(F_NUL2)
STORED_HI1 = maux_encode(F_HI1)
STORED_HI2 = maux_encode(F_HI2)
STORED_LOW1 = maux_encode(F_LOW1)
STORED_LOW2 = maux_encode(F_LOW2)
STORED_CR = maux_encode(F_CR)

# sorted line sets for comm (GNU rejects unsorted input, so keep them sorted)
S_A = b"a\nb\nd\ng\n"
S_B = b"b\nc\nd\ne\n"
S_ONE = b"a\nd\nz\n"
S_EMPTY = b""
S_NONL_A = b"a\nb\nc"
S_NONL_B = b"a\nbb\nc\n"
S_NUL_A = b"a\x00b\nq\n"
S_NUL_B = b"a\x00c\nq\n"
LONG_A = b"x" + b"a" * 300 + b"\n"
LONG_B = b"x" + b"a" * 299 + b"b\n"
S_LONG_A = LONG_A + LONG_B + b"z\n"
S_LONG_B = LONG_B + b"z\n"
S_MANY_A = b"".join(b"line%03d\n" % i for i in range(200))
S_MANY_B = b"".join(b"line%03d\n" % i for i in range(100, 300))
S_CR_A = b"a\rb\nc\nd\n"                               # decodes to a/b/c/d
S_CR_B = b"a\nb\nc\nd\n"
S_ENC_A = maux_encode(S_A)
S_ENC_B = maux_encode(S_B)

# ----------------------------------------------------------------- cmp -----
add("cmp", ["f1", "f2"], files=[("f1", STORED_EQ), ("f2", STORED_EQ)],
    note="identical maux files")
add("cmp", ["f1", "f2"], files=[("f1", STORED_EQ), ("f2", STORED_DELTA)],
    note="differ on line 3")
add("cmp", ["f1", "f2"],
    files=[("f1", STORED_FIRST), ("f2", STORED_FIRST2)],
    note="differ on the first byte")
add("cmp", ["f1", "f2"], files=[("f1", STORED_MID1), ("f2", STORED_MID2)],
    note="differ in the middle")
add("cmp", ["f1", "f2"], files=[("f1", STORED_TAIL1), ("f2", STORED_TAIL2)],
    note="differ on the last byte, no trailing newline")
add("cmp", ["f1", "f2"],
    files=[("f1", STORED_SHORT), ("f2", STORED_LONG)], note="EOF on file 1")
add("cmp", ["-s", "f1", "f2"],
    files=[("f1", STORED_EQ), ("f2", STORED_EQ)], note="-s identical")
add("cmp", ["-s", "f1", "f2"],
    files=[("f1", STORED_EQ), ("f2", STORED_DELTA)], note="-s differ")
add("cmp", ["-l", "f1", "f2"],
    files=[("f1", STORED_EQ), ("f2", STORED_EQ)], note="-l identical")
add("cmp", ["-l", "f1", "f2"],
    files=[("f1", STORED_EQ), ("f2", STORED_DELTA)], note="-l one difference")
add("cmp", ["-l", "f1", "f2"],
    files=[("f1", STORED_MID1), ("f2", STORED_MID2)], note="-l mid difference")
add("cmp", ["-l", "f1", "f2"],
    files=[("f1", STORED_LOW1), ("f2", STORED_LOW2)],
    note="-l octal width (values 1/2)")
add("cmp", ["-l", "f1", "f2"],
    files=[("f1", STORED_SHORT), ("f2", STORED_LONG)],
    note="-l then EOF on file 1")
add("cmp", ["f1", "f2"], files=[("f1", STORED_BIG), ("f2", STORED_BIGN)],
    note="differ across the 4096-byte block boundary")
add("cmp", ["-s", "f1", "f2"],
    files=[("f1", STORED_BIG), ("f2", STORED_BIG)],
    note="-s 4 KiB identical (memcmp skip)")
add("cmp", ["f1", "f2"], files=[("f1", STORED_NUL1), ("f2", STORED_NUL2)],
    note="NUL bytes inside the line")
add("cmp", ["f1", "f2"], files=[("f1", STORED_HI1), ("f2", STORED_HI2)],
    note="high-bit bytes are masked")
add("cmp", ["f1", "f2"], files=[("f1", STORED_CR), ("f2", STORED_EQ)],
    note="CR and LF storage decode equal")
add("cmp", ["-s", "f1", "-"], files=[("f1", STORED_EQ)], stdin=STORED_EQ,
    note="-s file vs stdin")
add("cmp", ["-l", "f1", "-"], files=[("f1", STORED_EQ)], stdin=STORED_DELTA,
    note="-l file vs stdin (name-free)")
add("cmp", ["f1", "f2"], files=[("f1", STORED_EQ), ("f2", STORED_EQ)],
    note="identical files (repeat)")
add("cmp", [], rc="nonzero", note="missing operands")
add("cmp", ["f1"], rc="nonzero", note="one operand")
add("cmp", ["-l", "-s", "f1", "f2"],
    files=[("f1", STORED_EQ), ("f2", STORED_DELTA)], rc="nonzero",
    note="-l and -s are exclusive")
add("cmp", ["-x", "f1", "f2"],
    files=[("f1", STORED_EQ), ("f2", STORED_EQ)], rc="nonzero",
    note="unknown flag")
add("cmp", ["f1", "missing"], files=[("f1", STORED_EQ)], rc="nonzero",
    note="missing file (rc 2)")
add("cmp", ["-s", "missing", "f2"], files=[("f2", STORED_EQ)],
    note="-s missing file still rc 2 (diagnostic suppressed by -s)")
add("cmp", ["-h"], rc="nonzero", note="usage on -h")

# ---------------------------------------------------------------- comm -----
add("comm", ["f1", "f2"], files=[("f1", S_ENC_A), ("f2", S_ENC_B)],
    note="overlapping sorted files")
add("comm", ["f1", "f2"], files=[("f1", S_ENC_A), ("f2", S_ONE)],
    note="different first columns")
add("comm", ["f1", "f2"], files=[("f1", maux_encode(S_B)),
                                 ("f2", maux_encode(S_B))],
    note="identical files")
add("comm", ["-1", "f1", "f2"], files=[("f1", S_ENC_A), ("f2", S_ENC_B)],
    note="-1")
add("comm", ["-2", "f1", "f2"], files=[("f1", S_ENC_A), ("f2", S_ENC_B)],
    note="-2")
add("comm", ["-3", "f1", "f2"], files=[("f1", S_ENC_A), ("f2", S_ENC_B)],
    note="-3")
add("comm", ["-12", "f1", "f2"], files=[("f1", S_ENC_A), ("f2", S_ENC_B)],
    note="-12")
add("comm", ["-13", "f1", "f2"], files=[("f1", S_ENC_A), ("f2", S_ENC_B)],
    note="-13")
add("comm", ["-23", "f1", "f2"], files=[("f1", S_ENC_A), ("f2", S_ENC_B)],
    note="-23")
add("comm", ["-123", "f1", "f2"], files=[("f1", S_ENC_A), ("f2", S_ENC_B)],
    note="-123 suppresses all")
add("comm", ["-1", "-2", "f1", "f2"],
    files=[("f1", S_ENC_A), ("f2", S_ENC_B)], note="split flags")
add("comm", ["f1", "f2"], files=[("f1", S_EMPTY), ("f2", S_ENC_B)],
    note="empty file 1")
add("comm", ["f1", "f2"], files=[("f1", S_ENC_A), ("f2", S_EMPTY)],
    note="empty file 2")
add("comm", ["f1", "f2"], files=[("f1", S_EMPTY), ("f2", S_EMPTY)],
    note="both empty")
add("comm", ["-3", "f1", "f2"],
    files=[("f1", maux_encode(S_NONL_A)), ("f2", maux_encode(S_NONL_A))],
    note="identical partial last line, -3 suppresses it (sbase emits a "
         "partial line verbatim; GNU appends a newline)")
add("comm", ["f1", "f2"],
    files=[("f1", maux_encode(S_LONG_A)), ("f2", maux_encode(S_LONG_B))],
    note="long lines through the 256 B grow path")
add("comm", ["f1", "f2"],
    files=[("f1", maux_encode(S_MANY_A)), ("f2", maux_encode(S_MANY_B))],
    note="many lines")
add("comm", ["f1", "f2"],
    files=[("f1", maux_encode(S_NUL_A)), ("f2", maux_encode(S_NUL_B))],
    note="NUL bytes inside lines")
add("comm", ["f1", "f2"],
    files=[("f1", maux_encode(S_CR_A)), ("f2", maux_encode(S_CR_B))],
    note="CR and LF storage decode equal")
add("comm", ["f1", "-"], files=[("f1", S_ENC_A)], stdin=S_ENC_B,
    note="file vs stdin mix")
add("comm", ["-3", "f1", "f2"],
    files=[("f1", maux_encode(S_B)), ("f2", maux_encode(S_B))],
    note="-3 identical files is empty")
add("comm", ["f1", "missing"], files=[("f1", S_ENC_A)], rc="nonzero",
    note="missing file (rc 1)")
add("comm", ["f1"], rc="nonzero", note="one operand")
add("comm", ["-x", "f1", "f2"],
    files=[("f1", S_ENC_A), ("f2", S_ENC_B)], rc="nonzero",
    note="unknown flag")
add("comm", ["-h"], rc="nonzero", note="usage on -h")


# ------------------------------------------------------------- runner ------
def build(variant, tmp):
    flags = PLAIN_FLAGS if variant == "plain" else SAN_FLAGS
    bins = {}
    for tool in TOOLS:
        out = tmp / f"{tool}-{variant}"
        r = subprocess.run([HOST_CC] + flags + ["-o", str(out),
                                                str(ROOT / f"apps/maux/{tool}.c")],
                           capture_output=True, text=True)
        if r.returncode != 0:
            sys.exit(f"host build failed for {tool} ({variant}):\n"
                     f"{r.stdout}\n{r.stderr}")
        bins[tool] = out
    return bins


def run_tool(binary, argv, stdin, workdir, env, files):
    for name, data in files:
        (workdir / name).write_bytes(data)
    try:
        r = subprocess.run([str(binary)] + argv, input=stdin,
                           capture_output=True, cwd=workdir, env=env, timeout=60)
    except subprocess.TimeoutExpired:
        return None, b"", b"timeout"
    return r.returncode, r.stdout, r.stderr


def run_gnu(tool, argv, stdin, workdir, env, files):
    for name, data in files:
        (workdir / name).write_bytes(maux_decode(data))
    gnu = shutil.which(tool)
    if not gnu:
        sys.exit(f"GNU {tool} not found on PATH")
    r = subprocess.run([gnu] + argv, input=maux_decode(stdin),
                       capture_output=True, cwd=workdir, env=env, timeout=60)
    return r.returncode, r.stdout, r.stderr


def main():
    variant = "both"
    if "--variant" in sys.argv:
        variant = sys.argv[sys.argv.index("--variant") + 1]
    keep = "--keep" in sys.argv
    flt = ""
    if "--filter" in sys.argv:
        flt = sys.argv[sys.argv.index("--filter") + 1]
    base = Path(tempfile.mkdtemp(prefix="a21839-audit-"))
    env_plain = dict(os.environ, LC_ALL="C", LANG="C")
    checked = failures = 0
    details = []
    variants = ["asan"] if variant == "asan" else (["plain"] if variant == "plain"
                                                   else ["plain", "asan"])
    for v in variants:
        bins = build(v, base)
        venv = env_plain if v == "plain" else dict(env_plain, **{k: v2 for k, v2 in SAN_ENV.items() if k in ("ASAN_OPTIONS", "UBSAN_OPTIONS")})
        for i, c in enumerate(CASES):
            if flt and flt not in f"{c['tool']} {' '.join(c['argv'])} {c['note']}":
                continue
            workdir = base / f"{v}-{i:03d}-{c['tool']}"
            workdir.mkdir(parents=True, exist_ok=True)
            tool = c["tool"]
            rc, out, err = run_tool(bins[tool], c["argv"], c["stdin"], workdir,
                                    venv, c["files"])
            erc, eout, eerr = run_gnu(tool, c["argv"], c["stdin"], workdir,
                                      env_plain, c["files"])
            checked += 1
            problems = []
            if rc is None:
                problems.append("timeout")
            if tool == "cmp":
                out, eout = norm_cmp_line(out), norm_cmp_line(eout)
                if any(a.startswith("-") and "l" in a for a in c["argv"]):
                    out, eout = norm_cmp_l(out), norm_cmp_l(eout)
            if c["rc"] == "nonzero":
                pass  # oracle usage/error streams are not comparable
            elif out != eout:
                problems.append(f"stdout {len(out)}B != oracle {len(eout)}B: "
                                f"got={out[:80]!r} want={eout[:80]!r}")
            if c["rc"] == "match" and rc != erc:
                problems.append(f"rc {rc} != oracle {erc}")
            if c["rc"] == "nonzero":
                if not rc:
                    problems.append("expected non-zero rc")
                if not err.strip():
                    problems.append("expected a diagnostic on stderr")
            if err and re.search(rb"AddressSanitizer|runtime error|LeakSanitizer",
                                 err):
                problems.append(f"sanitizer: {err[:120]!r}")
            if problems:
                failures += 1
                details.append(f"[{v}] {tool} {' '.join(c['argv'])} "
                               f"({c['note']}): " + "; ".join(problems))
    print(f"A2-1839 host audit: {checked} checks, {failures} failures")
    for d in details:
        print("  FAIL " + d)
    if not keep:
        shutil.rmtree(base, ignore_errors=True)
    else:
        print(f"  kept: {base}")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
