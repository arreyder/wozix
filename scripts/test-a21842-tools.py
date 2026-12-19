#!/usr/bin/env python3
"""A2-1842: host differential + ASan/UBSan audit for du, df, stat.

Each case runs the host build of the guest tool (plain host cc and an
ASan/UBSan build) against a Python oracle that mirrors the tool's
documented semantics on the same inputs:

  * stat -- default and `-c` records rendered from os.stat() of the real
    fixture (sizes pinned at the 65535/65536 extended-decimal boundary);
  * du   -- recursive lstat() walk summing st_blocks rounded up per file,
    post-order lines (sorted where readdir order is host-dependent) and
    -s per-argument totals; the >190-char path tail and the depth-4 error
    are covered;
  * df   -- Minix v2 superblock/bitmap images generated per case plus a
    VFS lane driven through a stubbed maux_vstatfs(); rows are rendered
    with the tool's own conventions (including df_human's K/M/G labels).

  python3 -I -B scripts/test-a21842-tools.py [--variant plain|asan|both]
                                            [--filter SUBSTR] [--keep]

Exit 0 only if stdout bytes and exit statuses match, error cases keep a
diagnostic on stderr, and no sanitizer report appears anywhere.
"""
import os
import re
import shutil
import stat as statmod
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
TOOLS = ("du", "df", "stat")
HOST_CC = os.environ.get("CC", "cc")
INC = ["-I", str(ROOT / "apps/maux"), "-iquote", str(ROOT / "sdk/maux/include")]
PLAIN_FLAGS = ["-O2", "-Wall", "-Wextra"] + INC
SAN_FLAGS = ["-O1", "-g", "-fno-sanitize-recover=all",
             "-fsanitize=address,undefined"] + INC
SAN_ENV = {"ASAN_OPTIONS": "detect_leaks=0", "UBSAN_OPTIONS": "print_stacktrace=0"}

DF_STUB = r'''
#include "maux.h"
#include <stdio.h>
#include <stdlib.h>
unsigned char maux_oserror(void) { return 0xE2u; }
int maux_vstatfs(const char *path, struct maux_vstatfs *out)
{
    const char *e = getenv("A21842_VFS");
    (void)path;
    if (!e || !*e)
        return -1;
    if (sscanf(e, "%lu %lu %lu %lu %u %u",
               &out->total_blocks, &out->free_blocks, &out->total_inodes,
               &out->free_inodes, &out->block_size, &out->s_state) != 6)
        return -1;
    return 0;
}
'''

CASES = []


def add(tool, argv, note, spec=None, expect=None, rc=0, sort=False,
        err=False, env=None, cwd="-", expected=None):
    CASES.append(dict(tool=tool, argv=list(argv), note=note, spec=spec or {},
                      expect=expect, rc=rc, sort=sort, err=err,
                      env=env or {}, cwd=cwd, expected=expected))


def mk_files(workdir, spec):
    for d in spec.get("dirs", []):
        (workdir / d).mkdir(parents=True, exist_ok=True)
    for name, size in spec.get("sparse", []):
        p = workdir / name
        p.parent.mkdir(parents=True, exist_ok=True)
        with open(p, "wb") as f:
            f.truncate(size)
    for name, data in spec.get("files", []):
        p = workdir / name
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_bytes(data)
    for name in spec.get("fifos", []):
        os.mkfifo(workdir / name)
    for name, target in spec.get("links", []):
        os.symlink(target, workdir / name)


# ------------------------------------------------------------- oracles -----
def st_type(m):
    if statmod.S_ISDIR(m):
        return "directory"
    if statmod.S_ISCHR(m):
        return "character special file"
    if statmod.S_ISFIFO(m):
        return "fifo"
    return "regular file"


def st_blocks_of(st):
    return (st.st_size + 511) // 512


def st_render_default(name, st):
    m = st.st_mode & 0o777
    bits = "".join(c if m & bit else "-"
                   for c, bit in (("r", 0o400), ("w", 0o200), ("x", 0o100),
                                  ("r", 0o040), ("w", 0o020), ("x", 0o010),
                                  ("r", 0o004), ("w", 0o002), ("x", 0o001)))
    kind = "d" if statmod.S_ISDIR(st.st_mode) else \
           "c" if statmod.S_ISCHR(st.st_mode) else "-"
    return (f"  File: {name}\n"
            f"  Size: {st.st_size:<10d} Blocks: {st_blocks_of(st):<6d} "
            f"{st_type(st.st_mode)}\n"
            f"Access: (0{statmod.S_IMODE(st.st_mode):03o}/{kind}{bits})  "
            f"Uid: {st.st_uid}  Gid: {st.st_gid}\n")


def st_render_fmt(fmt, name, st):
    out = []
    i = 0
    while i < len(fmt):
        c = fmt[i]
        if c != "%" or i + 1 >= len(fmt):
            out.append(c)
            i += 1
            continue
        i += 1
        s = fmt[i]
        if s == "%":
            out.append("%")
        elif s == "n":
            out.append(name)
        elif s == "s":
            out.append(str(st.st_size))
        elif s == "b":
            out.append(str(st_blocks_of(st)))
        elif s == "F":
            out.append(st_type(st.st_mode))
        elif s == "a":
            out.append(format(statmod.S_IMODE(st.st_mode), "o"))
        elif s == "u":
            out.append(str(st.st_uid))
        elif s == "g":
            out.append(str(st.st_gid))
        elif s == "f":
            out.append(format(st.st_mode & 0xFFFFFFFF, "x"))
        else:
            out.append("%" + s)
        i += 1
    return "".join(out) + "\n"


def du_walk(path, depth, is_arg, summarize, lines):
    try:
        st = os.lstat(path)
    except OSError:
        return 0, 1
    rc = 0
    total = du_kb(st.st_blocks)
    if not statmod.S_ISDIR(st.st_mode):
        if is_arg and not summarize:
            lines.append(f"{total}\t{path}")
        return total, rc
    try:
        entries = os.listdir(path)
    except OSError:
        return total, 1
    for name in entries:
        if name in (".", ".."):
            continue
        if depth + 1 >= 4:
            rc = 1
            continue
        child = path if path.endswith("/") else path + "/"
        child += name
        sub, sub_rc = du_walk(child, depth + 1, 0, summarize, lines)
        total += sub
        rc |= sub_rc
    if not summarize:
        lines.append(f"{total}\t{path}")
    return total, rc


def du_kb(blocks):
    return (blocks + 1) // 2


def df_human(kib):
    unit = 1024
    suffix = "K"
    if kib >= 1024 * 1024:
        unit = 1024 * 1024
        suffix = "M"
        if kib >= 1024 ** 3:
            unit *= 1024
            suffix = "G"
    if kib < 1024:
        return str(kib)
    return f"{kib // unit}.{((kib % unit) * 10) // unit}{suffix}"


def df_usage(total, free_n):
    free_n = min(free_n, total)
    used = total - free_n
    pct = (used * 100 + total - 1) // total if total else 0
    return total, used, free_n, pct


def df_rows(path, z, ino, human, inodes_only):
    out = ""
    num = (lambda v: df_human(v)) if human else (lambda v: str(v))
    if not inodes_only:
        out += "Filesystem 1K-blocks Used Available Use% Mounted-on\n"
        out += (f"{path} {num(z[0])} {num(z[1])} {num(z[2])} {z[3]}% "
                f"{path}\n")
    if inodes_only or not human:
        out += "MINIX2-inodes Inodes IUsed IFree IUse%\n"
        out += (f"{path} {ino[0]} {ino[1]} {ino[2]} {ino[3]}%\n")
    return out


def df_build(b):
    b[:] = bytes(len(b))
    b[1024:1048] = (b"\x30\x00"            # ninodes 0x0030 = 48
                    + b"\x00\x00"          # nzones (v2: 0)
                    + b"\x01\x00"          # imap_blocks 1
                    + b"\x01\x00"          # zmap_blocks 1
                    + b"\x07\x00"          # firstdatazone 7
                    + b"\x00\x00"          # log_zone_size
                    + b"\x00\x00\x00\x00"  # max_size u32
                    + b"\x78\x24"          # magic 0x2478
                    + b"\x01\x00"          # state
                    + b"\x00\x20\x00\x00")  # zones 0x2000 = 8192
    for i in range(1, 11):                      # inodes 1..10 used
        b[2 * 1024 + (i >> 3)] |= 1 << (i & 7)
    for i in range(1, 129):                     # data zones 1..128 used
        b[3 * 1024 + (i >> 3)] |= 1 << (i & 7)


def df_expected(b, path, human, inodes_only):
    nino = b[1024] | (b[1025] << 8)
    imap = b[1028] | (b[1029] << 8)
    zmap = b[1030] | (b[1031] << 8)
    fdz = b[1032] | (b[1033] << 8)
    logz = b[1034] | (b[1035] << 8)
    magic = b[1040] | (b[1041] << 8)
    zones = b[1044] | (b[1045] << 8) | (b[1046] << 16) | (b[1047] << 24)
    tab = (nino * 64 + 1023) // 1024
    if (magic != 0x2478 or nino < 2 or zones == 0 or logz != 0 or
            imap == 0 or zmap == 0 or
            fdz != 2 + imap + zmap + tab or fdz >= zones):
        return None
    free_z = count_free(b, (2 + imap) * 1024, 1 + (zones - fdz))
    free_i = count_free(b, 2 * 1024, nino + 1)
    z = df_usage(zones - fdz, free_z)
    ino = df_usage(nino, free_i)
    return df_rows(path, z, ino, human, inodes_only)


def count_free(b, off, nvalid):
    free_n = 0
    for i in range(nvalid):
        if not ((b[off + (i >> 3)] >> (i & 7)) & 1):
            free_n += 1
    return free_n


# ----------------------------------------------------------------- stat ----
def add_stat(name, size, fmt=None, note=None, spec_extra=None, rc=0, err=False):
    spec = {"sparse": [(name, size)]}
    if spec_extra:
        spec.update(spec_extra)

    def expect(workdir, name=name, fmt=fmt):
        st = os.stat(workdir / name)
        if fmt is None:
            return st_render_default(name, st)
        return st_render_fmt(fmt, name, st)
    add("stat", (["-c", fmt] if fmt is not None else []) + [name],
        note or (f"{'fmt' if fmt else 'default'} size {size}"),
        spec=spec, expect=expect, rc=rc, err=err)


for size in (0, 1, 511, 512, 513, 1000, 65534, 65535, 65536, 65537,
             999999, 6553599, 6553600, 1048576):
    add_stat("f", size)
add_stat("f", 5242880, fmt="%n|%s|%b|%F|%a|%u|%g|%f|%%|%z",
         note="all specifiers incl. unknown and %%")
add_stat("f", 511, fmt="%s %b", note="two-specifier format")
add_stat("f", 0, fmt="", note="empty format prints a newline")
add_stat("f", 512, fmt="plain text only", note="no specifiers")

# directories / special files / links (stat follows links)
add("stat", ["d"], "directory default",
    spec={"dirs": ["d"]},
    expect=lambda w: st_render_default("d", os.stat(w / "d")))
add("stat", ["/dev/null"], "/dev/null character device default",
    expect=lambda w: st_render_default("/dev/null", os.stat("/dev/null")))
add("stat", ["p"], "fifo default",
    spec={"fifos": ["p"]},
    expect=lambda w: st_render_default("p", os.stat(w / "p")))
add("stat", ["lnk"], "symlink is followed by stat()",
    spec={"files": [("t", b"x" * 10)], "links": [("lnk", "t")]},
    expect=lambda w: st_render_default("lnk", os.stat(w / "lnk")))
add("stat", ["f", "g"], "two files",
    spec={"files": [("f", b"a" * 100), ("g", b"b" * 512)]},
    expect=lambda w: (st_render_default("f", os.stat(w / "f")) +
                      st_render_default("g", os.stat(w / "g"))))
add("stat", ["-c", "%s", "f", "g"], "two files with -c",
    spec={"files": [("f", b"a" * 100), ("g", b"b" * 512)]},
    expect=lambda w: (st_render_fmt("%s", "f", os.stat(w / "f")) +
                      st_render_fmt("%s", "g", os.stat(w / "g"))))
long_name = "x" * 250

def _long_expect(w, fmt=None):
    st = os.stat(w / long_name)
    return (st_render_fmt(fmt, long_name, st) if fmt
            else st_render_default(long_name, st))


add("stat", [long_name], "long name (250 chars) default",
    spec={"sparse": [(long_name, 12345)]},
    expect=lambda w: _long_expect(w))
add("stat", ["-c", "%n|%s|%b", long_name], "long name with -c",
    spec={"sparse": [(long_name, 12345)]},
    expect=lambda w: _long_expect(w, "%n|%s|%b"))
add("stat", ["f", "missing"], "missing second file: partial stdout, rc 1",
    spec={"files": [("f", b"abc")]}, rc=1, err=True,
    expect=lambda w: st_render_default("f", os.stat(w / "f")))
add("stat", [], "no operand", rc=1, err=True, expected="")
add("stat", ["-x"], "bad flag", rc=1, err=True, expected="")
add("stat", ["-h"], "reserved -h help contract", rc=0, err=True, expected="")
add("stat", ["--help"], "--help", rc=0, err=True, expected="")

# ------------------------------------------------------------------ du -----
def du_case(argv, note, spec, rc=0, sort=False, err=False, base=("f",)):
    def expect(workdir):
        cwd = os.getcwd()
        os.chdir(workdir)
        try:
            lines = []
            rc_ = 0
            for a in argv:
                if a.startswith("-") or a == "--":
                    continue
                t, sub_rc = du_walk(a, 0, 1, "-s" in argv, lines)
                if "-s" in argv:
                    lines.append(f"{t}\t{a}")
                rc_ |= sub_rc
        finally:
            os.chdir(cwd)
        if sort:
            lines = sorted(lines)
        return "\n".join(lines) + ("\n" if lines else "")
    add("du", argv, note, spec=spec, expect=expect, rc=rc, sort=sort, err=err)


du_case(["f"], "single file argument",
        {"sparse": [("f", 8000)]})
du_case(["-s", "f"], "single file with -s",
        {"sparse": [("f", 8000)]})
du_case(["-k", "f"], "single file with -k",
        {"sparse": [("f", 8000)]})
du_case(["."], "empty directory",
        {"dirs": ["."]}, sort=True)
du_case(["."], "flat directory",
        {"files": [("a", b"x" * 100), ("b", b"y" * 8000)]}, sort=True)
du_case(["."], "nested directory",
        {"files": [("a", b"x" * 100), ("sub/b", b"y" * 5000),
                   ("sub/deep/c", b"z" * 3000)]}, sort=True)
du_case(["-s", "."], "summarize the tree",
        {"files": [("a", b"x" * 100), ("sub/b", b"y" * 5000)]})
du_case([".", "other"], "two arguments",
        {"files": [("a", b"x" * 100)], "dirs": ["other"],
         "files2": []}, sort=True)
du_case(["missing"], "missing path", {"dirs": ["."]}, rc=1, err=True,
        sort=True)
du_case(["."], "depth > 4 stops with an error and excludes the subtree",
        {"files": [("d1/d2/d3/d4/x", b"x" * 4000), ("top", b"t" * 1000)]},
        rc=1, sort=True)
long_path = "/".join(["d" + "e" * 58] * 4)


def _long_du_expected(w):
    """The tool's 192-byte child buffer truncates the sub-path, so the one
    child stat fails: rc 1 and only the (complete) argument line prints."""
    p = w
    for part in long_path.split("/"):
        p = p / part
    p.mkdir(parents=True, exist_ok=True)
    (p / "f").write_bytes(b"q" * 4000)
    kb = du_kb(os.lstat(w / long_path).st_blocks)
    return f"{kb}\t{long_path}\n"


add("du", [long_path],
    "argument path longer than the 192-byte walk buffer (child stat fails, rc 1)",
    expect=_long_du_expected, rc=1, err=True)
add("du", ["-h"], "reserved -h is a usage error", spec={"dirs": ["."]},
    rc=2, err=True, expected="")
add("du", ["--help"], "--help", spec={"dirs": ["."]},
    rc=0, err=True, expected="")
add("du", ["--", "f"], "-- then operand",
    spec={"sparse": [("f", 8000)]},
    expect=lambda w: f"{du_kb(os.lstat(w / 'f').st_blocks)}\tf\n")

# ------------------------------------------------------------------ df -----
def df_image(path):
    b = bytearray(256 * 1024)
    df_build(b)
    return b


def df_case(argv, note, rc=0, err=False, env=None, image=None,
            path=None, expected=None, human=False, ino=False):
    def expect(workdir):
        return expected
    add("df", argv, note, spec={}, expect=expect, rc=rc, err=err,
        env=env or {})


img = df_image("x")
img_free = df_expected(bytes(img), "img", False, False)
assert img_free, "image oracle failed"

def _img_expect(workdir, human=False, path="img", inodes_only=False):
    return df_expected((workdir / "img").read_bytes(), path, human, inodes_only)

for argv, human, ino, note in [
        (["img"], False, False, "image lane, both rows"),
        (["-i", "img"], False, True, "-i inode row only"),
        (["-h", "img"], True, False, "-h block row (human)"),
        (["-h", "-i", "img"], True, True, "-h -i")]:
    add("df", argv, note, spec={"files": [("img", bytes(img))]}, env={},
        expect=lambda w, h=human, i=ino: _img_expect(w, h, "img", i))

bad = bytearray(df_image("x"))
bad[1040] = 0x11  # corrupt magic
add("df", ["bad"], "bad magic", spec={},
    expect=lambda w: None, rc=1, err=True, expected="")
# write the bad image via a per-case setup marker
CASES[-1]["spec"] = {"files": [("bad", bytes(bad))]}
add("df", ["wrong"], "inconsistent firstdatazone", spec={}, rc=1, err=True,
    expected="")
wrong = bytearray(df_image("x"))
wrong[1032:1034] = b"\x06\x00"
CASES[-1]["spec"] = {"files": [("wrong", bytes(wrong))]}
add("df", ["short"], "image shorter than the superblock", spec={}, rc=1,
    err=True, expected="")
CASES[-1]["spec"] = {"files": [("short", b"\x00" * 512)]}
add("df", ["missing"], "missing image", rc=1, err=True, expected="")
add("df", ["-x"], "bad flag", rc=2, err=True, expected="")
add("df", ["a", "b"], "two operands", rc=2, err=True, expected="")
add("df", ["--help"], "--help", rc=0, err=True, expected="")
add("df", ["many"], "bitmaps too large for this build", spec={}, rc=1,
    err=True, expected="")
many = bytearray(df_image("x"))
many[1028:1030] = b"\x05\x00"
many[1032:1034] = b"\x0b\x00"  # firstdatazone consistent with 5 imap + 3 inode zones
CASES[-1]["spec"] = {"files": [("many", bytes(many))]}

# VFS lane: stub returns success, values from the environment
def _vfs_expect(human, ino, total_b, free_b, total_i, free_i, bs,
                path="/mnt/MINIX"):
    scale = bs // 1024
    z = df_usage(total_b * scale, free_b * scale)
    i = df_usage(total_i, free_i)
    return df_rows(path, z, i, human, ino)


add("df", [], "VFS lane default /mnt/MINIX",
    env={"A21842_VFS": "144064 90112 65536 1234 1024 0"},
    expect=lambda w: _vfs_expect(False, False, 144064, 90112, 65536, 1234, 1024))
add("df", ["-i"], "VFS lane -i",
    env={"A21842_VFS": "144064 90112 65536 1234 1024 0"},
    expect=lambda w: _vfs_expect(False, True, 144064, 90112, 65536, 1234, 1024))
add("df", ["-h"], "VFS lane -h",
    env={"A21842_VFS": "144064 90112 65536 1234 1024 0"},
    expect=lambda w: _vfs_expect(True, False, 144064, 90112, 65536, 1234, 1024))
add("df", ["/mnt/MINIX"], "VFS lane explicit path",
    env={"A21842_VFS": "144064 90112 65536 1234 2048 0"},
    expect=lambda w: _vfs_expect(False, False, 144064, 90112, 65536, 1234, 2048))
add("df", ["/mnt/MINIX"], "VFS lane bad block size",
    env={"A21842_VFS": "144064 90112 65536 1234 1000 0"},
    rc=1, err=True, expected="")

# ------------------------------------------------------------- runner ------
def build(variant, tmp):
    flags = PLAIN_FLAGS if variant == "plain" else SAN_FLAGS
    bins = {}
    stub = tmp / f"dfstub-{variant}.c"
    stub.write_text(DF_STUB)
    for tool in TOOLS:
        out = tmp / f"{tool}-{variant}"
        cmd = [HOST_CC] + flags + ["-o", str(out), str(ROOT / f"apps/maux/{tool}.c")]
        if tool == "df":
            cmd.append(str(stub))
        r = subprocess.run(cmd, capture_output=True, text=True)
        if r.returncode != 0:
            sys.exit(f"host build failed for {tool} ({variant}):\n"
                     f"{r.stdout}\n{r.stderr}")
        bins[tool] = out
    return bins


def run_tool(binary, argv, workdir, env):
    try:
        r = subprocess.run([str(binary)] + argv, capture_output=True,
                           cwd=workdir, env=env, timeout=60)
    except subprocess.TimeoutExpired:
        return None, b"", b"timeout"
    return r.returncode, r.stdout, r.stderr


def main():
    variant = "both"
    if "--variant" in sys.argv:
        variant = sys.argv[sys.argv.index("--variant") + 1]
    keep = "--keep" in sys.argv
    flt = ""
    if "--filter" in sys.argv:
        flt = sys.argv[sys.argv.index("--filter") + 1]
    base = Path(tempfile.mkdtemp(prefix="a21842-audit-"))
    checked = failures = 0
    details = []
    variants = ["asan"] if variant == "asan" else (["plain"] if variant == "plain"
                                                   else ["plain", "asan"])
    for v in variants:
        bins = build(v, base)
        venv = dict(os.environ, LC_ALL="C", LANG="C")
        venv.update(SAN_ENV if v == "asan" else {})
        for i, c in enumerate(CASES):
            if flt and flt not in f"{c['tool']} {' '.join(c['argv'])} {c['note']}":
                continue
            workdir = base / f"{v}-{i:03d}-{c['tool']}"
            workdir.mkdir(parents=True, exist_ok=True)
            mk_files(workdir, c["spec"])
            checked += 1
            env = dict(venv, **c["env"])
            # the oracle may need to finish preparing the workdir (the
            # long-path du case creates its tree here)
            want = (c["expected"].encode() if isinstance(c["expected"], str)
                    else c["expected"])
            if c["expect"] is not None:
                res = c["expect"](workdir)
                want = None if res is None else res.encode()
            rc, out, err = run_tool(bins[c["tool"]], c["argv"], workdir, env)
            problems = []
            if rc is None:
                problems.append("timeout")
            if c["sort"] and out is not None:
                out = b"\n".join(sorted(out.split(b"\n")))
            if want is not None:
                want_s = b"\n".join(sorted(want.split(b"\n"))) if c["sort"] else want
                if out != want_s:
                    problems.append(f"stdout {len(out)}B != oracle {len(want_s)}B: "
                                    f"got={out[:100]!r} want={want_s[:100]!r}")
            if rc != c["rc"]:
                problems.append(f"rc {rc} != {c['rc']}")
            if c["err"] and not err.strip():
                problems.append("expected a diagnostic on stderr")
            if err and re.search(rb"AddressSanitizer|runtime error|LeakSanitizer",
                                 err):
                problems.append(f"sanitizer: {err[:120]!r}")
            if problems:
                failures += 1
                details.append(f"[{v}] {c['tool']} {' '.join(c['argv'])} "
                               f"({c['note']}): " + "; ".join(problems))
    print(f"A2-1842 host audit: {checked} checks, {failures} failures")
    for d in details:
        print("  FAIL " + d)
    if not keep:
        shutil.rmtree(base, ignore_errors=True)
    else:
        print(f"  kept: {base}")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
