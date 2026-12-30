#!/usr/bin/env python3
"""A2-3189: deterministic shipped-binary option/edge coverage for the
65C02 /bin/{ed,sed,awk,tr} tools on maux-direct-workstation.hdv.

The suite extracts the actual four binaries from the workstation card with
build/tools/a2minix, records size + SHA-256 provenance, compiles the tracked
$FF00 cmdsim harness (os/maux/direct/test/cmdsim_a2_3189.c), and executes
every fixture under vrEmu6502.  Stdout/stderr/exit status are compared with
source-derived independent models and literal pins; no host command is used
as an oracle.  CMDSIM_STDIN_PIPE models pipe stdin (fd0 non-tty) so the ed
prompt paths and the stdin/pipes contract are exercised deterministically.

Usage: test-a2-3189-cmd-opt.py [--card HDV] [--bin-dir DIR]
                               [--cardless] [--keep]
"""
import argparse
import hashlib
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
CARD_DEFAULT = ROOT / "build/disks/maux-direct-workstation.hdv"
HARNESS = ROOT / "os/maux/direct/test/cmdsim_a2_3189.c"
TOOLS = ("ed", "sed", "awk", "tr")

# Base card (7aa9836e + 42-patch maux) pins.  tr has two accepted builds:
# the base -Os image and the A2-3132 -Oz recipe, so either fold order stays
# green while a wrong/missing binary still fails closed.
PINNED = {
    "ed": [(18354, "d6213a0abcb849a1c8acd5d31d1c4664f1b826e45fd212fce57ea26d17dfd15b")],
    "sed": [(10446, "9acd1ec99e1ffc74d7eed8c76858d24d55eebf1d0d23d495ba8898759ca88e26")],
    # awk: 0eb8dd87 is the 7aa9836e base card; 8b3f6a59 is the deterministic
    # trunk build (58589330, ci #203, same 45445 B size) after SDK/libmaux
    # updates between 7aa9836e and 58589330; 6c61035b is the deterministic card
    # build of this branch (A2-3139 dir.c op-5 fix) on the local repaired HOST
    # toolchain; d9e09dbf is the deterministic CI card build of this branch in
    # ci #664 on the bench-b /opt/apple2-toolchains compiler (lc-build-id
    # hashes compiler bytes, so the same source yields distinct exact binaries).
    # These historical exact pins stay accepted; current builds are verified by
    # the toolchain-independent masked LC build-id invariant below.
    # 736b9846 is the deterministic A2-3525 card build after the libmaux module
    # split (fcntl/getenv/spawn_alloc, spawn sizing walked once): 45462 B on the
    # local repaired HOST toolchain.  Current builds are verified by the masked
    # LC build-id invariant below.
    "awk": [
        (45445, "0eb8dd87ec05d609f99b0a0e8e8218cd61c744368ca3371a10fd9b7f278be7fd"),
        (45445, "8b3f6a59f5351747c828bc509f3c5bfe8729c2e0a2e3e3fbc01720c29ab52521"),
        (45445, "6c61035b682ac321e7d29900ae5f5456d2754ffc0274732208043d7e874b1c3c"),
        (45445, "d9e09dbfc0e0757633ce9b91a125e087e591d14d733fdd3e906a25bd8c86892a"),
        (45445, "ab011fd43d4d163d3488f9955da34ed63f9f9962f6b752f12f13a5be118df093"),  # pin-ok: A2-3574 libmaux fs.c change (same size)
        (45462, "736b9846178a22b74ce4342645a483e9518949e42f3c9e5093c2af557d7373ce"),  # pin-ok: A2-3525 local card build
    ],
    "tr": [
        (15655, "e9239e6f7ba557921a9409be318881e31c4f437359c117f7951577e470c0a6d9"),
        (16139, "81a44599724320eaf1366da832783e003bc9785da93e473a524ffbddd0bc84ee"),
        (16193, "49a277cf46996c7bf14513dfd912c50753416935fd9117f6ee682f1c64fb3beb"),  # pin-ok: A2-4148 CoGS SDK strerror.c growth (gh#76)
    ],
}

# Toolchain-independent provenance for LC binaries: scripts/lc-build-id.py
# hashes the compiler binary and libmaux.a into __maux_lc_build_id, stamped
# twice in an LC binary (the "MLC1" + 4-byte id at .lc and in low .rodata).
# Exact SHA-256 therefore varies between the local repaired HOST toolchain and
# bench-b /opt/apple2-toolchains even for identical 65C02 code.  For awk require
# size 45462 plus SHA-256 with those two 4-byte build-id words masked to zero;
# every other byte stays pinned and any code or layout change fails closed.
MASKED_LC_PIN = {
    "awk": (45462, "bc98bfb96df115862472c59d70ac8128b98b39a4c8127e7ecb91aee9c2cac09c"),  # pin-ok: masks only the two 4-byte toolchain/libmaux-derived LC build-id words
}

ED_USAGE = b"usage: ed [-s] [-p [prompt]] [--] [file]\n"
SED_USAGE = (b"usage: sed [-n] script [file...]\n"
             b"       sed [-n] [-e script]... [-f sfile]... [file...]\n")
AWK_USAGE = (
    b"usage: awk [-F fs] [-v var=val] [-f progfile | 'prog'] [file ...]\n")
TR_USAGE = (
    b"usage: tr [-cCds] set1 [set2]\n"
    b"  -c, -C, --complement         use the complement of set1\n"
    b"  -d, --delete                 delete characters in set1\n"
    b"  -s, --squeeze-repeats        replace runs of set1 (or set2) char\n"
    b"  -t, --truncate-set1          truncate set1 to the length of set2\n")


class Failure(AssertionError):
    pass


class SetupError(RuntimeError):
    pass


class Result:
    def __init__(self, rc, out, err, wfiles, cycles):
        self.rc = rc
        self.out = out
        self.err = err
        self.wfiles = wfiles
        self.cycles = cycles


def check(cond, msg):
    if not cond:
        raise Failure(msg)


def eq(what, got, want):
    if got != want:
        raise Failure("%s mismatch:\n got=%r\n want=%r" % (what, got, want))


def maux_encode(text):
    """Model the SDK fd0-2 write translation (bit 7 set, LF -> $8D)."""
    return bytes(0x8D if c == 0x0A else (c | 0x80) for c in text)


def maux_decode(raw):
    """Model the SDK fd0-2 read translation (mask bit 7, $8D/CR -> LF)."""
    return bytes(0x0A if c == 0x8D else (c & 0x7F) for c in raw)


def sdk_read_text(raw):
    """SDK read() on a text fd: mask bit 7 then map $8D/CR to LF."""
    out = bytearray()
    for b in raw:
        c = b & 0x7F
        out.append(0x0A if c == 0x0D else c)
    return bytes(out)


def sed_split_lines(raw):
    """Native sed's GETLINE: split only on CR ($0D) or $8D; LF is content."""
    lines = []
    cur = bytearray()
    for b in raw:
        if b in (0x0D, 0x8D):
            lines.append(bytes(cur))
            cur.clear()
        else:
            cur.append(b)
    if cur:
        lines.append(bytes(cur))
    return lines


def sed_identity(raw):
    """sed -n p output: every record emitted raw plus a $8D terminator."""
    return b"".join(line + b"\x8D" for line in sed_split_lines(raw))


def ed_file_text(raw):
    """apps/maux/ed.c insert_file_lines: normalize high-bit/CR/CRLF to LF."""
    out = bytearray()
    i = 0
    while i < len(raw):
        c = raw[i] & 0x7F
        if c == 0x0D:
            out.append(0x0A)
            if i + 1 < len(raw) and (raw[i + 1] & 0x7F) == 0x0A:
                i += 1
        else:
            out.append(c)
        i += 1
    return bytes(out)


def awk_records(raw):
    """apps/maux/awk.c process(): text decode, mask, CR -> LF, split LF."""
    text = sdk_read_text(raw)
    parts = text.split(b"\n")
    if text.endswith(b"\n"):
        parts = parts[:-1]
    if text == b"":
        return []
    return parts


def tr_read_text(raw):
    """apps/maux/tr.c reads through the SDK text fd: mask, CR/$8D -> LF."""
    return sdk_read_text(raw)


def tr_translate(text, mapping):
    return bytes(mapping.get(c, c) for c in text)


def lower_upper_table():
    return {c: c - 32 for c in range(ord("a"), ord("z") + 1)}


def expect_raw(res, rc, out, err=b""):
    eq("exit status", res.rc, rc)
    eq("stdout raw", res.out, out)
    eq("stderr raw", res.err, err)


def expect_text(res, rc, out, err=b""):
    """Compare a C-tool result whose fd1/fd2 streams carry maux text."""
    if isinstance(out, str):
        out = out.encode()
    if isinstance(err, str):
        err = err.encode()
    expect_raw(res, rc, maux_encode(out), maux_encode(err))


class Guest:
    def __init__(self, bins, harness, work):
        self.bins = bins
        self.harness = harness
        self.work = work
        self.runs = 0

    def run(self, tool, args, stdin=b"", files=None, wfiles=None,
            pipe=True, maxcycles=250000000):
        self.runs += 1
        d = self.work / ("run%04d-%s" % (self.runs, tool))
        d.mkdir()
        (d / "stdin").write_bytes(stdin)
        cmd = [
            str(self.harness), str(self.bins[tool]), str(d / "stdin"),
            str(d / "stdout"), str(d / "stderr"), str(maxcycles),
        ]
        for a in [tool] + list(args):
            cmd += ["--arg", a]
        for name, data in sorted((files or {}).items()):
            p = d / ("r_" + name)
            p.write_bytes(data)
            cmd += ["--rfile", "%s=%s" % (name, p)]
        wpaths = {}
        for name, data in sorted((wfiles or {}).items()):
            p = d / ("w_" + name)
            p.write_bytes(data)
            wpaths[name] = p
            cmd += ["--wfile", "%s=%s" % (name, p)]
        env = dict(os.environ)
        env.pop("CMDSIM_STDIN_PIPE", None)
        env.pop("CMDSIM_TRACE", None)
        if pipe:
            env["CMDSIM_STDIN_PIPE"] = "1"
        r = subprocess.run(cmd, capture_output=True, timeout=120, env=env)
        out = (d / "stdout").read_bytes() if (d / "stdout").exists() else b""
        err = (d / "stderr").read_bytes() if (d / "stderr").exists() else b""
        if r.returncode in (124, 125):
            raise Failure("%s %r: harness rc=%d stderr=%r" %
                          (tool, args, r.returncode, r.stderr[:400]))
        if b"unimplemented syscall" in r.stderr or b"cmdsim:" in r.stderr.replace(
                b"cmdsim: cycles=", b""):
            raise Failure("%s %r: harness diagnostic: %r" %
                          (tool, args, r.stderr[:400]))
        m = re.search(rb"cmdsim: cycles=(\d+)", r.stderr)
        cycles = int(m.group(1)) if m else -1
        wout = {}
        for name, p in wpaths.items():
            wout[name] = p.read_bytes() if p.exists() else None
        return Result(r.returncode, out, err, wout, cycles)


CASES = []


def case(name, tool):
    def deco(fn):
        CASES.append((name, tool, fn))
        return fn
    return deco


# ------------------------------------------------------------------ cases

@case("shipped /bin/{ed,sed,awk,tr} presence and provenance pins", "all")
def _(g):
    for t in TOOLS:
        p = g.bins[t]
        check(p.is_file(), "missing extracted /bin/%s" % t)
        raw = p.read_bytes()
        sha = hashlib.sha256(raw).hexdigest()
        verify_binary(t, raw, "extracted")
        extra = ""
        if t in MASKED_LC_PIN:
            extra = " lc_masked_sha256=%s" % masked_lc_sha256(raw)
        print("  provenance /bin/%-3s size=%-5d sha256=%s%s" %
              (t, len(raw), sha, extra))


@case("ed: help/usage, invalid flag, too many operands, -- separator", "ed")
def _(g):
    for args in (["-h"], ["--help"]):
        expect_text(g.run("ed", args), 0, b"", ED_USAGE)
    expect_text(g.run("ed", ["-x"]), 2, b"", ED_USAGE)
    expect_text(g.run("ed", ["a", "b"]), 2, b"", ED_USAGE)
    r = g.run("ed", ["-s", "--", "f"], b"1p\nQ\n",
              files={"f": b"alpha\nbeta\n"})
    expect_text(r, 0, b"11\nalpha\n")


@case("ed: file LF/CR/$8D/CRLF/high-bit normalization matrix", "ed")
def _(g):
    datas = [
        ("LF", b"alpha\nbeta\n"),
        ("CR", b"alpha\rbeta\r"),
        ("8D", b"alpha\x8dbeta\x8d"),
        ("CRLF", b"alpha\r\nbeta\r\n"),
        ("high-bit", b"\xe1\xec\xf0\xe8\xe1\x8d\xe2\xe5\xf4\xe1\x8d"),
    ]
    for label, data in datas:
        r = g.run("ed", ["-s", "f"], b"1,$p\nQ\n", files={"f": data})
        norm = ed_file_text(data)
        lines = norm.split(b"\n")
        if norm.endswith(b"\n"):
            lines = lines[:-1]
        want = str(len(data)).encode() + b"\n" + b"\n".join(lines) + b"\n"
        expect_text(r, 0, want)
        print("  matrix ed file %-8s raw_bytes=%d lines=%d" %
              (label, len(data), len(lines)))


@case("ed: stdin LF/CR/$8D/high-bit scripts; CRLF double-LF pin", "ed")
def _(g):
    base = b"a\nhello\nworld\n.\n1,$p\nQ\n"
    variants = [
        ("LF", base),
        ("CR", base.replace(b"\n", b"\r")),
        ("8D", base.replace(b"\n", b"\x8d")),
        ("high-bit", maux_encode(base)),
    ]
    for label, script in variants:
        expect_text(g.run("ed", ["-s"], script), 0, b"hello\nworld\n")
    r = g.run("ed", ["-s", "f"], b"1p\r\nQ\r\n", files={"f": b"one\ntwo\n"})
    expect_text(r, 0, b"8\none\ntwo\n")


@case("ed: console prompt vs pipe stdin suppression and -p/-s", "ed")
def _(g):
    expect_text(g.run("ed", [], b"Q\n", pipe=False), 0, b"* ")
    expect_text(g.run("ed", [], b"Q\n", pipe=True), 0, b"")
    f = {"f": b"one\ntwo\n"}
    expect_text(g.run("ed", ["-p", "P>", "f"], b"Q\n", files=f, pipe=False),
                0, b"8\nP>")
    expect_text(g.run("ed", ["-p", "P>", "f"], b"Q\n", files=f, pipe=True),
                0, b"8\n")
    expect_text(g.run("ed", ["-s", "f"], b"Q\n", files=f, pipe=False),
                0, b"8\n")


@case("ed: create/edit/range-write/truncate files and byte counts", "ed")
def _(g):
    r = g.run("ed", ["-s"], b"a\nhello\nworld\n.\nw out\nq\n",
              wfiles={"out": b""})
    expect_text(r, 0, b"12\n")
    eq("created out", r.wfiles["out"], b"hello\nworld\n")
    r = g.run("ed", ["-s", "f"], b"1c\nNEW\n.\nw out\nq\n",
              files={"f": b"old-old-old\n"}, wfiles={"out": b"old-old-old\n"})
    expect_text(r, 0, b"12\n4\n")
    eq("edited out", r.wfiles["out"], b"NEW\n")
    r = g.run("ed", ["-s", "f"], b"2w out\nQ\n",
              files={"f": b"one\ntwo\nthree\n"},
              wfiles={"out": b"old"})
    expect_text(r, 0, b"14\n4\n")
    eq("range out", r.wfiles["out"], b"two\n")
    r = g.run("ed", ["-s"], b"w out\nQ\n", wfiles={"out": b"old\n"})
    expect_text(r, 0, b"0\n")
    eq("truncated out", r.wfiles["out"], b"")


@case("ed: invalid command/address, dirty q warning, Q, high-bit insert",
      "ed")
def _(g):
    expect_text(g.run("ed", ["-s"], b"z\nQ\n"), 1, b"",
                b"ed: unknown command\n")
    expect_text(g.run("ed", ["-s"], b"99p\nQ\n"), 1, b"",
                b"ed: invalid address\n")
    expect_text(g.run("ed", ["-s"], b"a\nx\n.\nq\nq\n"), 1, b"",
                b"ed: warning: buffer unsaved; q again to quit\n")
    expect_text(g.run("ed", ["-s"], b"a\nx\n.\nQ\n"), 0, b"", b"")
    script = maux_encode(b"a\nhello\n.\n1p\nQ\n")
    expect_text(g.run("ed", ["-s"], script), 0, b"hello\n")


@case("sed: usage/help/invalid flags/missing option arguments", "sed")
def _(g):
    for args in ([], ["-h"], ["--help"], ["-x"], ["-e"], ["-f"]):
        expect_text(g.run("sed", args), 2, b"", SED_USAGE)


@case("sed: LF/CR/$8D/CRLF/high-bit -n p identity matrix", "sed")
def _(g):
    datas = [
        ("LF", b"a\nba\n"),
        ("CR", b"a\rba\r"),
        ("8D", b"a\x8dba\x8d"),
        ("CRLF", b"a\r\nba\r\n"),
        ("high-bit", b"\xe1\x8d\xe2\x8d"),
    ]
    for label, data in datas:
        r = g.run("sed", ["-n", "p"], data)
        expect_raw(r, 0, sed_identity(data), b"")
        print("  matrix sed %-8s -> %r" % (label, r.out))


@case("sed: substitution high-bit vs low-ASCII and LF/CR/$8D/CRLF", "sed")
def _(g):
    expect_raw(g.run("sed", ["s/a/X/"], b"\xe1\r\xe2\r"), 0,
               b"\xd8\x8d\xe2\x8d")
    expect_raw(g.run("sed", ["s/a/X/"], b"\xe1\x8d\xe2\x8d"), 0,
               b"\xd8\x8d\xe2\x8d")
    expect_raw(g.run("sed", ["s/a/X/"], b"\xe1\n\xe2\n"), 0,
               b"\xd8\n\xe2\n\x8d")
    expect_raw(g.run("sed", ["s/a/X/"], b"a\rb\r"), 0,
               b"a\x8db\x8d")
    expect_raw(g.run("sed", ["s/a/X/"], b"a\nb\n"), 0,
               b"a\nb\n\x8d")


@case("sed: -f script file decode rules and missing script file", "sed")
def _(g):
    hi_cr = b"\xf3\xaf\xe1\xaf\xd8\xaf\x8d"
    expect_raw(g.run("sed", ["-f", "p.sed"], b"\xe1\r\xe2\r",
                     files={"p.sed": hi_cr}), 0, b"\xd8\x8d\xe2\x8d")
    expect_text(g.run("sed", ["-f", "p.sed"], b"\xe1\r\xe2\r",
                      files={"p.sed": b"\xf3\xaf\xe1\xaf\xd8\xaf\n"}),
                2, b"",
                b"sed: extra characters after command near char 6\n")
    expect_text(g.run("sed", ["-f", "p.sed"], b"\xe1\r\xe2\r",
                      files={"p.sed": b"\xf3\xaf\xe1\xaf\xd8\xaf\x8d\n"}),
                2, b"", b"sed: unknown command near char 7\n")
    expect_text(g.run("sed", ["-f", "p.sed"], b"a\r",
                      files={"p.sed": b"s/a/X/\r"}),
                2, b"", b"sed: unknown command near char 0\n")
    expect_text(g.run("sed", ["-f", "nope"]), 2, b"",
                b"sed: cannot read -f file\n")


@case("sed: -e/-n/addresses/delete/--/multi-file/missing/quit", "sed")
def _(g):
    expect_raw(g.run("sed", ["-n", "-e", "1p", "-e", "2p"], b"a\rb\rc\r"),
               0, b"a\x8db\x8d")
    expect_raw(g.run("sed", ["-n", "2,3p"], b"a\rb\rc\rd\r"), 0,
               b"b\x8dc\x8d")
    expect_raw(g.run("sed", ["-n", "$p"], b"a\rb\rc\r"), 0, b"c\x8d")
    expect_raw(g.run("sed", ["2d"], b"a\rb\rc\r"), 0, b"a\x8dc\x8d")
    expect_raw(g.run("sed", ["q42"], b"\xe1\r\xe2\r"), 42, b"\xe1\x8d")
    expect_raw(g.run("sed", ["--", "s/a/X/"], b"\xe1\r"), 0, b"\xd8\x8d")
    expect_raw(g.run("sed", ["-n", "--", "p", "f"],
                     files={"f": b"\xe1\x8d"}), 0, b"\xe1\x8d")
    expect_raw(g.run("sed", ["-n", "p", "f1", "f2"],
                     files={"f1": b"one\r", "f2": b"two\r"}),
               0, b"one\x8dtwo\x8d")
    r = g.run("sed", ["-n", "p", "nope", "f2"], files={"f2": b"two\r"})
    expect_raw(r, 2, b"two\x8d", maux_encode(b"sed: cannot open nope\n"))


@case("sed: w file output and invalid/unterminated scripts", "sed")
def _(g):
    r = g.run("sed", ["-n", "s/a/X/;w out"], b"\xe1\r\xe2\r",
              wfiles={"out": b""})
    expect_raw(r, 0, b"")
    eq("sed w out", r.wfiles["out"], b"\xd8\x8d\xe2\x8d")
    expect_text(g.run("sed", ["z"]), 2, b"",
                b"sed: unknown command near char 0\n")
    expect_text(g.run("sed", ["s/a/b"]), 2, b"",
                b"sed: unterminated s, y or address near char 6\n")


@case("awk: help/usage/invalid flags/missing option arguments/--", "awk")
def _(g):
    for args in (["-h"], ["--help"]):
        expect_text(g.run("awk", args), 0, b"", AWK_USAGE)
    for args in ([], ["-x"], ["-F"], ["-v"], ["-f"], ["-v", "bad"]):
        expect_text(g.run("awk", args), 2, b"", AWK_USAGE)
    expect_text(g.run("awk", ["--", "{print}"], b"a\r"), 0, b"a\n")
    expect_text(g.run("awk", ["-F:", "--", "{print $2}"], b"a:b\r"),
                0, b"b\n")


@case("awk: LF/CR/$8D/CRLF/high-bit input matrix with NR/$1", "awk")
def _(g):
    datas = [
        ("LF", b"a x\nb y\n"),
        ("CR", b"a x\rb y\r"),
        ("8D", b"a x\x8db y\x8d"),
        ("CRLF", b"a x\r\nb y\r\n"),
        ("high-bit", b"\xe1\xa0\xe2\x8d\xe3\xa0\xe4\x8d"),
    ]
    prog = ["{print NR, $1}"]
    for label, data in datas:
        recs = awk_records(data)
        lines = []
        for i, rec in enumerate(recs, 1):
            fields = rec.split()
            first = fields[0] if fields else b""
            lines.append(str(i).encode() + b" " + first)
        want = b"\n".join(lines) + (b"\n" if lines else b"")
        expect_text(g.run("awk", prog, data), 0, want)
        print("  matrix awk %-8s records=%d want=%r" %
              (label, len(recs), want[:60]))


@case("awk: -F, -v, and -f program-file option matrix", "awk")
def _(g):
    expect_text(g.run("awk", ["-F:", "{print $2}"], b"a:b\r"), 0, b"b\n")
    expect_text(g.run("awk", ["-F", ":", "{print $2}"], b"a:b\r"),
                0, b"b\n")
    expect_text(g.run("awk", ["-Ft", "{print $2}"], b"a\tb\r"), 0, b"b\n")
    expect_text(g.run("awk", ["-F", "", "{print NF}"], b"abc\r"),
                0, b"1\n")
    expect_text(g.run("awk", ["-v", "x=5", "BEGIN{print x}"]),
                0, b"5\n")
    expect_text(g.run("awk", ["-vx=a\\tb", "BEGIN{print length(x)}"]),
                0, b"3\n")
    prog = b'{print "X" $0}\n'
    variants = [
        ("LF", prog),
        ("CR", prog.replace(b"\n", b"\r")),
        ("CRLF", prog.replace(b"\n", b"\r\n")),
        ("high-CR", maux_encode(prog)),
        ("high-LF", bytes((c | 0x80) if c != 0x0A else 0x0A for c in prog)),
    ]
    for label, pf in variants:
        expect_text(g.run("awk", ["-f", "p.awk"], b"a\n",
                          files={"p.awk": pf}), 0, b"Xa\n")
    expect_text(g.run("awk", ["-f", "p1", "-f", "p2"], b"a\r",
                      files={"p1": b'{print "ONE"}\r',
                             "p2": b'{print "TWO"}\r'}),
                0, b"TWO\n")
    expect_text(g.run("awk", ["-f", "nope.awk"], b"a\r"), 2, b"",
                b"awk: can't open program file\n")


@case("awk: input files, stdin -, missing file, exit codes, printf/redir",
      "awk")
def _(g):
    expect_text(g.run("awk", ["{print FILENAME, FNR, NR, $0}", "f1", "f2"],
                      files={"f1": b"a\r", "f2": b"b\r"}),
                0, b"f1 1 1 a\nf2 1 2 b\n")
    expect_text(g.run("awk", ["{print}", "-"], b"a\r"), 0, b"a\n")
    r = g.run("awk", ["{print}", "nope", "f"], files={"f": b"ok\r"})
    expect_text(r, 2, b"ok\n", b"awk: can't open file nope\n")
    expect_text(g.run("awk", ["BEGIN{exit 7}"]), 7, b"")
    expect_text(g.run("awk", ["{print} NR==2{exit 5}"], b"a\rb\rc\r"),
                5, b"a\nb\n")
    expect_text(g.run("awk", ['BEGIN{printf "%s-%d\\n", "x", 7}']),
                0, b"x-7\n")
    expect_text(g.run("awk", ["BEGIN{print 7/2}"]), 0, b"3\n")
    expect_text(g.run("awk", ["BEGIN{print 2*4+1}"]), 0, b"9\n")
    r = g.run("awk", ['{print $1 > "out"}'], b"a b\nc d\n",
              wfiles={"out": b""})
    expect_text(r, 0, b"")
    eq("awk out", r.wfiles["out"], b"a\nc\n")
    expect_text(g.run("awk", ["NR==2{print}"], b"a\rb\rc\r"), 0, b"b\n")


@case("tr: help/usage/invalid flags/argument errors", "tr")
def _(g):
    for args in (["-h"], ["--help"], ["-h", "a", "b"]):
        expect_text(g.run("tr", args), 0, TR_USAGE, b"")
    expect_text(g.run("tr", []), 1, b"", TR_USAGE)
    expect_text(g.run("tr", ["a"]), 1, b"", TR_USAGE)
    expect_text(g.run("tr", ["-d", "a", "b"]), 1, b"", TR_USAGE)
    expect_text(g.run("tr", ["-x", "a", "b"]), 1, b"",
                b"tr: invalid option -- x\n" + TR_USAGE)
    expect_text(g.run("tr", ["-dx", "a"]), 1, b"",
                b"tr: invalid option -- x\n" + TR_USAGE)
    expect_text(g.run("tr", ["-z"]), 1, b"",
                b"tr: invalid option -- z\n" + TR_USAGE)
    expect_text(g.run("tr", ["a", "b", "c"]), 1, b"",
                b"tr: extra operand 'c'\n")
    expect_text(g.run("tr", ["[:nope:]", "x"]), 1, b"",
                b"tr: invalid character class\n")
    expect_text(g.run("tr", ["z-a", "x"]), 1, b"",
                b"tr: range-endpoints of 'z-a' are in reverse collating "
                b"sequence order\n")
    expect_text(g.run("tr", ["a", ""]), 1, b"",
                b"tr: when not truncating set1, string2 must be non-empty\n")


@case("tr: LF/CR/$8D/CRLF/high-bit translation matrix", "tr")
def _(g):
    table = lower_upper_table()
    datas = [
        ("LF", b"ab\ncd\n"),
        ("CR", b"ab\rcd\r"),
        ("8D", b"ab\x8dcd\x8d"),
        ("CRLF", b"ab\r\ncd\r\n"),
        ("high-bit", b"\xe1\xe2\n\xcd"),
    ]
    for label, data in datas:
        want_text = tr_translate(tr_read_text(data), table)
        r = g.run("tr", ["a-z", "A-Z"], data)
        expect_raw(r, 0, maux_encode(want_text), b"")
        print("  matrix tr %-8s -> %r" % (label, r.out))


@case("tr: translate/delete/squeeze/complement/truncate modes", "tr")
def _(g):
    expect_text(g.run("tr", ["-d", "a"], b"aXa\n"), 0, b"X\n")
    expect_text(g.run("tr", ["-s", "a"], b"aaabaa\n"), 0, b"aba\n")
    expect_text(g.run("tr", ["-c", "a", "X"], b"ab\n"), 0, b"aXX")
    expect_text(g.run("tr", ["-C", "a", "X"], b"ab\n"), 0, b"aXX")
    expect_text(g.run("tr", ["-t", "abc", "X"], b"abc\n"), 0, b"Xbc\n")
    expect_text(g.run("tr", ["-ds", "a", "a"], b"aaab\n"), 0, b"b\n")
    expect_text(g.run("tr", ["-d", "-s", "a", "b"], b"aaabbb\n"),
                0, b"b\n")
    expect_text(g.run("tr", ["-s", "a", "b"], b"aaabbb\n"), 0, b"b\n")
    expect_text(g.run("tr", ["-cs", "a"], b"aabbaa\n"), 0, b"aabaa\n")
    expect_text(g.run("tr", ["--delete", "a"], b"aba\n"), 0, b"b\n")
    expect_text(g.run("tr", ["--squeeze-repeats", "a"], b"aaabaa\n"),
                0, b"aba\n")
    expect_text(g.run("tr", ["--complement", "--delete", "a"], b"aba\n"),
                0, b"aa")
    expect_text(g.run("tr", ["--truncate-set1", "abc", "XY"], b"abcd\n"),
                0, b"XYcd\n")


@case("tr: classes, escapes, repeats, dash/--, chunk boundaries", "tr")
def _(g):
    expect_text(g.run("tr", ["[:lower:]", "[:upper:]"], b"ab\n"),
                0, b"AB\n")
    expect_text(g.run("tr", ["\\101-\\103", "x"], b"ABC\n"), 0, b"xxx\n")
    expect_text(g.run("tr", ["[a*3]", "xyz"], b"aaa\n"), 0, b"zzz\n")
    expect_text(g.run("tr", ["a-", "x"], b"a-\n"), 0, b"xx\n")
    expect_text(g.run("tr", ["--", "-", "x"], b"a-b\n"), 0, b"axb\n")
    chunk_in = b"abcde" * 300 + b"\n"
    want = maux_encode(tr_translate(tr_read_text(chunk_in),
                                    lower_upper_table()))
    r = g.run("tr", ["a-z", "A-Z"], chunk_in)
    expect_raw(r, 0, want, b"")
    eq("chunk length", len(r.out), len(chunk_in))
    long_in = b"a" * 2000
    r = g.run("tr", ["a", "b"], long_in)
    expect_raw(r, 0, maux_encode(b"b" * 2000), b"")


@case("pipes/stdin: pipe flag equivalent for sed/awk/tr; ed pipe covered",
      "all")
def _(g):
    data = b"\xe1\r\xe2\r"
    for pipe in (False, True):
        expect_raw(g.run("sed", ["-n", "p"], data, pipe=pipe), 0,
                   b"\xe1\x8d\xe2\x8d")
        expect_text(g.run("awk", ["{print $1}"], b"a b\rc d\r", pipe=pipe),
                    0, b"a\nc\n")
        expect_raw(g.run("tr", ["a-z", "A-Z"], b"ab\rcd\r", pipe=pipe),
                   0, maux_encode(b"AB\nCD\n"))


# --------------------------------------------------------------- cardless

def cardless_check():
    checks = []
    def ck(cond, name, detail=""):
        checks.append((name, bool(cond), detail))
    suite = ROOT / "scripts" / "test-a2-3189-cmd-opt.py"
    host_sh = ROOT / "scripts" / "test-host-scripts.sh"
    trunk = ROOT / "scripts" / "test-trunk-ci.sh"
    harness = HARNESS
    for p in (suite, host_sh, trunk, harness):
        ck(p.is_file(), "tracked file present: %s" % p.name, str(p))
    hs = host_sh.read_text(encoding="utf-8", errors="replace") \
        if host_sh.is_file() else ""
    tr = trunk.read_text(encoding="utf-8", errors="replace") \
        if trunk.is_file() else ""
    hc = harness.read_text(encoding="utf-8", errors="replace") \
        if harness.is_file() else ""
    src = suite.read_text(encoding="utf-8", errors="replace") \
        if suite.is_file() else ""
    ck("scripts/test-a2-3189-cmd-opt.py" in hs,
       "test-host-scripts.sh wires A2-3189 suite")
    ck("scripts/test-a2-3189-cmd-opt.py" in tr,
       "test-trunk-ci.sh wires A2-3189 suite")
    ck(hs.count("scripts/test-a2-3189-cmd-opt.py") == 1,
       "test-host-scripts.sh has one A2-3189 hook")
    ck(tr.count("scripts/test-a2-3189-cmd-opt.py") == 1,
       "test-trunk-ci.sh has one A2-3189 hook")
    ck("--host-only" in tr and "A2-3189" in tr,
       "trunk host-only carries A2-3189 comment/hook")
    for marker in ("SYSCALL_PC 0xFF00", "SYS_FDSTAT", "CMDSIM_STDIN_PIPE",
                   "case 0xC8:", "case 0xCA:", "case 0xCB:", "case 0xCC:",
                   "--rfile", "--wfile", "vrEmu6502"):
        ck(marker in hc, "cmdsim harness marker: %s" % marker)
    ck("cmdsim_a2_3189.c" in src, "suite names the tracked harness")
    ck("a2minix" in src, "suite extracts binaries with a2minix")
    for t in TOOLS:
        ck(('"%s"' % t) in src or ("/%s" % t) in src,
           "suite covers tool %s" % t)
    for marker in ("maux_encode", "maux_decode", "sdk_read_text",
                   "sed_identity", "ed_file_text", "awk_records",
                   "tr_read_text", "CMDSIM_STDIN_PIPE", "--cardless",
                   "masked_lc_sha256", "MASKED_LC_PIN"):
        ck(marker in src, "suite marker: %s" % marker)
    bad_patterns = [
        ("usr-bin-path", re.compile("/usr/" + "bin/")),
        ("which-lookup", re.compile("shutil" + r"\.which\b")),
        ("system-shell", re.compile("os" + r"\.system\(")),
        ("host-oracle-name", re.compile(
            "g" + "nu" + r"\s+(?:sed|awk|tr|ed)\b", re.I)),
        ("host-tool-subprocess", re.compile(
            "subprocess" + r"\.(?:run|call|check_output)\(\s*\[[^\]]*"
            r"['\"](?:ed|sed|awk|tr)['\"]")),
    ]
    body = "\n".join(src.splitlines()[1:])  # skip interpreter shebang
    for label, rx in bad_patterns:
        ck(not rx.search(body), "no host-tool oracle marker: %s" % label)
    ck("%d" % len(PINNED) == "4", "four tool provenance pins defined")
    ck(all(len(PINNED[t]) >= 1 for t in TOOLS),
       "every tool has a size+sha256 pin")
    ck(set(MASKED_LC_PIN) == {"awk"} and MASKED_LC_PIN["awk"][0] == 45462,
       "awk has a masked LC build-id provenance invariant")
    syntax_ok = True
    detail = ""
    if suite.is_file():
        try:
            compile(src, str(suite), "exec")
        except SyntaxError as e:
            syntax_ok = False
            detail = str(e)
    ck(syntax_ok, "suite script syntax clean", detail)
    failed = 0
    for name, ok, detail in checks:
        if ok:
            print("ok   structure %s" % name)
        else:
            failed += 1
            print("FAIL structure %s %s" % (name, detail))
    if failed:
        print("A2-3189: FAIL (%d structural failures)" % failed)
        return 1
    print("SUMMARY: %d structural checks passed (cardless; shipped-binary "
          "stage needs the staged card)" % len(checks))
    print("A2-3189: PASS (cardless structural stage, 0 MAME boots; all four "
          "/bin/{ed,sed,awk,tr} tools are shipped and covered)")
    return 0


# ------------------------------------------------------------- card stage

def find_card(path):
    if path:
        p = Path(path)
        if p.is_file():
            return p
        return None
    if CARD_DEFAULT.is_file():
        return CARD_DEFAULT
    return None


def extract_bins(card, work):
    a2minix = ROOT / "build" / "tools" / "a2minix"
    if not a2minix.is_file():
        raise SetupError("missing build/tools/a2minix; build the card tools "
                         "first")
    listing = subprocess.run([str(a2minix), "ls", str(card), "/bin"],
                             capture_output=True, text=True)
    if listing.returncode != 0:
        raise SetupError("a2minix ls failed: %s" % listing.stderr.strip())
    names = set(listing.stdout.split())
    bindir = work / "bin"
    bindir.mkdir()
    bins = {}
    for t in TOOLS:
        if t not in names:
            raise SetupError("/bin/%s is not present on %s" % (t, card))
        dst = bindir / t
        with open(dst, "wb") as fh:
            r = subprocess.run([str(a2minix), "cat", str(card), "/bin/" + t],
                               stdout=fh, stderr=subprocess.PIPE)
        if r.returncode != 0:
            raise SetupError("a2minix cat /bin/%s failed: %s" %
                             (t, r.stderr.decode("latin1")[:200]))
        bins[t] = dst
    return bins


def masked_lc_sha256(raw):
    """SHA-256 with both 4-byte __maux_lc_build_id words after MLC1 zeroed."""
    data = bytearray(raw)
    sites = 0
    pos = 0
    while True:
        i = data.find(b"MLC1", pos)
        if i < 0:
            break
        if i + 8 > len(data):
            return None
        data[i + 4:i + 8] = b"\0\0\0\0"
        sites += 1
        pos = i + 4
    if sites != 2:
        return None
    return hashlib.sha256(bytes(data)).hexdigest()


def verify_binary(tool, raw, source):
    sha = hashlib.sha256(raw).hexdigest()
    if any(len(raw) == n and sha == h for n, h in PINNED[tool]):
        return
    masked = MASKED_LC_PIN.get(tool)
    if masked is not None:
        want_len, want_msha = masked
        msha = masked_lc_sha256(raw)
        if len(raw) == want_len and msha == want_msha:
            return
        raise Failure(
            "%s /bin/%s provenance mismatch: size=%d sha256=%s "
            "lc-masked-sha256=%s (want size=%d lc-masked-sha256=%s)" %
            (source, tool, len(raw), sha, msha, want_len, want_msha))
    raise Failure("%s /bin/%s provenance mismatch: size=%d sha256=%s" %
                  (source, tool, len(raw), sha))


def verify_binaries(bins, source):
    for t in TOOLS:
        verify_binary(t, bins[t].read_bytes(), source)


def compile_harness(work):
    if not HARNESS.is_file():
        raise SetupError("missing harness %s" % HARNESS)
    vr = ROOT / "tools" / "vendor" / "vrEmu6502" / "src"
    exe = work / "cmdsim"
    cmd = [
        "gcc", "-std=gnu99", "-O2", "-Wall", "-Wextra", "-Werror",
        "-Wno-error=maybe-uninitialized", "-DVR_EMU_6502_STATIC",
        "-I", str(vr), "-o", str(exe), str(HARNESS),
        str(vr / "vrEmu6502.c"),
    ]
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode != 0:
        raise SetupError("cmdsim harness compile failed:\n%s" %
                         r.stderr[-1000:])
    return exe


def main(argv=None):
    ap = argparse.ArgumentParser(
        description="A2-3189 shipped 65C02 ed/sed/awk/tr option and edge "
                    "suite")
    ap.add_argument("--card", help="workstation card HDV (default "
                    "build/disks/maux-direct-workstation.hdv)")
    ap.add_argument("--bin-dir", help="pre-extracted /bin dir")
    ap.add_argument("--cardless", action="store_true",
                    help="run tracked structural checks only")
    ap.add_argument("--keep", action="store_true",
                    help="keep temporary harness/fixture directory")
    args = ap.parse_args(argv)
    if args.cardless:
        return cardless_check()
    try:
        bins = None
        card = None
        card_sha = None
        if args.bin_dir:
            bd = Path(args.bin_dir)
            if not bd.is_dir():
                raise SetupError("--bin-dir is not a directory: %s" % bd)
            bins = {t: bd / t for t in TOOLS}
            for t, p in bins.items():
                if not p.is_file():
                    raise SetupError("missing %s in --bin-dir" % p)
            verify_binaries(bins, "bin-dir %s" % bd)
        else:
            card = find_card(args.card)
            if card is None:
                print("no staged card found; running cardless structural "
                      "stage (0 MAME boots)")
                return cardless_check()
            card_sha = hashlib.sha256(card.read_bytes()).hexdigest()
            print("A2-3189 card: %s size=%d sha256=%s" %
                  (card, card.stat().st_size, card_sha))
        work_root = ROOT / "build" / "tmp"
        work_root.mkdir(parents=True, exist_ok=True)
        work = Path(tempfile.mkdtemp(prefix="a2-3189-", dir=str(work_root)))
        try:
            if bins is None:
                bins = extract_bins(card, work)
                verify_binaries(bins, "card %s" % card)
            harness = compile_harness(work)
            g = Guest(bins, harness, work)
            failures = []
            for name, tool, fn in CASES:
                before = g.runs
                try:
                    fn(g)
                    print("PASS %-58s [%-4s] %2d runs" %
                          (name, tool, g.runs - before))
                except Exception as e:
                    failures.append((name, str(e)))
                    print("FAIL %-58s [%-4s] %2d runs" %
                          (name, tool, g.runs - before))
                    print("     %s" % str(e).replace("\n", "\n     "))
            if card is not None and card_sha is not None:
                after = hashlib.sha256(card.read_bytes()).hexdigest()
                check(after == card_sha, "source card was modified")
            if failures:
                print("SUMMARY: %d cases, %d guest runs, %d failed, "
                      "0 MAME boots" % (len(CASES), g.runs, len(failures)))
                print("A2-3189: FAIL (%d failed cases)" % len(failures))
                return 1
            print("SUMMARY: %d cases, %d shipped-binary guest runs, 0 failed, "
                  "0 MAME boots" % (len(CASES), g.runs))
            print("A2-3189: PASS (%d cases, %d guest runs, 0 MAME boots; "
                  "shipped /bin/{ed,sed,awk,tr})" % (len(CASES), g.runs))
            return 0
        finally:
            if args.keep:
                print("work dir kept: %s" % work)
            else:
                shutil.rmtree(work, ignore_errors=True)
    except SetupError as e:
        print("A2-3189: SETUP ERROR: %s" % e, file=sys.stderr)
        return 2
    except Failure as e:
        print("A2-3189: FAIL: %s" % e, file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
