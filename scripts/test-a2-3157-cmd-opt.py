#!/usr/bin/env python3
"""A2-3157 -- shipped-binary option + edge-case HOST suite for head/tail/nl/wc.

Runs the actual 65C02 /bin/{head,tail,nl,wc} binaries extracted from the
staged maux-direct-workstation.hdv under cmdsim_a2_3157.c / vrEmu6502 with a
deterministic host $FF00 syscall shim.  No host GNU mock implementation is
exercised: every assertion below is against the shipped guest binary, with
expected bytes specified by explicit fixtures and source-level models where
used by the cases.

Shipped card contents verified by this suite:
  * /bin/head -- maux release assembly binary (from play.po, patch 0043)
  * /bin/tail -- sbase port promoted by A2-3093/A2-3356 (ports/sbase
                 patch 0011; native release /bin/cat stays unchanged)
  * /bin/nl   -- maux release assembly binary (from play.po, patch 0044)
  * /bin/wc   -- sbase port promoted by A2-3092 (ports/sbase patch 0013)

Coverage:
  * head -- default/N/bare-N and -c counts, shared 16-bit accumulator and
            sticky -c mode, multi-file ==> name <== headers and blank-line
            separator, missing/read errors, stdin/file, LF/CR/$8D/CRLF/mixed,
            unterminated lines, chunk boundaries, usage exit 2.
  * tail -- default/N/bare-N/+N/-m/-c, sbase LF/CR/$8D/CRLF text decode
            (no 64-line/255-byte caps, max 65535, no forced split), embedded
            NUL preserved, -f stdin and multi-file usage rejection, timerless
            -f refusal (incl. zero-count -f modes), exact-0x4800 line boundary,
            stdin, missing error, usage/strtonum exit 1, chunk boundaries.
  * nl   -- default body-numbering with header/body/footer markers, -b/-h/-f
            a/t/n/p patterns, -d delimiters, -i increment (signed/zero), -l
            blank groups, -n ln/rn/rz, -p no-reset, -s separator truncation,
            -v start, -w width 1..20, LF/CR/$8D/CRLF/mixed, 200-byte line
            truncation, NUL pass-through, missing file, usage exit 2.
  * wc   -- l/w/c/m flags (last of -c/-m wins), no long options/-h help,
            CRLF-collapsing 7-bit decode vs raw -c, stdin/file/pipe,
            multi-file totals/width rules, missing/open/read errors, empty
            input, 64-file boundary.

Shipped behavior and quirks are pinned explicitly as behavioral regressions
(findings recorded in the A2-3157 report): head treats CR, LF or a CRLF pair
(either high bit) as one terminator and copies bytes unchanged (A2-3352);
nl normalizes LF/CR/CRLF to one $8D line terminator with CRLF folded
(A2-3321) and truncates lines at 200 bytes (documented in its man page BUGS);
head shares an unreset accumulator across count options (-n/-c/leading digits)
and makes -c sticky. tail (sbase port, patch 0011, A2-3093/A2-3356) clears
bit 7 and collapses LF, CR/$8D and CRLF to one LF, emits line/-m output
through the maux text layer (LF -> $8D, high bit set) and -c raw bytes, keeps
the unterminated final line, preserves embedded NUL, and has no 64-line/255-byte
caps or forced splits (bounds are 65535 with loud strtonum exit 1). wc (sbase
port, patch 0013) collapses CRLF to one decoded LF, counts raw bytes for -c and
7-bit decoded characters/lines/words for -m/-l/-w, lets the last of -c/-m win,
has no long options or -h help, and reports read errors as rc 1 with a zero row.

Cardless mode (fresh checkout without build/disks) checks the tracked
harness/script wiring and structural invariants only, then explicitly reports
SKIP of the shipped-binary stage. The full stage requires the staged card and
reports setup errors with exit 2.
"""

from __future__ import annotations

import argparse
import hashlib
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path
from typing import Any, Callable, Dict, Iterable, List, Optional, Sequence, Tuple

ROOT = Path(__file__).resolve().parent.parent
CARD_CANDIDATES = (ROOT / "build" / "disks" / "maux-direct-workstation.hdv",)
TOOLS = ("head", "tail", "nl", "wc")
ABSENT: Tuple[str, ...] = ()

# Pin the shipped binaries (size, sha256).  The card is rebuilt
# deterministically with SOURCE_DATE_EPOCH=1767225600.
EXPECTED = {
    "head": (
        2246,
        "37bc7784222c16fe291960b1a8054f0bb2c83f2e91d6a8663116c7e34449e887",
    ),
    "tail": (
        19551,
        "003386c7df0cb39d48f4d9df265544617077dabe736fe1dc7762497500de3c0e",  # pin-ok: A2-3907 follow-up PD_STAT stat.c/layout pin; deterministic SOURCE_DATE_EPOCH card build; sbase tail promoted by A2-3093/A2-3356/A2-3452
    ),
    "nl": (
        6493,
        "c5998fc206810753149c1737d316de55a80bdc3c6c551240b021805bb9969f4d",
    ),
    "wc": (
        16410,
        "0b0ce39e4d51edf1e0f380a4540ad65d0893107b079f4d4a0f171edce2e90a7d",  # pin-ok: A2-3895 wc ibuf 1024->2048 B (P0-FS-THROUGHPUT-OPT Slice 6)
    ),
}

HARNESS_REL = Path("os/maux/direct/test/cmdsim_a2_3157.c")
HEAD_USAGE = b"usage: head [-n N | -N] [file ...]"
TAIL_USAGE = b"usage: tail [-f] [-c num | -m num | -n num | -num] [file ...]"
NL_USAGE = (b"usage: nl [-b type] [-f type] [-h type] "
            b"[-d delim] [-i incr] [-n format] [-p] "
            b"[-s sep] [-v start] [-w width] [file]")
WC_USAGE = b"usage: wc [-c | -m] [-lw] [file ...]\n"


class SetupError(Exception):
    pass


class Failure(Exception):
    pass


# ---------------------------------------------------------------------------
# byte helpers / independent source-level models
# ---------------------------------------------------------------------------
def hbs(text: str) -> bytes:
    return bytes(b | 0x80 for b in text.encode("ascii"))


def text_enc(data: bytes) -> bytes:
    """LLVM-MOS maux write() translation: LF -> $8D, all bytes bit 7 set."""
    return bytes(0x8D if b == 0x0A else (b | 0x80) for b in data)


def fmt_bytes(b: bytes) -> str:
    if len(b) > 120:
        return "len=%d hex=%s... tail=%s" % (len(b), b[:80].hex(), b[-16:].hex())
    return "len=%d hex=%s" % (len(b), b.hex())


def check(cond: bool, msg: str) -> None:
    if not cond:
        raise Failure(msg)


def eq_bytes(got: bytes, want: bytes, what: str) -> None:
    if got != want:
        raise Failure("%s mismatch:\n  got  %s\n  want %s" %
                      (what, fmt_bytes(got), fmt_bytes(want)))


def eq_int(got: int, want: int, what: str) -> None:
    if got != want:
        raise Failure("%s: got %d want %d" % (what, got, want))


ERRNO_NAMES = {
    0: "Success", 1: "Operation not permitted", 2: "No such file or directory",
    3: "No such process", 4: "Interrupted system call",
    5: "Input/output error", 6: "No such device or address",
    7: "Argument list too long", 8: "Exec format error",
    9: "Bad file descriptor", 10: "No child processes",
    11: "Resource temporarily unavailable", 12: "Cannot allocate memory",
    13: "Permission denied", 16: "Device or resource busy",
    17: "File exists", 18: "Invalid cross-device link",
    19: "No such device", 20: "Not a directory", 21: "Is a directory",
    22: "Invalid argument", 23: "Too many open files",
    25: "Inappropriate ioctl for device", 28: "No space left on device",
    29: "Illegal seek", 30: "Read-only file system", 32: "Broken pipe",
    33: "Numerical argument out of domain",
    34: "Numerical result out of range", 36: "File name too long",
    38: "Function not implemented", 39: "Directory not empty",
    84: "Invalid or incomplete multibyte or wide character",
    95: "Operation not supported", 104: "Connection reset",
    107: "Not connected", 110: "Connection timed out",
    111: "Connection refused", 113: "Host unreachable",
}

OS_ERRNO_NAME = {
    0x27: "EIO", 0x2B: "EACCES", 0x4E: "EACCES", 0x40: "ENOENT",
    0x44: "ENOENT", 0x45: "ENOENT", 0x46: "ENOENT", 0x47: "EEXIST",
    0x48: "ENOSPC", 0x49: "ENOSPC", 0x4D: "EINVAL", 0x42: "EMFILE",
    0xE9: "EMFILE", 0x50: "EBUSY", 0x43: "EBADF", 0x4A: "EINVAL",
    0x4B: "EINVAL", 0x52: "EINVAL", 0x2F: "ENODEV", 0x51: "EIO",
    0x5A: "EIO", 0x53: "EINVAL", 0xE3: "ECHILD", 0xE5: "EPIPE",
    0xE7: "E2BIG", 0xE8: "EINTR", 0xEB: "ENOEXEC", 0xE0: "ENOMEM",
    0xE1: "EINVAL", 0xE2: "ENOSYS", 0xE4: "EAGAIN", 0xF1: "EPERM",
    0xEC: "ENOTDIR", 0xED: "EISDIR", 0xEE: "ENOTEMPTY", 0xEF: "EROFS",
}
ERRNO_VALUE = {
    "EPERM": 1, "ENOENT": 2, "ESRCH": 3, "EINTR": 4, "EIO": 5,
    "E2BIG": 7, "ENOEXEC": 8, "EBADF": 9, "ECHILD": 10, "EAGAIN": 11,
    "ENOMEM": 12, "EACCES": 13, "EBUSY": 16, "EEXIST": 17, "EXDEV": 18,
    "ENODEV": 19, "ENOTDIR": 20, "EISDIR": 21, "EINVAL": 22,
    "EMFILE": 23, "ENOTTY": 25, "ENOSPC": 28, "ESPIPE": 29, "EROFS": 30,
    "EPIPE": 32, "ETIMEDOUT": 110, "ECONNREFUSED": 111,
    "ECONNRESET": 104, "ENOTCONN": 107, "EHOSTUNREACH": 113, "EDOM": 33,
    "ERANGE": 34, "ENAMETOOLONG": 36, "ENOSYS": 38, "ENOTSUP": 95,
    "ENOTEMPTY": 39, "EILSEQ": 84,
}


def strerror_os(code: int) -> str:
    name = OS_ERRNO_NAME.get(code)
    if name is None:
        n = code - 0xEC
        if 0 <= n < 4:
            name = ("ENOTDIR", "EISDIR", "ENOTEMPTY", "EROFS")[n]
        else:
            return "Unknown error %03d" % min(code, 999)
    return ERRNO_NAMES[ERRNO_VALUE[name]]


def norm_name(name: str) -> str:
    return os.path.basename(name).upper()


def lookup_file(files: Dict[str, bytes], name: str) -> Optional[bytes]:
    key = norm_name(name)
    for k, v in files.items():
        if norm_name(k) == key:
            return v
    return None


def find_dirs(dirs: Iterable[str], name: str) -> bool:
    key = norm_name(name)
    return any(norm_name(d) == key for d in dirs)


# -- shared liba GETOPT model (src/liba/getopt.s) ---------------------------
def asm_getopt(argv: Sequence[str],
               optstring: str) -> Tuple[Optional[List[Tuple[str, Optional[str]]]],
                                        Optional[List[str]], bool]:
    """Model liba GETOPT.  Returns (opts, operands, bad).

    opts holds (letter, argument-or-None).  bad is set for an unknown letter
    or an option-argument option at end of argv (GETOPT returns '?'/$BF).
    """
    opts: List[Tuple[str, Optional[str]]] = []
    n = len(argv)
    optind = 1
    optpos = 0
    while True:
        if optpos:
            word = argv[optind]
            if optpos >= len(word):
                optind += 1
                optpos = 0
                continue
            ch = word[optpos]
            optpos += 1
        else:
            if optind >= n:
                break
            word = argv[optind]
            if not word or word[0] != "-" or word == "-":
                break
            if word == "--":
                optind += 1
                break
            # :first sets OPTPOS=1 then goes to :fetch; for "--x" the
            # first character fetched is the second '-' (unknown).
            optpos = 1
            ch = word[optpos]
            optpos += 1
        idx = optstring.find(ch)
        if idx < 0 or ch == ":":
            return None, None, True
        if idx + 1 < len(optstring) and optstring[idx + 1] == ":":
            if optpos < len(word):
                arg = word[optpos:]
                optind += 1
                optpos = 0
            else:
                optind += 1
                if optind >= n:
                    return None, None, True
                arg = argv[optind]
                optind += 1
                optpos = 0
            opts.append((ch, arg))
        else:
            opts.append((ch, None))
    return opts, list(argv[optind:]), False


# -- head model (src/bin/head.s) --------------------------------------------
def head_model(argv: Sequence[str], files: Optional[Dict[str, bytes]] = None,
               dirs: Sequence[str] = (), stdin: bytes = b"",
               open_errors: Optional[Dict[str, int]] = None,
               read_errors: Optional[Dict[str, int]] = None) -> Tuple[int, bytes, bytes]:
    files = files or {}
    open_errors = {norm_name(k): v for k, v in (open_errors or {}).items()}
    read_errors = {norm_name(k): v for k, v in (read_errors or {}).items()}
    opts, operands, bad = asm_getopt(argv, "0123456789n:c:")
    if bad or opts is None or operands is None:
        return 2, b"", hbs(HEAD_USAGE.decode()) + b"\x8d"
    acc = 0
    haveopt = False
    want_c = False
    for ch, arg in opts:
        if ch in ("n", "c"):
            if ch == "c":
                want_c = True
            assert arg is not None
            if not arg or any(c not in "0123456789" for c in arg):
                return 2, b"", hbs(HEAD_USAGE.decode()) + b"\x8d"
            for c in arg:
                acc = (acc * 10 + int(c)) & 0xFFFF
            haveopt = True
        else:
            acc = (acc * 10 + int(ch)) & 0xFFFF
            haveopt = True
    n = acc if haveopt else 10
    out = bytearray()
    err = bytearray()

    def emit(data: bytes) -> bytes:
        if want_c:
            return data[:min(n, len(data))]
        res = bytearray()
        i = 0
        remain = n
        while remain > 0 and i < len(data):
            b = data[i]
            i += 1
            res.append(b)
            low = b & 0x7F
            if low == 0x0A:
                remain -= 1
                continue
            if low != 0x0D:
                continue
            # CR ($0D/$8D): a CRLF pair is one line. A native $8D on the
            # last wanted line is not looked past (tty safety, A2-3352).
            if (b & 0x80) and remain == 1:
                remain -= 1
                continue
            if i >= len(data):
                break
            nb = data[i]
            if (nb & 0x7F) == 0x0A:
                i += 1
                res.append(nb)
                remain -= 1
            else:
                remain -= 1
        return bytes(res)

    if not operands:
        out += emit(stdin)
        return 0, bytes(out), b""
    multi = len(operands) >= 2
    firstprt = False
    errflag = 0
    for op in operands:
        data = lookup_file(files, op)
        key = norm_name(op)
        if (find_dirs(dirs, op) or data is None or key in open_errors):
            err += hbs("head: cannot open ") + hbs(op) + b"\x8d"
            errflag = 1
            continue
        if key in read_errors:
            data = b""
        if multi:
            if firstprt:
                out += b"\x8d"
            out += hbs("==> " + op + " <==") + b"\x8d"
            firstprt = True
        out += emit(data)
    return (1 if errflag else 0), bytes(out), bytes(err)


# -- tail model (ports/sbase patch 0011, A2-3093/A2-3356) -------------------
def sbase_decode(data: bytes) -> bytes:
    """Shipped sbase tail decode: bit 7 clear; LF/CR/$8D/CRLF -> one LF."""
    b = bytes(x & 0x7F for x in data)
    norm, i = bytearray(), 0
    while i < len(b):
        c = b[i]
        i += 1
        if c == 0x0D:
            c = 0x0A
            if i < len(b) and b[i] == 0x0A:
                i += 1
        norm.append(c)
    return bytes(norm)


def sbase_lines(data: bytes) -> List[bytes]:
    norm = sbase_decode(data)
    out: List[bytes] = []
    start = 0
    for idx, c in enumerate(norm):
        if c == 0x0A:
            out.append(norm[start:idx + 1])
            start = idx + 1
    if start < len(norm):
        out.append(norm[start:])
    return out


def tail_model(data: bytes, n: int = 10, mode: str = "n",
               drop: bool = False) -> bytes:
    """Shipped sbase tail: line (-n), normalized-char (-m) or raw (-c)."""
    skip = 0 if n < 2 else n - 1
    if mode == "c":
        return data[skip:] if drop else (data[-n:] if n else b"")
    if mode == "m":
        norm = sbase_decode(data)
        out = norm[skip:] if drop else (norm[-n:] if n else b"")
        return text_enc(out)
    lines = sbase_lines(data)
    out = b"".join(lines[skip:]) if drop else (
        b"".join(lines[-n:]) if n else b"")
    return text_enc(out)


# -- nl model (src/bin/nl.s + nlopt.s + nlfmt.s) ----------------------------
def _nl_parse_digits_byte(s: str, for_l: bool = False) -> Optional[int]:
    if not s or any(c not in "0123456789" for c in s):
        return None
    acc = 0
    have = False
    for c in s:
        if acc >= 26:
            return None
        acc = (acc * 10 + int(c)) & 0xFF
        have = True
    if not have:
        return None
    if for_l and acc == 0:
        return None
    return acc


def _nl_parse_type(arg: str) -> Optional[Tuple[str, Optional[str]]]:
    if not arg:
        return None
    if arg[0] in "atn":
        if len(arg) != 1:
            return None
        return (arg[0], None)
    if arg[0] == "p":
        return ("p", arg[1:])
    return None


def _nl_parse_delim(arg: str) -> Optional[Tuple[int, int]]:
    if len(arg) not in (1, 2):
        return None
    b1 = ord(arg[0]) | 0x80
    b2 = (ord(arg[1]) | 0x80) if len(arg) == 2 else 0xBA
    return (b1, b2)


def _nl_parse_incr(arg: str) -> Optional[Tuple[int, bool]]:
    neg = False
    if arg.startswith("-"):
        neg = True
        arg = arg[1:]
    if not arg or any(c not in "0123456789" for c in arg):
        return None
    acc = 0
    for c in arg:
        if acc >= 26:
            return None
        acc = (acc * 10 + int(c)) & 0xFF
    return (acc, neg)


def _nl_parse_width(arg: str) -> Optional[int]:
    val = _nl_parse_digits_byte(arg)
    if val is None or val == 0 or val > 20:
        return None
    return val


def _nl_parse_start(arg: str) -> Optional[int]:
    if not arg or any(c not in "0123456789" for c in arg):
        return None
    acc = 0
    for c in arg:
        acc = (acc * 10 + int(c)) & 0xFFFF
    return acc


def _nl_fmt_num(value: int, width: int, nformat: int) -> bytes:
    ds = str(value & 0xFFFF)
    db = bytes(0xB0 + int(c) for c in ds)
    pad = width - len(ds)
    if pad < 0:
        pad = 0
    if nformat == 0:      # ln
        return db + b"\xA0" * pad
    if nformat == 1:      # rn
        return b"\xA0" * pad + db
    return b"\xB0" * pad + db  # rz


def _nl_match(line: bytes, pat: str) -> bool:
    """liba BRE subset used by the suite: empty, literal, or leading '^'."""
    p = pat
    if p.startswith("^"):
        rest = hbs(p[1:])
        return hbs("") == b"" and bytes(b | 0x80 for b in line).startswith(rest)
    if not p:
        return True
    return hbs(p) in bytes(b | 0x80 for b in line)


def nl_model(argv: Sequence[str], files: Optional[Dict[str, bytes]] = None,
             dirs: Sequence[str] = (), stdin: bytes = b"",
             open_errors: Optional[Dict[str, int]] = None,
             read_errors: Optional[Dict[str, int]] = None) -> Tuple[int, bytes, bytes]:
    files = files or {}
    open_errors = {norm_name(k): v for k, v in (open_errors or {}).items()}
    read_errors = {norm_name(k): v for k, v in (read_errors or {}).items()}
    opts, operands, bad = asm_getopt(argv, "b:d:f:h:i:l:n:ps:v:w:")
    usage = hbs(NL_USAGE.decode()) + b"\x8d"
    if bad or opts is None or operands is None:
        return 2, b"", usage
    want_p = False
    btype = "t"
    htype = "n"
    ftype = "n"
    bpat: Optional[str] = None
    hpat: Optional[str] = None
    fpat: Optional[str] = None
    delim1, delim2 = 0xDC, 0xBA
    incmag = 1
    incneg = False
    start = 1
    width = 6
    nformat = 1
    sep = b"\x89"
    nlnum = 1
    for ch, arg in opts:
        assert arg is not None or ch == "p"
        if ch in ("b", "h", "f"):
            parsed = _nl_parse_type(arg or "")
            if parsed is None:
                return 2, b"", usage
            ty, pat = parsed
            if ch == "b":
                btype, bpat = ty, pat
            elif ch == "h":
                htype, hpat = ty, pat
            else:
                ftype, fpat = ty, pat
        elif ch == "d":
            parsed_d = _nl_parse_delim(arg or "")
            if parsed_d is None:
                return 2, b"", usage
            delim1, delim2 = parsed_d
        elif ch == "i":
            parsed_i = _nl_parse_incr(arg or "")
            if parsed_i is None:
                return 2, b"", usage
            incmag, incneg = parsed_i
        elif ch == "l":
            val = _nl_parse_digits_byte(arg or "", for_l=True)
            if val is None:
                return 2, b"", usage
            nlnum = val
        elif ch == "n":
            if arg == "ln":
                nformat = 0
            elif arg == "rn":
                nformat = 1
            elif arg == "rz":
                nformat = 2
            else:
                return 2, b"", usage
        elif ch == "p":
            want_p = True
        elif ch == "s":
            sep = bytes(c | 0x80 for c in (arg or "").encode("ascii")[:15])
        elif ch == "v":
            val = _nl_parse_start(arg or "")
            if val is None:
                return 2, b"", usage
            start = val
        elif ch == "w":
            val = _nl_parse_width(arg or "")
            if val is None:
                return 2, b"", usage
            width = val
    if len(operands) >= 2:
        return 2, b"", usage
    if operands:
        name = operands[0]
        data = lookup_file(files, name)
        key = norm_name(name)
        if find_dirs(dirs, name) or data is None or key in open_errors:
            return 1, b"", hbs("nl: cannot open ") + hbs(name) + b"\x8d"
        if key in read_errors:
            data = b""
    else:
        data = stdin
    hdr = bytes([delim1, delim2]) * 3
    body = bytes([delim1, delim2]) * 2
    foot = bytes([delim1, delim2])
    types = [htype, btype, ftype]
    pats = [hpat, bpat, fpat]
    out = bytearray()
    pos = 0
    cursec = 1
    cur = start
    blankcnt = 0

    def emit_line(line: bytes) -> None:
        nonlocal cursec, cur, blankcnt
        if len(line) == 6 and line == hdr:
            cursec = 0
            if not want_p:
                cur = start
            return
        if len(line) == 4 and line == body:
            cursec = 1
            if not want_p:
                cur = start
            return
        if len(line) == 2 and line == foot:
            cursec = 2
            if not want_p:
                cur = start
            return
        ty = types[cursec]
        numbered = False
        if ty == "a":
            if len(line) != 0:
                blankcnt = 0
                numbered = True
            else:
                if nlnum <= 1:
                    numbered = True
                else:
                    blankcnt = (blankcnt + 1) & 0xFF
                    if blankcnt >= nlnum:
                        blankcnt = 0
                        numbered = True
        elif ty == "t":
            numbered = len(line) != 0
        elif ty == "n":
            numbered = False
        else:  # 'p'
            numbered = _nl_match(line, pats[cursec] or "")
        if numbered:
            out.extend(_nl_fmt_num(cur, width, nformat))
            if incneg:
                cur = (cur - incmag) & 0xFFFF
            else:
                cur = (cur + incmag) & 0xFFFF
        else:
            out.extend(b"\xA0" * width)
        out.extend(sep)
        out.extend(line)
        out.extend(b"\x8d")

    crseen = False
    while True:
        buf = bytearray()
        eof_hit = False
        while True:
            if pos >= len(data):
                eof_hit = True
                break
            b = data[pos]
            pos += 1
            if crseen and b in (0x0A, 0x8A):
                crseen = False
                continue
            crseen = False
            if b in (0x8D, 0x0D):
                crseen = True
                break
            if b in (0x0A, 0x8A):
                break
            if len(buf) < 200:
                buf.append(b)
            # bytes past LBUFCAP=200 are silently discarded until terminator
        if eof_hit and not buf:
            break
        emit_line(bytes(buf))
        if eof_hit:
            break
    return 0, bytes(out), b""


# -- wc model (ports/sbase/wc.c + patch 0013, sbase util/arg) --------------
def _wc_stats(data: bytes, cmode: str) -> Tuple[int, int, int]:
    """Return (selected count, lines, words) for sbase wc patch 0013."""
    raw = len(data)
    chars = lines = words = 0
    word = False
    prev_cr = False
    for rb in data:
        c = rb & 0x7F
        if prev_cr:
            prev_cr = False
            if c == 0x0A:
                continue
        if c == 0x0D:
            c = 0x0A
            prev_cr = True
        chars += 1
        if c == 0x0A:
            lines += 1
        if c == 0x20 or 0x09 <= c <= 0x0D:
            if word:
                words += 1
                word = False
        else:
            word = True
    if word:
        words += 1
    return (raw if cmode == "c" else chars), lines, words


def _digits(v: int) -> int:
    return len(str(v))


def wc_model(argv: Sequence[str], files: Optional[Dict[str, bytes]] = None,
             dirs: Sequence[str] = (), stdin: bytes = b"",
             open_errors: Optional[Dict[str, int]] = None,
             read_errors: Optional[Dict[str, int]] = None) -> Tuple[int, bytes, bytes]:
    files = files or {}
    open_errors = {norm_name(k): v for k, v in (open_errors or {}).items()}
    read_errors = {norm_name(k): v for k, v in (read_errors or {}).items()}
    lflag = wflag = False
    cmode = ""
    args = list(argv[1:])
    idx = 0
    while idx < len(args) and args[idx].startswith("-") and len(args[idx]) > 1:
        a = args[idx]
        if a == "--":
            idx += 1
            break
        for ch in a[1:]:
            if ch == "c":
                cmode = "c"
            elif ch == "m":
                cmode = "m"
            elif ch == "l":
                lflag = True
            elif ch == "w":
                wflag = True
            else:
                return 1, b"", text_enc(WC_USAGE)
        idx += 1
    operands = args[idx:]
    if not lflag and not wflag and not cmode:
        lflag = wflag = True
        cmode = "c"
    nfields = int(lflag) + int(wflag) + (1 if cmode else 0)
    noperand = len(operands)
    has_file = False
    saw_stdin = False
    rc = 0
    err = bytearray()
    results: List[Tuple[Optional[str], int, int, int]] = []
    stdin_left = stdin

    def read_error(display: str, code: int) -> Tuple[int, int, int]:
        nonlocal rc
        rc = 1
        err.extend(text_enc(("wc: read %s: %s\n" %
                             (display, strerror_os(code))).encode()))
        return 0, 0, 0

    if not operands:
        code = read_errors.get("")
        if code is None:
            code = read_errors.get("<stdin>")
        if code is not None:
            stats = read_error("<stdin>", code)
        else:
            stats = _wc_stats(stdin_left, cmode)
        results.append((None, stats[0], stats[1], stats[2]))
    else:
        for op in operands:
            if op == "-":
                saw_stdin = True
                if len(results) >= 64:
                    return 1, b"", text_enc(b"wc: too many files\n")
                data = stdin_left
                stdin_left = b""
                code = read_errors.get("-")
                if code is None:
                    code = read_errors.get("")
                if code is not None:
                    stats = read_error("-", code)
                else:
                    stats = _wc_stats(data, cmode)
                results.append(("-", stats[0], stats[1], stats[2]))
                continue
            key = norm_name(op)
            code = open_errors.get(key)
            data = lookup_file(files, op)
            if code is None and (find_dirs(dirs, op) or data is None):
                code = 0x44
            if code is not None:
                err.extend(text_enc(("wc: fopen %s: %s\n" %
                                     (op, strerror_os(code))).encode()))
                rc = 1
                continue
            assert data is not None
            has_file = True
            if len(results) >= 64:
                return 1, b"", text_enc(b"wc: too many files\n")
            rcode = read_errors.get(key)
            if rcode is not None:
                stats = read_error(op, rcode)
            else:
                stats = _wc_stats(data, cmode)
            results.append((op, stats[0], stats[1], stats[2]))

    def fields(stats: Tuple[int, int, int]) -> List[int]:
        nc, nl, nw = stats
        vals: List[int] = []
        if lflag:
            vals.append(nl)
        if wflag:
            vals.append(nw)
        if cmode:
            vals.append(nc)
        return vals

    width = 1
    tot = [0, 0, 0]
    for _, nc, nl, nw in results:
        tot[0] += nc
        tot[1] += nl
        tot[2] += nw
        for val in fields((nc, nl, nw)):
            width = max(width, _digits(val))
    if noperand > 1:
        for val in fields((tot[0], tot[1], tot[2])):
            width = max(width, _digits(val))
    if (saw_stdin and noperand > 1) or \
       (not has_file and len(results) > 0 and nfields > 1):
        width = 7
    plain = bytearray()

    def emit_row(name: Optional[str], vals: List[int]) -> None:
        row = " ".join(str(v).rjust(width) for v in vals)
        if name is not None:
            row += " " + name
        plain.extend(row.encode())
        plain.append(0x0A)

    for name, nc, nl, nw in results:
        emit_row(name, fields((nc, nl, nw)))
    if noperand > 1:
        emit_row("total", fields((tot[0], tot[1], tot[2])))
    return rc, text_enc(bytes(plain)), bytes(err)


# ---------------------------------------------------------------------------
# staging / guest runner
# ---------------------------------------------------------------------------
def run_cmd(argv: Sequence[str], timeout: int = 120,
            env: Optional[Dict[str, str]] = None,
            allow_fail: bool = False) -> subprocess.CompletedProcess:
    try:
        p = subprocess.run(argv, capture_output=True, timeout=timeout,
                           env=env)
    except subprocess.TimeoutExpired:
        raise Failure("command timed out: %s" % " ".join(map(str, argv)))
    if p.returncode != 0 and not allow_fail:
        raise SetupError("command failed rc=%d: %s\n%s" %
                         (p.returncode, " ".join(map(str, argv)),
                          p.stderr.decode("utf-8", "replace")[-2000:]))
    return p


def ensure_a2minix() -> Path:
    a2m = ROOT / "build" / "tools" / "a2minix"
    if a2m.is_file() and os.access(a2m, os.X_OK):
        return a2m
    go = shutil.which("go")
    if not go:
        raise SetupError("go toolchain not found on PATH")
    a2m.parent.mkdir(parents=True, exist_ok=True)
    env = os.environ.copy()
    env["GOCACHE"] = str(ROOT / "build" / "gocache")
    env["GOPATH"] = str(ROOT / "build" / "gopath")
    env["GOFLAGS"] = "-buildvcs=false"
    env["PYTHONDONTWRITEBYTECODE"] = "1"
    run_cmd([go, "build", "-o", str(a2m), "./cmd/a2minix"], env=env,
            timeout=300)
    return a2m


def find_card(explicit: Optional[str]) -> Optional[Path]:
    if explicit:
        p = Path(explicit)
        if not p.is_file() or p.stat().st_size == 0:
            raise SetupError("--card missing/empty: %s" % p)
        return p
    envp = os.environ.get("A2_3157_HDV")
    if envp:
        p = Path(envp)
        if p.is_file() and p.stat().st_size > 0:
            return p
        raise SetupError("A2_3157_HDV missing/empty: %s" % p)
    for p in CARD_CANDIDATES:
        if p.is_file() and p.stat().st_size > 0:
            return p
    return None


def extract_bins(card: Path, work: Path) -> Dict[str, Path]:
    a2m = ensure_a2minix()
    bdir = work / "shipped"
    bdir.mkdir(parents=True, exist_ok=True)
    bins: Dict[str, Path] = {}
    for tool in TOOLS:
        p = run_cmd([str(a2m), "cat", str(card), "/bin/" + tool],
                    allow_fail=True)
        if p.returncode != 0 or not p.stdout:
            raise SetupError("cannot extract /bin/%s from %s (rc=%d): %s" %
                             (tool, card, p.returncode,
                              p.stderr.decode("utf-8", "replace")[:300]))
        dst = bdir / tool
        dst.write_bytes(p.stdout)
        bins[tool] = dst
    return bins


def verify_binaries(bins: Dict[str, Path], where: str) -> None:
    for tool in TOOLS:
        p = bins.get(tool)
        if p is None or not p.is_file():
            raise Failure("missing shipped binary %s (%s)" % (tool, where))
        data = p.read_bytes()
        want_size, want_sha = EXPECTED[tool]
        sha = hashlib.sha256(data).hexdigest()
        if len(data) != want_size or sha != want_sha:
            raise Failure(
                "%s binary provenance mismatch (%s): size=%d want=%d "
                "sha256=%s want=%s" %
                (tool, where, len(data), want_size, sha, want_sha))
        print("ok   /bin/%s size=%d sha256=%s (%s)" %
              (tool, len(data), sha, where))


def check_absent(card: Path) -> None:
    a2m = ensure_a2minix()
    for name in ABSENT:
        p = run_cmd([str(a2m), "cat", str(card), "/bin/" + name],
                    allow_fail=True)
        check(p.returncode != 0 and p.stdout == b"",
              "/bin/%s unexpectedly extractable from %s" % (name, card))
        print("ok   /bin/%s absent from shipped card %s" % (name, card))


def compile_harness(work: Path) -> Path:
    gcc = shutil.which("gcc")
    if not gcc:
        raise SetupError("gcc not found on PATH")
    src = ROOT / HARNESS_REL
    vr = ROOT / "tools" / "vendor" / "vrEmu6502" / "src" / "vrEmu6502.c"
    if not src.is_file():
        raise SetupError("harness source missing: %s" % src)
    if not vr.is_file():
        raise SetupError("vrEmu6502 source missing: %s" % vr)
    sim = work / "cmdsim"
    p = run_cmd([
        gcc, "-std=gnu99", "-O2", "-Wall", "-Wextra", "-Werror",
        "-Wno-error=maybe-uninitialized", "-DVR_EMU_6502_STATIC",
        "-I", str(vr.parent), "-o", str(sim), str(src), str(vr),
    ], allow_fail=True)
    if p.returncode != 0:
        raise SetupError("cmdsim compile failed:\n%s" %
                         p.stderr.decode("utf-8", "replace")[-3000:])
    return sim


class RunResult:
    def __init__(self, rc: int, out: bytes, err: bytes, log: str,
                 events: List[str]):
        self.rc = rc
        self.out = out
        self.err = err
        self.log = log
        self.events = events


class Guest:
    def __init__(self, bins: Dict[str, Path], sim: Path, work: Path):
        self.bins = bins
        self.sim = sim
        self.work = work
        self.runs = 0
        self.current_case = ""

    def run(self, tool: str, args: Sequence[str], *,
            files: Optional[Dict[str, bytes]] = None,
            dirs: Sequence[str] = (),
            stdin: Optional[bytes] = None,
            in_fds: Optional[Dict[int, bytes]] = None,
            fdstat: Optional[Dict[int, int]] = None,
            open_errors: Optional[Dict[str, int]] = None,
            read_errors: Optional[Dict[str, int]] = None,
            write_errors: Optional[Dict[str, int]] = None,
            read_error_fd: Optional[Dict[int, int]] = None,
            write_error_fd: Optional[Dict[int, int]] = None,
            read_chunk: Optional[Dict[int, int]] = None,
            write_chunk: Optional[Dict[int, int]] = None,
            log_io: bool = False,
            want_log: bool = False,
            cycle_limit: int = 80000000) -> RunResult:
        self.runs += 1
        rd = self.work / ("run_%05d" % self.runs)
        rd.mkdir(parents=True, exist_ok=True)
        opts: List[str] = []
        for a in args:
            opts += ["--arg", a]
        files = files or {}
        for n, data in files.items():
            pth = rd / ("f_%s.bin" % n.replace("/", "_"))
            pth.write_bytes(data)
            opts += ["--rfile", "%s=%s" % (n, pth)]
        for d in dirs:
            opts += ["--dir", d]
        if stdin is not None and not in_fds:
            in_fds = {0: stdin}
        for fd, data in (in_fds or {}).items():
            pth = rd / ("in_%d.bin" % fd)
            pth.write_bytes(data)
            opts += ["--in-fd", "%d:%s" % (fd, pth)]
        for fd, typ in (fdstat or {}).items():
            opts += ["--fdstat", "%d:%d" % (fd, typ)]
        for flag, mp in (
            ("--open-error", open_errors), ("--read-error", read_errors),
            ("--write-error", write_errors),
        ):
            for name, code in (mp or {}).items():
                opts += [flag, "%s:0x%02x" % (name, code)]
        for flag, mp in (
            ("--read-error-fd", read_error_fd),
            ("--write-error-fd", write_error_fd),
            ("--read-chunk", read_chunk),
            ("--write-chunk", write_chunk),
        ):
            for fd, val in (mp or {}).items():
                opts += [flag, "%d:%d" % (fd, val)]
        if log_io:
            opts.append("--log-io")
        logp = rd / "log.txt"
        if want_log or log_io:
            opts += ["--log", str(logp)]
        outp = rd / "out.bin"
        errp = rd / "err.bin"
        cmd = [str(self.sim), str(self.bins[tool]), "-", str(outp),
               str(errp), str(cycle_limit)] + opts
        p = subprocess.run(cmd, capture_output=True, timeout=120)
        log = logp.read_text(errors="replace") if logp.is_file() else ""
        events = [ln for ln in log.splitlines() if ln.strip()]
        # Only emulate the supported fixture hooks; harness returns 125 on
        # malformed invocations.
        if p.returncode == 125:
            raise SetupError("cmdsim harness failure (%s): %s" %
                             (self.current_case,
                              p.stderr.decode("utf-8", "replace")[-1000:]))
        if p.returncode == 124:
            raise Failure("guest timeout (%s): %s" %
                          (self.current_case, p.stderr.decode("utf-8", "replace")))
        out = outp.read_bytes() if outp.is_file() else b""
        err = errp.read_bytes() if errp.is_file() else b""
        return RunResult(p.returncode, out, err, log, events)


def expect(res: RunResult, *, rc: int, out: Optional[bytes] = None,
           err: Optional[bytes] = None, what: str = "") -> RunResult:
    eq_int(res.rc, rc, (what + " rc").strip())
    if out is not None:
        eq_bytes(res.out, out, (what + " stdout").strip())
    if err is not None:
        eq_bytes(res.err, err, (what + " stderr").strip())
    return res


# ---------------------------------------------------------------------------
# test cases
# ---------------------------------------------------------------------------
CASES: List[Tuple[str, str, Callable[[Guest], None]]] = []


def case(name: str, tool: str):
    def deco(fn):
        CASES.append((name, tool, fn))
        return fn
    return deco


# ---- head -----------------------------------------------------------------
@case("head_basic_defaults_and_counts", "head")
def head_basic(g: Guest) -> None:
    twelve = b"".join(b"L%02d\r" % i for i in range(1, 13))
    f = {"F": twelve, "M": b"a\nb\rc\x8dd\r\ne\n"}
    r = g.run("head", ["head", "F"], files=f)
    expect(r, rc=0, out=b"".join(b"L%02d\r" % i for i in range(1, 11)),
           err=b"", what="head default 10")
    r = g.run("head", ["head", "-n", "3", "F"], files=f)
    expect(r, rc=0, out=b"L01\rL02\rL03\r", err=b"", what="head -n 3")
    r = g.run("head", ["head", "-2", "F"], files=f)
    expect(r, rc=0, out=b"L01\rL02\r", err=b"", what="head -2")
    r = g.run("head", ["head", "-n0", "F"], files=f)
    expect(r, rc=0, out=b"", err=b"", what="head -n0")
    r = g.run("head", ["head", "-0", "F"], files=f)
    expect(r, rc=0, out=b"", err=b"", what="head -0")
    r = g.run("head", ["head", "-n", "100", "F"], files=f)
    expect(r, rc=0, out=twelve, err=b"", what="head N>lines")
    r = g.run("head", ["head", "-c", "5", "F"], files=f)
    expect(r, rc=0, out=twelve[:5], err=b"", what="head -c 5")
    r = g.run("head", ["head", "-c0", "F"], files=f)
    expect(r, rc=0, out=b"", err=b"", what="head -c0")
    r = g.run("head", ["head", "-c", "999", "M"], files=f)
    expect(r, rc=0, out=f["M"], err=b"", what="head -c >len")
    # mixed terminators: CR/LF/CRLF (either high bit) each count as one line
    r = g.run("head", ["head", "-n", "2", "M"], files=f)
    expect(r, rc=0, out=b"a\nb\r", err=b"", what="head mixed n2")
    r = g.run("head", ["head", "-n", "1", "M"], files=f)
    expect(r, rc=0, out=b"a\n", err=b"", what="head mixed n1")
    r = g.run("head", ["head", "-n", "2"], stdin=b"l1\nl2\nl3\n")
    expect(r, rc=0, out=b"l1\nl2\n", err=b"",
           what="head LF-only n2")
    r = g.run("head", ["head", "-n", "1"], stdin=b"one\r\ntwo\r\n")
    expect(r, rc=0, out=b"one\r\n", err=b"", what="head CRLF one line")
    r = g.run("head", ["head", "-n", "2"], stdin=b"one\x8d\ntwo\rthree")
    expect(r, rc=0, out=b"one\x8d\ntwo\r", err=b"",
           what="head high-bit CRLF pair then CR")
    r = g.run("head", ["head", "-n", "1"], stdin=b"one\x8d\ntwo")
    expect(r, rc=0, out=b"one\x8d", err=b"",
           what="head native $8D last line no look-ahead")
    r = g.run("head", ["head"], stdin=b"a\rb\x8dc")
    expect(r, rc=0, out=b"a\rb\x8dc", err=b"", what="head stdin unterminated")
    r = g.run("head", ["head", "-n", "2"], stdin=b"p1\rp2\rp3\r",
              fdstat={0: 1})
    expect(r, rc=0, out=b"p1\rp2\r", err=b"", what="head pipe fd0")
    r = g.run("head", ["head"], stdin=b"")
    expect(r, rc=0, out=b"", err=b"", what="head empty stdin")


@case("head_accumulator_and_sticky_byte_mode", "head")
def head_opts_quirks(g: Guest) -> None:
    # 30 bytes: -n 2 -c 3 accumulates 2*10+3 = 23 and -c is sticky bytes.
    data = bytes(range(0x41, 0x41 + 30))
    f = {"F": data}
    r = g.run("head", ["head", "-n", "2", "-c", "3", "F"], files=f)
    expect(r, rc=0, out=data[:23], err=b"", what="head -n2 -c3")
    r = g.run("head", ["head", "-c", "3", "-n", "2", "F"], files=f)
    expect(r, rc=0, out=data[:32], err=b"", what="head -c3 -n2")
    r = g.run("head", ["head", "-1", "-2", "-3", "F"], files=f)
    expect(r, rc=0, out=data[:123], err=b"", what="head clustered digits")
    # 16-bit accumulator wrap: 65536 -> 0 lines => no output
    r = g.run("head", ["head", "-n", "65536", "F"], files=f)
    expect(r, rc=0, out=b"", err=b"", what="head -n 65536 wrap")
    # --help is not implemented in this assembly tool: usage exit 2
    r = g.run("head", ["head", "--help"], files=f)
    expect(r, rc=2, out=b"",
           err=hbs("usage: head [-n N | -N] [file ...]") + b"\x8d",
           what="head --help usage")
    # options after first operand are operands (getopt stops at F)
    r = g.run("head", ["head", "F", "-n"], files=f)
    expect(r, rc=1,
           out=hbs("==> F <==") + b"\x8d" + data,
           err=hbs("head: cannot open ") + hbs("-n") + b"\x8d",
           what="head trailing -n operand")


@case("head_multi_headers_and_errors", "head")
def head_multi(g: Guest) -> None:
    f = {"A": b"a1\ra2\r", "B": b"b1\rb2\r", "E": b""}
    r = g.run("head", ["head", "A"], files=f)
    expect(r, rc=0, out=b"a1\ra2\r", err=b"", what="head single no header")
    r = g.run("head", ["head", "A", "B"], files=f)
    want = (hbs("==> A <==") + b"\x8d" + b"a1\ra2\r" + b"\x8d" +
            hbs("==> B <==") + b"\x8d" + b"b1\rb2\r")
    expect(r, rc=0, out=want, err=b"", what="head multi headers")
    r = g.run("head", ["head", "A", "MISS", "B"], files=f)
    want = (hbs("==> A <==") + b"\x8d" + b"a1\ra2\r" + b"\x8d" +
            hbs("==> B <==") + b"\x8d" + b"b1\rb2\r")
    expect(r, rc=1, out=want,
           err=hbs("head: cannot open MISS") + b"\x8d",
           what="head multi missing middle")
    r = g.run("head", ["head", "MISS1", "MISS2"], files=f)
    expect(r, rc=1, out=b"",
           err=hbs("head: cannot open MISS1") + b"\x8d" +
               hbs("head: cannot open MISS2") + b"\x8d",
           what="head all missing")
    r = g.run("head", ["head", "A", "MISS"], files=f)
    expect(r, rc=1,
           out=hbs("==> A <==") + b"\x8d" + b"a1\ra2\r",
           err=hbs("head: cannot open MISS") + b"\x8d",
           what="head header kept despite missing")
    r = g.run("head", ["head", "MISS", "A"], files=f)
    expect(r, rc=1,
           out=hbs("==> A <==") + b"\x8d" + b"a1\ra2\r",
           err=hbs("head: cannot open MISS") + b"\x8d",
           what="head header after missing")
    # '--' ends options; bare '-' is not stdin (it is a path operand)
    r = g.run("head", ["head", "--", "A"], files=f)
    expect(r, rc=0, out=b"a1\ra2\r", err=b"", what="head -- A")
    r = g.run("head", ["head", "-"], files=f, stdin=b"stdin\r")
    expect(r, rc=1, out=b"",
           err=hbs("head: cannot open -") + b"\x8d", what="head - not stdin")
    # empty file with single operand and multi header
    r = g.run("head", ["head", "E"], files=f)
    expect(r, rc=0, out=b"", err=b"", what="head empty file")
    r = g.run("head", ["head", "E", "A"], files=f)
    want = (hbs("==> E <==") + b"\x8d" + b"\x8d" +
            hbs("==> A <==") + b"\x8d" + b"a1\ra2\r")
    expect(r, rc=0, out=want, err=b"", what="head empty then A headers")
    # injected open error and silent read error (treated as EOF, rc 0)
    r = g.run("head", ["head", "A"], files=f, open_errors={"A": 0x2B})
    expect(r, rc=1, out=b"",
           err=hbs("head: cannot open A") + b"\x8d", what="head open-error")
    r = g.run("head", ["head", "A"], files=f, read_errors={"A": 0x45})
    expect(r, rc=0, out=b"", err=b"", what="head read-error as EOF")
    r = g.run("head", ["head", "D"], files=f, dirs=["D"])
    expect(r, rc=1, out=b"",
           err=hbs("head: cannot open D") + b"\x8d", what="head dir as missing")


@case("head_truncation_and_chunk_boundaries", "head")
def head_boundaries(g: Guest) -> None:
    line300 = b"x" * 300 + b"\r"
    many = b"".join(b"%03d\r" % i for i in range(1, 100))
    f = {"L": line300, "M": many}
    r = g.run("head", ["head", "-n", "1", "L"], files=f)
    expect(r, rc=0, out=b"x" * 300 + b"\r", err=b"", what="head long line")
    r = g.run("head", ["head", "-c", "255", "L"], files=f)
    expect(r, rc=0, out=b"x" * 255, err=b"", what="head -c 255")
    r = g.run("head", ["head", "-c", "256", "L"], files=f)
    expect(r, rc=0, out=b"x" * 256, err=b"", what="head -c 256")
    r = g.run("head", ["head", "-n", "64", "M"], files=f)
    expect(r, rc=0, out=b"".join(b"%03d\r" % i for i in range(1, 65)),
           err=b"", what="head 64 lines")
    r = g.run("head", ["head", "-n", "99", "M"], files=f)
    expect(r, rc=0, out=many, err=b"", what="head 99 lines")
    # small read chunks force repeated REFILL boundaries (255-byte buffer)
    r = g.run("head", ["head", "-c", "20", "M"], files=f,
              read_chunk={3: 7})
    expect(r, rc=0, out=many[:20], err=b"", what="head chunked file read")
    r = g.run("head", ["head", "-n", "2"], stdin=many,
              read_chunk={0: 5})
    expect(r, rc=0, out=b"001\r002\r", err=b"", what="head chunked stdin")


@case("head_invalid_options", "head")
def head_errors(g: Guest) -> None:
    f = {"F": b"a\r"}
    usage = hbs("usage: head [-n N | -N] [file ...]") + b"\x8d"
    for args, what in (
        (["-x", "F"], "unknown"),
        (["-n"], "missing arg"),
        (["-n", "x", "F"], "non-digit"),
        (["-n", "", "F"], "empty arg"),
        (["-n", "10x", "F"], "partial digits"),
        (["-c"], "missing c arg"),
        (["-c", "-1", "F"], "negative c"),
    ):
        r = g.run("head", ["head"] + args, files=f)
        expect(r, rc=2, out=b"", err=usage, what="head usage " + what)


# ---- tail -----------------------------------------------------------------
@case("tail_basic_line_endings", "tail")
def tail_basic(g: Guest) -> None:
    # Shipped /bin/tail is the sbase port (A2-3093/A2-3356): bit 7 is cleared,
    # LF/CR/$8D/CRLF collapse to one LF and line output uses maux text bytes.
    twelve = b"".join(b"L%02d\r" % i for i in range(1, 13))
    f = {"F": twelve, "M": b"1\r2\r3\x8d4\n5\r6",
         "CRLF": b"a\r\nb\r\n"}
    r = g.run("tail", ["tail", "F"], files=f)
    expect(r, rc=0, out=tail_model(twelve, 10), err=b"",
           what="tail default 10")
    r = g.run("tail", ["tail", "-n", "3", "F"], files=f)
    expect(r, rc=0, out=tail_model(twelve, 3), err=b"",
           what="tail -n 3")
    r = g.run("tail", ["tail", "-3", "F"], files=f)
    expect(r, rc=0, out=tail_model(twelve, 3), err=b"",
           what="tail -3")
    r = g.run("tail", ["tail", "-n0", "F"], files=f)
    expect(r, rc=0, out=b"", err=b"", what="tail -n0")
    r = g.run("tail", ["tail", "-0", "F"], files=f)
    expect(r, rc=0, out=b"", err=b"", what="tail -0")
    r = g.run("tail", ["tail", "M"], files=f)
    expect(r, rc=0, out=tail_model(f["M"], 10), err=b"",
           what="tail mixed normalize")
    r = g.run("tail", ["tail", "-n", "2", "M"], files=f)
    expect(r, rc=0, out=tail_model(f["M"], 2), err=b"", what="tail mixed n2")
    r = g.run("tail", ["tail", "CRLF"], files=f)
    expect(r, rc=0, out=tail_model(f["CRLF"], 10), err=b"",
           what="tail CRLF split")
    r = g.run("tail", ["tail"], stdin=b"x\ry\x8dz\n")
    expect(r, rc=0, out=tail_model(b"x\ry\x8dz\n", 10), err=b"",
           what="tail stdin")
    r = g.run("tail", ["tail", "-n", "2"], stdin=b"p1\rp2\rp3\r",
              fdstat={0: 1})
    expect(r, rc=0, out=tail_model(b"p1\rp2\rp3\r", 2), err=b"",
           what="tail pipe fd0")
    r = g.run("tail", ["tail"], stdin=b"")
    expect(r, rc=0, out=b"", err=b"", what="tail empty stdin")
    # LF-only is one line per LF; -n 1 keeps the final line
    r = g.run("tail", ["tail", "-n", "1"], stdin=b"l1\nl2\nl3\n")
    expect(r, rc=0, out=tail_model(b"l1\nl2\nl3\n", 1), err=b"",
           what="tail LF-only last line")


@case("tail_bytes_and_caps", "tail")
def tail_c(g: Guest) -> None:
    data = bytes((i % 251) + 1 for i in range(300))
    f = {"F": data, "E": b"", "W": b"first\rsecond\r",
         "T": b"x1\rx2\rx3\r"}
    r = g.run("tail", ["tail", "-c", "5", "F"], files=f)
    expect(r, rc=0, out=data[-5:], err=b"", what="tail -c 5")
    r = g.run("tail", ["tail", "-c", "0", "F"], files=f)
    expect(r, rc=0, out=b"", err=b"", what="tail -c 0")
    r = g.run("tail", ["tail", "-c", "255", "F"], files=f)
    # A2-3093 sbase tail has no 8-bit ring overflow: keep the last 255 bytes.
    expect(r, rc=0, out=data[-255:], err=b"",
           what="tail -c 255 max ring")
    r = g.run("tail", ["tail", "-c", "255", "F257"],
              files={"F257": b"A" * 256 + b"B"})
    expect(r, rc=0, out=b"A" * 254 + b"B", err=b"",
           what="tail -c255 ring minimal repro")
    r = g.run("tail", ["tail", "-c", "1", "E"], files=f)
    expect(r, rc=0, out=b"", err=b"", what="tail -c empty")
    r = g.run("tail", ["tail", "-c", "256", "F"], files=f)
    expect(r, rc=0, out=data[-256:], err=b"", what="tail -c 256 accepted")
    r = g.run("tail", ["tail", "-c", "1000", "F"], files=f)
    expect(r, rc=0, out=data, err=b"", what="tail -c 1000 accepted")
    r = g.run("tail", ["tail", "-c", "6"], stdin=b"ab\x00cd\r")
    expect(r, rc=0, out=b"ab\x00cd\r", err=b"", what="tail -c raw NUL")
    r = g.run("tail", ["tail", "-c", "3", "-n", "1", "T"], files=f)
    # last option wins: -n 1 selects line mode over -c 3
    expect(r, rc=0, out=text_enc(b"x3\n"), err=b"", what="tail -c3 -n1")
    r = g.run("tail", ["tail", "-n", "2", "-c", "3", "F"], files=f)
    # last option wins: -c 3 selects raw byte mode over -n 2
    expect(r, rc=0, out=data[-3:], err=b"", what="tail -n2 -c3")
    r = g.run("tail", ["tail", "-n", "65535", "W"], files=f)
    expect(r, rc=0, out=tail_model(f["W"], 65535), err=b"",
           what="tail -n 65535 max")
    for n, what in (("65536", "tail -n 65536"), ("65537", "tail -n 65537")):
        r = g.run("tail", ["tail", "-n", n, "W"], files=f)
        expect(r, rc=1, out=b"",
               err=text_enc(("tail: strtonum %s: too large\n" % n).encode()),
               what=what)


@case("tail_line_ring_long_lines_and_nul", "tail")
def tail_long(g: Guest) -> None:
    # Historical case ID retained; shipped sbase tail has no 255-byte split,
    # no 64-line cap, keeps >65535 rejected and preserves embedded NUL.
    lines70 = b"".join(b"%02d\r" % i for i in range(1, 71))
    f = {
        "L70": lines70,
        "L300": b"A" * 300 + b"\r",
        "L255": b"B" * 255 + b"\r",
        "NUL": b"ab\x00cd\r",
        "E": b"",
    }
    r = g.run("tail", ["tail", "L70"], files=f)
    expect(r, rc=0, out=tail_model(lines70, 10), err=b"",
           what="tail 70 default 10")
    r = g.run("tail", ["tail", "-n", "64", "L70"], files=f)
    expect(r, rc=0, out=tail_model(lines70, 64), err=b"",
           what="tail -n 64")
    r = g.run("tail", ["tail", "-n", "65", "L70"], files=f)
    expect(r, rc=0, out=tail_model(lines70, 65), err=b"",
           what="tail -n 65 accepted")
    r = g.run("tail", ["tail", "-n", "1000000", "L70"], files=f)
    expect(r, rc=1, out=b"",
           err=text_enc(b"tail: strtonum 1000000: too large\n"),
           what="tail -n huge")
    r = g.run("tail", ["tail", "-n", "2", "L300"], files=f)
    expect(r, rc=0, out=tail_model(f["L300"], 2), err=b"",
           what="tail long line no forced split")
    r = g.run("tail", ["tail", "-n", "1", "L255"], files=f)
    expect(r, rc=0, out=tail_model(f["L255"], 1), err=b"",
           what="tail 255+CR single line")
    r = g.run("tail", ["tail", "-n", "2", "L255"], files=f)
    expect(r, rc=0, out=tail_model(f["L255"], 2), err=b"",
           what="tail 255+CR last two")
    r = g.run("tail", ["tail", "-n", "1", "NUL"], files=f)
    expect(r, rc=0, out=tail_model(f["NUL"], 1), err=b"",
           what="tail line-mode NUL preserved")
    r = g.run("tail", ["tail", "-n", "1", "E"], files=f)
    expect(r, rc=0, out=b"", err=b"", what="tail empty file")


@case("tail_exact_cap_line_boundary", "tail")
def tail_exact_cap(g: Guest) -> None:
    # A2-3452 TAIL-CAP-EDGE: a completed line of exactly 0x4800 B including
    # its newline must not poison the following lines in tail_lines_small.
    exact = b"A" * 18431 + b"\n"
    f = {
        "CAP2": exact + b"B\nC\n",
        "CAP1": exact + b"B\n",
        "CAPONLY": exact,
    }
    r = g.run("tail", ["tail", "-n", "2", "CAP2"], files=f)
    expect(r, rc=0, out=text_enc(b"B\nC\n"), err=b"",
           what="tail exact-cap then two lines (n2)")
    r = g.run("tail", ["tail", "-n", "1", "CAP2"], files=f)
    expect(r, rc=0, out=text_enc(b"C\n"), err=b"",
           what="tail exact-cap then two lines (n1)")
    r = g.run("tail", ["tail", "-n", "1", "CAP1"], files=f)
    expect(r, rc=0, out=text_enc(b"B\n"), err=b"",
           what="tail exact-cap then one line (n1)")
    r = g.run("tail", ["tail", "-n", "2", "CAP1"], files=f)
    expect(r, rc=1, out=b"",
           err=text_enc(b"tail: input too large (retained window > 0x4800 bytes)\n"),
           what="tail exact-cap plus one line needs the capped line (n2)")
    r = g.run("tail", ["tail", "-n", "1", "CAPONLY"], files=f)
    expect(r, rc=0, out=text_enc(exact), err=b"",
           what="tail exact-cap line alone (n1)")


@case("tail_options_errors_follow_and_io", "tail")
def tail_opts(g: Guest) -> None:
    f = {"F": b"abcdefghij\r" * 4, "A": b"a1\r", "B": b"b1\r"}
    usage = text_enc(TAIL_USAGE + b"\n")
    for args, what in (
        (["-x", "F"], "unknown"),
        (["--help"], "long --help unsupported"),
        (["-n"], "missing n arg"),
        (["-c"], "missing c arg"),
        (["-m"], "missing m arg"),
    ):
        r = g.run("tail", ["tail"] + args, files=f)
        expect(r, rc=1, out=b"", err=usage, what="tail usage " + what)
    for args, msg, what in (
        (["-n", "x", "F"], b"tail: strtonum x: invalid\n", "non-digit"),
        (["-c", "10x", "F"], b"tail: strtonum 10x: invalid\n",
         "partial c"),
        (["-n", "65536", "F"], b"tail: strtonum 65536: too large\n",
         "n over max"),
        (["-32768", "F"], b"tail: strtonum 32768: too large\n",
         "bare over max"),
    ):
        r = g.run("tail", ["tail"] + args, files=f)
        expect(r, rc=1, out=b"", err=text_enc(msg), what="tail strtonum " + what)
    r = g.run("tail", ["tail", "-n", "-1", "F"], files=f)
    expect(r, rc=0, out=text_enc(b"abcdefghij\n"), err=b"",
           what="tail -n -1 abs")
    r = g.run("tail", ["tail", "-c", "-1", "F"], files=f)
    expect(r, rc=0, out=b"\r", err=b"", what="tail -c -1 abs")
    want_ab = (text_enc(b"==> A <==\n") + text_enc(b"a1\n") + b"\x8d" +
               text_enc(b"==> B <==\n") + text_enc(b"b1\n"))
    r = g.run("tail", ["tail", "A", "B"], files=f)
    expect(r, rc=0, out=want_ab, err=b"", what="tail multi-file headers")
    r = g.run("tail", ["tail", "MISS"], files=f)
    expect(r, rc=1, out=b"",
           err=text_enc(b"tail: open MISS: No such file or directory\n"),
           what="tail missing file")
    r = g.run("tail", ["tail", "A"], files=f, open_errors={"A": 0x2B})
    expect(r, rc=1, out=b"",
           err=text_enc(b"tail: open A: Permission denied\n"),
           what="tail open-error")
    r = g.run("tail", ["tail", "A"], files=f, read_errors={"A": 0x45})
    expect(r, rc=1, out=b"",
           err=text_enc(b"tail: read A: No such file or directory\n"),
           what="tail read-error")
    r = g.run("tail", ["tail", "D"], files=f, dirs=["D"])
    expect(r, rc=1, out=b"",
           err=text_enc(b"tail: D: Is a directory\n"), what="tail dir")
    r = g.run("tail", ["tail", "-f"], stdin=b"x\ry\r")
    expect(r, rc=0, out=text_enc(b"x\ny\n"), err=b"",
           what="tail -f stdin ignored")
    no_timer_err = text_enc(
        b"tail: -f: no timer (needs a mouse card or Mockingboard)\n")
    r = g.run("tail", ["tail", "-f", "A"], files=f)
    expect(r, rc=1, out=text_enc(b"a1\n"), err=no_timer_err,
           what="tail -f no timer")
    for args, what in (
        (["-n", "0", "-f", "A"], "tail -n 0 -f no timer"),
        (["-c", "0", "-f", "A"], "tail -c 0 -f no timer"),
        (["-m", "0", "-f", "A"], "tail -m 0 -f no timer"),
    ):
        r = g.run("tail", ["tail"] + args, files=f)
        expect(r, rc=1, out=b"", err=no_timer_err, what=what)
    r = g.run("tail", ["tail", "-f", "A", "B"], files=f)
    expect(r, rc=1, out=b"", err=usage, what="tail -f multi usage")
    r = g.run("tail", ["tail", "-f", "MISS"], files=f)
    expect(r, rc=1, out=b"",
           err=text_enc(b"tail: open MISS: No such file or directory\n"),
           what="tail -f missing")
    # '--' ends options; options after operand are filenames
    r = g.run("tail", ["tail", "--", "A"], files=f)
    expect(r, rc=0, out=text_enc(b"a1\n"), err=b"", what="tail -- A")
    r = g.run("tail", ["tail", "A", "-n"], files=f)
    expect(r, rc=1,
           out=text_enc(b"==> A <==\na1\n"),
           err=text_enc(b"tail: open -n: No such file or directory\n"),
           what="tail trailing -n operand")
    # chunked read with line buffer
    r = g.run("tail", ["tail", "-n", "3", "F"], files=f, read_chunk={3: 7})
    expect(r, rc=0, out=text_enc(b"abcdefghij\n" * 3), err=b"",
           what="tail chunked file")
    r = g.run("tail", ["tail", "-n", "2"], stdin=b"ab\rcd\r",
              read_chunk={0: 1})
    expect(r, rc=0, out=text_enc(b"ab\ncd\n"), err=b"",
           what="tail chunked stdin")


# ---- nl -------------------------------------------------------------------
COL = b"\xBA"   # high-bit ':' as delivered by argv / separator copy
TAB = b"\x89"   # default nl separator (high-bit tab)


@case("nl_default_sections_and_blank", "nl")
def nl_default(g: Guest) -> None:
    marker = hbs("\\:")
    hdr, body, foot = marker * 3, marker * 2, marker
    data = (b"one\r\rthree\r" + body + b"\rbody1\r\rbody2\r" +
            foot + b"\rfoot\r")
    # default: header n, body t, footer n; markers consumed and number reset
    want = (_nl_fmt_num(1, 6, 1) + TAB + b"one\x8d" +
            b"\xA0" * 6 + TAB + b"\x8d" +
            _nl_fmt_num(2, 6, 1) + TAB + b"three\x8d" +
            _nl_fmt_num(1, 6, 1) + TAB + b"body1\x8d" +
            b"\xA0" * 6 + TAB + b"\x8d" +
            _nl_fmt_num(2, 6, 1) + TAB + b"body2\x8d" +
            b"\xA0" * 6 + TAB + b"foot\x8d")
    r = g.run("nl", ["nl"], stdin=data)
    expect(r, rc=0, out=want, err=b"", what="nl default stdin")
    r = g.run("nl", ["nl", "F"], files={"F": data})
    expect(r, rc=0, out=want, err=b"", what="nl default file")
    # full header/body/footer pages with all sections present
    full = hdr + b"\rH\r" + body + b"\rB\r" + foot + b"\rF\r"
    r = g.run("nl", ["nl", "-ha", "-ba", "-fa", "-w", "1", "-s", ":",
                     "F"], files={"F": full})
    expect(r, rc=0,
           out=(b"\xB1" + COL + b"H\x8d" + b"\xB1" + COL + b"B\x8d" +
                b"\xB1" + COL + b"F\x8d"),
           err=b"", what="nl all sections reset")
    r = g.run("nl", ["nl", "-ha", "-ba", "-fa", "-p", "-w", "1", "-s", ":",
                     "F"], files={"F": full})
    expect(r, rc=0,
           out=(b"\xB1" + COL + b"H\x8d" + b"\xB2" + COL + b"B\x8d" +
                b"\xB3" + COL + b"F\x8d"),
           err=b"", what="nl all sections -p")
    # empty input, marker-only input, unterminated line, empty lines
    r = g.run("nl", ["nl"], stdin=b"")
    expect(r, rc=0, out=b"", err=b"", what="nl empty stdin")
    r = g.run("nl", ["nl", "-w", "1", "-s", ":"], stdin=b"p\r",
              fdstat={0: 1})
    expect(r, rc=0, out=b"\xB1" + COL + b"p\x8d", err=b"",
           what="nl pipe fd0")
    r = g.run("nl", ["nl"], stdin=body)
    expect(r, rc=0, out=b"", err=b"", what="nl marker-only input")
    r = g.run("nl", ["nl", "-w", "1", "-s", ":", "F"],
              files={"F": b"abc"})
    expect(r, rc=0, out=b"\xB1" + COL + b"abc\x8d", err=b"",
           what="nl unterminated line")
    # LF and CRLF are line ends (A2-3321); a CRLF pair folds to one $8D.
    r = g.run("nl", ["nl", "-w", "1", "-s", ":", "F"],
              files={"F": b"a\nb\r"})
    expect(r, rc=0,
           out=b"\xB1" + COL + b"a\x8d" + b"\xB2" + COL + b"b\x8d",
           err=b"", what="nl LF and CR line ends")
    r = g.run("nl", ["nl", "-w", "1", "-s", ":", "F"],
              files={"F": b"a\r\nb\r"})
    expect(r, rc=0,
           out=b"\xB1" + COL + b"a\x8d" + b"\xB2" + COL + b"b\x8d",
           err=b"", what="nl CRLF folded one line")


@case("nl_formats_width_start_increment", "nl")
def nl_formats(g: Guest) -> None:
    f = {"F": b"a\rb\rc\r", "E": b""}
    r = g.run("nl", ["nl", "-ba", "-n", "ln", "-w", "3", "-s", "|", "F"],
              files=f)
    want = (_nl_fmt_num(1, 3, 0) + b"\xFC" + b"a\x8d" +
            _nl_fmt_num(2, 3, 0) + b"\xFC" + b"b\x8d" +
            _nl_fmt_num(3, 3, 0) + b"\xFC" + b"c\x8d")
    expect(r, rc=0, out=want, err=b"", what="nl -n ln width 3")
    r = g.run("nl", ["nl", "-ba", "-n", "rz", "-w", "3", "F"], files=f)
    want = (b"\xB0\xB0\xB1" + TAB + b"a\x8d" +
            b"\xB0\xB0\xB2" + TAB + b"b\x8d" +
            b"\xB0\xB0\xB3" + TAB + b"c\x8d")
    expect(r, rc=0, out=want, err=b"", what="nl -n rz")
    r = g.run("nl", ["nl", "-ba", "-n", "rn", "-w", "4", "-v", "8",
                     "-i", "3", "F"], files=f)
    want = (_nl_fmt_num(8, 4, 1) + TAB + b"a\x8d" +
            _nl_fmt_num(11, 4, 1) + TAB + b"b\x8d" +
            _nl_fmt_num(14, 4, 1) + TAB + b"c\x8d")
    expect(r, rc=0, out=want, err=b"", what="nl -v 8 -i 3")
    r = g.run("nl", ["nl", "-ba", "-w", "2", "-v", "9", "-i", "0", "F"],
              files=f)
    want = (_nl_fmt_num(9, 2, 1) + TAB + b"a\x8d" +
            _nl_fmt_num(9, 2, 1) + TAB + b"b\x8d" +
            _nl_fmt_num(9, 2, 1) + TAB + b"c\x8d")
    expect(r, rc=0, out=want, err=b"", what="nl -i 0")
    r = g.run("nl", ["nl", "-ba", "-w", "2", "-v", "5", "-i", "-2", "F"],
              files=f)
    want = (_nl_fmt_num(5, 2, 1) + TAB + b"a\x8d" +
            _nl_fmt_num(3, 2, 1) + TAB + b"b\x8d" +
            _nl_fmt_num(1, 2, 1) + TAB + b"c\x8d")
    expect(r, rc=0, out=want, err=b"", what="nl negative increment")
    r = g.run("nl", ["nl", "-ba", "-w", "2", "-v", "65535", "-i", "2",
                     "F"], files=f)
    want = (_nl_fmt_num(65535, 2, 1) + TAB + b"a\x8d" +
            _nl_fmt_num(1, 2, 1) + TAB + b"b\x8d" +
            _nl_fmt_num(3, 2, 1) + TAB + b"c\x8d")
    expect(r, rc=0, out=want, err=b"", what="nl width expands")
    r = g.run("nl", ["nl", "-ba", "-w", "5", "-v", "65535", "-i", "2",
                     "F"], files=f)
    want = (_nl_fmt_num(65535, 5, 1) + TAB + b"a\x8d" +
            _nl_fmt_num(1, 5, 1) + TAB + b"b\x8d" +
            _nl_fmt_num(3, 5, 1) + TAB + b"c\x8d")
    expect(r, rc=0, out=want, err=b"", what="nl start wrap")
    r = g.run("nl", ["nl", "-ba", "-w", "20", "-n", "rz", "-v", "1", "E"],
              files=f)
    expect(r, rc=0, out=b"", err=b"", what="nl empty file width20")
    r = g.run("nl", ["nl", "-ba", "-w", "20", "-n", "rz", "-v", "1", "F"],
              files=f)
    want = ((b"\xB0" * 19 + b"\xB1" + TAB + b"a\x8d") +
            (b"\xB0" * 19 + b"\xB2" + TAB + b"b\x8d") +
            (b"\xB0" * 19 + b"\xB3" + TAB + b"c\x8d"))
    expect(r, rc=0, out=want, err=b"", what="nl width 20 rz")


@case("nl_types_patterns_blank_groups", "nl")
def nl_types(g: Guest) -> None:
    f = {"F": b"cat\rdog\r\rcatdog\r"}
    r = g.run("nl", ["nl", "-w", "1", "-s", ":", "-b", "pa", "F"], files=f)
    want = (b"\xB1" + COL + b"cat\x8d" + b"\xA0" + COL + b"dog\x8d" +
            b"\xA0" + COL + b"\x8d" + b"\xB2" + COL + b"catdog\x8d")
    expect(r, rc=0, out=want, err=b"", what="nl -b pa literal")
    r = g.run("nl", ["nl", "-w", "1", "-s", ":", "-b", "p^a", "F"],
              files={"F": b"abc\rbac\r\r"})
    want = (b"\xB1" + COL + b"abc\x8d" + b"\xA0" + COL + b"bac\x8d" +
            b"\xA0" + COL + b"\x8d")
    expect(r, rc=0, out=want, err=b"", what="nl -b p^a anchor")
    # empty BRE matches every line, including blank
    r = g.run("nl", ["nl", "-w", "1", "-s", ":", "-b", "p", "F"],
              files={"F": b"x\r\ry\r"})
    expect(r, rc=0,
           out=(b"\xB1" + COL + b"x\x8d" + b"\xB2" + COL + b"\x8d" +
                b"\xB3" + COL + b"y\x8d"),
           err=b"", what="nl -b p empty pattern")
    # -b n numbers nothing; width still occupies field + separator
    r = g.run("nl", ["nl", "-w", "2", "-s", ":", "-b", "n", "F"],
              files={"F": b"x\r\ry\r"})
    expect(r, rc=0,
           out=(b"\xA0\xA0" + COL + b"x\x8d" + b"\xA0\xA0" + COL + b"\x8d" +
                b"\xA0\xA0" + COL + b"y\x8d"),
           err=b"", what="nl -b n")
    # separate section patterns with -ha -bpa -fpH
    marker = hbs("\\:")
    data = (marker * 3 + b"\rH1\rH2\r" + marker * 2 + b"\rBa\rBb\r" +
            marker + b"\rFx\rFy\r")
    r = g.run("nl", ["nl", "-w", "1", "-s", ":", "-h", "p1", "-b", "pa",
                     "-f", "px", "F"], files={"F": data})
    want = (b"\xB1" + COL + b"H1\x8d" + b"\xA0" + COL + b"H2\x8d" +
            b"\xB1" + COL + b"Ba\x8d" + b"\xA0" + COL + b"Bb\x8d" +
            b"\xB1" + COL + b"Fx\x8d" + b"\xA0" + COL + b"Fy\x8d")
    expect(r, rc=0, out=want, err=b"", what="nl section patterns")
    # blank-line groups with -b a -l 2: every second blank in a run numbers
    r = g.run("nl", ["nl", "-ba", "-l", "2", "-w", "1", "-s", ":", "F"],
              files={"F": b"\r\r\rX\r\r\r\r"})
    want = (b"\xA0" + COL + b"\x8d" + b"\xB1" + COL + b"\x8d" +
            b"\xA0" + COL + b"\x8d" + b"\xB2" + COL + b"X\x8d" +
            b"\xA0" + COL + b"\x8d" + b"\xB3" + COL + b"\x8d" +
            b"\xA0" + COL + b"\x8d")
    expect(r, rc=0, out=want, err=b"", what="nl -ba -l 2")
    r = g.run("nl", ["nl", "-ba", "-l", "1", "-w", "1", "-s", ":", "F"],
              files={"F": b"\r\rX\r"})
    want = (b"\xB1" + COL + b"\x8d" + b"\xB2" + COL + b"\x8d" +
            b"\xB3" + COL + b"X\x8d")
    expect(r, rc=0, out=want, err=b"", what="nl -ba -l 1")
    # -l affects only type a; default t ignores it
    r = g.run("nl", ["nl", "-l", "2", "-w", "1", "-s", ":", "F"],
              files={"F": b"\r\rX\r"})
    expect(r, rc=0,
           out=(b"\xA0" + COL + b"\x8d" + b"\xA0" + COL + b"\x8d" +
                b"\xB1" + COL + b"X\x8d"),
           err=b"", what="nl -l ignored under default t")


@case("nl_delimiters_separators", "nl")
def nl_delims(g: Guest) -> None:
    # custom two-character delimiter '::' (high-bit marker bytes)
    mark = hbs("::")
    data = mark * 3 + b"\rH\r" + mark * 2 + b"\rB\r" + mark + b"\rF\r"
    r = g.run("nl", ["nl", "-d", "::", "-ha", "-ba", "-fa", "-w", "1",
                     "-s", ":", "F"], files={"F": data})
    expect(r, rc=0,
           out=(b"\xB1" + COL + b"H\x8d" + b"\xB1" + COL + b"B\x8d" +
                b"\xB1" + COL + b"F\x8d"),
           err=b"", what="nl custom delimiter ::")
    # single character '=' keeps second delimiter ':' -> pair '=:'
    mark2 = hbs("=:")
    data2 = mark2 * 3 + b"\rH\r" + mark2 * 2 + b"\rB\r" + mark2 + b"\rF\r"
    r = g.run("nl", ["nl", "-d", "=", "-ha", "-ba", "-fa", "-w", "1",
                     "-s", ":", "F"], files={"F": data2})
    expect(r, rc=0,
           out=(b"\xB1" + COL + b"H\x8d" + b"\xB1" + COL + b"B\x8d" +
                b"\xB1" + COL + b"F\x8d"),
           err=b"", what="nl single-char delimiter")
    # low-bit near-matches are ordinary body lines, not markers
    r = g.run("nl", ["nl", "-d", "::", "-w", "1", "-s", ":", "F"],
              files={"F": b"a\r" + b"::" * 2 + b"x\r"})
    expect(r, rc=0,
           out=(b"\xB1" + COL + b"a\x8d" + b"\xB2" + COL + b"::::x\x8d"),
           err=b"", what="nl delimiter near-match")
    # -s empty prints fields adjacent; -s long truncates at 15 bytes
    r = g.run("nl", ["nl", "-ba", "-w", "1", "-s", "", "F"],
              files={"F": b"a\rb\r"})
    expect(r, rc=0, out=b"\xB1a\x8d\xB2b\x8d", err=b"", what="nl -s empty")
    longsep = "12345678901234567890"
    r = g.run("nl", ["nl", "-ba", "-w", "1", "-s", longsep, "F"],
              files={"F": b"a\r"})
    expect(r, rc=0, out=b"\xB1" + hbs(longsep[:15]) + b"a\x8d", err=b"",
           what="nl -s truncates 15")
    # custom separator with high-bit punctuation is copied verbatim
    r = g.run("nl", ["nl", "-ba", "-w", "1", "-s", "|>", "F"],
              files={"F": b"a\r"})
    expect(r, rc=0, out=b"\xB1" + hbs("|>") + b"a\x8d", err=b"",
           what="nl -s multiple chars")
    # -p carries number across all three markers
    r = g.run("nl", ["nl", "-d", "::", "-ha", "-ba", "-fa", "-p", "-w",
                     "2", "-s", ":", "F"], files={"F": data})
    expect(r, rc=0,
           out=(_nl_fmt_num(1, 2, 1) + COL + b"H\x8d" +
                _nl_fmt_num(2, 2, 1) + COL + b"B\x8d" +
                _nl_fmt_num(3, 2, 1) + COL + b"F\x8d"),
           err=b"", what="nl -p with custom delimiter")


@case("nl_long_lines_nul_and_boundaries", "nl")
def nl_long(g: Guest) -> None:
    # LBUFCAP=200: exactly 200 kept, 201/250 truncate to 200 (man BUGS)
    for n, expected_len in ((199, 199), (200, 200), (201, 200), (250, 200)):
        data = b"X" * n + b"\r"
        r = g.run("nl", ["nl", "-ba", "-w", "1", "-s", ":", "F"],
                  files={"F": data})
        expect(r, rc=0, out=b"\xB1" + COL + b"X" * expected_len + b"\x8d",
               err=b"", what="nl line len %d" % n)
    # long line with a second line after it (discard stops at terminator)
    data = b"A" * 220 + b"\r" + b"B" * 10 + b"\r"
    r = g.run("nl", ["nl", "-ba", "-w", "1", "-s", ":", "F"],
              files={"F": data})
    expect(r, rc=0,
           out=(b"\xB1" + COL + b"A" * 200 + b"\x8d" +
                b"\xB2" + COL + b"B" * 10 + b"\x8d"),
           err=b"", what="nl truncation then next line")
    # 255-byte SYS_READ boundary: 100-byte line then 150-byte line crosses
    data = b"z" * 100 + b"\r" + b"Q" * 150 + b"\r"
    r = g.run("nl", ["nl", "-ba", "-w", "1", "-s", ":", "F"],
              files={"F": data})
    expect(r, rc=0,
           out=(b"\xB1" + COL + b"z" * 100 + b"\x8d" +
                b"\xB2" + COL + b"Q" * 150 + b"\x8d"),
           err=b"", what="nl read-chunk boundary")
    r = g.run("nl", ["nl", "-ba", "-w", "1", "-s", ":", "F"],
              files={"F": data}, read_chunk={3: 7})
    expect(r, rc=0,
           out=(b"\xB1" + COL + b"z" * 100 + b"\x8d" +
                b"\xB2" + COL + b"Q" * 150 + b"\x8d"),
           err=b"", what="nl small read chunks")
    # embedded NUL is preserved through EMITLINE PUTC
    r = g.run("nl", ["nl", "-ba", "-w", "1", "-s", ":", "F"],
              files={"F": b"a\x00b\r"})
    expect(r, rc=0, out=b"\xB1" + COL + b"a\x00b\x8d", err=b"",
           what="nl NUL in line")
    # marker split across a small read chunk is still recognized
    body = hbs("\\:") * 2
    data = b"x" * 250 + b"\r" + b"y" * 6 + b"\r" + body + b"\rZ\r"
    r = g.run("nl", ["nl", "-ba", "-w", "1", "-s", ":", "F"],
              files={"F": data}, read_chunk={3: 3})
    expect(r, rc=0,
           out=(b"\xB1" + COL + b"x" * 200 + b"\x8d" +
                b"\xB2" + COL + b"yyyyyy\x8d" +
                b"\xB1" + COL + b"Z\x8d"),
           err=b"", what="nl marker across chunks")
    # EOF without CR after >200 bytes still emits truncated line
    r = g.run("nl", ["nl", "-ba", "-w", "1", "-s", ":", "F"],
              files={"F": b"C" * 250})
    expect(r, rc=0, out=b"\xB1" + COL + b"C" * 200 + b"\x8d", err=b"",
           what="nl long unterminated")


@case("nl_options_errors_and_io", "nl")
def nl_errors(g: Guest) -> None:
    f = {"F": b"x\r", "A": b"a\r", "B": b"b\r"}
    usage = hbs(NL_USAGE.decode()) + b"\x8d"
    for args, what in (
        (["-x"], "unknown"),
        (["-b"], "missing b arg"),
        (["-b", "x"], "bad b type"),
        (["-b", ""], "empty b type"),
        (["-h", "at"], "bad h type"),
        (["-d", ""], "empty delim"),
        (["-d", "abc"], "delim too long"),
        (["-n", "xx"], "bad format"),
        (["-w", "0"], "width 0"),
        (["-w", "21"], "width 21"),
        (["-w", "256"], "width 256 wrap"),
        (["-v", "-1"], "negative start"),
        (["-v", "abc"], "non-digit start"),
        (["-i", ""], "empty incr"),
        (["-i", "-"], "bare minus incr"),
        (["-l", "0"], "zero l group"),
        (["-l", "256"], "l wrap zero"),
        (["-w"], "missing w arg"),
        (["A", "B"], "two operands"),
        (["A", "-p"], "option after operand"),
        (["--help"], "asm --help unsupported"),
    ):
        r = g.run("nl", ["nl"] + args, files=f)
        expect(r, rc=2, out=b"", err=usage, what="nl usage " + what)
    r = g.run("nl", ["nl", "MISS"], files=f)
    expect(r, rc=1, out=b"",
           err=hbs("nl: cannot open MISS") + b"\x8d",
           what="nl missing file")
    r = g.run("nl", ["nl", "A"], files=f, open_errors={"A": 0x2B})
    expect(r, rc=1, out=b"",
           err=hbs("nl: cannot open A") + b"\x8d", what="nl open-error")
    r = g.run("nl", ["nl", "A"], files=f, read_errors={"A": 0x45})
    expect(r, rc=0, out=b"", err=b"", what="nl read-error as EOF")
    r = g.run("nl", ["nl", "D"], files=f, dirs=["D"])
    expect(r, rc=1, out=b"",
           err=hbs("nl: cannot open D") + b"\x8d", what="nl dir missing")
    r = g.run("nl", ["nl", "-"], files=f, stdin=b"x\r")
    expect(r, rc=1, out=b"",
           err=hbs("nl: cannot open -") + b"\x8d", what="nl - not stdin")
    r = g.run("nl", ["nl", "--", "A"], files=f)
    expect(r, rc=0, out=_nl_fmt_num(1, 6, 1) + TAB + b"a\x8d", err=b"",
           what="nl -- A")
    # -l 2 with a single blank line leaves it unnumbered (first of group)
    r = g.run("nl", ["nl", "-ba", "-l", "2", "-w", "1", "-s", ":", "F"],
              files={"F": b"\r"})
    expect(r, rc=0, out=b"\xA0" + COL + b"\x8d", err=b"",
           what="nl -ba -l 2 single blank")


# ---- wc -------------------------------------------------------------------
@case("wc_basic_counts_and_flags", "wc")
def wc_basic(g: Guest) -> None:
    f = {"F": b"one two\nthree\n", "E": b"", "S": b"a b\tc\n"}
    # stdin no args: width 7 because nfields=3 and no file
    r = g.run("wc", ["wc"], stdin=f["F"])
    expect(r, rc=0, out=text_enc(b"      2       3      14\n"),
           err=b"", what="wc stdin default width7")
    # single file: width is digits of max count, not the 7-column width
    r = g.run("wc", ["wc", "F"], files=f)
    expect(r, rc=0, out=text_enc(b" 2  3 14 F\n"), err=b"",
           what="wc single file")
    r = g.run("wc", ["wc", "-l", "F"], files=f)
    expect(r, rc=0, out=text_enc(b"2 F\n"), err=b"", what="wc -l")
    r = g.run("wc", ["wc", "-w", "F"], files=f)
    expect(r, rc=0, out=text_enc(b"3 F\n"), err=b"", what="wc -w")
    r = g.run("wc", ["wc", "-c", "F"], files=f)
    expect(r, rc=0, out=text_enc(b"14 F\n"), err=b"", what="wc -c")
    r = g.run("wc", ["wc", "-m", "F"], files=f)
    expect(r, rc=0, out=text_enc(b"14 F\n"), err=b"", what="wc -m")
    r = g.run("wc", ["wc", "-lw", "F"], files=f)
    expect(r, rc=0, out=text_enc(b"2 3 F\n"), err=b"", what="wc -lw")
    r = g.run("wc", ["wc", "-cm", "F"], files=f)
    expect(r, rc=0, out=text_enc(b"14 F\n"), err=b"",
           what="wc -cm last flag wins")
    r = g.run("wc", ["wc", "-lwcm", "F"], files=f)
    expect(r, rc=0, out=text_enc(b" 2  3 14 F\n"), err=b"",
           what="wc -lwcm fields")
    # ARGBEGIN stops at the first operand: later options are operands.
    mres = wc_model(["wc", "F", "-l"], f)
    r = g.run("wc", ["wc", "F", "-l"], files=f)
    expect(r, rc=1, out=mres[1],
           err=text_enc(b"wc: fopen -l: No such file or directory\n"),
           what="wc option after operand is filename")
    # explicit stdin operand: default width7 with name; single field no pad
    r = g.run("wc", ["wc", "-"], stdin=f["F"])
    expect(r, rc=0, out=text_enc(b"      2       3      14 -\n"),
           err=b"", what="wc - operand width7")
    r = g.run("wc", ["wc", "-l", "-"], stdin=f["F"])
    expect(r, rc=0, out=text_enc(b"2 -\n"), err=b"",
           what="wc -l - unpadded")
    r = g.run("wc", ["wc", "-lw"], stdin=f["F"])
    expect(r, rc=0, out=text_enc(b"      2       3\n"), err=b"",
           what="wc -lw noargs width7")
    r = g.run("wc", ["wc", "E"], files=f)
    expect(r, rc=0, out=text_enc(b"0 0 0 E\n"), err=b"", what="wc empty file")
    r = g.run("wc", ["wc"], stdin=b"p1 p2\n", fdstat={0: 1})
    expect(r, rc=0, out=text_enc(b"      1       2       6\n"),
           err=b"", what="wc pipe fd0")
    r = g.run("wc", ["wc"], stdin=b"")
    expect(r, rc=0, out=text_enc(b"      0       0       0\n"),
           err=b"", what="wc empty stdin")


@case("wc_line_endings_and_mx_decode", "wc")
def wc_line_endings(g: Guest) -> None:
    # LF, CR, $8D, CRLF, mixed, tabs/VT/FF, NUL padding, high-bit letters.
    cases = {
        "LF": b"a b\nc\n",
        "CR": b"a b\rc\r",
        "HI": bytes(b | 0x80 for b in b"a b\nc\n"),
        "CRLF": b"a\r\nb\r\n",
        "MIX": b"one\rtwo\x8dthree\r\nfour\nfive\x00\x00six\tseven\x0b\x0c",
        "NOEOL": b"abc def",
        "WS": b" \t\n \r\x8d ",
    }
    for name, data in cases.items():
        want = wc_model(["wc", "F"], {"F": data})[1]
        r = g.run("wc", ["wc", "F"], files={"F": data})
        expect(r, rc=0, out=want, err=b"", what="wc file " + name)
        want_stdin = wc_model(["wc"], {}, stdin=data)[1]
        r = g.run("wc", ["wc"], stdin=data)
        expect(r, rc=0, out=want_stdin, err=b"", what="wc stdin " + name)
    # Explicit mixed line count: CR + $8D + CRLF pair + LF = 4 lines
    data = cases["MIX"]
    r = g.run("wc", ["wc", "-l", "F"], files={"F": data})
    expect(r, rc=0, out=text_enc(b"4 F\n"), err=b"",
           what="wc mixed line count")
    # Raw -c bytes vs decoded -m characters; CRLF split across 1-byte reads
    r = g.run("wc", ["wc", "-c", "F"], files={"F": cases["CRLF"]})
    expect(r, rc=0, out=text_enc(b"6 F\n"), err=b"",
           what="wc CRLF raw bytes")
    r = g.run("wc", ["wc", "-m", "F"], files={"F": cases["CRLF"]})
    expect(r, rc=0, out=text_enc(b"4 F\n"), err=b"",
           what="wc CRLF decoded chars")
    r = g.run("wc", ["wc", "-l", "-m", "F"],
              files={"F": cases["CRLF"]}, read_chunk={3: 1})
    expect(r, rc=0, out=text_enc(b"2 4 F\n"), err=b"",
           what="wc CRLF chunk-boundary decode")
    # high-bit whitespace and letters decode same as low-bit
    hi_ws = bytes((0xA0, 0x89, 0x8D, 0xC1, 0xC2))
    r = g.run("wc", ["wc", "F"], files={"F": hi_ws})
    expect(r, rc=0, out=text_enc(b"1 1 5 F\n"), err=b"",
           what="wc high-bit ws")


@case("wc_multi_files_totals_and_errors", "wc")
def wc_multi(g: Guest) -> None:
    f = {"A": b"a\n", "B": b"b\n" * 50, "C": b"c" * 3}
    mres = wc_model(["wc", "A", "B"], f)
    r = g.run("wc", ["wc", "A", "B"], files=f)
    expect(r, rc=0, out=mres[1], err=b"", what="wc multi A B")
    r = g.run("wc", ["wc", "-l", "A", "B"], files=f)
    expect(r, rc=0, out=text_enc(b" 1 A\n50 B\n51 total\n"), err=b"",
           what="wc -l multi width")
    mres = wc_model(["wc", "A", "MISS", "C"], f)
    r = g.run("wc", ["wc", "A", "MISS", "C"], files=f)
    expect(r, rc=1, out=mres[1],
           err=text_enc(b"wc: fopen MISS: No such file or directory\n"),
           what="wc missing middle")
    r = g.run("wc", ["wc", "MISS"], files=f)
    expect(r, rc=1, out=b"",
           err=text_enc(b"wc: fopen MISS: No such file or directory\n"),
           what="wc single missing")
    r = g.run("wc", ["wc", "MISS1", "MISS2"], files=f)
    expect(r, rc=1, out=text_enc(b"0 0 0 total\n"),
           err=text_enc(b"wc: fopen MISS1: No such file or directory\n"
                        b"wc: fopen MISS2: No such file or directory\n"),
           what="wc all missing total row")
    r = g.run("wc", ["wc", "-l", "MISS1", "MISS2"], files=f)
    expect(r, rc=1, out=text_enc(b"0 total\n"),
           err=text_enc(b"wc: fopen MISS1: No such file or directory\n"
                        b"wc: fopen MISS2: No such file or directory\n"),
           what="wc all missing single field")
    # stdin mixed with file => width 7 for every row and total; error on file
    mres = wc_model(["wc", "-", "MISS"], f, stdin=b"xy\n")
    r = g.run("wc", ["wc", "-", "MISS"], files=f, stdin=b"xy\n")
    expect(r, rc=1, out=mres[1],
           err=text_enc(b"wc: fopen MISS: No such file or directory\n"),
           what="wc stdin+missing width7")
    mres = wc_model(["wc", "-l", "-", "MISS"], f, stdin=b"xy\n")
    r = g.run("wc", ["wc", "-l", "-", "MISS"], files=f, stdin=b"xy\n")
    expect(r, rc=1, out=mres[1],
           err=text_enc(b"wc: fopen MISS: No such file or directory\n"),
           what="wc -l stdin+missing width7")
    # repeated '-' reads stdin only once; second result is zero
    mres = wc_model(["wc", "-", "-"], {}, stdin=b"a\n")
    r = g.run("wc", ["wc", "-", "-"], stdin=b"a\n")
    expect(r, rc=0, out=mres[1], err=b"", what="wc - - second stdin zero")
    r = g.run("wc", ["wc", "-l", "-", "-"], stdin=b"a\n")
    expect(r, rc=0, out=text_enc(b"      1 -\n      0 -\n      1 total\n"),
           err=b"", what="wc -l - - exact")
    # -- ends options: "-l" is a filename, missing -> error
    r = g.run("wc", ["wc", "--", "-l"], files=f)
    expect(r, rc=1, out=b"",
           err=text_enc(b"wc: fopen -l: No such file or directory\n"),
           what="wc -- -l missing file")
    # error injection across errno mappings
    for code, msg in ((0x2B, "Permission denied"),
                      (0xED, "Is a directory"),
                      (0xE0, "Cannot allocate memory"),
                      (0x48, "No space left on device")):
        r = g.run("wc", ["wc", "A"], files=f, open_errors={"A": code})
        expect(r, rc=1, out=b"",
               err=text_enc(("wc: fopen A: %s\n" % msg).encode()),
               what="wc open error 0x%02x" % code)
    # directory operand maps through SYS_OPEN $44 -> ENOENT in this shim
    r = g.run("wc", ["wc", "D"], files=f, dirs=["D"])
    expect(r, rc=1, out=b"",
           err=text_enc(b"wc: fopen D: No such file or directory\n"),
           what="wc dir operand")
    # read error reports, exits 1, and still emits a zero result row
    r = g.run("wc", ["wc", "A"], files=f, read_errors={"A": 0x45})
    expect(r, rc=1, out=text_enc(b"0 0 0 A\n"),
           err=text_enc(b"wc: read A: No such file or directory\n"),
           what="wc read-error zero row")
    r = g.run("wc", ["wc"], stdin=b"abc\n", read_error_fd={0: 0x45})
    expect(r, rc=1, out=text_enc(b"      0       0       0\n"),
           err=text_enc(b"wc: read <stdin>: No such file or directory\n"),
           what="wc stdin read-error zero row")


@case("wc_chunk_boundaries", "wc")
def wc_chunks(g: Guest) -> None:
    big = b"ab cd\n" * 200   # 1200 bytes: lines 200, words 400
    f = {"BIG": big, "K1024": b"y" * 1024, "K1025": b"y" * 1025}
    want = wc_model(["wc", "BIG"], f)
    r = g.run("wc", ["wc", "BIG"], files=f)
    expect(r, rc=0, out=want[1], err=b"", what="wc 1200B file")
    want_stdin = wc_model(["wc"], {}, stdin=big)
    r = g.run("wc", ["wc"], stdin=big)
    expect(r, rc=0, out=want_stdin[1], err=b"", what="wc 1200B stdin")
    r = g.run("wc", ["wc", "BIG"], files=f, read_chunk={3: 17})
    expect(r, rc=0, out=want[1], err=b"", what="wc 1200B chunked read")
    for name in ("K1024", "K1025"):
        w = wc_model(["wc", "-c", name], f)
        r = g.run("wc", ["wc", "-c", name], files=f)
        expect(r, rc=0, out=w[1], err=b"", what="wc boundary " + name)


@case("wc_help_invalid_options_and_limits", "wc")
def wc_opts(g: Guest) -> None:
    f = {"F": b"x\n"}
    usage = WC_USAGE
    for args, what in ((["-h"], "-h"), (["--help"], "--help"),
                       (["-x"], "-x"), (["--bogus"], "--bogus"),
                       (["-lh", "F"], "-lh"), (["--help", "F"], "--help F")):
        r = g.run("wc", ["wc"] + args, files=f)
        expect(r, rc=1, out=b"", err=text_enc(usage),
               what="wc usage " + what)
    # operand stops option parsing: --help afterwards is a filename operand
    mres = wc_model(["wc", "F", "--help"], f)
    r = g.run("wc", ["wc", "F", "--help"], files=f)
    expect(r, rc=1, out=mres[1],
           err=text_enc(b"wc: fopen --help: No such file or directory\n"),
           what="wc operand then --help")
    r = g.run("wc", ["wc", ""], files=f)
    expect(r, rc=1, out=b"",
           err=text_enc(b"wc: fopen : No such file or directory\n"),
           what="wc empty filename")
    # 64 operands accepted (MAXF boundary), 65 rejected by too many files
    want = wc_model(["wc", "-l"] + ["F"] * 64, f)
    r = g.run("wc", ["wc", "-l"] + ["F"] * 64, files=f)
    expect(r, rc=0, out=want[1], err=b"", what="wc 64 operands")
    r = g.run("wc", ["wc", "-l"] + ["F"] * 65, files=f)
    expect(r, rc=1, out=b"", err=text_enc(b"wc: too many files\n"),
           what="wc 65 operands")
    # -- ends options; option-looking operands are filenames
    mres = wc_model(["wc", "--", "F"], f)
    r = g.run("wc", ["wc", "--", "F"], files=f)
    expect(r, rc=0, out=mres[1], err=b"", what="wc -- F")


# ---------------------------------------------------------------------------
# tracked structural stage (fresh card-less checkout) and CLI
# ---------------------------------------------------------------------------
def cardless_check() -> int:
    failures: List[str] = []
    checks: List[Tuple[str, bool, str]] = []

    def ck(cond: bool, name: str, detail: str = "") -> None:
        checks.append((name, bool(cond), detail))
        if not cond:
            failures.append(name + (": " + detail if detail else ""))

    script = ROOT / "scripts" / "test-a2-3157-cmd-opt.py"
    harness = ROOT / HARNESS_REL
    ck(script.is_file(), "suite script tracked")
    ck(harness.is_file(), "cmdsim_a2_3157.c harness tracked")
    htext = harness.read_text(errors="replace") if harness.is_file() else ""
    for need in ("SYSCALL_PC 0xFF00", "case 2:", "case 7:", "case 10:",
                 "case 11:", "case 0xC0:", "case 0xC4:", "case 0xC8:",
                 "case 0xCA:", "case 0xCB:", "case 0xCC:", "case 0xCE:",
                 "case 0xCF:", "case 0xD0:", "case 0xD1:", "--in-fd",
                 "--open-error", "--read-error", "--write-error",
                 "--read-error-fd", "--write-error-fd", "--read-chunk",
                 "--write-chunk", "--log-io", "cmdsim_a2_3157"):
        ck(need in htext, "harness shim marker %r" % need)
    tracked = [
        "ports/sbase/patches/0013-maux-wc-cut-paste-raw-io.patch",
        "scripts/build-direct-workstation-image.sh",
        "sdk/maux/common/fileio.c", "sdk/maux/common/osmaperrno.c",
        "sdk/maux/common/strerror.c", "sdk/maux/llvm-mos/rw.c",
        "third_party/patches/maux/0024-phase4b-cseg-wiring-setattr-rename-p13-cutover.patch",
    ]
    for rel in tracked:
        ck((ROOT / rel).is_file(), "tracked source %s" % rel)
    src = script.read_text(errors="replace") if script.is_file() else ""
    forbidden: List[str] = []
    for t in TOOLS:
        forbidden += ['shutil.which("%s")' % t,
                      "shutil.which('%s')" % t,
                      "/usr/bin/" + t]
    forbidden += ["host" + "-gnu"]
    for bad in forbidden:
        ck(bad not in src, "no host-GNU mock marker %r" % bad)
    host_sh = ROOT / "scripts" / "test-host-scripts.sh"
    trunk_sh = ROOT / "scripts" / "test-trunk-ci.sh"
    hh = host_sh.read_text(errors="replace") if host_sh.is_file() else ""
    tt = trunk_sh.read_text(errors="replace") if trunk_sh.is_file() else ""
    ck("test-a2-3157-cmd-opt.py" in hh,
       "suite wired into scripts/test-host-scripts.sh")
    ck("run python3 -I -B scripts/test-a2-3157-cmd-opt.py" in tt,
       "suite wired into scripts/test-trunk-ci.sh --host-only")
    for tree in ("maux", "maux-patched"):
        base = ROOT / "third_party" / "src" / tree
        if not (base / "src" / "bin").is_dir():
            continue
        for rel, need in (
            ("src/bin/head.s", "HEADCOPY"),
            ("src/bin/head.s",
             "EITHER TERMINATOR counts as a line" if tree == "maux"
             else "CR, LF or a CRLF pair counts as ONE line"),
            ("src/bin/tail.s", "tail: -N too large (max 64)"),
            ("src/bin/tail.s", "MAXLINES    equ   64"),
            ("src/bin/nl.s", "usage: nl [-b type]"),
            ("src/bin/nl.s", "LBUFCAP     equ   200"),
            ("src/bin/tailin.s", "forced break"),
        ):
            p = base / rel
            ck(p.is_file(), "%s source %s" % (tree, rel))
            txt = p.read_text(errors="replace") if p.is_file() else ""
            ck(need in txt, "%s source marker %r in %s" % (tree, need, rel))
    wcpath = ROOT / "ports" / "sbase" / "patches" / \
        "0013-maux-wc-cut-paste-raw-io.patch"
    wtxt = wcpath.read_text(errors="replace") if wcpath.is_file() else ""
    for need in ("maux_set_binary(0, 1)", "#define MAXF 64",
                 "prev_cr = 1;", 'weprintf("fopen %s:", *argv)',
                 'eprintf("too many files'):
        ck(need in wtxt, "sbase wc patch marker %r" % need)
    btxt = (ROOT / "scripts" / "build-direct-workstation-image.sh").read_text(
        errors="replace")
    ck('SBASE_PORTS="wc cut paste tail"' in btxt,
       "workstation image stages sbase wc/cut/paste/tail")
    rwpath = ROOT / "sdk" / "maux" / "llvm-mos" / "rw.c"
    rwtxt = rwpath.read_text(errors="replace") if rwpath.is_file() else ""
    ck("0x0D : c) | 0x80" in rwtxt, "rw.c text-encoding marker")
    syntax_ok = False
    syntax_detail = ""
    if script.is_file():
        try:
            compile(src, str(script), "exec")
            syntax_ok = True
        except SyntaxError as e:
            syntax_detail = str(e)
    ck(syntax_ok, "suite script syntax clean", syntax_detail)
    for name, cond, detail in checks:
        if cond:
            print("ok   structure %s" % name)
        else:
            print("FAIL structure %s %s" % (name, detail))
    if failures:
        print("A2-3157: FAIL (%d structural failures)" % len(failures))
        return 1
    print("SUMMARY: %d structural checks completed, 0 failed, 0 guest runs"
          % len(checks))
    print("A2-3157: SKIP shipped-binary stage (cardless; supply a staged "
          "build/disks/maux-direct-workstation.hdv or --bin-dir)")
    return 0


def main(argv: Optional[Sequence[str]] = None) -> int:
    ap = argparse.ArgumentParser(
        description="A2-3157 shipped 65C02 head/tail/nl/wc option + "
                    "edge-case HOST suite")
    ap.add_argument("--card", help="workstation card HDV (default "
                    "build/disks/maux-direct-workstation.hdv)")
    ap.add_argument("--bin-dir", help="directory containing shipped "
                    "head/tail/nl/wc binaries")
    ap.add_argument("--cardless", action="store_true",
                    help="force the tracked structural stage only")
    ap.add_argument("--keep", action="store_true",
                    help="keep temporary harness/fixture work directory")
    args = ap.parse_args(argv)
    if args.cardless:
        return cardless_check()
    try:
        bins: Optional[Dict[str, Path]] = None
        card: Optional[Path] = None
        card_sha: Optional[str] = None
        if args.bin_dir:
            bd = Path(args.bin_dir)
            if not bd.is_dir():
                raise SetupError("--bin-dir is not a directory: %s" % bd)
            bins = {t: bd / t for t in TOOLS}
            verify_binaries(bins, "bin-dir %s" % bd)
        else:
            card = find_card(args.card)
            if card is None:
                print("no staged card found; running cardless structural "
                      "stage (0 MAME boots)")
                return cardless_check()
            card_sha = hashlib.sha256(card.read_bytes()).hexdigest()
            print("A2-3157 card: %s size=%d sha256=%s" %
                  (card, card.stat().st_size, card_sha))
        work = Path(tempfile.mkdtemp(prefix="a2-3157-"))
        try:
            if bins is None:
                assert card is not None
                check_absent(card)
                bins = extract_bins(card, work)
                verify_binaries(bins, "card %s" % card)
            sim = compile_harness(work)
            g = Guest(bins, sim, work)
            failures: List[Tuple[str, str]] = []
            for name, tool, fn in CASES:
                g.current_case = name
                before = g.runs
                try:
                    fn(g)
                    print("PASS %-45s [%-4s] %3d runs" %
                          (name, tool, g.runs - before))
                except Failure as e:
                    failures.append((name, str(e)))
                    print("FAIL %-45s [%-4s] %3d runs" %
                          (name, tool, g.runs - before))
                    print("     %s" % str(e).replace("\n", "\n     "))
                except Exception as e:
                    failures.append((name, "%s: %s" % (type(e).__name__, e)))
                    print("FAIL %-45s [%-4s] %3d runs" %
                          (name, tool, g.runs - before))
                    import traceback
                    traceback.print_exc()
            if card is not None and card_sha is not None:
                after_sha = hashlib.sha256(card.read_bytes()).hexdigest()
                if after_sha != card_sha:
                    failures.append(("card integrity",
                                     "source card was modified"))
                    print("FAIL source card was modified during suite")
            if failures:
                print("SUMMARY: %d cases, %d guest runs, %d failed, "
                      "0 MAME boots" %
                      (len(CASES), g.runs, len(failures)))
                print("A2-3157: FAIL (%d failed cases)" % len(failures))
                return 1
            print("SUMMARY: %d cases, %d shipped-binary guest runs, "
                  "0 failed, 0 MAME boots" % (len(CASES), g.runs))
            print("A2-3157: PASS (%d cases, %d guest runs, 0 MAME boots; "
                  "shipped /bin/{head,tail,nl,wc})" %
                  (len(CASES), g.runs))
            return 0
        finally:
            if args.keep:
                print("work dir kept: %s" % work)
            else:
                shutil.rmtree(work, ignore_errors=True)
    except SetupError as e:
        print("A2-3157: SETUP ERROR: %s" % e, file=sys.stderr)
        return 2
    except Failure as e:
        print("A2-3157: FAIL: %s" % e, file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
