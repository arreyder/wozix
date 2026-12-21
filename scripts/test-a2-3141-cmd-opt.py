#!/usr/bin/env python3
"""A2-3141 -- shipped-binary option + edge-case HOST suite for maux pagers.

Runs the actual 65C02 /bin/less, /bin/more and /bin/cat binaries extracted
from the staged maux-direct-workstation.hdv under cmdsim_a2_3141.c /
vrEmu6502 with a deterministic host $FF00 syscall shim.  No host GNU
mock implementation is exercised: every assertion below is against the
shipped guest binary, with expected bytes derived from an independent
source-level model of the tool (and cross-checked on the guest stream).

Coverage:
  * cat  -- exact raw copy, -u only, lone - mid-operand list, multiple files,
            missing/dir/read/write errors, chunked I/O, stdin.
  * less -- -h/--help, -N/-e clusters, unknown/bad options, --, stdin,
            LF/CR/$8D/CRLF/NUL/unterminated/long lines, read/open/memory
            errors, non-tty passthrough, interactive TTYGEO/TTYMODE,
            dirty-row repaint, keys/search, -e quit-at-EOF, /dev/tty.
  * more -- option parsing (-ceisuA -n -p -t), usage exit 2, bad -n,
            non-console COPYALL raw bytes + -s squeeze semantics,
            open/read errors, interactive pages/clear/alt-screen/-e/-s/-u,
            -n page size, prompts/percentages, pipe spill + UNLINK, keys.
  * pg   -- absent from the shipped card (recorded, never skipped).

Cardless mode (fresh checkout without build/disks) checks the tracked
harness/script wiring and structural invariants only; the full stage
requires the staged card and reports setup errors with exit 2.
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
TOOLS = ("less", "more", "cat")
ABSENT = ("pg",)

# Pin the shipped binaries (size, sha256).  The card is rebuilt
# deterministically with SOURCE_DATE_EPOCH=1767225600.
EXPECTED = {
    "less": (
        34670,
        "e307dd7e37d39cd61694398caae060ca5bf4f73979c7b5be31453bc37cc0a271",
    ),
    "more": (
        12456,
        "0f12a81ed52b5433d6495f24d92e0ba008733e9cf5f02887768199edf2eca580",
    ),
    "cat": (
        1864,
        "3dfcbabb9427b8a2257f0499bff744557d14366f312a2ead190f37305dbaeddf",
    ),
}

HARNESS_REL = Path("os/maux/direct/test/cmdsim_a2_3141.c")
LESS_USAGE = b"usage: less [-N] [-e] [file]"
MORE_USAGE = b"usage: more [-ceisu] [-n lines] [file ...]"


class SetupError(Exception):
    pass


class Failure(Exception):
    pass


# ---------------------------------------------------------------------------
# byte helpers / independent source-level models
# ---------------------------------------------------------------------------
def hb(data: bytes) -> bytes:
    """maux/liba text: high-bit-set bytes (for ASCII payloads)."""
    return bytes((b | 0x80) for b in data)


def hbs(text: str) -> bytes:
    return hb(text.encode("ascii"))


def hbline(text: str) -> bytes:
    return hbs(text) + b"\x8d"


def text_enc(data: bytes) -> bytes:
    """LLVM-MOS maux write() translation: LF -> $8D, all bytes bit 7 set."""
    out = bytearray()
    for b in data:
        out.append(0x8D if b == 0x0A else (b | 0x80))
    return bytes(out)


def fmt_bytes(b: bytes) -> str:
    if len(b) > 120:
        hexpart = b[:80].hex()
        return "len=%d hex=%s... tail=%s" % (len(b), hexpart, b[-16:].hex())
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
    13: "Permission denied", 14: "Bad address",
    16: "Device or resource busy", 17: "File exists",
    18: "Invalid cross-device link", 19: "No such device",
    20: "Not a directory", 21: "Is a directory", 22: "Invalid argument",
    23: "Too many open files", 25: "Inappropriate ioctl for device",
    28: "No space left on device", 29: "Illegal seek",
    30: "Read-only file system", 32: "Broken pipe",
    110: "Connection timed out", 111: "Connection refused",
    104: "Connection reset", 107: "Not connected", 113: "Host unreachable",
    33: "Numerical argument out of domain", 34: "Numerical result out of range",
    36: "File name too long", 38: "Function not implemented",
    95: "Operation not supported", 39: "Directory not empty",
    84: "Invalid or incomplete multibyte or wide character",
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


def strerror_os(code: int) -> bytes:
    name = OS_ERRNO_NAME.get(code)
    if name is None:
        n = code - 0xEC
        if 0 <= n < 4:
            name = ("ENOTDIR", "EISDIR", "ENOTEMPTY", "EROFS")[n]
        else:
            return ("Unknown error %03d" % min(code, 999)).encode()
    val = ERRNO_VALUE[name]
    return ERRNO_NAMES[val].encode()


def norm_name(name: str) -> str:
    return os.path.basename(name).upper()


def lookup_file(files: Dict[str, bytes], name: str) -> Optional[bytes]:
    key = norm_name(name)
    for k, v in files.items():
        if k.upper() == key:
            return v
    return None


def dir_present(dirs: Iterable[str], name: str) -> bool:
    key = norm_name(name)
    return any(d.upper() == key for d in dirs)


# ---------------------------------------------------------------------------
# cat model
# ---------------------------------------------------------------------------
def cat_model(argv: Sequence[str], files: Dict[str, bytes], dirs: Iterable[str] = (),
              stdin: bytes = b"", open_errors: Optional[Dict[str, int]] = None,
              read_errors: Optional[Dict[str, int]] = None,
              stdin_read_error: Optional[int] = None,
              write_error: bool = False) -> Tuple[int, bytes, bytes]:
    open_errors = {k.upper(): v for k, v in (open_errors or {}).items()}
    read_errors = {k.upper(): v for k, v in (read_errors or {}).items()}
    dirs = list(dirs)
    raw = [a.encode("ascii") for a in argv]
    i = 1
    while i < len(raw) and raw[i] == b"-u":
        i += 1
    out = bytearray()
    err = bytearray()
    rc = 0
    if i >= len(raw):
        # cat with no operands copies stdin
        if stdin_read_error is None and not write_error:
            out.extend(stdin)
        return (0, bytes(out), b"")
    pos = 0
    isdir = lambda op: (hbs("cat: ") + hb(op) + hbs(": Is a directory") +
                        b"\x8d")
    for op in raw[i:]:
        if op == b"-":
            if stdin_read_error is None and not write_error:
                out.extend(stdin[pos:])
            pos = len(stdin)
            continue
        s = op.decode("ascii")
        key = norm_name(s)
        code = open_errors.get(key)
        data = lookup_file(files, s)
        if dir_present(dirs, s):
            # A2-1969 cat.s GFI check: STYP_DIR ($0D/$0F) -> EISDIR message.
            err.extend(isdir(op))
            rc = 1
            continue
        if code is not None or data is None:
            # A2-3146: :openerr branches to :nextarg (0044 patch), so an
            # OPEN failure prints only the cannot-open diagnostic.
            err.extend(hbs("cat: cannot open ") + hb(op) + b"\x8d")
            rc = 1
            continue
        if key in read_errors:
            continue
        if not write_error:
            out.extend(data)
    return (rc, bytes(out), bytes(err))


# ---------------------------------------------------------------------------
# getopt / option models
# ---------------------------------------------------------------------------
def cli_help(argv: Sequence[str]) -> bool:
    for a in argv[1:]:
        a = a.encode("ascii")
        if not a.startswith(b"-"):
            break
        if a == b"--":
            break
        if a == b"--help":
            return True
        if a == b"-h":
            return True
    return False


def less_parse_opts(argv: Sequence[str]) -> Tuple[Optional[Tuple[int, bool, bool]], int,
                                                   bytes, bytes]:
    """Model less cli_help + getopt("Ne"). Returns ((rc,extra?) no)."""
    raw = [a.encode("ascii") for a in argv]
    if cli_help(argv):
        return (None, 0, b"", text_enc(LESS_USAGE + b"\n"))
    optind = 1
    pos = 1
    show_nums = False
    quit_eof = False
    errp = bytearray()

    def getopt_next():
        nonlocal optind, pos
        if optind >= len(raw):
            return None
        a = raw[optind]
        if not a or a[0] != ord("-") or len(a) < 2:
            return None
        if a[1:2] == b"-" and len(a) == 2:
            optind += 1
            return None
        if pos >= len(a):
            pos = 1
        c = a[pos]
        if c == ord(":") or c not in b"Ne":
            errp.extend(b"%s: illegal option -- %c\n" % (raw[0], c))
            pos += 1
            if pos >= len(a):
                optind += 1
                pos = 1
            return ord("?")
        pos += 1
        if pos >= len(a):
            optind += 1
            pos = 1
        return c

    while True:
        c = getopt_next()
        if c is None:
            break
        if c == ord("N"):
            show_nums = True
        elif c == ord("e"):
            quit_eof = True
        else:
            errp.extend(LESS_USAGE + b"\n")
            return (None, 1, b"", text_enc(bytes(errp)))
    return ((optind, show_nums, quit_eof), 0, b"", text_enc(bytes(errp)))


def less_nonconsole_model(argv: Sequence[str], files: Dict[str, bytes],
                          stdin: bytes = b"", open_errors: Optional[Dict[str, int]] = None,
                          read_error_name: Optional[str] = None,
                          stdin_read_error: bool = False,
                          dirs: Iterable[str] = ()) -> Tuple[int, bytes, bytes]:
    parsed, rc, out, err = less_parse_opts(argv)
    if parsed is None:
        return (rc, out, err)
    optind, show_nums, _quit_eof = parsed
    raw = [a.encode("ascii") for a in argv]
    open_errors = {k.upper(): v for k, v in (open_errors or {}).items()}
    name = "(stdin)"
    data = stdin
    if optind < len(raw) and raw[optind] != b"-":
        name = raw[optind].decode("ascii")
        data = lookup_file(files, name)
        code = open_errors.get(norm_name(name))
        if code is not None or data is None or dir_present(dirs, name):
            if code is None:
                code = 0x44
            msg = b"less: " + raw[optind] + b": " + strerror_os(code) + b"\n"
            return (1, b"", text_enc(msg))
    if (name != "(stdin)" and read_error_name and
            norm_name(name) == norm_name(read_error_name)) or stdin_read_error:
        return (1, b"", text_enc(b"less: read/memory error\n"))
    trans = bytearray()
    for b in data:
        c = b & 0x7F
        if c == 0x0D:
            c = 0x0A
        trans.append(c)
    # Heap failure probes (safe, far from the exact boundary): slurp's
    # buffer + power-of-two line table exceed the LLVM-MOS heap.
    nlines_probe = trans.count(b"\n") + (1 if trans and not trans.endswith(b"\n") else 0)
    if len(trans) >= 5000 or nlines_probe >= 1024:
        return (1, b"", text_enc(b"less: read/memory error\n"))
    lines: List[bytes] = []
    pos = 0
    while pos < len(trans):
        nl = trans.find(b"\n", pos)
        if nl < 0:
            lines.append(bytes(trans[pos:]))
            break
        lines.append(bytes(trans[pos:nl]))
        pos = nl + 1
    plain = bytearray()
    for i, line in enumerate(lines):
        if show_nums:
            plain.extend(("%4d " % (i + 1)).encode())
        plain.extend(line.split(b"\x00", 1)[0])
        plain.append(0x0A)
    return (0, text_enc(bytes(plain)), b"")


def _less_build_row(lines: List[bytes], top: int, r: int, cols: int,
                    show_nums: bool) -> bytes:
    idx = top + r
    if idx < len(lines):
        maxc = cols - 1
        out = bytearray()
        if show_nums:
            lab = ("%4d " % (idx + 1)).encode()
            out.extend(lab)
            maxc -= 5
        s = lines[idx]
        # C string: stop at NUL; bytes are already transformed <= 0x7F.
        w = 0
        while w < len(s) and s[w] != 0 and w < maxc:
            out.append(s[w])
            w += 1
        return bytes(out)
    return b"~"


def _less_search(lines: List[bytes], pat: bytes, start: int) -> Tuple[int, Optional[int]]:
    try:
        rx = re.compile(pat)
    except re.error:
        return (-1, None)
    for i in range(start, len(lines)):
        s = lines[i].split(b"\x00", 1)[0]
        try:
            if rx.search(s):
                return (1, i)
        except re.error:
            return (-1, None)
    return (0, None)


def less_interactive_model(argv: Sequence[str], files: Dict[str, bytes],
                           stdin: bytes = b"", keys: bytes = b"",
                           ttyfd_is_0: bool = True, devtty: Optional[bytes] = None,
                           ttygeo: Tuple[int, int] = (80, 24),
                           ttygeo_ok: bool = True,
                           open_errors: Optional[Dict[str, int]] = None,
                           read_error_name: Optional[str] = None,
                           stdin_read_error: bool = False) -> Tuple[int, bytes, bytes]:
    parsed, rc, out, err = less_parse_opts(argv)
    if parsed is None:
        return (rc, out, err)
    optind, show_nums, quit_eof = parsed
    raw = [a.encode("ascii") for a in argv]
    open_errors = {k.upper(): v for k, v in (open_errors or {}).items()}
    name = "(stdin)"
    data = stdin
    if optind < len(raw) and raw[optind] != b"-":
        name = raw[optind].decode("ascii")
        data = lookup_file(files, name)
        code = open_errors.get(norm_name(name))
        if code is not None or data is None:
            if code is None:
                code = 0x44
            msg = b"less: " + raw[optind] + b": " + strerror_os(code) + b"\n"
            return (1, b"", text_enc(msg))
    if (name != "(stdin)" and read_error_name and
            norm_name(name) == norm_name(read_error_name)) or stdin_read_error:
        return (1, b"", text_enc(b"less: read/memory error\n"))
    trans = bytearray()
    for b in data:
        c = b & 0x7F
        if c == 0x0D:
            c = 0x0A
        trans.append(c)
    nlines_probe = trans.count(b"\n") + (1 if trans and not trans.endswith(b"\n") else 0)
    if len(trans) >= 5000 or nlines_probe >= 1024:
        return (1, b"", text_enc(b"less: read/memory error\n"))
    lines: List[bytes] = []
    pos = 0
    while pos < len(trans):
        nl = trans.find(b"\n", pos)
        if nl < 0:
            lines.append(bytes(trans[pos:]))
            break
        lines.append(bytes(trans[pos:nl]))
        pos = nl + 1

    rows, cols = 24, 80
    if ttygeo_ok:
        gc, gr = ttygeo
        if gr >= 4:
            rows = gr
        if gc >= 20:
            cols = gc
    page = rows - 1

    # Keys read from ttyfd: explicit keys when fd0 is the console, else
    # /dev/tty when present, else fd0 (EOF on an exhausted pipe).
    if ttyfd_is_0:
        keydata = keys
    else:
        keydata = devtty if devtty is not None else b""
    keybuf = bytearray(keydata)
    keypos = 0

    out_plain = bytearray()
    msg = ""
    top = 0
    cache: Optional[Dict[str, Any]] = None

    def read_key() -> Optional[int]:
        nonlocal keypos
        if keypos >= len(keybuf):
            return None
        b = keybuf[keypos]
        keypos += 1
        return b & 0x7F

    def draw_page() -> None:
        nonlocal cache, msg
        if 4 <= rows <= 24 and 20 <= cols <= 80:
            total = rows
            page_rows: List[bytes] = []
            for r in range(rows - 1):
                page_rows.append(_less_build_row(lines, top, r, cols, show_nums))
            if msg:
                st = (":" + msg).encode("ascii")
            elif top + (rows - 1) >= len(lines):
                st = (name.encode() + b" (END)")
            else:
                st = ("%s lines %d-%d/%d" % (name, top + 1,
                                               top + rows - 1, len(lines))).encode()
            page_rows.append(st[:80])
            if cache is not None and cache["rows"] == rows and \
                    cache["cols"] == cols and cache["nums"] == show_nums:
                flags = []
                changed = 0
                for r in range(total):
                    old = cache["rows_data"][r]
                    new = page_rows[r][:80]
                    flag = old[:80] != new
                    flags.append(flag)
                    changed += 1 if flag else 0
                    cache["rows_data"][r] = new
                cache["rows_data"] = [x[:80] for x in page_rows]
                if changed * 4 <= total * 3:
                    for r in range(total):
                        if flags[r]:
                            out_plain.extend(("\033[%d;1H" % (r + 1)).encode())
                            out_plain.extend(page_rows[r])
                            out_plain.extend(b"\033[K")
                    msg = ""
                    return
            else:
                cache = {"rows": rows, "cols": cols, "nums": show_nums,
                         "rows_data": [x[:80] for x in page_rows]}
        out_plain.extend(b"\033[2J\033[H")
        for r in range(rows - 1):
            row = _less_build_row(lines, top, r, cols, show_nums)
            out_plain.extend(row)
            out_plain.append(0x0A)
        if msg:
            out_plain.extend((":" + msg).encode())
        elif top + (rows - 1) >= len(lines):
            out_plain.extend(name.encode() + b" (END)")
        else:
            out_plain.extend(("%s lines %d-%d/%d" %
                              (name, top + 1, top + rows - 1, len(lines))).encode())
        msg = ""

    pat = b""
    while True:
        draw_page()
        ch = read_key()
        if ch is None:
            break
        if ch in (ord("q"), ord("Q"), 3, 4):
            break
        if ch in (ord(" "), ord("f"), 6):
            if top + page < len(lines):
                top += page
            elif quit_eof:
                break
        elif ch in (ord("b"), 2):
            top = top - page if top > page else 0
        elif ch in (10, 13, ord("j"), 14):
            if top + page < len(lines):
                top += 1
        elif ch in (ord("k"), 16):
            if top > 0:
                top -= 1
        elif ch == ord("g"):
            top = 0
        elif ch == ord("G"):
            top = len(lines) - page if len(lines) > page else 0
        elif ch == ord("/"):
            out_plain.extend(b"\n/")
            pl = b""
            while len(pl) + 1 < 64:
                kc = read_key()
                if kc is None:
                    break
                if kc in (10, 13):
                    break
                if kc in (8, 127):
                    if pl:
                        pl = pl[:-1]
                        out_plain.extend(b"\b \b")
                    continue
                if 0x20 <= kc <= 0x7E:
                    pl += bytes([kc])
                    out_plain.extend(bytes([kc]))
            if pl:
                pat = pl
                sr, found = _less_search(lines, pat, top)
                if sr > 0:
                    top = found
                else:
                    msg = "Bad regex" if sr < 0 else "Pattern not found"
        elif ch == ord("n") and pat:
            sr, found = _less_search(lines, pat, top + 1)
            if sr > 0:
                top = found
            else:
                msg = "Pattern not found"
    out_plain.append(0x0A)
    return (0, text_enc(bytes(out_plain)), b"")


# ---------------------------------------------------------------------------
# more model
# ---------------------------------------------------------------------------
def more_getopt(argv: Sequence[str]) -> Tuple[Optional[List[str]], Optional[List[str]]]:
    """Model liba getopt for more's OPTLIST ceisuAn:p:t:.

    Returns (options, operands) where options are (letter, arg_or_None) for
    high-bit '?' represented as ('?', None), or (None, None) on error.
    """
    raw = [a.encode("ascii") for a in argv]
    optind = 1
    pos = 0
    opts: List[Tuple[str, Optional[bytes]]] = []
    optlist = b"ceisuAn:p:t:"
    while True:
        if pos == 0:
            if optind >= len(raw):
                break
            word = raw[optind]
            if not word or word[0] != ord("-"):
                break
            if len(word) == 1:
                break
            if len(word) >= 2 and word[1] == ord("-"):
                if len(word) == 2:
                    optind += 1
                    break
                # "--x": first letter is '-' at pos 1
            pos = 1
        word = raw[optind]
        if pos >= len(word):
            optind += 1
            pos = 0
            continue
        ch = word[pos]
        pos += 1
        low = ch & 0x7F
        try:
            j = optlist.index(bytes([low]))
        except ValueError:
            return (None, None)
        takes = j + 1 < len(optlist) and optlist[j + 1] == ord(":")
        if takes:
            if pos < len(word):
                arg = word[pos:]
                optind += 1
                pos = 0
            else:
                if optind + 1 >= len(raw):
                    optind += 1
                    return (None, None)
                arg = raw[optind + 1]
                optind += 2
                pos = 0
            opts.append((chr(low), arg))
        else:
            opts.append((chr(low), None))
            if pos >= len(word):
                optind += 1
                pos = 0
    operands = [w.decode("ascii") for w in raw[optind:]]
    return (opts, operands)


def more_decparse(arg: bytes) -> Optional[int]:
    if not arg:
        return None
    val = 0
    for b in arg:
        b |= 0x80  # guest argv is high-bit staged by cmdsim
        if b < 0xB0 or b > 0xB9:
            return None
        val = (val * 10 + (b - 0xB0)) & 0xFFFF
    return val


def more_parse(argv: Sequence[str]) -> Tuple[Optional[Dict[str, Any]], bytes]:
    """Model more option parsing. On failure returns (None, usage_stderr)."""
    res = more_getopt(argv)
    if res[0] is None:
        return (None, hbline(MORE_USAGE.decode()))
    opts, operands = res
    assert opts is not None and operands is not None
    cfg: Dict[str, Any] = {
        "c": False, "e": False, "i": False, "s": False, "u": False,
        "A": False, "n": 0, "operands": operands,
    }
    for letter, arg in opts:
        if letter == "n":
            v = more_decparse(arg or b"")
            if v is None or v == 0:
                return (None, hbline(MORE_USAGE.decode()))
            cfg["n"] = v
        elif letter in ("c", "e", "i", "s", "u", "A"):
            cfg[letter] = True
        elif letter in ("p", "t"):
            pass
        else:
            return (None, hbline(MORE_USAGE.decode()))
    return (cfg, b"")


def _more_lines(data: bytes) -> List[bytes]:
    """Line contents (terminators stripped) matching more's line table."""
    if not data:
        return []
    starts = [0]
    for i, b in enumerate(data):
        if b in (0x0D, 0x8D):
            if i + 1 < len(data):
                starts.append(i + 1)
    lines: List[bytes] = []
    for idx, st in enumerate(starts):
        if idx + 1 < len(starts):
            en = starts[idx + 1] - 1
        else:
            en = len(data) - 1 if data[-1] in (0x0D, 0x8D) else len(data)
        lines.append(data[st:en])
    return lines


def more_nonconsole_model(argv: Sequence[str], files: Dict[str, bytes],
                          dirs: Iterable[str] = (), stdin: bytes = b"",
                          open_errors: Optional[Dict[str, int]] = None,
                          read_errors: Optional[Dict[str, int]] = None,
                          stdin_read_error: Optional[int] = None,
                          write_error: bool = False) -> Tuple[int, bytes, bytes]:
    cfg, err = more_parse(argv)
    if cfg is None:
        return (2, b"", err)
    open_errors = {k.upper(): v for k, v in (open_errors or {}).items()}
    read_errors = {k.upper(): v for k, v in (read_errors or {}).items()}
    dirs = list(dirs)
    out = bytearray()
    errb = bytearray()
    rc = 0

    def copy_squeeze(data: bytes) -> None:
        if write_error:
            return
        if not cfg["s"]:
            out.extend(data)
            return
        prevblank = 0
        atbol = 1
        for b in data:
            if b in (0x8D, 0x0D):
                if atbol and cfg["s"] and prevblank:
                    continue
                prevblank = atbol
                atbol = 1
                out.append(b)
            else:
                atbol = 0
                out.append(b)

    ops = cfg["operands"]
    if not ops:
        if stdin_read_error is None:
            copy_squeeze(stdin)
        return (0, bytes(out), b"")
    for s in ops:
        key = norm_name(s)
        code = open_errors.get(key)
        data = lookup_file(files, s)
        if code is not None or data is None or dir_present(dirs, s):
            if code is None:
                code = 0x44
            errb.extend(hbs("more: cannot open ") + hb(s.encode()) + b"\x8d")
            rc = 1
            continue
        if key in read_errors:
            continue
        copy_squeeze(data)
    if write_error:
        rc = 1
    return (rc, bytes(out), bytes(errb))


def more_pct(off: int, fsize: int) -> int:
    if fsize == 0:
        return 100
    acc = fsize
    num = off
    while acc >= 0x200:
        acc >>= 1
        num >>= 1
    prod = num * 100
    q = 0
    while prod >= acc and q < 100:
        prod -= acc
        q += 1
    return q


def _more_emit_showline(line: bytes, cols: int, opt_s: bool, opt_u: bool,
                        prevblank: int,
                        hlsw: Optional[List[int]] = None) -> Tuple[bytes, int, int]:
    """Model moreshow.s SHOWLINE for one line (without terminator).

    Returns (emitted_bytes, rows, new_prevblank).
    """
    if opt_s and len(line) == 0 and prevblank:
        return (b"", 0, prevblank)
    out = bytearray()
    col = 0
    pend = 0
    pendbold = 0
    boldon = 0
    if hlsw is None:
        hlsw = [0]
    bscnt = 0
    escst = 0
    escn = 0
    escpar = 0

    HLON = bytes.fromhex("9bdbbfb3b0b0b1e8")
    HLOFF = bytes.fromhex("9bdbbfb3b0b0b1ec")
    SGR7 = bytes.fromhex("9bdbb7ed")
    BOLD = bytes.fromhex("9bdbb1ed")
    SGR0 = bytes.fromhex("9bdbb0ed")

    def hlswwitch() -> None:
        if not hlsw[0]:
            hlsw[0] = 1
            out.extend(HLON)

    def flushpend() -> None:
        nonlocal pend, pendbold, boldon, col, bscnt
        if not pend:
            return
        if pendbold:
            if not boldon:
                hlswwitch()
                out.extend(SGR7 if col == 0 else BOLD)
                boldon = 1
        elif boldon:
            out.extend(SGR0)
            boldon = 0
        pb = pend
        if pb == 0x89:
            out.append(pb)
            col = (col | 7) + 1
        else:
            out.append(pb)
            if pb >= 0xA0:
                col += 1
        pend = 0
        pendbold = 0
        bscnt = 0

    for b in line:
        if escst == 0:
            if b == 0x9B:
                flushpend()
                escst = 1
                out.append(b)
            elif b == 0x88:
                if opt_u:
                    out.append(0x88)
                else:
                    if pend:
                        bscnt += 1
            else:
                if bscnt:
                    bscnt = 0
                    if b == pend:
                        pendbold = 1
                    elif pend == 0xDF:
                        pend = b
                        pendbold = 0
                    elif b == 0xDF:
                        pass
                    else:
                        flushpend()
                        pend = b
                        pendbold = 0
                else:
                    flushpend()
                    pend = b
                    pendbold = 0
        elif escst == 1:
            if b == 0xDB:
                escst = 2
                escn = 0
                out.append(b)
            else:
                escst = 0
                out.append(b)
        else:
            if b >= 0xC0:
                if b == 0xED and escn == 1 and escpar in (0xB1, 0xB7):
                    escst = 0
                    out.append(b)
                    hlswwitch()
                else:
                    escst = 0
                    out.append(b)
            else:
                escpar = b
                escn += 1
                out.append(b)
    flushpend()
    if boldon:
        out.extend(SGR0)
        boldon = 0
    out.append(0x8D)
    rows = 1 + col // cols
    if rows > 255:
        rows = 255
    newprev = 1 if col == 0 else 0
    return (bytes(out), rows, newprev)


def more_interactive_model(argv: Sequence[str], files: Dict[str, bytes],
                           dirs: Iterable[str] = (), stdin: bytes = b"",
                           keys: bytes = b"", ttygeo: Tuple[int, int] = (80, 24),
                           ttygeo_ok: bool = True,
                           fdstat0: int = 0x80,
                           open_errors: Optional[Dict[str, int]] = None,
                           read_errors: Optional[Dict[str, int]] = None,
                           stdin_read_error: Optional[int] = None,
                           fail_stdin=None) -> Tuple[int, bytes, bytes]:
    cfg, err = more_parse(argv)
    if cfg is None:
        return (2, b"", err)
    open_errors = {k.upper(): v for k, v in (open_errors or {}).items()}
    read_errors = {k.upper(): v for k, v in (read_errors or {}).items()}
    dirs = list(dirs)
    if not ttygeo_ok:
        return more_nonconsole_model(argv, files, dirs, stdin, open_errors,
                                     read_errors, stdin_read_error)
    cols = ttygeo[0] if ttygeo[0] else 80
    if cfg["n"]:
        n = cfg["n"]
        pagerows = 255 if n > 255 else n
        half = pagerows >> 1
        if half == 0:
            half = 1
    else:
        grow = ttygeo[1]
        if grow == 0:
            pagerows = 23
        else:
            r = grow - 1
            pagerows = r if r else 23
        half = pagerows >> 1
        if half == 0:
            half = 1
    out = bytearray()
    errb = bytearray()
    errflag = 0
    opt_a = cfg["A"]
    ALTON = bytes.fromhex("9bdbbfb1b0b4b9e8")
    ALTOFF = bytes.fromhex("9bdbbfb1b0b4b9ec")
    CLEAR = bytes.fromhex("9bdb b2ca 9bdb c8".replace(" ", ""))
    CEOL = bytes.fromhex("9bdbcb")
    HLON = bytes.fromhex("9bdbbfb3b0b0b1e8")
    HLOFF = bytes.fromhex("9bdbbfb3b0b0b1ec")
    MOREMSG = hbs("--More--")
    ENDMSG = hbs("(END)")
    NEXTMSG = hbs("(Next file: ")
    CLOSEP = hbs(")")

    hlsw = [0]
    if opt_a:
        out.extend(ALTON)

    # key source: stdin if console, else fd2
    stdin_dev = (fdstat0 & 0x80) != 0
    cmdfd = 0 if stdin_dev else 2
    keybuf = bytearray(keys)
    keypos = [0]

    def rawkey() -> Optional[int]:
        if keypos[0] >= len(keybuf):
            return None
        b = keybuf[keypos[0]]
        keypos[0] += 1
        return b

    ops = cfg["operands"]
    files_state: List[Dict[str, Any]] = []
    if not ops:
        if stdin_dev:
            return (2, b"", hbline(MORE_USAGE.decode()))
        # stdin file (fdstat 3) or pipe spill; both page the same bytes.
        src = b"" if (stdin_read_error is not None or fail_stdin) else stdin
        files_state.append({"name": hbs("(stdin)"), "data": src,
                            "isstdin": True, "islast": True, "idx": 0})
    else:
        for idx, s in enumerate(ops):
            files_state.append({"name": hb(s.encode()), "arg": s, "idx": idx,
                                "islast": idx == len(ops) - 1})

    def open_file(fs: Dict[str, Any]) -> bool:
        nonlocal errflag
        if fs.get("isstdin"):
            return True
        key = norm_name(fs["arg"])
        code = open_errors.get(key)
        data = lookup_file(files, fs["arg"])
        if code is not None or data is None or dir_present(dirs, fs["arg"]):
            errb.extend(hbs("more: cannot open ") + fs["name"] + b"\x8d")
            errflag = 1
            return False
        if key in read_errors:
            fs["data"] = b""
        else:
            fs["data"] = data
        return True

    cur = 0
    while cur < len(files_state) and not open_file(files_state[cur]):
        cur += 1
    if cur >= len(files_state):
        if opt_a:
            out.extend(ALTOFF)
        return (errflag, bytes(out), bytes(errb))
    fs = files_state[cur]
    data = fs["data"]
    lines = _more_lines(data)
    starts: List[int] = []
    pos = 0
    for i, b in enumerate(data):
        if b in (0x0D, 0x8D):
            pass
    # compute line starts (parallel to _more_lines)
    if data:
        starts = [0]
        for i, b in enumerate(data):
            if b in (0x0D, 0x8D) and i + 1 < len(data):
                starts.append(i + 1)
    line_offsets = starts + [len(data)]
    size = len(data)
    sizeknown = not fs.get("isstdin") or fs.get("isstdin") and fdstat0 == 3
    state = {"top": 0, "bot": -1, "ateof": 0, "prevblank": 0, "plen": 0,
             "frowcnt": 0, "rows": 0, "frows": 0}

    def ensure_line(ln: int) -> bool:
        return ln < len(lines)

    def show_line(ln: int) -> int:
        content = lines[ln]
        emitted, rows, newprev = _more_emit_showline(
            content, cols, cfg["s"], cfg["u"], state["prevblank"], hlsw)
        out.extend(emitted)
        state["prevblank"] = newprev
        return rows

    def fill_rows(frows: int) -> None:
        state["frowcnt"] = 0
        state["frows"] = frows
        while state["frowcnt"] < frows:
            ln = state["bot"] + 1
            if not ensure_line(ln):
                state["ateof"] = 1
                return
            rows = show_line(ln)
            state["bot"] = ln
            state["frowcnt"] += rows
        eofpeek()

    def eofpeek() -> None:
        ln = state["bot"] + 1
        if not ensure_line(ln):
            state["ateof"] = 1

    def topfrombot() -> None:
        if state["bot"] == -1:
            state["top"] = 0
        else:
            top = state["bot"] - (pagerows - 1)
            state["top"] = top if top > 0 else 0

    def showfirst() -> None:
        state["top"] = 0
        state["bot"] = -1
        state["ateof"] = 0
        state["prevblank"] = 0
        state["rows"] = pagerows
        if len(files_state) >= 2:
            if cfg["c"]:
                out.extend(CLEAR)
            out.extend(hbs(":" * 14) + b"\x8d")
            out.extend(fs["name"] + b"\x8d")
            state["rows"] = pagerows - 3 if pagerows >= 3 else 1
            if pagerows < 3:
                state["rows"] = 1
        else:
            if cfg["c"]:
                out.extend(CLEAR)
        fill_rows(state["rows"])
        topfrombot()

    def prompt() -> None:
        p = bytearray(MOREMSG)
        if state["ateof"]:
            if fs["islast"]:
                p.extend(ENDMSG)
            else:
                nxt = files_state[cur + 1]
                p.extend(NEXTMSG + nxt["name"] + CLOSEP)
        elif sizeknown:
            ln = state["bot"] + 1
            if ensure_line(ln):
                off = line_offsets[ln]
            else:
                off = size
            pct = more_pct(off, size)
            p.extend(hbs("(" + str(pct) + "%)"))
        out.extend(p)
        state["plen"] = len(p)

    def eraseprompt() -> None:
        if state["plen"]:
            out.extend(b"\x88" * state["plen"])
        state["plen"] = 0
        out.extend(CEOL)

    # START loop over files/page: emulate page -> CMDLOOP; on forward-at-EOF
    # and not last, NEXTFILE continues at the next file (not used by core
    # cases but modelled for completeness).
    while True:
        showfirst()
        quitflg = 0
        islast = fs["islast"]
        if state["ateof"] and islast and not opt_a:
            quitflg = 1
        while not quitflg:
            if cfg["e"] and state["ateof"] and islast:
                quitflg = 1
                break
            prompt()
            count = 0
            cntset = False
            key = None
            while True:
                k = rawkey()
                if k is None:
                    # RAWKEY failed: CMDLOOP :quit
                    quitflg = 1
                    break
                lowk = k & 0x7F
                if 0xB0 <= k <= 0xB9:
                    count = (count * 10 + (k - 0xB0)) & 0xFFFF
                    cntset = True
                    continue
                key = k
                break
            if quitflg:
                break
            assert key is not None
            eraseprompt()
            waseof = state["ateof"]
            fwdclass = 0
            lowkey = key  # maux key is high-bit; compare against hb chars
            if lowkey in (0xF1, 0xD1):  # q/Q high-bit
                quitflg = 1
                break
            elif lowkey in (0xA0, 0xE6, 0x86):  # space/f/^F
                fwdclass = 1
                if cntset and count:
                    lines_to_show = count
                    # FILLLINES count
                    rem = lines_to_show
                    while rem > 0:
                        ln = state["bot"] + 1
                        if not ensure_line(ln):
                            state["ateof"] = 1
                            break
                        rows = show_line(ln)
                        state["bot"] = ln
                        rem -= 1
                    eofpeek()
                    topfrombot()
                else:
                    # K_SCREEN
                    ln = state["bot"] + 1
                    if ensure_line(ln):
                        save = ln
                        out.extend(CLEAR)
                        state["prevblank"] = 0
                        state["top"] = save
                        fill_rows(pagerows)
                    else:
                        fill_rows(pagerows)
                        topfrombot()
            elif lowkey in (0xEA, 0x8D, 0x8A):  # j / CR / LF
                fwdclass = 1
                cnt = count if cntset else 1
                rem = cnt
                while rem > 0:
                    ln = state["bot"] + 1
                    if not ensure_line(ln):
                        state["ateof"] = 1
                        break
                    show_line(ln)
                    state["bot"] = ln
                    rem -= 1
                eofpeek()
                topfrombot()
            else:
                # Unrecognized key: dispatch default cycles without moving.
                pass
            if quitflg:
                break
            if fwdclass and waseof:
                if islast:
                    quitflg = 1
                    break
                # NEXTFILE (not needed for single-file cases)
                break
        if quitflg:
            break
        break
    if hlsw[0]:
        out.extend(HLOFF)
    if opt_a:
        out.extend(ALTOFF)
    return (errflag, bytes(out), bytes(errb))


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
    envp = os.environ.get("A2_3141_HDV")
    if envp:
        p = Path(envp)
        if p.is_file() and p.stat().st_size > 0:
            return p
        raise SetupError("A2_3141_HDV missing/empty: %s" % p)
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
        st = run_cmd([str(a2m), "stat", str(card), "/bin/" + name],
                     allow_fail=True)
        check(st.returncode != 0,
              "/bin/%s unexpectedly has a stat entry on %s" % (name, card))
        print("ok   /bin/%s absent from shipped card %s (recorded: no "
              "source/binary shipped)" % (name, card))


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
            ttygeo: Optional[Dict[int, Tuple[int, int]]] = None,
            ttygeo_fail: Sequence[int] = (),
            open_errors: Optional[Dict[str, int]] = None,
            read_errors: Optional[Dict[str, int]] = None,
            write_errors: Optional[Dict[str, int]] = None,
            create_errors: Optional[Dict[str, int]] = None,
            unlink_errors: Optional[Dict[str, int]] = None,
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
        for fd, (cols, rows) in (ttygeo or {}).items():
            opts += ["--ttygeo", "%d:%dx%d" % (fd, cols, rows)]
        for fd in ttygeo_fail:
            opts += ["--ttygeo-fail", str(fd)]
        for flag, mp in (
            ("--open-error", open_errors), ("--read-error", read_errors),
            ("--write-error", write_errors),
            ("--create-error", create_errors),
            ("--unlink-error", unlink_errors),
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


# ---- cat ------------------------------------------------------------------
@case("cat_basic_copy_and_exit", "cat")
def cat_basic(g: Guest) -> None:
    payload = (b"alpha\r\nbeta\x8dgamma\r\x00tail\n"
               b"unterminated")
    empty = b""
    longf = bytes(range(256)) * 5 + b"\r\nend"
    f = {"A": payload, "E": empty, "LONG": longf, "B": b"second\n"}
    # single file raw copy
    r = g.run("cat", ["cat", "A"], files=f)
    expect(r, rc=0, out=payload, err=b"", what="cat single")
    # empty file
    r = g.run("cat", ["cat", "E"], files=f)
    expect(r, rc=0, out=b"", err=b"", what="cat empty")
    # multiple files concatenated, no separators
    r = g.run("cat", ["cat", "A", "B", "E"], files=f)
    expect(r, rc=0, out=payload + f["B"], err=b"", what="cat multi")
    # large 1286-byte file copied through many SYS_READ chunks
    r = g.run("cat", ["cat", "LONG"], files=f)
    expect(r, rc=0, out=longf, err=b"", what="cat long")
    # -u exact and repeated; only exact -u is an option
    r = g.run("cat", ["cat", "-u", "-u", "A"], files=f)
    expect(r, rc=0, out=payload, err=b"", what="cat -u -u")
    # stdin when no operands, with and without -u
    r = g.run("cat", ["cat"], in_fds={0: payload})
    expect(r, rc=0, out=payload, err=b"", what="cat stdin")
    r = g.run("cat", ["cat", "-u"], in_fds={0: payload})
    expect(r, rc=0, out=payload, err=b"", what="cat -u stdin")
    # lone - sits mid-sequence and consumes remaining stdin once
    r = g.run("cat", ["cat", "A", "-", "B"], files=f, in_fds={0: b"STDIN"})
    expect(r, rc=0, out=payload + b"STDIN" + f["B"], err=b"",
           what="cat A - B")
    r = g.run("cat", ["cat", "-", "-", "B"], files=f, in_fds={0: b"STDIN"})
    expect(r, rc=0, out=b"STDIN" + f["B"], err=b"",
           what="cat - - B")
    # args after first operand are operands: "-u", "-uu", "--" are filenames
    both_u = hbs("cat: cannot open ") + hb(b"-u") + b"\x8d"
    r = g.run("cat", ["cat", "A", "-u"], files=f)
    expect(r, rc=1, out=payload, err=both_u, what="cat trailing -u")
    # cat has no getopt: "--" is simply a (missing) operand, A still copied
    both_dd = hbs("cat: cannot open ") + hb(b"--") + b"\x8d"
    r = g.run("cat", ["cat", "--", "A"], files=f)
    expect(r, rc=1, out=payload, err=both_dd, what="cat -- A exact")


@case("cat_errors_chunks_and_stdin_edges", "cat")
def cat_errors(g: Guest) -> None:
    data = b"0123456789abcdef\n" * 40
    f = {"GOOD": data, "BAD": b"never-read", "Z": b"Z"}
    # missing file, then a valid file: continue, emit diagnostic, exit 1
    def cat_open_err(name: bytes) -> bytes:
        # A2-3146: :openerr branches to :nextarg; single diagnostic.
        return hbs("cat: cannot open ") + hb(name) + b"\x8d"
    r = g.run("cat", ["cat", "MISS", "GOOD"], files=f)
    expect(r, rc=1, out=data, err=cat_open_err(b"MISS"),
           what="cat missing then good")
    # multiple failures then success
    r = g.run("cat", ["cat", "M1", "GOOD", "M2"], files=f,
              dirs=["DIR"])
    expect(r, rc=1, out=data,
           err=cat_open_err(b"M1") + cat_open_err(b"M2"),
           what="cat multiple missing")
    # directory operand: GFI sees STYP_DIR -> single EISDIR diagnostic
    r = g.run("cat", ["cat", "DIR"], files=f, dirs=["DIR"])
    expect(r, rc=1, out=b"",
           err=hbs("cat: ") + hb(b"DIR") + hbs(": Is a directory") + b"\x8d",
           what="cat dir")
    # injected open-error code doesn't change cat's text (raw messages)
    r = g.run("cat", ["cat", "GOOD"], files=f,
              open_errors={"GOOD": 0x2B})
    expect(r, rc=1, out=b"", err=cat_open_err(b"GOOD"),
           what="cat injected open error")
    # read error: cat stops the file silently and keeps going, exit 0
    r = g.run("cat", ["cat", "BAD", "GOOD"], files=f,
              read_errors={"BAD": 0x27})
    expect(r, rc=0, out=data, err=b"", what="cat read error")
    # read error on stdin: empty output rc 0
    r = g.run("cat", ["cat"], in_fds={0: b"abc"},
              read_error_fd={0: 0x27})
    expect(r, rc=0, out=b"", err=b"", what="cat stdin read error")
    # write error on stdout: cat exits 0, output empty
    r = g.run("cat", ["cat", "GOOD"], files=f, write_error_fd={1: 0xE5})
    expect(r, rc=0, out=b"", err=b"", what="cat write error")
    # chunked read and writes preserve exact bytes and issue many I/O calls
    r = g.run("cat", ["cat", "GOOD"], files=f,
              read_chunk={3: 7}, write_chunk={1: 5}, log_io=True)
    expect(r, rc=0, out=data, err=b"", what="cat chunked")
    reads = [e for e in r.events if e.startswith("read fd=3 ")]
    writes = [e for e in r.events if e.startswith("write fd=1 ")]
    check(len(reads) > 10, "cat chunked expected many reads: %d" % len(reads))
    check(len(writes) > 20, "cat chunked expected many writes: %d" % len(writes))
    # stdin with pipe fdstat=1 and chunked reads
    r = g.run("cat", ["cat"], in_fds={0: data}, fdstat={0: 1},
              read_chunk={0: 9})
    expect(r, rc=0, out=data, err=b"", what="cat pipe stdin")
    # exact model cross-check for a batch of argument shapes
    for argv in (["cat"], ["cat", "-u"], ["cat", "A"], ["cat", "--", "A"],
                 ["cat", "A", "-", "B"], ["cat", "MISS", "A"]):
        r = g.run("cat", argv, files={"A": data, "B": b"B"},
                  in_fds={0: b"IN"})
        mrc, mout, merr = cat_model(argv, {"A": data, "B": b"B"},
                                    stdin=b"IN")
        expect(r, rc=mrc, out=mout, err=merr,
               what="cat model %r" % (argv,))


# ---- more option parsing / non-console ------------------------------------
@case("more_options_usage_and_bad_n", "more")
def more_options_usage(g: Guest) -> None:
    data = b"a\r\r\x8d\n\rB\r"
    f = {"F": data, "G": b"G\n"}
    usage = hbline(MORE_USAGE.decode())
    # accepted option forms in non-console COPYALL; only -s changes bytes
    base = g.run("more", ["more", "F"], files=f, fdstat={1: 2})
    expect(base, rc=0, out=data, err=b"", what="more plain")
    for opts in (["-c"], ["-e"], ["-i"], ["-u"], ["-A"], ["-ceisuA"],
                 ["-p", "foo"], ["-pfoo"], ["-t", "tag"], ["-ttag"],
                 ["-sp", "cmd"], ["-n", "5"], ["-n5"], ["-n", "0005"],
                 ["-n", "65537"], ["-n", "65535"], ["-s", "--"]):
        argv = ["more"] + opts + ["F"]
        r = g.run("more", argv, files=f, fdstat={1: 2})
        mrc, mout, merr = more_nonconsole_model(argv, f)
        expect(r, rc=mrc, out=mout, err=merr, what="more opts %r" % (opts,))
    # usage exit 2 cases
    bad = [
        (["-n"], False), (["-n", "F"], False), (["-n", "0", "F"], False),
        (["-n", "-1", "F"], False), (["-n", "+1", "F"], False),
        (["-n", "1x", "F"], False), (["-n", "", "F"], False),
        (["-n", "65536", "F"], False), (["-n", "5s", "F"], False),
        (["-n65536", "F"], False), (["-z", "F"], False),
        (["--help", "F"], False), (["-h", "F"], False),
        (["--bogus", "F"], False), (["-p"], False), (["-t"], False),
        (["-pfoo", "-z", "F"], False),
    ]
    for opts, _ in bad:
        argv = ["more"] + opts
        r = g.run("more", argv, files=f, fdstat={1: 2})
        mcfg, _ = more_parse(argv)
        check(mcfg is None, "model accepted invalid more options %r" % (opts,))
        expect(r, rc=2, out=b"", err=usage,
               what="more usage %r" % (opts,))
    # -- ends options: next "-s" is an operand (missing file) not an option
    r = g.run("more", ["more", "--", "-s"], files=f, fdstat={1: 2})
    expect(r, rc=1, out=b"",
           err=hbs("more: cannot open ") + hb(b"-s") + b"\x8d",
           what="more -- -s operand")
    # option after first operand is an operand
    r = g.run("more", ["more", "F", "-s"], files=f, fdstat={1: 2})
    expect(r, rc=1, out=data,
           err=hbs("more: cannot open ") + hb(b"-s") + b"\x8d",
           what="more F -s operand")
    # model cross-check of parsing for all accepted + rejected shapes
    for argv in (["more", "F"], ["more", "-s", "F"], ["more", "-n", "5", "F"],
                 ["more", "-n", "0", "F"], ["more", "--help"],
                 ["more", "--", "-s"], ["more", "-p", "x", "F"]):
        cfg, perr = more_parse(argv)
        r = g.run("more", argv, files=f, fdstat={1: 2})
        if cfg is None:
            expect(r, rc=2, out=b"", err=perr, what="more parse model %r" % (argv,))
        else:
            mrc, mout, merr = more_nonconsole_model(argv, f)
            expect(r, rc=mrc, out=mout, err=merr,
                   what="more parse model %r" % (argv,))


@case("more_nonconsole_lines_and_squeeze", "more")
def more_nonconsole_lines(g: Guest) -> None:
    cases = [
        b"", b"plain no newline", b"LF only\nline2\n",
        b"CR only\rline2\r", b"8D only\x8dline2\x8d",
        b"CRLF\r\nline2\r\n", b"mixed\r\n\x8d\r\n\x8dlf\nlast",
        b"nul\x00inside\n", b"x" * 300 + b"\r" + b"y" * 257 + b"\x8d",
        b"unterminated\x8dtail", b"\r\r\r", b"\x8d\x8d\x8d",
        b"L1\r\rL3\r\n\rL5\n\n\r\r",
        b"\x00\x01\xff\x80\x8d\x0d\x0a",
    ]
    for idx, data in enumerate(cases):
        f = {"D": data}
        for argv in (["more", "D"], ["more", "-s", "D"],
                     ["more", "-ceisuA", "D"]):
            r = g.run("more", argv, files=f, fdstat={1: 2})
            mrc, mout, merr = more_nonconsole_model(argv, f)
            expect(r, rc=mrc, out=mout, err=merr,
                   what="more raw case %d %r" % (idx, argv))
    # squeeze semantics: explicit expected vectors on high-bit and low-bit
    squeezes = [
        (b"a\r\r\rb\r", b"a\r\rb\r"),
        (b"a\x8d\x8d\x8db\x8d", b"a\x8d\x8db\x8d"),
        (b"\r\r\rb\r", b"\rb\r"),
        (b"a\r\x8d\rb\r", b"a\r\x8db\r"),
        (b"a\r\n\rb\r", b"a\r\n\rb\r"),
        (b"a\n\n\nb\n", b"a\n\n\nb\n"),
        (b"a\rb", b"a\rb"),
    ]
    for data, want in squeezes:
        f = {"D": data}
        r = g.run("more", ["more", "-s", "D"], files=f, fdstat={1: 2})
        expect(r, rc=0, out=want, err=b"", what="more squeeze %r" % (data,))
        mrc, mout, merr = more_nonconsole_model(["more", "-s", "D"], f)
        expect(r, rc=mrc, out=mout, err=merr, what="more squeeze model")
    # two files: PREVBLANK resets at each file
    f = {"A": b"x\r\r", "B": b"\ry\r"}
    r = g.run("more", ["more", "-s", "A", "B"], files=f, fdstat={1: 2})
    expect(r, rc=0, out=b"x\r\r\ry\r", err=b"",
           what="more -s file boundary")
    mrc, mout, merr = more_nonconsole_model(["more", "-s", "A", "B"], f)
    expect(r, rc=mrc, out=mout, err=merr, what="more -s boundary model")
    # chunked reads split blank-line state across 256-byte read boundaries
    data = b"A" * 255 + b"\r\r\r" + b"B\r"
    f = {"D": data}
    r = g.run("more", ["more", "-s", "D"], files=f, fdstat={1: 2},
              read_chunk={3: 1}, write_chunk={1: 3}, log_io=True)
    want = b"A" * 255 + b"\r\rB\r"
    expect(r, rc=0, out=want, err=b"", what="more -s chunk boundary")
    check(len([e for e in r.events if e.startswith("read fd=3 ")]) > 100,
          "more chunked expected many reads")
    # stdin pipe and stdin file non-console
    sd = b"pipe\r\r\rdata\x8dend"
    for fds in ({0: 1}, {0: 3}):
        r = g.run("more", ["more", "-s"], in_fds={0: sd}, fdstat={0: fds[0],
                                                              1: 2})
        want = b"pipe\r\rdata\x8dend"
        expect(r, rc=0, out=want, err=b"", what="more stdin -s fdstat=%d" %
               fds[0])
    r = g.run("more", ["more"], in_fds={0: sd}, fdstat={1: 2})
    expect(r, rc=0, out=sd, err=b"", what="more stdin pipe no opts")


@case("more_nonconsole_errors", "more")
def more_nonconsole_errors(g: Guest) -> None:
    f = {"A": b"AAA\n", "B": b"BBB\n", "BAD": b"never"}
    # missing operand: diagnostic to stderr, continue with rest, exit 1
    r = g.run("more", ["more", "A", "MISS", "B"], files=f, fdstat={1: 2})
    expect(r, rc=1, out=b"AAA\nBBB\n",
           err=hbs("more: cannot open ") + hb(b"MISS") + b"\x8d",
           what="more missing middle")
    # multiple errors and a directory
    r = g.run("more", ["more", "-s", "M1", "DIR", "A"], files=f,
              dirs=["DIR"], fdstat={1: 2})
    expect(r, rc=1, out=b"AAA\n",
           err=(hbs("more: cannot open ") + hb(b"M1") + b"\x8d" +
                hbs("more: cannot open ") + hb(b"DIR") + b"\x8d"),
           what="more multiple errors")
    # injected open error
    r = g.run("more", ["more", "A"], files=f, fdstat={1: 2},
              open_errors={"A": 0x2B})
    expect(r, rc=1, out=b"",
           err=hbs("more: cannot open ") + hb(b"A") + b"\x8d",
           what="more injected open error")
    # read error == EOF in copy path; rc remains 0, no stderr
    r = g.run("more", ["more", "BAD", "A"], files=f, fdstat={1: 2},
              read_errors={"BAD": 0x27})
    expect(r, rc=0, out=b"AAA\n", err=b"", what="more read error")
    r = g.run("more", ["more"], in_fds={0: b"abc"}, fdstat={0: 1, 1: 2},
              read_error_fd={0: 0x27})
    expect(r, rc=0, out=b"", err=b"", what="more stdin read error")
    # write error on stdout: copy path drops all output, exit 0
    r = g.run("more", ["more", "A"], files=f, fdstat={1: 2},
              write_error_fd={1: 0xE5})
    expect(r, rc=1, out=b"", err=b"", what="more write error")


# ---- less option parsing / non-console ------------------------------------
@case("less_help_usage_and_option_forms", "less")
def less_help_usage(g: Guest) -> None:
    data = b"one\ntwo\n"
    f = {"F": data, "G": b"G\n"}
    help_err = text_enc(b"usage: less [-N] [-e] [file]\n")
    # cli_help before anything else: -h and --help, even with bogus/missing file
    for argv in (["less", "-h"], ["less", "--help"], ["less", "-h", "MISS"],
                 ["less", "--help", "-N", "F"], ["less", "-N", "--help"],
                 ["less", "-e", "-h"]):
        r = g.run("less", argv, files=f, fdstat={1: 2})
        expect(r, rc=0, out=b"", err=help_err, what="less help %r" % (argv,))
    # operand before -h stops cli_help; -- stops cli_help
    r = g.run("less", ["less", "F", "-h"], files=f, fdstat={1: 2})
    expect(r, rc=0, out=text_enc(data), err=b"", what="less F -h")
    r = g.run("less", ["less", "--", "-h"], files=f, fdstat={1: 2})
    expect(r, rc=1, out=b"",
           err=text_enc(b"less: -h: No such file or directory\n"),
           what="less -- -h")
    r = g.run("less", ["less", "-hx"], files=f, fdstat={1: 2})
    expect(r, rc=1, out=b"",
           err=text_enc(b"less: illegal option -- h\n"
                        b"usage: less [-N] [-e] [file]\n"),
           what="less -hx unknown")
    # unknown options produce getopt diagnostic + usage, rc 1
    for argv, off in ((["less", "-z", "F"], "z"), (["less", "--bogus", "F"], "-"),
                      (["less", "-Nz", "F"], "z"),
                      (["less", "-zq", "F"], "z")):
        r = g.run("less", argv, files=f, fdstat={1: 2})
        expect(r, rc=1, out=b"",
               err=text_enc(("less: illegal option -- %s\n" % off).encode() +
                            LESS_USAGE + b"\n"),
               what="less unknown %r" % (argv,))
    # valid clusters/order; -N and -e; options after operand ignored
    want_raw = text_enc(data)
    want_num = text_enc(b"   1 one\n   2 two\n")
    for argv, want in (
        (["less", "F"], want_raw),
        (["less", "-e", "F"], want_raw),
        (["less", "-N", "F"], want_num),
        (["less", "-Ne", "F"], want_num),
        (["less", "-eN", "F"], want_num),
        (["less", "-NN", "F"], want_num),
        (["less", "F", "-N"], want_raw),
        (["less", "F", "G"], want_raw),
    ):
        r = g.run("less", argv, files=f, fdstat={1: 2})
        expect(r, rc=0, out=want, err=b"", what="less valid %r" % (argv,))
    # -- and - both select stdin
    stdin = b"stdin\nline2\n"
    for argv, want in (
        (["less"], text_enc(stdin)),
        (["less", "-"], text_enc(stdin)),
        (["less", "--"], text_enc(stdin)),
        (["less", "--", "-"], text_enc(stdin)),
        (["less", "-N", "-"], text_enc(b"   1 stdin\n   2 line2\n")),
        (["less", "--", "F"], want_raw),
    ):
        r = g.run("less", argv, files=f, in_fds={0: stdin}, fdstat={1: 2})
        expect(r, rc=0, out=want, err=b"", what="less stdin %r" % (argv,))
    # fdstat 1=3 (file) also triggers non-tty path
    r = g.run("less", ["less", "F"], files=f, fdstat={1: 3})
    expect(r, rc=0, out=want_raw, err=b"", what="less non-tty fdstat3")
    # model cross-check for parsing shapes
    for argv in (["less", "-h"], ["less", "-z", "F"], ["less", "-N", "F"],
                 ["less", "F", "-N"], ["less", "MISS"]):
        r = g.run("less", argv, files=f, fdstat={1: 2})
        mrc, mout, merr = less_nonconsole_model(argv, f)
        expect(r, rc=mrc, out=mout, err=merr,
               what="less model %r" % (argv,))


@case("less_nonconsole_bytes_and_numbers", "less")
def less_nonconsole_bytes(g: Guest) -> None:
    # LF/CR/$8D/CRLF + high-bit + NUL + unterminated line
    data = (b"a\nb\rc\x8dd\r\ne\x00f\n"
            b"last-no-nl")
    f = {"MIX": data}
    want_plain = b"a\nb\nc\nd\n\ne\nlast-no-nl\n"
    r = g.run("less", ["less", "MIX"], files=f, fdstat={1: 2})
    expect(r, rc=0, out=text_enc(want_plain), err=b"", what="less mixed")
    # same via stdin pipe and stdin file
    for fds in ({0: 1, 1: 2}, {0: 3, 1: 2}):
        r = g.run("less", ["less"], in_fds={0: data}, fdstat=fds)
        expect(r, rc=0, out=text_enc(want_plain), err=b"",
               what="less stdin mixed %r" % (fds,))
    # LF only / CR only / $8D only / CRLF only / empty / newline only
    vecs = [
        (b"", b""),
        (b"\n", b"\n"),
        (b"x\n", b"x\n"),
        (b"x\r", b"x\n"),
        (b"x\x8d", b"x\n"),
        (b"x\r\ny\r\n", b"x\n\ny\n\n"),
        (b"a\n\nb\n", b"a\n\nb\n"),
        (b"a\r\rb\r", b"a\n\nb\n"),
        (b"only-no-eol", b"only-no-eol\n"),
        (b"\xff\xfe\n", b"\x7f\x7e\n"),
        (b"nul\x00hidden\nnext\n", b"nul\nnext\n"),
    ]
    for idx, (raw, want) in enumerate(vecs):
        f = {"D": raw}
        r = g.run("less", ["less", "D"], files=f, fdstat={1: 2})
        expect(r, rc=0, out=text_enc(want), err=b"",
               what="less vec %d" % idx)
    # long line (700 bytes) printed whole on non-console, with and without -N
    longdata = b"L" * 700 + b"\n" + b"short\n"
    f = {"LONG": longdata}
    r = g.run("less", ["less", "LONG"], files=f, fdstat={1: 2})
    expect(r, rc=0, out=text_enc(longdata), err=b"", what="less long line")
    r = g.run("less", ["less", "-N", "LONG"], files=f, fdstat={1: 2})
    want = b"   1 " + b"L" * 700 + b"\n   2 short\n"
    expect(r, rc=0, out=text_enc(want), err=b"", what="less long -N")
    # -N formatting across line-number widths 1..120
    lines = [("line%03d" % i).encode() + b"\n" for i in range(1, 121)]
    data120 = b"".join(lines)
    f = {"N120": data120}
    r = g.run("less", ["less", "-N", "N120"], files=f, fdstat={1: 2})
    want = b"".join(("%4d " % i).encode() + ("line%03d\n" % i).encode()
                    for i in range(1, 121))
    expect(r, rc=0, out=text_enc(want), err=b"", what="less -N 120")
    # chunked reads and writes preserve exact output; log proves multiple ops
    r = g.run("less", ["less", "-N", "N120"], files=f, fdstat={1: 2},
              read_chunk={3: 7}, write_chunk={1: 5}, log_io=True)
    expect(r, rc=0, out=text_enc(want), err=b"", what="less chunked")
    check(len([e for e in r.events if e.startswith("read fd=3 ")]) > 100,
          "less chunked expected many reads")
    check(len([e for e in r.events if e.startswith("write fd=1 ")]) > 100,
          "less chunked expected many writes")
    # non-tty path must not call TTYGEO or TTYMODE
    r = g.run("less", ["less", "MIX"], files={"MIX": data}, fdstat={1: 2},
              log_io=False, want_log=True)
    check("ttygeo " not in r.log and "ttymode " not in r.log,
          "less non-tty unexpectedly touched tty ioctls:\n%s" % r.log)
    check("exit status=0 " in r.log, "less log missing exit line")
    # model cross-check
    for raw in (b"a\r\nb\x8dc\nd\x00e\nlast", b"", b"\n\n",
                b"L" * 700 + b"\n"):
        f = {"D": raw}
        r = g.run("less", ["less", "D"], files=f, fdstat={1: 2})
        mrc, mout, merr = less_nonconsole_model(["less", "D"], f)
        expect(r, rc=mrc, out=mout, err=merr, what="less model bytes")


@case("less_errors_memory_and_limits", "less")
def less_errors(g: Guest) -> None:
    f = {"BAD": b"abc\n", "GOOD": b"ok\n"}
    # open errors map through strerror
    for name, code, msg in (
        ("MISS", None, b"No such file or directory"),
        ("BAD", 0x2B, b"Permission denied"),
        ("BAD", 0x27, b"Input/output error"),
        ("BAD", 0xE9, b"Too many open files"),
        ("DIR", None, b"No such file or directory"),
    ):
        kw: Dict[str, Any] = {"files": f, "fdstat": {1: 2}}
        if name == "DIR":
            kw["dirs"] = ["DIR"]
        if code is not None:
            kw["open_errors"] = {"BAD": code}
        r = g.run("less", ["less", name], **kw)
        expect(r, rc=1, out=b"",
               err=text_enc(b"less: " + name.encode() + b": " + msg + b"\n"),
               what="less open error %s/%r" % (name, code))
    # read errors: file operand and stdin pipe
    r = g.run("less", ["less", "BAD"], files=f, fdstat={1: 2},
              read_errors={"BAD": 0x27})
    expect(r, rc=1, out=b"", err=text_enc(b"less: read/memory error\n"),
           what="less file read error")
    r = g.run("less", ["less"], in_fds={0: b"abc"}, fdstat={0: 1, 1: 2},
              read_error_fd={0: 0x27})
    expect(r, rc=1, out=b"", err=text_enc(b"less: read/memory error\n"),
           what="less stdin read error")
    # slurp heap exhaustion: 6000-byte single line and 2000 short lines
    for name, data in (("BIG", b"a" * 6000), ("MANY", b"x\n" * 2000)):
        f2 = {name: data}
        r = g.run("less", ["less", name], files=f2, fdstat={1: 2})
        expect(r, rc=1, out=b"",
               err=text_enc(b"less: read/memory error\n"),
               what="less memory error %s" % name)
    # 4000-byte single line fits (boundary correctness on the safe side)
    f3 = {"OK4K": b"a" * 4000}
    r = g.run("less", ["less", "OK4K"], files=f3, fdstat={1: 2})
    expect(r, rc=0, out=text_enc(b"a" * 4000 + b"\n"), err=b"",
           what="less 4k fits")
    # missing is fatal (does not fall back to a later operand), extra ignored
    r = g.run("less", ["less", "MISS", "GOOD"], files=f, fdstat={1: 2})
    expect(r, rc=1, out=b"",
           err=text_enc(b"less: MISS: No such file or directory\n"),
           what="less missing first operand")


# ---- more interactive -----------------------------------------------------
@case("more_interactive_short_and_flags", "more")
def more_interactive_short(g: Guest) -> None:
    # short fit exits automatically after the first screen, no prompt/keys
    data = (hbs("one") + b"\x8d" + hbs("two") + b"\x8d" +
            hbs("unterminated"))
    f = {"HELLO": data}
    want_out = hbs("one") + b"\x8d" + hbs("two") + b"\x8d" + \
        hbs("unterminated") + b"\x8d"
    r = g.run("more", ["more", "HELLO"], files=f)
    expect(r, rc=0, out=want_out, err=b"", what="more short auto-exit")
    # -c clears before lines
    r = g.run("more", ["more", "-c", "HELLO"], files=f)
    want_clear = bytes.fromhex("9bdb b2ca 9bdb c8".replace(" ", ""))
    expect(r, rc=0, out=want_clear + want_out, err=b"", what="more -c")
    # -e/-i accepted, no visual change on a short fit
    for opts in (["-e"], ["-i"], ["-p", "cmd"], ["-t", "tag"],
                 ["-ep", "cmd", "-t", "tag"]):
        r = g.run("more", ["more"] + opts + ["HELLO"], files=f)
        expect(r, rc=0, out=want_out, err=b"", what="more short %r" % (opts,))
    # empty file produces no output and exits 0
    r = g.run("more", ["more", "EMPTY"], files={"EMPTY": b""})
    expect(r, rc=0, out=b"", err=b"", what="more empty interactive")
    # CR/8D/LF/CRLF/unterminated lines render with $8D line ends
    raw = b"A\rB\x8dC\nD\r\nE"  # LF is an ordinary byte inside a line
    f = {"LINES": raw}
    r = g.run("more", ["more", "LINES"], files=f)
    mrc, mout, merr = more_interactive_model(["more", "LINES"], f)
    expect(r, rc=mrc, out=mout, err=merr, what="more CR/LF/8D lines")
    # -s interactive squeezing on high-bit blank lines
    blank = (hbs("A") + b"\r\r\x8d" + hbs("B") + b"\r")
    f = {"BL": blank}
    for opts in ([], ["-s"]):
        argv = ["more"] + opts + ["BL"]
        r = g.run("more", argv, files=f)
        mrc, mout, merr = more_interactive_model(argv, f)
        expect(r, rc=mrc, out=mout, err=merr,
               what="more interactive squeeze %r" % (opts,))
    # geometry failure (non-console) must take COPYALL and preserve bytes
    f = {"RAW": b"A\r\r\x8dB\r"}
    r = g.run("more", ["more", "-s", "RAW"], files=f,
              ttygeo_fail=[1])
    expect(r, rc=0, out=b"A\r\rB\r", err=b"", what="more ttygeo fail copyall")
    # interactive missing file: tty enter/restore, diagnostic, rc 1
    r = g.run("more", ["more", "MISS"], files={"X": b"x"},
              want_log=True)
    expect(r, rc=1, out=b"",
           err=hbs("more: cannot open ") + hb(b"MISS") + b"\x8d",
           what="more interactive missing")
    check("ttymode fd=1 old=3 new=4 result=ok" in r.log and
          "ttymode fd=1 old=4 new=3 result=ok" in r.log,
          "more interactive missing did not restore tty mode:\n%s" % r.log)
    # no operands with stdin console -> usage rc 2, no tty mode call
    r = g.run("more", ["more"], want_log=True)
    expect(r, rc=2, out=b"", err=hbline(MORE_USAGE.decode()),
           what="more no operands on console")
    check("ttymode " not in r.log, "more usage touched tty mode")


@case("more_interactive_pages_keys_alt_u", "more")
def more_interactive_pages(g: Guest) -> None:
    lines = [hbs("line%02d" % i) + b"\x8d" for i in range(5)]
    five = b"".join(lines)
    f = {"FIVE": five, "TWO": lines[0] + lines[1], "U": b""}
    # -n 2: page 1 lines 0-1 with 40% prompt, space -> clear/page2 80%, q
    keys = bytes([0xA0, 0xF1])  # high-bit space, q
    argv = ["more", "-n", "2", "FIVE"]
    r = g.run("more", argv, files=f, in_fds={0: keys},
              read_chunk={0: 1}, log_io=True)
    mrc, mout, merr = more_interactive_model(argv, f, keys=keys,
                                              fdstat0=0x80)
    expect(r, rc=mrc, out=mout, err=merr, what="more -n 2 page/q")
    # -e -n 1: space advances to last page and exits without END prompt
    argv = ["more", "-e", "-n", "1", "TWO"]
    r = g.run("more", argv, files=f, in_fds={0: b"\xa0"},
              read_chunk={0: 1})
    mrc, mout, merr = more_interactive_model(argv, f, keys=b"\xa0")
    expect(r, rc=mrc, out=mout, err=merr, what="more -e -n 1")
    # same without -e: second page stays at END prompt, q erases and exits
    argv = ["more", "-n", "1", "TWO"]
    keys2 = b"\xa0\xf1"
    r = g.run("more", argv, files=f, in_fds={0: keys2},
              read_chunk={0: 1})
    mrc, mout, merr = more_interactive_model(argv, f, keys=keys2)
    expect(r, rc=mrc, out=mout, err=merr, what="more -n 1 two prompts")
    # -A short fit: alternate screen enter/leave + END prompt/q erase
    argv = ["more", "-A", "TWO"]
    keyq = b"\xf1"
    r = g.run("more", argv, files=f, in_fds={0: keyq}, read_chunk={0: 1},
              want_log=True)
    mrc, mout, merr = more_interactive_model(argv, f, keys=keyq)
    expect(r, rc=mrc, out=mout, err=merr, what="more -A short")
    # -A with no key: RAWKEY EOF leaves prompt on screen, alt leave
    r = g.run("more", argv, files=f)
    mrc, mout, merr = more_interactive_model(argv, f, keys=b"")
    expect(r, rc=mrc, out=mout, err=merr, what="more -A EOF at prompt")
    # -A -c combined: enter alt, clear, lines, END prompt, q erase, leave
    argv = ["more", "-A", "-c", "TWO"]
    r = g.run("more", argv, files=f, in_fds={0: keyq}, read_chunk={0: 1})
    mrc, mout, merr = more_interactive_model(argv, f, keys=keyq)
    expect(r, rc=mrc, out=mout, err=merr, what="more -A -c")
    # -u overstrike: default turns X\bX bold (HL switch + SGR7/SGR0 and
    # HLRESTORE on exit); -u emits the backspace raw without collapsing.
    udata = hbs("A") + b"\x88" + hbs("A") + b"\x8d" + hbs("B") + b"\x8d"
    f = {"U": udata}
    for opts in (["-A"], ["-A", "-u"]):
        argv = ["more"] + opts + ["U"]
        r = g.run("more", argv, files=f, in_fds={0: keyq},
                  read_chunk={0: 1})
        mrc, mout, merr = more_interactive_model(argv, f, keys=keyq)
        expect(r, rc=mrc, out=mout, err=merr,
               what="more overstrike %r" % (opts,))
    # pipe stdin: spilled to MORE.INxx, read via mark/seek, unlinked at exit
    big = b"".join(hbs("L%02d" % i) + b"\x8d" for i in range(30))
    argv = ["more"]
    keys3 = b"\xf1"
    r = g.run("more", argv, in_fds={0: big, 2: keys3},
              fdstat={0: 1}, read_chunk={2: 1}, log_io=True,
              create_errors={}, unlink_errors={})
    mrc, mout, merr = more_interactive_model(
        argv, {"__stdin__": big}, keys=keys3, fdstat0=1, stdin=big)
    # model stdin handling uses keys=keys; its files_state uses stdin
    expect(r, rc=mrc, out=mout, err=merr, what="more pipe spill")
    check(any(e.startswith("creat name=MORE.IN") for e in r.events),
          "more pipe did not spill MORE.INxx:\n%s" % r.log)
    check(any(e.startswith("unlink name=MORE.IN") and "result=ok" in e
              for e in r.events),
          "more pipe did not unlink spill:\n%s" % r.log)
    # -n clamps >255 to 255 rows (file fits, exits without prompt)
    f2 = {"BIG": b"".join(hbs("x") + b"\x8d" for _ in range(300))}
    argv = ["more", "-n", "65535", "BIG"]
    # all 300 lines exceed 255 rows -> prompt; feed q
    keys4 = b"\xf1"
    r = g.run("more", argv, files=f2, in_fds={0: keys4},
              read_chunk={0: 1})
    mrc, mout, merr = more_interactive_model(argv, f2, keys=keys4)
    expect(r, rc=mrc, out=mout, err=merr, what="more -n clamp 255")
    # stdin file type (fdstat0=3): no spill, marks on fd0, commands on fd2
    small = b"".join(hbs("S%d" % i) + b"\x8d" for i in range(3))
    argv = ["more"]
    keys5 = b"\xf1"
    r = g.run("more", argv, in_fds={0: small, 2: keys5}, fdstat={0: 3},
              read_chunk={2: 1}, log_io=True, want_log=True)
    mrc, mout, merr = more_interactive_model(argv, {},
                                              keys=keys5, fdstat0=3,
                                              stdin=small)
    expect(r, rc=mrc, out=mout, err=merr, what="more stdin file type")
    check("creat name=MORE.IN" not in r.log,
          "more fdstat file unexpectedly spilled:\n%s" % r.log)
    # read error on console file operand: interactive model treats as empty
    r = g.run("more", ["more", "-A", "BAD"], files={"BAD": b"abc\r"},
              in_fds={0: keyq}, read_chunk={0: 1}, read_errors={"BAD": 0x27})
    # empty file under -A still prompts END; q erases; alt leave
    mrc, mout, merr = more_interactive_model(["more", "-A", "BAD"],
                                              {"BAD": b""}, keys=keyq)
    expect(r, rc=mrc, out=mout, err=merr, what="more read error interactive")
    # PolyModel guard: target vectors used above aren't trivial copies
    check(b"\x9b\xdb" in mout, "model missing ANSI alt-screen/clear bytes")


# ---- less interactive -----------------------------------------------------
@case("less_interactive_screen_keys_and_tty", "less")
def less_interactive_screen(g: Guest) -> None:
    data30 = b"".join(("line%02d\n" % i).encode() for i in range(30))
    mixed = b"a\r\nb\x8dc\nd\x00e\nlast"
    f = {"LESS30": data30, "MIX": mixed}
    keyq = b"q"
    # baseline 80x24, file fits: ~ rows + (END) status, q, final newline
    r = g.run("less", ["less", "MIX"], files=f, in_fds={0: keyq},
              read_chunk={0: 1}, want_log=True)
    mrc, mout, merr = less_interactive_model(["less", "MIX"], f,
                                              keys=keyq, ttyfd_is_0=True)
    expect(r, rc=mrc, out=mout, err=merr, what="less interactive short")
    check("ttygeo fd=1 cols=80 rows=24 result=ok" in r.log,
          "less ttygeo default missing:\n%s" % r.log)
    check("ttymode fd=0 old=3 new=7 result=ok" in r.log and
          "ttymode fd=0 old=7 new=3 result=ok" in r.log and
          "ttymode fd=0 old=3 new=0 result=ok" in r.log and
          "ttymode fd=0 old=0 new=3 result=ok" in r.log,
          "less ttymode save/raw/restore missing:\n%s" % r.log)
    # TTYGEO rows/cols accepted envelope: rows 10 cols 30
    keysG = b"G g q"
    r = g.run("less", ["less", "LESS30"], files=f, in_fds={0: keysG},
              ttygeo={1: (30, 10)}, read_chunk={0: 1})
    mrc, mout, merr = less_interactive_model(
        ["less", "LESS30"], f, keys=keysG, ttygeo=(30, 10))
    expect(r, rc=mrc, out=mout, err=merr, what="less nav ttygeo")
    # TTYGEO failure keeps defaults 24x80
    keysG2 = b"Gq"
    r = g.run("less", ["less", "LESS30"], files=f, in_fds={0: keysG2},
              ttygeo_fail=[1], read_chunk={0: 1})
    mrc, mout, merr = less_interactive_model(
        ["less", "LESS30"], f, keys=keysG2, ttygeo=(80, 24),
        ttygeo_ok=False)
    expect(r, rc=mrc, out=mout, err=merr, what="less ttygeo fail")
    # out-of-envelope geometry ignored (rows<4, cols<20) -> 24x80
    keysq = b"q"
    r = g.run("less", ["less", "LESS30"], files=f, in_fds={0: keysq},
              ttygeo={1: (19, 3)}, read_chunk={0: 1})
    mrc, mout, merr = less_interactive_model(
        ["less", "LESS30"], f, keys=keysq, ttygeo=(19, 3))
    expect(r, rc=mrc, out=mout, err=merr, what="less ttygeo small")
    # -N changes labels, max content width cols-1-5, status; rows10 cols30
    keysq2 = b"q"
    r = g.run("less", ["less", "-N", "LESS30"], files=f, in_fds={0: keysq2},
              ttygeo={1: (30, 10)}, read_chunk={0: 1})
    mrc, mout, merr = less_interactive_model(
        ["less", "-N", "LESS30"], f, keys=keysq2, ttygeo=(30, 10))
    expect(r, rc=mrc, out=mout, err=merr, what="less -N interactive")
    # rows 4 (min envelope), cols 20 (min envelope): page=3, wrap/truncate
    longdata = b"0123456789" * 8 + b"\nsecond\nthird\nfourth\nfifth\n"
    f2 = {"LONG": longdata}
    r = g.run("less", ["less", "LONG"], files=f2, in_fds={0: keyq},
              ttygeo={1: (20, 4)}, read_chunk={0: 1})
    mrc, mout, merr = less_interactive_model(
        ["less", "LONG"], f2, keys=keyq, ttygeo=(20, 4))
    expect(r, rc=mrc, out=mout, err=merr, what="less min geometry")
    # -e at EOF: space exits immediately (one key read), q not consumed
    keys_espace = b" q"
    r = g.run("less", ["less", "-e", "MIX"], files=f,
              in_fds={0: keys_espace}, read_chunk={0: 1}, log_io=True)
    mrc, mout, merr = less_interactive_model(
        ["less", "-e", "MIX"], f, keys=keys_espace)
    expect(r, rc=mrc, out=mout, err=merr, what="less -e space")
    reads_e = [e for e in r.events if e.startswith("read fd=0 ")]
    # without -e, space at EOF loops (redraw suppressed), then q is read
    r2 = g.run("less", ["less", "MIX"], files=f,
               in_fds={0: keys_espace}, read_chunk={0: 1}, log_io=True)
    reads_noe = [e for e in r2.events if e.startswith("read fd=0 ")]
    expect(r2, rc=0, out=mout, err=b"", what="less space at EOF")
    check(len(reads_e) == 1, "less -e should stop after 1 key read: %r" %
          reads_e)
    check(len(reads_noe) == 2, "less without -e should read q too: %r" %
          reads_noe)
    # search /pattern found, n repeat, missing pattern message, bad regex
    # make enough lines that search moves top and all rows change (full repaint)
    searchdata = (b"head0\n" + b"pad\n" * 25 + b"needle here\n" +
                  b"tail\n" * 5 + b"needle two\n")
    f3 = {"S": searchdata}
    keysS = b"/needle\rn/q\r/[x\rq"
    r = g.run("less", ["less", "S"], files=f3, in_fds={0: keysS},
              ttygeo={1: (30, 10)}, read_chunk={0: 1})
    mrc, mout, merr = less_interactive_model(
        ["less", "S"], f3, keys=keysS, ttygeo=(30, 10))
    expect(r, rc=mrc, out=mout, err=merr, what="less search keys")
    # non-tty stdin opens /dev/tty for keys (TTY fixture), tcgetattr fails
    # harmlessly on the non-device fd, output still paged
    # actual run with TTY fixture
    r = g.run("less", ["less", "F"], files={"F": data30, "TTY": b"q"},
              in_fds={0: b""}, fdstat={0: 1}, read_chunk={3: 1},
              want_log=True)
    mrc, mout, merr = less_interactive_model(
        ["less", "F"], {"F": data30}, keys=b"q", ttyfd_is_0=False,
        devtty=b"q")
    expect(r, rc=mrc, out=mout, err=merr, what="less /dev/tty keys")
    check("open name=TTY" in r.log, "less did not open /dev/tty:\n%s" % r.log)
    # no /dev/tty: open fails, falls back to fd0 which is stdin pipe (EOF)
    r = g.run("less", ["less", "MIX"], files=f,
              in_fds={0: b""}, fdstat={0: 1})
    mrc, mout, merr = less_interactive_model(
        ["less", "MIX"], f, keys=b"", ttyfd_is_0=False, devtty=None)
    expect(r, rc=mrc, out=mout, err=merr, what="less no tty fallback")
    # stdin pipe as data source: slurped to EOF then keys are EOF -> draw+NL
    r = g.run("less", ["less"], files={"TTY": b"q"},
              in_fds={0: b"pipe1\npipe2\n"}, fdstat={0: 1},
              read_chunk={3: 1})
    mrc, mout, merr = less_interactive_model(
        ["less"], {}, stdin=b"pipe1\npipe2\n", keys=b"q",
        ttyfd_is_0=False, devtty=b"q")
    expect(r, rc=mrc, out=mout, err=merr, what="less stdin pipe interactive")
    # open error interactive: error before tty setup, rc1, no tty logs
    r = g.run("less", ["less", "MISS"], files=f, want_log=True)
    expect(r, rc=1, out=b"",
           err=text_enc(b"less: MISS: No such file or directory\n"),
           what="less interactive missing")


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

    script = ROOT / "scripts" / "test-a2-3141-cmd-opt.py"
    harness = ROOT / HARNESS_REL
    ck(script.is_file(), "suite script tracked")
    ck(harness.is_file(), "cmdsim_a2_3141.c harness tracked")
    htext = harness.read_text(errors="replace") if harness.is_file() else ""
    for need in ("SYSCALL_PC 0xFF00", "case 2:", "case 7:", "case 9:",
                 "case 10:", "case 11:", "case 12:", "case 14:",
                 "case 15:", "case 16:", "case 0xC0:", "case 0xC1:",
                 "case 0xC4:", "case 0xC6:", "case 0xC7:", "case 0xC8:",
                 "case 0xCA:", "case 0xCB:", "case 0xCC:", "case 0xCD:",
                 "case 0xCE:", "case 0xCF:", "case 0xD0:", "case 0xD1:",
                 "--in-fd", "--ttygeo", "--ttygeo-fail", "--fdstat",
                 "--read-chunk", "--write-chunk", "--log-io",
                 "cmdsim_a2_3141"):
        ck(need in htext, "harness shim marker %r" % need)
    tracked = [
        "apps/maux/less.c", "apps/maux/cli_help.h", "apps/maux/tui_diff.h",
        "sdk/maux/common/getopt.c", "sdk/maux/llvm-mos/rw.c",
        "sdk/maux/common/osmaperrno.c", "sdk/maux/common/strerror.c",
        "third_party/patches/maux/0024-phase4b-cseg-wiring-setattr-rename-p13-cutover.patch",
    ]
    for rel in tracked:
        ck((ROOT / rel).is_file(), "tracked source %s" % rel)
    src = script.read_text(errors="replace") if script.is_file() else ""
    for marker in ("maux-direct-workstation.hdv", "a2minix", "EXPECTED =",
                   "ABSENT = (\"pg\",)", "cardless_check", "cat_model",
                   "less_nonconsole_model", "less_interactive_model",
                   "more_nonconsole_model", "more_interactive_model",
                   "MORE_USAGE", "LESS_USAGE", "cmdsim_a2_3141",
                   "--read-chunk", "--ttygeo", "ttygeo_fail"):
        ck(marker in src, "suite marker %r" % marker)
    forbidden: List[str] = []
    for t in TOOLS:
        forbidden += ["shutil." + 'which("%s")' % t,
                      "shutil." + "which('%s')" % t]
    forbidden += ["host" + "-gnu"] + ["/usr/bin/" + t for t in TOOLS]
    for bad in forbidden:
        ck(bad not in src, "no host-GNU mock marker %r" % bad)
    host_sh = ROOT / "scripts" / "test-host-scripts.sh"
    trunk_sh = ROOT / "scripts" / "test-trunk-ci.sh"
    hh = host_sh.read_text(errors="replace") if host_sh.is_file() else ""
    tt = trunk_sh.read_text(errors="replace") if trunk_sh.is_file() else ""
    ck("test-a2-3141-cmd-opt.py" in hh,
       "suite wired into scripts/test-host-scripts.sh")
    ck("run python3 -I -B scripts/test-a2-3141-cmd-opt.py" in tt,
       "suite wired into scripts/test-trunk-ci.sh --host-only")
    # Upstream/patched maux sources are untracked in fresh checkouts; when
    # a seeded worktree is present, verify the target sources are there.
    for tree in ("maux", "maux-patched"):
        base = ROOT / "third_party" / "src" / tree
        if not (base / "src" / "bin").is_dir():
            continue
        for rel, need in (
            ("src/bin/cat.s", "cat: cannot open"),
            ("src/bin/more.s", "usage: more [-ceisu] [-n lines]"),
            ("src/bin/morefile.s", "DECPARSE"),
            ("src/bin/moreio.s", "PCT"),
            ("src/bin/moreshow.s", "ERASEPROMPT"),
            ("src/bin/morecmd.s", "K_QUIT"),
        ):
            p = base / rel
            ck(p.is_file(), "%s source %s" % (tree, rel))
            txt = p.read_text(errors="replace") if p.is_file() else ""
            ck(need in txt, "%s source marker %r in %s" % (tree, need, rel))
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
        print("A2-3141: FAIL (%d structural failures)" % len(failures))
        return 1
    print("SUMMARY: %d structural checks passed (cardless; shipped-binary "
          "stage needs the staged card)" % len(checks))
    print("A2-3141: PASS (cardless structural stage, 0 MAME boots; stage "
          "build/disks/maux-direct-workstation.hdv to run the shipped "
          "binary suite; /bin/pg recorded absent)")
    return 0


def main(argv: Optional[Sequence[str]] = None) -> int:
    ap = argparse.ArgumentParser(
        description="A2-3141 shipped 65C02 less/more/cat option + edge-case "
                    "HOST suite")
    ap.add_argument("--card", help="workstation card HDV (default "
                    "build/disks/maux-direct-workstation.hdv)")
    ap.add_argument("--bin-dir", help="directory containing shipped "
                    "less/more/cat binaries")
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
            print("A2-3141 card: %s size=%d sha256=%s" %
                  (card, card.stat().st_size, card_sha))
        work = Path(tempfile.mkdtemp(prefix="a2-3141-"))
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
                print("A2-3141: FAIL (%d failed cases)" % len(failures))
                return 1
            print("SUMMARY: %d cases, %d shipped-binary guest runs, "
                  "0 failed, 0 MAME boots" % (len(CASES), g.runs))
            print("A2-3141: PASS (%d cases, %d guest runs, 0 MAME boots; "
                  "shipped /bin/{less,more,cat}; /bin/pg recorded absent)" %
                  (len(CASES), g.runs))
            return 0
        finally:
            if args.keep:
                print("work dir kept: %s" % work)
            else:
                shutil.rmtree(work, ignore_errors=True)
    except SetupError as e:
        print("A2-3141: SETUP ERROR: %s" % e, file=sys.stderr)
        return 2
    except Failure as e:
        print("A2-3141: FAIL: %s" % e, file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
