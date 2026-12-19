#!/usr/bin/env python3
"""A2-1822: host differential + ASan/UBSan audit for bc, seq, tree.

Each case runs the host build of the guest tool (plain host cc and an
ASan/UBSan build) against a host reference:

  * bc  -- /usr/bin/bc on the compatible expression subset (integers, scale=0
    arithmetic, bases, files); documented divergences (fraction leading
    zero, lowercase obase>=11 digits, error texts, int32 overflow) and the
    guest-text decode cases are pinned or oracle-mapped separately.
  * seq -- /usr/bin/seq on the supported integer forms; the tool's own
    diagnostics for zero increment / non-integer arguments / usage are
    golden-pinned.
  * tree -- /usr/bin/tree --charset=ascii --sort=none, body-compared and the
    summary recomposed for the maux convention (directories exclude the
    root, "files" always plural).  The tool's connector fix (A2-1822) is
    what this oracle validates at every level.

  python3 -I -B scripts/test-a21822-tools.py [--variant plain|asan|both]
                                            [--filter SUBSTR] [--keep]

Exit 0 only if stdout bytes and exit statuses match, error cases keep a
diagnostic on stderr, and no sanitizer report appears anywhere.
"""
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
TOOLS = ("bc", "seq", "tree")
HOST_CC = os.environ.get("CC", "cc")
PLAIN_FLAGS = ["-O2", "-Wall", "-Wextra", "-I", str(ROOT / "apps/maux")]
SAN_FLAGS = ["-O1", "-g", "-fno-sanitize-recover=all",
             "-fsanitize=address,undefined", "-I", str(ROOT / "apps/maux")]
# bc includes tinyfmt.h (quoted); tree includes <tinyfmt.h> (angle, so
# -idirafter keeps the host's own headers first).
EXTRA_FLAGS = {"bc": ["-iquote", str(ROOT / "sdk/maux/include")],
               "tree": ["-idirafter", str(ROOT / "sdk/maux/include")]}
SAN_ENV = {"ASAN_OPTIONS": "detect_leaks=0", "UBSAN_OPTIONS": "print_stacktrace=0"}


def maux_encode(data):
    return bytes(((0x0D if b == 0x0A else b) | 0x80) for b in data)


def maux_decode(data):
    return bytes(0x0A if (b & 0x7F) == 0x0D else (b & 0x7F) for b in data)


CASES = []


def add(tool, argv, stdin=b"", files=None, oracle="host", decode=False,
        golden=None, golden_rc=0, rc="match", note=""):
    CASES.append(dict(tool=tool, argv=list(argv), stdin=stdin, files=files or [],
                      oracle=oracle, decode=decode, golden=golden,
                      golden_rc=golden_rc, rc=rc, note=note))


# -------------------------------------------------------------------- bc ---
for expr, note in [
        (b"1+2\n", "addition"), (b"10-3\n", "subtraction"), (b"6*7\n", "product"),
        (b"9/2\n", "integer division"), (b"7%3\n", "modulo"), (b"2^10\n", "power"),
        (b"-5/2\n", "unary minus division"), (b"a=3; a*4\n", "assignment"),
        (b"x=1; y=2; x+y\n", "two variables"), (b"(1+2)*3\n", "parentheses"),
        (b"((2+3)*4)\n", "nested parentheses"), (b"1+2; 3+4\n", "two statements"),
        (b"1+2\n3+4\n", "two lines"), (b"\n\n1+2\n", "blank lines"),
        (b"  \t 1+2 \n", "whitespace"), (b"5\n", "bare number"),
        (b"scale=4; 10/4\n", "scale division"), (b"1.5+2.5\n", "decimal add"),
        (b"2.5*2\n", "decimal multiply"), (b"scale=2; 7/2\n", "scale 2"),
        (b"scale=0; 7/2\n", "scale 0"), (b"ibase=16; FF\n", "base 16"),
        (b"ibase=2; 1010\n", "base 2"), (b"ibase=8; 17\n", "base 8"),
        (b"obase=2; 5\n", "output base 2"), (b"obase=8; 64\n", "output base 8"),
        (b"scale=4; 10/4; 3/2\n", "two scaled results")]:
    add("bc", [], stdin=expr, note=note)
add("bc", [], stdin=b"", note="empty stdin")
add("bc", ["-"], stdin=b"1+2\n", oracle="asfile", note="explicit stdin operand")
add("bc", ["e.bc"], files=[("e.bc", b"2+3\nscale=2; 7/2\n")], note="file operand")
add("bc", ["e1.bc", "e2.bc"], files=[("e1.bc", b"1+1\n"), ("e2.bc", b"40+2\n")],
    note="two files")
add("bc", ["e.bc", "-"], files=[("e.bc", b"1+1\n")], stdin=b"2+2\n",
    oracle="asfile", note="file + stdin")
add("bc", ["-", "e.bc"], files=[("e.bc", b"3+3\n")], stdin=b"2+2\n",
    oracle="asfile", note="stdin + file")
add("bc", ["enc.bc"], files=[("enc.bc", maux_encode(b"2+3\n"))], decode=True,
    note="encoded file operand (fd>=3)")
add("bc", [], stdin=maux_encode(b"scale=2; 7/2\n"), decode=True,
    note="encoded stdin")
add("bc", [], stdin=b"1+2\x003+4\n", oracle="golden", golden=b"3\n",
    note="NUL terminates the statement (GNU rejects the line)")
add("bc", [], stdin=b"1" * 511 + b"\n", oracle="golden", golden=b"",
    note="511-digit number rejected")
add("bc", [], stdin=b"1+" + b"1+" * 300 + b"1\n", oracle="golden", golden=b"",
    note="statement over the 511-char cap")
add("bc", [], stdin=b"1" * 512 + b"\n", oracle="golden", golden=b"",
    note="line over the 512-char cap")
# documented divergences / error paths -- golden stdout (rc is always 0)
for expr, golden, note in [
        (b"scale=4; 1/3\n", b"0.3333\n", "fraction keeps leading zero"),
        (b"obase=16; 255\n", b"ff\n", "output base 16 lowercase"),
        (b"2^-1\n", b"", "negative exponent rejected"),
        (b"1/0\n", b"", "divide by zero"),
        (b"2147483647+1\n", b"", "int32 overflow"),
        (b"2^31\n", b"", "int32 power overflow"),
        (b"scale=10; 1\n", b"1\n", "bad scale keeps going"),
        (b"ibase=1; 1\n", b"1\n", "bad base keeps going"),
        (b"ibase=17; 1\n", b"1\n", "bad base high keeps going"),
        (b"1+2 3\n", b"", "trailing characters"),
        (b"99999999999999+1\n", b"", "beyond int32 literal")]:
    add("bc", [], stdin=expr, oracle="golden", golden=golden, note=note)
add("bc", ["missing.bc"], rc="nonzero", note="missing file")
add("bc", ["-x"], rc="nonzero", note="unknown flag")
add("bc", ["-h"], oracle="help")

# ------------------------------------------------------------------- seq ---
for argv, note in [(["5"], "last only"), (["2", "5"], "first+last"),
                   (["1", "2", "9"], "step 2"), (["5", "1"], "empty range"),
                   (["1", "3", "2"], "step overshoots"), (["0"], "from zero"),
                   (["-w", "8"], "width pad"), (["-w", "-1", "3"], "negative width pad"),
                   (["-s,", "1", "3"], "comma separator"),
                   (["-s", "", "1", "3"], "empty separator"),
                   (["-s", ":", "1", "2", "6"], "step with separator"),
                   (["-w", "2", "12"], "pad to widest"),
                   (["1", "1000"], "1000 values"),
                   (["65530", "65540"], "16-bit boundary"), (["-w", "5", "5"], "single pad")]:
    add("seq", argv, note=note)
for argv, note in [(["1", "0", "5"], "zero increment"),
                   (["1.5"], "fraction rejected"), (["0x10"], "hex rejected"),
                   (["5x"], "trailing char rejected"), ([], "usage"),
                   (["-s"], "separator without value")]:
    add("seq", argv, oracle="golden", golden=b"", golden_rc=1, note=note)
add("seq", ["-h"], oracle="help")

# ------------------------------------------------------------------ tree ---
TREE_FIX = [("tdir/a.txt", b"x"), ("tdir/sub/b.bin", b"yy"),
            ("tdir/sub/c", b"z"), ("tdir/empty", b"", "dir"),
            ("tdir/.hidden", b"h")]
for argv, files, note in [
        (["tdir"], TREE_FIX, "full tree"),
        (["-L", "1", "tdir"], TREE_FIX, "depth 1"),
        (["-L", "2", "tdir"], TREE_FIX, "depth 2"),
        (["-L", "8", "tdir"], TREE_FIX, "depth cap"),
        (["tdir/"], TREE_FIX, "trailing slash"),
        (["deep"], [("deep/a/b/c.txt", b"q"), ("deep/d.txt", b"r")],
         "single-child levels"),
        (["plain"], [("plain/f1", b"1"), ("plain/f2", b"2")], "files only"),
        (["emptydir"], [("emptydir", b"", "dir")], "empty dir")]:
    add("tree", argv, files=files, oracle="tree", note=note)
add("tree", [], files=TREE_FIX, oracle="tree", note="default .")
add("tree", ["missing"], oracle="golden",
    golden=b"missing\n\n0 directories, 0 files\n", golden_rc=1, note="missing dir")
add("tree", ["afile"], files=[("afile", b"x")], oracle="golden",
    golden=b"afile\n\n0 directories, 0 files\n", golden_rc=1, note="file operand")
add("tree", ["-L", "0", "tdir"], files=TREE_FIX, rc="nonzero", note="L=0 usage")
add("tree", ["-L", "9", "tdir"], files=TREE_FIX, rc="nonzero", note="L=9 usage")
add("tree", ["-x"], rc="nonzero", note="unknown flag")
add("tree", ["-h"], oracle="help")


# ------------------------------------------------------------- runner ------
def build(variant, tmp):
    flags = PLAIN_FLAGS if variant == "plain" else SAN_FLAGS
    bins = {}
    for tool in TOOLS:
        out = tmp / f"{tool}-{variant}"
        args = ([HOST_CC] + flags + EXTRA_FLAGS.get(tool, []) +
                ["-o", str(out), str(ROOT / f"apps/maux/{tool}.c")])
        r = subprocess.run(args, capture_output=True, text=True)
        if r.returncode != 0:
            sys.exit(f"host build failed for {tool} ({variant}):\n{r.stdout}\n{r.stderr}")
        bins[tool] = out
    return bins


def write_files(workdir, entries, decode):
    for entry in entries:
        name, data = entry[0], entry[1]
        mode = entry[2] if len(entry) > 2 else None
        p = workdir / name
        if mode == "dir":
            p.mkdir(parents=True, exist_ok=True)
            continue
        p.parent.mkdir(parents=True, exist_ok=True)
        if p.exists() and not p.is_dir():
            p.unlink()
        p.write_bytes(maux_decode(data) if decode else data)
        if mode is not None:
            os.chmod(p, mode)


def run_with(binary, argv, stdin, workdir, env, entries, decode):
    write_files(workdir, entries, decode)
    try:
        r = subprocess.run([str(binary)] + argv, input=stdin, capture_output=True,
                           cwd=workdir, env=env, timeout=60)
    except subprocess.TimeoutExpired:
        return None, b"", b"timeout"
    return r.returncode, r.stdout, r.stderr


def tree_expect(host_out):
    """Recompose the maux tree record from the host's ascii output."""
    lines = host_out.split(b"\n")
    if len(lines) < 4 or lines[-3] != b"" or lines[-1] != b"":
        return None
    m = re.match(rb"(\d+) director(?:y|ies), (\d+) file", lines[-2])
    if not m:
        return None
    # GNU tree counts the root only when the tree has at least one child
    # directory (an empty/file-only root reports 0); the tool always
    # reports directories below the root, so subtract that root count.
    hdirs = int(m.group(1))
    dirs = hdirs - 1 if hdirs > 0 else 0
    files = int(m.group(2))
    body = lines[:-3]
    return b"\n".join(body) + f"\n\n{dirs} directories, {files} files\n".encode()


def main():
    variant = "both"
    if "--variant" in sys.argv:
        variant = sys.argv[sys.argv.index("--variant") + 1]
    keep = "--keep" in sys.argv
    flt = sys.argv[sys.argv.index("--filter") + 1] if "--filter" in sys.argv else ""
    base = Path(tempfile.mkdtemp(prefix="a21822-audit-"))
    env_plain = dict(os.environ, LC_ALL="C", LANG="C")
    checked = failures = 0
    details = []
    variants = ["asan"] if variant == "asan" else (["plain"] if variant == "plain"
                                                   else ["plain", "asan"])
    for v in variants:
        bins = build(v, base)
        venv = dict(env_plain)
        if v == "asan":
            venv.update(SAN_ENV)
        for i, c in enumerate(CASES):
            if flt and flt not in f"{c['tool']} {' '.join(c['argv'])} {c['note']}":
                continue
            workdir = base / f"{v}-{i:03d}-{c['tool']}"
            workdir.mkdir(parents=True, exist_ok=True)
            tool = c["tool"]
            if c["oracle"] == "help":
                rc, out, err = run_with(bins[tool], c["argv"], b"", workdir, venv,
                                        c["files"], False)
                checked += 1
                ok = rc == 0 and b"usage" in (out + err).lower()
                if not ok:
                    failures += 1
                    details.append(f"[{v}] {tool} -h: rc={rc} out={out[:60]!r}")
                continue
            rc, out, err = run_with(bins[tool], c["argv"], c["stdin"], workdir, venv,
                                    c["files"], False)
            checked += 1
            problems = []
            if rc is None:
                problems.append("timeout")
            if c["oracle"] == "golden":
                eout, erc = c["golden"], c["golden_rc"]
            elif c["rc"] == "nonzero":
                eout, erc = b"", None
            elif c["oracle"] == "tree":
                hbin = shutil.which("tree")
                # -a: the tool lists dotfiles, GNU tree hides them by default.
                # Operands: the tool strips trailing slashes before printing
                # the root, so the oracle sees the same operand.
                hargv = ["--charset=ascii", "--sort=none", "-a"] + \
                    [a.rstrip("/") if not a.startswith("-") and a else a
                     for a in c["argv"]]
                hrc, hout, herr = run_with(hbin, hargv, b"", workdir, env_plain,
                                           c["files"], False)
                eout = tree_expect(hout)
                erc = hrc
                if eout is None:
                    problems.append(f"tree oracle failed: rc={hrc} err={herr[:80]!r}")
                    eout, erc = out, rc
            else:
                hbin = {"bc": "/usr/bin/bc", "seq": "/usr/bin/seq"}[tool]
                hstdin = maux_decode(c["stdin"]) if c["decode"] else c["stdin"]
                if c["oracle"] == "asfile":
                    argv2 = list(c["argv"])
                    mapped = False
                    for j, a in enumerate(argv2):
                        if a == "-":
                            argv2[j] = "stdin.bc"
                            mapped = True
                    if not mapped:
                        argv2.append("stdin.bc")
                    (workdir / "stdin.bc").write_bytes(hstdin)
                    erc, eout, _ = run_with(hbin, argv2, b"", workdir, env_plain,
                                            c["files"], c["decode"])
                else:
                    erc, eout, _ = run_with(hbin, c["argv"], hstdin, workdir,
                                            env_plain, c["files"], c["decode"])
            if out != eout:
                problems.append(f"stdout {len(out)}B != oracle {len(eout)}B: "
                                f"got={out[:90]!r} want={eout[:90]!r}")
            if c["rc"] == "match" and erc is not None and rc != erc:
                problems.append(f"rc {rc} != oracle {erc}")
            if c["rc"] == "nonzero" and not rc:
                problems.append("expected non-zero rc")
            if rc and not err.strip():
                problems.append("expected a diagnostic on stderr")
            if err and re.search(rb"AddressSanitizer|runtime error|LeakSanitizer", err):
                problems.append(f"sanitizer: {err[:120]!r}")
            if problems:
                failures += 1
                details.append(f"[{v}] {tool} {' '.join(c['argv'])} ({c['note']}): "
                               + "; ".join(problems))
    print(f"A2-1822 host audit: {checked} checks, {failures} failures")
    for d in details:
        print("  FAIL " + d)
    if not keep:
        shutil.rmtree(base, ignore_errors=True)
    else:
        print(f"  kept: {base}")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
