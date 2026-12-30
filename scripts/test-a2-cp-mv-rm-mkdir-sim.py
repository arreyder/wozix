#!/usr/bin/env python3
"""A2-3053: shipped 65C02 /bin/{cp,mv,rm,mkdir} differential sim suite.

Boots the real maux direct-workstation card under os/maux/a2boot/test/sim
(vrEmu6502) and drives the actual shipped /bin binaries from msh with fixed
fixtures.  Every case checks raw stdout, raw stderr (separate guest files),
the exit status, and the complete post-command filesystem tree (directories,
file modes, and exact file bytes) exported from the saved card.  Apple II
high-bit text and CR ($8D) line endings are asserted byte for byte.

Provenance: the four binaries are extracted from the workstation HDV via
build/tools/a2minix and, when the build tree is present, cross-checked against
the maux-patched build outputs.  Missing card/emulator/toolchain is a setup
failure (rc 2), never a silent pass.  A card-less checkout (for example a
fresh --host-only tier1 clone) runs only tracked structural/wiring invariants
and reports that the binary sim stage needs the staged card.

Pinned known gaps (XFAIL), each asserting exact shipped bytes/state:
- cp options must precede operands; a flag after an operand is treated as a
  source operand, and `--` is rejected as usage instead of ending options.
- mv options must precede operands; a flag after an operand is treated as an
  operand (no permutation).
- The cp/mv/rm -i confirmation reads one byte and accepts only high-bit y/Y
  ($F9/$D9 & $DF == $D9).  Seven-bit ASCII y/Y from redirected input declines,
  contrary to the man pages' "only y or Y proceeds".
- rm -i consumes one raw byte per operand, so a line terminator after the
  first `y` declines the second operand in `rm -i a b` with newline-separated
  confirmations.
- cp -p does not preserve a non-default ProDOS access setting (mode 0600 is
  recreated as 0644), though the man page promises access preservation.
"""
import hashlib
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
PREFIX = "/root/a3053"
CASEBASE = PREFIX + "/c"
OUTDIR = PREFIX + "/o"
CR = b"\x8d"
LF = b"\x0a"

CARD_CANDIDATES = (
    ROOT / "build" / "disks" / "maux-direct-workstation.hdv",
)

DEL = object()
DIR = object()


def hb(s):
    """Apple II high-bit spelling of an ASCII string."""
    return bytes((ord(c) | 0x80) for c in s)


def enc(data):
    """Encode logical fd-1/2 text as maux wire bytes (high-bit, LF -> CR)."""
    if isinstance(data, str):
        data = data.encode("ascii")
    out = bytearray()
    for b in data:
        if b > 0x7f:
            raise ValueError("logical output byte is not 7-bit: %r" % b)
        out.append(0x8d if b == 0x0a else (b | 0x80))
    return bytes(out)


def err(msg):
    return enc(msg)


def pat(n, mul=37, add=11):
    """Deterministic binary pattern that crosses alignments and byte values."""
    return bytes(((i * mul + add) & 0xff) for i in range(n))


CP_USAGE = enc("usage: cp [-iprR] SRC... DST\n")
MV_USAGE = enc("usage: mv [-fi] SRC... DST\n")
RM_USAGE = enc("usage: rm [-irf] FILE...\n")
MKDIR_USAGE = enc("usage: mkdir [-p] DIR...\n")

CP_PROMPT = enc("cp: overwrite? \n")
MV_PROMPT = enc("mv: overwrite? \n")
RM_PROMPT = enc("rm: remove? \n")

CP_ERR = enc("cp: error\n")
CP_NOTDIR = enc("cp: DST is not a directory\n")
CP_SRCDIR = enc("cp: SRC is a directory\n")
CP_SRCNOTDIR = enc("cp: SRC is not a directory\n")
CP_SELF = enc("cp: cannot copy a directory into itself\n")
CP_DEEP = enc("cp: directory tree too deep\n")
MV_PATHLONG = enc("mv: pathname too long\n")
MV_NOTDIR = enc("mv: DST is not a directory\n")
MV_NONEMPTY = enc("mv: DST is not empty\n")
MV_SELF = enc("mv: cannot move a directory into itself\n")
MV_DEEP = enc("mv: directory tree too deep\n")
MV_SRCNOTDIR = enc("mv: SRC is not a directory\n")
MV_NOTEMPTY = MV_NONEMPTY


def mv_err(src, code):
    return enc("mv: cannot move %s errno=$%02X\n" % (src, code))


def rm_err(name):
    return enc("rm: cannot unlink %s\n" % name)


def rm_isdir_err(name):
    return enc("rm: %s: Is a directory\n" % name)


def mkdir_err(name):
    return enc("mkdir: cannot create %s\n" % name)


def norm_fspec(spec):
    if isinstance(spec, bytes):
        return spec, 0o644
    if (isinstance(spec, tuple) and len(spec) == 2
            and isinstance(spec[0], bytes) and isinstance(spec[1], int)):
        return spec[0], spec[1]
    raise ValueError("bad file spec: %r" % (spec,))


class Case:
    __slots__ = ("name", "cmd", "out", "err", "rc", "files", "dirs",
                 "expect", "xfail")

    def __init__(self, name, cmd, files=None, dirs=None, expect=None,
                 out=b"", err=b"", rc=0, xfail=None):
        if not re.fullmatch(r"[a-z0-9_]+", name):
            raise ValueError("bad case name: %r" % name)
        if len(name) > 24:
            raise ValueError("case name too long: %r" % name)
        if not cmd or "\n" in cmd or "\r" in cmd:
            raise ValueError("bad case command: %r" % cmd)
        cmd.encode("ascii")
        self.name = name
        self.cmd = cmd
        self.out = out
        self.err = err
        self.rc = rc
        self.files = {k: norm_fspec(v) for k, v in (files or {}).items()}
        self.dirs = list(dirs or [])
        self.expect = dict(expect or {})
        self.xfail = xfail


def _add_parent_dirs(dirs, rel):
    parts = rel.split("/")
    cur = ""
    for part in parts[:-1]:
        cur = part if not cur else cur + "/" + part
        dirs.add(cur)


def _add_dir(dirs, rel):
    parts = rel.split("/")
    cur = ""
    for part in parts:
        if not part:
            raise ValueError("bad relative path: %r" % rel)
        cur = part if not cur else cur + "/" + part
        dirs.add(cur)


def expected_tree(case):
    dirs = set()
    files = {}
    for d in case.dirs:
        _add_dir(dirs, d)
    for rel, (data, mode) in case.files.items():
        _add_parent_dirs(dirs, rel)
        if rel in dirs:
            raise ValueError("%s: fixture path is both file and dir: %s" %
                             (case.name, rel))
        files[rel] = (mode, data)
    for rel, val in case.expect.items():
        if val is DIR:
            files.pop(rel, None)
            _add_dir(dirs, rel)
        elif val is DEL:
            files.pop(rel, None)
            prefix = rel + "/"
            for k in list(files):
                if k == rel or k.startswith(prefix):
                    del files[k]
            for d in list(dirs):
                if d == rel or d.startswith(prefix):
                    dirs.discard(d)
        else:
            data, mode = norm_fspec(val)
            files.pop(rel, None)
            dirs.discard(rel)
            _add_parent_dirs(dirs, rel)
            files[rel] = (mode, data)
    return dirs, files


HY = b"\xf9\n"       # Apple II high-bit 'y' + LF
HYY = b"\xd9\n"      # Apple II high-bit 'Y' + LF
HN = b"\xee\n"       # Apple II high-bit 'n' + LF


def build_cp_cases():
    c = []

    def add(name, cmd, **kw):
        c.append(Case(name, cmd, **kw))

    add("cp_no_args", "/bin/cp", err=CP_USAGE, rc=2)
    add("cp_one_arg", "/bin/cp src", files={"src": b"abc\n"},
        err=CP_USAGE, rc=2)
    add("cp_bad_opt", "/bin/cp -x src dst", files={"src": b"abc\n"},
        err=CP_USAGE, rc=2)
    add("cp_dashdash", "/bin/cp -- src dst", files={"src": b"abc\n"},
        err=CP_USAGE, rc=2,
        xfail="cp rejects -- as usage instead of ending options")
    add("cp_permuted_flag", "/bin/cp src -r dst", files={"src": b"abc\n"},
        err=CP_NOTDIR, rc=1,
        xfail="options must precede operands; -r becomes a source operand")

    add("cp_basic", "/bin/cp src dst", files={"src": b"abc\n"},
        expect={"dst": b"abc\n"})
    add("cp_into_dir", "/bin/cp src d",
        files={"src": b"abc\n"}, dirs=["d"],
        expect={"d": DIR, "d/src": b"abc\n"})
    add("cp_multi_dir", "/bin/cp a b d",
        files={"a": b"AAA\n", "b": b"BBB\n"}, dirs=["d"],
        expect={"d": DIR, "d/a": b"AAA\n", "d/b": b"BBB\n"})
    add("cp_multi_partial", "/bin/cp good missing d",
        files={"good": b"G\n"}, dirs=["d"],
        err=CP_ERR, rc=1,
        expect={"d": DIR, "d/good": b"G\n"})
    add("cp_multi_notdir_file", "/bin/cp a b notdir",
        files={"a": b"A\n", "b": b"B\n", "notdir": b"N\n"},
        err=CP_NOTDIR, rc=1)
    add("cp_multi_notdir_absent", "/bin/cp a b notdir",
        files={"a": b"A\n", "b": b"B\n"}, err=CP_NOTDIR, rc=1)
    add("cp_missing_src", "/bin/cp nope dst", err=CP_ERR, rc=1)
    add("cp_src_slash_file", "/bin/cp f/ dst", files={"f": b"F\n"},
        err=CP_SRCNOTDIR, rc=1)
    add("cp_dst_slash_absent", "/bin/cp src nodir/",
        files={"src": b"S\n"}, err=CP_ERR, rc=1)
    add("cp_dst_slash_file", "/bin/cp src f/",
        files={"src": b"S\n", "f": b"F\n"}, err=CP_NOTDIR, rc=1)

    add("cp_overwrite_long_short", "/bin/cp src dst",
        files={"src": b"short\n", "dst": b"L" * 5000},
        expect={"dst": b"short\n"})
    add("cp_overwrite_short_long", "/bin/cp src dst",
        files={"src": b"L" * 5000, "dst": b"short\n"},
        expect={"dst": b"L" * 5000})
    add("cp_empty", "/bin/cp empty dst", files={"empty": b""},
        expect={"dst": b""})
    add("cp_bin_511", "/bin/cp big dst", files={"big": pat(511)},
        expect={"dst": pat(511)})
    add("cp_bin_512", "/bin/cp big dst", files={"big": pat(512)},
        expect={"dst": pat(512)})
    add("cp_bin_513", "/bin/cp big dst", files={"big": pat(513)},
        expect={"dst": pat(513)})
    add("cp_bin_5000", "/bin/cp big dst", files={"big": pat(5000)},
        expect={"dst": pat(5000)})
    add("cp_bin_20000", "/bin/cp big dst", files={"big": pat(20000)},
        expect={"dst": pat(20000)})

    add("cp_dir_no_r", "/bin/cp sub out", files={"sub/a": b"A\n"},
        err=CP_SRCDIR, rc=1)
    add("cp_r_basic", "/bin/cp -r sub out",
        files={"sub/a": b"A\n", "sub/b": b"B\n", "sub/deep/c": b"C\n"},
        expect={"out": DIR, "out/a": b"A\n", "out/b": b"B\n",
                "out/deep": DIR, "out/deep/c": b"C\n"})
    add("cp_upper_r_basic", "/bin/cp -R sub out",
        files={"sub/a": b"A\n", "sub/deep/c": b"C\n"},
        expect={"out": DIR, "out/a": b"A\n", "out/deep": DIR,
                "out/deep/c": b"C\n"})
    add("cp_r_src_slash", "/bin/cp -r sub/ out",
        files={"sub/a": b"A\n", "sub/b": b"B\n"},
        expect={"out": DIR, "out/a": b"A\n", "out/b": b"B\n"})
    add("cp_r_file_src", "/bin/cp -r f out", files={"f": b"F\n"},
        expect={"out": b"F\n"})
    add("cp_r_empty_dir", "/bin/cp -r sub out", dirs=["sub"],
        expect={"out": DIR})
    add("cp_r_dst_slash_absent", "/bin/cp -r sub out/",
        files={"sub/a": b"A\n"}, err=CP_ERR, rc=1)
    add("cp_r_dest_file", "/bin/cp -r sub dst",
        files={"sub/a": b"A\n", "dst": b"F\n"}, err=CP_ERR, rc=1)
    add("cp_r_dest_dir_trailing", "/bin/cp -r sub d/",
        files={"sub/a": b"A\n"}, dirs=["d"],
        expect={"d/sub": DIR, "d/sub/a": b"A\n"})
    add("cp_r_merge_conflict", "/bin/cp -r sub out",
        files={"sub/a": b"newA\n", "sub/b": b"B\n",
               "out/sub/a": b"oldA\n", "out/sub/keep": b"K\n"},
        expect={"out/sub/a": b"newA\n", "out/sub/b": b"B\n"})
    add("cp_r_self_into", "/bin/cp -r sub sub/inner",
        files={"sub/a": b"A\n"}, err=CP_SELF, rc=1)
    add("cp_r_same", "/bin/cp -r sub sub",
        files={"sub/a": b"A\n"}, err=CP_SELF, rc=1)
    add("cp_same_file", "/bin/cp f f", files={"f": b"hello\n"},
        err=CP_ERR, rc=1)

    deep_prefix = "sub/a/b/c/d/e/f/g"
    depth8 = deep_prefix + "/h/file"
    add("cp_r_depth8", "/bin/cp -r sub out",
        files={depth8: b"deep\n"},
        expect={"out": DIR, "out/a": DIR, "out/a/b": DIR,
                "out/a/b/c": DIR, "out/a/b/c/d": DIR,
                "out/a/b/c/d/e": DIR, "out/a/b/c/d/e/f": DIR,
                "out/a/b/c/d/e/f/g": DIR,
                "out/a/b/c/d/e/f/g/h": DIR,
                "out/a/b/c/d/e/f/g/h/file": b"deep\n"})
    depth9 = deep_prefix + "/h/i/file"
    depth9_expect = {"out": DIR}
    cur = "out"
    for part in ("a", "b", "c", "d", "e", "f", "g", "h"):
        cur += "/" + part
        depth9_expect[cur] = DIR
    add("cp_r_depth9", "/bin/cp -r sub out",
        files={depth9: b"deep\n"}, err=CP_DEEP, rc=1,
        expect=depth9_expect)

    q65 = "q" * 65
    d20, e20, f20 = "a" * 20, "b" * 20, "c" * 20
    long_src = d20 + "/" + e20 + "/" + f20 + "/xy"
    long_dst = d20 + "/" + e20 + "/" + f20 + "/x"
    add("cp_long_arg65", "/bin/cp " + q65 + " dst", err=CP_ERR, rc=1)
    add("cp_src_longpath", "/bin/cp " + long_src + " dst",
        files={long_src: b"P65\n"}, err=CP_ERR, rc=1)
    add("cp_dst_longpath", "/bin/cp src " + long_dst,
        files={"src": b"P64\n"}, dirs=[d20 + "/" + e20 + "/" + f20],
        err=CP_ERR, rc=1)
    d30, e10 = "D" * 30, "E" * 10
    add("cprl", "/bin/cp -r sub " + d30 + "/" + e10,
        files={"sub/child.txt": b"child\n"}, dirs=[d30],
        err=CP_ERR, rc=1,
        expect={d30 + "/" + e10: DIR})

    add("cp_default_mode", "/bin/cp src dst",
        files={"src": (b"abc\n", 0o600)},
        expect={"dst": (b"abc\n", 0o644)})
    add("cp_p_access", "/bin/cp -p src dst",
        files={"src": (b"abc\n", 0o600)},
        expect={"dst": (b"abc\n", 0o644)},
        xfail="cp -p does not preserve source access mode 0600 "
              "(recreated as 0644); man page promises access preservation")
    add("cp_p_exec", "/bin/cp -p src dst",
        files={"src": (b"abc\n", 0o755)},
        expect={"dst": (b"abc\n", 0o755)})
    add("cp_default_exec", "/bin/cp src dst",
        files={"src": (b"abc\n", 0o755)},
        expect={"dst": (b"abc\n", 0o755)})

    add("cp_i_hi_y", "/bin/cp -i src dst < hy",
        files={"src": b"new\n", "dst": b"old\n", "hy": HY},
        out=b"", err=CP_PROMPT, rc=0,
        expect={"dst": b"new\n"})
    add("cp_i_hi_y_upper", "/bin/cp -i src dst < hy",
        files={"src": b"new\n", "dst": b"old\n", "hy": HYY},
        out=b"", err=CP_PROMPT, rc=0,
        expect={"dst": b"new\n"})
    add("cp_i_hi_n", "/bin/cp -i src dst < hn",
        files={"src": b"new\n", "dst": b"old\n", "hn": HN},
        out=b"", err=CP_PROMPT, rc=0)
    add("cp_i_low_y", "/bin/cp -i src dst < ly",
        files={"src": b"new\n", "dst": b"old\n", "ly": b"y\n"},
        out=b"", err=CP_PROMPT, rc=0,
        xfail="only high-bit y/Y is accepted; 7-bit ASCII y from a file "
              "declines instead of proceeding per the man page")
    add("cp_i_new_hi_n", "/bin/cp -i src newdst < hn",
        files={"src": b"new\n", "hn": HN},
        expect={"newdst": b"new\n"})
    add("cp_i_dir_exist_hi_y", "/bin/cp -i src d < hy",
        files={"src": b"new\n", "d/src": b"old\n", "hy": HY},
        err=CP_PROMPT, rc=0,
        expect={"d": DIR, "d/src": b"new\n"})
    return c


def build_mv_cases():
    c = []

    def add(name, cmd, **kw):
        c.append(Case(name, cmd, **kw))

    add("mv_no_args", "/bin/mv", err=MV_USAGE, rc=2)
    add("mv_one_arg", "/bin/mv src", files={"src": b"A\n"},
        err=MV_USAGE, rc=2)
    add("mv_bad_opt", "/bin/mv -x src dst", files={"src": b"A\n"},
        err=MV_USAGE, rc=2)
    add("mv_dashdash", "/bin/mv -- src dst", files={"src": b"A\n"},
        err=MV_USAGE, rc=2)
    add("mv_permuted_flag", "/bin/mv src -f dst",
        files={"src": b"A\n"}, err=MV_NOTDIR, rc=1,
        xfail="options must precede operands; -f becomes a source operand")

    add("mv_basic", "/bin/mv src.txt dst.txt", files={"src.txt": b"abc\n"},
        expect={"src.txt": DEL, "dst.txt": b"abc\n"})
    add("mv_overwrite_same", "/bin/mv src dst",
        files={"src": b"new\n", "dst": b"old\n"},
        expect={"src": DEL, "dst": b"new\n"})
    add("mv_same_file", "/bin/mv f f", files={"f": b"hello\n"},
        err=mv_err("f", 0x50), rc=1)
    add("mv_missing_src", "/bin/mv nope dst",
        err=mv_err("nope", 0x46), rc=1)
    add("mv_missing_parent", "/bin/mv src nodir/dst",
        files={"src": b"A\n"}, err=mv_err("src", 0x46), rc=1)
    add("mv_bad_dest_trailing", "/bin/mv src nodir/",
        files={"src": b"A\n"}, err=mv_err("src", 0x46), rc=1)
    add("mv_dst_slash_file", "/bin/mv src d/f/",
        files={"src": b"S\n", "d/f": b"F\n"}, err=MV_NOTDIR, rc=1)
    add("mv_src_slash_file", "/bin/mv f/ dst",
        files={"f": b"F\n"}, err=MV_SRCNOTDIR, rc=1)

    add("mv_into_dir", "/bin/mv src d",
        files={"src": b"abc\n"}, dirs=["d"],
        expect={"src": DEL, "d": DIR, "d/src": b"abc\n"})
    add("mv_into_dir_slash", "/bin/mv src d/",
        files={"src": b"abc\n"}, dirs=["d"],
        expect={"src": DEL, "d": DIR, "d/src": b"abc\n"})
    add("mv_multi_dir", "/bin/mv a b d",
        files={"a": b"A\n", "b": b"B\n"}, dirs=["d"],
        expect={"a": DEL, "b": DEL, "d": DIR,
                "d/a": b"A\n", "d/b": b"B\n"})
    add("mv_multi_notdir_file", "/bin/mv a b notdir",
        files={"a": b"A\n", "b": b"B\n", "notdir": b"N\n"},
        err=MV_NOTDIR, rc=1)
    add("mv_multi_notdir_absent", "/bin/mv a b nodir",
        files={"a": b"A\n", "b": b"B\n"}, err=MV_NOTDIR, rc=1)
    add("mv_multi_partial", "/bin/mv good missing d",
        files={"good": b"G\n"}, dirs=["d"],
        err=mv_err("missing", 0x46), rc=1,
        expect={"good": DEL, "d": DIR, "d/good": b"G\n"})

    add("mv_cross_dir", "/bin/mv d1/src d2/dst",
        files={"d1/src": b"cross\n"}, dirs=["d2"],
        expect={"d1/src": DEL, "d1": DIR, "d2": DIR,
                "d2/dst": b"cross\n"})
    add("mv_cross_overwrite", "/bin/mv d1/src d2/dst",
        files={"d1/src": b"new\n", "d2/dst": b"old\n"},
        expect={"d1/src": DEL, "d1": DIR, "d2": DIR,
                "d2/dst": b"new\n"})
    add("mv_cross_trunc", "/bin/mv d1/src d2/dst",
        files={"d1/src": b"short\n", "d2/dst": b"X" * 5000},
        expect={"d1/src": DEL, "d1": DIR, "d2": DIR,
                "d2/dst": b"short\n"})
    add("mv_cross_large", "/bin/mv d1/big d2/moved",
        files={"d1/big": pat(5000)}, dirs=["d2"],
        expect={"d1/big": DEL, "d1": DIR, "d2": DIR,
                "d2/moved": pat(5000)})
    add("mv_cross_large20k", "/bin/mv d1/big d2/moved",
        files={"d1/big": pat(20000)}, dirs=["d2"],
        expect={"d1/big": DEL, "d1": DIR, "d2": DIR,
                "d2/moved": pat(20000)})
    add("mv_cross_empty", "/bin/mv d1/empty d2/moved",
        files={"d1/empty": b""}, dirs=["d2"],
        expect={"d1/empty": DEL, "d1": DIR, "d2": DIR, "d2/moved": b""})
    add("mv_file_dst_dir", "/bin/mv src d",
        files={"src": b"new\n"}, dirs=["d/src"],
        err=mv_err("src", 0x47), rc=1)

    add("mv_dir_rename", "/bin/mv sub sub2",
        files={"sub/a": b"A\n", "sub/deep/c": b"C\n"},
        expect={"sub": DEL, "sub2": DIR, "sub2/a": b"A\n",
                "sub2/deep": DIR, "sub2/deep/c": b"C\n"})
    add("mv_dir_into", "/bin/mv sub target",
        files={"sub/a": b"A\n"}, dirs=["target"],
        expect={"sub": DEL, "target": DIR, "target/sub": DIR,
                "target/sub/a": b"A\n"})
    add("mv_dir_into_nonempty", "/bin/mv sub target",
        files={"sub/a": b"A\n", "target/existing": b"E\n"},
        expect={"sub": DEL, "target": DIR, "target/existing": b"E\n",
                "target/sub": DIR, "target/sub/a": b"A\n"})
    add("mv_dir_cross", "/bin/mv d1/sub d2/sub",
        files={"d1/sub/a": b"A\n", "d1/sub/deep/c": b"C\n"}, dirs=["d2"],
        expect={"d1/sub": DEL, "d1": DIR, "d2": DIR, "d2/sub": DIR,
                "d2/sub/a": b"A\n", "d2/sub/deep": DIR,
                "d2/sub/deep/c": b"C\n"})
    add("mv_dir_cross_nonempty", "/bin/mv d1/sub d2/sub",
        files={"d1/sub/a": b"A\n", "d2/sub/existing": b"E\n"},
        expect={"d1/sub": DEL, "d1": DIR, "d2": DIR, "d2/sub": DIR,
                "d2/sub/existing": b"E\n", "d2/sub/sub": DIR,
                "d2/sub/sub/a": b"A\n"})
    add("mv_dir_cross_empty", "/bin/mv d1/sub d2/sub",
        files={"d1/sub/a": b"A\n"}, dirs=["d2/sub"],
        expect={"d1/sub": DEL, "d1": DIR, "d2": DIR, "d2/sub": DIR,
                "d2/sub/sub": DIR, "d2/sub/sub/a": b"A\n"})
    add("mv_dir_nonempty_refuse", "/bin/mv d1/sub d2",
        files={"d1/sub/a": b"A\n", "d2/sub/existing": b"E\n"},
        err=MV_NONEMPTY, rc=1)
    add("mv_dir_empty_merge", "/bin/mv d1/sub d2",
        files={"d1/sub/a": b"A\n"}, dirs=["d2/sub"],
        expect={"d1/sub": DEL, "d1": DIR, "d2": DIR, "d2/sub": DIR,
                "d2/sub/a": b"A\n"})
    add("mv_dir_file_refuse", "/bin/mv d1/sub d2",
        files={"d1/sub/a": b"A\n", "d2/sub": b"F\n"},
        err=MV_NOTDIR, rc=1)
    add("mv_dir_to_file", "/bin/mv d1/sub target",
        files={"d1/sub/a": b"A\n", "target": b"F\n"},
        err=MV_NOTDIR, rc=1)
    add("mv_dir_self_into", "/bin/mv sub sub/inner",
        files={"sub/a": b"A\n"}, err=MV_SELF, rc=1)
    add("mv_src_slash_dir", "/bin/mv sub/ target",
        files={"sub/a": b"A\n"}, dirs=["target"],
        expect={"sub": DEL, "target": DIR, "target/sub": DIR,
                "target/sub/a": b"A\n"})

    add("mv_r_depth8", "/bin/mv d1/sub d2",
        files={"d1/sub/a/b/c/d/e/f/g/h/file": b"deep\n"}, dirs=["d2"],
        expect={"d1/sub": DEL, "d1": DIR, "d2": DIR, "d2/sub": DIR,
                "d2/sub/a": DIR, "d2/sub/a/b": DIR,
                "d2/sub/a/b/c": DIR, "d2/sub/a/b/c/d": DIR,
                "d2/sub/a/b/c/d/e": DIR, "d2/sub/a/b/c/d/e/f": DIR,
                "d2/sub/a/b/c/d/e/f/g": DIR,
                "d2/sub/a/b/c/d/e/f/g/h": DIR,
                "d2/sub/a/b/c/d/e/f/g/h/file": b"deep\n"})
    depth9 = "d1/sub/a/b/c/d/e/f/g/h/i/file"
    d9exp = {"d1": DIR, "d1/sub": DIR, "d2": DIR, "d2/sub": DIR}
    cur = "d2/sub"
    for part in ("a", "b", "c", "d", "e", "f", "g", "h"):
        cur += "/" + part
        d9exp[cur] = DIR
    add("mv_r_depth9", "/bin/mv d1/sub d2",
        files={depth9: b"deep\n"}, dirs=["d2"],
        err=MV_DEEP, rc=1, expect=d9exp)

    d30, e10 = "D" * 30, "E" * 10
    add("mvrl", "/bin/mv d1/sub " + d30 + "/" + e10,
        files={"d1/sub/child.txt": b"child\n"},
        dirs=[d30, d30 + "/" + e10],
        err=mv_err("d1/sub", 0xE1), rc=1,
        expect={"d1": DIR, "d1/sub": DIR, "d1/sub/child.txt": b"child\n",
                d30: DIR, d30 + "/" + e10: DIR,
                d30 + "/" + e10 + "/sub": DIR})
    add("mv_arg79", "/bin/mv " + "q" * 79 + " dst",
        err=mv_err("q" * 79, 0xE1), rc=1)
    add("mv_arg80", "/bin/mv " + "q" * 80 + " dst",
        err=MV_PATHLONG, rc=1)

    add("mv_i_hi_y", "/bin/mv -i src dst < hy",
        files={"src": b"new\n", "dst": b"old\n", "hy": HY},
        err=MV_PROMPT, rc=0,
        expect={"src": DEL, "dst": b"new\n"})
    add("mv_i_hi_y_upper", "/bin/mv -i src dst < hy",
        files={"src": b"new\n", "dst": b"old\n", "hy": HYY},
        err=MV_PROMPT, rc=0,
        expect={"src": DEL, "dst": b"new\n"})
    add("mv_i_hi_n", "/bin/mv -i src dst < hn",
        files={"src": b"new\n", "dst": b"old\n", "hn": HN},
        err=MV_PROMPT, rc=0)
    add("mv_i_hi_y_no_nl", "/bin/mv -i src dst < hy",
        files={"src": b"new\n", "dst": b"old\n", "hy": b"\xf9"},
        err=MV_PROMPT, rc=0,
        expect={"src": DEL, "dst": b"new\n"})
    add("mv_i_low_y", "/bin/mv -i src dst < ly",
        files={"src": b"new\n", "dst": b"old\n", "ly": b"y\n"},
        err=MV_PROMPT, rc=0,
        xfail="only high-bit y/Y is accepted; 7-bit ASCII y from a file "
              "declines instead of proceeding per the man page")
    add("mv_i_new_hi_n", "/bin/mv -i src newdst < hn",
        files={"src": b"new\n", "hn": HN},
        expect={"src": DEL, "newdst": b"new\n"})
    add("mv_i_dir_hi_y", "/bin/mv -i src d < hy",
        files={"src": b"new\n", "d/src": b"old\n", "hy": HY},
        err=MV_PROMPT, rc=0,
        expect={"src": DEL, "d": DIR, "d/src": b"new\n"})
    add("mv_i_dir_hi_n", "/bin/mv -i src d < hn",
        files={"src": b"new\n", "d/src": b"old\n", "hn": HN},
        err=MV_PROMPT, rc=0)
    add("mv_i_cross_hi_y", "/bin/mv -i d1/src d2/dst < hy",
        files={"d1/src": b"new\n", "d2/dst": b"old\n", "hy": HY},
        err=MV_PROMPT, rc=0,
        expect={"d1/src": DEL, "d1": DIR, "d2": DIR,
                "d2/dst": b"new\n"})
    add("mv_i_cross_hi_n", "/bin/mv -i d1/src d2/dst < hn",
        files={"d1/src": b"new\n", "d2/dst": b"old\n", "hn": HN},
        err=MV_PROMPT, rc=0)
    add("mv_f_suppress", "/bin/mv -f src dst < hn",
        files={"src": b"new\n", "dst": b"old\n", "hn": HN},
        expect={"src": DEL, "dst": b"new\n"})
    add("mv_if", "/bin/mv -if src dst < hn",
        files={"src": b"new\n", "dst": b"old\n", "hn": HN},
        expect={"src": DEL, "dst": b"new\n"})
    add("mv_fi_hi_y", "/bin/mv -fi src dst < hy",
        files={"src": b"new\n", "dst": b"old\n", "hy": HY},
        err=MV_PROMPT, rc=0,
        expect={"src": DEL, "dst": b"new\n"})
    add("mv_fi_hi_n", "/bin/mv -fi src dst < hn",
        files={"src": b"new\n", "dst": b"old\n", "hn": HN},
        err=MV_PROMPT, rc=0)
    return c


def build_rm_cases():
    c = []

    def add(name, cmd, **kw):
        c.append(Case(name, cmd, **kw))

    add("rm_no_args", "/bin/rm", err=RM_USAGE, rc=2)
    add("rm_f_no_args", "/bin/rm -f", err=RM_USAGE, rc=2)
    add("rm_r_no_args", "/bin/rm -r", err=RM_USAGE, rc=2)
    add("rm_rf_no_args", "/bin/rm -rf", err=RM_USAGE, rc=2)
    add("rm_bad_opt", "/bin/rm -z f", files={"f": b"bye\n"},
        err=RM_USAGE, rc=2)
    add("rm_dashdash", "/bin/rm -- f", files={"f": b"bye\n"},
        expect={"f": DEL})
    add("rm_f_dashdash", "/bin/rm -f -- f", files={"f": b"bye\n"},
        expect={"f": DEL})
    add("rm_file", "/bin/rm f", files={"f": b"bye\n"},
        expect={"f": DEL})
    add("rm_file_slash", "/bin/rm f/", files={"f": b"bye\n"},
        expect={"f": DEL})
    add("rm_multi", "/bin/rm a b",
        files={"a": b"A\n", "b": b"B\n"},
        expect={"a": DEL, "b": DEL})
    add("rm_multi_partial", "/bin/rm nope f",
        files={"f": b"bye\n"}, err=rm_err("nope"), rc=1,
        expect={"f": DEL})
    add("rm_missing", "/bin/rm nope", err=rm_err("nope"), rc=1)
    add("rm_missing_f", "/bin/rm -f nope")
    add("rm_f_mixed", "/bin/rm -f nope f",
        files={"f": b"bye\n"}, expect={"f": DEL})
    add("rm_f_nonempty_dir", "/bin/rm -f sub",
        files={"sub/a": b"A\n"}, err=rm_isdir_err("sub"), rc=1)
    add("rm_dup", "/bin/rm f f", files={"f": b"bye\n"},
        err=rm_err("f"), rc=1, expect={"f": DEL})
    add("rm_dot", "/bin/rm .", files={"f": b"bye\n"},
        err=rm_isdir_err("."), rc=1)
    add("rm_empty_dir", "/bin/rm emptydir", dirs=["emptydir"],
        err=rm_isdir_err("emptydir"), rc=1)
    add("rm_nonempty_dir", "/bin/rm sub", files={"sub/a": b"A\n"},
        err=rm_isdir_err("sub"), rc=1)
    add("rm_r_tree", "/bin/rm -r sub",
        files={"sub/a": b"A\n", "sub/deep/c": b"C\n"},
        expect={"sub": DEL})
    add("rm_r_dir_slash", "/bin/rm -r sub/",
        files={"sub/a": b"A\n"}, expect={"sub": DEL})
    add("rm_r_file", "/bin/rm -r f", files={"f": b"bye\n"},
        expect={"f": DEL})
    add("rm_r_empty_dir", "/bin/rm -r sub", dirs=["sub"],
        expect={"sub": DEL})
    add("rm_r_missing", "/bin/rm -r nope", err=rm_err("nope"), rc=1)
    add("rm_rf_missing", "/bin/rm -rf nope")
    add("rm_r_multi_partial", "/bin/rm -r missing sub",
        files={"sub/a": b"A\n"}, err=rm_err("missing"), rc=1,
        expect={"sub": DEL})
    add("rm_r_depth8", "/bin/rm -r sub",
        files={"sub/a/b/c/d/e/f/g/h/file": b"deep\n"},
        expect={"sub": DEL})
    add("rm_r_depth9", "/bin/rm -r sub",
        files={"sub/a/b/c/d/e/f/g/h/i/file": b"deep\n"},
        err=rm_err("sub"), rc=1)
    q65 = "q" * 65
    add("rm_arg65", "/bin/rm " + q65, err=rm_err(q65), rc=1)

    add("rm_i_hi_y", "/bin/rm -i f < hy",
        files={"f": b"bye\n", "hy": HY},
        err=RM_PROMPT, rc=0, expect={"f": DEL})
    add("rm_i_hi_y_upper", "/bin/rm -i f < hy",
        files={"f": b"bye\n", "hy": HYY},
        err=RM_PROMPT, rc=0, expect={"f": DEL})
    add("rm_i_hi_n", "/bin/rm -i f < hn",
        files={"f": b"bye\n", "hn": HN},
        err=RM_PROMPT, rc=0)
    add("rm_i_hi_y_no_nl", "/bin/rm -i f < hy",
        files={"f": b"bye\n", "hy": b"\xf9"},
        err=RM_PROMPT, rc=0, expect={"f": DEL})
    add("rm_i_low_y", "/bin/rm -i f < ly",
        files={"f": b"bye\n", "ly": b"y\n"},
        err=RM_PROMPT, rc=0,
        xfail="only high-bit y/Y is accepted; 7-bit ASCII y from a file "
              "declines instead of proceeding per the man page")
    add("rm_i_multi_newlines", "/bin/rm -i a b < in",
        files={"a": b"A\n", "b": b"B\n", "in": b"\xf9\n\xf9\n"},
        err=RM_PROMPT + RM_PROMPT, rc=0,
        expect={"a": DEL},
        xfail="one raw byte is read per operand; the newline after the "
              "first y declines the second operand in rm -i a b")
    add("rm_i_multi_flat", "/bin/rm -i a b < in",
        files={"a": b"A\n", "b": b"B\n", "in": b"\xf9\xf9"},
        err=RM_PROMPT + RM_PROMPT, rc=0,
        expect={"a": DEL, "b": DEL})
    add("rm_i_multi_yn", "/bin/rm -i a b < in",
        files={"a": b"A\n", "b": b"B\n", "in": b"\xf9\xee"},
        err=RM_PROMPT + RM_PROMPT, rc=0, expect={"a": DEL})
    add("rm_i_missing", "/bin/rm -i nope < hy",
        files={"hy": HY},
        err=RM_PROMPT + rm_err("nope"), rc=1)
    add("rm_ri_hi_y", "/bin/rm -ri sub < hy",
        files={"sub/a": b"A\n", "sub/deep/c": b"C\n", "hy": HY},
        err=RM_PROMPT, rc=0, expect={"sub": DEL})
    add("rm_ri_hi_n", "/bin/rm -ri sub < hn",
        files={"sub/a": b"A\n", "hn": HN},
        err=RM_PROMPT, rc=0)
    add("rm_ir_hi_y", "/bin/rm -ir sub < hy",
        files={"sub/a": b"A\n", "hy": HY},
        err=RM_PROMPT, rc=0, expect={"sub": DEL})
    add("rm_if_hi_y", "/bin/rm -if f < hy",
        files={"f": b"bye\n", "hy": HY},
        err=RM_PROMPT, rc=0, expect={"f": DEL})
    add("rm_if_hi_n", "/bin/rm -if f < hn",
        files={"f": b"bye\n", "hn": HN},
        err=RM_PROMPT, rc=0)
    return c


def build_mkdir_cases():
    c = []

    def add(name, cmd, **kw):
        c.append(Case(name, cmd, **kw))

    add("mkdir_no_args", "/bin/mkdir", err=MKDIR_USAGE, rc=2)
    add("mkdir_p_no_args", "/bin/mkdir -p", err=MKDIR_USAGE, rc=2)
    add("mkdir_bad_opt", "/bin/mkdir -x foo", err=MKDIR_USAGE, rc=2)
    add("mkdir_pp", "/bin/mkdir -pp foo", expect={"foo": DIR})
    add("mkdir_dashdash", "/bin/mkdir -- foo", expect={"foo": DIR})
    add("mkdir_p_dashdash", "/bin/mkdir -p -- foo",
        expect={"foo": DIR})
    add("mkdir_dashdash_only", "/bin/mkdir --",
        err=MKDIR_USAGE, rc=2)
    add("mkdir_basic", "/bin/mkdir newdir", expect={"newdir": DIR})
    add("mkdir_multi", "/bin/mkdir d1 d2",
        expect={"d1": DIR, "d2": DIR})
    add("mkdir_existing", "/bin/mkdir existing", dirs=["existing"],
        err=mkdir_err("existing"), rc=1)
    add("mkdir_existing_file", "/bin/mkdir existingfile",
        files={"existingfile": b"F\n"},
        err=mkdir_err("existingfile"), rc=1)
    add("mkdir_multi_partial", "/bin/mkdir existing newone",
        dirs=["existing"], err=mkdir_err("existing"), rc=1,
        expect={"newone": DIR})
    add("mkdir_dup", "/bin/mkdir x x",
        err=mkdir_err("x"), rc=1, expect={"x": DIR})
    add("mkdir_p_nested", "/bin/mkdir -p a/b/c",
        expect={"a": DIR, "a/b": DIR, "a/b/c": DIR})
    add("mkdir_p_multi", "/bin/mkdir -p a/b/c d/e",
        expect={"a": DIR, "a/b": DIR, "a/b/c": DIR,
                "d": DIR, "d/e": DIR})
    add("mkdir_p_existing", "/bin/mkdir -p existing",
        dirs=["existing"])
    add("mkdir_p_existing_sub", "/bin/mkdir -p existing/sub",
        dirs=["existing"],
        expect={"existing": DIR, "existing/sub": DIR})
    add("mkdir_p_existing_slash", "/bin/mkdir -p existing/",
        dirs=["existing"])
    add("mkdir_existing_slash", "/bin/mkdir existing/",
        dirs=["existing"], err=mkdir_err("existing/"), rc=1)
    add("mkdir_p_existing_file", "/bin/mkdir -p existingfile",
        files={"existingfile": b"F\n"},
        err=mkdir_err("existingfile"), rc=1)
    add("mkdir_p_through_file", "/bin/mkdir -p existingfile/child",
        files={"existingfile": b"F\n"},
        err=mkdir_err("existingfile/child"), rc=1)
    add("mkdir_file_slash", "/bin/mkdir f/",
        files={"f": b"F\n"}, err=mkdir_err("f/"), rc=1)
    add("mkdir_trailing_slash", "/bin/mkdir newdir/",
        expect={"newdir": DIR})
    add("mkdir_p_trailing_nested", "/bin/mkdir -p a/b/",
        expect={"a": DIR, "a/b": DIR})
    add("mkdir_abs", "/bin/mkdir " + CASEBASE + "/mkdir_abs/newabs",
        expect={"newabs": DIR})
    add("mkdir_abs_nested_p",
        "/bin/mkdir -p " + CASEBASE + "/mkdir_abs_nested_p/a/b",
        expect={"a": DIR, "a/b": DIR})
    q65 = "n" * 65
    add("mkdir_longpath", "/bin/mkdir " + q65,
        err=mkdir_err(q65), rc=1)
    return c


STAGES = (
    ("cp", build_cp_cases),
    ("mv", build_mv_cases),
    ("rm", build_rm_cases),
    ("mkdir", build_mkdir_cases),
)


def run(cmd, cwd=None, env=None, timeout=300):
    try:
        p = subprocess.run([str(c) for c in cmd],
                           cwd=None if cwd is None else str(cwd),
                           env=env, capture_output=True, timeout=timeout)
    except subprocess.TimeoutExpired:
        raise RuntimeError("command timed out: %s" %
                           " ".join(map(str, cmd)))
    return p


def check(p, what):
    if p.returncode != 0:
        tail = (p.stderr + p.stdout)[-3000:].decode("utf-8", "replace")
        raise RuntimeError("%s failed (rc %d): %s\n%s" % (
            what, p.returncode, " ".join(map(str, p.args)), tail))
    return p


def find_card():
    for var in ("A2_3053_HDV", "A2_WORKSTATION_HDV"):
        val = os.environ.get(var)
        if val:
            p = Path(val)
            if not p.is_file() or p.stat().st_size == 0:
                raise RuntimeError("%s is not a non-empty file: %s" %
                                   (var, p))
            return p.resolve()
    for p in CARD_CANDIDATES:
        if p.is_file() and p.stat().st_size > 0:
            return p.resolve()
    return None


def ensure_a2minix():
    exe = ROOT / "build" / "tools" / "a2minix"
    if os.access(str(exe), os.X_OK):
        return exe
    env = os.environ.copy()
    env.setdefault("PYTHONDONTWRITEBYTECODE", "1")
    env.setdefault("GOFLAGS", "-buildvcs=false")
    env.setdefault("GOCACHE", str(ROOT / "build" / "gocache"))
    env.setdefault("GOPATH", str(ROOT / "build" / "gopath"))
    env.setdefault("GOTMPDIR", str(ROOT / "build" / "gotmp"))
    for key in ("GOCACHE", "GOPATH", "GOTMPDIR"):
        Path(env[key]).mkdir(parents=True, exist_ok=True)
    (ROOT / "build" / "tools").mkdir(parents=True, exist_ok=True)
    check(run(["go", "build", "-o", str(exe), "./cmd/a2minix"],
              cwd=ROOT, env=env, timeout=600), "build a2minix")
    if not os.access(str(exe), os.X_OK):
        raise RuntimeError("a2minix build produced no executable")
    return exe


def mos_toolchain():
    tc = ROOT / "toolchains" / ".install"
    mos = tc / "llvm-mos-repaired" / "bin" / "mos-common-clang"
    if not os.access(str(mos), os.X_OK):
        check(run(["bash", "-c",
                   '. "$1/scripts/lib/stage-preflight.sh"; '
                   'stage_preflight_link_toolchain "$1"', "_", str(ROOT)],
                  cwd=ROOT, timeout=300), "stage toolchain")
    if not os.access(str(mos), os.X_OK):
        raise RuntimeError("missing pinned toolchain executable: %s" % mos)
    return mos


def card_stat(a2m, card, guest):
    r = run([a2m, "stat", card, guest], timeout=30)
    if r.returncode != 0:
        return None
    return r.stdout.decode("utf-8", "replace")


def load_card_binaries(a2m, card):
    print("binaries: HDV %s (staged workstation card)" % card)
    raw = card.read_bytes()
    print("ok   card     %s %d B sha256 %s" % (
        card, len(raw), hashlib.sha256(raw).hexdigest()))
    out = {}
    for tool in ("cp", "mv", "rm", "mkdir"):
        p = run([a2m, "cat", card, "/bin/" + tool], timeout=60)
        if p.returncode != 0 or not p.stdout:
            raise RuntimeError("cannot extract non-empty /bin/%s from %s" %
                               (tool, card))
        st = card_stat(a2m, card, "/bin/" + tool)
        if st is None or "aux: $0800" not in st:
            raise RuntimeError("unexpected card stat for /bin/%s" % tool)
        data = p.stdout
        out[tool] = data
        print("ok   shipped  /bin/%-6s %6d B sha256 %s" % (
            tool, len(data), hashlib.sha256(data).hexdigest()))
    base = ROOT / "third_party" / "src" / "maux-patched" / "build"
    for tool in ("cp", "mv", "rm", "mkdir"):
        built = base / (tool + ".bin")
        if built.is_file() and built.read_bytes() != out[tool]:
            raise RuntimeError("card /bin/%s differs from %s "
                               "(card/binary provenance drift)" %
                               (tool, built))
    return out


def all_case_tables():
    tables = {}
    seen = set()
    for stage, fn in STAGES:
        cases = fn()
        names = [c.name for c in cases]
        if len(set(names)) != len(names):
            dup = sorted(n for n in set(names) if names.count(n) > 1)
            raise RuntimeError("duplicate case names in %s: %s" %
                               (stage, dup))
        for n in names:
            if n in seen:
                raise RuntimeError("case name reused across stages: %s" % n)
            seen.add(n)
        tables[stage] = cases
    return tables


def build_fixture_host(work, stage, cases):
    root = work / ("fixtures-" + stage)
    case_root = root / "c"
    case_root.mkdir(parents=True)
    (root / "o").mkdir(parents=True)
    old = os.umask(0o022)
    try:
        for c in cases:
            cd = case_root / c.name
            cd.mkdir(parents=True, exist_ok=True)
            for d in c.dirs:
                (cd / d).mkdir(parents=True, exist_ok=True)
            for rel, (data, mode) in c.files.items():
                p = cd / rel
                p.parent.mkdir(parents=True, exist_ok=True)
                p.write_bytes(data)
                os.chmod(p, mode)
        for base, dirs, files in os.walk(root):
            os.chmod(base, 0o755)
    finally:
        os.umask(old)
    return root


def minix_free_inodes(card):
    with open(str(card), "rb") as f:
        sb = f.read(1024 + 28)[1024:]
        if len(sb) < 24:
            raise RuntimeError("short Minix superblock: %s" % card)
        ninodes = int.from_bytes(sb[0:2], "little")
        imap_blocks = int.from_bytes(sb[4:6], "little")
        magic = int.from_bytes(sb[16:18], "little")
        if magic != 0x2478:
            raise RuntimeError("bad Minix v2 magic in %s" % card)
        f.seek(2048)
        imap = f.read(imap_blocks * 1024)
    used = 0
    for ino in range(1, ninodes + 1):
        if (imap[ino // 8] >> (ino % 8)) & 1:
            used += 1
    return ninodes - used


def stage_fixtures(a2m, card, template, work, stage, cases):
    host = build_fixture_host(work, stage, cases)
    shutil.copyfile(str(card), str(template))
    p = run([a2m, "populate", str(template), str(host), "--dest", PREFIX,
             "--replace", "--exec-aux", "0x0800"], timeout=240)
    check(p, "populate %s fixture tree" % stage)
    if card_stat(a2m, template, OUTDIR) is None:
        raise RuntimeError("staged guest output directory missing: %s" %
                           OUTDIR)
    for probe in (cases[0].name, cases[-1].name):
        if card_stat(a2m, template, CASEBASE + "/" + probe) is None:
            raise RuntimeError("staged %s fixture dir missing: %s" %
                               (stage, probe))
    free = minix_free_inodes(template)
    if free < 100:
        raise RuntimeError("%s fixture template leaves only %d free inodes; "
                           "split cases so runtime output/copy inodes fit" %
                           (stage, free))

def compile_sim(work, mos):
    vr = ROOT / "tools" / "vendor" / "vrEmu6502" / "src"
    for p in (vr / "vrEmu6502.c", vr / "vrEmu6502.h",
              ROOT / "os" / "maux" / "a2boot" / "test" / "sim.c",
              ROOT / "os" / "maux" / "direct" / "test" / "sp.S",
              ROOT / "os" / "maux" / "direct" / "test" / "sp.ld"):
        if not p.is_file():
            raise RuntimeError("missing direct-boot sim source: %s" % p)
    gcc = shutil.which("gcc")
    if not gcc:
        raise RuntimeError("gcc is required to build the direct-boot sim")
    sim = work / "sim"
    sp = work / "sp.bin"
    check(run([gcc, "-std=gnu99", "-O2", "-DVR_EMU_6502_STATIC",
               "-I", str(vr), "-o", str(sim),
               str(ROOT / "os" / "maux" / "a2boot" / "test" / "sim.c"),
               str(vr / "vrEmu6502.c")], timeout=180), "compile sim")
    check(run([str(mos), "-mcpu=mos65c02", "-nostdlib", "-T",
               str(ROOT / "os" / "maux" / "direct" / "test" / "sp.ld"),
               "-o", str(sp),
               str(ROOT / "os" / "maux" / "direct" / "test" / "sp.S")],
              timeout=120), "compile sp.bin")
    return sim, sp


def put_bytes(a2m, card, host_work, guest_path, data, mode="0644"):
    tag = hashlib.sha256(guest_path.encode("ascii") + b"|" +
                         data).hexdigest()[:16]
    host = host_work / ("stage-%s.bin" % tag)
    host.write_bytes(data)
    p = run([a2m, "put", card, host, guest_path, "--mode", mode],
            timeout=60)
    check(p, "put %s" % guest_path)
    got = check(run([a2m, "cat", card, guest_path], timeout=60),
                "read-back %s" % guest_path).stdout
    if got != data:
        raise RuntimeError("staged %s drifted (%d B != %d B)" %
                           (guest_path, len(got), len(data)))


def read_export_file(path):
    if not path.is_file():
        return None
    return path.read_bytes()


def read_tree(path):
    if not path.is_dir():
        return None, None
    dirs = set()
    files = {}
    for base, dnames, fnames in os.walk(path):
        dnames.sort()
        fnames.sort()
        relbase = Path(base).relative_to(path)
        if str(relbase) != ".":
            dirs.add(relbase.as_posix())
        for f in fnames:
            p = Path(base) / f
            rel = p.relative_to(path).as_posix()
            files[rel] = (p.stat().st_mode & 0o777, p.read_bytes())
    return dirs, files


def validate_case(case, out, errb, rc, adirs, afiles, tree_missing=False):
    edirs, efiles = expected_tree(case)
    if tree_missing:
        return False, "missing case directory in exported card", False
    ok = (out == case.out and errb == case.err and rc == case.rc
          and adirs == edirs and afiles == efiles)
    if ok:
        if case.xfail:
            return True, "XFAIL %s" % case.xfail, True
        return True, "out %d B err %d B rc %d tree %d dirs %d files" % (
            len(out), len(errb), rc, len(adirs), len(afiles)), False
    parts = []
    if out != case.out:
        parts.append("out got=%r want=%r" % (out[:160], case.out[:160]))
    if errb != case.err:
        parts.append("err got=%r want=%r" % (errb[:200], case.err[:200]))
    if rc != case.rc:
        parts.append("rc got=%d want=%d" % (rc, case.rc))
    if adirs != edirs:
        miss = sorted(edirs - adirs)[:6]
        extra = sorted(adirs - edirs)[:6]
        parts.append("dirs missing=%r extra=%r" % (miss, extra))
    if afiles != efiles:
        keys = sorted(set(afiles) | set(efiles))
        diffs = []
        for k in keys:
            if afiles.get(k) != efiles.get(k):
                if k not in afiles:
                    diffs.append("%s:missing" % k)
                elif k not in efiles:
                    diffs.append("%s:extra" % k)
                else:
                    am, ad = afiles[k]
                    em, ed = efiles[k]
                    if am != em:
                        diffs.append("%s:mode %o!=%o" % (k, am, em))
                    if ad != ed:
                        diffs.append("%s:data %d/%d B sha %s/%s" % (
                            k, len(ad), len(ed),
                            hashlib.sha256(ad).hexdigest()[:10],
                            hashlib.sha256(ed).hexdigest()[:10]))
                if len(diffs) >= 8:
                    break
        parts.append("files %s" % ", ".join(diffs))
    return False, "mismatch: " + "; ".join(parts), False


def run_stage(stage, cases, a2m, sim, sp, template, work):
    print("== stage %s: %d cases ==" % (stage, len(cases)))
    card = work / ("%s.hdv" % stage)
    shutil.copyfile(str(template), str(card))
    chunks = []
    cur = []
    for idx, c in enumerate(cases):
        if idx >= 256:
            raise RuntimeError("too many cases for two-hex output base")
        base = "%02x" % idx
        block = [
            "cd " + CASEBASE + "/" + c.name,
            "%s > %s/%s 2> %s/%s.e" % (c.cmd, OUTDIR, base, OUTDIR, base),
            "echo $? > %s/%s.r" % (OUTDIR, base),
        ]
        for line in block:
            if len(line.encode("ascii")) > 254:
                raise RuntimeError("msh line exceeds 254 B: %r (%d)" %
                                   (line, len(line.encode("ascii"))))
        if cur and len(("\n".join(cur + block) + "\n").encode("ascii")) > 1800:
            chunks.append(cur)
            cur = list(block)
        else:
            cur += block
    if cur:
        chunks.append(cur)
    chunk_paths = []
    for i, clines in enumerate(chunks):
        data = ("\n".join(clines) + "\n").encode("ascii")
        if len(data) > 2200:
            raise RuntimeError("%s chunk %d exceeds 2200 B" % (stage, i))
        guest = "%s/%s-p%d.msh" % (PREFIX, stage, i)
        put_bytes(a2m, card, work, guest, data, "0755")
        chunk_paths.append(guest)
    driver = ("\n".join("msh " + p for p in chunk_paths) +
              "\nsync\n").encode("ascii")
    if len(driver) > 3000:
        raise RuntimeError("%s driver exceeds 3000 B" % stage)
    driver_guest = "%s/%s-driver.msh" % (PREFIX, stage)
    put_bytes(a2m, card, work, driver_guest, driver, "0755")
    boot = work / ("%s.boot" % stage)
    boot.write_bytes(card.read_bytes()[:512])
    saved = work / ("%s-after.hdv" % stage)
    if saved.exists():
        saved.unlink()
    marker = "A3053%sDONE" % stage.upper()
    typed = 'msh %s; echo A3053""%sDONE\\r' % (driver_guest, stage.upper())
    try:
        p = run([str(sim), str(boot), str(sp), str(card),
                 "--mockingboard", "--settle", "12000000",
                 "--max", "4000000000", "--save", str(saved),
                 "--on", "a2e0$", typed, "--until", marker], timeout=300)
    except RuntimeError as e:
        raise RuntimeError("sim %s: %s" % (stage, e))
    if p.returncode != 0:
        raise RuntimeError("sim %s exited %d: %s" % (
            stage, p.returncode,
            (p.stdout + p.stderr)[-2000:].decode("utf-8", "replace")))
    if marker.encode("ascii") not in p.stdout:
        tail = p.stdout[-2000:].decode("utf-8", "replace")
        raise RuntimeError("sim %s did not reach marker %s (possible hang "
                           "or guest crash):\n%s" % (stage, marker, tail))
    if not saved.is_file():
        raise RuntimeError("sim %s produced no saved card" % stage)
    exp = work / ("export-" + stage)
    if exp.exists():
        shutil.rmtree(exp)
    exp.mkdir()
    check(run([str(a2m), "export", str(saved), str(exp)], timeout=180),
          "export %s" % stage)
    exp_prefix = exp / "root" / "a3053"
    passed = xfails = failed = 0
    for idx, c in enumerate(cases):
        base = "%02x" % idx
        outp = read_export_file(exp_prefix / "o" / base)
        errp = read_export_file(exp_prefix / "o" / (base + ".e"))
        rcp = read_export_file(exp_prefix / "o" / (base + ".r"))
        if outp is None or errp is None or rcp is None:
            print("FAIL [%s] %-24s missing guest output file(s)" %
                  (stage, c.name))
            failed += 1
            continue
        try:
            rctxt = bytes(b & 0x7f for b in rcp).replace(
                b"\r", b"").replace(b"\n", b"").strip()
            if not re.fullmatch(rb"-?[0-9]+", rctxt):
                raise ValueError("non-numeric rc %r" % rctxt)
            rc = int(rctxt)
        except ValueError as e:
            print("FAIL [%s] %-24s bad rc file: %s" %
                  (stage, c.name, e))
            failed += 1
            continue
        adirs, afiles = read_tree(exp_prefix / "c" / c.name)
        ok, msg, xfp = validate_case(c, outp, errp, rc, adirs, afiles,
                                     tree_missing=(adirs is None))
        if ok:
            if xfp:
                xfails += 1
                print("XFAIL [%s] %-24s %s" % (stage, c.name, msg))
            else:
                passed += 1
                print("ok   [%s] %-24s %s" % (stage, c.name, msg))
        else:
            failed += 1
            print("FAIL [%s] %-24s %s" % (stage, c.name, msg))
    print("stage %-5s: %d cases, %d strict PASS, %d pinned XFAIL, %d failed"
          % (stage, len(cases), passed, xfails, failed))
    return len(cases), passed, xfails, failed


def cardless_check():
    required = [
        ROOT / "third_party" / "src" / "maux-patched" / "src" / "bin"
        / "cp.s",
        ROOT / "third_party" / "src" / "maux-patched" / "src" / "bin"
        / "cpdir.s",
        ROOT / "third_party" / "src" / "maux-patched" / "src" / "bin"
        / "cpcopyd.s",
        ROOT / "third_party" / "src" / "maux-patched" / "src" / "bin"
        / "mv.s",
        ROOT / "third_party" / "src" / "maux-patched" / "src" / "bin"
        / "mvtop.s",
        ROOT / "third_party" / "src" / "maux-patched" / "src" / "bin"
        / "mvcopy.s",
        ROOT / "third_party" / "src" / "maux-patched" / "src" / "bin"
        / "rm.s",
        ROOT / "third_party" / "src" / "maux-patched" / "src" / "bin"
        / "mkdir.s",
        ROOT / "third_party" / "src" / "maux-patched" / "src" / "liba"
        / "cptree.s",
        ROOT / "third_party" / "src" / "maux-patched" / "docs" / "man"
        / "cp.1",
        ROOT / "third_party" / "src" / "maux-patched" / "docs" / "man"
        / "mv.1",
        ROOT / "third_party" / "src" / "maux-patched" / "docs" / "man"
        / "rm.1",
        ROOT / "third_party" / "src" / "maux-patched" / "docs" / "man"
        / "mkdir.1",
        ROOT / "scripts" / "test-a2-cp-mv-rm-mkdir-sim.py",
        ROOT / "scripts" / "test-host-scripts.sh",
    ]
    for p in required:
        if not p.is_file():
            raise RuntimeError("tracked file missing: %s" % p)
    host = (ROOT / "scripts" / "test-host-scripts.sh").read_text()
    if "test-a2-cp-mv-rm-mkdir-sim.py" not in host:
        raise RuntimeError("test-host-scripts.sh does not wire test-a2-cp-mv-rm-mkdir-sim.py")
    tables = all_case_tables()
    mins = {"cp": 40, "mv": 40, "rm": 30, "mkdir": 20}
    total_xfail = 0
    total_cases = 0
    for stage, fn in STAGES:
        cases = tables[stage]
        if len(cases) < mins[stage]:
            raise RuntimeError("case table %s unexpectedly small (%d)" %
                               (stage, len(cases)))
        total_cases += len(cases)
        for c in cases:
            expected_tree(c)
            if c.xfail:
                total_xfail += 1
    if total_xfail < 5:
        raise RuntimeError("pinned gap table unexpectedly small (%d)" %
                           total_xfail)
    print("note: staged workstation card absent (set A2_3053_HDV or build "
          "build/disks/maux-direct-workstation.hdv); skipped the 65C02 "
          "binary sim stage")
    print("ok   host     tracked suite/wiring/source contracts present; "
          "case tables valid (%d cases, %d pinned XFAIL)" %
          (total_cases, total_xfail))
    print("A2-3053: cardless structural checks PASS (0 binary cases; "
          "direct-boot sim stage requires the staged card)")
    return 0


def main():
    card = find_card()
    if card is None:
        try:
            return cardless_check()
        except (RuntimeError, ValueError) as e:
            print("A2-3053 setup failure: %s" % e, file=sys.stderr)
            return 2
    try:
        print("== A2-3053 shipped 65C02 cp/mv/rm/mkdir sim suite ==")
        mos = mos_toolchain()
        a2m = ensure_a2minix()
        tables = all_case_tables()
        with tempfile.TemporaryDirectory(prefix="a2-3053-suite.") as td:
            work = Path(td)
            load_card_binaries(a2m, card)
            sim, sp = compile_sim(work, mos)
            totals = {}
            grand = [0, 0, 0, 0]
            for stage, fn in STAGES:
                cases = tables[stage]
                template = work / ("template-%s.hdv" % stage)
                stage_fixtures(a2m, card, template, work, stage, cases)
                n, p, x, f = run_stage(stage, cases, a2m, sim, sp,
                                       template, work)
                totals[stage] = (n, p, x, f)
                grand = [grand[0] + n, grand[1] + p, grand[2] + x,
                         grand[3] + f]
            n, p, x, f = grand
            print("A2-3053: %d/%d cases pass (%d strict contract PASS, "
                  "%d pinned XFAIL)" % (n - f, n, p, x))
            print("A2-3053: %d cases checked: %s (0 MAME boots)" % (
                n, ", ".join("%s %d/%d" % (
                    st, totals[st][0] - totals[st][3], totals[st][0])
                    for st, _ in STAGES)))
            if f:
                print("A2-3053: FAIL %d case(s) did not match shipped "
                      "oracles" % f)
                return 1
            print("A2-3053: PASS")
            return 0
    except (RuntimeError, ValueError) as e:
        print("A2-3053 setup failure: %s" % e, file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
