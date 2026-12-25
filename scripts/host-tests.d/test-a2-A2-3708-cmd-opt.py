#!/usr/bin/env python3
"""A2-3708: shipped 65C02 /bin/tac option/edge-case differential host suite.

The shipped /bin/tac on maux-direct-workstation.hdv had no dedicated host
test (no /bin/tac reference anywhere in scripts/host-tests.d/ or the older
host suites). This drop-in closes that gap against the actual shipped 65C02
binary, with an independent oracle derived from the maux sources:

  * CLI surface: tac has NO option parser. Every argument except the literal
    "-" is a filename, so -h/--help/-x/-- are missing-file errors (and a
    matching file, when present, is opened); no args or "-" reads stdin;
    argv order is preserved and stdin can be consumed only once.
  * Line model (apps/maux/tac.c): each file is buffered whole (2048-byte
    reads), normalized (bit 7 stripped, CR/CRLF/CRLF/LF -> LF), reversed by
    logical line, buffered in a static 1024-byte output batch, then emitted
    through libc fd1 text mode (rw.c: LF -> $8D, every byte | $80). A final
    unterminated line keeps its missing terminator. Empty input emits
    nothing. Multiple files are reversed independently and concatenated in
    argv order; missing files set exit 1 and continue.
  * Bytes: full 0..255 fixture, CR/LF/high-bit ($0D/$0A/$8D/$8A) mix, blank
    lines, 2047/2048/2049/4095/4096/4097/5000/8199-byte inputs (read-chunk
    and realloc growth boundaries), 600/5000-byte lines, no silent
    truncation.
  * Errors: SYS_OPEN and SYS_READ MLI codes mapped through
    common/osmaperrno.c (all mapped codes + unknown 0x55 -> EUNKNOWN 85 ->
    "Unknown error 085") and common/strerror.c, with the argv name echoed as
    typed; empty/overlong paths fail in maux_mkpath with $40 -> ENOENT;
    directories fail SYS_OPEN with $44; read errors on files and stdin; fd1
    write failure sets "tac: write error" rc 1 (empty input does not write),
    fd2 write failure suppresses stderr without changing stdout/status.
  * I/O batching: log-I/O pins 2048-byte SYS_READ requests, one EOF, 255-byte
    rw.c fd1 SYS_WRITE chunks (never 1-byte output), --read-chunk and
    --write-chunk partial-transfer loops, and the 1024-byte output flush
    boundaries.

The suite extracts the actual shipped 65C02 /bin/tac from the staged
maux-direct-workstation.hdv with build/tools/a2minix, pins size + SHA-256
provenance, compiles the tracked $FF00 cmdsim harness
(os/maux/direct/test/cmdsim_a2_3188.c -- implements SYS_OPEN/SYS_READ/
SYS_WRITE, --rfile/--dir, --open-error/--read-error/--read-error-fd/
--write-error-fd, --read-chunk/--write-chunk, --log-io/--log) with vendored
vrEmu6502 under -Werror, and runs every fixture under vrEmu6502. Exit
status, stdout bytes and stderr bytes are compared against the independent
source-derived Python model. No host GNU utility is used as an oracle.
HOST simulation only (0 MAME boots, 0 Docker, 0 physical-host access).

The cardless structural stage (--cardless) validates tracked wiring,
compiles the cmdsim harness and self-checks the models; without a staged
card this mode reports SKIP (never PASS) and runs 0 guest binaries. A normal
run without a staged card fails closed (exit 2).

Usage: test-a2-A2-3708-cmd-opt.py [--card HDV] [--bin-dir DIR]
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

ROOT = Path(__file__).resolve().parents[2]
CARD_DEFAULT = ROOT / "build" / "disks" / "maux-direct-workstation.hdv"
HARNESS = ROOT / "os" / "maux" / "direct" / "test" / "cmdsim_a2_3188.c"
TOOL = "tac"

# Shipped binary on the staged workstation card (size, sha256). This is
# a provenance pin, not the behavioral oracle.
PINNED = {
    TOOL: (
        13803,
        "6c62345bed498a34f157d15d651a35a94d967d9c379ab10a5a0dd43da038d142",
    ),
}

MAX_CYCLES = 20_000_000


class Failure(AssertionError):
    pass


class SetupError(RuntimeError):
    pass


class Result:
    def __init__(self, rc, out, err, cycles, syscalls, log):
        self.rc = rc
        self.out = out
        self.err = err
        self.cycles = cycles
        self.syscalls = syscalls
        self.log = log


def check(cond, msg):
    if not cond:
        raise Failure(msg)


def eq(what, got, want):
    if got != want:
        raise Failure("%s mismatch:\n  got  %r\n  want %r" %
                      (what, got, want))


# ---------------------------------------------------------- source models

# LLVM-MOS <errno.h> numeric values (sdk/maux/include/errno.h #else branch).
EPERM = 1
ENOENT = 2
ESRCH = 3
EINTR = 4
EIO = 5
E2BIG = 7
ENOEXEC = 8
EBADF = 9
ECHILD = 10
EAGAIN = 11
ENOMEM = 12
EACCES = 13
EBUSY = 16
EEXIST = 17
EXDEV = 18
ENODEV = 19
ENOTDIR = 20
EISDIR = 21
EINVAL = 22
EMFILE = 24
ENOTTY = 25
ENOSPC = 28
ESPIPE = 29
EROFS = 30
EPIPE = 32
EDOM = 33
ERANGE = 34
ENAMETOOLONG = 36
ENOSYS = 38
ENOTEMPTY = 39
EILSEQ = 84
EUNKNOWN = 85
ECONNRESET = 104
ENOTCONN = 107
ETIMEDOUT = 110
ECONNREFUSED = 111
EHOSTUNREACH = 113
ENOTSUP = 114


def strerror_model(e):
    """sdk/maux/common/strerror.c."""
    table = {
        0: "Success",
        EPERM: "Operation not permitted",
        ENOENT: "No such file or directory",
        ESRCH: "No such process",
        EINTR: "Interrupted system call",
        EIO: "Input/output error",
        E2BIG: "Argument list too long",
        ENOEXEC: "Exec format error",
        EBADF: "Bad file descriptor",
        ECHILD: "No child processes",
        EAGAIN: "Resource temporarily unavailable",
        ENOMEM: "Cannot allocate memory",
        EACCES: "Permission denied",
        EBUSY: "Device or resource busy",
        EEXIST: "File exists",
        EXDEV: "Invalid cross-device link",
        ENODEV: "No such device",
        ENOTDIR: "Not a directory",
        EISDIR: "Is a directory",
        EINVAL: "Invalid argument",
        EMFILE: "Too many open files",
        ENOTTY: "Inappropriate ioctl for device",
        ENOSPC: "No space left on device",
        ESPIPE: "Illegal seek",
        EROFS: "Read-only file system",
        EPIPE: "Broken pipe",
        EDOM: "Numerical argument out of domain",
        ERANGE: "Numerical result out of range",
        ENAMETOOLONG: "File name too long",
        ENOSYS: "Function not implemented",
        ENOTEMPTY: "Directory not empty",
        EILSEQ: "Invalid or incomplete multibyte or wide character",
        ETIMEDOUT: "Connection timed out",
        ECONNREFUSED: "Connection refused",
        ECONNRESET: "Connection reset",
        ENOTCONN: "Not connected",
        EHOSTUNREACH: "Host unreachable",
        ENOTSUP: "Operation not supported",
    }
    if e in table:
        return table[e]
    u = min(abs(int(e)), 999)
    return "Unknown error %03d" % u


def osmaperrno_model(code):
    """sdk/maux/common/osmaperrno.c."""
    gap = (code - 0xEC) & 0xFF
    if gap < 4:
        return (ENOTDIR, EISDIR, ENOTEMPTY, EROFS)[gap]
    if code == 0xF1:
        return EPERM
    mapping = {
        0x00: 0,
        0x27: EIO,
        0x2B: EACCES,
        0x4E: EACCES,
        0x40: ENOENT,
        0x44: ENOENT,
        0x45: ENOENT,
        0x46: ENOENT,
        0x47: EEXIST,
        0x48: ENOSPC,
        0x49: ENOSPC,
        0x4D: EINVAL,
        0x42: EMFILE,
        0xE9: EMFILE,
        0x50: EBUSY,
        0x43: EBADF,
        0x4A: EINVAL,
        0x4B: EINVAL,
        0x52: EINVAL,
        0x2F: ENODEV,
        0x51: EIO,
        0x5A: EIO,
        0x53: EINVAL,
        0xE3: ECHILD,
        0xE5: EPIPE,
        0xE7: E2BIG,
        0xE8: EINTR,
        0xEB: ENOEXEC,
        0xE0: ENOMEM,
        0xE1: EINVAL,
        0xE2: ENOSYS,
        0xE4: EAGAIN,
    }
    return mapping.get(code, EUNKNOWN)


def text_encode(data):
    """rw.c fd 0-2 text write: LF -> $8D, every byte OR $80."""
    if isinstance(data, str):
        data = data.encode("latin1")
    return bytes((0x0D if b == 0x0A else b) | 0x80 for b in data)


def norm_text(data):
    """tac.c emit normalization: strip bit 7, CR/CRLF -> LF."""
    return bytes((0x0A if (b & 0x7F) in (0x0A, 0x0D) else (b & 0x7F))
                 for b in data)


def tac_reverse(data):
    """tac.c backward line walk over normalized data (7-bit LF text)."""
    d = norm_text(data)
    if not d:
        return b""
    parts = []
    start = 0
    for i, b in enumerate(d):
        if b == 0x0A:
            parts.append(d[start:i + 1])
            start = i + 1
    if start < len(d):
        parts.append(d[start:])
    return b"".join(reversed(parts))


def path_basename(arg):
    """maux_mkpath(path, arg) + cmdsim mli_path() basename match.

    Returns (UPPER_BASENAME, error_code) with error_code 0 on success.
    Only the non-dot path branch is needed by this suite's fixtures.
    """
    raw = arg.encode("latin1")
    out = bytearray()
    for c in raw:
        c7 = c & 0x7F
        if c7 == 0x2F and out and out[-1] == 0x2F:
            continue
        if len(out) == 64:
            return None, 0x40
        out.append(c7)
    if not out:
        return None, 0x40
    if len(out) > 1 and out[-1] == 0x2F:
        out.pop()
    seg = bytes(out).rsplit(b"/", 1)[-1]
    return seg.decode("latin1").upper(), 0


def _fd_error_map(spec):
    if not spec:
        return {}
    if isinstance(spec, dict):
        return dict(spec)
    fd, code = spec
    return {int(fd): int(code)}


def tac_model(args, stdin=b"", files=None, dirs=(), open_errors=None,
              read_errors=None, read_error_fd=None, write_error_fd=None):
    """Independent model of apps/maux/tac.c + libc rw.c/fileio.c/strerror.c."""
    files = {k.upper(): bytes(v) for k, v in (files or {}).items()}
    dirs = {d.upper() for d in (dirs or ())}
    open_errors = {k.upper(): v for k, v in (open_errors or {}).items()}
    read_errors = {k.upper(): v for k, v in (read_errors or {}).items()}
    read_error_fd = _fd_error_map(read_error_fd)
    write_error_fd = _fd_error_map(write_error_fd)
    out = bytearray()
    err = bytearray()
    ret = 0
    stdin_pos = 0

    def emit_err(text):
        if 2 in write_error_fd:
            return
        err.extend(text_encode(text.encode("latin1")))

    def emit_stream(text_bytes):
        if not text_bytes:
            return 0
        if 1 in write_error_fd:
            emit_err("tac: write error\n")
            return 1
        out.extend(text_encode(text_bytes))
        return 0

    def process_data(data):
        if not data:
            return 0
        return emit_stream(tac_reverse(data))

    def process_stdin():
        nonlocal stdin_pos
        if 0 in read_error_fd:
            code = read_error_fd[0]
            emit_err("tac: -: %s\n" %
                     strerror_model(osmaperrno_model(code)))
            return 1
        data = stdin[stdin_pos:]
        stdin_pos = len(stdin)
        return process_data(data)

    if not args:
        ret |= process_stdin()
        return ret, bytes(out), bytes(err)

    for arg in args:
        if arg == "-":
            ret |= process_stdin()
            continue
        base, perr = path_basename(arg)
        if perr:
            code = perr
        elif base in open_errors:
            code = open_errors[base]
        elif base in files and base not in dirs:
            code = None
        else:
            code = 0x44
        if code is not None:
            emit_err("tac: %s: %s\n" %
                     (arg, strerror_model(osmaperrno_model(code))))
            ret |= 1
            continue
        if base in read_errors:
            code = read_errors[base]
            emit_err("tac: %s: %s\n" %
                     (arg, strerror_model(osmaperrno_model(code))))
            ret |= 1
            continue
        ret |= process_data(files[base])
    return ret, bytes(out), bytes(err)


def self_check_models():
    eq("text_encode LF", text_encode(b"hi\n"),
       bytes([0xE8, 0xE9, 0x8D]))
    eq("text_encode NUL/bits", text_encode(b"\x00\x7fA"),
       bytes([0x80, 0xFF, 0xC1]))
    eq("norm_text CR/LF/high-bit",
       norm_text(b"\x8d\x8a\x0d\x0aA\xff\x80\x00"),
       b"\n\n\n\nA\x7f\x00\x00")
    eq("reverse simple", tac_reverse(b"one\ntwo\n"), b"two\none\n")
    eq("reverse final unterminated", tac_reverse(b"one\ntwo"), b"twoone\n")
    eq("reverse only LF", tac_reverse(b"\n"), b"\n")
    eq("reverse blank tail", tac_reverse(b"a\n\n"), b"\na\n")
    eq("reverse CRLF pair", tac_reverse(b"a\r\nb\n"), b"b\n\na\n")
    eq("reverse empty", tac_reverse(b""), b"")
    eq("osmap def", osmaperrno_model(0x44), ENOENT)
    eq("osmap EIO", osmaperrno_model(0x27), EIO)
    eq("osmap gap", osmaperrno_model(0xEC), ENOTDIR)
    eq("osmap perm", osmaperrno_model(0xF1), EPERM)
    eq("osmap unknown", osmaperrno_model(0x55), EUNKNOWN)
    eq("strerror 0", strerror_model(0), "Success")
    eq("strerror ENOENT", strerror_model(ENOENT),
       "No such file or directory")
    eq("strerror EIO", strerror_model(EIO), "Input/output error")
    eq("strerror EISDIR", strerror_model(EISDIR), "Is a directory")
    eq("strerror unknown", strerror_model(EUNKNOWN),
       "Unknown error 085")

    eq("model empty", tac_model([], stdin=b""), (0, b"", b""))
    eq("model basic", tac_model([], stdin=b"one\ntwo\n"),
       (0, text_encode(b"two\none\n"), b""))
    eq("model file", tac_model(["a"], files={"A": b"one\ntwo\n"}),
       (0, text_encode(b"two\none\n"), b""))
    eq("model missing", tac_model(["miss"]),
       (1, b"", text_encode(b"tac: miss: No such file or directory\n")))
    eq("model open error",
       tac_model(["miss"], open_errors={"MISS": 0x27}),
       (1, b"", text_encode(b"tac: miss: Input/output error\n")))
    eq("model read error",
       tac_model(["bad"], files={"BAD": b"x\n"},
                 read_errors={"BAD": 0x27}),
       (1, b"", text_encode(b"tac: bad: Input/output error\n")))
    eq("model write error fd1",
       tac_model(["a"], files={"A": b"x\n"}, write_error_fd=(1, 0x27)),
       (1, b"", text_encode(b"tac: write error\n")))
    eq("model read error fd0",
       tac_model(["-"], stdin=b"x\n", read_error_fd=(0, 0x27)),
       (1, b"", text_encode(b"tac: -: Input/output error\n")))
    eq("model write error empty",
       tac_model(["e"], files={"E": b""}, write_error_fd=(1, 0x27)),
       (0, b"", b""))
    eq("model stderr blocked",
       tac_model(["miss"], write_error_fd=(2, 0x27)), (1, b"", b""))
    eq("model stdin once", tac_model(["-", "-"], stdin=b"a\nb\n"),
       (0, text_encode(b"b\na\n"), b""))
    eq("model path echo", tac_model(["sub/miss"]),
       (1, b"", text_encode(b"tac: sub/miss: No such file or directory\n")))
    eq("model empty arg", tac_model([""], stdin=b"x\n"),
       (1, b"", text_encode(b"tac: : No such file or directory\n")))
    eq("model dir", tac_model(["d"], dirs=("d",)),
       (1, b"", text_encode(b"tac: d: No such file or directory\n")))


# ------------------------------------------------------------------ guest

class Guest:
    def __init__(self, bin_path, harness, work):
        self.bin = bin_path
        self.harness = harness
        self.work = work
        self.runs = 0

    def run(self, args, stdin=b"", files=None, dirs=(), open_errors=None,
            read_errors=None, read_error_fd=None, write_error_fd=None,
            read_chunk=None, write_chunk=None, log_io=False,
            maxcycles=MAX_CYCLES):
        self.runs += 1
        d = self.work / ("run%04d" % self.runs)
        d.mkdir()
        (d / "stdin").write_bytes(stdin)
        cmd = [
            str(self.harness), str(self.bin), str(d / "stdin"),
            str(d / "stdout"), str(d / "stderr"), str(maxcycles),
            "--arg", "tac",
        ]
        for a in args:
            cmd += ["--arg", a]
        for name, data in sorted((files or {}).items()):
            p = d / ("r_" + name)
            p.write_bytes(data)
            cmd += ["--rfile", "%s=%s" % (name, p)]
        for name in dirs:
            cmd += ["--dir", name]
        for name, code in sorted((open_errors or {}).items()):
            cmd += ["--open-error", "%s:0x%02X" % (name, code)]
        for name, code in sorted((read_errors or {}).items()):
            cmd += ["--read-error", "%s:0x%02X" % (name, code)]
        if read_error_fd is not None:
            cmd += ["--read-error-fd", "%d:0x%02X" % read_error_fd]
        if write_error_fd is not None:
            cmd += ["--write-error-fd", "%d:0x%02X" % write_error_fd]
        if read_chunk is not None:
            cmd += ["--read-chunk", "%d:%d" % read_chunk]
        if write_chunk is not None:
            cmd += ["--write-chunk", "%d:%d" % write_chunk]
        log_path = None
        if log_io:
            log_path = d / "log"
            cmd += ["--log-io", "--log", str(log_path)]
        env = dict(os.environ)
        env.pop("CMDSIM_TRACE", None)
        r = subprocess.run(cmd, capture_output=True, timeout=60, env=env)
        out = (d / "stdout").read_bytes() if (d / "stdout").exists() else b""
        err = (d / "stderr").read_bytes() if (d / "stderr").exists() else b""
        if r.returncode in (124, 125):
            raise Failure("tac %r: harness rc=%d stderr=%r" %
                          (args, r.returncode, r.stderr[:400]))
        hs = r.stderr
        if b"unimplemented syscall" in hs:
            raise Failure("tac %r: %r" % (args, hs[:400]))
        cleaned = re.sub(rb"^cmdsim: cycles=.*\n?", b"", hs, flags=re.M)
        if cleaned.strip():
            raise Failure("tac %r: harness diagnostic %r" %
                          (args, hs[:400]))
        m = re.search(rb"cmdsim: cycles=(\d+) syscalls=(\d+) "
                      rb"status=(-?\d+)", hs)
        cycles = int(m.group(1)) if m else -1
        syscalls = int(m.group(2)) if m else -1
        log = ""
        if log_path is not None and log_path.exists():
            log = log_path.read_text(encoding="latin1")
        return Result(r.returncode, out, err, cycles, syscalls, log)


def parse_io_log(text):
    reads = []
    writes = []
    rx = re.compile(r"^(read|write) fd=(\d+) req=(\d+) trans=(\d+)"
                    r"(?: err=0x([0-9A-Fa-f]+))?$")
    for line in text.splitlines():
        m = rx.match(line)
        if not m:
            continue
        kind, fd, req, trans, err = m.groups()
        rec = (int(fd), int(req), int(trans),
               int(err, 16) if err is not None else None)
        (reads if kind == "read" else writes).append(rec)
    return reads, writes


def run_checked(g, args, **kw):
    res = g.run(list(args), **kw)
    model_kw = {k: v for k, v in kw.items()
                if k in ("stdin", "files", "dirs", "open_errors",
                         "read_errors", "read_error_fd", "write_error_fd")}
    mrc, mout, merr = tac_model(list(args), **model_kw)
    eq("tac %r rc" % (args,), res.rc, mrc)
    eq("tac %r stdout" % (args,), res.out, mout)
    eq("tac %r stderr" % (args,), res.err, merr)
    return res


# ------------------------------------------------------------------- cases

CASES = []


def case(name):
    def deco(fn):
        CASES.append((name, fn))
        return fn
    return deco


@case("provenance: shipped /bin/tac pin + smoke")
def _(g):
    raw = g.bin.read_bytes()
    sha = hashlib.sha256(raw).hexdigest()
    n, h = PINNED[TOOL]
    check(len(raw) == n and sha == h,
          "/bin/tac provenance mismatch: size=%d sha256=%s" %
          (len(raw), sha))
    print("  provenance /bin/%-4s size=%-5d sha256=%s" %
          (TOOL, len(raw), sha))
    r = run_checked(g, [], stdin=b"alpha\nbeta\n")
    check(r.cycles > 0 and r.syscalls > 0, "smoke run executed")
    check(all(b & 0x80 for b in r.out),
          "fd1 text output has bit 7 set on every byte")


@case("empty, single line, final unterminated, blank-line edges")
def _(g):
    for data in (b"", b"x", b"x\n", b"x\r", b"\n", b"\r", b"\r\n",
                 b"one\ntwo\n", b"one\ntwo", b"one\ntwo\r\n",
                 b"a\n\n\n", b"\n\na", b"alpha\nbeta",
                 b"\r\r", b"\n\n\n", b"a\n\nb\n", b"abc\n\nxyz"):
        run_checked(g, [], stdin=data)


@case("LF/CR/CRLF and high-bit normalization over full byte range")
def _(g):
    fixtures = [
        b"a\rb\r\nc\nd\r\n",
        b"\x8da\x8ab\xcd\xce\xc1\n\xc2",
        bytes(range(256)),
        b"\x00\n\x01\r\x7f\x80\x81\xff\r\n\n",
        b"A" * 17 + b"\r" + b"B" * 255 + b"\x8d" + b"C",
        b"\x0d\x8d\x0a\x8a",
    ]
    for data in fixtures:
        r = run_checked(g, [], stdin=data)
        check(all(b & 0x80 for b in r.out),
              "all fd1 output bytes are high-bit encoded")
        check(0x0A not in r.out and 0x0D not in r.out,
              "no raw LF/CR appears in fd1 text output")


@case("files, stdin '-' reuse, missing/path/dir/arg echo, fd reuse")
def _(g):
    F = {
        "A": b"alpha\nbeta\n",
        "B": b"gamma\ndelta",
        "EMPTY": b"",
        "C": b"x\r\ny\n",
        "D": b"d1\n",
        "E": b"e1\n",
        "F": b"f1\n",
        "G": b"g1\n",
    }
    run_checked(g, ["A"], files=F)
    run_checked(g, ["a"], files=F)
    run_checked(g, ["A", "B"], files=F)
    run_checked(g, ["A", "A"], files=F)
    run_checked(g, ["EMPTY", "A"], files=F)
    run_checked(g, ["A", "EMPTY"], files=F)
    run_checked(g, ["sub/a"], files=F)
    run_checked(g, ["B", "sub/A", "A"], files=F)
    run_checked(g, ["missing", "A"], files=F)
    run_checked(g, ["A", "missing"], files=F)
    run_checked(g, ["missing1", "missing2"], files=F)
    run_checked(g, ["missing", "-"], stdin=b"via stdin\n", files=F)
    run_checked(g, ["-"], stdin=b"s1\ns2\n", files=F)
    run_checked(g, ["A", "-", "B"], stdin=b"s1\ns2\n", files=F)
    run_checked(g, ["-", "-"], stdin=b"one\ntwo\n", files=F)
    run_checked(g, ["-", "A", "-"], stdin=b"one\ntwo\n", files=F)
    run_checked(g, ["--", "A"], files=F)
    run_checked(g, ["A", "--"], files=F)
    run_checked(g, ["-h", "A"], files=F)
    run_checked(g, ["--help", "A"], files=F)
    run_checked(g, ["-x", "--"], files=F)
    run_checked(g, [""], files=F)
    run_checked(g, [""], stdin=b"data\n", files=F)
    run_checked(g, ["x" * 80], files=F)
    run_checked(g, ["sub/nope"], files=F)
    run_checked(g, ["adir"], dirs=("adir",))
    run_checked(g, ["adir", "A"], files=F, dirs=("adir",))
    run_checked(g, ["A", "B", "C", "D", "E", "F", "G"], files=F)


@case("SYS_OPEN MLI->errno->strerror matrix (all mapped codes + unknown)")
def _(g):
    codes = [
        0x27, 0x2B, 0x4E, 0x40, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49,
        0x4D, 0x42, 0xE9, 0x50, 0x43, 0x4A, 0x4B, 0x52, 0x2F, 0x51,
        0x5A, 0x53, 0xE3, 0xE5, 0xE7, 0xE8, 0xEB, 0xE0, 0xE1, 0xE2,
        0xE4, 0xF1, 0xEC, 0xED, 0xEE, 0xEF, 0x55,
    ]
    for start in range(0, len(codes), 10):
        batch = codes[start:start + 10]
        args = []
        open_errors = {}
        for i, code in enumerate(batch):
            name = "E%02d" % i
            args.append(name.lower())
            open_errors[name] = code
        run_checked(g, args, open_errors=open_errors)
    run_checked(g, ["A"], files={"A": b"data\n"},
                open_errors={"A": 0x2B})
    run_checked(g, ["m1", "A", "m2"], files={"A": b"ok\n"},
                open_errors={"M1": 0x27, "M2": 0xED})
    run_checked(g, ["E00"], open_errors={"E00": 0x27},
                write_error_fd=(2, 0x27))


@case("read errors (file/stdin) and read-chunk boundaries")
def _(g):
    big = b"".join(b"L%04d\n" % i for i in range(512))
    F = {"GOOD": b"g1\ng2\n", "BAD": b"b1\nb2\n", "EMPTY": b"",
         "BIG": big}
    run_checked(g, ["BAD"], files=F, read_errors={"BAD": 0x27})
    run_checked(g, ["EMPTY"], files=F, read_errors={"EMPTY": 0x27})
    run_checked(g, ["GOOD", "BAD", "EMPTY"], files=F,
                read_errors={"BAD": 0xEE})
    run_checked(g, ["BAD", "BAD"], files=F, read_errors={"BAD": 0x55})
    run_checked(g, ["-"], stdin=b"abc\n", read_error_fd=(0, 0x27))
    run_checked(g, ["-"], stdin=b"", read_error_fd=(0, 0x27))
    run_checked(g, ["-", "GOOD"], stdin=b"abc\n", files=F,
                read_error_fd=(0, 0x2B))
    run_checked(g, ["BAD"], files=F, read_errors={"BAD": 0x27},
                write_error_fd=(2, 0x27))
    for rc in (1, 7, 256, 2047, 2048, 2049):
        run_checked(g, ["BIG"], files=F, read_chunk=(3, rc))
    stdin_data = b"".join(b"S%03d\n" % i for i in range(60))
    for rc in (1, 7, 255, 256, 257):
        run_checked(g, [], stdin=stdin_data, read_chunk=(0, rc))


@case("2047..8199-byte input boundaries and long-line no-truncation")
def _(g):
    def make_blob(size):
        return bytes(0x0A if (i % 37) == 36 else 0x41 + (i % 26)
                     for i in range(size))

    for size in (2047, 2048, 2049, 4095, 4096, 4097, 5000, 8199):
        run_checked(g, ["F"], files={"F": make_blob(size)})
    single = b"Z" * 5000 + b"\n" + b"tail\n"
    r = run_checked(g, ["S"], files={"S": single})
    eq("5000-byte line keeps full length", len(r.out), 5006)
    longline = b"Q" * 600 + b"\r\n" + b"R" * 300
    run_checked(g, [], stdin=longline)
    run_checked(g, [], stdin=(b"\xC1" * 600) + b"\n" + b"end\n")


@case("1024-byte output flush, write chunks, and log-I/O batching")
def _(g):
    line = b"abcdefg\n"
    for nlines in (127, 128, 129, 256, 300):
        run_checked(g, [], stdin=line * nlines)
    data = b"".join(b"row%05d\n" % i for i in range(200))
    for wc in (1, 2, 3, 7, 254, 255, 256, 1024):
        r = run_checked(g, ["F"], files={"F": data},
                        write_chunk=(1, wc), log_io=True)
        _reads, writes = parse_io_log(r.log)
        w = [x for x in writes if x[0] == 1]
        check(len(w) > 0, "write-chunk %d: write syscalls present" % wc)
        check(all(x[2] <= wc for x in w),
              "write-chunk %d: cap respected" % wc)
        eq("write-chunk %d transferred bytes" % wc,
           sum(x[2] for x in w), len(r.out))
        eq("write-chunk %d errors" % wc,
           [x for x in w if x[3] is not None], [])
    big = b"".join(b"line%04d\n" % i for i in range(512))
    r = run_checked(g, ["BIG"], files={"BIG": big}, log_io=True)
    reads, writes = parse_io_log(r.log)
    fr = [x for x in reads if x[0] == 3 and x[3] is None]
    eof = [x for x in reads if x[0] == 3 and x[3] == 0x4C]
    eq("read-batch req sizes", [x[1] for x in fr], [2048, 2048, 2048])
    eq("read-batch trans sizes", [x[2] for x in fr], [2048, 2048, 512])
    eq("read EOF record count", len(eof), 1)
    eq("read total bytes", sum(x[2] for x in fr), len(big))
    fw = [x for x in writes if x[0] == 1]
    check(len(fw) > 0 and all(x[1] <= 255 for x in fw),
          "rw.c text write chunks are <=255")
    check(max(x[1] for x in fw) == 255,
          "max SYS_WRITE request reaches 255")
    check(all(x[2] == x[1] for x in fw), "normal writes fully transfer")
    eq("write total bytes", sum(x[2] for x in fw), len(r.out))
    check(not any(x[1] == 1 for x in fw), "no 1-byte output writes")
    r = run_checked(g, ["BIG"], files={"BIG": big},
                    read_chunk=(3, 7), log_io=True)
    reads, writes = parse_io_log(r.log)
    fr = [x for x in reads if x[0] == 3 and x[3] is None]
    check(all(x[1] == 2048 and x[2] <= 7 for x in fr),
          "read-chunk cap respected with full 2048 requests")
    eq("read-chunk total bytes", sum(x[2] for x in fr), len(big))
    check(any(x[2] == 7 for x in fr), "read-chunk reached cap")


@case("write errors fd1/fd2, empty vs non-empty, multi-file")
def _(g):
    F = {"A": b"a1\na2\n", "B": b"b1\n", "EMPTY": b""}
    r = run_checked(g, [], stdin=b"one\ntwo\n",
                    write_error_fd=(1, 0x27), log_io=True)
    eq("fd1 error stdout empty", r.out, b"")
    _reads, writes = parse_io_log(r.log)
    check(any(x[0] == 1 and x[2] == 0 and x[3] == 0x27 for x in writes),
          "fd1 failed write logged")
    run_checked(g, [], stdin=b"", write_error_fd=(1, 0x27))
    run_checked(g, ["EMPTY"], files=F, write_error_fd=(1, 0x27))
    run_checked(g, ["A"], files=F, write_error_fd=(1, 0x27))
    run_checked(g, ["A", "B"], files=F, write_error_fd=(1, 0x27))
    run_checked(g, ["A", "EMPTY"], files=F, write_error_fd=(1, 0x27))
    run_checked(g, ["missing", "A"], files=F,
                write_error_fd=(1, 0x27))
    run_checked(g, ["A"], files=F, write_error_fd=(1, 0x45))
    run_checked(g, ["missing"], files=F, write_error_fd=(2, 0x27))
    run_checked(g, ["A"], files=F, write_error_fd=(2, 0x27))
    run_checked(g, ["missing", "A"], files=F,
                write_error_fd=(2, 0x27))


# --------------------------------------------------------------- cardless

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
        raise SetupError("cmdsim_a2_3188 compile failed:\n%s" %
                         r.stderr[-1500:])
    return exe


def cardless_check():
    checks = []

    def ck(cond, name, detail=""):
        checks.append((name, bool(cond), detail))

    suite = Path(__file__).resolve()
    ck(suite.is_file(), "tracked suite present: %s" % suite.name)
    ck(suite.parent == ROOT / "scripts" / "host-tests.d",
       "suite lives in scripts/host-tests.d for drop-in discovery")
    src = suite.read_text(encoding="utf-8", errors="replace")
    body = "\n".join(src.splitlines()[1:])
    bad_patterns = [
        ("usr-bin-path", re.compile("/usr/" + "bin/")),
        ("which-lookup", re.compile("shutil" + r"\.which\b")),
        ("system-shell", re.compile("os" + r"\.system\(")),
        ("host-tool-subprocess", re.compile(
            "subprocess" + r"\.(?:run|call|check_output)\(\s*\[[^\]]*"
            r"['\"](?:tac|rev|sort|awk|sed)['\"]")),
    ]
    for label, rx in bad_patterns:
        ck(not rx.search(body), "no host-tool oracle marker: %s" % label)
    head10 = "\n".join(src.splitlines()[:10])
    ck(not re.search(r"^# a2-host-only:\s*yes", head10, re.M),
       "card-dependent suite does not opt into --host-only")
    ck("--cardless" in src and "A2_ALLOW_SKIP" in src,
       "cardless structural mode and explicit SKIP guard present")
    ck("def tac_model(" in src and "def tac_reverse(" in src and
       "def norm_text(" in src and "def strerror_model(" in src and
       "def osmaperrno_model(" in src,
       "independent source-derived models present")
    ck('TOOL = "tac"' in src and PINNED[TOOL][0] == 13803 and
       PINNED[TOOL][1] ==
       "6c62345bed498a34f157d15d651a35a94d967d9c379ab10a5a0dd43da038d142",
       "shipped /bin/tac provenance pin present")
    ck(not re.search(r"shutil\.which|os\.system|subprocess\.getoutput",
                     body),
       "no host PATH/GNU shim markers")
    runner = ROOT / "scripts" / "run-host-dropins.sh"
    trunk = ROOT / "scripts" / "test-trunk-ci.sh"
    scope = ROOT / "scripts" / "check-pr-qualify-scope.py"
    ck(runner.is_file() and 'find "$DIR"' in runner.read_text() and
       "python3 -I -B" in runner.read_text(),
       "run-host-dropins discovers .py drop-ins")
    ck(trunk.is_file() and 'run-host-dropins.sh" "$ROOT/scripts/'
       'host-tests.d" host-only' in trunk.read_text(),
       "trunk-ci --host-only invokes drop-ins with the staged card")
    ck(scope.is_file() and "scripts/host-tests.d" in scope.read_text() and
       "cmd-opt-fast" in scope.read_text(),
       "PR scope classifier accepts host-tests.d drop-ins")
    markers = (
        "SYSCALL_PC 0xFF00", "SYS_OPEN", "SYS_READ", "SYS_WRITE",
        "case 0xC8:", "case 0xCA:", "case 0xCB:", "case 0xCC:",
        "--rfile", "--dir", "--open-error", "--read-error",
        "--read-error-fd", "--write-error-fd", "--read-chunk",
        "--write-chunk", "--log-io", "--log", "vrEmu6502",
    )
    ck(HARNESS.is_file(),
       "tracked cmdsim harness present: %s" % HARNESS.name)
    htext = HARNESS.read_text(encoding="utf-8", errors="replace") \
        if HARNESS.is_file() else ""
    for marker in markers:
        ck(marker in htext, "cmdsim_a2_3188 marker: %s" % marker)
    work_root = ROOT / "build" / "tmp"
    work_root.mkdir(parents=True, exist_ok=True)
    work = Path(tempfile.mkdtemp(prefix="a2-3708-cardless-",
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
        print("A2-3708: FAIL (%d cardless structural failures)" % failed)
        return 1
    print("SUMMARY: %d cardless structural checks passed; shipped-binary "
          "behavioral suite SKIPPED (no staged card; 0 guest runs, "
          "0 MAME boots)" % len(checks))
    print("A2-3708: SKIP (cardless structural stage passed; shipped-binary "
          "behavioral suite skipped without a staged card)")
    # A2_ALLOW_SKIP: explicit --cardless structural-stage contract; never PASS.
    return 0


# ------------------------------------------------------------- card stage

def find_card(path):
    if path:
        p = Path(path)
        return p if p.is_file() else None
    return CARD_DEFAULT if CARD_DEFAULT.is_file() else None


def extract_bin(card, work):
    a2minix = ROOT / "build" / "tools" / "a2minix"
    if not a2minix.is_file():
        raise SetupError("missing build/tools/a2minix; build the card "
                         "tools first")
    listing = subprocess.run([str(a2minix), "ls", str(card), "/bin"],
                             capture_output=True, text=True)
    if listing.returncode != 0:
        raise SetupError("a2minix ls failed: %s" %
                         listing.stderr.strip())
    names = set(listing.stdout.split())
    if TOOL not in names:
        raise SetupError("/bin/%s is not present on %s" % (TOOL, card))
    bindir = work / "bin"
    bindir.mkdir()
    dst = bindir / TOOL
    with open(dst, "wb") as fh:
        r = subprocess.run([str(a2minix), "cat", str(card),
                            "/bin/" + TOOL], stdout=fh,
                           stderr=subprocess.PIPE)
    if r.returncode != 0:
        raise SetupError("a2minix cat /bin/%s failed: %s" %
                         (TOOL, r.stderr.decode("latin1")[:200]))
    return dst


def verify_binary(bin_path, source):
    raw = bin_path.read_bytes()
    sha = hashlib.sha256(raw).hexdigest()
    n, h = PINNED[TOOL]
    check(len(raw) == n and sha == h,
          "%s /bin/%s provenance mismatch: size=%d sha256=%s" %
          (source, TOOL, len(raw), sha))


def main(argv=None):
    ap = argparse.ArgumentParser(
        description="A2-3708 shipped 65C02 tac option and edge suite")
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
        bin_path = None
        card = None
        card_sha = None
        if args.bin_dir:
            bd = Path(args.bin_dir)
            if not bd.is_dir():
                raise SetupError("--bin-dir is not a directory: %s" % bd)
            bin_path = bd / TOOL
            if not bin_path.is_file():
                raise SetupError("missing %s in --bin-dir" % bin_path)
            verify_binary(bin_path, "bin-dir %s" % bd)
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
            print("A2-3708 card: %s size=%d sha256=%s" %
                  (card, card.stat().st_size, card_sha))
        self_check_models()
        print("A2-3708 oracle: independent source-model self-check PASS")
        work_root = ROOT / "build" / "tmp"
        work_root.mkdir(parents=True, exist_ok=True)
        work = Path(tempfile.mkdtemp(prefix="a2-3708-",
                                     dir=str(work_root)))
        try:
            if bin_path is None:
                bin_path = extract_bin(card, work)
                verify_binary(bin_path, "card %s" % card)
            harness = compile_harness(work)
            g = Guest(bin_path, harness, work)
            failures = []
            for name, fn in CASES:
                before = g.runs
                try:
                    fn(g)
                    print("PASS %-66s %2d runs" %
                          (name, g.runs - before))
                except Exception as exc:
                    failures.append((name, str(exc)))
                    print("FAIL %-66s %2d runs" %
                          (name, g.runs - before))
                    print("     %s" % str(exc).replace("\n", "\n     "))
                if g.runs <= before:
                    failures.append((name, "case executed zero guest runs"))
            if card is not None and card_sha is not None:
                after = hashlib.sha256(card.read_bytes()).hexdigest()
                check(after == card_sha, "source card was modified")
            if failures:
                print("SUMMARY: %d cases, %d guest runs, %d failed, "
                      "0 MAME boots" % (len(CASES), g.runs, len(failures)))
                print("A2-3708: FAIL (%d failed cases)" % len(failures))
                return 1
            print("SUMMARY: %d cases, %d shipped-binary guest runs, "
                  "0 failed, 0 MAME boots" % (len(CASES), g.runs))
            print("A2-3708: PASS (%d cases, %d guest runs, 0 MAME boots; "
                  "shipped /bin/tac)" % (len(CASES), g.runs))
            return 0
        finally:
            if args.keep:
                print("work dir kept: %s" % work)
            else:
                shutil.rmtree(work, ignore_errors=True)
    except SetupError as exc:
        print("A2-3708: SETUP ERROR: %s" % exc, file=sys.stderr)
        return 2
    except Failure as exc:
        print("A2-3708: FAIL: %s" % exc, file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
