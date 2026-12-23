#!/usr/bin/env python3
"""A2-3204: deterministic shipped-binary option/edge coverage for
65C02 /bin/{split,csplit,fold} on maux-direct-workstation.hdv, plus an
explicit missing-binary check for /bin/fmt (not shipped on this card).

The suite extracts the actual shipped binaries from the workstation card
with build/tools/a2minix, pins size + SHA-256 provenance, compiles the
tracked $FF00 cmdsim harness (os/maux/direct/test/cmdsim_a2_3204.c), and
executes every fixture under vrEmu6502.  Stdout/stderr/exit status and
guest-created files are compared with independent source-derived Python
models and literal byte pins; no host text utility is used as an oracle.
CMDSIM_STDIN_PIPE models pipe stdin (fd0 non-tty).

Known shipped native defects/gaps are tracked in docs/BACKLOG.md ("Known
shipped command defects") and pinned as observed behavior with explicit
KNOWN DEFECT/KNOWN GAP labels in the model branches and cases; a correct
native fix must update those pins deliberately, not treat them as contract.

The cardless structural stage validates tracked wiring, compiles the cmdsim
harness and checks model pins; without a staged card it reports the
shipped-binary behavioral suite as SKIP (never PASS) and runs 0 guest
binaries and 0 MAME boots.

Usage: test-a2-3204-cmd-opt.py [--card HDV] [--bin-dir DIR]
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
HARNESS = ROOT / "os/maux/direct/test/cmdsim_a2_3204.c"
TOOLS = ("split", "csplit", "fold")
ABSENT = ("fmt",)

# Current git-host/main card pins for the shipped native 65C02 assembly tools
# (split/csplit unchanged; fold carries the A2-3352 LF/CR/CRLF line-ending fix).
# pin-ok: these exact size+SHA-256 values are shipped-binary provenance pins,
# not the behavioral oracle (the cases/models gate behavior). Re-pin procedure:
# after a reviewed guest rebuild, run `python3 -I -B
# scripts/test-a2-3204-cmd-opt.py --card <card>` on the exact card, confirm the
# provenance printout and all cases/models pass, then update the size+sha256
# entries here together with the A2 task evidence. A wrong/missing binary fails
# closed before any fixture.
PINNED = {
    "split": [(2940, "d6893beb972f4b2babde4997762d1f51f6cd020de7e8047db4b1825f68bb6e1f")],  # pin-ok: provenance pin; re-pin per header procedure
    "csplit": [(6708, "935cec273a691169457bdce81f24ac11d156127b0dc561ee2005ec6c4223914e")],  # pin-ok: provenance pin; re-pin per header procedure
    "fold": [(2388, "5ebb93ab2bdb48e072d4a57366cb6ec1763e92538d2fae323d58b32044a9f8af")],  # pin-ok: provenance pin; re-pin per header procedure
}

# Shipped native defects/gaps pinned by this suite (rows in docs/BACKLOG.md,
# "Known shipped command defects").  These are observed XFAIL-style pins, not
# the intended POSIX contract; a native fix updates the branch and case.
KNOWN_DEFECTS = (
    ("SPLIT-DASH-DROPS-NAME",
     "split - NAME drops NAME and writes xaa instead of using it as prefix"),
    ("SPLIT-COUNT-16BIT-WRAP",
     "split -l/-b counts wrap mod 65536; -b Nm and -b 64k -> 65536 via 0"),
    ("CSPLIT-NEGATIVE-OFFSET-CLAMP",
     "csplit /re/-N clamps negative offsets to 0 (same as /re/)"),
    ("CSPLIT-DASH-STDIN",
     "csplit '-' opens literal file instead of reading stdin"),
    ("SPLIT-CSPLIT-EOL-8D-ONLY",
     "split/csplit recognize only $8D (gh#21 native-only disposition)"),
)

SPLIT_USAGE = ("usage: split [-l n | -b n[k|m]] [-a suffix_length] "
               "[file [name]]\n")
CSPLIT_USAGE = ("usage: csplit [-ks] [-f prefix] [-n number] "
                "file arg...\n")
FOLD_USAGE = "usage: fold [-bs] [-w width] [file ...]\n"


class Failure(AssertionError):
    pass


class SetupError(RuntimeError):
    pass


class Result:
    def __init__(self, rc, out, err, files, wfiles, cycles):
        self.rc = rc
        self.out = out
        self.err = err
        self.files = files
        self.wfiles = wfiles
        self.cycles = cycles


def check(cond, msg):
    if not cond:
        raise Failure(msg)


def eq(what, got, want):
    if got != want:
        raise Failure("%s mismatch:\n got=%r\n want=%r" % (what, got, want))


def maux_encode(text):
    """Model maux text output (bit 7 set, LF -> $8D)."""
    if isinstance(text, str):
        text = text.encode()
    return bytes(0x8D if c == 0x0A else (c | 0x80) for c in text)


def hi_arg(text):
    """Model liba argv staging (every byte of an option/operand high-bit)."""
    return bytes(c | 0x80 for c in text.encode())


def expect_raw(res, rc, out=b"", err=b""):
    eq("exit status", res.rc, rc)
    eq("stdout raw", res.out, out)
    eq("stderr raw", res.err, err)


def expect_text(res, rc, out=b"", err=b""):
    if isinstance(out, str):
        out = maux_encode(out)
    if isinstance(err, str):
        err = maux_encode(err)
    expect_raw(res, rc, out, err)


def expect_files(res, expected, ignore=()):
    got = {k: v for k, v in res.files.items() if k not in ignore}
    eq("guest-created files", got, expected)


# ------------------------------------------------------- source models

def split_names(prefix, width, count):
    """split.s odometer: lowercase letters a..z, width digits, lazy pieces."""
    names = []
    digits = [0] * width
    for i in range(count):
        if i >= 26 ** width:
            raise ValueError("exhausted")
        names.append(prefix + "".join(chr(ord("a") + d) for d in digits))
        j = width - 1
        carry = True
        while j >= 0 and carry:
            if digits[j] == 25:
                digits[j] = 0
                j -= 1
            else:
                digits[j] += 1
                carry = False
    return names


def split_line_pieces(data, lines_per_piece):
    """split.s -l: count ONLY $8D (LF/CR are payload); lazy open; empty
    source still creates one empty piece; exact boundary adds no empty tail.
    The 16-bit down-counter treats a parsed count of 0 as 65536 and wraps
    counts >65535 modulo 65536 (KNOWN DEFECT SPLIT-COUNT-16BIT-WRAP,
    docs/BACKLOG.md). EOL-01 follow-up: this records the current native
    split $8D-only contract (KNOWN GAP SPLIT-CSPLIT-EOL-8D-ONLY,
    docs/BACKLOG.md); whether LF/CR/CRLF should become line ends is an open
    follow-up under gh#21's native-only disposition (patch the asm tool
    directly, matching A2-3352 for fold, if approved)."""
    unit = (lines_per_piece & 0xFFFF) or 0x10000
    pieces = []
    cur = bytearray()
    opened = False
    lines = 0
    for b in data:
        if not opened:
            opened = True
            lines = 0
            cur = bytearray()
        cur.append(b)
        if b == 0x8D:
            lines += 1
            if lines >= unit:
                pieces.append(bytes(cur))
                opened = False
    if opened:
        pieces.append(bytes(cur))
    if not pieces:
        pieces.append(b"")
    return pieces


def split_byte_pieces(data, chunk):
    """split.s -b: byte chunks via the 16-bit down-counter (a parsed chunk
    of 0 acts as 65536; >65535 wraps mod 65536 -- KNOWN DEFECT
    SPLIT-COUNT-16BIT-WRAP, docs/BACKLOG.md); lazy open, empty source -> one
    empty piece."""
    unit = (chunk & 0xFFFF) or 0x10000
    if not data:
        return [b""]
    return [data[i:i + unit] for i in range(0, len(data), unit)]


def split_model(args, stdin=b"", files=None):
    """Source-derived model of native split.s.

    Returns (rc, out, err, created_files, stdout_text) where created_files
    maps lowercase ProDOS basenames to bytes only for pieces actually
    created before any error.
    """
    files = files or {}
    opts = []
    operands = []
    i = 0
    while i < len(args):
        w = args[i]
        if w == "--":
            operands.extend(args[i + 1:])
            i = len(args)
            break
        if not w.startswith("-") or w == "-":
            operands.extend(args[i:])
            break
        j = 1
        if j >= len(w):
            operands.extend(args[i:])
            break
        while j < len(w):
            letter = w[j]
            if letter not in ("l", "b", "a"):
                return 2, b"", maux_encode(SPLIT_USAGE), {}, ""
            if j + 1 < len(w):
                arg = w[j + 1:]
                j = len(w)
            else:
                if i + 1 >= len(args):
                    return 2, b"", maux_encode(SPLIT_USAGE), {}, ""
                i += 1
                arg = args[i]
                j = len(w)
            opts.append((letter, arg))
        i += 1
    if len(operands) > 2:
        return 2, b"", maux_encode(SPLIT_USAGE), {}, ""

    mode = "lines"
    num = 1000
    slen = 2

    def digits(s):
        return bool(s) and all("0" <= c <= "9" for c in s)

    for letter, arg in opts:
        if letter == "l":
            if not digits(arg):
                return 2, b"", maux_encode(SPLIT_USAGE), {}, ""
            # 16-bit accumulator wrap; 0 is treated as 65536 by the
            # down-counter (KNOWN DEFECT SPLIT-COUNT-16BIT-WRAP,
            # docs/BACKLOG.md).
            num = int(arg, 10) & 0xFFFF
            mode = "lines"
        elif letter == "b":
            if not digits(arg[0] if arg else ""):
                return 2, b"", maux_encode(SPLIT_USAGE), {}, ""
            k = 1
            while k < len(arg) and "0" <= arg[k] <= "9":
                k += 1
            base = int(arg[:k], 10)
            rest = arg[k:]
            # KNOWN DEFECT (SPLIT-COUNT-16BIT-WRAP, docs/BACKLOG.md): the
            # 16-bit accumulator wraps -l/-b counts mod 65536; SHL10 for
            # k/m is a 16-bit shift (split.s header documents m), so k=64
            # wraps to 0 (down-counter -> 65536, correct by coincidence)
            # and every m suffix wraps to 0 (down-counter -> 65536 bytes,
            # never 1 MiB).
            if rest == "":
                num = base & 0xFFFF
            elif rest in ("k", "K"):
                num = (base << 10) & 0xFFFF
            elif rest in ("m", "M"):
                num = ((base << 10) & 0xFFFF)
                num = (num << 10) & 0xFFFF
            else:
                return 2, b"", maux_encode(SPLIT_USAGE), {}, ""
            mode = "bytes"
        else:  # a
            if not digits(arg):
                return 2, b"", maux_encode(SPLIT_USAGE), {}, ""
            v = int(arg, 10)
            if v == 0 or v > 255:
                return 2, b"", maux_encode(SPLIT_USAGE), {}, ""
            slen = v

    use_stdin = True
    src_data = stdin
    prefix = "x"
    if operands:
        if operands[0] != "-":
            use_stdin = False
            name = operands[0]
            if name not in files:
                return 1, b"", maux_encode("split: cannot open input file\n"), {}, ""
            src_data = files[name]
            if len(operands) == 2:
                prefix = operands[1]
        else:
            # KNOWN DEFECT (SPLIT-DASH-DROPS-NAME, docs/BACKLOG.md): POSIX
            # `split [opts] - NAME` reads stdin AND uses NAME as prefix;
            # shipped split.s jumps to :nosrc on "-" before fetching the
            # NAME operand, so the model intentionally reproduces xaa/xab.
            pass
    base_prefix = prefix.rsplit("/", 1)[-1]
    if len(base_prefix) + slen > 15:
        return 1, b"", maux_encode(
            "split: prefix+suffix exceeds 15 characters\n"), {}, ""
    if mode == "lines":
        pieces = split_line_pieces(src_data, num)
    else:
        pieces = split_byte_pieces(src_data, num)
    names = split_names(prefix.rsplit("/", 1)[-1], slen, len(pieces)) \
        if len(pieces) <= 26 ** slen else \
        split_names(prefix.rsplit("/", 1)[-1], slen, 26 ** slen)
    created = {}
    out_pieces = pieces[:len(names)]
    for nm, data in zip(names, out_pieces):
        created[nm] = data
    if len(pieces) > 26 ** slen:
        return 1, b"", maux_encode(
            "split: output file suffixes exhausted\n"), created, ""
    return 0, b"", b"", created, ""


def csplit_lines(data):
    """csplit.s GETSLN: records split ONLY on $8D, max 255 payload bytes
    with a forced non-CR break; CR/LF are payload; final unterminated line
    is kept without a CR.  Returns [(payload, had_cr), ...].
    EOL-01 follow-up: current native csplit $8D-only contract is pinned
    here (KNOWN GAP SPLIT-CSPLIT-EOL-8D-ONLY, docs/BACKLOG.md); LF/CR/CRLF
    acceptance is an open follow-up under gh#21's native-only disposition
    (harden the native asm tool directly if approved)."""
    lines = []
    i = 0
    n = len(data)
    while i < n:
        j = i
        while j < n and j - i < 255 and data[j] != 0x8D:
            j += 1
        if j - i == 255:
            lines.append((data[i:j], False))
            i = j
        elif j < n and data[j] == 0x8D:
            lines.append((data[i:j], True))
            i = j + 1
        else:
            lines.append((data[i:j], False))
            i = j
    return lines


def bre_match(line, pat):
    """Thompson-subset BRE oracle for the exercised tokens: literals,
    '.', '^'/'$' anchors, and positive character classes [abc]/[a-z].
    Patterns are high-bit maux text (from argv); lines are raw payload.
    Pattern syntax bytes are high-bit too ($DE '^', $A4 '$', $AE '.',
    $DB '[' / $DD ']', $AD '-'), while literal bytes stay high-bit."""
    HAT, DOL, DOT = 0xDE, 0xA4, 0xAE
    LBR, RBR, DASH = 0xDB, 0xDD, 0xAD
    if pat[:1] == bytes([HAT]):
        anchor_start = True
        pat = pat[1:]
    else:
        anchor_start = False
    anchor_end = False
    if pat[-1:] == bytes([DOL]):
        anchor_end = True
        pat = pat[:-1]
    toks = []
    i = 0
    while i < len(pat):
        c = pat[i:i + 1]
        if c == bytes([LBR]):
            k = pat.find(bytes([RBR]), i + 1)
            if k < 0:
                toks.append(("lit", c))
                i += 1
                continue
            body = pat[i + 1:k]
            neg = body[:1] == bytes([HAT])
            if neg:
                body = body[1:]
            chars = set()
            x = 0
            while x < len(body):
                if x + 2 < len(body) and body[x + 1:x + 2] == bytes([DASH]):
                    for v in range(body[x], body[x + 2] + 1):
                        chars.add(v)
                    x += 3
                else:
                    chars.add(body[x])
                    x += 1
            toks.append(("class", (neg, chars)))
            i = k + 1
        elif c == bytes([DOT]):
            toks.append(("dot", None))
            i += 1
        else:
            toks.append(("lit", c))
            i += 1

    def match_at(ti, pos):
        if ti == len(toks):
            return (not anchor_end) or pos == len(line)
        kind, val = toks[ti]
        if kind == "dot":
            return pos < len(line) and match_at(ti + 1, pos + 1)
        if kind == "class":
            neg, chars = val
            if pos >= len(line):
                return False
            ok = line[pos] in chars
            if neg:
                ok = not ok
            return ok and match_at(ti + 1, pos + 1)
        return pos < len(line) and line[pos:pos + 1] == val \
            and match_at(ti + 1, pos + 1)

    starts = [0] if anchor_start else range(0, len(line) + 1)
    for s in starts:
        if match_at(0, s):
            return True
    return False


def csplit_model(args, stdin=b"", files=None):
    """Source-derived model of native csplit.s (including FMTNUM names,
    byte-count stdout, -k cleanup, and regex/offset semantics)."""
    files = files or {}
    wantk = False
    wants = False
    prefix = "xx"
    ndig = 2
    operands = []
    i = 0
    while i < len(args):
        w = args[i]
        if w == "--":
            operands.extend(args[i + 1:])
            break
        if not w.startswith("-") or w == "-":
            operands.extend(args[i:])
            break
        j = 1
        while j < len(w):
            letter = w[j]
            if letter in ("k", "s"):
                if letter == "k":
                    wantk = True
                else:
                    wants = True
                j += 1
                continue
            if letter in ("f", "n"):
                if j + 1 < len(w):
                    arg = w[j + 1:]
                    j = len(w)
                else:
                    if i + 1 >= len(args):
                        return 2, b"", maux_encode(CSPLIT_USAGE), {}, ""
                    i += 1
                    arg = args[i]
                    j = len(w)
                if letter == "f":
                    prefix = arg
                else:
                    if not arg or not all("0" <= c <= "9" for c in arg):
                        return 2, b"", maux_encode(CSPLIT_USAGE), {}, ""
                    v = int(arg, 10)
                    if v < 1 or v > 9:
                        return 2, b"", maux_encode(CSPLIT_USAGE), {}, ""
                    ndig = v
                continue
            return 2, b"", maux_encode(CSPLIT_USAGE), {}, ""
        i += 1
    if len(operands) < 2:
        return 2, b"", maux_encode(CSPLIT_USAGE), {}, ""
    src_name = operands[0]
    if src_name not in files:
        # KNOWN GAP (CSPLIT-DASH-STDIN, docs/BACKLOG.md): POSIX reads
        # stdin for the "-" file operand; shipped csplit.s has no "-"
        # special case and tries to open a literal "-" file (missing ->
        # rc 1). Pinned to the shipped binary until a native fix lands.
        return 1, b"", maux_encode("csplit: cannot open input file\n"), {}, ""
    base_prefix = prefix.rsplit("/", 1)[-1]
    if len(base_prefix) + ndig > 15:
        return 1, b"", maux_encode(
            "csplit: prefix+digits exceeds 15 characters\n"), {}, ""

    lines = csplit_lines(files[src_name])
    state = {"cur": None, "sha": False, "lineno": 0, "next": 0}
    if lines:
        state["cur"] = lines[0]
        state["sha"] = True
        state["lineno"] = 1
        state["next"] = 1

    def get_next():
        if state["next"] < len(lines):
            state["cur"] = lines[state["next"]]
            state["next"] += 1
            state["lineno"] += 1
            state["sha"] = True
        else:
            state["cur"] = None
            state["sha"] = False

    created = {}
    stdout = []
    pieceidx = 0
    curopen = False
    curbytes = bytearray()

    def piece_name(idx):
        return base_prefix + str(idx).zfill(ndig)[-ndig:]

    def open_piece():
        nonlocal curopen, curbytes
        nm = piece_name(pieceidx)
        created[nm] = b""
        curbytes = bytearray()
        curopen = True

    def close_piece():
        nonlocal curopen, pieceidx
        nm = piece_name(pieceidx)
        created[nm] = bytes(curbytes)
        curopen = False
        pieceidx += 1
        if not wants:
            stdout.append(maux_encode(str(len(created[nm])) + "\n"))

    def write_line():
        nonlocal curbytes
        payload, hadcr = state["cur"]
        curbytes.extend(payload)
        if hadcr:
            curbytes.append(0x8D)

    def fail(msg):
        nonlocal curopen
        if curopen:
            created[piece_name(pieceidx)] = bytes(curbytes)
            curopen = False
            delcnt = pieceidx + 1
        else:
            delcnt = pieceidx
        if not wantk:
            for k in range(delcnt):
                created.pop(piece_name(k), None)
        return 1, b"".join(stdout), maux_encode(msg), created, ""

    def parse_num(arg):
        if not arg or not ("0" <= arg[0] <= "9"):
            return None
        k = 0
        while k < len(arg) and "0" <= arg[k] <= "9":
            k += 1
        if k != len(arg):
            return None
        return int(arg, 10) & 0xFFFF

    havelast = False
    last = ("", False, 0)

    def run_seg(skipmode, pat, off, repmode):
        nonlocal curbytes
        if not skipmode:
            open_piece()
        if repmode:
            if not skipmode:
                write_line()
            get_next()
        while True:
            if not state["sha"]:
                return fail("csplit: no match\n")
            payload = state["cur"][0]
            if bre_match(payload, pat):
                if off == 0:
                    break
                if not skipmode:
                    write_line()
                get_next()
                rem = off - 1
                while rem > 0:
                    if not state["sha"]:
                        break
                    if not skipmode:
                        write_line()
                    get_next()
                    rem -= 1
                break
            if not skipmode:
                write_line()
            get_next()
        if not skipmode:
            close_piece()
        return None

    for arg in operands[1:]:
        if arg and "0" <= arg[0] <= "9":
            target = parse_num(arg)
            if target is None:
                return 2, b"", maux_encode(CSPLIT_USAGE), {}, ""
            if target < state["lineno"]:
                return fail("csplit: line number out of range\n")
            open_piece()
            while state["lineno"] < target:
                if not state["sha"]:
                    return fail("csplit: line number out of range\n")
                write_line()
                get_next()
            close_piece()
            havelast = False
        elif arg.startswith("/") or arg.startswith("%"):
            delim = arg[0]
            k = arg.find(delim, 1)
            if k < 0:
                return 2, b"", maux_encode(CSPLIT_USAGE), {}, ""
            pat_hi = hi_arg(arg[1:k])
            tail = arg[k + 1:]
            off = 0
            if tail:
                if tail[0] in "+-":
                    sign = tail[0]
                    digits_part = tail[1:]
                else:
                    sign = ""
                    digits_part = tail
                if not digits_part or not all("0" <= c <= "9"
                                              for c in digits_part):
                    return 2, b"", maux_encode(CSPLIT_USAGE), {}, ""
                off = int(digits_part, 10) & 0xFFFF
                if sign == "-":
                    # KNOWN DEFECT (CSPLIT-NEGATIVE-OFFSET-CLAMP,
                    # docs/BACKLOG.md): POSIX /re/-N splits N lines before
                    # the match; shipped csplit.s accepts the sign but
                    # clamps a negative offset to 0, identical to /re/.
                    off = 0
            skipmode = delim == "%"
            last = (pat_hi, skipmode, off)
            havelast = True
            rc = run_seg(skipmode, pat_hi, off, False)
            if rc is not None:
                return rc
        elif arg.startswith("{"):
            if not havelast or not arg.endswith("}") \
                    or len(arg) < 3 \
                    or not all("0" <= c <= "9" for c in arg[1:-1]):
                return 2, b"", maux_encode(CSPLIT_USAGE), {}, ""
            n = int(arg[1:-1], 10) & 0xFFFF
            for _ in range(n):
                pat_hi, skipmode, off = last
                rc = run_seg(skipmode, pat_hi, off, True)
                if rc is not None:
                    return rc
        else:
            return 2, b"", maux_encode(CSPLIT_USAGE), {}, ""

    if state["sha"]:
        open_piece()
        while state["sha"]:
            write_line()
            get_next()
        close_piece()
    return 0, b"".join(stdout), b"", created, ""


def fold_model(args, stdin=b"", files=None):
    """Source-derived model of native fold.s with A2-3352 line handling:
    CR, LF or a CRLF pair (either high bit) ends a line and emits $8D;
    forced breaks emit $8D; tabs/backspaces/blanks match either case via
    byte|0x80; -b counts raw bytes; content bytes pass through unchanged."""
    files = files or {}
    want_b = False
    want_s = False
    width = 80
    operands = []
    i = 0
    while i < len(args):
        w = args[i]
        if w == "--":
            operands.extend(args[i + 1:])
            break
        if not w.startswith("-") or w == "-":
            operands.extend(args[i:])
            break
        j = 1
        while j < len(w):
            letter = w[j]
            if letter in ("b", "s"):
                if letter == "b":
                    want_b = True
                else:
                    want_s = True
                j += 1
                continue
            if letter == "w":
                if j + 1 < len(w):
                    arg = w[j + 1:]
                    j = len(w)
                else:
                    if i + 1 >= len(args):
                        return 2, b"", maux_encode(FOLD_USAGE), {}, ""
                    i += 1
                    arg = args[i]
                    j = len(w)
                if not arg or not all("0" <= c <= "9" for c in arg):
                    return 2, b"", maux_encode(FOLD_USAGE), {}, ""
                v = int(arg, 10)
                if v < 1 or v > 120:
                    return 2, b"", maux_encode(FOLD_USAGE), {}, ""
                width = v
                continue
            return 2, b"", maux_encode(FOLD_USAGE), {}, ""
        i += 1

    out = bytearray()
    err = bytearray()
    rc = 0

    def fold_data(data):
        def col_delta(b, cur):
            if want_b:
                return cur + 1
            c = b | 0x80
            if c == 0x89:
                return (cur & 0xF8) + 8
            if c == 0x88:
                return cur - 1 if cur > 0 else 0
            return cur + 1

        def fold_line(line):
            row = bytearray()
            pieces = bytearray()
            col = 0

            def flushrow():
                nonlocal col
                if want_s:
                    pos = -1
                    for k, b in enumerate(row):
                        if (b | 0x80) in (0xA0, 0x89):
                            pos = k
                    if pos >= 0:
                        pieces.extend(row[:pos + 1])
                        pieces.append(0x8D)
                        rest = bytes(row[pos + 1:])
                        row[:] = rest
                        col = 0
                        for b in rest:
                            col = col_delta(b, col)
                        return
                pieces.extend(row)
                pieces.append(0x8D)
                row.clear()
                col = 0

            for b in line:
                hi = b | 0x80
                while True:
                    if not want_b and hi == 0x88:
                        row.append(b)
                        if col > 0:
                            col -= 1
                        break
                    if want_b:
                        newcol = col + 1
                    elif hi == 0x89:
                        newcol = (col & 0xF8) + 8
                    else:
                        newcol = col + 1
                    if newcol <= width or col == 0:
                        row.append(b)
                        col = newcol
                        break
                    flushrow()
            pieces.extend(row)
            return bytes(pieces)

        start = 0
        i = 0
        n = len(data)
        while i < n:
            c = data[i] & 0x7F
            if c not in (0x0D, 0x0A):
                i += 1
                continue
            end = i + 1
            if c == 0x0D and end < n and (data[end] & 0x7F) == 0x0A:
                end += 1
            out.extend(fold_line(data[start:i]))
            out.append(0x8D)
            start = i = end
        if start < n:
            out.extend(fold_line(data[start:]))

    if not operands:
        fold_data(stdin)
    else:
        for name in operands:
            if name not in files:
                err.extend(maux_encode("fold: cannot open " + name + "\n"))
                rc = 1
                continue
            fold_data(files[name])
    return rc, bytes(out), bytes(err), {}, ""


class Guest:
    def __init__(self, bins, harness, work):
        self.bins = bins
        self.harness = harness
        self.work = work
        self.runs = 0

    def run(self, tool, args, stdin=b"", files=None, wfiles=None,
            dirs=(), dump=True, pipe=True, maxcycles=250000000):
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
        for name in dirs:
            cmd += ["--dir", name]
        dumpdir = None
        if dump:
            dumpdir = d / "dump"
            dumpdir.mkdir()
            cmd += ["--dumpdir", str(dumpdir)]
        env = dict(os.environ)
        env.pop("CMDSIM_STDIN_PIPE", None)
        env.pop("CMDSIM_TRACE", None)
        if pipe:
            env["CMDSIM_STDIN_PIPE"] = "1"
        r = subprocess.run(cmd, capture_output=True, timeout=60, env=env)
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
        files_out = {}
        if dumpdir is not None:
            for p in sorted(dumpdir.iterdir()):
                if p.is_file():
                    files_out[p.name] = p.read_bytes()
        return Result(r.returncode, out, err, files_out, wout, cycles)


CASES = []


def case(name, tool):
    def deco(fn):
        CASES.append((name, tool, fn))
        return fn
    return deco


# ------------------------------------------------------------------ cases

@case("shipped /bin/{split,csplit,fold} provenance + explicit fmt absent",
      "all")
def _(g):
    for t in TOOLS:
        p = g.bins[t]
        check(p.is_file(), "missing extracted /bin/%s" % t)
        raw = p.read_bytes()
        sha = hashlib.sha256(raw).hexdigest()
        check(any(len(raw) == n and sha == h for n, h in PINNED[t]),
              "/bin/%s provenance mismatch: size=%d sha256=%s" %
              (t, len(raw), sha))
        print("  provenance /bin/%-6s size=%-5d sha256=%s" %
              (t, len(raw), sha))
    for t in ABSENT:
        check(t not in g.bins,
              "/bin/%s unexpectedly present; explicit missing-binary "
              "contract must be updated" % t)
        print("  absent /bin/%-6s explicit missing-binary check PASS" % t)


@case("split: usage/invalid options/operand and -- handling", "split")
def _(g):
    for args in (["-x", "f"], ["-l"], ["-l", "abc", "f"],
                 ["-l", "2x", "f"], ["-b", "2x", "f"],
                 ["-b", "2kk", "f"], ["-a", "0", "f"],
                 ["-a", "2x", "f"], ["f", "p", "extra"],
                 ["-a"]):
        expect_text(g.run("split", args, files={"f": b"a"}), 2,
                    b"", SPLIT_USAGE)
    r = g.run("split", ["nope"])
    expect_text(r, 1, b"", "split: cannot open input file\n")
    expect_files(r, {})
    r = g.run("split", ["-a", "2", "f", "abcdefghijklmn"],
              files={"f": b"a"})
    expect_text(r, 1, b"",
                "split: prefix+suffix exceeds 15 characters\n")
    expect_files(r, {}, ignore=("f",))
    expect_text(g.run("split", ["--", "f"], files={"f": b"a\x8d"}),
                0, b"")
    expect_text(g.run("split", ["-l", "1", "f"], files={"f": b"a\x8d"}),
                0, b"")


@case("split: line/byte modes, prefix/odometer and boundary naming",
      "split")
def _(g):
    r = g.run("split", ["f"], files={"f": b"a\x8db\x8dc\x8d"})
    expect_text(r, 0, b"")
    want = {
        "xaa": b"a\x8db\x8dc\x8d",
    }
    # default 1000 lines: one piece, no tail piece
    expect_files(r, want, ignore=("f",))
    r = g.run("split", ["-l", "2", "f"], files={"f": b"a\x8db\x8dc\x8d"})
    expect_text(r, 0, b"")
    expect_files(r, {"xaa": b"a\x8db\x8d", "xab": b"c\x8d"},
                 ignore=("f",))
    r = g.run("split", ["-l", "2", "f", "one"],
              files={"f": b"a\x8db\x8dc\x8d"})
    expect_text(r, 0, b"")
    expect_files(r, {"oneaa": b"a\x8db\x8d", "oneab": b"c\x8d"},
                 ignore=("f",))
    r = g.run("split", ["-l", "1", "f"], files={"f": b"a\x8db\x8d"})
    expect_files(r, {"xaa": b"a\x8d", "xab": b"b\x8d"},
                 ignore=("f",))
    r = g.run("split", ["-l", "1", "f", "abcdefghijklm"],
              files={"f": b"a\x8d"})
    expect_text(r, 0, b"")
    expect_files(r, {"abcdefghijklmaa": b"a\x8d"}, ignore=("f",))
    r = g.run("split", ["-l", "1", "f", "/mnt/MAUX/O/p"],
              files={"f": b"a\x8db\x8d"})
    expect_files(r, {"paa": b"a\x8d", "pab": b"b\x8d"}, ignore=("f",))
    # -a 1: 26 pieces accepted, 27th fails exhausted after 26 writes
    data26 = b"\x8d".join(bytes([0xE1 + (i % 26)]) for i in range(26)) + b"\x8d"
    data27 = data26 + b"a\x8d"
    for n, data, rc, err in (
            (26, data26, 0, b""),
            (27, data27, 1,
             maux_encode("split: output file suffixes exhausted\n"))):
        r = g.run("split", ["-a", "1", "-l", "1", "f"], files={"f": data})
        expect_text(r, rc, b"", err)
        exp = {("x" + chr(ord("a") + i)): bytes([0xE1 + (i % 26)]) + b"\x8d"
               for i in range(min(n, 26))}
        expect_files(r, exp, ignore=("f",))


@case("split: LF/CR/CRLF/mixed/high-bit line endings + empty/unterminated",
      "split")
def _(g):
    # Pins the current native split contract (KNOWN GAP
    # SPLIT-CSPLIT-EOL-8D-ONLY, docs/BACKLOG.md: LF/CR/CRLF are payload;
    # only $8D splits). EOL-01 follow-up: LF/CR/CRLF acceptance is undecided;
    # gh#21 kept the native tool and directed any hardening to the asm.
    cases = [
        ("LF", b"a\nb\nc\n", ["-l", "1", "f"],
         [b"a\nb\nc\n"]),
        ("CR", b"a\rb\rc\r", ["-l", "1", "f"],
         [b"a\rb\rc\r"]),
        ("CRLF", b"a\r\nb\r\n", ["-l", "1", "f"],
         [b"a\r\nb\r\n"]),
        ("mixed", b"a\r\nb\x8dc\nd\x8de", ["-l", "2", "f"],
         [b"a\r\nb\x8dc\nd\x8d", b"e"]),
        ("8D-high", b"\xe1\x8d\xe2\x8d", ["-l", "1", "f"],
         [b"\xe1\x8d", b"\xe2\x8d"]),
        ("empty", b"", ["-l", "2", "f"],
         [b""]),
        ("unterm", b"a\x8db", ["-l", "2", "f"],
         [b"a\x8db"]),
        ("exact-boundary", b"a\x8db\x8d", ["-l", "2", "f"],
         [b"a\x8db\x8d"]),
    ]
    for label, data, args, pieces in cases:
        r = g.run("split", args, files={"f": data})
        expect_text(r, 0, b"")
        names = split_names("x", 2, len(pieces))
        exp = {nm: p for nm, p in zip(names, pieces)}
        expect_files(r, exp, ignore=("f",))
        mrc, mout, merr, mfiles, _ = split_model(args, files={"f": data})
        eq("split model rc %s" % label, mrc, 0)
        eq("split model files %s" % label, mfiles, exp)
        print("  matrix split %-14s pieces=%d" % (label, len(pieces)))


@case("split: byte chunks/truncation/boundaries/stdin/pipe", "split")
def _(g):
    r = g.run("split", ["-b", "3", "f"], files={"f": b"abcdefgh"})
    expect_text(r, 0, b"")
    expect_files(r, {"xaa": b"abc", "xab": b"def", "xac": b"gh"},
                 ignore=("f",))
    r = g.run("split", ["-b", "3", "f"], files={"f": b"abcdef"})
    expect_files(r, {"xaa": b"abc", "xab": b"def"}, ignore=("f",))
    r = g.run("split", ["-b", "2k", "f"], files={"f": b"a" * 2049})
    expect_text(r, 0, b"")
    expect_files(r, {"xaa": b"a" * 2048, "xab": b"a"},
                 ignore=("f",))
    r = g.run("split", ["-b", "2K", "f"], files={"f": b"b" * 1025})
    expect_files(r, {"xaa": b"b" * 1025}, ignore=("f",))
    # existing output is truncated by CREAT/OPEN/SET_EOF
    r = g.run("split", ["-b", "2", "f"], files={"f": b"abcd"},
              wfiles={"xaa": b"OLD-LONG-CONTENT"})
    expect_text(r, 0, b"")
    eq("xaa existing truncated", r.wfiles["xaa"], b"ab")
    r = g.run("split", ["-b", "1", "f"], files={"f": b"abc"},
              wfiles={"xab": b"OLD"})
    eq("xab truncated/overwritten", r.wfiles["xab"], b"b")
    eq("f input unchanged", r.files["f"], b"abc")
    for pipe in (False, True):
        r = g.run("split", ["-l", "1"], stdin=b"a\nb\n", pipe=pipe)
        expect_text(r, 0, b"")
        expect_files(r, {"xaa": b"a\nb\n"})
    r = g.run("split", ["-l", "1", "-"], stdin=b"a\x8db\x8d",
              pipe=True)
    expect_files(r, {"xaa": b"a\x8d", "xab": b"b\x8d"})
    # KNOWN DEFECT (SPLIT-DASH-DROPS-NAME, docs/BACKLOG.md): POSIX
    # `split -l 1 - ignored` must read stdin AND use NAME as the prefix
    # (ignoredaa); shipped split.s jumps to :nosrc on "-" and drops NAME,
    # writing xaa. Pinned observed behavior so a native fix updates this
    # case deliberately (the gate must not present xaa as the contract).
    r = g.run("split", ["-l", "1", "-", "ignored"], stdin=b"a\x8d")
    expect_text(r, 0, b"", b"")
    expect_files(r, {"xaa": b"a\x8d"})
    # output creation refused if prefix name is a directory
    r = g.run("split", ["-b", "2", "f"], files={"f": b"abcd"},
              dirs=("xaa",))
    expect_text(r, 1, b"", "split: cannot create output file\n")
    for args, data, exp in (
            (["-b", "3", "f"], b"abcdefgh",
             {"xaa": b"abc", "xab": b"def", "xac": b"gh"}),
            (["-b", "2k", "f"], b"a" * 2049,
             {"xaa": b"a" * 2048, "xab": b"a"}),
            (["-b", "2", "f"], b"abcd", {"xaa": b"ab", "xab": b"cd"})):
        mrc, mout, merr, mfiles, _ = split_model(args, files={"f": data})
        eq("split model rc %r" % (args,), mrc, 0)
        eq("split model out %r" % (args,), mout, b"")
        eq("split model err %r" % (args,), merr, b"")
        eq("split model files %r" % (args,), mfiles, exp)
    print("  split stdin/pipe equivalence + 2k/chunk/truncation pins + model PASS")


@case("split: -b 64k/1m and -l 65536/65537 16-bit count pins", "split")
def _(g):
    # 16-bit accumulator/down-counter contract (KNOWN DEFECT
    # SPLIT-COUNT-16BIT-WRAP, docs/BACKLOG.md):
    #  - -b 64k parses to 0 mod 65536 but the down-counter yields 65536,
    #    matching POSIX 64 KiB pieces on >64 KiB input (correct outcome).
    data70k = b"a" * 70000
    want70k = {"xaa": b"a" * 65536, "xab": b"a" * 4464}
    r = g.run("split", ["-b", "64k", "f"], files={"f": data70k})
    expect_text(r, 0, b"")
    expect_files(r, want70k, ignore=("f",))
    mrc, mout, merr, mfiles, _ = split_model(
        ["-b", "64k", "f"], files={"f": data70k})
    eq("split model -b 64k rc", mrc, 0)
    eq("split model -b 64k out", (mout, merr), (b"", b""))
    eq("split model -b 64k file lengths",
       {k: len(v) for k, v in mfiles.items()},
       {"xaa": 65536, "xab": 4464})
    # KNOWN DEFECT (SPLIT-COUNT-16BIT-WRAP): -b 1m should be 1,048,576-byte
    # pieces (one 70000-byte piece here) but two 16-bit SHL10 shifts wrap
    # to 0 and the down-counter emits 65536 + 4464. Pinned observed output.
    r = g.run("split", ["-b", "1m", "f"], files={"f": data70k})
    expect_text(r, 0, b"")
    expect_files(r, want70k, ignore=("f",))
    mrc, mout, merr, mfiles, _ = split_model(
        ["-b", "1m", "f"], files={"f": data70k})
    eq("split model -b 1m rc", mrc, 0)
    eq("split model -b 1m out", (mout, merr), (b"", b""))
    eq("split model -b 1m file lengths",
       {k: len(v) for k, v in mfiles.items()},
       {"xaa": 65536, "xab": 4464})
    # -l 65536 wraps to 0 and the down-counter yields 65536 lines/piece,
    # matching POSIX for this value; 3-line input stays one piece.
    lines3 = b"a\x8db\x8dc\x8d"
    r = g.run("split", ["-l", "65536", "f"], files={"f": lines3})
    expect_text(r, 0, b"")
    expect_files(r, {"xaa": lines3}, ignore=("f",))
    # KNOWN DEFECT (SPLIT-COUNT-16BIT-WRAP): -l 65537 wraps to 1 line/piece
    # instead of 65537; 3-line input emits three pieces. Pinned observed.
    r = g.run("split", ["-l", "65537", "f"], files={"f": lines3})
    expect_text(r, 0, b"")
    expect_files(r, {"xaa": b"a\x8d", "xab": b"b\x8d",
                     "xac": b"c\x8d"}, ignore=("f",))
    for args, data, exp in (
            (["-b", "64k", "f"], data70k, want70k),
            (["-b", "1m", "f"], data70k, want70k),
            (["-l", "65536", "f"], lines3, {"xaa": lines3}),
            (["-l", "65537", "f"], lines3,
             {"xaa": b"a\x8d", "xab": b"b\x8d", "xac": b"c\x8d"})):
        mrc, mout, merr, mfiles, _ = split_model(args, files={"f": data})
        eq("split model rc %r" % (args,), mrc, 0)
        eq("split model files %r" % (args,), mfiles, exp)
    print("  split 64k/1m/65536/65537 16-bit count pins + model PASS")


@case("csplit: usage/options/missing input/prefix caps and absent stdin",
      "csplit")
def _(g):
    for args in (["f"], ["-x", "f", "1"], ["-n", "0", "f", "1"],
                 ["-n", "10", "f", "1"], ["-n", "x", "f", "1"],
                 ["-f"], ["f", "bad!"], ["f", "/unterminated"],
                 ["f", "/b/+x"], ["f", "{1}"]):
        expect_text(g.run("csplit", args, files={"f": b"a\x8d"}), 2,
                    b"", CSPLIT_USAGE)
    r = g.run("csplit", ["nope", "1"])
    expect_text(r, 1, b"", "csplit: cannot open input file\n")
    expect_files(r, {})
    # KNOWN GAP (CSPLIT-DASH-STDIN, docs/BACKLOG.md): POSIX reads stdin
    # for "-" but shipped csplit.s opens a literal "-" file and fails
    # rc 1; pinned observed failure, not the intended contract.
    r = g.run("csplit", ["-", "1"], stdin=b"a\x8d")
    expect_text(r, 1, b"", "csplit: cannot open input file\n")
    expect_files(r, {})
    r = g.run("csplit", ["-f", "abcdefghijklmn", "f", "1"],
              files={"f": b"a\x8d"})
    expect_text(r, 1, b"",
                "csplit: prefix+digits exceeds 15 characters\n")
    expect_files(r, {}, ignore=("f",))
    r = g.run("csplit", ["-f", "abcdefghijklm", "f", "1"],
              files={"f": b"a\x8d"})
    expect_text(r, 0, maux_encode("0\n2\n"), b"")
    expect_files(r, {"abcdefghijklm00": b"",
                     "abcdefghijklm01": b"a\x8d"}, ignore=("f",))
    r = g.run("csplit", ["-f", "/mnt/MAUX/O/p", "-n", "3",
                         "f", "2"], files={"f": b"a\x8db\x8dc\x8d"})
    expect_text(r, 0, maux_encode("2\n4\n"), b"")
    expect_files(r, {"p000": b"a\x8d", "p001": b"b\x8dc\x8d"},
                 ignore=("f",))


@case("csplit: NUMBER boundaries/empty pieces/EOF/cleanup -k", "csplit")
def _(g):
    fdata = b"a\x8db\x8dc\x8d"
    r = g.run("csplit", ["f", "2"], files={"f": fdata})
    expect_text(r, 0, maux_encode("2\n4\n"), b"")
    expect_files(r, {"xx00": b"a\x8d", "xx01": b"b\x8dc\x8d"},
                 ignore=("f",))
    r = g.run("csplit", ["f", "1"], files={"f": b"a\x8db\x8d"})
    expect_text(r, 0, maux_encode("0\n4\n"), b"")
    expect_files(r, {"xx00": b"", "xx01": b"a\x8db\x8d"},
                 ignore=("f",))
    r = g.run("csplit", ["-s", "f", "2"], files={"f": b"a\x8db\x8d"})
    expect_text(r, 0, b"", b"")
    expect_files(r, {"xx00": b"a\x8d", "xx01": b"b\x8d"}, ignore=("f",))
    r = g.run("csplit", ["f", "2", "2"], files={"f": fdata})
    expect_text(r, 0, maux_encode("2\n0\n4\n"), b"")
    expect_files(r, {"xx00": b"a\x8d", "xx01": b"",
                     "xx02": b"b\x8dc\x8d"}, ignore=("f",))
    r = g.run("csplit", ["f", "2", "4"], files={"f": fdata + b"d\x8d"})
    expect_text(r, 0, maux_encode("2\n4\n2\n"), b"")
    expect_files(r, {"xx00": b"a\x8d", "xx01": b"b\x8dc\x8d",
                     "xx02": b"d\x8d"}, ignore=("f",))
    # range error: no -k deletes created pieces, stdout stays progress-only
    r = g.run("csplit", ["f", "4"], files={"f": b"a\x8db\x8d"})
    expect_text(r, 1, b"", "csplit: line number out of range\n")
    expect_files(r, {}, ignore=("f",))
    r = g.run("csplit", ["-k", "f", "5"], files={"f": b"a\x8d"})
    expect_text(r, 1, b"", "csplit: line number out of range\n")
    expect_files(r, {"xx00": b"a\x8d"}, ignore=("f",))
    r = g.run("csplit", ["f", "1"], files={"f": b""})
    expect_text(r, 1, b"", "csplit: line number out of range\n")
    expect_files(r, {}, ignore=("f",))
    r = g.run("csplit", ["-k", "f", "1"], files={"f": b""})
    expect_text(r, 1, b"", "csplit: line number out of range\n")
    expect_files(r, {"xx00": b""}, ignore=("f",))
    r = g.run("csplit", ["-k", "f", "1", "3"],
              files={"f": b"a\x8db\x8d"})
    expect_text(r, 1, maux_encode("0\n"),
                "csplit: line number out of range\n")
    expect_files(r, {"xx00": b"", "xx01": b"a\x8db\x8d"},
                 ignore=("f",))
    r = g.run("csplit", ["-n", "1", "f", "2"],
              files={"f": b"a\x8db\x8dc\x8d"})
    expect_text(r, 0, maux_encode("2\n4\n"), b"")
    expect_files(r, {"xx0": b"a\x8d", "xx1": b"b\x8dc\x8d"},
                 ignore=("f",))
    r = g.run("csplit", ["-n", "9", "f", "2"],
              files={"f": b"a\x8db\x8dc\x8d"})
    expect_text(r, 0, maux_encode("2\n4\n"), b"")
    expect_files(r, {"xx000000000": b"a\x8d",
                     "xx000000001": b"b\x8dc\x8d"}, ignore=("f",))
    r = g.run("csplit", ["-ks", "f", "2"],
              files={"f": b"a\x8db\x8dc\x8d"})
    expect_text(r, 0, b"", b"")
    expect_files(r, {"xx00": b"a\x8d", "xx01": b"b\x8dc\x8d"},
                 ignore=("f",))
    # CREAT/OPEN/SET_EOF truncates pre-existing output pieces
    r = g.run("csplit", ["f", "2"],
              files={"f": b"a\x8db\x8d"},
              wfiles={"xx00": b"OLD-LONG-CONTENT", "xx01": b"OLD"})
    expect_text(r, 0, maux_encode("2\n2\n"), b"")
    eq("csplit xx00 truncated", r.wfiles["xx00"], b"a\x8d")
    eq("csplit xx01 overwritten", r.wfiles["xx01"], b"b\x8d")
    # error cleanup SYS_UNLINK removes a pre-existing --wfile piece
    r = g.run("csplit", ["f", "/z/"],
              files={"f": b"a\x8d"},
              wfiles={"xx00": b"OLD", "xx01": b"KEEP"})
    expect_text(r, 1, b"", "csplit: no match\n")
    eq("destroyed wfile host path removed", r.wfiles["xx00"], None)
    eq("untouched sibling wfile host path kept", r.wfiles["xx01"], b"KEEP")
    print("  csplit NUMBER/empty/EOF/-k cleanup/-n/-ks/unlink pins PASS")


@case("csplit: high-bit BRE literal/anchors/class/offset/skip/repeat",
      "csplit")
def _(g):
    hi = b"\xe1\x8d\xe2\x8d\xe3\x8d"

    def ck(args, data, rc, out, err, files):
        r = g.run("csplit", args, files={"f": data})
        expect_raw(r, rc, out, err)
        expect_files(r, files, ignore=("f",))
        mrc, mout, merr, mfiles, _ = csplit_model(args, files={"f": data})
        eq("csplit model rc %r" % (args,), mrc, rc)
        eq("csplit model out %r" % (args,), mout, out)
        eq("csplit model err %r" % (args,), merr, err)
        eq("csplit model files %r" % (args,), mfiles, files)

    m = maux_encode
    ck(["f", "/b/"], hi, 0, m("2\n4\n"), b"",
       {"xx00": b"\xe1\x8d", "xx01": b"\xe2\x8d\xe3\x8d"})
    for pat in ("/^b/", "/b$/"):
        ck(["f", pat], b"\xe1\x8d\xe2\x8d\xe3\x8d\xe2\x8d",
           0, m("2\n6\n"), b"",
           {"xx00": b"\xe1\x8d", "xx01": b"\xe2\x8d\xe3\x8d\xe2\x8d"})
    ck(["f", "/[bc]/"], b"\xe1\x8d\xe2\x8d\xe4\x8d",
       0, m("2\n4\n"), b"",
       {"xx00": b"\xe1\x8d", "xx01": b"\xe2\x8d\xe4\x8d"})
    ck(["f", "/b/", "/d/"],
       b"\xe1\x8d\xe2\x8d\xe3\x8d\xe4\x8d",
       0, m("2\n4\n2\n"), b"",
       {"xx00": b"\xe1\x8d", "xx01": b"\xe2\x8d\xe3\x8d",
        "xx02": b"\xe4\x8d"})
    ck(["f", "/b/+1"], b"\xe1\x8d\xe2\x8d\xe3\x8d\xe4\x8d",
       0, m("4\n4\n"), b"",
       {"xx00": b"\xe1\x8d\xe2\x8d", "xx01": b"\xe3\x8d\xe4\x8d"})
    ck(["f", "/b/+2"],
       b"\xe1\x8d\xe2\x8d\xe3\x8d\xe4\x8d\xe5\x8d",
       0, m("6\n4\n"), b"",
       {"xx00": b"\xe1\x8d\xe2\x8d\xe3\x8d",
        "xx01": b"\xe4\x8d\xe5\x8d"})
    # KNOWN DEFECT (CSPLIT-NEGATIVE-OFFSET-CLAMP, docs/BACKLOG.md):
    # POSIX /b/-1 splits one line BEFORE the match; shipped csplit.s clamps
    # the negative offset to 0, yielding the same output as /b/.
    ck(["f", "/b/-1"], hi, 0, m("2\n4\n"), b"",
       {"xx00": b"\xe1\x8d", "xx01": b"\xe2\x8d\xe3\x8d"})
    ck(["f", "%b%"], hi, 0, m("4\n"), b"",
       {"xx00": b"\xe2\x8d\xe3\x8d"})
    ck(["f", "%b%", "{1}"],
       b"\xe1\x8d\xe2\x8d\xe3\x8d\xe2\x8d\xe4\x8d",
       0, m("4\n"), b"", {"xx00": b"\xe2\x8d\xe4\x8d"})
    ck(["-k", "f", "/b/", "{1}"], hi, 1, m("2\n"), m("csplit: no match\n"),
       {"xx00": b"\xe1\x8d", "xx01": b"\xe2\x8d\xe3\x8d"})
    ck(["f", "/b/", "{1}"], hi, 1, m("2\n"), m("csplit: no match\n"), {})
    ck(["-s", "-k", "f", "/z/"], b"\xe1\x8d", 1, b"", m("csplit: no match\n"),
       {"xx00": b"\xe1\x8d"})
    ck(["f", "/b/"], b"a\x8db\x8d", 1, b"", m("csplit: no match\n"), {})
    ck(["f", "/b/", "{0}"], hi, 0, m("2\n4\n"), b"",
       {"xx00": b"\xe1\x8d", "xx01": b"\xe2\x8d\xe3\x8d"})
    print("  csplit BRE/offset/skip/repeat/cleanup pins + model PASS")


@case("csplit: LF/CR/CRLF/mixed/high-bit lines + empty/unterminated + 255",
      "csplit")
def _(g):
    # Pins the current native csplit contract (KNOWN GAP
    # SPLIT-CSPLIT-EOL-8D-ONLY, docs/BACKLOG.md: LF/CR/CRLF are payload;
    # only $8D splits). EOL-01 follow-up: LF/CR/CRLF acceptance is undecided;
    # gh#21 kept the native tool and directed any hardening to the asm.
    datasets = [
        ("LF-only", b"\xe1\n\xe2\n"),
        ("CR-only", b"\xe1\r\xe2\r"),
        ("CRLF", b"a\r\nb\r\n"),
        ("mixed", b"\xe1\n\xe2\r\x8d\xe3\r\n\xe4\x8d"),
        ("empty-line", b"\xe1\x8d\x8d\xe2\x8d"),
        ("trailing-8D", b"\xe1\x8d\xe2\x8d"),
        ("unterm", b"\xe1\x8d\xe2"),
    ]
    for label, data in datasets:
        rc, out, err, created, _ = csplit_model(["f", "2"],
                                                files={"f": data})
        r = g.run("csplit", ["f", "2"], files={"f": data})
        expect_raw(r, rc, out, err)
        expect_files(r, created, ignore=("f",))
        print("  matrix csplit %-12s rc=%d files=%s" %
              (label, rc, sorted(created)))
    # 255-byte LINEMAX forced break + following $8D empty CR line
    long_data = b"a" * 255 + b"\x8d" + b"b" * 256 + b"\x8d"
    rc, out, err, created, _ = csplit_model(["f", "2"],
                                            files={"f": long_data})
    r = g.run("csplit", ["f", "2"], files={"f": long_data})
    expect_raw(r, rc, out, err)
    expect_files(r, created, ignore=("f",))
    eq("255/256 piece lengths",
       (len(created["xx00"]), len(created["xx01"])), (255, 258))
    # 255-byte line without CR remains a non-CR piece; final unterminated
    data255 = b"c" * 255
    rc, out, err, created, _ = csplit_model(["f", "1"],
                                            files={"f": data255})
    r = g.run("csplit", ["f", "1"], files={"f": data255})
    expect_raw(r, rc, out, err)
    expect_files(r, created, ignore=("f",))
    eq("255 unterminated piece", created.get("xx01"), data255)
    print("  csplit 255/256 LINEMAX boundary pins PASS")


@case("fold: usage/width bounds/options/-- and missing-file behavior",
      "fold")
def _(g):
    for args in (["-w", "0"], ["-w", "121"], ["-w", "abc"],
                 ["-w"], ["-x"], ["-w", "1x"]):
        expect_text(g.run("fold", args, stdin=b"a"), 2, b"", FOLD_USAGE)
    r = g.run("fold", ["nope"])
    expect_text(r, 1, b"", "fold: cannot open nope\n")
    r = g.run("fold", ["-w", "3", "nope", "f"],
              files={"f": b"abcde"})
    expect_text(r, 1, b"abc\x8dde", "fold: cannot open nope\n")
    r = g.run("fold", ["-"], stdin=b"abc")
    expect_text(r, 1, b"", "fold: cannot open -\n")
    r = g.run("fold", ["--", "f"], files={"f": b"abc"})
    expect_text(r, 0, b"abc", b"")
    expect_text(g.run("fold", ["-w10"], stdin=b"abcdefghij"), 0,
                b"abcdefghij", b"")
    expect_text(g.run("fold", ["-w", "0120"], stdin=b"a" * 121), 0,
                b"a" * 120 + b"\x8d" + b"a", b"")
    expect_text(g.run("fold", ["-w", "120"], stdin=b"a" * 120), 0,
                b"a" * 120, b"")
    expect_text(g.run("fold", ["-w", "1"], stdin=b"a\x8db"), 0,
                b"a\x8db", b"")
    expect_text(g.run("fold", ["-w", "3", "f"], files={"f": b"abcdef"}), 0,
                b"abc\x8ddef", b"")
    expect_text(g.run("fold", [], stdin=b"a" * 80), 0, b"a" * 80, b"")
    expect_text(g.run("fold", [], stdin=b"a" * 81), 0,
                b"a" * 80 + b"\x8d" + b"a", b"")
    for args, stdin, files, rc, out, err in (
            (["nope"], b"", {}, 1, b"", maux_encode("fold: cannot open nope\n")),
            (["-w", "3", "nope", "f"], b"", {"f": b"abcde"}, 1,
             b"abc\x8dde", maux_encode("fold: cannot open nope\n")),
            (["--", "f"], b"", {"f": b"abc"}, 0, b"abc", b"")):
        mrc, mout, merr, _, _ = fold_model(args, stdin=stdin, files=files)
        eq("fold model rc %r" % (args,), mrc, rc)
        eq("fold model out %r" % (args,), mout, out)
        eq("fold model err %r" % (args,), merr, err)
    print("  fold usage/default-80/width 1..120/missing-file pins + model PASS")


@case("fold: LF/CR/$8D/CRLF/mixed line endings + multiple files/stdin",
      "fold")
def _(g):
    cases = [
        ("LF", b"abc\ndef", b"abc\x8ddef"),
        ("CR", b"abc\rdef", b"abc\x8ddef"),
        ("8D", b"abc\x8ddef", b"abc\x8ddef"),
        ("CRLF", b"abc\r\ndef", b"abc\x8ddef"),
        ("mixed", b"\xe1\n\xe2\r\x8d\xe3\r\n\xe4\x8d",
         b"\xe1\x8d\xe2\x8d\x8d\xe3\x8d\xe4\x8d"),
        ("empty", b"", b""),
        ("unterm", b"abc", b"abc"),
    ]
    for label, data, want in cases:
        expect_text(g.run("fold", ["-w", "3"], stdin=data), 0, want, b"")
        mrc, mout, merr, _, _ = fold_model(["-w", "3"], stdin=data)
        eq("fold model rc %s" % label, mrc, 0)
        eq("fold model out %s" % label, mout, want)
        eq("fold model err %s" % label, merr, b"")
        print("  matrix fold %-6s -> %r" % (label, want))
    # multiple files fold independently and abut at EOF (no synthetic CR)
    expect_text(g.run("fold", ["-w", "5", "f1", "f2"],
                      files={"f1": b"abc", "f2": b"def"}), 0,
                b"abcdef", b"")
    expect_text(g.run("fold", ["-w", "5", "f1", "f2"],
                      files={"f1": b"abc\x8d", "f2": b"def\x8d"}), 0,
                b"abc\x8ddef\x8d", b"")
    mrc, mout, merr, _, _ = fold_model(
        ["-w", "5", "f1", "f2"], files={"f1": b"abc", "f2": b"def"})
    eq("fold model multi-file rc", mrc, 0)
    eq("fold model multi-file out", mout, b"abcdef")
    eq("fold model multi-file err", merr, b"")
    for pipe in (False, True):
        expect_text(g.run("fold", ["-w", "2"], stdin=b"abcdef",
                          pipe=pipe), 0, b"ab\x8dcd\x8def", b"")
    print("  fold stdin/pipe + multi-file isolation pins PASS")


@case("fold: column/tab/backspace/-b/-s and boundary replay", "fold")
def _(g):
    cases = [
        (["-w", "5"], b"a\x89b", b"a\x8d\x89\x8db"),
        (["-w", "5"], b"\x89b", b"\x89\x8db"),
        (["-b", "-w", "5"], b"a\x89b", b"a\x89b"),
        (["-w", "5"], b"ab\x88cdef", b"ab\x88cdef"),
        (["-b", "-w", "5"], b"ab\x88cdef", b"ab\x88cd\x8def"),
        (["-w", "8"], b"\x89x", b"\x89\x8dx"),
        (["-w", "2"], b"\x88abc", b"\x88ab\x8dc"),
        (["-w", "5", "-s"], b"hello\xa0world",
         b"hello\x8d\xa0\x8dworld"),
        (["-w", "5"], b"hello\xa0world", b"hello\x8d\xa0worl\x8dd"),
        (["-w", "5", "-s"], b"a\xa0\xa0b\xa0c",
         b"a\xa0\xa0b\xa0\x8dc"),
        (["-w", "3", "-s"], b"ab\xa0cd", b"ab\xa0\x8dcd"),
        (["-w", "3", "-s"], b"ab\xa0\xa0c", b"ab\xa0\x8d\xa0c"),
        (["-w", "3", "-s"], b"abcd", b"abc\x8dd"),
        (["-w", "3", "-s"], b"a\x89\x89b",
         b"a\x8d\x89\x8d\x89\x8db"),
        (["-bs", "-w", "3"], b"ab\xa0cd", b"ab\xa0\x8dcd"),
    ]
    for args, data, want in cases:
        expect_text(g.run("fold", args, stdin=data), 0, want, b"")
        mrc, mout, merr, _, _ = fold_model(args, stdin=data)
        eq("fold model rc %r" % (args,), mrc, 0)
        eq("fold model out %r" % (args,), mout, want)
        eq("fold model err %r" % (args,), merr, b"")
    print("  fold column/tab/bs/-b/-s matrix (%d pins) + model PASS"
          % len(cases))


# --------------------------------------------------------------- cardless

def cardless_check():
    checks = []

    def ck(cond, name, detail=""):
        checks.append((name, bool(cond), detail))

    suite = ROOT / "scripts" / "test-a2-3204-cmd-opt.py"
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
    ck("scripts/test-a2-3204-cmd-opt.py" in hs,
       "test-host-scripts.sh wires A2-3204 suite")
    ck("scripts/test-a2-3204-cmd-opt.py" in tr,
       "test-trunk-ci.sh wires A2-3204 suite")
    ck(hs.count("scripts/test-a2-3204-cmd-opt.py") == 1,
       "test-host-scripts.sh has one A2-3204 hook")
    ck(tr.count("scripts/test-a2-3204-cmd-opt.py") == 1,
       "test-trunk-ci.sh has one A2-3204 hook")
    ck("--host-only" in tr and "A2-3204" in tr,
       "trunk host-only carries A2-3204 comment/hook")
    ck("--card build/disks/maux-direct-workstation.hdv" in hs,
       "test-host-scripts.sh full-gate hook passes explicit --card")
    for marker in ("SYSCALL_PC 0xFF00", "SYS_FDSTAT", "CMDSIM_STDIN_PIPE",
                   "case 0xC0:", "case 0xC1:", "case 0xC8:", "case 0xCA:",
                   "case 0xCB:", "case 0xCC:", "case 0xD0:",
                   "--rfile", "--wfile", "--dumpdir", "vrEmu6502"):
        ck(marker in hc, "cmdsim harness marker: %s" % marker)
    # Compile the tracked harness now: a real cardless check that the
    # fixture builds with -Werror against the vendored vrEmu6502.
    work_root = ROOT / "build" / "tmp"
    work_root.mkdir(parents=True, exist_ok=True)
    work = Path(tempfile.mkdtemp(prefix="a2-3204-cardless-",
                                 dir=str(work_root)))
    try:
        compile_harness(work)
        ck(True, "cmdsim harness compiles (-Werror, vendored vrEmu6502)")
    except SetupError as exc:
        ck(False, "cmdsim harness compiles (-Werror, vendored vrEmu6502)",
           str(exc))
    finally:
        shutil.rmtree(work, ignore_errors=True)
    bad_patterns = [
        ("usr-bin-path", re.compile("/usr/" + "bin/")),
        ("which-lookup", re.compile("shutil" + r"\.which\b")),
        ("system-shell", re.compile("os" + r"\.system\(")),
        ("host-oracle-name", re.compile(
            "g" + "nu" + r"\s+(?:split|csplit|fold|fmt)\b", re.I)),
        ("host-tool-subprocess", re.compile(
            "subprocess" + r"\.(?:run|call|check_output)\(\s*\[[^\]]*"
            r"['\"](?:split|csplit|fold|fmt)['\"]")),
    ]
    body = "\n".join(src.splitlines()[1:])
    for label, rx in bad_patterns:
        ck(not rx.search(body), "no host-tool oracle marker: %s" % label)
    model_err = ""
    try:
        rc, _, _, files, _ = split_model(["-l", "1", "-", "ignored"],
                                         stdin=b"a\x8d")
        assert rc == 0 and files == {"xaa": b"a\x8d"}
        rc, _, _, files, _ = csplit_model(
            ["f", "/b/-1"], files={"f": b"\xe1\x8d\xe2\x8d\xe3\x8d"})
        assert rc == 0 and files == {"xx00": b"\xe1\x8d",
                                     "xx01": b"\xe2\x8d\xe3\x8d"}
    except Exception as exc:
        model_err = "%s: %s" % (type(exc).__name__, exc)
    ck(not model_err, "known-defect models match observable pins", model_err)
    failed = 0
    for name, ok, detail in checks:
        if ok:
            print("ok   structure %s" % name)
        else:
            failed += 1
            print("FAIL structure %s %s" % (name, detail))
    if failed:
        print("A2-3204: FAIL (%d cardless structural failures)" % failed)
        return 1
    print("KNOWN DEFECT/GAP pins (docs/BACKLOG.md): " +
          ", ".join(ref for ref, _ in KNOWN_DEFECTS))
    print("SUMMARY: %d cardless structural checks passed; shipped-binary "
          "behavioral suite SKIPPED (no staged card; 0 guest runs, "
          "0 MAME boots)" % len(checks))
    print("A2-3204: SKIP (cardless structural stage passed; shipped-binary "
          "behavioral suite skipped without a staged card)")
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
    for t in ABSENT:
        if t in names:
            raise Failure(
                "explicit missing-binary check failed: /bin/%s IS present "
                "on %s" % (t, card))
        print("ABSENT: /bin/%s not shipped on %s (explicit missing-binary "
              "check PASS)" % (t, card))
    return bins


def verify_binaries(bins, source):
    for t in TOOLS:
        raw = bins[t].read_bytes()
        sha = hashlib.sha256(raw).hexdigest()
        check(any(len(raw) == n and sha == h for n, h in PINNED[t]),
              "%s /bin/%s provenance mismatch: size=%d sha256=%s" %
              (source, t, len(raw), sha))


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
        description="A2-3204 shipped 65C02 split/csplit/fold option and "
                    "edge suite (explicit /bin/fmt absent check)")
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
            for t in ABSENT:
                if (bd / t).exists():
                    raise Failure(
                        "explicit missing-binary check failed: %s exists "
                        "in --bin-dir" % (bd / t))
                print("ABSENT: %s not present in --bin-dir (explicit "
                      "missing-binary check PASS)" % (bd / t))
            verify_binaries(bins, "bin-dir %s" % bd)
        else:
            card = find_card(args.card)
            if card is None:
                if args.card:
                    raise SetupError("--card not found: %s" % args.card)
                print("no staged card found; running cardless structural "
                      "stage (behavioral suite SKIP, 0 MAME boots)")
                return cardless_check()
            card_sha = hashlib.sha256(card.read_bytes()).hexdigest()
            print("A2-3204 card: %s size=%d sha256=%s" %
                  (card, card.stat().st_size, card_sha))
        work_root = ROOT / "build" / "tmp"
        work_root.mkdir(parents=True, exist_ok=True)
        work = Path(tempfile.mkdtemp(prefix="a2-3204-", dir=str(work_root)))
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
                    print("PASS %-64s [%-6s] %2d runs" %
                          (name, tool, g.runs - before))
                except Exception as e:
                    failures.append((name, str(e)))
                    print("FAIL %-64s [%-6s] %2d runs" %
                          (name, tool, g.runs - before))
                    print("     %s" % str(e).replace("\n", "\n     "))
                if g.runs <= before and tool in TOOLS:
                    failures.append((name, "case executed zero guest runs"))
            if card is not None and card_sha is not None:
                after = hashlib.sha256(card.read_bytes()).hexdigest()
                check(after == card_sha, "source card was modified")
            if failures:
                print("SUMMARY: %d cases, %d guest runs, %d failed, "
                      "0 MAME boots" % (len(CASES), g.runs, len(failures)))
                print("A2-3204: FAIL (%d failed cases)" % len(failures))
                return 1
            print("KNOWN DEFECT/GAP pins (docs/BACKLOG.md): " +
                  ", ".join(ref for ref, _ in KNOWN_DEFECTS))
            print("SUMMARY: %d cases, %d shipped-binary guest runs, 0 failed, "
                  "0 MAME boots" % (len(CASES), g.runs))
            print("A2-3204: PASS (%d cases, %d guest runs, 0 MAME boots; "
                  "/bin/{split,csplit,fold} shipped, /bin/fmt explicit "
                  "absent)" % (len(CASES), g.runs))
            return 0
        finally:
            if args.keep:
                print("work dir kept: %s" % work)
            else:
                shutil.rmtree(work, ignore_errors=True)
    except SetupError as e:
        print("A2-3204: SETUP ERROR: %s" % e, file=sys.stderr)
        return 2
    except Failure as e:
        print("A2-3204: FAIL: %s" % e, file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
