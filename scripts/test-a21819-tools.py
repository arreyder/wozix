#!/usr/bin/env python3
"""A2-1819: host differential + ASan/UBSan audit for hexdump, jq, stat.

Each case runs the host build of the guest tool (plain host cc and an
ASan/UBSan build) against a host reference:

  * hexdump -- /usr/bin/hexdump with the same argv and raw bytes (binary
    tool: no maux text decode; high-bit input is displayed verbatim).
  * jq     -- /usr/bin/jq (1.6) for the documented single-document filter
    subset.  Cases marked `decode` carry maux-storage bytes (every byte
    |0x80, LF -> CR) and the oracle is jq on the decoded bytes, i.e. the
    A2-1782 fd>=3 text-decode contract.  Cases marked `golden` pin
    documented divergences (opaque number round-trip, duplicate keys,
    single-document input, object `.[]`) byte for byte.
  * stat   -- GNU `stat -c` for the shared format specifiers; the maux
    default record and `%b` (ProDOS 512-byte blocks = ceil(size/512)) are
    checked with composed goldens.

  python3 -I -B scripts/test-a21819-tools.py [--variant plain|asan|both]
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
TOOLS = ("hexdump", "jq", "stat")
HOST_CC = os.environ.get("CC", "cc")
PLAIN_FLAGS = ["-O2", "-Wall", "-Wextra", "-I", str(ROOT / "apps/maux")]
SAN_FLAGS = ["-O1", "-g", "-fno-sanitize-recover=all",
             "-fsanitize=address,undefined", "-I", str(ROOT / "apps/maux")]
# jq includes the SDK's tinyfmt.h; -iquote keeps <unistd.h> untouched.
JQ_FLAGS = ["-iquote", str(ROOT / "sdk/maux/include")]
SAN_ENV = {"ASAN_OPTIONS": "detect_leaks=0", "UBSAN_OPTIONS": "print_stacktrace=0"}


def maux_decode(data):
    return bytes(0x0A if (b & 0x7F) == 0x0D else (b & 0x7F) for b in data)


def maux_encode(data):
    return bytes(((0x0D if b == 0x0A else b) | 0x80) for b in data)


CASES = []


def add(tool, argv, stdin=b"", files=None, dirs=None, oracle="host",
        decode=False, golden=None, golden_rc=0, rc="match", note=""):
    CASES.append(dict(tool=tool, argv=list(argv), stdin=stdin, files=files or [],
                      dirs=dirs or [], oracle=oracle, decode=decode,
                      golden=golden, golden_rc=golden_rc, rc=rc, note=note))


# ------------------------------------------------------------ fixtures -----
H0 = b""
H1 = b"A"
H16 = bytes(range(16))
H17 = bytes(range(17))
H31 = bytes(range(31))
H33 = bytes(range(33))
HBIN = bytes(range(256))
HHI = b"\x80\x8d\xff\x00\x0d\nhi\xc1"
H4K = bytes(range(256)) * 16
HNL = b"no trailing newline"
HSP = b"a b\tc\n"

# ---------------------------------------------------------------- hexdump --
for flags, note in [([], "default -x"), (["-C"], "canonical"), (["-b"], "one-byte octal"),
                    (["-c"], "one-byte char"), (["-d"], "two-byte decimal"),
                    (["-o"], "two-byte octal"), (["-x"], "two-byte hex"),
                    (["-v"], "no star compression"), (["-C", "-v"], "C verbose"),
                    (["-n", "8"], "limit 8"), (["-n", "0"], "limit 0"),
                    (["-n", "17"], "limit 17"), (["-n", "1"], "limit 1"),
                    (["-s", "1", "a.bin"], "skip 1 file"),
                    (["-s", "5", "a.bin"], "skip 5 file"),
                    (["-s", "16", "a.bin"], "skip 16 file"),
                    (["-s", "100", "a.bin"], "skip past EOF"),
                    (["-s", "17", "a.bin"], "skip exactly EOF"),
                    (["-s", "16", "a.bin"], "skip to last byte"),
                    (["-n", "0", "-s", "5", "a.bin"], "limit 0 after skip"),
                    (["-s", "2", "-n", "3", "a.bin"], "skip + limit"),
                    (["-C", "-n", "20", "-s", "3", "a.bin"], "C limit+skip"),
                    (["-x", "-v", "-n", "33"], "x verbose limit")]:
    files = [("a.bin", H17)] if "a.bin" in flags else None
    add("hexdump", flags, stdin=b"" if files else H17, files=files, note="H17 " + note)
for flags, data, note in [([], H0, "empty"), ([], H1, "1 byte"), (["-s", "5"], H17, "skip 5 stdin"), ([], H16, "16"),
                          ([], H33, "33"), (["-C"], H16, "16 C"), (["-C"], H0, "empty C"),
                          (["-C"], HHI, "high-bit+CR"), (["-b"], HHI, "high-bit -b"),
                          (["-c"], HHI, "high-bit -c"), (["-C"], H4K, "4 KiB"),
                          (["-C"], HNL, "no trailing newline"), (["-C"], HSP, "spaces+tab"),
                          (["-C", "-v"], H4K, "4 KiB verbose"), (["-x"], HBIN, "0..255")]:
    add("hexdump", flags, stdin=data,
        oracle="asfile" if "-s" in flags else "host", note="stdin " + note)
add("hexdump", ["-C", "a.bin"], files=[("a.bin", H33)], note="single file")
add("hexdump", ["-C", "a.bin", "b.bin"], files=[("a.bin", H17), ("b.bin", H1)],
    note="two files")
add("hexdump", ["-C", "-n", "4", "a.bin", "b.bin"],
    files=[("a.bin", H17), ("b.bin", H1)], note="two files limit")
add("hexdump", ["-C", "a.bin", "-"], files=[("a.bin", H1)], stdin=H17,
    oracle="asfile", note="file + stdin")
add("hexdump", ["-C", "-"], stdin=H17, oracle="asfile", note="explicit stdin")
add("hexdump", ["-C", "missing.bin"], rc="nonzero", note="missing file")
add("hexdump", ["-C", "."], rc="nonzero", note="directory operand")
add("hexdump", ["-Z"], rc="nonzero", note="unknown flag")
add("hexdump", ["-h"], note="usage on -h", oracle="help")

# -------------------------------------------------------------------- jq ---
D1 = b'{"a":{"b":1},"c":[1,2,3],"s":"x"}'
for filt, data, note in [
        (".", D1, "identity"), (".a", D1, "field"), (".a.b", D1, "nested field"),
        (".c", D1, "array field"), (".c[1]", D1, "array index"),
        (".a|.b", D1, "pipe"), (".c|.[]", D1, "pipe iterate"),
        (".", b'[1,"x",null,true,false]', "array"),
        (".[]", b'[1,"x",null,true,false]', "iterate array"),
        (".", b'"hello"', "string value"), (".", b"42", "integer"),
        (".", b"true", "true"), (".", b"null", "null"),
        (".", b"{}", "empty object"), (".", b"[]", "empty array"),
        (".", b'{ "a" : 1 }', "formatted input"),
        (".", b'{"a":"\\u0041\\n\\t\\"\\\\"}', "string escapes"),
        (".", b'{"a":[{"b":[1,2]},{"b":[]}]}', "nested"),
        ("keys", b'{"b":1,"a":2}', "keys sorted"), ("keys", b'{"x":1}', "one key"),
        ("length", b"[1,2,3]", "length array"), ("length", b'"abc"', "length string"),
        ("length", b'{"a":1}', "length object"),
        (".a.b.c", b'{"a":{"b":{"c":7}}}', "deep field"),
        (".s", D1, "string field")]:
    add("jq", [filt], stdin=data, note=note)
for flags, filt, data, note in [
        (["-r"], ".", b'"x\\ny"', "raw string"),
        (["-r"], ".s", D1, "raw field"),
        (["-c"], ".", D1, "compact"),
        (["-c", "-r"], ".s", D1, "compact raw"),
        (["-r"], ".[]", b'["a","b"]', "raw iterate")]:
    add("jq", flags + [filt], stdin=data, note=note)
add("jq", [".", "d.json"], files=[("d.json", D1)], note="file operand")
add("jq", [".a", "d.json"], files=[("d.json", D1)], note="file operand field")
add("jq", ["-r", ".s", "d.json"], files=[("d.json", D1)], note="file raw")
add("jq", ["keys", "d.json"], files=[("d.json", b'{"b":1,"a":2}')], note="file keys")
# maux-storage decode cases: tool sees encoded bytes, oracle jq the decode
for argv, plain, note in [
        ([".", ], b'{"a": 1}\n', "encoded stdin"),
        ([".a", ], b'{"a":"b"}\n', "encoded field"),
        (["-r", ".s"], b'{"s":"hi"}\n', "encoded raw"),
        (["-c", "."], b'{"a":[1,2]}\n', "encoded compact"),
        (["keys"], b'{"b":1,"a":2}\n', "encoded keys")]:
    add("jq", argv, stdin=maux_encode(plain), decode=True, note=note)
add("jq", [".", "enc.json"], files=[("enc.json", maux_encode(b'{"a": 1}\n'))],
    decode=True, note="encoded file operand (fd>=3)")
add("jq", [".a.b", "enc.json"],
    files=[("enc.json", maux_encode(b'{"a":{"b":2}}\n'))],
    decode=True, note="encoded nested file (fd>=3)")
# documented divergences and boundaries -- golden byte pins
add("jq", [".", ], stdin=b"1e3", oracle="golden", golden=b"1e3\n", note="opaque exponent")
add("jq", [".", ], stdin=b"1.0", oracle="golden", golden=b"1.0\n", note="opaque decimal")
add("jq", [".", ], stdin=b"1E+3", oracle="golden", golden=b"1E+3\n", note="uppercase exponent")
add("jq", [".", ], stdin=b'{"a":1,"a":2}', oracle="golden",
    golden=b'{\n  "a": 1,\n  "a": 2\n}\n', note="duplicate keys kept")
add("jq", [".", ], stdin=b"1 2", rc="nonzero", oracle="golden", golden=b"",
    golden_rc=1, note="multi-document rejected")
add("jq", [".[]"], stdin=b'{"b":1}', rc="nonzero", oracle="golden", golden=b"",
    golden_rc=1, note="object .[] rejected")
add("jq", ["[0]"], stdin=b"[1]", rc="nonzero", oracle="golden", golden=b"",
    golden_rc=1, note="bare [0] rejected")
add("jq", ["."], stdin=b'"' + b"a" * 4094 + b'"', note="exactly 4096 input")
add("jq", ["."], stdin=b'"' + b"a" * 4095 + b'"', oracle="golden",
    golden=b"", golden_rc=1, note="4097 input rejected")
add("jq", ["."], stdin=b"", rc="nonzero", note="empty input")
add("jq", ["."], stdin=b"{", rc="nonzero", note="truncated object")
add("jq", ["."], stdin=b'{"a":}', rc="nonzero", note="missing value")
add("jq", ["."], stdin=b"nope", rc="nonzero", note="bare word")
add("jq", ["."], stdin=b"[1,2,", rc="nonzero", note="truncated array")
add("jq", [".a..b"], stdin=D1, rc="nonzero", note="bad filter")
add("jq", [""], stdin=D1, rc="nonzero", note="empty filter")
add("jq", [".", "adir"], files=[("adir", b"", "dir")], oracle="golden",
    golden=b"", golden_rc=1, note="directory operand")
add("jq", [".", "missing.json"], rc="nonzero", note="missing file")
add("jq", ["-h"], note="usage on -h", oracle="help")

# ------------------------------------------------------------------ stat ---
ST_FILES = [("f0", b"", None), ("f1", b"A", None), ("f511", b"x" * 511, None),
            ("f512", b"x" * 512, None), ("f513", b"x" * 513, None),
            ("f600", b"z", 0o600), ("f755", b"z", 0o755), ("f000", b"z", 0o000),
            ("sp ace", b"q", None), ("long" + "n" * 99, b"q", None)]
for argv, note in [(["-c", "%n"], "%n"), (["-c", "%s"], "%s"),
                   (["-c", "%F"], "%F"), (["-c", "%a"], "%a"),
                   (["-c", "%u"], "%u"), (["-c", "%g"], "%g"),
                   (["-c", "%f"], "%f"),
                   (["-c", "%n %s %F %a %u %g %f"], "all shared specifiers"),
                   (["-c", "[%n] %s bytes"], "literal text"),
                   (["-c", "%a/%f"], "octal/hex"),
                   (["-c", "%%"], "percent literal"),
                   (["-c", "%n %n %n %n %n %n %n %n %n %n"], "repeated %n"),
                   (["-c", "%n", "f0", "f1"], "two files")]:
    files = [f for f in ST_FILES if f[0] in ("f0", "f1", "f513", "f600", "f755",
                                             "f000", "sp ace", "long" + "n" * 99)]
    add("stat", argv, files=files, note=note)
add("stat", ["-c", "%n %s %F %a %u %g %f", "long" + "n" * 99],
    files=[("long" + "n" * 99, b"q", None)], note="long name")
add("stat", ["-c", "%n %s"], files=[("d1", b"", "dir")], note="directory -c")
# default maux record: composed golden (blocks = ceil(size/512))
for name, size, mode, note in [("f0", 0, 0o644, "empty file"),
                               ("f513", 513, 0o644, "513 B"),
                               ("f755", 1, 0o755, "exec mode"),
                               ("f000", 1, 0o000, "zero mode")]:
    blocks = size // 512 + (1 if size % 512 else 0)
    data = b"" if size == 0 else b"x" * size
    golden = (f"  File: {name}\n"
              f"  Size: {size:<10} Blocks: {blocks:<6} regular file\n"
              f"Access: (0{mode:03o}/-{''.join('r' if mode & 0o400 else '-')}"
              f"{'w' if mode & 0o200 else '-'}{'x' if mode & 0o100 else '-'}"
              f"{'r' if mode & 0o040 else '-'}{'w' if mode & 0o020 else '-'}"
              f"{'x' if mode & 0o010 else '-'}"
              f"{'r' if mode & 0o004 else '-'}{'w' if mode & 0o002 else '-'}"
              f"{'x' if mode & 0o001 else '-'})  Uid: {os.getuid()}  Gid: {os.getgid()}\n")
    add("stat", [name], files=[(name, data, mode)], oracle="golden",
        golden=golden.encode(), note="default " + note)
add("stat", ["-c", "%n %b", "f0", "f512", "f513"], files=ST_FILES[:5],
    oracle="golden", golden=b"f0 0\nf512 1\nf513 2\n", note="ProDOS %b formula")
add("stat", ["-c", "%F", "d1"], files=[("d1", b"", "dir")],
    oracle="golden", golden=b"directory\n", note="dir type name")
add("stat", ["-c", "%z", "f1"], files=[("f1", b"A", None)], oracle="golden",
    golden=b"%z\n", note="unknown specifier verbatim")
add("stat", ["-c", "", "f1"], files=[("f1", b"A", None)], oracle="golden",
    golden=b"\n", note="empty format")
add("stat", [], rc="nonzero", note="no operand")
add("stat", ["missing"], rc="nonzero", note="missing file")
add("stat", ["-c"], rc="nonzero", note="-c without format")
add("stat", ["-h"], note="usage on -h", oracle="help")


# ------------------------------------------------------------- runner ------
def build(variant, tmp):
    flags = PLAIN_FLAGS if variant == "plain" else SAN_FLAGS
    bins = {}
    for tool in TOOLS:
        out = tmp / f"{tool}-{variant}"
        args = [HOST_CC] + flags + (JQ_FLAGS if tool == "jq" else []) + \
               ["-o", str(out), str(ROOT / f"apps/maux/{tool}.c")]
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
            p.unlink()          # a prior 0o000/0o400 file cannot be rewritten
        p.write_bytes(maux_decode(data) if decode else data)
        if mode is not None:
            os.chmod(p, mode)


def run_with(binary, argv, stdin, workdir, env, entries, decode, dirs):
    for d in dirs:
        (workdir / d).mkdir(parents=True, exist_ok=True)
    write_files(workdir, entries, decode)
    try:
        r = subprocess.run([str(binary)] + argv, input=stdin, capture_output=True,
                           cwd=workdir, env=env, timeout=60)
    except subprocess.TimeoutExpired:
        return None, b"", b"timeout"
    return r.returncode, r.stdout, r.stderr


def main():
    variant = "both"
    if "--variant" in sys.argv:
        variant = sys.argv[sys.argv.index("--variant") + 1]
    keep = "--keep" in sys.argv
    flt = sys.argv[sys.argv.index("--filter") + 1] if "--filter" in sys.argv else ""
    base = Path(tempfile.mkdtemp(prefix="a21819-audit-"))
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
                                        c["files"], False, c["dirs"])
                checked += 1
                ok = rc == 0 and b"usage" in (out + err).lower()
                if not ok:
                    failures += 1
                    details.append(f"[{v}] {tool} -h: rc={rc} out={out[:60]!r}")
                continue
            rc, out, err = run_with(bins[tool], c["argv"], c["stdin"], workdir, venv,
                                    c["files"], False, c["dirs"])
            checked += 1
            problems = []
            if rc is None:
                problems.append("timeout")
            if c["oracle"] == "golden":
                eout, erc = c["golden"], c["golden_rc"]
            else:
                hbin = {"hexdump": "/usr/bin/hexdump", "jq": "/usr/bin/jq",
                        "stat": "/usr/bin/stat"}[tool]
                hstdin = maux_decode(c["stdin"]) if c["decode"] else c["stdin"]
                if c["oracle"] == "asfile":
                    # host hexdump needs seekable operands: map stdin / `-`
                    # to a file with the same bytes (the tool streams pipes).
                    argv2 = list(c["argv"])
                    mapped = False
                    for i, a in enumerate(argv2):
                        if a == "-" and i != 0:
                            argv2[i] = "stdin.bin"
                            mapped = True
                    if not mapped:
                        argv2.append("stdin.bin")
                    (workdir / "stdin.bin").write_bytes(hstdin)
                    erc, eout, _ = run_with(hbin, argv2, b"", workdir, env_plain,
                                            c["files"], c["decode"], c["dirs"])
                else:
                    erc, eout, _ = run_with(hbin, c["argv"], hstdin, workdir,
                                            env_plain, c["files"], c["decode"],
                                            c["dirs"])
            if out != eout:
                problems.append(f"stdout {len(out)}B != oracle {len(eout)}B: "
                                f"got={out[:90]!r} want={eout[:90]!r}")
            if c["rc"] == "match" and rc != erc:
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
    print(f"A2-1819 host audit: {checked} checks, {failures} failures")
    for d in details:
        print("  FAIL " + d)
    if not keep:
        shutil.rmtree(base, ignore_errors=True)
    else:
        print(f"  kept: {base}")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
