#!/usr/bin/env python3
"""A2-3898: shipped 65C02 /bin/{base64,mktemp,readlink} option/edge suite.

P1-COMMAND-OPTION-TEST-COVERAGE (batch-3, author mode). The shipped
maux-direct-workstation.hdv /bin/base64, /bin/mktemp and /bin/readlink had
no dedicated shipped-binary option/edge host suite. This drop-in closes
that gap against the actual 65C02 binaries, with independent source-derived
Python models:

  * base64 (apps/maux/base64.c + cli_help.h + sdk getopt/atoi + rw.c):
      - cli_help runs before getopt over the leading dash run: -h/--help
        anywhere there wins (even after unknown dash tokens or "-"), prints
        usage on stderr and exits 0; first non-dash operand or "--" stops
        the scan.
      - getopt "diw:" accepts clusters, attached/separate -w, stops at the
        first operand or "--"; illegal options print the getopt diagnostic
        plus usage and exit 1; missing -w argument prints its own diagnostic
        plus usage; negative/overflowed wrap sizes print the invalid-wrap
        message and exit 1 immediately. atoi accepts leading blanks/sign
        and stops at the first non-digit (so "-wabc" is 0, "-w+4" is 4).
      - Encode: raw input (fd0 gets maux_set_binary(0, 1); files are binary),
        standard RFC 4648 base64 with a newline after every `wrap` output
        chars and a final newline when wrap>0 and any chars were emitted;
        wrap=0 emits no newlines. fd1 stays text mode (LF -> $8D, bit 7
        set), and any failed fd1 write sets rc 1 with no diagnostic.
      - Decode: input fd0 is text-mode read (7-bit mask, CR->LF), files raw;
        whitespace is skipped, alphabet chars are masked to 7 bits, '='
        padding accepts only after >=2 data chars, extra data after a
        padded group is invalid, -i ignores unknown bytes but not misplaced
        padding; invalid input (including a trailing partial group after a
        final buffer flush) prints "base64: invalid input" and exits 1,
        while bytes already flushed in 252-byte output batches remain.
        fd1 is maux_set_binary(1, 1) raw; failed writes exit 1 silently.
      - Open/read errors print "base64: PATH: strerror" / "base64: read
        error: strerror"; strerror follows sdk osmaperrno + strerror.c.
  * mktemp (apps/maux/mktemp.c + mktemp_core.h + cli_help.h + tf + fs):
      - Help scan first; own loop accepts -d anywhere, -p DIR (consumes the
        next token verbatim when present, last wins, even after a given
        template), one template (last positional only), "-" and "" are
        templates; unknown leading-dash options, "--", second operands and
        a missing -p argument print usage and exit 2.
      - Template is given else DIR + "/tmp.XXXXXX" else
        "/tmp/tmp.XXXXXX", copied into a 96-byte buffer (max 95 chars;
        longer prints "mktemp: template or -p directory is too long", rc 1).
      - Seed is SYS_TICK ticks XOR (bank-id << 8); the 32-bit unsigned LCG
        mk_name() and mk_expand() replace the LAST run of >=6 X's (cycling
        the 6-char name for longer runs). mk_try tries 128 salts; each
        candidate is mkdir(0700) for -d or open(O_CREAT|O_EXCL|O_WRONLY,
        0600) otherwise. Paths over the 64-byte maux_mkpath ceiling fail
        before the syscall (no log line); SYS_CREAT duplicate returns $47
        for files and $44 for directories, injected create errors hit first,
        and an injected open error after a successful create leaves the
        file behind and retries the next salt. Exhaustion/no-X prints
        "mktemp: cannot create a unique name from TMPL after 128 attempts"
        and exits 1.
      - Success prints the candidate path + LF on fd1 text mode; write
        failures do not change rc.
  * readlink (apps/maux/readlink.c + sdk stub_readlink/realpath):
      - No cli_help and no getopt: its parser accepts only -f clusters
        (repeated f allowed), "--" ends options, options may follow the
        operand, one operand required (including a lone "-", or any token
        after "--"); anything else prints "usage: readlink [-f] path" on
        stderr and exits 2 (so -h/--help are usage errors, rc 2).
      - Without -f, or when realpath fails, the SDK stub_readlink() always
        sets ENOSYS without a syscall, so readlink prints
        "readlink: 'PATH': operation not supported on this filesystem" on
        stderr and exits 1 even for existing files/dirs.
      - -f calls realpath(): stat (maux_mkpath + GFI) must succeed; relative
        paths are joined under the "/IN" prefix with the SDK's 65-byte
        full-path guard (len(path) > 60 fails), then maux_mkpath resolves
        "."/".." and duplicate "/" characters. Success prints the resolved
        path + LF on fd1 text mode, rc 0; write errors are ignored.

The suite extracts the actual shipped binaries from the staged
maux-direct-workstation.hdv with build/tools/a2minix, logs size + SHA-256
provenance (never fatal pins: a future rebuild legitimately changes them),
compiles the tracked $FF00 cmdsim harness
(os/maux/direct/test/cmdsim_a2_3188.c) with vendored vrEmu6502 under
-Werror, and runs every fixture under vrEmu6502. Exit status, stdout bytes,
stderr bytes and selected harness create/open traces are compared against
the independent models. No host GNU utility is used as an oracle. HOST
simulation only (0 MAME boots, 0 Docker, 0 physical access).

The cardless structural stage (--cardless) validates tracked wiring,
compiles the harness and self-checks the models; without a staged card
this reports SKIP (never PASS) and runs 0 guest binaries. A normal run
without a staged card fails closed (exit 2).

Usage: test-a2-A2-3898-cmd-opt.py [--card HDV] [--bin-dir DIR]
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
TOOLS = ("base64", "mktemp", "readlink")
# Shipped binaries are freshly built per run: size/SHA-256 is provenance
# logged by the provenance cases, never a fatal equality pin.

MAX_CYCLES = 30_000_000
USAGE_BASE64 = b"usage: base64 [-d] [-i] [-w cols] [file]\n"
USAGE_MKTEMP = b"usage: mktemp [-d] [-p dir] [template]\n"
USAGE_READLINK = b"usage: readlink [-f] path\n"
B64_ALPHABET = ("ABCDEFGHIJKLMNOPQRSTUVWXYZ"
                "abcdefghijklmnopqrstuvwxyz0123456789+/")
MKTEMP_ALPHABET = ("ABCDEFGHIJKLMNOPQRSTUVWXYZ"
                   "abcdefghijklmnopqrstuvwxyz0123456789")
U32 = 0xFFFFFFFF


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
        raise Failure("%s: got %r, want %r" % (what, got, want))


def text_encode(data):
    """rw.c fd 0-2 text write: LF -> $8D, every byte OR $80."""
    if isinstance(data, str):
        data = data.encode("latin1")
    return bytes((0x0D if b == 0x0A else b) | 0x80 for b in data)


def text_stdin(data):
    """rw.c fd0 text read: mask to 7 bits, CR -> LF."""
    return bytes((0x0A if (b & 0x7F) == 0x0D else (b & 0x7F)) for b in data)


# ------------------------------------------------------- SDK path / errors

def _isdot(s, i):
    if i >= len(s) or s[i] != ".":
        return 0
    if i + 1 >= len(s) or s[i + 1] == "/":
        return 1
    if s[i + 1] == "." and (i + 2 >= len(s) or s[i + 2] == "/"):
        return 2
    return 0


def maux_mkpath(name, prefix="/IN"):
    """SDK maux_mkpath (sdk/maux/common/fileio.c): normalized path or None."""
    dots = False
    for i, _ch in enumerate(name):
        if (i == 0 or name[i - 1] == "/") and _isdot(name, i):
            dots = True
            break
    if not dots:
        out = []
        for ch in name:
            ch = chr(ord(ch) & 0x7F)
            if ch == "/" and out and out[-1] == "/":
                continue
            if len(out) == 64:
                return None
            out.append(ch)
        if len(out) > 1 and out[-1] == "/":
            out.pop()
        return "".join(out) if out else None
    out = list(prefix) if not name.startswith("/") else []
    if out and out[-1] == "/":
        out.pop()
    i, n = 0, len(name)
    while i < n:
        while i < n and name[i] == "/":
            i += 1
        if i >= n:
            break
        k = _isdot(name, i)
        if k == 2:
            while out:
                ch = out.pop()
                if ch == "/":
                    break
            i += k
            continue
        if k == 1:
            i += k
            continue
        if len(out) == 64:
            return None
        out.append("/")
        while i < n and name[i] != "/":
            if len(out) == 64:
                return None
            out.append(chr(ord(name[i]) & 0x7F))
            i += 1
    if not out:
        out.append("/")
    return "".join(out)


def path_basename(name):
    """cmdsim mli_path: final path segment of the SDK-normalized path, upper."""
    norm = maux_mkpath(name)
    if norm is None:
        return None
    seg = norm.rsplit("/", 1)[-1]
    return seg.upper()


_OSERROR_ERRNO = {
    0x27: 5, 0x2B: 13, 0x40: 2, 0x42: 24, 0x43: 9, 0x44: 2, 0x45: 2,
    0x46: 2, 0x47: 17, 0x48: 28, 0x49: 28, 0x4A: 22, 0x4B: 22,
    0x4D: 22, 0x4E: 13, 0x50: 16, 0x52: 22, 0x53: 22, 0x2F: 19,
    0x51: 5, 0x5A: 5, 0xE0: 12, 0xE1: 22, 0xE2: 38, 0xE3: 10,
    0xE4: 11, 0xE5: 32, 0xE7: 7, 0xE8: 4, 0xE9: 24, 0xEB: 8,
    0xEC: 20, 0xED: 21, 0xEE: 39, 0xEF: 30, 0xF1: 1,
}
_STRERROR = {
    0: "Success", 1: "Operation not permitted",
    2: "No such file or directory", 4: "Interrupted system call",
    5: "Input/output error", 7: "Argument list too long",
    8: "Exec format error", 9: "Bad file descriptor",
    10: "No child processes", 11: "Resource temporarily unavailable",
    12: "Cannot allocate memory", 13: "Permission denied",
    16: "Device or resource busy", 17: "File exists",
    19: "No such device", 20: "Not a directory", 21: "Is a directory",
    22: "Invalid argument", 24: "Too many open files",
    28: "No space left on device", 30: "Read-only file system",
    32: "Broken pipe", 38: "Function not implemented",
    39: "Directory not empty",
}


def strerror_for_oserror(code):
    """sdk/maux/common/osmaperrno.c + strerror.c for the llvm-mos numbers."""
    if code == 0:
        return "Success"
    err = _OSERROR_ERRNO.get(code, 85)
    return _STRERROR.get(err, "Unknown error %03d" % err)


def _fd_error_map(spec):
    if not spec:
        return {}
    if isinstance(spec, dict):
        return dict(spec)
    fd, code = spec
    return {int(fd): int(code)}


def _norm_files(files):
    return {k.upper(): bytes(v) for k, v in (files or {}).items()}


def _norm_name_map(m):
    return {k.upper(): int(v) for k, v in (m or {}).items()}


def _cli_help(args, reserved_h=False):
    """apps/maux/cli_help.h CLI_H_PLAIN scan."""
    for a in args:
        if not a.startswith("-"):
            break
        if a == "--":
            break
        if a == "--help":
            return True
        if not reserved_h and a == "-h":
            return True
    return False


def _atoi(s):
    """C atoi(): leading blanks, optional sign, decimal digits, stop at junk."""
    i = 0
    while i < len(s) and s[i] in " \t\n\v\f\r":
        i += 1
    sign = 1
    if i < len(s) and s[i] in "+-":
        if s[i] == "-":
            sign = -1
        i += 1
    val = 0
    while i < len(s) and s[i].isdigit():
        val = val * 10 + (ord(s[i]) - 48)
        i += 1
    return sign * val


# ---------------------------------------------------------- base64 model

def base64_encode_text(data, wrap):
    if not data:
        return b""
    out = bytearray()
    col = 0
    for i in range(0, len(data), 3):
        chunk = data[i:i + 3]
        a = chunk[0]
        b = chunk[1] if len(chunk) > 1 else 0
        c = chunk[2] if len(chunk) > 2 else 0
        chars = [
            B64_ALPHABET[a >> 2],
            B64_ALPHABET[((a & 3) << 4) | (b >> 4)],
            B64_ALPHABET[((b & 15) << 2) | (c >> 6)] if len(chunk) > 1 else "=",
            B64_ALPHABET[c & 63] if len(chunk) > 2 else "=",
        ]
        if len(chunk) == 1:
            chars[2] = "="
            chars[3] = "="
        elif len(chunk) == 2:
            chars[3] = "="
        for ch in chars:
            out.extend(ch.encode("ascii"))
            if wrap > 0:
                col += 1
                if col >= wrap:
                    out.append(0x0A)
                    col = 0
    if wrap > 0 and col > 0:
        out.append(0x0A)
    return bytes(out)


_B64VAL = {}
for _i in range(26):
    _B64VAL[ord("A") + _i] = _i
    _B64VAL[ord("a") + _i] = _i + 26
for _i in range(10):
    _B64VAL[ord("0") + _i] = _i + 52
_B64VAL[ord("+")] = 62
_B64VAL[ord("/")] = 63


def base64_decode_model(data, ignore, werr):
    out = bytearray()
    outbuf = bytearray()
    q = []
    pad = 0

    def invalid():
        if 2 not in werr:
            return text_encode(b"base64: invalid input\n")
        return b""

    for raw in data:
        c = raw & 0x7F
        if c in (0x0A, 0x0D, 0x20, 0x09):
            continue
        if c == 0x3D:
            if len(q) < 2:
                return 1, bytes(out), invalid()
            q.append(0)
            pad += 1
        else:
            v = _B64VAL.get(c)
            if v is None:
                if ignore:
                    continue
                return 1, bytes(out), invalid()
            if pad > 0:
                return 1, bytes(out), invalid()
            q.append(v)
        if len(q) == 4:
            outbuf.append(((q[0] << 2) | (q[1] >> 4)) & 0xFF)
            if pad < 2:
                outbuf.append((((q[1] & 15) << 4) | (q[2] >> 2)) & 0xFF)
            if pad < 1:
                outbuf.append((((q[2] & 3) << 6) | q[3]) & 0xFF)
            if len(outbuf) >= 252:
                if 1 in werr:
                    return 1, bytes(out), b""
                out.extend(outbuf)
                outbuf.clear()
            q = []
            pad = 0
    if outbuf:
        if 1 in werr:
            return 1, bytes(out), b""
        out.extend(outbuf)
    if q:
        return 1, bytes(out), invalid()
    return 0, bytes(out), b""


def base64_model(args, stdin=b"", files=None, dirs=(), open_errors=None,
                 read_errors=None, read_error_fd=None, write_error_fd=None):
    """Independent model of apps/maux/base64.c + cli_help + getopt + rw."""
    files = _norm_files(files)
    dirs = {d.upper() for d in (dirs or ())}
    open_errors = _norm_name_map(open_errors)
    read_errors = _norm_name_map(read_errors)
    rerr_fd = _fd_error_map(read_error_fd)
    werr_fd = _fd_error_map(write_error_fd)

    def emit_err(text):
        if 2 in werr_fd:
            return b""
        return text_encode(text)

    if _cli_help(args):
        return 0, b"", emit_err(USAGE_BASE64.decode("latin1"))

    decode = False
    ignore = False
    wrap = 76
    optind = 0
    while optind < len(args):
        a = args[optind]
        if not a or a[0] != "-" or len(a) == 1:
            break
        if a == "--":
            optind += 1
            break
        pos = 1
        consumed = False
        while pos < len(a):
            ch = a[pos]
            if ch in ("d", "i"):
                if ch == "d":
                    decode = True
                else:
                    ignore = True
                pos += 1
                continue
            if ch == "w":
                if pos + 1 < len(a):
                    optarg = a[pos + 1:]
                    optind += 1
                elif optind + 1 < len(args):
                    optarg = args[optind + 1]
                    optind += 2
                else:
                    diag = "base64: option requires an argument -- w\n"
                    return 1, b"", emit_err(
                        diag + USAGE_BASE64.decode("latin1"))
                wrap = _atoi(optarg)
                if wrap < 0:
                    return 1, b"", emit_err(b"base64: invalid wrap size\n")
                consumed = True
                break
            diag = "base64: illegal option -- %s\n" % ch
            return 1, b"", emit_err(diag + USAGE_BASE64.decode("latin1"))
        if consumed:
            continue
        optind += 1

    path = None
    fd = 0
    data = stdin
    file_base = None
    if optind < len(args) and args[optind] != "-":
        path = args[optind]
        file_base = path_basename(path)
        if file_base is None:
            return 1, b"", emit_err(
                "base64: %s: %s\n" % (path, strerror_for_oserror(0x40)))
        if file_base in open_errors:
            code = open_errors[file_base]
            return 1, b"", emit_err(
                "base64: %s: %s\n" % (path, strerror_for_oserror(code)))
        if file_base in dirs or file_base not in files:
            return 1, b"", emit_err(
                "base64: %s: %s\n" % (path, strerror_for_oserror(0x44)))
        fd = 3
        data = files[file_base]

    def read_failure():
        if fd == 0:
            code = rerr_fd.get(0)
        else:
            code = rerr_fd.get(fd)
            if code is None:
                code = read_errors.get(file_base)
        if code is None:
            return None
        return emit_err("base64: read error: %s\n" %
                        strerror_for_oserror(code))

    if decode:
        err = read_failure()
        if err is not None:
            return 1, b"", err
        if fd == 0:
            data = text_stdin(data)
        rrc, rout, rerr = base64_decode_model(data, ignore, werr_fd)
        return rrc, rout, rerr

    err = read_failure()
    if err is not None:
        return 1, b"", err
    enc = base64_encode_text(data, wrap)
    if not enc:
        return 0, b"", b""
    if 1 in werr_fd:
        return 1, b"", b""
    return 0, text_encode(enc), b""


# ---------------------------------------------------------- mktemp model

def mk_name_model(seed, salt):
    s = (seed ^ ((salt * 0x9E3779B9) & U32) ^ 0x2545F491) & U32
    out = []
    for _ in range(6):
        s = (s * 1103515245 + 12345) & U32
        out.append(MKTEMP_ALPHABET[(s >> 16) % 62])
    return "".join(out)


def mk_expand_model(tmpl, name):
    n = len(tmpl)
    run = start = best_start = best_run = 0
    for i, ch in enumerate(tmpl):
        if ch == "X":
            if run == 0:
                start = i
            run += 1
        else:
            if run >= 6:
                best_start, best_run = start, run
            run = 0
    if run >= 6:
        best_start, best_run = start, run
    if best_run == 0:
        return None
    out = []
    k = 0
    for i, ch in enumerate(tmpl):
        if best_start <= i < best_start + best_run:
            out.append(name[k % 6])
            k += 1
        else:
            out.append(ch)
    return "".join(out)


def mktemp_model(args, files=None, dirs=(), create_errors=None,
                 open_errors=None, write_error_fd=None, tick_step=1,
                 bank_id=1, trace=None):
    """Independent model of apps/maux/mktemp.c + mktemp_core.h + tf/fs."""
    files = _norm_files(files)
    dirs = {d.upper() for d in (dirs or ())}
    create_errors = _norm_name_map(create_errors)
    open_errors = _norm_name_map(open_errors)
    werr_fd = _fd_error_map(write_error_fd)

    def emit_out(text):
        if 1 in werr_fd:
            return b""
        return text_encode(text.encode("latin1"))

    def emit_err(text):
        if 2 in werr_fd:
            return b""
        return text_encode(text.encode("latin1"))

    def log_event(s):
        if trace is not None:
            trace.append(s)

    if _cli_help(args):
        return 0, b"", emit_err(USAGE_MKTEMP.decode("latin1"))

    isdir = False
    given = None
    pdir = None
    i = 0
    while i < len(args):
        a = args[i]
        if a == "-d":
            isdir = True
        elif a == "-p" and i + 1 < len(args):
            pdir = args[i + 1]
            i += 1
        elif a and a[0] == "-" and len(a) > 1 and given is None:
            return 2, b"", emit_err(USAGE_MKTEMP.decode("latin1"))
        elif given is None:
            given = a
        else:
            return 2, b"", emit_err(USAGE_MKTEMP.decode("latin1"))
        i += 1

    if given is not None:
        if len(given) > 95:
            return 1, b"", emit_err(
                "mktemp: template or -p directory is too long\n")
        tmpl = given
    elif pdir is not None:
        if len(pdir) + len("/tmp.XXXXXX") > 95:
            return 1, b"", emit_err(
                "mktemp: template or -p directory is too long\n")
        tmpl = pdir + "/tmp.XXXXXX"
    else:
        tmpl = "/tmp/tmp.XXXXXX"

    ticks = int(tick_step) & U32
    seed = (ticks ^ (((int(bank_id) & 0xFF) << 8))) & U32
    present_files = set(files)
    present_dirs = set(dirs)
    for salt in range(128):
        name = mk_name_model(seed, salt)
        out = mk_expand_model(tmpl, name)
        if out is None:
            break
        base = path_basename(out)
        if base is None:
            continue
        if isdir:
            if base in create_errors:
                code = create_errors[base]
                log_event("creat name=%s result=err=0x%02X" % (base, code))
                continue
            if base in present_files:
                log_event("creat name=%s result=err=0x47" % base)
                continue
            if base in present_dirs:
                log_event("creat name=%s result=err=0x44" % base)
                continue
            log_event("creat name=%s result=ok" % base)
            return 0, emit_out(out + "\n"), b""
        # open(O_CREAT|O_EXCL|O_WRONLY): SYS_CREAT then SYS_OPEN
        if base in create_errors:
            code = create_errors[base]
            log_event("creat name=%s result=err=0x%02X" % (base, code))
            continue
        if base in present_files:
            log_event("creat name=%s result=err=0x47" % base)
            continue
        if base in present_dirs:
            log_event("creat name=%s result=err=0x44" % base)
            continue
        log_event("creat name=%s result=ok" % base)
        present_files.add(base)
        if base in open_errors:
            code = open_errors[base]
            log_event("open name=%s result=err=0x%02X" % (base, code))
            continue
        log_event("open name=%s fd=3 access=0x03 result=ok" % base)
        return 0, emit_out(out + "\n"), b""
    return 1, b"", emit_err(
        "mktemp: cannot create a unique name from %s after 128 attempts\n" %
        tmpl)


# -------------------------------------------------------- readlink model

def readlink_parse(args):
    canonical = False
    path = None
    ops = 0
    i = 0
    while i < len(args):
        a = args[i]
        if a.startswith("-") and len(a) > 1 and a[1] != "-":
            for ch in a[1:]:
                if ch != "f":
                    return None
                canonical = True
            i += 1
        elif a == "--":
            i += 1
            break
        elif a.startswith("-") and len(a) > 1:
            return None
        else:
            if ops == 0:
                path = a
            ops += 1
            i += 1
    while i < len(args):
        if ops == 0:
            path = args[i]
        ops += 1
        i += 1
    if ops != 1:
        return None
    return canonical, path


def readlink_realpath(path, files, dirs):
    if not path:
        return None
    base = path_basename(path)
    if base is None:
        return None
    if base not in files and base not in dirs:
        return None
    if path.startswith("/"):
        full = path
    else:
        if len("/IN") + len(path) + 2 > 65:
            return None
        full = "/IN/" + path
    return maux_mkpath(full)


def readlink_model(args, files=None, dirs=(), write_error_fd=None):
    """Independent model of apps/maux/readlink.c + stub_readlink/realpath."""
    files = _norm_files(files)
    dirs = {d.upper() for d in (dirs or ())}
    werr_fd = _fd_error_map(write_error_fd)

    def emit_out(text):
        if 1 in werr_fd:
            return b""
        return text_encode(text.encode("latin1"))

    def emit_err(text):
        if 2 in werr_fd:
            return b""
        return text_encode(text.encode("latin1"))

    parsed = readlink_parse(args)
    if parsed is None:
        return 2, b"", emit_err(USAGE_READLINK.decode("latin1"))
    canonical, path = parsed
    if canonical:
        resolved = readlink_realpath(path, files, dirs)
        if resolved is not None:
            return 0, emit_out(resolved + "\n"), b""
    msg = ("readlink: '%s': operation not supported on this filesystem\n" %
           path)
    return 1, b"", emit_err(msg)


# ------------------------------------------------------------ self-check

def self_check_models():
    eq("text_encode LF", text_encode(b"hi\n"), bytes([0xE8, 0xE9, 0x8D]))
    eq("text_stdin", text_stdin(b"A\r\n\xff\x8d\x00"), b"A\n\n\x7f\n\x00")
    eq("mkpath simple", maux_mkpath("/tmp/x.XXXXXX"), "/tmp/x.XXXXXX")
    eq("mkpath dots", maux_mkpath("/IN/./sub/../f"), "/IN/f")
    eq("mkpath leading dots", maux_mkpath("../f"), "/f")
    eq("mkpath root", maux_mkpath("/"), "/")
    eq("mkpath empty", maux_mkpath(""), None)
    eq("mkpath 64", maux_mkpath("a" * 64), "a" * 64)
    eq("mkpath 65", maux_mkpath("a" * 65), None)
    eq("base64 enc abc", base64_encode_text(b"abc", 76), b"YWJj\n")
    eq("base64 enc wrap4", base64_encode_text(b"abcdef", 4),
       b"YWJj\nZGVm\n")
    eq("base64 enc wrap5", base64_encode_text(b"abcdef", 5),
       b"YWJjZ\nGVm\n")
    eq("base64 enc wrap0", base64_encode_text(b"abcdef", 0), b"YWJjZGVm")
    eq("base64 enc empty", base64_encode_text(b"", 76), b"")
    eq("base64 enc pad", base64_encode_text(b"a", 76), b"YQ==\n")
    eq("base64 model abc", base64_model([], stdin=b"abc"),
       (0, text_encode(b"YWJj\n"), b""))
    eq("base64 model help", base64_model(["-h"]),
       (0, b"", text_encode(USAGE_BASE64)))
    eq("base64 model help scan", base64_model(["-z", "-h"]),
       (0, b"", text_encode(USAGE_BASE64)))
    eq("base64 model illegal", base64_model(["-z"]),
       (1, b"", text_encode(b"base64: illegal option -- z\n" +
                            USAGE_BASE64)))
    eq("base64 model badwrap", base64_model(["-w-1"]),
       (1, b"", text_encode(b"base64: invalid wrap size\n")))
    eq("base64 model dec", base64_model(["-d"], stdin=b"YWJj"),
       (0, b"abc", b""))
    eq("base64 model dec pad", base64_model(["-d"], stdin=b"YQ=="),
       (0, b"a", b""))
    eq("base64 model dec bad", base64_model(["-d"], stdin=b"YQ$=="),
       (1, b"", text_encode(b"base64: invalid input\n")))
    eq("base64 model dec ignore", base64_model(["-di"], stdin=b"YQ$=="),
       (0, b"a", b""))
    eq("base64 model dec partial", base64_model(["-d"], stdin=b"YWJ"),
       (1, b"", text_encode(b"base64: invalid input\n")))
    eq("base64 model dec flush-then-invalid",
       base64_model(["-d"], stdin=b"QUJD" * 84 + b"!"),
       (1, b"ABC" * 84, text_encode(b"base64: invalid input\n")))
    eq("base64 model dec writeerr empty", base64_model(
        ["-d"], stdin=b"", write_error_fd=(1, 0x27)), (0, b"", b""))
    eq("base64 model enc writeerr", base64_model(
        [], stdin=b"abc", write_error_fd=(1, 0x27)), (1, b"", b""))
    eq("base64 model missing", base64_model(["miss"]),
       (1, b"", text_encode(b"base64: miss: No such file or directory\n")))
    eq("mktemp model default", mktemp_model([]),
       (0, text_encode(b"/tmp/tmp.PY6YkK\n"), b""))
    eq("mktemp model tick bank", mktemp_model(
        ["/tmp/t.XXXXXX"], tick_step=7, bank_id=3),
       (0, text_encode(b"/tmp/t.S4atwO\n"), b""))
    eq("mktemp model last run", mktemp_model(["a.XXXXXX/b.XXXXXX"]),
       (0, text_encode(b"a.XXXXXX/b.PY6YkK\n"), b""))
    eq("mktemp model -d", mktemp_model(["-d", "/tmp/d.XXXXXX"]),
       (0, text_encode(b"/tmp/d.PY6YkK\n"), b""))
    eq("mktemp model p", mktemp_model(["-p", "/var/tmp"]),
       (0, text_encode(b"/var/tmp/tmp.PY6YkK\n"), b""))
    eq("mktemp model no X", mktemp_model(["foo"]),
       (1, b"", text_encode(
           b"mktemp: cannot create a unique name from foo after 128 attempts\n")))
    eq("mktemp model too long", mktemp_model(["A" * 96]),
       (1, b"", text_encode(
           b"mktemp: template or -p directory is too long\n")))
    tr = []
    eq("mktemp model collision", mktemp_model(
        ["/tmp/c.XXXXXX"], files={"C.PY6YKK": b"x"}, trace=tr),
       (0, text_encode(b"/tmp/c.MEy6a5\n"), b""))
    eq("mktemp collision trace", tr,
       ["creat name=C.PY6YKK result=err=0x47",
        "creat name=C.MEY6A5 result=ok",
        "open name=C.MEY6A5 fd=3 access=0x03 result=ok"])
    tr = []
    eq("mktemp model open err", mktemp_model(
        ["/tmp/e.XXXXXX"], open_errors={"E.PY6YKK": 0x27}, trace=tr),
       (0, text_encode(b"/tmp/e.MEy6a5\n"), b""))
    eq("mktemp open err trace", tr,
       ["creat name=E.PY6YKK result=ok",
        "open name=E.PY6YKK result=err=0x27",
        "creat name=E.MEY6A5 result=ok",
        "open name=E.MEY6A5 fd=3 access=0x03 result=ok"])
    eq("readlink model missing", readlink_model(["f"]),
       (1, b"", text_encode(
           b"readlink: 'f': operation not supported on this filesystem\n")))
    eq("readlink model -f", readlink_model(
        ["-f", "f"], files={"F": b"x"}),
       (0, text_encode(b"/IN/f\n"), b""))
    eq("readlink model -f dots", readlink_model(
        ["-f", "./sub/../f"], files={"F": b"x"}),
       (0, text_encode(b"/IN/f\n"), b""))
    eq("readlink model -f abs", readlink_model(
        ["-f", "/a/b"], files={"B": b"x"}),
       (0, text_encode(b"/a/b\n"), b""))
    eq("readlink model usage", readlink_model(["-h"]),
       (2, b"", text_encode(USAGE_READLINK)))
    eq("readlink model dash path", readlink_model(["--", "-f"]),
       (1, b"", text_encode(
           b"readlink: '-f': operation not supported on this filesystem\n")))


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
            create_errors=None, tick_step=None, bank_id=None,
            maxcycles=MAX_CYCLES):
        self.runs += 1
        tool = self.bin.name
        d = self.work / ("%s-run%04d" % (tool, self.runs))
        d.mkdir()
        (d / "stdin").write_bytes(stdin)
        cmd = [str(self.harness), str(self.bin), str(d / "stdin"),
               str(d / "stdout"), str(d / "stderr"), str(maxcycles),
               "--arg", tool]
        for a in args:
            cmd += ["--arg", a]
        for name, data in sorted((files or {}).items()):
            p = d / ("r_" + name)
            p.write_bytes(data)
            cmd += ["--rfile", "%s=%s" % (name, p)]
        for name in dirs:
            cmd += ["--dir", name]
        for name, code in sorted((create_errors or {}).items()):
            cmd += ["--create-error", "%s:0x%02X" % (name, code)]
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
        if tick_step is not None:
            cmd += ["--tick-step", str(tick_step)]
        if bank_id is not None:
            cmd += ["--bank-id", str(bank_id)]
        log_path = d / "log"
        cmd += ["--log", str(log_path)]
        if log_io:
            cmd += ["--log-io"]
        env = dict(os.environ)
        env.pop("CMDSIM_TRACE", None)
        r = subprocess.run(cmd, capture_output=True, timeout=120, env=env)
        out = (d / "stdout").read_bytes() if (d / "stdout").exists() else b""
        err = (d / "stderr").read_bytes() if (d / "stderr").exists() else b""
        if r.returncode in (124, 125):
            raise Failure("%s %r: harness rc=%d stderr=%r" %
                          (tool, args, r.returncode, r.stderr[:400]))
        hs = r.stderr
        if b"unimplemented syscall" in hs:
            raise Failure("%s %r: %r" % (tool, args, hs[:400]))
        cleaned = re.sub(rb"^cmdsim: cycles=.*\n?", b"", hs, flags=re.M)
        if cleaned.strip():
            raise Failure("%s %r: harness diagnostic %r" %
                          (tool, args, hs[:400]))
        m = re.search(rb"cmdsim: cycles=(\d+) syscalls=(\d+) "
                      rb"status=(-?\d+)", hs)
        cycles = int(m.group(1)) if m else -1
        syscalls = int(m.group(2)) if m else -1
        log = log_path.read_text(encoding="latin1") \
            if log_path.exists() else ""
        return Result(r.returncode, out, err, cycles, syscalls, log)


def parse_io_log(text):
    reads, writes = [], []
    rx = re.compile(r"^(read|write) fd=(\d+) req=(\d+) trans=(\d+)"
                    r"(?: err=0x([0-9A-Fa-f]+))?$")
    for line in text.splitlines():
        m = rx.match(line)
        if not m:
            continue
        rec = (int(m.group(2)), int(m.group(3)), int(m.group(4)),
               int(m.group(5), 16) if m.group(5) else None)
        (reads if m.group(1) == "read" else writes).append(rec)
    return reads, writes


def run_checked(g, args, trace_events=False, **kw):
    res = g.run(list(args), **kw)
    tool = g.bin.name
    model_kw = {k: v for k, v in kw.items()
                if k in ("stdin", "files", "dirs", "open_errors",
                         "read_errors", "read_error_fd", "write_error_fd",
                         "create_errors", "tick_step", "bank_id")}
    trace = [] if trace_events else None
    if tool == "base64":
        model_kw.pop("create_errors", None)
        model_kw.pop("tick_step", None)
        model_kw.pop("bank_id", None)
        mrc, mout, merr = base64_model(list(args), **model_kw)
    elif tool == "mktemp":
        model_kw.pop("stdin", None)
        model_kw.pop("read_errors", None)
        model_kw.pop("read_error_fd", None)
        mrc, mout, merr = mktemp_model(list(args), trace=trace, **model_kw)
    else:
        model_kw.pop("stdin", None)
        model_kw.pop("open_errors", None)
        model_kw.pop("read_errors", None)
        model_kw.pop("read_error_fd", None)
        model_kw.pop("create_errors", None)
        model_kw.pop("tick_step", None)
        model_kw.pop("bank_id", None)
        mrc, mout, merr = readlink_model(list(args), **model_kw)
    eq("%s %r rc" % (tool, args), res.rc, mrc)
    eq("%s %r stdout" % (tool, args), res.out, mout)
    eq("%s %r stderr" % (tool, args), res.err, merr)
    if trace_events:
        lines = [ln for ln in res.log.splitlines()
                 if ln.startswith(("creat ", "open "))]
        eq("%s %r create/open trace" % (tool, args), lines, trace)
    return res


# ------------------------------------------------------------------- cases

CASES = []


def case(tool, name):
    def deco(fn):
        CASES.append((tool, name, fn))
        return fn
    return deco


@case("base64", "provenance: shipped /bin/base64 logged + smoke")
def _(g):
    raw = g.bin.read_bytes()
    print("  provenance /bin/base64 size=%d sha256=%s" %
          (len(raw), hashlib.sha256(raw).hexdigest()))
    check(len(raw) > 0, "/bin/base64 empty")
    r = run_checked(g, [], stdin=b"hello\n")
    check(r.cycles > 0 and r.syscalls > 0, "smoke run executed")
    check(all(b & 0x80 for b in r.out), "fd1 text output high-bit")
    check(0x0A not in r.out, "no raw LF in fd1 text output")


@case("base64", "encode stdin/files: sizes, binary, padding, - operand")
def _(g):
    for data in (b"", b"a", b"ab", b"abc", b"abcde", b"hello\n",
                 bytes(range(16)), b"A" * 60, b"B" * 100,
                 bytes(range(256)), b"Z" * 1200,
                 b"\x00\x0d\x0a\x7f\x80\x8d\xff"):
        run_checked(g, [], stdin=data)
    for args, data in ((["-"], b"abc"), (["-"], b""),
                       (["-", "ignored"], b"abc")):
        run_checked(g, args, stdin=data)
    run_checked(g, ["f"], files={"f": b"hello\n"})
    run_checked(g, ["./f"], files={"f": b"hello\n"})
    run_checked(g, ["sub/f"], files={"f": bytes(range(64))})
    run_checked(g, ["f"], files={"f": b"Z" * 1500})
    run_checked(g, ["f"], files={"f": bytes(range(256)) * 4},
                read_chunk=(3, 13))
    run_checked(g, [], stdin=b"Z" * 700, read_chunk=(0, 7))
    run_checked(g, [], stdin=b"abc", write_chunk=(1, 7))


@case("base64", "encode -w forms: attached/separate/zero/large/atoi")
def _(g):
    data = b"abcdef"
    for args in (["-w", "4"], ["-w4"], ["-w", "0"], ["-w0"],
                 ["-w", "1"], ["-w1"], ["-w3"], ["-w5"], ["-w", "76"],
                 ["-w", "+4"], ["-wabc"], ["-w", "abc"],
                 ["-iw4"], ["-diw4"], ["-w", "4", "-w", "3"],
                 ["-w4", "-"], ["--", "-"], ["-w", "0", "f"]):
        run_checked(g, args, stdin=data if args[-1] != "f" else b"",
                    files={"f": b"abcdef"})
    for args in (["-w"], ["-w", "-1"], ["-w-1"], ["-w", "-"],
                 ["-w", " ", "abc"]):
        run_checked(g, args, stdin=b"abc")


@case("base64", "decode: round-trips, padding, whitespace, high-bit")
def _(g):
    for data in (b"", b"YWJj", b"YWI=", b"YQ==", b"YWJj\n", b" Y W\tJj\r\n",
                 b"QUJD" * 100, b"YWJj" * 84,
                 bytes([0xD9, 0xD7, 0xC1, 0xC1]),
                 b"\x8d\xc1\xc1\xc1", b"YQ==\r\n",
                 b"YWJj" * 84 + b"\x8d"):
        run_checked(g, ["-d"], stdin=data)
    run_checked(g, ["-di"], stdin=b"YQ$==\n")
    run_checked(g, ["-di"], stdin=b"YQ==AAAA")
    run_checked(g, ["-d"], stdin=b"YQ==AAAA")
    run_checked(g, ["-d"], stdin=b"YWJj", write_chunk=(1, 7))
    run_checked(g, ["-d"], stdin=b"YWJj", read_chunk=(0, 3))


@case("base64", "decode: invalid/alphabet/padding and flushed prefix")
def _(g):
    for data in (b"=", b"Y=", b"YQ===", b"YWJ", b"YQ$==", b"YWJj!",
                 b"YWJj" * 84 + b"!", b"QUJD" * 84 + b"=",
                 b"QUJD" * 84 + b"\x00", b"abc!", b"YQ=A"):
        run_checked(g, ["-d"], stdin=data)
    run_checked(g, ["-di"], stdin=b"QUJD" * 84 + b"!")
    run_checked(g, ["-d", "f"], files={"f": b"hello\n"})
    run_checked(g, ["-d", "f"], files={"f": b"YWJj"})
    run_checked(g, ["-d", "f"], files={"f": b"QUJD" * 90})


@case("base64", "cli help precedence, getopt errors, -- and operands")
def _(g):
    for args in (["-h"], ["--help"], ["-h", "5"], ["--help", "5"],
                 ["-z", "-h"], ["-z", "--help"], ["-", "-h"],
                 ["--", "-h"], ["-x", "--"], ["-x"], ["-z"],
                 ["-di", "-x"], ["--"], ["--", "-"], ["--", "f"],
                 ["--", "--help"], ["f", "-h"], ["f", "g"]):
        run_checked(g, args, stdin=b"abc", files={"f": b"filedata",
                                                  "g": b"g"})
    for args in (["-w"], ["-w", "-1"], ["-w-1"], ["-w", "-"], ["-w", "+x"]):
        run_checked(g, args, stdin=b"abc")


@case("base64", "open/read/write errors and injected harness faults")
def _(g):
    run_checked(g, ["miss"])
    run_checked(g, ["d"], dirs=("d",))
    run_checked(g, [""])
    run_checked(g, ["/"], files={"F": b"data"})
    run_checked(g, ["A" * 65], files={"A" * 65: b"data"})
    run_checked(g, ["./f"], files={"f": b"data"})
    run_checked(g, ["bad"], files={"bad": b"data"},
                open_errors={"bad": 0x27})
    run_checked(g, ["bad"], files={"bad": b"data"},
                open_errors={"bad": 0x4E})
    run_checked(g, ["bad"], files={"bad": b"data"},
                read_errors={"bad": 0x27})
    run_checked(g, ["-d", "bad"], files={"bad": b"YWJj"},
                read_errors={"bad": 0x4E})
    run_checked(g, [], stdin=b"data", read_error_fd=(0, 0x27))
    run_checked(g, ["-d"], stdin=b"YWJj", read_error_fd=(0, 0x27))
    run_checked(g, ["f"], files={"f": b"data"},
                read_error_fd=(3, 0x27))
    run_checked(g, [], stdin=b"abc", write_error_fd=(1, 0x27))
    run_checked(g, [], stdin=b"", write_error_fd=(1, 0x27))
    run_checked(g, ["-d"], stdin=b"YWJj", write_error_fd=(1, 0x27))
    run_checked(g, ["-d"], stdin=b"", write_error_fd=(1, 0x27))
    run_checked(g, ["-d"], stdin=b"QUJD" * 84 + b"!",
                write_error_fd=(1, 0x27))
    run_checked(g, ["-z"], write_error_fd=(2, 0x27))
    run_checked(g, ["miss"], write_error_fd=(2, 0x27))
    run_checked(g, ["-h"], write_error_fd=(2, 0x27))
    run_checked(g, ["f"], files={"f": b"data"},
                write_error_fd=(2, 0x27), read_errors={"f": 0x27})


@case("mktemp", "provenance + help/usage/argv parsing")
def _(g):
    raw = g.bin.read_bytes()
    print("  provenance /bin/mktemp size=%d sha256=%s" %
          (len(raw), hashlib.sha256(raw).hexdigest()))
    check(len(raw) > 0, "/bin/mktemp empty")
    for args in (["-h"], ["--help"], ["-h", "/tmp/x.XXXXXX"],
                 ["--help", "/tmp/x.XXXXXX"], ["-p", "-h"],
                 ["-x", "-h"], ["-", "-h"], ["-d", "-h"],
                 ["x.XXXXXX", "-h"], ["-x"], ["-z", "/tmp/x.XXXXXX"],
                 ["--"], ["-p"], ["x.XXXXXX", "-p"],
                 ["x.XXXXXX", "y.XXXXXX"], ["x.XXXXXX", "-x"]):
        run_checked(g, args)
    r = run_checked(g, ["/tmp/t.XXXXXX"])
    check(r.cycles > 0 and r.syscalls > 0, "smoke run executed")
    check(all(b & 0x80 for b in r.out), "fd1 text output high-bit")
    check(0x0A not in r.out, "no raw LF in fd1 text output")


@case("mktemp", "templates, -p, -d, tick/bank, repeated options")
def _(g):
    for args in ([], ["/tmp/foo.XXXXXX"], ["a.XXXXXX/b.XXXXXX"],
                 ["a.XXXXX/b.XXXXXX"], ["a.XXXXXXXX"],
                 ["x.XXXXXX/XXXXXX"], ["XXXXXX.XXXXXXX"],
                 ["foo", "-d"], ["/tmp/d.XXXXXX", "-d"], ["-d", "-d", "/tmp/d.XXXXXX"],
                 ["-p", "/var/tmp"], ["-p", ""], ["-p", "/a", "-p", "/bb"],
                 ["-p", "/var/tmp", "/x/y.XXXXXX"],
                 ["/x/y.XXXXXX", "-p", "/var/tmp"],
                 ["-p", "dir", "-d"], ["-p", "--"], ["-p", "-x"]):
        run_checked(g, args)
    run_checked(g, ["/tmp/t.XXXXXX"], tick_step=7, bank_id=3)
    run_checked(g, ["/tmp/t.XXXXXX"], tick_step=0, bank_id=1)
    run_checked(g, ["/tmp/t.XXXXXX"], tick_step=100, bank_id=5)
    run_checked(g, ["/tmp/t.XXXXXX"], tick_step=65535, bank_id=7)
    run_checked(g, ["/tmp/w.XXXXXX"], write_error_fd=(1, 0x27))
    run_checked(g, ["-x"], write_error_fd=(2, 0x27))
    run_checked(g, ["foo"], write_error_fd=(2, 0x27))


@case("mktemp", "collisions, create/open errors and retry trace")
def _(g):
    run_checked(g, ["/tmp/c.XXXXXX"], files={"C.PY6YKK": b"x"},
                trace_events=True)
    run_checked(g, ["/tmp/c.XXXXXX"], dirs=("C.PY6YKK",),
                trace_events=True)
    run_checked(g, ["-d", "/tmp/d.XXXXXX"], files={"D.PY6YKK": b"x"},
                trace_events=True)
    run_checked(g, ["-d", "/tmp/d.XXXXXX"], dirs=("D.PY6YKK",),
                trace_events=True)
    run_checked(g, ["/tmp/e.XXXXXX"],
                create_errors={"E.PY6YKK": 0x47}, trace_events=True)
    run_checked(g, ["/tmp/e.XXXXXX"],
                create_errors={"E.PY6YKK": 0x47,
                               "E.MEY6A5": 0x27}, trace_events=True)
    run_checked(g, ["/tmp/e.XXXXXX"],
                open_errors={"E.PY6YKK": 0x27}, trace_events=True)
    run_checked(g, ["/tmp/e.XXXXXX"],
                open_errors={"E.PY6YKK": 0x4E,
                             "E.MEY6A5": 0x27}, trace_events=True)
    run_checked(g, ["-d", "/tmp/e.XXXXXX"],
                create_errors={"E.PY6YKK": 0x4E}, trace_events=True)
    run_checked(g, ["/tmp/t.XXXXXX"], tick_step=7, bank_id=3,
                create_errors={"T.S4ATWO": 0x47}, trace_events=True)
    run_checked(g, ["/tmp/w.XXXXXX"], open_errors={"W.PY6YKK": 0x27},
                write_error_fd=(1, 0x27), trace_events=True)


@case("mktemp", "template/path limits and exhaustion diagnostics")
def _(g):
    run_checked(g, ["foo"])
    run_checked(g, ["a.XXXXX"])
    run_checked(g, [""])
    run_checked(g, ["-"])
    for args in (["A" * 95], ["A" * 96], ["A" * 89 + "XXXXXX"],
                 ["A" * 90 + "XXXXXX"], ["-p", "A" * 84],
                 ["-p", "A" * 85], ["-p", "A" * 95], ["-p", "A" * 96]):
        run_checked(g, args)
    # 64-byte path is creatable; 65 bytes fails maux_mkpath before syscalls.
    p64 = "P" * 58 + "XXXXXX"
    p65 = "P" * 59 + "XXXXXX"
    run_checked(g, [p64], trace_events=True)
    run_checked(g, [p65], trace_events=True)
    run_checked(g, ["-d", p64], trace_events=True)
    run_checked(g, ["-d", p65], trace_events=True)


@case("readlink", "provenance + usage and parser edges")
def _(g):
    raw = g.bin.read_bytes()
    print("  provenance /bin/readlink size=%d sha256=%s" %
          (len(raw), hashlib.sha256(raw).hexdigest()))
    check(len(raw) > 0, "/bin/readlink empty")
    for args in (["-h"], ["--help"], [], ["--"], ["a", "b"],
                 ["-x", "f"], ["-fx", "f"], ["-f", "a", "b"],
                 ["-f", "--"], ["-f", "--", "f", "g"],
                 ["-x", "--", "f"]):
        run_checked(g, args, files={"F": b"x"})
    r = run_checked(g, ["missing"])
    check(r.cycles > 0 and r.syscalls > 0, "smoke run executed")
    check(all(b & 0x80 for b in r.err), "fd2 text output high-bit")
    check(0x0A not in r.err, "no raw LF in fd2 text output")


@case("readlink", "non -f: always ENOSYS stub, no stat, dash operands")
def _(g):
    for args, files, dirs in (
            (["f"], {"F": b"x"}, ()),
            (["miss"], {}, ()),
            (["d"], {}, ("d",)),
            (["-"], {"-": b"x"}, ()),
            (["--", "-f"], {"-F": b"x"}, ()),
            (["--", "--help"], {}, ()),
            (["f", "-"], {"F": b"x"}, ()),
            (["-f", "--", "f", "-"], {"F": b"x"}, ()),
            (["f"], {"F": b"x"}, ()),
            ([""], {}, ()),
            (["A" * 70], {}, ()),
            (["A" * 65], {"A" * 65: b"x"}, ())):
        run_checked(g, args, files=files, dirs=dirs)
    run_checked(g, ["f"], files={"F": b"x"}, write_error_fd=(2, 0x27))
    run_checked(g, ["-h"], write_error_fd=(2, 0x27))


@case("readlink", "-f realpath: canonical paths, dot/dotdot, limits")
def _(g):
    files = {"F": b"x", "B": b"x", "LONG": b"x"}
    for args, files_kw, dirs in (
            (["-f", "f"], files, ()),
            (["-f", "/a/b"], {"B": b"x"}, ()),
            (["-f", "./sub/../f"], files, ()),
            (["-f", "../f"], files, ()),
            (["-f", "sub/../../IN/f"], files, ()),
            (["-f", "/a//b/./"], {"B": b"x"}, ()),
            (["-f", "/a/../b"], {"B": b"x"}, ()),
            (["-f", "/../f"], files, ()),
            (["-f", "f/"], files, ()),
            (["-f", "d"], {"F": b"x"}, ("d",)),
            (["-f", "."], {}, ("IN",)),
            (["-f", ".."], files, ()),
            (["-ff", "f"], files, ()),
            (["f", "-f"], files, ()),
            (["-f", "-f", "f"], files, ()),
            (["--", "-f"], files, ()),
            (["-f", "--", "f"], files, ()),
            (["-f", "missing"], {}, ()),
            (["-f", ""], {}, ()),
            (["-f", "/"], files, ()),
            (["-f", "A" * 70], files, ()),
            (["-f", "L" * 60], files, ()),
            (["-f", "L" * 61], files, ()),
            (["-f", "/" + "A" * 64], files, ()),
            (["-f", "/" + "A" * 65], files, ())):
        run_checked(g, args, files=files_kw, dirs=dirs)
    run_checked(g, ["-f", "f"], files=files, write_error_fd=(1, 0x27))
    run_checked(g, ["-f", "f"], files=files, write_error_fd=(2, 0x27))
    run_checked(g, ["-f", "missing"], files=files,
                write_error_fd=(2, 0x27))
    run_checked(g, ["-f", "f"], files=files, log_io=True)


@case("readlink", "log-I/O pins: realpath file open + write sizes")
def _(g):
    r = run_checked(g, ["-f", "f"], files={"F": b"x"}, log_io=True)
    check("open name=F fd=3 access=0x83 result=ok" in r.log,
          "realpath stat opened regular file: %r" % r.log)
    _reads, writes = parse_io_log(r.log)
    check(writes and all(fd == 1 for fd, _req, _t, _e in writes),
          "resolved path written to fd1: %r" % (writes,))


def compile_harness(work):
    if not HARNESS.is_file():
        raise SetupError("missing harness %s" % HARNESS)
    vr = ROOT / "tools" / "vendor" / "vrEmu6502" / "src"
    exe = work / "cmdsim"
    cmd = ["gcc", "-std=gnu99", "-O2", "-Wall", "-Wextra", "-Werror",
           "-Wno-error=maybe-uninitialized", "-DVR_EMU_6502_STATIC",
           "-I", str(vr), "-o", str(exe), str(HARNESS),
           str(vr / "vrEmu6502.c")]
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
    ck(not re.search("/usr/" + "bin/", body),
       "no host usr-bin oracle marker")
    ck(not re.search("shutil" + r"\.which\b", body), "no which lookup")
    head10 = "\n".join(src.splitlines()[:10])
    ck(not re.search(r"^# a2-host-only:\s*yes", head10, re.M),
       "card-dependent suite does not opt into --host-only")
    ck("--cardless" in src and "A2_ALLOW_SKIP" in src,
       "cardless structural mode and explicit SKIP guard present")
    ck("def base64_model(" in src and "def mktemp_model(" in src and
       "def readlink_model(" in src and "def maux_mkpath(" in src,
       "independent source-derived models present")
    ck('TOOLS = ("base64", "mktemp", "readlink")' in src,
       "base64+mktemp+readlink scope present")
    ck("sha256=%s" in src and "provenance" in src,
       "provenance logged, not fatal-pinned")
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
    markers = ("SYSCALL_PC 0xFF00", "SYS_OPEN", "SYS_READ", "SYS_WRITE",
               "case 0xC8:", "case 0xCA:", "case 0xCB:", "case 0xCC:",
               "--rfile", "--dir", "--create-error", "--open-error",
               "--read-error", "--read-error-fd", "--write-error-fd",
               "--read-chunk", "--write-chunk", "--tick-step",
               "--bank-id", "--log-io", "--log", "vrEmu6502")
    ck(HARNESS.is_file(), "tracked cmdsim harness present: %s" % HARNESS.name)
    htext = HARNESS.read_text(encoding="utf-8", errors="replace") \
        if HARNESS.is_file() else ""
    for marker in markers:
        ck(marker in htext, "cmdsim_a2_3188 marker: %s" % marker)
    work_root = ROOT / "build" / "tmp"
    work_root.mkdir(parents=True, exist_ok=True)
    work = Path(tempfile.mkdtemp(prefix="a2-3898-cardless-",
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
        print("A2-3898: FAIL (%d cardless structural failures)" % failed)
        return 1
    print("SUMMARY: %d cardless structural checks passed; shipped-binary "
          "behavioral suite SKIPPED (no staged card; 0 guest runs, "
          "0 MAME boots)" % len(checks))
    print("A2-3898: SKIP (cardless structural stage passed; shipped-binary "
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
        raise SetupError("missing build/tools/a2minix; build the card "
                         "tools first")
    listing = subprocess.run([str(a2minix), "ls", str(card), "/bin"],
                             capture_output=True, text=True)
    if listing.returncode != 0:
        raise SetupError("a2minix ls failed: %s" % listing.stderr.strip())
    names = set(listing.stdout.split())
    bindir = work / "bin"
    bindir.mkdir()
    bins = {}
    for tool in TOOLS:
        if tool not in names:
            raise SetupError("/bin/%s is not present on %s" % (tool, card))
        dst = bindir / tool
        with open(dst, "wb") as fh:
            r = subprocess.run([str(a2minix), "cat", str(card),
                                "/bin/" + tool], stdout=fh,
                               stderr=subprocess.PIPE)
        if r.returncode != 0:
            raise SetupError("a2minix cat /bin/%s failed: %s" %
                             (tool, r.stderr.decode("latin1")[:200]))
        bins[tool] = dst
    return bins


def main(argv=None):
    ap = argparse.ArgumentParser(
        description="A2-3898 shipped 65C02 base64/mktemp/readlink "
                    "option and edge suite")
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
            bins = {}
            for tool in TOOLS:
                p = bd / tool
                if not p.is_file():
                    raise SetupError("missing %s in --bin-dir" % p)
                bins[tool] = p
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
            print("A2-3898 card: %s size=%d sha256=%s" %
                  (card, card.stat().st_size, card_sha))
        self_check_models()
        print("A2-3898 oracle: independent source-model self-check PASS")
        work_root = ROOT / "build" / "tmp"
        work_root.mkdir(parents=True, exist_ok=True)
        work = Path(tempfile.mkdtemp(prefix="a2-3898-", dir=str(work_root)))
        try:
            if bins is None:
                bins = extract_bins(card, work)
            harness = compile_harness(work)
            guests = {t: Guest(bins[t], harness, work) for t in TOOLS}
            failures = []
            total_runs = 0
            for tool, name, fn in CASES:
                g = guests[tool]
                before = g.runs
                try:
                    fn(g)
                    print("PASS %-66s %2d runs" % (name, g.runs - before))
                except Exception as exc:
                    failures.append((name, str(exc)))
                    print("FAIL %-66s %2d runs" % (name, g.runs - before))
                    print("     %s" % str(exc).replace("\n", "\n     "))
                total_runs += g.runs - before
                if g.runs <= before:
                    failures.append((name, "case executed zero guest runs"))
            if card is not None and card_sha is not None:
                after = hashlib.sha256(card.read_bytes()).hexdigest()
                check(after == card_sha, "source card was modified")
            if failures:
                print("SUMMARY: %d cases, %d guest runs, %d failed, "
                      "0 MAME boots" % (len(CASES), total_runs,
                                        len(failures)))
                print("A2-3898: FAIL (%d failed cases)" % len(failures))
                return 1
            print("SUMMARY: %d cases, %d shipped-binary guest runs, "
                  "0 failed, 0 MAME boots" % (len(CASES), total_runs))
            print("A2-3898: PASS (%d cases, %d guest runs, 0 MAME boots; "
                  "shipped /bin/base64 + /bin/mktemp + /bin/readlink)" %
                  (len(CASES), total_runs))
            return 0
        finally:
            if args.keep:
                print("work dir kept: %s" % work)
            else:
                shutil.rmtree(work, ignore_errors=True)
    except SetupError as exc:
        print("A2-3898: SETUP ERROR: %s" % exc, file=sys.stderr)
        return 2
    except Failure as exc:
        print("A2-3898: FAIL: %s" % exc, file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
