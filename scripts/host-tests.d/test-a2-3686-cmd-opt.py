#!/usr/bin/env python3
"""A2-3686: shipped 65C02 command option/edge suite for /bin/sha256sum.

Covers the shipped /bin/sha256sum on maux-direct-workstation.hdv, which
previously had no dedicated option/edge host suite:
  * sbase ARGBEGIN option parsing (-b/-t ignored, -c check mode, clusters,
    repeated -c, -- terminator, lone -, option parsing stops at the first
    operand, unknown options and --help print usage and exit 1).
  * Normal digest mode: no-operand stdin, "-" stdin operand, named files,
    path operands echoed as typed while MLI lookup is case-insensitive,
    multiple operands with stdout/stderr ordering and accumulated rc 1,
    repeated "-" EOF behavior, and missing-file diagnostics.
  * stdin/pipe binary pass-through (A2-3761: sha256sum calls
    maux_set_binary(0, 1), so fd 0 hashes the exact input bytes without
    the Apple II high-bit/CR text transform) vs raw fd >= 3 file bytes,
    covering all 256 byte values, embedded NULs, CR/LF/CRLF and
    high-bit data ($8A/$8D/$FF), in both offload-enabled and
    WOZIX_NO_OFFLOAD=1 software paths.
  * Check mode (-c): LF, CR-only, CRLF, unterminated final lines and
    high-bit Apple II CR ($8D) list bytes.  Named list files are read
    raw through fd >= 3 (getline splits only on LF, so a CR-only named
    list silently processes only its first line); stdin lists pass
    through fd 0 text decoding and split both LF and CR/$8D records.
  * Check line grammar: 64-hex digest field, space+space or space+star
    separators, malformed counts, invalid hex vs mismatch precedence
    (first mismatching byte returns FAILED before validating later hex),
    missing listed files, empty filenames, missing list-file fopen
    diagnostics, and singular/plural summary ordering.
  * Read-error diagnostics for both normal and check paths.
  * SHA_CAP / COGS_HASH_MAX boundary at 2045/2046 bytes, streaming and
    chunked reads, and the CoGS offload fallback trace (exact env values,
    reason precedence offload_disabled > too_large > no_card, trace
    ordering across operands, and suppression in check mode).

The suite extracts the actual shipped 65C02 /bin/sha256sum from the
staged maux-direct-workstation.hdv with build/tools/a2minix, pins size +
SHA-256 provenance, compiles the tracked $FF00 cmdsim harness
(os/maux/direct/test/cmdsim_a2_3188.c -- chosen because it implements
SYS_KSTAT op3, --env, --rfile, --read-error and --read-chunk hooks used
by the shipped binary) with vendored vrEmu6502 under -Werror, and runs
every fixture under vrEmu6502.  Exit status, stdout and stderr bytes are
compared against independent source-derived Python models; SHA-256
digests come from Python's standard hashlib (FIPS 180-4 reference), not
from a host command-line utility.  No host GNU utility is used as an
oracle.  The tests execute only HOST simulation (0 MAME boots, 0 Docker,
0 physical-host access).

The cardless structural stage (--cardless) validates tracked wiring,
compiles the cmdsim harness and self-checks the models; without a staged
card this mode reports SKIP (never PASS) and runs 0 guest binaries.  A
normal run without a staged card fails closed (exit 2).

Usage: test-a2-3686-cmd-opt.py [--card HDV] [--bin-dir DIR]
                               [--cardless] [--keep]
"""
import argparse
import hashlib
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
CARD_DEFAULT = ROOT / "build" / "disks" / "maux-direct-workstation.hdv"
HARNESS = ROOT / "os" / "maux" / "direct" / "test" / "cmdsim_a2_3188.c"
TOOL = "sha256sum"

# Shipped binary on the staged workstation card (size, sha256).  This is
# a provenance pin, not the behavioral oracle.
PINNED = {
    TOOL: (
        # A2-3796 over A2-3761: base 2d309d07 libmaux + ports/sbase/patches/0015
        # (sha256main sets maux_set_binary(0, 1) for raw binary stdin),
        # plus s1_exec FIFO page/counted rewrite (+96 B text, 0 B BSS/data),
        # plus A2-3896 Slot-1 streaming 2048 B aligned read chunk (+2 B BSS),
        # plus A2-4030/A2-3984 shared WPU plane gate via offload.c (size unchanged).
        38264,
        "c12ca4b995a4b4ec370653d3e919762b5aae9fcc2acdefb9a540b1574e62c82b",  # pin-ok: A2-4030/A2-3984 shipped /bin/sha256sum provenance refresh
    ),
}

MAX_CYCLES = 20_000_000
# CoGS one-shot / software streaming probe cap (A2-3896 keeps this; the
# Slot-1 hardware stream reads 2048 B chunks for 512-byte Minix2 alignment).
SHA_CAP = 2046
COGS_HASH_MAX = 2045


class Failure(AssertionError):
    pass


class SetupError(RuntimeError):
    pass


class Result:
    def __init__(self, rc, out, err, cycles):
        self.rc = rc
        self.out = out
        self.err = err
        self.cycles = cycles


def check(cond, msg):
    if not cond:
        raise Failure(msg)


def eq(what, got, want):
    if got != want:
        raise Failure("%s mismatch:\n  got  %r\n  want %r" %
                      (what, got, want))


# --------------------------------------------------------------- byte helpers

def latin1(value):
    if isinstance(value, bytes):
        return value
    return str(value).encode("latin1")


def maux_text(text):
    """fd 0-2 text output: LF/CR -> $8D, every byte high-bit set."""
    raw = latin1(text)
    return bytes(((0x0D if c in (0x0A, 0x0D) else c) | 0x80) for c in raw)


def decode_fd0_text(data):
    """rw.c text read on fd 0: mask bit 7, map CR ($0D) to LF."""
    return bytes((0x0A if (b & 0x7F) == 0x0D else (b & 0x7F)) for b in data)


def sha256_hex(data):
    return hashlib.sha256(data).hexdigest()


def norm_name(name):
    """cmdsim mli_path: mask bit 7, keep final '/' segment, uppercase."""
    raw = latin1(name)
    out = bytearray()
    for b in raw:
        b &= 0x7F
        if b == 0x2F:  # '/'
            out.clear()
        else:
            out.append(b)
    return bytes(out).upper().decode("latin1")


def hexdec(c):
    if 0x30 <= c <= 0x39:
        return c - 0x30
    if 0x41 <= c <= 0x46:
        return c - 0x41 + 10
    if 0x61 <= c <= 0x66:
        return c - 0x61 + 10
    return -1


def mdcheckline(field, digest):
    """crypt.c mdcheckline: hex pair decode, then compare byte-by-byte.

    A valid hex pair that mismatches returns 0 (FAILED) immediately, so
    later non-hex characters are not inspected.  An invalid/non-hex pair
    before any mismatch returns -1 (improperly formatted line).
    """
    for i in range(32):
        p = 2 * i
        b1 = hexdec(field[p]) if p < len(field) else -1
        if b1 < 0:
            return -1
        b2 = hexdec(field[p + 1]) if p + 1 < len(field) else -1
        if b2 < 0:
            return -1
        if ((b1 << 4) | b2) != digest[i]:
            return 0
    return 1


def getline_split(data):
    """getdelim(..., '\\n'): keep trailing LF, no empty line after final LF."""
    lines = []
    pos = 0
    while pos < len(data):
        nl = data.find(b"\n", pos)
        if nl < 0:
            lines.append(data[pos:])
            break
        lines.append(data[pos:nl + 1])
        pos = nl + 1
    return lines


def env_map(envs):
    env = {}
    for spec in envs or ():
        k, _, v = spec.partition("=")
        env[k] = v
    return env


def offload_enabled(envs):
    env = env_map(envs)
    if env.get("WOZIX_NO_OFFLOAD") == "1":
        return False
    if env.get("WOZIX_OFFLOAD") == "0":
        return False
    return True


def offload_reason(envs, nbytes):
    """cogs_sha256_offer reason order for the cardless cmdsim target."""
    if not offload_enabled(envs):
        return "offload_disabled"
    if nbytes > COGS_HASH_MAX:
        return "too_large"
    return "no_card"


def trace_enabled(envs):
    return env_map(envs).get("WOZIX_OFFLOAD_TRACE") == "1"


def parse_args(args):
    """sbase ARGBEGIN for sha256sum: returns (check_mode, operands, usage)."""
    check_mode = False
    i = 0
    while i < len(args):
        tok = args[i]
        if len(tok) < 2 or tok[0] != "-":
            break
        if tok == "--":
            i += 1
            break
        for ch in tok[1:]:
            if ch in ("b", "t"):
                continue
            if ch == "c":
                check_mode = True
                continue
            return (False, [], True)
        i += 1
    return (check_mode, list(args[i:]), False)


# ------------------------------------------------------------- source models

def model_check(operands, stdin, files, read_errors):
    """Source model for cryptcheck/mdchecklist/cryptsum (sha256sum -c)."""
    out = bytearray()
    err = bytearray()
    formatsucks = 0
    noread = 0
    nonmatch = 0
    ret = 0
    stdin_used = False

    def process_list(data, list_key=None, list_display="-"):
        nonlocal formatsucks, noread, nonmatch, ret
        if list_key is not None and list_key in read_errors:
            # A2-3724 CHK-02: first list read fails; diagnose and exit 1
            # (read chunking at 64 B means a later chunk could also fail,
            # but the injected error fails every read of this name).
            err.extend(maux_text(
                "sha256sum: read error: %s: %s\n"
                % (list_display, read_errors[list_key])))
            ret = 1
            return
        for line in getline_split(data):
            if len(line) > 191:
                # A2-3724 CHK-01: 192 B reader cap (incl. LF); overlong
                # lines are improperly formatted, never opened truncated.
                formatsucks += 1
                continue
            sp = line.find(b" ")
            if sp < 0 or sp + 1 >= len(line) or line[sp + 1] not in (0x20, 0x2A):
                formatsucks += 1
                continue
            if sp != 64:
                formatsucks += 1
                continue
            field = line[:64]
            rest = line[sp + 2:]
            end = len(rest)
            for term in (0x0A, 0x0D):
                k = rest.find(bytes((term,)))
                if k >= 0 and k < end:
                    end = k
            name_bytes = rest[:end]
            name = name_bytes.decode("latin1")
            key = norm_name(name)
            if len(name_bytes) > 64:
                # Guest MLI paths cap at 64 B (maux_mkpath): a >64 B name
                # that passed the reader cap fails open, never hashes.
                err.extend(maux_text(
                    "sha256sum: open %s: No such file or directory\n" % name))
                noread += 1
                continue
            if key not in files:
                err.extend(maux_text(
                    "sha256sum: open %s: No such file or directory\n" % name))
                noread += 1
                continue
            if key in read_errors:
                err.extend(maux_text(
                    "sha256sum: %s: read error: %s\n" %
                    (name, read_errors[key])))
                noread += 1
                continue
            digest = hashlib.sha256(files[key]).digest()
            r = mdcheckline(field, digest)
            if r == 1:
                out.extend(maux_text("%s: OK\n" % name))
            elif r == 0:
                out.extend(maux_text("%s: FAILED\n" % name))
                nonmatch += 1
            else:
                formatsucks += 1

    if not operands:
        process_list(decode_fd0_text(stdin))
        stdin_used = True
    else:
        for op in operands:
            if op == "-":
                if stdin_used:
                    data = b""
                else:
                    data = decode_fd0_text(stdin)
                    stdin_used = True
                process_list(data)
                continue
            key = norm_name(op)
            if key not in files:
                err.extend(maux_text(
                    "sha256sum: fopen %s: No such file or directory\n" % op))
                ret = 1
                continue
            process_list(files[key], list_key=key, list_display=op)

    if formatsucks:
        err.extend(maux_text(
            "sha256sum: %d improperly formatted line%s\n" %
            (formatsucks, "s" if formatsucks > 1 else "")))
        ret = 1
    if noread:
        err.extend(maux_text(
            "sha256sum: %d listed file%s could not be read\n" %
            (noread, "s" if noread > 1 else "")))
        ret = 1
    if nonmatch:
        err.extend(maux_text(
            "sha256sum: %d computed checksum%s did NOT match\n" %
            (nonmatch, "s" if nonmatch > 1 else "")))
        ret = 1
    return (ret, bytes(out), bytes(err))


def model_normal(operands, stdin, files, envs, read_errors):
    """Source model for sha256main/sha256sum_fd/cogs_sha_trace."""
    out = bytearray()
    err = bytearray()
    ret = 0
    stdin_used = False
    trace = trace_enabled(envs)

    def consume(display, data, read_error=None):
        nonlocal ret
        if read_error is not None:
            err.extend(maux_text(
                "sha256sum: %s: read error: %s\n" % (display, read_error)))
            ret = 1
            return
        if trace:
            err.extend(maux_text(
                "sha256sum: %s: backend=sw reason=%s\n" %
                (display, offload_reason(envs, len(data)))))
        out.extend(maux_text(
            "%s  %s\n" % (sha256_hex(data), display)))

    def consume_stdin():
        nonlocal stdin_used
        if stdin_used:
            return b""
        stdin_used = True
        # A2-3761 (gh#48): normal digest mode sets fd 0 binary with
        # maux_set_binary(0, 1), so stdin bytes are hashed verbatim.
        return stdin

    if not operands:
        consume("<stdin>", consume_stdin())
    else:
        for op in operands:
            if op == "-":
                consume("<stdin>", consume_stdin())
                continue
            key = norm_name(op)
            if key not in files:
                err.extend(maux_text(
                    "sha256sum: open %s: No such file or directory\n" % op))
                ret = 1
                continue
            consume(op, files[key], read_errors.get(key))
    return (ret, bytes(out), bytes(err))


def model(args, stdin=b"", files=None, envs=(), read_errors=None):
    files_n = {}
    for k, v in (files or {}).items():
        files_n[norm_name(k)] = v
    rerr = {}
    for k, v in (read_errors or {}).items():
        rerr[norm_name(k)] = v
    check_mode, operands, usage = parse_args(list(args))
    if usage:
        return (1, b"", maux_text("usage: sha256sum [-c] [file ...]\n"))
    if check_mode:
        return model_check(operands, stdin, files_n, rerr)
    return model_normal(operands, stdin, files_n, envs, rerr)


def self_check_models():
    eq("sha256 empty vector", sha256_hex(b""),
       "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855")
    eq("sha256 abc vector", sha256_hex(b"abc"),
       "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad")
    eq("fd0 check-list decode masks bit7/maps CR",
       decode_fd0_text(b"a\rb\x8dc\n\xff"), b"a\nb\nc\n\x7f")
    bin_all = bytes(range(256)) + b"\x00\r\n\r\n\x8a\x8d\xff"
    eq("normal stdin binary raw model",
       model([], stdin=bin_all)[1],
       maux_text("%s  <stdin>\n" % sha256_hex(bin_all)))
    eq("maux text encode", maux_text("a\nb\r"), b"\xe1\x8d\xe2\x8d")
    eq("parse -bc", parse_args(["-bc"]), (True, [], False))
    eq("parse -- -b", parse_args(["--", "-b"]), (False, ["-b"], False))
    eq("parse --help usage", parse_args(["--help"]), (False, [], True))
    eq("parse operand stops options", parse_args(["list", "-c"]),
       (False, ["list", "-c"], False))
    expect_usage = model(["-h"])
    eq("model -h", expect_usage,
       (1, b"", maux_text("usage: sha256sum [-c] [file ...]\n")))
    d_abc = sha256_hex(b"abc\n")
    d_empty = sha256_hex(b"")
    two = ("%s  abc\n%s  empty\n" % (d_abc, d_empty)).encode()
    fixtures = {"ABC": b"abc\n", "EMPTY": b""}
    cr = two.replace(b"\n", b"\r")
    eq("model stdin CR list splits", model(["-c"], cr, fixtures),
       (0, maux_text("abc: OK\nempty: OK\n"), b""))
    eq("model file CR list first line only",
       model(["-c", "list"], b"", {"LIST": cr, **fixtures}),
       (0, maux_text("abc: OK\n"), b""))
    eq("model high-bit stdin CR list",
       model(["-c"], maux_text(two), fixtures),
       (0, maux_text("abc: OK\nempty: OK\n"), b""))
    eq("model mismatch before invalid returns FAILED",
       model(["-c", "list"], b"",
             {"LIST": ("00" + "z" * 62 + "  abc\n").encode(),
              "ABC": b"abc\n"}),
       (1, maux_text("abc: FAILED\n"),
        maux_text("sha256sum: 1 computed checksum did NOT match\n")))
    eq("reason disabled", offload_reason(["WOZIX_NO_OFFLOAD=1"], 10),
       "offload_disabled")
    eq("reason too_large", offload_reason(["WOZIX_OFFLOAD_TRACE=1"], 2046),
       "too_large")
    eq("reason no_card", offload_reason([], 2045), "no_card")
    eq("reason disabled precedes too_large",
       offload_reason(["WOZIX_NO_OFFLOAD=1"], 2046), "offload_disabled")
    eq("env exactness disabled",
       offload_enabled(["WOZIX_NO_OFFLOAD=01", "WOZIX_OFFLOAD=00"]), True)
    eq("env exactness trace", trace_enabled(["WOZIX_OFFLOAD_TRACE=01"]), False)


# --------------------------------------------------------------- cases

CASES = []


def case(name):
    def deco(fn):
        CASES.append((name, fn))
        return fn
    return deco


def expect(g, label, args=(), stdin=b"", files=None, envs=(),
           fail_read=(), read_chunk=None):
    files = dict(files or {})
    envs = list(envs)
    read_errors = {norm_name(n): "Input/output error" for n in fail_read}
    res = g.run(args=args, stdin=stdin, files=files, envs=envs,
                fail_read=fail_read, read_chunk=read_chunk)
    want = model(args, stdin=stdin, files=files, envs=envs,
                 read_errors=read_errors)
    eq("%s [args=%r]" % (label, list(args)),
       (res.rc, res.out, res.err), want)
    return res


@case("option parser: -b/-t/-c clusters, --, dashes, usage rc 1")
def case_options(g):
    d_abc = sha256_hex(b"abc\n")
    good_list = ("%s  abc\n" % d_abc).encode()
    fixtures = {"LIST": good_list, "ABC": b"abc\n"}
    for label, args, stdin, files in (
        ("-h usage", ["-h"], b"", {}),
        ("--help usage", ["--help"], b"", {}),
        ("-x usage", ["-x"], b"", {}),
        ("-w usage", ["-w"], b"", {}),
        ("-cX cluster usage", ["-cX"], b"", {}),
        ("-bcx cluster usage", ["-bcx"], b"", {}),
        ("-b ignored", ["-b"], b"abc\n", {}),
        ("-t ignored", ["-t"], b"abc\n", {}),
        ("-bt cluster", ["-bt"], b"abc\n", {}),
        ("-bc cluster check", ["-bc"], good_list, {"ABC": b"abc\n"}),
        ("-cb cluster check", ["-cb"], good_list, {"ABC": b"abc\n"}),
        ("repeated -c check", ["-c", "-c"], good_list, {"ABC": b"abc\n"}),
        ("bare -- reads stdin", ["--"], b"abc\n", {}),
        ("-- - stdin", ["--", "-"], b"abc\n", {}),
        ("-- -b operand", ["--", "-b"], b"", {}),
        ("lone - stdin", ["-"], b"abc\n", {}),
        ("operand stops options", ["list", "-c"], b"", fixtures),
    ):
        expect(g, label, args, stdin=stdin, files=files)


@case("stdin/file/pipe raw, mixed operands, repeated dash, path echo")
def case_transport(g):
    raw = b"a\r\nb\x8dc\n\xff\n\x00end"
    small = b"abc\n"
    expect(g, "no-operand stdin raw bytes", [], stdin=raw)
    expect(g, "dash operand stdin raw bytes", ["-"], stdin=raw)
    expect(g, "file operand raw bytes", ["f"], files={"F": raw})
    expect(g, "stdin LF-only", [], stdin=small)
    expect(g, "file LF-only", ["f"], files={"F": small})
    expect(g, "mixed missing+ok+stdin+missing",
           ["nosuch", "f", "-", "f", "nosuch2"], stdin=small,
           files={"F": raw})
    expect(g, "two dash operands second EOF empty", ["-", "-"], stdin=small)
    expect(g, "path operand echoed as typed", ["sub/f"], files={"F": raw})
    expect(g, "missing single operand", ["nosuch"])
    expect(g, "file then dash", ["f", "-"], stdin=small, files={"F": raw})


@case("binary stdin raw: all 256 bytes, NUL, CR/LF/CRLF, high-bit (A2-3761)")
def case_binary_stdin(g):
    fixture = bytes(range(256)) + b"\x00\x00nul\r\n\x0d\x0a\x8a\x8d\xff\x80"
    for label, args, stdin, files in (
        ("no operand", [], fixture, {}),
        ("dash operand", ["-"], fixture, {}),
        ("file operand", ["bin"], b"", {"BIN": fixture}),
        ("two dash operands", ["-", "-"], fixture, {}),
        ("file then dash", ["bin", "-"], fixture, {"BIN": fixture}),
        ("dash then file", ["-", "bin"], fixture, {"BIN": fixture}),
    ):
        for envs in ((), ("WOZIX_NO_OFFLOAD=1",), ("WOZIX_OFFLOAD=0",)):
            expect(g, "%s env=%r" % (label, envs), args, stdin=stdin,
                   files=files, envs=envs)
    # Pin the raw-vs-text distinction explicitly: a translated byte stream
    # would hash differently.
    raw_digest = sha256_hex(fixture)
    decoded_digest = sha256_hex(decode_fd0_text(fixture))
    eq("fixture catches fd0 translation", raw_digest == decoded_digest, False)


@case("check mode: LF, CR-only, CRLF, high-bit CR/LF list differential")
def case_check_endings(g):
    d_abc = sha256_hex(b"abc\n")
    d_empty = sha256_hex(b"")
    good = ("%s  abc\n" % d_abc).encode()
    two = ("%s  abc\n%s  empty\n" % (d_abc, d_empty)).encode()
    fixtures = {"ABC": b"abc\n", "EMPTY": b""}
    cr_only = two.replace(b"\n", b"\r")
    crlf = two.replace(b"\n", b"\r\n")
    high_cr = maux_text(two)
    high_lf = bytes((c | 0x80) for c in two)
    expect(g, "stdin LF single", ["-c"], stdin=good, files={"ABC": b"abc\n"})
    expect(g, "file LF single", ["-c", "list"], files={"LIST": good,
                                                       "ABC": b"abc\n"})
    expect(g, "stdin LF two", ["-c"], stdin=two, files=fixtures)
    expect(g, "file LF two", ["-c", "list"], files={"LIST": two, **fixtures})
    expect(g, "stdin CR-only two splits", ["-c"], stdin=cr_only, files=fixtures)
    expect(g, "file CR-only two first line only pin", ["-c", "list"],
           files={"LIST": cr_only, **fixtures})
    expect(g, "stdin high-bit CR two splits", ["-c"], stdin=high_cr,
           files=fixtures)
    expect(g, "file high-bit CR format error", ["-c", "list"],
           files={"LIST": high_cr, "ABC": b"abc\n"})
    expect(g, "stdin high-bit LF two splits", ["-c"], stdin=high_lf,
           files=fixtures)
    expect(g, "file high-bit LF format error", ["-c", "list"],
           files={"LIST": high_lf, "ABC": b"abc\n"})
    expect(g, "file CRLF two", ["-c", "list"], files={"LIST": crlf, **fixtures})
    mixed = (("%s  abc\n" % d_abc).encode() +
             ("%s  empty" % d_empty).encode())
    expect(g, "file mixed final unterminated", ["-c", "list"],
           files={"LIST": mixed, **fixtures})
    expect(g, "list dash reads stdin", ["-c", "-"], stdin=good,
           files={"ABC": b"abc\n"})
    expect(g, "two dash lists first consumes stdin", ["-c", "-", "-"],
           stdin=good, files={"ABC": b"abc\n"})


@case("check grammar: separators, malformed, missing, summaries, rc")
def case_check_formats(g):
    d_abc = sha256_hex(b"abc\n")
    d_empty = sha256_hex(b"")
    abc_line = ("%s  abc\n" % d_abc).encode()
    fixtures = {"ABC": b"abc\n", "EMPTY": b""}

    # First valid hex pair mismatches, then invalid hex follows: mdcheckline
    # returns 0 (FAILED) before inspecting the remaining characters.
    expect(g, "mismatch before later invalid hex", ["-c", "list"],
           files={"LIST": ("00" + "z" * 62 + "  abc\n").encode(),
                  "ABC": b"abc\n"})
    expect(g, "invalid hex first", ["-c", "list"],
           files={"LIST": ("zz" + "0" * 62 + "  abc\n").encode(),
                  "ABC": b"abc\n"})
    expect(g, "star binary separator", ["-c", "list"],
           files={"LIST": ("%s *abc\n" % d_abc).encode(),
                  "ABC": b"abc\n"})
    raw4096 = bytes((i * 37 + 11) & 0xFF for i in range(4096))
    expect(g, "check uppercase digest star raw 4096 file", ["-c", "list"],
           files={"LIST": ("%s *raw\n" %
                           sha256_hex(raw4096).upper()).encode(),
                  "RAW": raw4096})
    expect(g, "single mismatch singular summary", ["-c", "list"],
           files={"LIST": ("%s  abc\n" % ("0" * 64)).encode(),
                  "ABC": b"abc\n"})
    expect(g, "two mismatches plural summary", ["-c", "list"],
           files={"LIST": ("%s  abc\n%s  empty\n" %
                           ("0" * 64, "1" * 64)).encode(), **fixtures})
    malformed = (
        b"\n"
        + b"abc  abc\n"
        + ("%s abc\n" % d_abc).encode()
        + ("%s\tabc\n" % d_abc).encode()
        + ("%s +abc\n" % d_abc).encode()
        + ("a%s  abc\n" % d_abc).encode()
        + d_abc.encode() + b"\n"
        + abc_line
    )
    expect(g, "malformed matrix seven lines plus OK", ["-c", "list"],
           files={"LIST": malformed, "ABC": b"abc\n"})
    expect(g, "two missing listed files plural", ["-c", "list"],
           files={"LIST": ("%s  n1\n%s  n2\n" % (d_abc, d_abc)).encode()})
    expect(g, "missing list then valid list", ["-c", "nolist", "list"],
           files={"LIST": abc_line, "ABC": b"abc\n"})
    expect(g, "empty filename listed", ["-c", "list"],
           files={"LIST": ("%s  \n" % d_abc).encode()})
    combined = (
        b"bad1\n"
        + b"bad2\n"
        + ("%s  n1\n" % d_abc).encode()
        + ("%s  abc\n" % ("0" * 64)).encode()
        + ("%s  empty\n" % ("1" * 64)).encode()
        + abc_line
    )
    expect(g, "combined summaries order and plurals", ["-c", "list"],
           files={"LIST": combined, **fixtures})
    expect(g, "empty stdin check list", ["-c"], stdin=b"")
    expect(g, "blank line only counts malformed", ["-c"], stdin=b"\n")
    expect(g, "unterminated final line OK", ["-c", "list"],
           files={"LIST": ("%s  abc" % d_abc).encode(),
                  "ABC": b"abc\n"})
    expect(g, "missing named list only", ["-c", "nolist"])


@case("read errors: normal and check diagnostics")
def case_read_errors(g):
    d_abc = sha256_hex(b"abc\n")
    expect(g, "normal read error no trace", ["f"],
           files={"F": b"abc\n"}, envs=["WOZIX_OFFLOAD_TRACE=1"],
           fail_read=("f",))
    expect(g, "check read error counts noread", ["-c", "list"],
           files={"LIST": ("%s  abc\n" % d_abc).encode(),
                  "ABC": b"abc\n"},
           envs=["WOZIX_NO_OFFLOAD=1"], fail_read=("abc",))
    # A2-3724 CHK-02: the list itself cannot be read -> diagnostic, rc 1,
    # no line is trusted (previously discarded, could exit 0).
    expect(g, "check list read error", ["-c", "list"],
           files={"LIST": ("%s  abc\n" % d_abc).encode(),
                  "ABC": b"abc\n"},
           envs=["WOZIX_NO_OFFLOAD=1"], fail_read=("list",))


@case("check list line length: 191 cap, overlong never truncated-open")
def case_check_linecap(g):
    # A2-3724 CHK-01: reader cap is 192 B incl. LF (191 usable). Lines
    # longer than that are improperly formatted; the truncated name
    # must never be opened even when such a file exists and matches.
    payload = b"abc\n"
    d = sha256_hex(payload)

    def lst(name, lf=b"\n"):
        return ("%s  %s" % (d, name)).encode() + lf

    n124 = "N" * 124   # 64+2+124+LF = 191 B: fits exactly
    n125 = "M" * 125   # 192 B incl. LF: overflows
    n190 = "L" * 190   # 257 B incl. LF (>255)
    n450 = "K" * 450   # 517 B incl. LF (>512)
    # 191 B fits the reader (not improperly formatted) but the 124-char
    # name exceeds the 64 B guest MLI path cap, so it fails open (noread).
    expect(g, "cap-1 line 191B reader-ok path-too-long", ["-c", "list"],
           files={"LIST": lst(n124), n124: payload},
           envs=["WOZIX_NO_OFFLOAD=1"])
    expect(g, "cap-1 unterminated 191B reader-ok path-too-long", ["-c", "list"],
           files={"LIST": lst(n124, b""), n124: payload},
           envs=["WOZIX_NO_OFFLOAD=1"])
    expect(g, "cap line 192B improperly formatted no open",
           ["-c", "list"],
           files={"LIST": lst(n125) + lst("abc".upper()),
                  n125: payload, "ABC": payload},
           envs=["WOZIX_NO_OFFLOAD=1"])
    expect(g, "overlong 257B improperly formatted no open",
           ["-c", "list"],
           files={"LIST": lst(n190), n190: payload},
           envs=["WOZIX_NO_OFFLOAD=1"])
    expect(g, "overlong 517B improperly formatted no open",
           ["-c", "list"],
           files={"LIST": lst(n450), n450: payload},
           envs=["WOZIX_NO_OFFLOAD=1"])
    expect(g, "overlong unterminated final line no open",
           ["-c", "list"],
           files={"LIST": lst("abc".upper()) + lst(n190, b""),
                  "ABC": payload, n190: payload},
           envs=["WOZIX_NO_OFFLOAD=1"])


@case("SHA_CAP 2045/2046 boundary, streaming, chunked reads")
def case_boundaries(g):
    def payload(n):
        return bytes((i * 37 + 11) & 0xFF for i in range(n))

    for n in (0, 1, 2045, 2046, 2047, 4096):
        expect(g, "file size %d boundary/stream" % n, ["f"],
               files={"F": payload(n)},
               envs=["WOZIX_NO_OFFLOAD=1", "WOZIX_OFFLOAD_TRACE=1"])
    expect(g, "2047 chunked fd3 reads", ["f"],
           files={"F": payload(2047)},
           envs=["WOZIX_NO_OFFLOAD=1"], read_chunk=(3, 7))
    expect(g, "2046 default trace too_large", ["f"],
           files={"F": payload(2046)},
           envs=["WOZIX_OFFLOAD_TRACE=1"])
    expect(g, "2045 default trace no_card", ["f"],
           files={"F": payload(2045)},
           envs=["WOZIX_OFFLOAD_TRACE=1"])
    expect(g, "2046 noff disabled precedence", ["f"],
           files={"F": payload(2046)},
           envs=["WOZIX_NO_OFFLOAD=1", "WOZIX_OFFLOAD_TRACE=1"])
    expect(g, "stdin 2047 streaming raw binary", [],
           stdin=payload(2047), envs=["WOZIX_OFFLOAD_TRACE=1"])


@case("offload env exactness, trace ordering, check suppression")
def case_trace(g):
    small = b"abc\n"
    d_abc = sha256_hex(b"abc\n")
    expect(g, "default trace no_card", [], stdin=small,
           envs=["WOZIX_OFFLOAD_TRACE=1"])
    expect(g, "OFFLOAD=0 disabled", [], stdin=small,
           envs=["WOZIX_OFFLOAD_TRACE=1", "WOZIX_OFFLOAD=0"])
    expect(g, "NO_OFFLOAD=1 disabled", [], stdin=small,
           envs=["WOZIX_OFFLOAD_TRACE=1", "WOZIX_NO_OFFLOAD=1"])
    expect(g, "NO_OFFLOAD=0 exact keeps enabled", [], stdin=small,
           envs=["WOZIX_OFFLOAD_TRACE=1", "WOZIX_NO_OFFLOAD=0"])
    expect(g, "NO_OFFLOAD=2 not exact", [], stdin=small,
           envs=["WOZIX_OFFLOAD_TRACE=1", "WOZIX_NO_OFFLOAD=2"])
    expect(g, "OFFLOAD=1 not disabled", [], stdin=small,
           envs=["WOZIX_OFFLOAD_TRACE=1", "WOZIX_OFFLOAD=1"])
    expect(g, "OFFLOAD=0 with NO_OFFLOAD=0 disabled", [], stdin=small,
           envs=["WOZIX_OFFLOAD_TRACE=1", "WOZIX_NO_OFFLOAD=0",
                 "WOZIX_OFFLOAD=0"])
    for val in ("true", "01", "0", "10"):
        expect(g, "trace exactness value %r" % val, ["-"], stdin=small,
               envs=["WOZIX_NO_OFFLOAD=1",
                     "WOZIX_OFFLOAD_TRACE=%s" % val])
    expect(g, "trace unset no stderr", ["-"], stdin=small,
           envs=["WOZIX_NO_OFFLOAD=1"])
    expect(g, "trace multiple operands ordering",
           ["a", "nosuch", "b"], files={"A": b"a", "B": b"b"},
           envs=["WOZIX_OFFLOAD_TRACE=1"])
    expect(g, "trace dash stdin name", ["-"], stdin=small,
           envs=["WOZIX_OFFLOAD_TRACE=1"])
    expect(g, "trace suppressed in check mode", ["-c", "list"],
           files={"LIST": ("%s  abc\n" % d_abc).encode(),
                  "ABC": b"abc\n"},
           envs=["WOZIX_OFFLOAD_TRACE=1"])


# --------------------------------------------------------------- cardless

def compile_harness(work):
    if not HARNESS.is_file():
        raise SetupError("missing harness %s" % HARNESS)
    vr = ROOT / "tools" / "vendor" / "vrEmu6502" / "src"
    exe = work / "cmdsim_3188"
    cmd = [
        "gcc", "-std=gnu99", "-O2", "-Wall", "-Wextra", "-Werror",
        "-Wno-error=maybe-uninitialized", "-DVR_EMU_6502_STATIC",
        "-I", str(vr), "-o", str(exe), str(HARNESS),
        str(vr / "vrEmu6502.c"),
    ]
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode != 0:
        raise SetupError("cmdsim_a2_3188 compile failed:\n%s" %
                         r.stderr[-1500:])
    return exe


def cardless_check():
    checks = []

    def ck(cond, name, detail=""):
        checks.append((name, bool(cond), detail))

    suite = Path(__file__).resolve()
    ck(suite.is_file(), "tracked suite present: %s" % suite.name)
    src = suite.read_text(encoding="utf-8", errors="replace")
    body = "\n".join(src.splitlines()[1:])
    bad_patterns = [
        ("usr-bin-path", re.compile("/usr/" + "bin/")),
        ("which-lookup", re.compile("shutil" + r"\.which\b")),
        ("system-shell", re.compile("os" + r"\.system\(")),
        ("host-tool-subprocess", re.compile(
            "subprocess" + r"\.(?:run|call|check_output)\(\s*\[[^\]]*"
            r"['\"](?:sha256sum)['\"]")),
    ]
    for label, rx in bad_patterns:
        ck(not rx.search(body), "no host-tool oracle marker: %s" % label)
    # Card-dependent behavioral drop-in: no host-only opt-in marker, so a
    # cardless standard run defers/fails closed instead of silently skipping.
    head10 = "\n".join(src.splitlines()[:10])
    ck(not re.search(r"^# a2-host-only:\s*yes", head10, re.M),
       "card-dependent suite does not opt into --host-only")
    markers = (
        "SYSCALL_PC 0xFF00", "SYS_KSTAT", "case 29:",
        "case 0xC8:", "case 0xCA:", "case 0xCC:",
        "--rfile", "--dir", "--read-error", "--read-chunk", "--env",
        "vrEmu6502",
    )
    ck(HARNESS.is_file(), "tracked cmdsim harness present: %s" % HARNESS.name)
    htext = HARNESS.read_text(encoding="utf-8", errors="replace") \
        if HARNESS.is_file() else ""
    for marker in markers:
        ck(marker in htext, "cmdsim_a2_3188 marker: %s" % marker)
    work_root = ROOT / "build" / "tmp"
    work_root.mkdir(parents=True, exist_ok=True)
    work = Path(tempfile.mkdtemp(prefix="a2-3686-cardless-",
                                 dir=str(work_root)))
    try:
        try:
            compile_harness(work)
            ck(True, "cmdsim_a2_3188 compiles (-Werror, vrEmu6502)")
        except SetupError as exc:
            ck(False, "cmdsim_a2_3188 compiles (-Werror, vrEmu6502)",
               str(exc))
    finally:
        shutil.rmtree(work, ignore_errors=True)
    model_err = ""
    try:
        self_check_models()
    except Exception as exc:
        model_err = "%s: %s" % (type(exc).__name__, exc)
    ck(not model_err, "independent source models self-check", model_err)
    failed = 0
    for name, ok, detail in checks:
        if ok:
            print("ok   structure %s" % name)
        else:
            failed += 1
            print("FAIL structure %s %s" % (name, detail))
    if failed:
        print("A2-3686: FAIL (%d cardless structural failures)" % failed)
        return 1
    print("SUMMARY: %d cardless structural checks passed; shipped-binary "
          "behavioral suite SKIPPED (no staged card; 0 guest runs, "
          "0 MAME boots)" % len(checks))
    print("A2-3686: SKIP (cardless structural stage passed; shipped-binary "
          "behavioral suite skipped without a staged card)")
    # A2_ALLOW_SKIP: explicit --cardless structural-stage contract; never PASS.
    return 0


# ------------------------------------------------------------- card stage

def find_card(path):
    if path:
        p = Path(path)
        return p if p.is_file() else None
    return CARD_DEFAULT if CARD_DEFAULT.is_file() else None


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
    for t in (TOOL,):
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


def verify_binaries(bins, source):
    for t in (TOOL,):
        raw = bins[t].read_bytes()
        sha = hashlib.sha256(raw).hexdigest()
        n, h = PINNED[t]
        check(len(raw) == n and sha == h,
              "%s /bin/%s provenance mismatch: size=%d sha256=%s" %
              (source, t, len(raw), sha))


class Guest:
    def __init__(self, bins, sim, work):
        self.bins = bins
        self.sim = sim
        self.work = work
        self.runs = 0
        self.seq = 0

    def run(self, args=(), stdin=b"", files=None, envs=(), fail_read=(),
            read_chunk=None):
        self.seq += 1
        self.runs += 1
        d = self.work / ("r%05d" % self.seq)
        d.mkdir()
        inp = d / "stdin"
        inp.write_bytes(stdin)
        outp = d / "out"
        errp = d / "err"
        cmd = [str(self.sim), str(self.bins[TOOL]), str(inp), str(outp),
               str(errp), str(MAX_CYCLES)]
        for a in (TOOL,) + tuple(args):
            cmd += ["--arg", a]
        for idx, (name, data) in enumerate((files or {}).items()):
            p = d / ("f_%d" % idx)
            p.write_bytes(data)
            cmd += ["--rfile", "%s=%s" % (name, p)]
        for e in envs or ():
            cmd += ["--env", e]
        for name in fail_read or ():
            cmd += ["--read-error", "%s:0x27" % name]
        if read_chunk is not None:
            cmd += ["--read-chunk", "%d:%d" % read_chunk]
        try:
            r = subprocess.run(cmd, capture_output=True, timeout=60)
        except subprocess.TimeoutExpired:
            raise Failure("%s harness timeout for args=%r" %
                          (TOOL, list(args)))
        hs = r.stderr.decode("latin1", "replace").splitlines()
        rx = re.compile(r"^cmdsim: cycles=(\d+) syscalls=(\d+) "
                        r"status=(-?\d+) pc=[0-9A-F]{4}$")
        if len(hs) != 1 or not rx.match(hs[0]):
            raise Failure("%s harness stderr unexpected: %r" %
                          (TOOL, hs))
        m = rx.match(hs[0])
        cycles = int(m.group(1))
        status = int(m.group(3))
        if r.returncode != status or status < 0 or cycles >= MAX_CYCLES:
            raise Failure("%s harness status=%d rc=%d cycles=%d" %
                          (TOOL, status, r.returncode, cycles))
        return Result(r.returncode, outp.read_bytes(), errp.read_bytes(),
                      cycles)


def main(argv=None):
    ap = argparse.ArgumentParser(
        description="A2-3686 shipped 65C02 sha256sum option and edge suite")
    ap.add_argument("--card", help="workstation card HDV (default "
                    "build/disks/maux-direct-workstation.hdv)")
    ap.add_argument("--bin-dir", help="pre-extracted /bin dir")
    ap.add_argument("--cardless", action="store_true",
                    help="run tracked structural/model checks only")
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
            bins = {TOOL: bd / TOOL}
            for t, p in bins.items():
                if not p.is_file():
                    raise SetupError("missing %s in --bin-dir" % p)
            verify_binaries(bins, "bin-dir %s" % bd)
        else:
            card = find_card(args.card)
            if card is None:
                if args.card:
                    raise SetupError("--card not found: %s" % args.card)
                raise SetupError(
                    "workstation card missing: %s (build it with "
                    "scripts/build-direct-workstation-image.sh or pass "
                    "--cardless for the structural stage)" % CARD_DEFAULT)
            card_sha = hashlib.sha256(card.read_bytes()).hexdigest()
            print("A2-3686 card: %s size=%d sha256=%s" %
                  (card, card.stat().st_size, card_sha))
        self_check_models()
        print("A2-3686 oracle: independent source-model self-check PASS")
        work_root = ROOT / "build" / "tmp"
        work_root.mkdir(parents=True, exist_ok=True)
        work = Path(tempfile.mkdtemp(prefix="a2-3686-", dir=str(work_root)))
        try:
            if bins is None:
                bins = extract_bins(card, work)
                verify_binaries(bins, "card %s" % card)
            sim = compile_harness(work)
            g = Guest(bins, sim, work)
            failures = []
            for name, fn in CASES:
                before = g.runs
                try:
                    fn(g)
                    print("PASS %-66s %2d runs" %
                          (name, g.runs - before))
                except Exception as e:
                    failures.append((name, str(e)))
                    print("FAIL %-66s %2d runs" %
                          (name, g.runs - before))
                    print("     %s" % str(e).replace("\n", "\n     "))
                if g.runs <= before:
                    failures.append((name, "case executed zero guest runs"))
            if card is not None and card_sha is not None:
                after = hashlib.sha256(card.read_bytes()).hexdigest()
                check(after == card_sha, "source card was modified")
            if failures:
                print("SUMMARY: %d cases, %d guest runs, %d failed, "
                      "0 MAME boots" % (len(CASES), g.runs, len(failures)))
                print("A2-3686: FAIL (%d failed cases)" % len(failures))
                return 1
            print("SUMMARY: %d cases, %d shipped-binary guest runs, "
                  "0 failed, 0 MAME boots" % (len(CASES), g.runs))
            print("A2-3686: PASS (%d cases, %d guest runs, 0 MAME boots; "
                  "shipped /bin/sha256sum)" % (len(CASES), g.runs))
            return 0
        finally:
            if args.keep:
                print("work dir kept: %s" % work)
            else:
                shutil.rmtree(work, ignore_errors=True)
    except SetupError as e:
        print("A2-3686: SETUP ERROR: %s" % e, file=sys.stderr)
        return 2
    except Failure as e:
        print("A2-3686: FAIL: %s" % e, file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
