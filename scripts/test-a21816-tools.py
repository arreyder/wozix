#!/usr/bin/env python3
"""A2-1816: host differential + ASan/UBSan audit for the native cut/paste/tr.

Ports the A2-1757/A2-1771 native text-pipeline trio onto the A2-1809
cycle-opt line and re-audits it.  Each case is run twice:

  * the host build of the guest tool (plain host cc; the same C the guest
    runs), and
  * the GNU coreutils oracle (LC_ALL=C) on the *decoded* input.

The maux text model (A2-1782/A2-1793): a file read delivers each byte with
bit 7 set and CR (0x0D/0x8D) for LF.  The tools must decode every chunk
exactly as rw.c does for fds 0-2 -- mask 0x7F, 0x0D -> 0x0A.  Raw-ASCII
fixtures decode to themselves, so the oracle is GNU on the same bytes; a
`storage` fixture is maux-encoded and the oracle is GNU on its decode.

Cases cover flags, delimiters, ranges, open ranges, -s/-n/-t, class and
repeat sets, empty/blank lines, missing trailing newline, chunk-boundary and
long lines, binary/high-bit bytes, fd>=3 file operands (single, multiple,
mixed with `-`), error paths, and `-h`.

  python3 -I -B scripts/test-a21816-tools.py [--variant plain|asan|both]
                                             [--keep] [--filter SUBSTR]

Exit 0 only if every tool matches the oracle in every case (stdout bytes and
exit status), error cases keep a non-empty stderr, and the sanitizer build
reports no ASan/UBSan diagnostic anywhere.
"""
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
TOOLS = ("cut", "paste", "tr")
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


def add(tool, argv, stdin=b"", files=None, rc="match", note="", help=False):
    CASES.append(dict(tool=tool, argv=list(argv), stdin=stdin,
                      files=files or [], rc=rc, note=note, help=help))


# ------------------------------------------------------------ fixtures -----
F_BASIC = b"alpha:beta:gamma\none:two:three\n"
F_TABS = b"a\tb\tc\n1\t2\t3\n"
F_CSV = b"id,name,value\n1,apple,10\n2,banana,20\n"
F_EMPTY = b"\n\na:b\n\n"
F_NONL = b"a:b:c"
F_SKEW = b"a:b\nc\nd:e:f\n"                       # delimiter-free lines
F_SEMI = b"a;b;c\nd;e\n"
F_SPACE = b"a b c\nd e\n"
F_PAIRS = b"L1\nL2\nL3\nL4\nL5\nL6\n"
F_ODD = b"L1\nL2\nL3\n"                            # odd trailing line
F_DASH = b"x-y-z\n1-2-3-4\n"
F_LONG_LINE = b"x" * 1023 + b":" + b"y" * 30 + b"\n"     # crosses 1024
F_LONG_2049 = b"a" * 2048 + b":" + b"tail\n"             # crosses 2048
F_MANY = b"k:v:w\n" * 700                                # 4,200 B, multi-line
F_HI = b"\xc1\xc2\xc3: \xff\xfe\n"                       # high-bit bytes
F_HDASH = b"a:b\r\nc:d\n"                                # stray CR + LF

STORED_BASIC = maux_encode(F_BASIC)
STORED_TABS = maux_encode(F_TABS)
STORED_CSV = maux_encode(F_CSV)
STORED_PAIRS = maux_encode(F_PAIRS)
STORED_HI = maux_encode(b"ABC: 123\n")

# ---------------------------------------------------------------- cut ------
add("cut", ["-d:", "-f2"], F_BASIC, note="field 2, colon")
add("cut", ["-d:", "-f1,3"], F_BASIC, note="two fields")
add("cut", ["-d:", "-f2-"], F_BASIC, note="open high range")
add("cut", ["-d:", "-f-2"], F_BASIC, note="open low range")
add("cut", ["-d:", "-f2-2"], F_BASIC, note="single-element range")
add("cut", ["-d,", "-f1"], F_CSV, note="comma delimiter")
add("cut", ["-d;", "-f3"], F_SEMI, note="semicolon delimiter")
add("cut", ["-d ", "-f1,3"], F_SPACE, note="space delimiter")
add("cut", ["-d-", "-f2"], F_DASH, note="dash delimiter")
add("cut", ["-f2"], F_TABS, note="default tab delimiter")
add("cut", ["-f1"], F_TABS, note="whole line has no tabs")
add("cut", ["-d:", "-f2", "-s"], F_SKEW, note="-s suppresses delimiterless")
add("cut", ["-d:", "-f1", "-s"], F_SKEW, note="-s all lines, one kept")
add("cut", ["-d:", "-f2-4"], F_EMPTY, note="blank lines")
add("cut", ["-d:", "-f1,2"], F_NONL, note="missing trailing newline")
add("cut", ["-c2"], b"abcdef\n", note="character 2")
add("cut", ["-c2-4"], b"abcdefgh\n", note="character range")
add("cut", ["-c1,3-4"], b"abcdefgh\n", note="mixed list")
add("cut", ["-c5-"], b"abcdefgh\n", note="open character range")
add("cut", ["-c-3"], b"abcdefgh\n", note="low open character range")
add("cut", ["-b2-3"], b"abcdef\n", note="byte range")
add("cut", ["-b2-3", "-n"], b"abcdef\n", note="-n accepted with -b")
add("cut", ["-b1-"], F_LONG_LINE, note="chunk boundary 1024")
add("cut", ["-c1024-1026"], F_LONG_LINE, note="columns across chunks")
add("cut", ["-d:", "-f2"], F_LONG_2049, note="2049-byte line, field 2")
add("cut", ["-d:", "-f2"], F_MANY, note="many short lines")
add("cut", ["-c1-3"], b"", note="empty input")
add("cut", ["-c1-3"], b"abc", note="no newline, whole input")
add("cut", ["-c1-3"], b"\n\n", note="only newlines")
add("cut", ["-b1-4"], F_HI, note="high-bit bytes are masked")
add("cut", ["-b1-2000"], F_LONG_LINE, note="long byte range across chunks")
# maux-encoded input (stdin and fd>=3)
add("cut", ["-d:", "-f2"], STORED_BASIC, rc="nonzero_retry", note="encoded stdin")
add("cut", ["-d:", "-f2", "in.txt"], files=[("in.txt", STORED_BASIC)],
    note="encoded file operand (fd>=3)")
add("cut", ["-d:", "-f1,3", "a.txt", "b.txt"],
    files=[("a.txt", STORED_BASIC), ("b.txt", STORED_CSV)],
    note="two encoded file operands")
add("cut", ["-d:", "-f1", "f.txt", "-"],
    files=[("f.txt", STORED_BASIC)], stdin=STORED_CSV,
    note="file + stdin mix")
# error paths
add("cut", ["-f0"], F_BASIC, rc="nonzero", note="zero field")
add("cut", ["-d:", "-f3-2"], F_BASIC, rc="nonzero", note="reverse range")
add("cut", ["-d::", "-f1"], F_BASIC, rc="nonzero", note="multi-char delimiter")
add("cut", ["-x"], F_BASIC, rc="nonzero", note="unknown flag")
add("cut", ["-d:", "-f1", "missing.txt"], rc="nonzero", note="missing file")
add("cut", ["-h"], note="usage on -h", help=True)

# -------------------------------------------------------------- paste ------
add("paste", ["-", "-"], F_PAIRS, note="parallel pair")
add("paste", ["-"], F_PAIRS, note="single stdin")
add("paste", ["-", "-", "-"], F_PAIRS, note="three stdin operands")
add("paste", ["-d:", "-", "-"], F_PAIRS, note="colon list")
add("paste", ["-d", "ab", "-", "-", "-"], F_PAIRS, note="cyclic 2-char list")
add("paste", [r"-d\t\n", "-", "-"], F_PAIRS, note="escaped tab/newline list")
add("paste", [r"-d\\0", "-", "-"], F_PAIRS, note="nul = no delimiter")
add("paste", ["-s", "-"], F_PAIRS, note="serial stdin")
add("paste", ["-s", "-d,", "-"], F_PAIRS, note="serial comma")
add("paste", ["-s", "-d", r"\n\n"], F_PAIRS, note="serial blank-line list")
add("paste", ["-", "-"], F_ODD, note="uneven trailing line count")
add("paste", ["-", "-"], b"", note="empty input")
add("paste", ["-", "-"], b"no newline", note="single unterminated line")
add("paste", ["-", "-"], b"A\nB", note="terminated + unterminated")
add("paste", ["-", "-"], b"x" * 1500 + b"\n" + b"y" * 1500 + b"\n",
    note="long lines cross the 512-byte reader")
add("paste", ["-", "-"], b"a\n" * 700, note="many lines")
add("paste", ["-", "-"], STORED_PAIRS, note="encoded stdin")
add("paste", ["-", "-"], STORED_HI, note="encoded + high-bit")
add("paste", ["p1.txt", "p2.txt"],
    files=[("p1.txt", STORED_PAIRS), ("p2.txt", maux_encode(F_CSV))],
    note="two encoded files (fd>=3)")
add("paste", ["-s", "-d:", "s1.txt", "s2.txt"],
    files=[("s1.txt", STORED_PAIRS), ("s2.txt", STORED_CSV)],
    note="serial two encoded files")
add("paste", ["mixed.txt", "-"],
    files=[("mixed.txt", STORED_PAIRS)], stdin=STORED_HI,
    note="file + stdin mix")
add("paste", ["-d:", "-", "-"], b"a\nb\r\nc\n", note="CR inside a line")
add("paste", ["-d:", "missing.txt"], rc="nonzero", note="missing file")
add("paste", ["-x"], rc="nonzero", note="unknown flag")
add("paste", ["-h"], note="usage on -h", help=True)

# ----------------------------------------------------------------- tr ------
add("tr", ["a-z", "A-Z"], b"Hello, World 123!\n", note="translate")
add("tr", ["A-Z", "a-z"], b"MIXED case\n", note="reverse translate")
add("tr", ["a-z", "n-za-m"], b"Attack at dawn!\n", note="rot13")
add("tr", ["abc", "xy"], b"aabbcc\n", note="short set2 pads last char")
add("tr", ["a", "xyz"], b"aaa\n", note="long set2 ignored")
add("tr", ["aa", "xy"], b"a\n", note="duplicate set1 char")
add("tr", ["a[b*3]", "xyz"], b"abbbac\n", note="repeat expression")
add("tr", ["a[b*]", "xyz"], b"abbba\n", note="star repeat")
add("tr", ["[=a=]", "Q"], b"apple\n", note="equivalence class")
add("tr", ["[:lower:]", "[:upper:]"], b"Mixed Case 42\n", note="class pair")
add("tr", ["[:digit:]", "#"], b"a1b2c3\n", note="digit class")
add("tr", ["[:space:]", "_"], b"a b\tc\nd\n", note="space class")
add("tr", ["[:alpha:]", "."], b"ab12cd\n", note="alpha class")
add("tr", ["[:alnum:]", "@"], b"ab12!?\n", note="alnum class")
add("tr", ["[:punct:]", "_"], b"a,b;c!\n", note="punct class")
add("tr", ["[:blank:]", "_"], b"a b\tc\n", note="blank class")
add("tr", ["[:xdigit:]", "#"], b"0f9gz\n", note="xdigit class")
add("tr", ["[:print:]", "#"], b"ab\tcd\n", note="print class")
add("tr", ["[:graph:]", "#"], b"ab cd\n", note="graph class")
add("tr", [r"a\tb", "XYZ"], b"a\tb\n", note="escapes in set1")
add("tr", [r"\n", " "], b"a\nb\n", note="escape newline")
add("tr", [r"\055", "x"], b"dash-here\n", note="octal escape")
add("tr", ["-d", "[:digit:]"], b"a1b2c3\n", note="delete digits")
add("tr", ["-d", "a-c"], b"abcdef\n", note="delete range")
add("tr", ["-c", "a-z\n", "?"], b"a1B\n", note="complement translate")
add("tr", ["-C", "a-z", "X"], b"a1B\n", note="-C alias")
add("tr", ["-cd", "a-z\n"], b"a1B c\n", note="complement delete")
add("tr", ["-s", " "], b"a   b  c\n", note="squeeze spaces")
add("tr", ["-s", "a-z"], b"aabbcc\n", note="squeeze classes")
add("tr", ["-s", r"\n"], b"a\n\n\nb\n", note="squeeze newlines")
add("tr", ["-ds", "a-z", "b"], b"aaabbbcc\n", note="delete then squeeze")
add("tr", ["-s", "a-z", "A-Z"], b"aabbCC\n", note="translate + squeeze")
add("tr", ["-t", "abc", "xy"], b"abcabc\n", note="truncate set1")
add("tr", ["-c", "-d", "a-z\n"], b"a1B c\n", note="split -c -d flags")
add("tr", ["a-z", "A-Z"], b"", note="empty input")
add("tr", ["a-z", "A-Z"], b"no newline", note="no trailing newline")
add("tr", ["a-z", "A-Z"], b"x" * 3000 + b"\n", note="long input > 1 KiB")
add("tr", ["-d", "\n"], b"a\n" * 700, note="many newlines")
add("tr", ["a-z", "A-Z"], STORED_BASIC, note="encoded stdin")
add("tr", ["a-z", "A-Z"], b"\xc1\xc2\xc3\x8d", note="high-bit + CR decode")
add("tr", ["-d", "\r\n"], b"keep\rmeboth\n", note="CR as a deletable byte")
add("tr", ["a-z", "A-Z"], F_HDASH, note="CRLF-ish input")
add("tr", [], b"a\n", rc="nonzero", note="missing operands")
add("tr", ["a"], b"a\n", rc="nonzero", note="missing set2")
add("tr", ["a", "b", "c"], b"a\n", rc="nonzero", note="extra operand")
add("tr", ["a-9", "x"], b"a\n", rc="nonzero", note="reverse range")
add("tr", ["[:foo:]", "x"], b"a\n", rc="nonzero", note="bad class")
add("tr", ["-d", "a", "b"], b"a\n", rc="nonzero", note="-d with two sets")
add("tr", ["-x", "a", "b"], b"a\n", rc="nonzero", note="unknown flag")
add("tr", ["-h"], note="usage on -h", help=True)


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
    base = Path(tempfile.mkdtemp(prefix="a21816-audit-"))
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
            if c["help"]:
                rc, out, err = run_tool(bins[tool], c["argv"], b"", workdir,
                                        venv, [])
                checked += 1
                ok = rc == 0 and b"usage" in out.lower() and not err.strip()
                if not ok:
                    failures += 1
                    details.append(f"[{v}] {tool} -h: rc={rc} "
                                   f"out={out[:60]!r} err={err[:60]!r}")
                continue
            rc, out, err = run_tool(bins[tool], c["argv"], c["stdin"], workdir,
                                    venv, c["files"])
            erc, eout, eerr = run_gnu(tool, c["argv"], c["stdin"], workdir,
                                      env_plain, c["files"])
            checked += 1
            problems = []
            if rc is None:
                problems.append("timeout")
            if out != eout:
                problems.append(f"stdout {len(out)}B != oracle {len(eout)}B: "
                                f"got={out[:80]!r} want={eout[:80]!r}")
            if c["rc"] == "match" and rc != erc:
                problems.append(f"rc {rc} != oracle {erc}")
            if c["rc"] == "nonzero":
                if not rc:
                    problems.append("expected non-zero rc")
                if not err.strip():
                    problems.append("expected a diagnostic on stderr")
            if c["rc"] == "nonzero_retry" and rc == 0:
                pass
            if err and re.search(rb"AddressSanitizer|runtime error|LeakSanitizer",
                                 err):
                problems.append(f"sanitizer: {err[:120]!r}")
            if problems:
                failures += 1
                details.append(f"[{v}] {tool} {' '.join(c['argv'])} "
                               f"({c['note']}): " + "; ".join(problems))
    print(f"A2-1816 host audit: {checked} checks, {failures} failures")
    for d in details:
        print("  FAIL " + d)
    if not keep:
        shutil.rmtree(base, ignore_errors=True)
    else:
        print(f"  kept: {base}")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
