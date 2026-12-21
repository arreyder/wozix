#!/usr/bin/env python3
"""A2-3121: shipped-65C02 /bin/tar option/contract suite.

Runs the ACTUAL 65C02 `tar` binary extracted from the shipped workstation
card (build/disks/maux-direct-workstation.hdv, /bin) in the real direct-boot
os/maux/a2boot/test/sim.c (vrEmu6502 + sp.S) kernel simulator.  The guest msh
matrix exercises the tool through the real kernel VFS, pipes, redirections
and binary stdin/stdout over a disposable copy of the same card:

  * create/list/extract round-trips: 0/1/511/512/513/8192-byte files, binary
    and NUL bytes, nested directories, empty directories, file modes,
    overwrite truncation, nested extraction parent creation;
  * option parsing: -h/--help rc 0 vs usage rc 1, dashed and historical
    dashless clusters, attached -f/-C arguments, -- operand terminator,
    unknown options, missing -f/-C arguments, repeated/last-wins flags,
    -v verbose create/list/extract output;
  * archives: ustar header bytes, checksums, prefix names, type '5' dirs,
    type '0'/NUL files, unsupported type '1' skip, leading-slash listing vs
    stripped extraction, member selection and prefix matching, bad header
    checksum, short header, truncated payload (no silent truncation);
  * stdin/stdout/pipe paths: -f -, no -f implicit stdin/stdout, cat/pipe
    extraction and listing, binary stream byte counts, | wc -l/-c;
  * error paths: missing sources (with archive still receiving other members
    and the two-block trailer), missing/dir/read-only archives, bad -C,
    path-too-long, empty create refusal, extraction open failures (EISDIR,
    ENOTDIR), exit codes and exact stderr diagnostics.

Expected static bytes/status come from independent Python models of the
shipped LLVM-MOS apps/maux/tar.c contract.  No host GNU tar is executed or
mocked; 0 MAME boots.  Missing card/a2minix/sim compiler/binaries or
provenance drift FAIL (never SKIP).  `/bin/gzip`, `/bin/zcat` and
`/bin/compress` are not shipped on this card (maux documents compress/zcat
as not provided and the card /bin has no gzip); the suite records their
absence explicitly and fails closed if a future card starts shipping one
without a shipped oracle.
"""
import hashlib
import os
import re
import shutil
import subprocess
import sys
import tempfile
from dataclasses import dataclass
from pathlib import Path
from typing import Optional

ROOT = Path(__file__).resolve().parents[2]
TOOLS = ("tar",)
ABSENT = ("gzip", "zcat", "compress", "gunzip", "uncompress")
CALLERS = ("cat", "cmp", "echo", "true", "sync", "wc")
CARD = Path(os.environ.get(
    "A2_3121_HDV", str(ROOT / "build" / "disks" / "maux-direct-workstation.hdv")))
A2MINIX = Path(os.environ.get(
    "A2_3121_A2MINIX", str(ROOT / "build" / "tools" / "a2minix")))
RUNROOT = "/root/a3121"
FX = RUNROOT + "/fx"
ARC = RUNROOT + "/arc"
PA = RUNROOT + "/pa"

USAGE = b"usage: tar -c|-x|-t [-v] [-f file] [-C dir] [path...]\n"
E_NOOP = b"tar: must specify one of -c, -x, -t\n"
E_EMPTY = b"tar: refusing to create empty archive\n"
E_BADSUM = b"tar: bad header checksum\n"
E_SHORT = b"tar: short read\n"
E_UNEVEOF = b"tar: unexpected EOF\n"


def fail(msg):
    raise RuntimeError(msg)


def guest_norm(raw):
    """Guest maux text bytes -> plain ASCII LF lines for model comparison."""
    out = bytearray()
    for b in raw:
        c = b & 0x7F
        out.append(0x0A if c == 0x0D else c)
    return bytes(out)


def sh_quote(s):
    if s == "":
        return "''"
    if re.fullmatch(r"[A-Za-z0-9_./:=+,-]+", s):
        return s
    return "'" + s.replace("'", "'\\''") + "'"


def run_cmd(cmd, *, cwd=None, env=None, timeout=300, allow_fail=False):
    r = subprocess.run([str(x) for x in cmd], cwd=None if cwd is None else str(cwd),
                       env=env, capture_output=True, timeout=timeout)
    if r.returncode != 0 and not allow_fail:
        tail = (r.stderr + r.stdout)[-2400:].decode("utf-8", "replace")
        raise RuntimeError("command failed (%d): %s\n%s" % (
            r.returncode, " ".join(str(x) for x in cmd), tail))
    return r


def build_env():
    env = os.environ.copy()
    env.setdefault("PYTHONDONTWRITEBYTECODE", "1")
    env.setdefault("GOFLAGS", "-buildvcs=false")
    env.setdefault("GOCACHE", str(ROOT / "build" / "gocache"))
    env.setdefault("GOPATH", str(ROOT / "build" / "gopath"))
    return env


def ensure_a2minix():
    if os.access(str(A2MINIX), os.X_OK):
        return A2MINIX
    exe = ROOT / "build" / "tools" / "a2minix"
    if os.access(str(exe), os.X_OK):
        return exe
    run_cmd(["go", "build", "-o", str(exe), "./cmd/a2minix"],
            cwd=ROOT, env=build_env(), timeout=300)
    if not os.access(str(exe), os.X_OK):
        fail("a2minix build did not produce %s" % exe)
    return exe


# ------------------------------------------------------------ ustar model --
def oct_put(hdr, off, width, val):
    """tar.c put_oct: width includes the trailing NUL."""
    hdr[off + width - 1] = 0
    for i in range(off + width - 2, off - 1, -1):
        hdr[i] = ord("0") + (val & 7)
        val >>= 3


def make_header(name, typ="0", size=0, mode=0o644, prefix=None):
    """Independent model of tar.c fill_header()."""
    hdr = bytearray(512)
    nb = name.encode("latin-1")
    if len(nb) >= 100:
        fail("model header name too long: %r" % name)
    hdr[:len(nb)] = nb
    oct_put(hdr, 100, 8, mode & 0o777)
    oct_put(hdr, 108, 8, 0)
    oct_put(hdr, 116, 8, 0)
    oct_put(hdr, 124, 12, size)
    oct_put(hdr, 136, 12, 0)
    hdr[148:156] = b" " * 8
    hdr[156] = ord(typ)
    hdr[257:263] = b"ustar\x00"
    hdr[263] = ord("0")
    hdr[264] = ord("0")
    hdr[265:269] = b"root"
    hdr[297:301] = b"root"
    if prefix is not None:
        pb = prefix.encode("latin-1")
        if len(pb) >= 155:
            fail("model prefix too long: %r" % prefix)
        hdr[345:345 + len(pb)] = pb
    chk = sum(hdr)
    oct_put(hdr, 148, 7, chk)
    hdr[155] = ord(" ")
    return bytes(hdr)


@dataclass
class TEntry:
    name: str                 # bytes stored in the 100-byte name field
    data: bytes = b""
    typ: str = "0"
    mode: int = 0o644
    prefix: Optional[str] = None
    size: Optional[int] = None
    mutate: Optional[str] = None   # only "badsum" for a corrupted header

    @property
    def hdr_size(self):
        return len(self.data) if self.size is None else self.size

    @property
    def display(self):
        if self.prefix is not None:
            return self.prefix + "/" + self.name
        return self.name

    def header(self):
        h = bytearray(make_header(self.name, self.typ, self.hdr_size,
                                  self.mode, self.prefix))
        if self.mutate == "badsum":
            h[0] = ord("b") if h[0] == ord("a") else ord("a")
        return bytes(h)


def tar_pad(data):
    return data + b"\x00" * ((512 - (len(data) % 512)) % 512)


def make_archive(entries, trailer=True):
    out = bytearray()
    for e in entries:
        out.extend(e.header())
        out.extend(tar_pad(e.data))
    if trailer:
        out.extend(b"\x00" * 1024)
    return bytes(out)


def listing_model(entries, verbose=False):
    out = bytearray()
    for e in entries:
        if verbose:
            ch = "d" if e.typ == "5" else "-"
            line = "%s%04o %8d %s\n" % (ch, e.mode & 0o777, e.hdr_size,
                                        e.display)
        else:
            line = e.display + "\n"
        out.extend(line.encode("latin-1"))
    return bytes(out)


def extract_verbose(entries, want=()):
    out = bytearray()
    for e in entries:
        if member_wanted(e.display, want):
            dest = e.display.lstrip("/")
            out.extend((dest + "\n").encode("latin-1"))
    return bytes(out)


def member_wanted(name, want):
    if not want:
        return True
    for w in want:
        if name == w:
            return True
        if name.startswith(w + "/"):
            return True
    return False


# --------------------------------------------------------------- fixtures --
def pat(n, seed):
    return bytes(((i * seed + (i >> 3) * 17 + 0x5A) & 0xFF) for i in range(n))


FIX = {
    "z0": b"",
    "a1": b"A",
    "a10": b"TEN",
    "t511": pat(511, 7),
    "t512": pat(512, 11),
    "t513": pat(513, 13),
    "big": pat(8192, 29),
    "bin": b"AB\x00\x8d\xffCD\x00",
    "exec": b"#!/bin/sh\r\n",
    "txt": b"line1\rline2\r",
    "-dash": b"DASH",
    "sp ace": b"SP",
}
FIX_MODES = {
    "z0": 0o644, "a1": 0o644, "a10": 0o644,
    "t511": 0o644, "t512": 0o644, "t513": 0o644, "big": 0o644,
    "bin": 0o644, "exec": 0o755, "txt": 0o644,
    "-dash": 0o644, "sp ace": 0o644,
}
NESTED = {
    "d1/n1": b"nested-one\n",
    "d1/d2/n2": b"nested-two\n",
    "d1/d2/d3/n3": b"nested-three\n",
}
ROUND_NAMES = ("z0", "a1", "t511", "t512", "t513", "big", "bin", "exec", "txt")


def fx_entry(name):
    return TEntry(name, FIX[name], "0", FIX_MODES[name])


ROUND_ENTRIES = [fx_entry(n) for n in ROUND_NAMES]
V_ENTRIES = [fx_entry("a1"), fx_entry("exec")]
ONE_ENTRIES = [fx_entry("a1")]
SPACE_ENTRIES = [fx_entry("sp ace")]
DASH_ENTRIES = [fx_entry("-dash")]
MIXERR_ENTRIES = [fx_entry("a1"), fx_entry("a10")]
EEMPTY_ENTRIES = [TEntry("eempty/", b"", "5", 0o755)]

TREE_ENTRIES = [
    TEntry("d1/", b"", "5", 0o755),
    TEntry("d1/n1", b"one", "0", 0o644),
    TEntry("d10/", b"", "5", 0o755),
    TEntry("d10/f", b"ten", "0", 0o644),
    TEntry("a1", b"A", "0", 0o644),
    TEntry("a10", b"TEN", "0", 0o644),
]
OVER_ENTRIES = [TEntry("old.txt", b"new\r", "0", 0o644)]
NESTED_ENTRIES = [TEntry("sub/deep/file", b"NEST", "0", 0o644)]
DIRS_ENTRIES = [
    TEntry("dd/", b"", "5", 0o755),
    TEntry("dd/sub", b"subdata", "0", 0o644),
    TEntry("slashdir/", b"", "0", 0o755),
]
PREFIX_ENTRIES = [TEntry("leaf", b"abc", "0", 0o644, prefix="pfx")]
TYPES_ENTRIES = [
    TEntry("link", b"LNK", "1", 0o777),
    TEntry("real", b"abc", "0", 0o644),
    TEntry("nulltype", b"hi", "\x00", 0o600),
]
ABS_ENTRIES = [TEntry("/absfile", b"ABS", "0", 0o644)]
CONFLICT_ENTRIES = [TEntry("c1", b"X", "0", 0o644)]
CONFLICT2_ENTRIES = [TEntry("c1/sub", b"Y", "0", 0o644)]
BARE_ENTRIES = [TEntry("bare", b"Z", "0", 0o644)]

# Host-generated malformed/edge archives under /root/a3121/pa/
PA_SHORT200 = b"S" * 200
_TRUNC_DATA = pat(4196, 37)
PA_TRUNC_PAYLOAD = make_header("part", "0", 5000, 0o644) + _TRUNC_DATA
PA_TRUNC_SHORT = make_header("part2", "0", 4096, 0o644) + pat(100, 41)
PA_ZERO = b"\x00" * 1024
PA_EMPTY = b""

PA_ARCHIVES = {
    "tree.tar": make_archive(TREE_ENTRIES),
    "over.tar": make_archive(OVER_ENTRIES),
    "nested.tar": make_archive(NESTED_ENTRIES),
    "dirs.tar": make_archive(DIRS_ENTRIES),
    "prefix.tar": make_archive(PREFIX_ENTRIES),
    "types.tar": make_archive(TYPES_ENTRIES),
    "abs.tar": make_archive(ABS_ENTRIES),
    "conflict.tar": make_archive(CONFLICT_ENTRIES),
    "conflict2.tar": make_archive(CONFLICT2_ENTRIES),
    "bare.tar": make_archive(BARE_ENTRIES, trailer=False),
    "zero.tar": PA_ZERO,
    "empty.tar": PA_EMPTY,
    "short200.tar": PA_SHORT200,
    "trunc_payload.tar": PA_TRUNC_PAYLOAD,
    "trunc_short.tar": PA_TRUNC_SHORT,
}

# mutate a valid header after checksum to guarantee a checksum mismatch
_bad = bytearray(make_header("a1", "0", 1, 0o644))
_bad[0] = ord("z")
PA_ARCHIVES["badsum.tar"] = bytes(_bad) + tar_pad(b"A") + b"\x00" * 1024

# Output directories pre-staged in the card so each extraction has its own
# artifact namespace.
OUT_DIRS = [
    "out_rt", "out_tree", "out_eempty", "out_stdin", "out_stdin2",
    "out_stdin3", "out_v", "out_sel_d1", "out_sel_a1", "out_sel_multi",
    "out_sel_none", "out_sel_verb", "out_sel_dd", "out_ddash", "out_space",
    "out_over", "out_nested", "out_dirs", "out_prefix", "out_types",
    "out_abs", "out_conflict", "out_conflict2", "out_bad", "out_trunc",
    "out_trunc_short",
]


# --------------------------------------------------------------- cases -----
@dataclass
class Case:
    cid: str
    cmd: str
    rc: int
    out: bytes
    err: bytes
    note: str
    self_redir: bool = False


CASES = []
_SEEN = set()


def reg(cid, cmd, rc, out, err, note, self_redir=False):
    if cid in _SEEN:
        fail("duplicate case id %s" % cid)
    _SEEN.add(cid)
    CASES.append(Case(cid, cmd, rc, out, err, note, self_redir))


@dataclass
class ArtifactCheck:
    aid: str
    path: str
    kind: str
    data: bytes
    note: str


ARTIFACTS = []
_A_SEEN = set()


def art(aid, path, data, note):
    if aid in _A_SEEN:
        fail("duplicate artifact id %s" % aid)
    _A_SEEN.add(aid)
    ARTIFACTS.append(ArtifactCheck(aid, path, "bytes", data, note))


def art_absent(aid, path, note):
    if aid in _A_SEEN:
        fail("duplicate artifact id %s" % aid)
    _A_SEEN.add(aid)
    ARTIFACTS.append(ArtifactCheck(aid, path, "absent", b"", note))


def art_dir(aid, path, note):
    if aid in _A_SEEN:
        fail("duplicate artifact id %s" % aid)
    _A_SEEN.add(aid)
    ARTIFACTS.append(ArtifactCheck(aid, path, "dir", b"", note))


def p_fx(name):
    return FX + "/" + name


def p_arc(name):
    return ARC + "/" + name


def p_pa(name):
    return PA + "/" + name


def p_out(d, rel=""):
    return RUNROOT + "/" + d + (("/" + rel) if rel else "")


def reg_rc0(cid, cmd, out, note):
    reg(cid, cmd, 0, out, b"", note)


def build_cases():
    # --- help / usage / option errors ------------------------------------
    reg("ta01", "tar -h", 0, b"", USAGE,
        "tar -h prints usage to stderr and exits 0")
    reg("ta02", "tar --help", 0, b"", USAGE,
        "tar --help help -> usage on stderr rc 0")
    reg("ta03", "tar -v -h", 0, b"", USAGE,
        "--help scan sees -h after -v -> usage stderr rc 0")
    reg("ta04", "tar", 1, b"", USAGE, "no arguments -> usage rc 1")
    reg("ta05", "tar -v", 1, b"", E_NOOP, "-v alone: missing operation rc 1")
    reg("ta06", "tar -- -h", 1, b"", E_NOOP,
        "-- stops help scan; no operation -> must specify rc 1")
    reg("ta07", "tar -hv", 1, b"", b"tar: unknown option -h\n",
        "clustered -hv is not -h help; unknown option -h rc 1")
    reg("ta08", "tar -z", 1, b"", b"tar: unknown option -z\n",
        "unknown dashed option -z rc 1")
    reg("ta09", "tar -q", 1, b"", b"tar: unknown option -q\n",
        "unknown dashed option -q rc 1")
    reg("ta10", "tar q", 1, b"", b"tar: unknown option -q\n",
        "unknown dashless option -q rc 1")
    reg("ta11", "tar -f", 1, b"", b"tar: -f requires argument\n",
        "-f missing argument rc 1")
    reg("ta12", "tar -cf", 1, b"", b"tar: -f requires argument\n",
        "-cf missing -f argument rc 1")
    reg("ta13", "tar cf", 1, b"", b"tar: -f requires argument\n",
        "dashless cf missing -f argument rc 1")
    reg("ta14", "tar -xf", 1, b"", b"tar: -f requires argument\n",
        "-xf missing -f argument rc 1")
    reg("ta15", "tar -C", 1, b"", b"tar: -C requires argument\n",
        "-C missing argument rc 1")
    reg("ta16", "tar cC", 1, b"", b"tar: -C requires argument\n",
        "dashless cC missing -C argument rc 1")
    reg("ta17", "tar -cf " + p_arc("badopt.tar") + " -C " + FX + " -dash",
        1, b"", b"tar: unknown option -d\n",
        "-dash source without -- is parsed as unknown -d rc 1")
    art_absent("ar_absent_badopt", ARC + "/badopt.tar",
               "unknown option fails before archive open (no badopt.tar)")
    reg("ta18", "tar -cf " + p_arc("empty_create.tar"),
        1, b"", E_EMPTY, "create with no paths refuses empty archive rc 1")
    art("ar_empty_create", ARC + "/empty_create.tar", b"",
        "refused empty create leaves 0-byte archive file")
    reg("ta19", "tar -cf " + p_arc("chdirfail.tar") + " -C " +
        RUNROOT + "/nodir a1",
        1, b"", b"tar: " + (RUNROOT + "/nodir").encode() +
        b": No such file or directory\n",
        "create -C missing dir fails after opening archive rc 1")
    art("ar_chdirfail", ARC + "/chdirfail.tar", b"",
        "failed -C create left the opened archive 0 bytes")
    reg("ta20", "tar -cf " + p_arc("long98.tar") + " -C " + FX + " " +
        "a" * 98, 1, b"", b"tar: path too long: " + b"a" * 98 + b"\n",
        "98-char source path -> path too long rc 1")
    art("ar_long98", ARC + "/long98.tar", b"\x00" * 1024,
        "path-too-long create still wrote the two zero trailer blocks")
    reg("ta21", "tar -cf " + p_arc("mixerr.tar") + " -C " + FX +
        " a1 nope a10", 1, b"", b"tar: nope: No such file or directory\n",
        "missing source among good sources diagnosed rc 1")
    art("ar_mixerr", ARC + "/mixerr.tar", make_archive(MIXERR_ENTRIES),
        "mixerr archive still contains a1 then a10 and trailer")
    reg("ta22", "tar -cf " + p_arc("missing_only.tar") + " -C " +
        FX + " nope", 1, b"", b"tar: nope: No such file or directory\n",
        "only missing source -> diagnostic rc 1")
    art("ar_missing_only", ARC + "/missing_only.tar", b"\x00" * 1024,
        "missing-only create wrote the two zero trailer blocks")
    reg("ta23", "tar -cf " + RUNROOT + "/ro.tar -C " + FX + " a1",
        1, b"", b"tar: " + (RUNROOT + "/ro.tar").encode() +
        b": Permission denied\n",
        "read-only 0444 archive open failure rc 1")
    reg("ta24", "tar -tf " + p_arc("none.tar"), 1, b"",
        b"tar: " + p_arc("none.tar").encode() +
        b": No such file or directory\n",
        "list missing archive -> No such file or directory rc 1")
    reg("ta25", "tar -xf " + p_arc("none.tar"), 1, b"",
        b"tar: " + p_arc("none.tar").encode() +
        b": No such file or directory\n",
        "extract missing archive -> No such file or directory rc 1")
    reg("ta26", "tar -xf " + p_pa("tree.tar") + " -C " +
        RUNROOT + "/nodir", 1, b"",
        b"tar: " + (RUNROOT + "/nodir").encode() +
        b": No such file or directory\n",
        "extract -C missing dir rc 1")
    reg("ta27", "tar -tf " + p_pa("tree.tar") + " -C " + p_fx("a1"),
        1, b"", b"tar: " + p_fx("a1").encode() +
        b": Not a directory\n",
        "list -C regular file -> Not a directory rc 1")
    reg("ta28", "tar -cf " + RUNROOT +
        "/nodir/a.tar -C " + FX + " a1", 1, b"",
        b"tar: " + (RUNROOT + "/nodir/a.tar").encode() +
        b": No such file or directory\n",
        "create archive in missing directory rc 1")

    # --- create / archive bytes / round-trip -----------------------------
    reg_rc0("ta30", "tar -cf " + p_arc("round.tar") + " -C " + FX +
            " " + " ".join(ROUND_NAMES), b"",
            "create round.tar with 0/1/511/512/513/8192-byte files")
    art("ar_round", ARC + "/round.tar", make_archive(ROUND_ENTRIES),
        "round.tar matches independent ustar byte model")
    reg_rc0("ta31", "tar -tvf " + p_arc("round.tar"),
            listing_model(ROUND_ENTRIES, verbose=True),
            "round.tar verbose listing formats type/mode/size/name")
    reg_rc0("ta32", "tar -tf " + p_arc("round.tar"),
            listing_model(ROUND_ENTRIES), "round.tar non-verbose listing")
    reg_rc0("ta33", "tar -tf " + p_arc("round.tar") + " | wc -l",
            b"9\n", "round.tar lists 9 entries through a pipe")
    reg_rc0("ta34", "tar -xf " + p_arc("round.tar") + " -C " +
            p_out("out_rt"), b"", "extract round.tar to out_rt")
    for n in ROUND_NAMES:
        art("art_rt_" + n.replace(" ", "_"), p_out("out_rt", n), FIX[n],
            "round-trip extracted %s byte-exact (%d B)" % (n, len(FIX[n])))
    # eempty empty dir archive
    reg_rc0("ta35", "tar -cf " + p_arc("eempty.tar") + " -C " + FX +
            " eempty", b"", "create archive of an empty directory")
    art("ar_eempty", ARC + "/eempty.tar", make_archive(EEMPTY_ENTRIES),
        "empty-dir archive matches model (single dir header + trailer)")
    reg_rc0("ta36", "tar -tf " + p_arc("eempty.tar"), b"eempty/\n",
            "empty-dir archive lists eempty/")
    reg_rc0("ta37", "tar -xf " + p_arc("eempty.tar") + " -C " +
            p_out("out_eempty"), b"", "extract empty-dir archive")
    art_dir("art_eempty_dir", p_out("out_eempty", "eempty"),
            "extracted empty directory exists")
    # recursive nested tree
    reg_rc0("ta38", "tar -cf " + p_arc("tree_created.tar") + " -C " +
            FX + " d1", b"", "create archive recursively from d1")
    reg_rc0("ta39", "tar -tf " + p_arc("tree_created.tar") + " | wc -l",
            b"6\n", "recursive d1 archive has 6 entries")
    reg_rc0("ta40", "tar -xf " + p_arc("tree_created.tar") + " -C " +
            p_out("out_tree"), b"", "extract recursive d1 archive")
    for rel, data in NESTED.items():
        art("art_tree_" + rel.replace("/", "_"), p_out("out_tree", rel),
            data, "recursive extracted %s byte-exact" % rel)
    for d in ("d1", "d1/d2", "d1/d2/d3"):
        art_dir("art_tree_dir_" + d.replace("/", "_"), p_out("out_tree", d),
                "recursive extracted directory %s exists" % d)

    # --- verbose create/extract, modes, dashless, attached, spaces --------
    reg("ta41", "tar -cvf " + p_arc("v.tar") + " -C " + FX + " a1 exec",
        0, b"", b"a1\nexec\n",
        "-cvf prints member names to stderr in argument order")
    art("ar_v", ARC + "/v.tar", make_archive(V_ENTRIES),
        "verbose create archive matches model (exec mode 0755)")
    reg_rc0("ta42", "tar -tvf " + p_arc("v.tar"),
            listing_model(V_ENTRIES, verbose=True),
            "-tvf shows 0644/0755 modes and sizes")
    reg("ta43", "tar -xvf " + p_arc("v.tar") + " -C " + p_out("out_v"),
        0, b"", b"a1\nexec\n",
        "-xvf prints extracted dest names to stderr")
    art("art_v_a1", p_out("out_v", "a1"), FIX["a1"], "verbose extract a1")
    art("art_v_exec", p_out("out_v", "exec"), FIX["exec"],
        "verbose extract exec")
    reg_rc0("ta44", "tar cf " + p_arc("dashless.tar") + " -C " + FX +
            " a1", b"", "dashless cf archive-arg form")
    art("ar_dashless", ARC + "/dashless.tar", make_archive(ONE_ENTRIES),
        "dashless cf archive matches model")
    reg_rc0("ta45", "tar cf" + p_arc("dash_att.tar") + " -C" + FX + " a1",
            b"", "dashless attached cfPATH and -CPATH cluster")
    art("ar_dash_att", ARC + "/dash_att.tar", make_archive(ONE_ENTRIES),
        "dashless attached arguments archive matches model")
    reg_rc0("ta46", "tar -cf" + p_arc("attached.tar") + " -C" + FX + " a1",
            b"", "dashed attached -cfPATH and -CPATH arguments")
    art("ar_attached", ARC + "/attached.tar", make_archive(ONE_ENTRIES),
        "dashed attached archive matches model")
    reg_rc0("ta47", "tar -cf " + p_arc("space.tar") + " -C " + FX +
            " " + sh_quote("sp ace"), b"", "create archive of name with space")
    art("ar_space", ARC + "/space.tar", make_archive(SPACE_ENTRIES),
        "space-name archive matches model")
    reg_rc0("ta48", "tar -tf " + p_arc("space.tar"), b"sp ace\n",
            "list name with space")
    reg_rc0("ta49", "tar -xf " + p_arc("space.tar") + " -C " +
            p_out("out_space"), b"", "extract name with space")
    art("art_space", p_out("out_space", "sp ace"), FIX["sp ace"],
        "extracted space-name file byte-exact")
    reg_rc0("ta50", "tar -cf " + p_arc("double_dash.tar") + " -C " +
            FX + " -- -dash", b"", "-- terminates options before -dash source")
    art("ar_double_dash", ARC + "/double_dash.tar",
        make_archive(DASH_ENTRIES), "-- archive contains -dash member")
    reg_rc0("ta51", "tar -tf " + p_arc("double_dash.tar"), b"-dash\n",
            "list -dash name")
    reg_rc0("ta52", "tar -xf " + p_arc("double_dash.tar") + " -C " +
            p_out("out_ddash"), b"", "extract -dash member")
    art("art_ddash", p_out("out_ddash", "-dash"), FIX["-dash"],
        "extracted -dash file byte-exact")
    reg("ta53", "tar -c -C " + FX + " a1 > " + p_arc("nof.tar"), 0, b"", b"",
        "create with no -f writes archive to stdout", self_redir=True)
    art("ar_nof", ARC + "/nof.tar", make_archive(ONE_ENTRIES),
        "no -f stdout archive matches model")
    reg("ta54", "tar -cf - -C " + FX + " a1 > " + p_arc("stdout.tar"), 0,
        b"", b"", "-f - create writes archive to stdout", self_redir=True)
    art("ar_stdout", ARC + "/stdout.tar", make_archive(ONE_ENTRIES),
        "-f - stdout archive matches model")

    # --- stdin / pipes ----------------------------------------------------
    reg_rc0("ta55", "tar -tf - < " + p_arc("round.tar"),
            listing_model(ROUND_ENTRIES), "-f - lists archive from stdin")
    reg_rc0("ta56", "cat " + p_arc("round.tar") + " | tar -tf -",
            listing_model(ROUND_ENTRIES), "cat | tar -tf - lists archive")
    reg_rc0("ta57", "tar -t < " + p_arc("round.tar"),
            listing_model(ROUND_ENTRIES), "no -f list reads archive stdin")
    reg_rc0("ta58", "cat " + p_arc("round.tar") + " | tar -t",
            listing_model(ROUND_ENTRIES), "cat | tar -t no -f lists archive")
    reg_rc0("ta59", "tar -xf - -C " + p_out("out_stdin") + " < " +
            p_arc("round.tar"), b"", "extract archive from stdin -f -")
    for n in ("z0", "a1", "t511", "big", "bin", "exec", "txt"):
        art("art_stdin_" + n, p_out("out_stdin", n), FIX[n],
            "stdin extract %s byte-exact" % n)
    reg_rc0("ta60", "cat " + p_arc("round.tar") + " | tar -xf - -C " +
            p_out("out_stdin2"), b"", "extract archive through pipe")
    for n in ("a1", "t512", "big", "bin"):
        art("art_stdin2_" + n, p_out("out_stdin2", n), FIX[n],
            "pipe extract %s byte-exact" % n)
    reg_rc0("ta61", "tar -x -C " + p_out("out_stdin3") + " < " +
            p_arc("round.tar"), b"", "no -f extract reads archive stdin")
    for n in ("a1", "t513", "big"):
        art("art_stdin3_" + n, p_out("out_stdin3", n), FIX[n],
            "implicit stdin extract %s byte-exact" % n)
    reg_rc0("ta62", "tar -cf - -C " + FX + " a1 | tar -tf -", b"a1\n",
            "create stdout piped into tar -tf -")
    reg_rc0("ta63", "tar -c -C " + FX + " a1 | tar -t", b"a1\n",
            "no -f create piped into no -f list")
    reg_rc0("ta64", "tar -cf - -C " + FX + " a1 | wc -c", b"2048\n",
            "stdout archive piped to wc -c is 2048 bytes")
    reg_rc0("ta65", "tar -cf - -C " + FX + " a1 t511 | wc -c", b"3072\n",
            "two-file stdout archive piped to wc -c is 3072 bytes")
    reg_rc0("ta66", "cat " + p_arc("round.tar") + " | tar -tf - | wc -l",
            b"9\n", "piped archive listing count")

    # --- host edge archives: listing, prefix, types, abs, dirs -----------
    reg_rc0("ta67", "tar -tf " + p_pa("tree.tar"),
            listing_model(TREE_ENTRIES), "host tree.tar plain listing")
    reg_rc0("ta68", "tar -tvf " + p_pa("tree.tar"),
            listing_model(TREE_ENTRIES, verbose=True),
            "host tree.tar verbose listing incl dirs")
    reg_rc0("ta70", "tar -tf " + p_pa("tree.tar") + " d1",
            b"d1/\nd1/n1\n", "member d1 selects prefix d1/ only")
    reg_rc0("ta71", "tar -tf " + p_pa("tree.tar") + " a1", b"a1\n",
            "member a1 does not match a10")
    reg_rc0("ta72", "tar -tf " + p_pa("tree.tar") + " d1/", b"d1/\n",
            "member d1/ exact match selects only dir entry")
    reg_rc0("ta73", "tar -tf " + p_pa("tree.tar") + " -- a1", b"a1\n",
            "-- terminates options before member operand")
    reg_rc0("ta74", "tar -xf " + p_pa("tree.tar") + " -C " +
            p_out("out_sel_d1") + " d1", b"", "extract member tree d1")
    art("art_sel_d1_n1", p_out("out_sel_d1", "d1/n1"), b"one",
        "selected d1/n1 extracted byte-exact")
    art_absent("art_sel_d1_d10", p_out("out_sel_d1", "d10/f"),
               "member d1 did not select d10/f")
    art_absent("art_sel_d1_a1", p_out("out_sel_d1", "a1"),
               "member d1 did not select a1")
    reg_rc0("ta75", "tar -xf " + p_pa("tree.tar") + " -C " +
            p_out("out_sel_a1") + " a1", b"", "extract member tree a1")
    art("art_sel_a1", p_out("out_sel_a1", "a1"), b"A",
        "selected a1 extracted")
    art_absent("art_sel_a1_a10", p_out("out_sel_a1", "a10"),
               "member a1 did not select a10")
    reg_rc0("ta76", "tar -xf " + p_pa("tree.tar") + " -C " +
            p_out("out_sel_multi") + " a1 d10", b"",
            "extract multiple selected members")
    art("art_sel_multi_a1", p_out("out_sel_multi", "a1"), b"A",
        "multi-select extracted a1")
    art("art_sel_multi_d10", p_out("out_sel_multi", "d10/f"), b"ten",
        "multi-select extracted d10/f")
    art_absent("art_sel_multi_d1", p_out("out_sel_multi", "d1/n1"),
               "multi-select did not extract unselected d1/n1")
    reg_rc0("ta77", "tar -xf " + p_pa("tree.tar") + " -C " +
            p_out("out_sel_none") + " nosuch", b"",
            "nonexistent member selects nothing rc 0")
    art_absent("art_sel_none", p_out("out_sel_none", "a1"),
               "nonexistent member extracted nothing")
    reg("ta78", "tar -xvf " + p_pa("tree.tar") + " -C " +
        p_out("out_sel_verb") + " d1", 0, b"", b"d1/\nd1/n1\n",
        "verbose extract selected d1 prints dest names to stderr")
    art("art_sel_verb", p_out("out_sel_verb", "d1/n1"), b"one",
        "verbose selected extraction file present")
    reg_rc0("ta79", "tar -xf " + p_pa("tree.tar") + " -C " +
            p_out("out_sel_dd") + " -- a1", b"",
            "extract with -- before member operand")
    art("art_sel_dd", p_out("out_sel_dd", "a1"), b"A",
        "-- member extraction wrote a1")

    reg_rc0("ta80", "tar -tf " + p_pa("prefix.tar"), b"pfx/leaf\n",
            "ustar prefix field joined into member name")
    reg_rc0("ta81", "tar -tvf " + p_pa("prefix.tar"),
            listing_model(PREFIX_ENTRIES, verbose=True),
            "prefix member verbose listing")
    reg_rc0("ta82", "tar -xf " + p_pa("prefix.tar") + " -C " +
            p_out("out_prefix"), b"", "extract prefix member")
    art("art_prefix_leaf", p_out("out_prefix", "pfx/leaf"), b"abc",
        "prefix member extracted at pfx/leaf")
    art_dir("art_prefix_dir", p_out("out_prefix", "pfx"),
            "prefix parent directory created")

    reg_rc0("ta83", "tar -tf " + p_pa("types.tar"), b"link\nreal\nnulltype\n",
            "list type 1/0/NUL members")
    reg_rc0("ta84", "tar -tvf " + p_pa("types.tar"),
            listing_model(TYPES_ENTRIES, verbose=True),
            "verbose list shows mode/type for type1/0/NUL")
    reg_rc0("ta85", "tar -xf " + p_pa("types.tar") + " -C " +
            p_out("out_types"), b"", "extract mixed type archive")
    art("art_types_real", p_out("out_types", "real"), b"abc",
        "type 0 member extracted")
    art("art_types_null", p_out("out_types", "nulltype"), b"hi",
        "type NUL treated as regular file and extracted")
    art_absent("art_types_link", p_out("out_types", "link"),
               "type 1 member skipped on extraction")

    reg_rc0("ta86", "tar -tf " + p_pa("abs.tar"), b"/absfile\n",
            "list preserves leading slash in member name")
    reg_rc0("ta87", "tar -xf " + p_pa("abs.tar") + " -C " +
            p_out("out_abs"), b"", "extract leading-slash member")
    art("art_abs_file", p_out("out_abs", "absfile"), b"ABS",
        "leading slash stripped during extraction")
    art_absent("art_abs_root", "/absfile",
               "no file created at card root /absfile")

    reg_rc0("ta88", "tar -tvf " + p_pa("dirs.tar"),
            listing_model(DIRS_ENTRIES, verbose=True),
            "verbose listing dir, file, and type0 trailing-slash dir")
    reg_rc0("ta89", "tar -xf " + p_pa("dirs.tar") + " -C " +
            p_out("out_dirs"), b"", "extract dirs.tar including slashdir")
    art("art_dirs_sub", p_out("out_dirs", "dd/sub"), b"subdata",
        "dirs.tar nested file extracted")
    art_dir("art_dirs_dd", p_out("out_dirs", "dd"),
            "dirs.tar directory header created dd")
    art_dir("art_dirs_slash", p_out("out_dirs", "slashdir"),
            "type0 trailing-slash name extracted as directory")

    # --- overwrite truncation and nested parent creation ------------------
    reg_rc0("ta90", "tar -xf " + p_pa("over.tar") + " -C " +
            p_out("out_over"), b"", "extract over existing longer file")
    art("art_over", p_out("out_over", "old.txt"), b"new\r",
        "existing longer old.txt truncated to new archive bytes")
    reg_rc0("ta91", "tar -xf " + p_pa("nested.tar") + " -C " +
            p_out("out_nested"), b"", "extract file whose parents are absent")
    art("art_nested_file", p_out("out_nested", "sub/deep/file"), b"NEST",
        "mkdir_parents created sub/deep and wrote file")
    art_dir("art_nested_sub", p_out("out_nested", "sub"),
            "nested parent sub created")
    art_dir("art_nested_deep", p_out("out_nested", "sub/deep"),
            "nested parent sub/deep created")

    # --- malformed / truncated archives -----------------------------------
    reg("ta92", "tar -tf " + p_pa("badsum.tar"), 1, b"", E_BADSUM,
        "bad header checksum on list -> rc 1")
    reg("ta93", "tar -xf " + p_pa("badsum.tar") + " -C " +
        p_out("out_bad"), 1, b"", E_BADSUM,
        "bad header checksum on extract -> rc 1")
    reg("ta94", "tar -tf " + p_pa("short200.tar"), 1, b"", E_SHORT,
        "short header (<512 B) -> short read rc 1")
    reg("ta95", "tar -tf " + p_pa("trunc_payload.tar"), 1, b"part\n",
        E_UNEVEOF, "truncated payload lists name then unexpected EOF rc 1")
    reg("ta96", "tar -xf " + p_pa("trunc_payload.tar") + " -C " +
        p_out("out_trunc"), 1, b"", E_UNEVEOF,
        "truncated payload extraction fails with unexpected EOF rc 1")
    art("art_trunc_part", p_out("out_trunc", "part"), _TRUNC_DATA[:4096],
        "truncated extract leaves first complete 4096 B chunk (not silent)")
    reg("ta97", "tar -xf " + p_pa("trunc_short.tar") + " -C " +
        p_out("out_trunc_short"), 1, b"", E_UNEVEOF,
        "short first data chunk extraction fails rc 1")
    art("art_trunc_short", p_out("out_trunc_short", "part2"), b"",
        "short chunk extraction leaves 0-byte partial, rc 1 reports it")
    reg_rc0("ta98", "tar -tf " + p_pa("zero.tar"), b"",
            "leading zero block terminates listing rc 0 empty")
    reg_rc0("ta99", "tar -tf " + p_pa("empty.tar"), b"",
            "empty 0-byte archive lists empty rc 0")
    reg_rc0("ta100", "tar -tf " + p_pa("bare.tar"), b"bare\n",
            "archive without trailing zero blocks still lists rc 0")

    # --- extraction open failures -----------------------------------------
    reg("ta101", "tar -xf " + p_pa("conflict.tar") + " -C " +
        p_out("out_conflict"), 1, b"", b"tar: c1: Permission denied\n",
        "extract regular file over existing directory -> EACCES rc 1")
    art_dir("art_conflict_dir", p_out("out_conflict", "c1"),
            "conflicting directory left in place after failed open")
    reg("ta102", "tar -xf " + p_pa("conflict2.tar") + " -C " +
        p_out("out_conflict2"), 1, b"", b"tar: c1/sub: Not a directory\n",
        "extract under existing regular file -> ENOTDIR rc 1")
    art("art_conflict2_c1", p_out("out_conflict2", "c1"), b"FILE",
        "conflicting parent file unchanged after failed extraction")


def script_for_chunk(chunk, idx):
    lines = [
        "L=%s/l%d" % (RUNROOT, idx),
        "O=%s/o%d" % (RUNROOT, idx),
        "true > $L",
        "true > $O",
    ]
    for c in chunk:
        lines.append("echo A3121X:%s >> $O" % c.cid)
        lines.append("echo A3121X:%s >> $L" % c.cid)
        if c.self_redir:
            lines.append("%s 2>> $L" % c.cmd)
        else:
            lines.append("%s >> $O 2>> $L" % c.cmd)
        lines.append("echo A3121R:%s=$? >> $L" % c.cid)
        lines.append("echo A3121Y:%s >> $O" % c.cid)
    lines.append("sync")
    for ln in lines:
        if len(ln) > 250:
            fail("msh script line > 250 chars: %r" % ln)
    return ("\n".join(lines) + "\n").encode("ascii")


MAX_CHUNK = 2000


def chunk_cases(cases):
    chunks = []
    cur = []
    for c in cases:
        if cur and len(script_for_chunk(cur + [c], len(chunks))) > MAX_CHUNK:
            chunks.append(cur)
            cur = [c]
        else:
            cur.append(c)
    if cur:
        chunks.append(cur)
    for i, ch in enumerate(chunks):
        s = script_for_chunk(ch, i)
        if len(s) > MAX_CHUNK + 500 or len(s) >= 2900:
            fail("chunk %d too large: %d B" % (i, len(s)))
    return chunks


def check_card_tools(a2m, card):
    listing = run_cmd([a2m, "ls", card, "/bin"]).stdout.decode("latin-1").split()
    for t in list(TOOLS) + list(CALLERS):
        if t not in listing:
            fail("/bin/%s missing from card /bin" % t)
    present = [t for t in ABSENT if t in listing]
    if present:
        fail("absent-tool guard: card ships /bin/%s but A2-3121 has no "
             "shipped oracle for it" % ",".join(present))
    print("  card /bin/%s absent (no shipped oracle; fail-closed guard)" %
          ",/bin/".join(ABSENT))
    expected = {
        "tar": ROOT / "build" / "bin" / "maux-llvm" / "tar.bin",
    }
    bins = {}
    for t in TOOLS:
        p = "/bin/" + t
        data = run_cmd([a2m, "cat", card, p]).stdout
        if not data:
            fail("a2minix cat card %s returned empty" % p)
        st = run_cmd([a2m, "stat", card, p]).stdout.decode()
        m = re.search(r"mode:\s*([0-7]+)", st)
        if not m or not (int(m.group(1), 8) & 0o111):
            fail("card %s is not executable: %r" % (p, st))
        exp = expected[t]
        if not exp.exists():
            fail("local provenance target missing for %s: %s" % (t, exp))
        if exp.read_bytes() != data:
            fail("provenance drift: card %s differs from %s" % (p, exp))
        bins[t] = data
        print("  card /bin/%-5s %5d B sha256=%s (matches local target)" % (
            t, len(data), hashlib.sha256(data).hexdigest()[:16]))
    return bins


def compile_sim(tmp):
    vr = Path(os.environ.get(
        "A2_VRCPU", str(ROOT / "tools" / "vendor" / "vrEmu6502" / "src")))
    if not (vr / "vrEmu6502.c").exists():
        fail("vrEmu6502 source not found at %s (set A2_VRCPU)" % vr)
    sim = tmp / "sim"
    run_cmd(["gcc", "-std=gnu99", "-O2", "-DVR_EMU_6502_STATIC",
             "-I", vr, "-o", sim,
             ROOT / "os" / "maux" / "a2boot" / "test" / "sim.c",
             vr / "vrEmu6502.c"], timeout=120)
    mos = (ROOT / "toolchains" / ".install" / "llvm-mos-repaired" /
           "bin" / "mos-common-clang")
    if not os.access(str(mos), os.X_OK):
        fail("missing pinned llvm-mos compiler: %s" % mos)
    sp = tmp / "sp.bin"
    run_cmd([mos, "-mcpu=mos65c02", "-nostdlib", "-T",
             ROOT / "os" / "maux" / "direct" / "test" / "sp.ld",
             "-o", sp, ROOT / "os" / "maux" / "direct" / "test" / "sp.S"],
            timeout=120)
    return sim, sp


def stage_card(a2m, card, tmp):
    if RUNROOT in run_cmd([a2m, "ls", card, "/root"]).stdout.decode("latin-1").split():
        fail("card already contains %s; use a fresh card" % RUNROOT)
    run_card = tmp / "run.hdv"
    shutil.copyfile(str(card), str(run_card))

    def mkdir(path, mode="0755"):
        run_cmd([a2m, "mkdir", run_card, path, "--mode", mode])

    def put(path, data, mode="0644"):
        hp = tmp / "stage.bin"
        hp.write_bytes(data)
        run_cmd([a2m, "put", run_card, hp, path, "--mode", mode])

    mkdir(RUNROOT)
    mkdir(FX)
    mkdir(ARC)
    mkdir(PA)
    mkdir(FX + "/eempty")
    mkdir(FX + "/d1")
    mkdir(FX + "/d1/d2")
    mkdir(FX + "/d1/d2/d3")
    for name, data in FIX.items():
        put(p_fx(name), data, "%04o" % FIX_MODES[name])
    for rel, data in NESTED.items():
        put(FX + "/" + rel, data, "0644")
    for name, data in PA_ARCHIVES.items():
        put(p_pa(name), data, "0644")
    # pre-existing output state used by overwrite/conflict tests
    for d in OUT_DIRS:
        mkdir(p_out(d))
    put(p_out("out_over", "old.txt"),
        b"this is much longer pre-existing old content\n", "0644")
    mkdir(p_out("out_conflict", "c1"))
    put(p_out("out_conflict2", "c1"), b"FILE", "0644")
    # read-only archive fixture for create-open failure
    put(RUNROOT + "/ro.tar", b"RO", "0444")
    return run_card


def run_guest(a2m, card, sim, sp, tmp, chunks):
    run_card = stage_card(a2m, card, tmp)
    script_paths = []
    for ci, ch in enumerate(chunks):
        src = tmp / ("c%d.msh" % ci)
        src.write_bytes(script_for_chunk(ch, ci))
        dst = "%s/c%d.msh" % (RUNROOT, ci)
        run_cmd([a2m, "put", run_card, src, dst, "--mode", "0755"])
        script_paths.append(dst)
    master = tmp / "master.msh"
    master_bytes = ("\n".join("msh %s" % p for p in script_paths) +
                    "\nsync\n").encode()
    if len(master_bytes) >= 2800:
        fail("master script too large: %d B" % len(master_bytes))
    master.write_bytes(master_bytes)
    run_cmd([a2m, "put", run_card, master, RUNROOT + "/master.msh",
             "--mode", "0755"])
    boot = tmp / "boot.bin"
    boot.write_bytes(card.read_bytes()[:512])
    saved = tmp / "after.hdv"
    r = run_cmd([
        sim, boot, sp, run_card, "--mockingboard",
        "--settle", "12000000", "--max", "6000000000",
        "--save", saved,
        "--on", "a2e0$", 'msh %s/master.msh; echo A""3121DONE\\r' % RUNROOT,
        "--until", "A3121DONE",
    ], timeout=300)
    if b"A3121DONE" not in r.stdout:
        fail("sim did not reach A3121DONE; tail=%r" % r.stdout[-400:])
    os.replace(str(saved), str(run_card))
    return run_card


def verify_chunks(a2m, run_card, chunks):
    fails = 0
    ran = 0
    for ci, chunk in enumerate(chunks):
        raw_out = run_cmd([a2m, "cat", run_card, "%s/o%d" % (RUNROOT, ci)]).stdout
        raw_log = run_cmd([a2m, "cat", run_card, "%s/l%d" % (RUNROOT, ci)]).stdout
        if b"\n" in raw_out or b"\r" in raw_out:
            fails += 1
            print("FAIL [sim] chunk %d stdout has raw CR/LF (not maux text): %r" % (
                ci, raw_out[:120]))
        if b"\n" in raw_log or b"\r" in raw_log:
            fails += 1
            print("FAIL [sim] chunk %d log has raw CR/LF: %r" % (
                ci, raw_log[:120]))
        out = guest_norm(raw_out)
        log = guest_norm(raw_log)
        pos_o = 0
        pos_l = 0
        for c in chunk:
            ran += 1
            hdr = ("A3121X:%s\n" % c.cid).encode()
            if not out.startswith(hdr, pos_o):
                fails += 1
                print("FAIL [sim] %s missing stdout header at %d: %r" % (
                    c.cid, pos_o, out[pos_o:pos_o + 120]))
                break
            pos_o += len(hdr)
            tail = ("A3121Y:%s\n" % c.cid).encode()
            end_o = out.find(tail, pos_o)
            if end_o < 0:
                fails += 1
                print("FAIL [sim] %s missing stdout trailer" % c.cid)
                break
            got_out = out[pos_o:end_o]
            pos_o = end_o + len(tail)
            if not log.startswith(hdr, pos_l):
                fails += 1
                print("FAIL [sim] %s missing log header at %d: %r" % (
                    c.cid, pos_l, log[pos_l:pos_l + 120]))
                break
            pos_l += len(hdr)
            rmk = ("A3121R:%s=" % c.cid).encode()
            end_l = log.find(rmk, pos_l)
            if end_l < 0:
                fails += 1
                print("FAIL [sim] %s missing rc marker" % c.cid)
                break
            eol = log.find(b"\n", end_l)
            if eol < 0:
                fails += 1
                print("FAIL [sim] %s unterminated rc marker" % c.cid)
                break
            got_err = log[pos_l:end_l]
            got_rc_s = log[end_l + len(rmk):eol]
            pos_l = eol + 1
            ok = True
            if got_rc_s != str(c.rc).encode():
                ok = False
                fails += 1
                print("FAIL [sim] %s rc got %r want %d (%s)" % (
                    c.cid, got_rc_s, c.rc, c.note))
            if got_err != c.err:
                ok = False
                fails += 1
                print("FAIL [sim] %s stderr mismatch (%d B != %d B) (%s)" % (
                    c.cid, len(got_err), len(c.err), c.note))
                print("  got  %r" % (got_err[:300],))
                print("  want %r" % (c.err[:300],))
            if got_out != c.out:
                ok = False
                fails += 1
                print("FAIL [sim] %s stdout mismatch (%d B != %d B) (%s)" % (
                    c.cid, len(got_out), len(c.out), c.note))
                print("  got  %r" % (got_out[:300],))
                print("  want %r" % (c.out[:300],))
            if ok:
                print("ok   [sim] %-5s rc=%d out=%-8s err=%3dB  %s" % (
                    c.cid, c.rc, "%d B" % len(got_out), len(got_err), c.note))
        if pos_o != len(out):
            fails += 1
            print("FAIL [sim] chunk %d trailing stdout at %d: %r" % (
                ci, pos_o, out[pos_o:pos_o + 120]))
        if pos_l != len(log):
            fails += 1
            print("FAIL [sim] chunk %d trailing log at %d: %r" % (
                ci, pos_l, log[pos_l:pos_l + 120]))
        print("  chunk %d: %d cases, stdout %d B, log %d B" % (
            ci, len(chunk), len(raw_out), len(raw_log)))
    return fails, ran


def verify_artifacts(a2m, run_card):
    fails = 0
    ran = 0
    for a in ARTIFACTS:
        ran += 1
        path = a.path if a.path.startswith("/") else RUNROOT + "/" + a.path
        if a.kind == "bytes":
            r = run_cmd([a2m, "cat", run_card, path], allow_fail=True)
            if r.returncode != 0:
                fails += 1
                print("FAIL [sim] %s missing/unreadable %s (%s)" % (
                    a.aid, path, a.note))
            elif r.stdout != a.data:
                fails += 1
                print("FAIL [sim] %s bytes mismatch %s (%d B != %d B) (%s)" % (
                    a.aid, path, len(r.stdout), len(a.data), a.note))
                print("  got  %r" % (r.stdout[:200],))
                print("  want %r" % (a.data[:200],))
            else:
                print("ok   [sim] %-18s %-6s %s (%d B)" % (
                    a.aid, "bytes", a.note, len(a.data)))
        elif a.kind == "absent":
            r = run_cmd([a2m, "stat", run_card, path], allow_fail=True)
            if r.returncode == 0:
                fails += 1
                print("FAIL [sim] %s expected absent %s (%s)" % (
                    a.aid, path, a.note))
            else:
                print("ok   [sim] %-18s absent %s" % (a.aid, a.note))
        elif a.kind == "dir":
            r = run_cmd([a2m, "stat", run_card, path], allow_fail=True)
            if r.returncode != 0 or b"type: directory" not in r.stdout:
                fails += 1
                print("FAIL [sim] %s expected directory %s rc=%d out=%r (%s)" % (
                    a.aid, path, r.returncode, r.stdout[:120], a.note))
            else:
                print("ok   [sim] %-18s dir    %s" % (a.aid, a.note))
        else:
            fail("unknown artifact kind %r" % a.kind)
    return fails, ran


def main():
    if not CARD.is_file() or CARD.stat().st_size == 0:
        fail("workstation card missing/empty: %s (build scripts/build-direct-workstation-image.sh)" % CARD)
    card_sha = hashlib.sha256(CARD.read_bytes()).hexdigest()
    a2m = ensure_a2minix()
    print("A2-3121 card: %s sha256=%s" % (CARD, card_sha))
    print("A2-3121 binaries:")
    bins = check_card_tools(a2m, CARD)
    if len(bins) != len(TOOLS):
        fail("not all shipped tools extracted")
    print("A2-3121 oracle: independent ustar/tar model (no host GNU tar mock)")
    build_cases()
    chunks = chunk_cases(CASES)
    print("A2-3121 matrix: %d command cases in %d msh chunks + %d artifact checks "
          "(direct-boot sim)" % (len(CASES), len(chunks), len(ARTIFACTS)))
    tmp_base = ROOT / "build" / "tmp"
    tmp_base.mkdir(parents=True, exist_ok=True)
    tmp = Path(tempfile.mkdtemp(prefix="a2-3121-", dir=str(tmp_base)))
    try:
        sim, sp = compile_sim(tmp)
        run_card = run_guest(a2m, CARD, sim, sp, tmp, chunks)
        fails, ran = verify_chunks(a2m, run_card, chunks)
        afails, aran = verify_artifacts(a2m, run_card)
        fails += afails
        after_card_sha = hashlib.sha256(CARD.read_bytes()).hexdigest()
        if after_card_sha != card_sha:
            fails += 1
            print("FAIL [sim] source card was modified")
        for t in TOOLS:
            got = run_cmd([a2m, "cat", run_card, "/bin/" + t]).stdout
            if got != bins[t]:
                fails += 1
                print("FAIL [sim] run card /bin/%s changed during suite" % t)
        fsck = run_cmd([a2m, "fsck", run_card], allow_fail=True)
        if fsck.returncode != 0 or b"clean" not in fsck.stdout:
            fails += 1
            print("FAIL [sim] run card fsck rc=%d out=%r" % (
                fsck.returncode, fsck.stdout[:200]))
        total = ran + aran
        if fails:
            print("A2-3121: FAIL (%d checks, %d cases/artifacts on card)" % (
                fails, total))
            return 1
        print("A2-3121: PASS (%d cases: %d commands + %d artifact checks, "
              "%d chunks; shipped /bin/tar on %s; /bin/{gzip,zcat,compress} absent)" % (
                  total, ran, aran, len(chunks), CARD))
        return 0
    finally:
        shutil.rmtree(str(tmp), ignore_errors=True)


if __name__ == "__main__":
    try:
        sys.exit(main())
    except Exception as exc:
        print("A2-3121: FAIL: %s" % exc)
        if os.environ.get("A2_3121_DEBUG"):
            raise
        sys.exit(1)
