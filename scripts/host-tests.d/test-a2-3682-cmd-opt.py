#!/usr/bin/env python3
"""A2-3682: shipped 65C02 command option/edge suite for /bin/diff and
/bin/pr on maux-direct-workstation.hdv (P1-COMMAND-OPTION-TEST-COVERAGE).

Both tools had no dedicated host option/edge suite on the shipped card:
  * diff -- getopt clusters (e/b/r/u/c and argument-taking U/C),
            attached/separate/decimal-parse/saturating/clamped context
            widths, last-one-wins -e/-u/-c/-U/-C, `--` end-of-options,
            operand-count/unknown-option/missing-argument usage pins,
            default ed-script add/delete/change and multi-hunk output,
            -e reverse-order pure ed script with `.` terminators,
            -u unified and -c context output with grouping at the
            2*CTXN threshold, omitted section bodies, zero-count ranges
            and empty-file ranges, -b trailing/internal whitespace rules,
            CR ($8D) line termination vs literal LF/CR/LFCR content bytes,
            blank lines, unterminated final lines, 120-line / 6000-byte
            arena / 10000-cell DP limit loud failures, open/error paths,
            case-insensitive same-path no-open behavior, and file operands
            named `-` / leading-dash after `--`.
  * pr   -- option parser usage/limits (attached and separate values,
            8-bit 0..255 decimal range, trailing-junk quirks, +page only
            as first all-digit word, -1 vs -0, bare `-` is a file operand),
            -t passthrough, $8D vs literal LF/CR/LFCR bytes, blank and
            unterminated lines, 200-byte LBUFCAP truncation, -e input tab
            expansion (default/custom char+gap), -i output space
            contraction (default/custom char+gap, trailing-space drop,
            literal input tab column accounting), -n numbering (default
            tab/5, custom char/width, zero width, width overflow), -o
            offsets (body/header/padding), -l page boundaries (0/10/11/12/
            255 and 256 usage), -d double spacing, -F form feeds, -h header
            (custom/empty/39-byte truncation), +page skip, fixed-clock
            stdin/merge date rendering, multiple file headers/errors,
            -column down/across (-1..-5, -a, -w geometry/truncation/narrow
            errors, -s separators/custom separator, short-page rows, -d/-F
            column padding, -e/-i assumed interactions, page-capacity
            error), and -m merge (lockstep absent cells, truncation,
            numbering, -h clock header, missing-file continue + exit 1,
            -m/-column conflict, 5-real-file cap, no-operand stdin).

The suite extracts the actual shipped 65C02 binaries from the staged
maux-direct-workstation.hdv with build/tools/a2minix, pins size + SHA-256
provenance, compiles the tracked $FF00 cmdsim harness
(os/maux/direct/test/cmdsim_a2_3204.c) with vendored vrEmu6502 under
-Werror, and runs every fixture under vrEmu6502.  Stdout, stderr, exit
status and the final virtual file set are compared against independent
source-derived Python models (diff*.s and pr*.s contracts); no host diff
or pr is used as an oracle.  HOST simulation only: 0 MAME boots, 0 Docker,
0 physical-host access.

Pinned quirks/known defects (a correct native fix must update these
deliberately):
  * DIFF-UNTERM-SHARED-ARENA -- a nonempty file1 whose final line is
    unterminated leaves its synthetic NUL unreserved in the shared text
    arena (READALLA/READALLB tail does not advance DF_TPOS), so file2's
    first line bytes are appended to file1's last line when file2 is
    nonempty.  This suite pins the observed bytes, not a fixed ideal.
  * DIFF-SAME-PATH-NOOPEN -- DOPAIR's PATHEQ returns identical (rc 0,
    empty output) for two case-insensitively equal operand spellings even
    when the path does not exist or is unreadable.
  * DIFF-DASH-FILE -- diff has no stdin operand: `-` is opened as a file
    (or selected as a file name after `--`).
  * PR-DASH-FILE -- non-merge pr opens a bare `-` as a file operand; only
    `-m` recognizes `-` as stdin.
  * PR-JUNK-SUFFIX -- the direct -t/-d/-a/-m/-F/-f parsers inspect only
    argv byte 1, so e.g. `-tx` is accepted as `-t` and `-abc` as `-a`.

The cardless structural stage (--cardless) validates tracked wiring,
compiles the cmdsim harness and self-checks the models; without a staged
card it reports SKIP (never PASS) and runs 0 guest binaries and 1 MAME
boot count stays 0.

Usage: test-a2-3682-cmd-opt.py [--card HDV] [--bin-dir DIR]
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
HARNESS = ROOT / "os" / "maux" / "direct" / "test" / "cmdsim_a2_3204.c"
TOOLS = ("diff", "pr")

# Provenance pins for the shipped card binaries (size, sha256); these are
# not the behavioral oracle.
PINNED = {
    "diff": (
        8477,
        "70be0157cbbdb404c4a27695c13b5e357bb1f383a1ee30f2c88e5405487c686d",
    ),
    "pr": (
        6410,
        "17823b4d2abf0ce1ce7886be476ef8a167c044866254cc4cf5c1c3080217dbb4",
    ),
}

MAX_CYCLES = 20_000_000

KNOWN_GAPS = (
    ("DIFF-UNTERM-SHARED-ARENA",
     "file1 unterminated tail absorbs file2 first line in shared arena"),
    ("DIFF-SAME-PATH-NOOPEN",
     "case-insensitive equal operands return identical without opening"),
    ("DIFF-DASH-FILE", "diff treats '-' as a file operand, never stdin"),
    ("PR-DASH-FILE",
     "non-merge pr treats '-' as a file operand, never stdin"),
    ("PR-JUNK-SUFFIX",
     "-t/-d/-a/-m/-F inspect only argv byte 1 and ignore trailing junk"),
)


class Failure(AssertionError):
    pass


class SetupError(RuntimeError):
    pass


class Result:
    def __init__(self, rc, out, err, files, cycles):
        self.rc = rc
        self.out = out
        self.err = err
        self.files = files
        self.cycles = cycles


def check(cond, msg):
    if not cond:
        raise Failure(msg)


def eq(what, got, want):
    if got != want:
        raise Failure("%s mismatch:\n  got  %r\n  want %r" %
                      (what, got, want))


# --------------------------------------------------------------- byte helpers

def maux_bytes(text):
    """maux text/constants: ASCII bytes, high-bit set, LF/CR -> $8D."""
    if isinstance(text, str):
        text = text.encode("latin1")
    return bytes(0x8D if c in (0x0A, 0x0D) else (c | 0x80) for c in text)


def T(text):
    """High-bit maux text fixture: LF -> Apple II CR ($8D)."""
    return maux_bytes(text)


def hb_raw(data):
    """Set bit 7 without translating LF/CR (raw mixed-line-ending bytes)."""
    return bytes(b | 0x80 for b in data)


# ------------------------------------------------------------------- diff model

MAXLINES = 120
ARENA_SIZE = 6000
DP_MAX_BYTES = 10000
DIFF_USAGE = maux_bytes(
    "usage: diff [-rb] [-e|-u|-c] [-U n] [-C n] f1 f2") + b"\x8d"


def diff_parse_dec(raw):
    if not raw:
        return None
    val = 0
    for b in raw:
        c = b & 0x7F
        if c < 0x30 or c > 0x39:
            return None
        if val >= 24:
            val = 239
        else:
            val = val * 10 + (c - 0x30)
    return val


def diff_parse_args(args):
    mode = 0          # 0 normal, 1 -e, 2 -u, 3 -c
    ctxn = 3
    bflag = False
    rflag = False
    i = 0
    n = len(args)
    while i < n:
        a = args[i]
        if not a.startswith("-") or a == "-":
            break
        if a == "--":
            i += 1
            break
        j = 1
        while j < len(a):
            c = a[j]
            if c in "eucbr":
                if c == "e":
                    mode = 1
                elif c == "u":
                    mode = 2
                elif c == "c":
                    mode = 3
                elif c == "b":
                    bflag = True
                else:
                    rflag = True
                j += 1
            elif c in "UC":
                if j + 1 < len(a):
                    val_s = a[j + 1:]
                else:
                    if i + 1 >= n:
                        return None
                    i += 1
                    val_s = args[i]
                val = diff_parse_dec(val_s.encode("latin1"))
                if val is None:
                    return None
                mode = 2 if c == "U" else 3
                ctxn = min(val, MAXLINES)
                j = len(a)
            else:
                return None
        i += 1
    operands = args[i:]
    if len(operands) != 2:
        return None
    return mode, ctxn, bflag, rflag, operands


def diff_lines_equal(a, b, bflag):
    if not bflag:
        return a == b
    i = j = 0
    while True:
        aws = i < len(a) and a[i] in (0xA0, 0x89)
        while i < len(a) and a[i] in (0xA0, 0x89):
            i += 1
        bws = j < len(b) and b[j] in (0xA0, 0x89)
        while j < len(b) and b[j] in (0xA0, 0x89):
            j += 1
        ba = a[i] if i < len(a) else 0
        bb = b[j] if j < len(b) else 0
        if ba == 0 and bb == 0:
            return True
        if aws != bws:
            return False
        if not aws:
            if ba != bb:
                return False
            i += 1
            j += 1


def diff_read_side(data, pos, lines):
    """READALLA/READALLB: $8D -> line end, CHKROOM byte-by-byte, 120 cap.

    The synthetic NUL for an unterminated tail is checked for room but
    deliberately does not advance pos (the pinned shared-arena defect).
    """
    start = pos
    cur = bytearray()
    for byte in data:
        if pos >= ARENA_SIZE:
            return None, pos, False
        pos += 1
        if byte == 0x8D:
            if len(lines) >= MAXLINES:
                return None, pos, False
            lines.append(bytes(cur))
            cur = bytearray()
            start = pos
        else:
            cur.append(byte)
    if pos != start or cur:
        if pos >= ARENA_SIZE:
            return None, pos, False
        if len(lines) >= MAXLINES:
            return None, pos, False
        lines.append(bytes(cur))
    return lines, pos, True


def diff_hunks(A, B, bflag):
    na, nb = len(A), len(B)

    def iseq(a, b):
        return diff_lines_equal(a, b, bflag)

    dp = [[0] * (nb + 1) for _ in range(na + 1)]
    for ii in range(1, na + 1):
        for jj in range(1, nb + 1):
            if iseq(A[ii - 1], B[jj - 1]):
                dp[ii][jj] = dp[ii - 1][jj - 1] + 1
            else:
                up = dp[ii - 1][jj]
                left = dp[ii][jj - 1]
                dp[ii][jj] = up if up >= left else left
    rev = []
    ii, jj = na, nb
    while ii or jj:
        if ii and jj and iseq(A[ii - 1], B[jj - 1]):
            rev.append("K")
            ii -= 1
            jj -= 1
        elif jj and (not ii or dp[ii][jj - 1] >= dp[ii - 1][jj]):
            rev.append("I")
            jj -= 1
        else:
            rev.append("D")
            ii -= 1
    ai = bi = 0
    hunks = []
    cur = None
    for op in reversed(rev):
        if op == "K":
            if cur is not None:
                hunks.append(cur)
                cur = None
            ai += 1
            bi += 1
        elif op == "D":
            if cur is None:
                cur = [ai, bi, 0, 0]
            cur[2] += 1
            ai += 1
        else:
            if cur is None:
                cur = [ai, bi, 0, 0]
            cur[3] += 1
            bi += 1
    if cur is not None:
        hunks.append(cur)
    return hunks


def diff_range_norm(anchor, count):
    s = str(anchor + 1)
    if count != 1:
        s += "," + str(anchor + count)
    return s


def diff_range_u(start, count):
    if count == 0:
        return "%d,0" % ((start - 1) & 0xFF)
    s = str(start)
    if count != 1:
        s += "," + str(count)
    return s


def diff_range_c(start, count):
    if count == 0:
        return str((start - 1) & 0xFF)
    if count == 1:
        return str(start)
    return "%d,%d" % (start, start + count - 1)


def diff_groups(A, B, hunks, ctxn):
    na, nb = len(A), len(B)
    groups = []
    gs = 0
    nh = len(hunks)
    while gs < nh:
        ge = gs
        while ge + 1 < nh:
            last_changed = hunks[ge][0] + hunks[ge][2]
            gap = hunks[ge + 1][0] - last_changed
            if 2 * ctxn < gap:
                break
            ge += 1
        fha, fhb = hunks[gs][0], hunks[gs][1]
        lae = hunks[ge][0] + hunks[ge][2]
        lbe = hunks[ge][1] + hunks[ge][3]
        ostart = 1 if fha < ctxn else (fha - ctxn + 1) & 0xFF
        oend = min(na, lae + ctxn)
        ocnt = (oend - ostart + 1) & 0xFF if oend >= ostart else 0
        nstart = 1 if fhb < ctxn else (fhb - ctxn + 1) & 0xFF
        nend = min(nb, lbe + ctxn)
        ncnt = (nend - nstart + 1) & 0xFF if nend >= nstart else 0
        groups.append((gs, ge, ostart, oend, ocnt, nstart, nend, ncnt))
        gs = ge + 1
    return groups


def diff_output(mode, ctxn, A, B, hunks, dp1, dp2):
    out = bytearray()

    def add(value):
        out.extend(maux_bytes(value) if isinstance(value, str) else value)

    def addline(prefix, line):
        add(prefix)
        out.extend(line)
        out.extend(b"\x8d")

    if not hunks:
        return b""
    if mode == 0:
        for ha, hb, hd, hi in hunks:
            cmd = "a" if hd == 0 else ("d" if hi == 0 else "c")
            add(str(ha) if cmd == "a" else diff_range_norm(ha, hd))
            add(cmd)
            add(str(hb) if cmd == "d" else diff_range_norm(hb, hi))
            add(b"\x8d")
            if cmd != "a":
                for k in range(1, hd + 1):
                    addline(T("< "), A[ha + k - 1])
            if cmd == "c":
                add(T("---") + b"\x8d")
            if cmd != "d":
                for k in range(1, hi + 1):
                    addline(T("> "), B[hb + k - 1])
    elif mode == 1:
        for ha, hb, hd, hi in reversed(hunks):
            cmd = "a" if hd == 0 else ("d" if hi == 0 else "c")
            add(str(ha) if cmd == "a" else diff_range_norm(ha, hd))
            add(cmd)
            add(b"\x8d")
            if cmd != "d":
                for k in range(1, hi + 1):
                    out.extend(B[hb + k - 1])
                    out.extend(b"\x8d")
                add(T(".") + b"\x8d")
    elif mode == 2:
        add(T("--- ") + dp1 + b"\x8d")
        add(T("+++ ") + dp2 + b"\x8d")
        for gs, ge, ost, oend, oc, nst, nend, nc in diff_groups(
                A, B, hunks, ctxn):
            add(T("@@ -") + maux_bytes(diff_range_u(ost, oc)) +
                T(" +") + maux_bytes(diff_range_u(nst, nc)) +
                T(" @@") + b"\x8d")
            cura, curb = ost, nst
            for gk in range(gs, ge + 1):
                ha, hb, hd, hi = hunks[gk]
                while cura <= ha:
                    addline(T(" "), A[cura - 1] if cura - 1 < len(A) else b"")
                    cura += 1
                    curb += 1
                for _ in range(hd):
                    addline(T("-"), A[cura - 1] if cura - 1 < len(A) else b"")
                    cura += 1
                for _ in range(hi):
                    addline(T("+"), B[curb - 1] if curb - 1 < len(B) else b"")
                    curb += 1
            while cura <= oend:
                addline(T(" "), A[cura - 1] if cura - 1 < len(A) else b"")
                cura += 1
                curb += 1
    else:
        add(T("*** ") + dp1 + b"\x8d")
        add(T("--- ") + dp2 + b"\x8d")
        for gs, ge, ost, oend, oc, nst, nend, nc in diff_groups(
                A, B, hunks, ctxn):
            add(T("***************") + b"\x8d")
            add(T("*** ") + maux_bytes(diff_range_c(ost, oc)) +
                T(" ****") + b"\x8d")
            hasd = any(hunks[k][2] > 0 for k in range(gs, ge + 1))
            hasi = any(hunks[k][3] > 0 for k in range(gs, ge + 1))
            if hasd:
                cura = ost
                for gk in range(gs, ge + 1):
                    ha, hb, hd, hi = hunks[gk]
                    while cura <= ha:
                        addline(T("  "), A[cura - 1])
                        cura += 1
                    pfx = T("! ") if (hd > 0 and hi > 0) else T("- ")
                    for _ in range(hd):
                        addline(pfx, A[cura - 1])
                        cura += 1
                while cura <= oend:
                    addline(T("  "), A[cura - 1])
                    cura += 1
            add(T("--- ") + maux_bytes(diff_range_c(nst, nc)) +
                T(" ----") + b"\x8d")
            if hasi:
                curb = nst
                for gk in range(gs, ge + 1):
                    ha, hb, hd, hi = hunks[gk]
                    while curb <= hb:
                        addline(T("  "), B[curb - 1])
                        curb += 1
                    pfx = T("! ") if (hd > 0 and hi > 0) else T("+ ")
                    for _ in range(hi):
                        addline(pfx, B[curb - 1])
                        curb += 1
                while curb <= nend:
                    addline(T("  "), B[curb - 1])
                    curb += 1
    return bytes(out)


def diff_model(args, stdin=b"", files=None, clock=None):
    files = files or {}
    final = {k: bytes(v) for k, v in files.items()}
    parsed = diff_parse_args(list(args))
    if parsed is None:
        return 2, b"", DIFF_USAGE, final
    mode, ctxn, bflag, _rflag, operands = parsed

    def strip_slash(path):
        if len(path) < 2:
            return path
        while len(path) > 1 and path.endswith("/"):
            path = path[:-1]
        return path

    dp1s, dp2s = strip_slash(operands[0]), strip_slash(operands[1])
    dp1, dp2 = maux_bytes(dp1s), maux_bytes(dp2s)
    if len(dp1) == len(dp2) and all(
            ((a ^ b) & 0x5F) == 0 for a, b in zip(dp1, dp2)):
        return 0, b"", b"", final

    def find_file(name):
        seg = name.split("/")[-1].upper()
        for key, value in files.items():
            if key.split("/")[-1].upper() == seg:
                return bytes(value)
        return None

    a_data = find_file(dp1s)
    b_data = find_file(dp2s)
    if a_data is None:
        return 2, b"", T("diff: cannot open ") + dp1 + b"\x8d", final
    if b_data is None:
        return 2, b"", T("diff: cannot open ") + dp2 + b"\x8d", final

    pos = 0
    A, pos, ok = diff_read_side(a_data, pos, [])
    if not ok:
        return 2, b"", T("diff: input too large") + b"\x8d", final
    B, pos, ok = diff_read_side(b_data, pos, [])
    if not ok:
        return 2, b"", T("diff: input too large") + b"\x8d", final
    # Pinned shared-arena defect: file2's first line bytes overwrite the
    # unreserved synthetic NUL after file1's unterminated last line.
    if A and a_data and not a_data.endswith(b"\x8d") and B:
        A[-1] = A[-1] + b_data.split(b"\x8d", 1)[0]
    if (len(A) + 1) * (len(B) + 1) >= DP_MAX_BYTES:
        return 2, b"", T("diff: input too large") + b"\x8d", final
    hunks = diff_hunks(A, B, bflag)
    out = diff_output(mode, ctxn, A, B, hunks, dp1, dp2)
    return (1 if hunks else 0), out, b"", final


# --------------------------------------------------------------------- pr model

TABCH = 0x89
PR_USAGE = maux_bytes(
    "usage: pr [+page] [-column] [-adFmt] [-e[c][n]] [-i[c][n]] "
    "[-h header] [-l lines] [-n[c][w]] [-o offset] [-s[c]] "
    "[-w width] [file...]") + b"\x8d"
PR_MMSG = maux_bytes("pr: -m cannot be used with -column") + b"\x8d"
PR_MAXMSG = maux_bytes("pr: -m takes at most 5 files (fd table)") + b"\x8d"
PR_WIDEMSG = maux_bytes("pr: -w over 254 needs -s") + b"\x8d"
PR_NARROWMSG = maux_bytes("pr: page width too small for the columns") + b"\x8d"
PR_PAGEMSG = maux_bytes(
    "pr: a page of columns does not fit in memory") + b"\x8d"


def pr_parse_dec(s):
    if not s:
        return None
    val = 0
    for ch in s:
        c = ch & 0x7F
        if c < 0x30 or c > 0x39:
            return None
        d = c - 0x30
        if val > 25 or (val == 25 and d >= 6):
            return None
        val = val * 10 + d
    return val


def pr_parse(args):
    o = dict(TFLAG=False, DFLAG=False, HAVEH=False, HAVEN=False,
             OFFSET=0, PAGELEN=66, AFLAG=False, MFLAG=False, FFLAG=False,
             SFLAG=False, EFLAG=False, IFLAG=False, HAVEW=False,
             SEPCH=TABCH, ETABCH=TABCH, EGAP=8, ITABCH=TABCH, IGAP=8,
             NCHAR=TABCH, NWIDTH=5, WIDTH=0, NCOLS=1, NGIVEN=0,
             HEADERBUF=b"", STARTPAGE=1)
    i = 0
    if args and args[0].startswith("+"):
        v = pr_parse_dec(args[0][1:].encode("latin1"))
        if v is not None:
            o["STARTPAGE"] = v
            i = 1
    while i < len(args):
        a = args[i]
        if not a.startswith("-") or a == "-":
            break
        c = a[1]
        rest = a[2:]
        if c == "t":
            o["TFLAG"] = True
            i += 1
            continue
        if c == "d":
            o["DFLAG"] = True
            i += 1
            continue
        if c in "loh":
            if rest != "":
                valstr = rest
                i += 1
            else:
                if i + 1 >= len(args):
                    return None
                valstr = args[i + 1]
                i += 2
            if c == "h":
                o["HEADERBUF"] = maux_bytes(valstr)[:39]
                o["HAVEH"] = True
                continue
            v = pr_parse_dec(valstr.encode("latin1"))
            if v is None:
                return None
            o["PAGELEN" if c == "l" else "OFFSET"] = v
            continue
        if c == "n":
            o["HAVEN"] = True
            if rest == "":
                o["NCHAR"] = TABCH
                o["NWIDTH"] = 5
                i += 1
                continue
            rawrest = maux_bytes(rest)
            if 0x30 <= (rawrest[0] & 0x7F) <= 0x39:
                o["NCHAR"] = TABCH
                valstr = rest
            else:
                o["NCHAR"] = rawrest[0]
                valstr = rest[1:]
            if valstr == "":
                o["NWIDTH"] = 5
            else:
                v = pr_parse_dec(valstr.encode("latin1"))
                if v is None:
                    return None
                o["NWIDTH"] = v
            i += 1
            continue
        if c == "a":
            o["AFLAG"] = True
            i += 1
            continue
        if c == "m":
            o["MFLAG"] = True
            i += 1
            continue
        if c in "Ff":
            o["FFLAG"] = True
            i += 1
            continue
        if c == "s":
            o["SFLAG"] = True
            o["SEPCH"] = maux_bytes(rest)[0] if rest != "" else TABCH
            i += 1
            continue
        if c in "ei":
            rawrest = maux_bytes(rest)
            cgch = 0
            cggap = 0
            if rawrest:
                if 0x30 <= (rawrest[0] & 0x7F) <= 0x39:
                    v = pr_parse_dec(rest.encode("latin1"))
                    if v is None:
                        return None
                    cggap = v
                else:
                    cgch = rawrest[0]
                    tail = rest[1:]
                    if tail != "":
                        v = pr_parse_dec(tail.encode("latin1"))
                        if v is None:
                            return None
                        cggap = v
            if c == "e":
                o["EFLAG"] = True
                o["ETABCH"] = cgch if cgch else TABCH
                o["EGAP"] = cggap if cggap else 8
            else:
                o["IFLAG"] = True
                o["ITABCH"] = cgch if cgch else TABCH
                o["IGAP"] = cggap if cggap else 8
            i += 1
            continue
        if c == "w":
            if rest != "":
                valstr = rest
                i += 1
            else:
                if i + 1 >= len(args):
                    return None
                valstr = args[i + 1]
                i += 2
            v = pr_parse_dec(valstr.encode("latin1"))
            if v is None:
                return None
            o["WIDTH"] = v
            o["HAVEW"] = True
            continue
        if c in "123456789":
            v = pr_parse_dec(a[1:].encode("latin1"))
            if v is None:
                return None
            o["NCOLS"] = v
            if v >= 2:
                o["NGIVEN"] = v
            i += 1
            continue
        return None
    return o, args[i:]


def pr_read_line(data, pos, o):
    if pos >= len(data):
        return None, pos, False
    line = bytearray()
    while True:
        if pos >= len(data):
            if not line:
                return None, pos, False
            return bytes(line), pos, True
        b = data[pos]
        pos += 1
        if b == 0x8D:
            return bytes(line), pos, False
        if o["EFLAG"] and b == o["ETABCH"]:
            if len(line) < 200:
                line.append(0xA0)
            if len(line) >= 200:
                continue
            gap = o["EGAP"]
            rem = len(line)
            while rem >= gap:
                rem -= gap
            while rem != 0:
                if len(line) < 200:
                    line.append(0xA0)
                if len(line) >= 200:
                    break
                rem = len(line)
                while rem >= gap:
                    rem -= gap
            continue
        if len(line) < 200:
            line.append(b)


class Emitter:
    def __init__(self, o):
        self.o = o
        self.out = bytearray()
        self.outcol = 0
        self.pendsp = 0

    def emit_begin(self):
        self.outcol = self.o["OFFSET"] & 0xFF
        self.pendsp = 0

    def emdist(self):
        emd = self.outcol
        while emd >= self.o["IGAP"]:
            emd -= self.o["IGAP"]
        return (self.o["IGAP"] - emd) & 0xFF

    def emflush(self):
        while self.pendsp:
            if self.pendsp < 2:
                self.out.append(0xA0)
                self.outcol = (self.outcol + 1) & 0xFF
                self.pendsp -= 1
                continue
            dist = self.emdist()
            if dist <= self.pendsp:
                self.out.append(self.o["ITABCH"])
                self.outcol = (self.outcol + dist) & 0xFF
                self.pendsp -= dist
            else:
                self.out.append(0xA0)
                self.outcol = (self.outcol + 1) & 0xFF
                self.pendsp -= 1

    def emch(self, b):
        if b == 0xA0 and self.o["IFLAG"]:
            self.pendsp = (self.pendsp + 1) & 0xFF
            return
        self.emflush()
        self.out.append(b)
        if b == 0x89:
            self.outcol = ((self.outcol & 0xF8) + 8) & 0xFF
        else:
            self.outcol = (self.outcol + 1) & 0xFF

    def empadto(self, target):
        while ((self.outcol + self.pendsp) & 0xFF) < target:
            self.emch(0xA0)

    def emcr(self):
        self.pendsp = 0
        self.out.append(0x8D)

    def emnum(self, val):
        digits = maux_bytes(str(val))
        pad = self.o["NWIDTH"] - len(digits)
        if pad > 0:
            for _ in range(pad):
                self.emch(0xA0)
        for d in digits:
            self.emch(d)
        self.emch(self.o["NCHAR"])

    def emit_text(self, text):
        for b in text:
            self.emch(b)


def pr_putofs(out, o):
    out.extend(b"\xa0" * (o["OFFSET"] & 0xFF))


def pr_date(hdate, htime):
    if (hdate & 0xFFFF) == 0:
        return T("??? ??")
    day = hdate & 0x1F
    month = (hdate >> 5) & 0x0F
    yr7 = (hdate >> 9) & 0x7F
    hour = (htime >> 8) & 0xFF
    minute = htime & 0xFF
    months = ["Jan", "Feb", "Mar", "Apr", "May", "Jun",
              "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"]
    mon = months[month - 1] if 1 <= month <= 12 else months[0]
    yr = (1900 if yr7 >= 78 else 2000) + yr7
    return maux_bytes("%s %2d %02d:%02d %d" %
                      (mon, day, hour, minute, yr))


def pr_header(out, o, page, name_bytes, hdate, htime):
    for line in range(5):
        pr_putofs(out, o)
        if line == 2:
            out.extend(pr_date(hdate, htime))
            out.append(0xA0)
            out.extend(o["HEADERBUF"] if o["HAVEH"] else name_bytes)
            out.extend(T(" Page "))
            out.extend(maux_bytes(str(page)))
            out.append(0x8D)
        else:
            out.append(0x8D)


def pr_pgend(out, o, pad):
    if o["FFLAG"]:
        out.append(0x8C)
    else:
        for _ in range(pad & 0xFF):
            pr_putofs(out, o)
            out.append(0x8D)


def pr_visible(o, efft, page):
    return True if efft else page >= o["STARTPAGE"]


def pr_effective(o):
    return o["TFLAG"] or o["PAGELEN"] < 11


def pr_clock(clock):
    if not clock:
        return 0, 0
    bs = bytes.fromhex(clock)
    while len(bs) < 4:
        bs += b"\x00"
    return bs[0] | (bs[1] << 8), bs[2] | (bs[3] << 8)


def pr_rows(o, cells, rows, lineno, mflag=False, mexist=None, mlines=None):
    out = bytearray()
    em = Emitter(o)
    for r in range(rows):
        pr_putofs(out, o)
        em.emit_begin()
        if mflag:
            if o["HAVEN"]:
                em.emnum(lineno)
            lastcol = 0
            for coli in range(o["NCOLS"]):
                if not mexist[coli]:
                    continue
                if coli != lastcol:
                    if o["SFLAG"]:
                        for _ in range(coli - lastcol):
                            em.emch(o["SEPCH"])
                    else:
                        em.empadto((o["OFFSET"] +
                                    coli * o["STRIDE"]) & 0xFF)
                    lastcol = coli
                em.emit_text(mlines[coli][r])
        else:
            if o["AFLAG"]:
                rowidx = r * o["NCOLS"]
                colstep = 1
            else:
                rowidx = r
                colstep = rows
            lastcol = 0
            for coli in range(o["NCOLS"]):
                idx = rowidx + coli * colstep
                if idx >= len(cells):
                    continue
                if coli != lastcol:
                    if o["SFLAG"]:
                        for _ in range(coli - lastcol):
                            em.emch(o["SEPCH"])
                    else:
                        em.empadto((o["OFFSET"] +
                                    coli * o["STRIDE"]) & 0xFF)
                    lastcol = coli
                if o["HAVEN"]:
                    em.emnum(lineno + idx)
                em.emit_text(cells[idx])
        em.emcr()
        out.extend(em.out)
        em.out.clear()
        if o["DFLAG"]:
            out.append(0x8D)
    return bytes(out)


def pr_single(data, o, name_bytes, hdate, htime):
    out = bytearray()
    em = Emitter(o)
    efft = pr_effective(o)
    page = 1
    lineno = 1
    bodycnt = 0
    bodycap = o["PAGELEN"] - 10
    pos = 0
    while True:
        line, pos, rleof = pr_read_line(data, pos, o)
        if line is None:
            break
        if not efft and bodycnt == 0 and pr_visible(o, efft, page):
            pr_header(out, o, page, name_bytes, hdate, htime)
        if pr_visible(o, efft, page):
            pr_putofs(out, o)
            em.emit_begin()
            if o["HAVEN"]:
                em.emnum(lineno)
            lineno = (lineno + 1) & 0xFFFF
            em.emit_text(line)
            em.emcr()
            out.extend(em.out)
            em.out.clear()
            if o["DFLAG"]:
                out.append(0x8D)
        elif o["HAVEN"]:
            lineno = (lineno + 1) & 0xFFFF
        bodycnt += 1
        if not efft and bodycnt >= bodycap:
            if pr_visible(o, efft, page):
                pr_pgend(out, o, o["PAGELEN"] - 5 - bodycnt)
            bodycnt = 0
            page += 1
        if rleof:
            break
    if not efft and bodycnt != 0 and pr_visible(o, efft, page):
        pr_pgend(out, o, o["PAGELEN"] - 5 - bodycnt)
    return bytes(out)


def pr_columns(data, o, name_bytes, hdate, htime):
    out = bytearray()
    efft = pr_effective(o)
    page = 1
    lineno = 1
    cap = o["CAPLN"]
    avail = o["AVAILN"]
    pos = 0
    while True:
        cells = []
        fill_eof = False
        while len(cells) < cap:
            line, pos2, rleof = pr_read_line(data, pos, o)
            if line is None:
                fill_eof = True
                break
            pos = pos2
            cells.append(line[:avail])
            if rleof:
                fill_eof = True
                break
        if not cells:
            break
        rows = (len(cells) + o["NCOLS"] - 1) // o["NCOLS"]
        if pr_visible(o, efft, page):
            if not efft:
                pr_header(out, o, page, name_bytes, hdate, htime)
            out.extend(pr_rows(o, cells, rows, lineno))
            if not efft:
                pb_pad = rows * (2 if o["DFLAG"] else 1)
                pr_pgend(out, o, o["PAGELEN"] - 5 - pb_pad)
        lineno = (lineno + len(cells)) & 0xFFFF
        page += 1
        if fill_eof:
            break
    return bytes(out)


def pr_merge(datas, o, hdate, htime):
    out = bytearray()
    efft = pr_effective(o)
    rowscap = o["ROWSCAP"]
    avail = o["AVAILN"]
    states = []
    for d in datas:
        if d is None:
            states.append(dict(done=True, data=b"", pos=0))
        else:
            states.append(dict(done=False, data=d, pos=0))
    page = 1
    lineno = 1
    bodycnt = 0
    while True:
        anycell = False
        cells = [None] * len(states)
        for k, st in enumerate(states):
            if st["done"]:
                continue
            line, pos2, rleof = pr_read_line(st["data"], st["pos"], o)
            if line is None:
                st["done"] = True
                continue
            st["pos"] = pos2
            cells[k] = line[:avail]
            anycell = True
            if rleof:
                st["done"] = True
        if not anycell:
            break
        if not efft and bodycnt == 0 and pr_visible(o, efft, page):
            pr_header(out, o, page, b"", hdate, htime)
        if pr_visible(o, efft, page):
            mexist = [c is not None for c in cells]
            mlines = [[c if c is not None else b""] for c in cells]
            out.extend(pr_rows(o, None, 1, lineno, mflag=True,
                               mexist=mexist, mlines=mlines))
        lineno = (lineno + 1) & 0xFFFF
        bodycnt += 1
        if not efft and bodycnt >= rowscap:
            if pr_visible(o, efft, page):
                pb_pad = bodycnt * (2 if o["DFLAG"] else 1)
                pr_pgend(out, o, o["PAGELEN"] - 5 - pb_pad)
            bodycnt = 0
            page += 1
    if not efft and bodycnt != 0 and pr_visible(o, efft, page):
        pb_pad = bodycnt * (2 if o["DFLAG"] else 1)
        pr_pgend(out, o, o["PAGELEN"] - 5 - pb_pad)
    return bytes(out)


def pr_model(args, stdin=b"", files=None, clock=None):
    files = files or {}
    final = {k: bytes(v) for k, v in files.items()}
    parsed = pr_parse(list(args))
    if parsed is None:
        return 2, b"", PR_USAGE, final
    o, operands = parsed
    if o["MFLAG"] and o["NGIVEN"] != 0:
        return 1, b"", PR_MMSG, final
    if o["MFLAG"]:
        nfiles = len(operands)
        if nfiles == 0:
            ncols = 1
        elif nfiles > 8:
            return 1, b"", PR_MAXMSG, final
        else:
            ncols = nfiles
        real = sum(1 for k in range(min(ncols, len(operands)))
                   if operands[k] != "-")
        if real > 5:
            return 1, b"", PR_MAXMSG, final
        o["NCOLS"] = ncols
    ncols = o["NCOLS"]
    if ncols >= 2:
        o["IFLAG"] = True
    efft = pr_effective(o)
    rowscap = o["PAGELEN"] if efft else o["PAGELEN"] - 10
    if o["DFLAG"]:
        rowscap //= 2
    if rowscap == 0:
        rowscap = 1
    o["ROWSCAP"] = rowscap
    if not o["MFLAG"] and ncols < 2:
        o["TW"] = o["STRIDE"] = o["AVAIL0"] = o["AVAILN"] = 0
        o["CAPLN"] = 0
    else:
        if o["HAVEW"]:
            width = o["WIDTH"]
        elif o["SFLAG"]:
            width = 512
        else:
            width = 72
        if not o["SFLAG"] and width >= 255:
            return 1, b"", PR_WIDEMSG, final
        dv = width - (ncols - 1)
        tw = dv // ncols if dv >= ncols else 0
        if tw == 0:
            return 1, b"", PR_NARROWMSG, final
        o["TW"] = tw
        o["STRIDE"] = tw + 1
        numpfx = 0
        if o["HAVEN"]:
            if o["NCHAR"] == TABCH:
                numpfx = ((o["NWIDTH"] + 8) & 0xFF) & 0xF8
            else:
                numpfx = (o["NWIDTH"] + 1) & 0xFF
        o["NUMPFX"] = numpfx
        d = tw - numpfx
        avail0 = d if 0 < d <= tw else 1
        o["AVAIL0"] = avail0
        o["AVAILN"] = avail0 if (not o["MFLAG"] and o["HAVEN"]) else tw
        if not o["MFLAG"]:
            cap = rowscap * ncols
            if cap > 1024:
                return 1, b"", PR_PAGEMSG, final
            o["CAPLN"] = cap
        else:
            o["CAPLN"] = 0
    hdate, htime = pr_clock(clock)
    err = bytearray()
    exitcode = 0

    def find_file(name):
        seg = name.split("/")[-1].upper()
        for key, value in files.items():
            if key.split("/")[-1].upper() == seg:
                return bytes(value)
        return None

    if o["MFLAG"]:
        datas = []
        if not operands:
            datas = [stdin]
        else:
            for k in range(ncols):
                if k >= len(operands):
                    datas.append(stdin)
                    continue
                name = operands[k]
                if name == "-":
                    datas.append(stdin)
                    continue
                found = find_file(name)
                if found is None:
                    err.extend(T("pr: cannot open ") + maux_bytes(name) +
                               b"\x8d")
                    exitcode = 1
                    datas.append(None)
                else:
                    datas.append(found)
        out = pr_merge(datas, o, hdate, htime)
        return exitcode, out, bytes(err), final
    out = bytearray()
    for op in (operands if operands else [None]):
        if op is None:
            data = stdin
            name_bytes = b""
            fdate, ftime = hdate, htime
        else:
            name_bytes = maux_bytes(op)
            found = find_file(op)
            if found is None:
                err.extend(T("pr: cannot open ") + name_bytes + b"\x8d")
                exitcode = 1
                continue
            data = found
            fdate, ftime = 0, 0
        if ncols >= 2:
            out.extend(pr_columns(data, o, name_bytes, fdate, ftime))
        else:
            out.extend(pr_single(data, o, name_bytes, fdate, ftime))
    return exitcode, bytes(out), bytes(err), final


MODELS = {"diff": diff_model, "pr": pr_model}


# --------------------------------------------------------------- self-check

def self_check_models():
    # diff: literal normal/unified/context/-e pins and parser/limit rules.
    A = T("a\nb\nc\n")
    B = T("a\nx\nc\n")
    files = {"a": A, "b": B}
    eq("diff default pin", diff_model(["a", "b"], files=files)[:3],
       (1, maux_bytes("2c2\n< b\n---\n> x\n"), b""))
    eq("diff -u pin", diff_model(["-u", "a", "b"], files=files)[:3],
       (1, maux_bytes("--- a\n+++ b\n@@ -1,3 +1,3 @@\n a\n-b\n+x\n c\n"),
        b""))
    eq("diff -c pin", diff_model(["-c", "a", "b"], files=files)[:3],
       (1, maux_bytes("*** a\n--- b\n***************\n"
                      "*** 1,3 ****\n  a\n! b\n  c\n"
                      "--- 1,3 ----\n  a\n! x\n  c\n"), b""))
    eq("diff -e pin", diff_model(["-e", "a", "b"], files=files)[:3],
       (1, maux_bytes("2c\nx\n.\n"), b""))
    eq("diff identical", diff_model(["a", "a2"],
       files={"a": A, "a2": A})[:3], (0, b"", b""))
    eq("diff no-open same path",
       diff_model(["missing", "MISSING"])[:3], (0, b"", b""))
    eq("diff usage", diff_model(["-u", "a"])[:3], (2, b"", DIFF_USAGE))
    eq("diff -b trailing ws",
       diff_model(["-b", "a", "b"],
                  files={"a": T("a \t\n"), "b": T("a\n")})[0], 0)
    eq("diff -b run faces none",
       diff_model(["-b", "a", "b"],
                  files={"a": T("a b\n"), "b": T("ab\n")})[0], 1)
    eq("diff 120-line cap",
       diff_model(["a", "b"],
                  files={"a": T("x\n" * 121), "b": T("x\n")})[:3],
       (2, b"", T("diff: input too large") + b"\x8d"))
    eq("diff DP 10000 cap",
       diff_model(["a", "b"],
                  files={"a": T("x\n" * 99), "b": T("x\n" * 99)})[:3],
       (2, b"", T("diff: input too large") + b"\x8d"))
    eq("diff arena 6000 cap",
       diff_model(["a", "b"],
                  files={"a": T("x" * 5998 + "\n"),
                         "b": T("y\n")})[:3],
       (2, b"", T("diff: input too large") + b"\x8d"))
    bug = diff_model(["a", "b"],
                     files={"a": T("a\nb"), "b": T("a\nc\n")})
    check(T("< ba") + b"\x8d" in bug[1],
          "pinned unterminated file1 tail must absorb file2 first line")
    check(diff_model(["-U256", "a", "b"], files=files)[0] == 1 and
          diff_model(["-Ux", "a", "b"], files=files)[:3] ==
          (2, b"", DIFF_USAGE), "diff width parse/clamp self-check")

    # pr: usage, passthrough, numbering, headers/clock, columns, merge,
    # width/geometry errors, and the pinned dash/merge quirks.
    eq("pr usage", pr_model(["-x"])[:3], (2, b"", PR_USAGE))
    eq("pr -t passthrough", pr_model(["-t"], stdin=T("one\ntwo\n"))[:3],
       (0, T("one\ntwo\n"), b""))
    eq("pr unterminated", pr_model(["-t"], stdin=T("abc"))[:3],
       (0, T("abc") + b"\x8d", b""))
    eq("pr cap200", pr_model(["-t"], stdin=T("x" * 205 + "\n"))[:3],
       (0, T("x" * 200 + "\n"), b""))
    eq("pr -n:3 pin",
       pr_model(["-t", "-n:3"], stdin=T("x\ny\n"))[:3],
       (0, maux_bytes("  1:x\n  2:y\n"), b""))
    eq("pr -e colon gap pin",
       pr_model(["-t", "-e:4"], stdin=T("a:b:c\n"))[:3],
       (0, T("a   b   c\n"), b""))
    eq("pr -i pin",
       pr_model(["-t", "-i"], stdin=T("abcdefg  x\na b   \n"))[:3],
       (0, bytes([0xE1, 0xE2, 0xE3, 0xE4, 0xE5, 0xE6, 0xE7,
                  0x89, 0xA0, 0xF8, 0x8D]) +
        T("a b\n"), b""))
    rc, out, err, _ = pr_model([], stdin=T("x\n"), clock="9935220c")
    check(rc == 0 and err == b"" and
          T("Dec 25 12:34 2026  Page 1") + b"\x8d" in out and
          out.count(b"\x8d") == 66,
          "pr default page header/clock/padding pin")
    eq("pr -d -o2 pin",
       pr_model(["-t", "-o2", "-d"], stdin=T("x\ny\n"))[:3],
       (0, maux_bytes("  x\n\n  y\n\n"), b""))
    eq("pr -2 columns pin",
       pr_model(["-t", "-2"], stdin=T("a\nb\nc\n"))[:3],
       (0, T("a\t\t\t\t    c\nb\n"), b""))
    eq("pr -2 -s: pin",
       pr_model(["-t", "-2", "-s:"], stdin=T("a\nb\nc\n"))[:3],
       (0, T("a:c\nb\n"), b""))
    eq("pr width error", pr_model(["-2", "-w", "255"],
       stdin=T("x\n"))[:3], (1, b"", PR_WIDEMSG))
    eq("pr -m -2 error", pr_model(["-m", "-2"])[:3],
       (1, b"", PR_MMSG))
    eq("pr -m merge pin",
       pr_model(["-m", "-t", "-s:", "a", "b"],
                files={"a": T("a1\na2\n"), "b": T("b1\n")})[:3],
       (0, T("a1:b1\na2\n"), b""))
    eq("pr dash file pin",
       pr_model(["-t", "-"])[:3],
       (1, b"", T("pr: cannot open -") + b"\x8d"))
    eq("pr junk suffix pin",
       pr_model(["-tx"], stdin=T("x\n"))[:3],
       pr_model(["-t"], stdin=T("x\n"))[:3])


# ------------------------------------------------------------------ guest

class Guest:
    def __init__(self, bins, harness, work):
        self.bins = bins
        self.harness = harness
        self.work = work
        self.runs = 0
        self.seq = 0

    def run(self, tool, args, stdin=b"", files=None, clock=None):
        self.seq += 1
        self.runs += 1
        d = self.work / ("r%04d-%s" % (self.seq, tool))
        d.mkdir()
        (d / "stdin").write_bytes(stdin)
        cmd = [
            str(self.harness), str(self.bins[tool]), str(d / "stdin"),
            str(d / "stdout"), str(d / "stderr"), str(MAX_CYCLES),
        ]
        for a in [tool] + list(args):
            cmd += ["--arg", a]
        if clock:
            cmd += ["--clock", clock]
        for name, data in sorted((files or {}).items()):
            p = d / ("r_" + name)
            p.write_bytes(data)
            cmd += ["--rfile", "%s=%s" % (name, p)]
        dumpdir = d / "dump"
        dumpdir.mkdir()
        cmd += ["--dumpdir", str(dumpdir)]
        env = dict(os.environ)
        for key in ("CMDSIM_TRACE", "CMDSIM_BINDIR"):
            env.pop(key, None)
        env["CMDSIM_STDIN_PIPE"] = "1"
        r = subprocess.run(cmd, capture_output=True, timeout=120, env=env)
        lines = r.stderr.decode("latin1", "replace").splitlines()
        rx = re.compile(
            r"^cmdsim: cycles=(\d+) syscalls=(\d+) status=(-?\d+) "
            r"final_pc=[0-9A-F]{4}$")
        if len(lines) != 1 or not rx.match(lines[0]):
            raise Failure("%s %r harness stderr unexpected: %r" %
                          (tool, list(args), lines))
        m = rx.match(lines[0])
        cycles = int(m.group(1))
        status = int(m.group(3))
        if r.returncode != status or status < 0 or cycles >= MAX_CYCLES:
            raise Failure("%s %r harness status=%d rc=%d cycles=%d" %
                          (tool, list(args), status, r.returncode, cycles))
        out = (d / "stdout").read_bytes() if (d / "stdout").exists() else b""
        err = (d / "stderr").read_bytes() if (d / "stderr").exists() else b""
        files_out = {}
        for p in sorted(dumpdir.iterdir()):
            if p.is_file():
                files_out[p.name] = p.read_bytes()
        return Result(status, out, err, files_out, cycles)


def run_checked(g, tool, args, stdin=b"", files=None, clock=None):
    files = files or {}
    res = g.run(tool, list(args), stdin=stdin, files=files, clock=clock)
    mrc, mout, merr, mfiles = MODELS[tool](
        list(args), stdin=stdin, files=files, clock=clock)
    eq("%s %r exit status" % (tool, list(args)), res.rc, mrc)
    eq("%s %r stdout" % (tool, list(args)), res.out, mout)
    eq("%s %r stderr" % (tool, list(args)), res.err, merr)
    eq("%s %r final files" % (tool, list(args)), res.files, mfiles)
    return res


# --------------------------------------------------------------- @case runner

CASES = []


def case(name, tool):
    def wrap(fn):
        CASES.append((name, tool, fn))
        return fn
    return wrap


@case("provenance: shipped /bin/{diff,pr}", "all")
def _(g):
    for t in TOOLS:
        raw = g.bins[t].read_bytes()
        sha = hashlib.sha256(raw).hexdigest()
        size, want = PINNED[t]
        check(len(raw) == size and sha == want,
              "/bin/%s provenance mismatch: size=%d sha256=%s" %
              (t, len(raw), sha))
        print("  provenance /bin/%-4s size=%-5d sha256=%s" %
              (t, len(raw), sha))
    check(g.runs == 0, "provenance case is host-only")


@case("diff: option grammar, clusters, widths, last-one-wins, usage", "diff")
def _(g):
    A = T("a\nb\nc\nd\n")
    B = T("a\nX\nc\nd\n")
    files = {"a": A, "b": B}
    bad_args = (
        [], ["a"], ["a", "b", "extra"], ["-x", "a", "b"],
        ["--help", "a", "b"], ["-U", "a", "b"],
        ["-Ux", "a", "b"], ["-C", "1x", "a", "b"],
        ["-U", "-1", "a", "b"], ["-u", "--bad", "a", "b"],
    )
    for args in bad_args:
        r = run_checked(g, "diff", args, files=files)
        check(r.rc == 2 and r.out == b"" and r.err == DIFF_USAGE,
              "diff usage pin %r" % (args,))
    # Attached/separate U/C, saturation/clamp, and cluster order.
    for args in (
        ["-u", "a", "b"], ["-uu", "a", "b"], ["-U1", "a", "b"],
        ["-U", "1", "a", "b"], ["-uU0", "a", "b"],
        ["-U256", "a", "b"], ["-U239", "a", "b"],
        ["-C2", "a", "b"], ["-C", "2", "a", "b"],
        ["-cU2", "a", "b"], ["-uC1", "a", "b"],
        ["-u", "-c", "a", "b"], ["-c", "-u", "a", "b"],
        ["-U0", "-c", "-U2", "a", "b"],
        ["-ucbr", "a", "b"], ["-r", "a", "b"],
    ):
        r = run_checked(g, "diff", args, files=files)
        check(r.rc == 1, "diff option fixture must differ: %r" % (args,))
    eq("diff cluster -uu equals -u",
       run_checked(g, "diff", ["-uu", "a", "b"], files=files).out,
       run_checked(g, "diff", ["-u", "a", "b"], files=files).out)
    eq("diff attached -U1 equals -U 1",
       run_checked(g, "diff", ["-U1", "a", "b"], files=files).out,
       run_checked(g, "diff", ["-U", "1", "a", "b"], files=files).out)
    eq("diff -u -c last wins",
       run_checked(g, "diff", ["-u", "-c", "a", "b"], files=files).out,
       run_checked(g, "diff", ["-c", "a", "b"], files=files).out)
    eq("diff -c -u last wins",
       run_checked(g, "diff", ["-c", "-u", "a", "b"], files=files).out,
       run_checked(g, "diff", ["-u", "a", "b"], files=files).out)
    # `--` ends options: leading-dash and bare `-` file operands.
    dash_files = {"-u": T("one\n"), "b": T("two\n"), "-": T("dash\n")}
    r = run_checked(g, "diff", ["--", "-u", "b"], files=dash_files)
    check(r.rc == 1 and T("< one") + b"\x8d" in r.out,
          "-- must pass through leading-dash filename")
    r = run_checked(g, "diff", ["-", "b"], files=dash_files)
    check(r.rc == 1 and T("< dash") + b"\x8d" in r.out,
          "bare - is a file operand, never stdin")
    for args in (["-", "b"], ["-u", "b"]):
        r = run_checked(g, "diff", args, files={"b": T("b\n")})
        if args[0] == "-":
            check(r.rc == 2 and T("diff: cannot open -") +
                  b"\x8d" == r.err, "missing - operand open error")


@case("diff: normal add/delete/change, multi-hunk and raw line bytes", "diff")
def _(g):
    # Mixed add, delete, change, blank lines and harmless 0x8A/0x0D/0x0A
    # bytes: only $8D splits lines, all other bytes stay line content.
    a = (T("\nalpha\n") + b"\xe2\x0a\xe3\x0d\x0a\xe4\x8d" +
         T("\nomega\nlast\n"))
    b = (T("\nALPHA\nalpha\n") + b"\xe2\x0aX\xe3\x0d\x0a\xe4\x8d" +
         T("\nomega\n"))
    files = {"a": a, "b": b}
    r = run_checked(g, "diff", ["a", "b"], files=files)
    check(r.rc == 1 and all(tag in r.out for tag in (
        T("1a2"), T("3c4"), T("6d6"), T("---"),
        T("> ALPHA"), T("< last"))),
          "normal diff fixture must exercise add/change/delete")
    # Multi-hunk fixture with separated regions and a pure insertion.
    a2 = T("".join("L%d\n" % i for i in range(1, 13)))
    b2 = T("".join((("L%d\n" % i) if i not in (3, 8) else "X%d\n" % i)
                   for i in range(1, 13)))
    r2 = run_checked(g, "diff", ["a", "b"], files={"a": a2, "b": b2})
    check(r2.rc == 1 and r2.out.count(T("---")) == 2,
          "multi-hunk change has two separators")
    # Pure insertion / pure deletion and empty files.
    for a3, b3 in (
        (T("a\nb\n"), T("a\nx\nb\n")),
        (T("a\nx\nb\n"), T("a\nb\n")),
        (b"", T("x\n")),
        (T("x\n"), b""),
        (b"", b""),
    ):
        run_checked(g, "diff", ["a", "b"], files={"a": a3, "b": b3})
    # Same/identical and case-insensitive same-path short circuit.
    run_checked(g, "diff", ["same", "same"], files={"same": T("x\n")})
    run_checked(g, "diff", ["same", "SAME"], files={"same": T("x\n")})
    run_checked(g, "diff", ["missing", "MISSING"])
    # Open failures on either side, trailing slash stripping in message.
    r = run_checked(g, "diff", ["missing/", "b"],
                    files={"b": T("b\n")})
    check(r.rc == 2 and r.err == T("diff: cannot open missing") + b"\x8d",
          "trailing slash stripped in open error")
    r = run_checked(g, "diff", ["a", "missing"],
                    files={"a": T("a\n")})
    check(r.rc == 2 and r.err == T("diff: cannot open missing") + b"\x8d",
          "second operand open error names operand")


@case("diff: -e reverse ed script, -u/-c grouping and ranges", "diff")
def _(g):
    # 12-line fixture with changes at 3 and 8: default context3 merges
    # the two hunks (gap 4 <= 6); -U1 splits them (gap 4 > 2).
    A = T("".join("L%d\n" % i for i in range(1, 13)))
    B = T("".join(("L%d\n" % i) if i not in (3, 8) else "X%d\n" % i
                  for i in range(1, 13)))
    files = {"a": A, "b": B}
    for args in (
        ["-e", "a", "b"], ["-c", "a", "b"], ["-u", "a", "b"],
        ["-u", "-U1", "a", "b"], ["-c", "-C1", "a", "b"],
        ["-u", "-U0", "a", "b"], ["-u", "-U2", "a", "b"],
        ["-U120", "a", "b"], ["-C120", "a", "b"],
    ):
        run_checked(g, "diff", args, files=files)
    u = run_checked(g, "diff", ["-u", "a", "b"], files=files)
    check(u.out.count(T("@@ -")) == 1,
          "default context3 must merge gap4 into one unified hunk")
    u1 = run_checked(g, "diff", ["-u", "-U1", "a", "b"], files=files)
    check(u1.out.count(T("@@ -")) == 2,
          "-U1 must split gap4 into two unified hunks")
    e = run_checked(g, "diff", ["-e", "a", "b"], files=files)
    check(e.out.endswith(T(".") + b"\x8d") and
          e.out.count(T(".") + b"\x8d") == 2 and
          e.out.index(T("8c")) < e.out.index(T("3c")),
          "-e must reverse hunks and terminate each body with dot")
    c = run_checked(g, "diff", ["-c", "a", "b"], files=files)
    check(c.out.count(T("***************") + b"\x8d") == 1 and
          T("! L3") in c.out and T("! X3") in c.out and
          T("  L1") in c.out,
          "context change fixture uses ! markers")
    # Pure insertion / pure deletion / empty-side context formats:
    # omitted section body, zero-count ranges (0,0 / n,0), and pure +/-.
    for a2, b2 in (
        (T("a\nb\n"), T("a\nx\nb\n")),
        (T("a\nx\nb\n"), T("a\nb\n")),
        (b"", T("x\n")),
        (T("x\n"), b""),
    ):
        for args in (["-u", "-U0", "a", "b"], ["-u", "a", "b"],
                     ["-c", "-C0", "a", "b"], ["-c", "a", "b"],
                     ["-e", "a", "b"]):
            run_checked(g, "diff", args, files={"a": a2, "b": b2})
    cu = run_checked(g, "diff", ["-u", "-U0", "a", "b"],
                     files={"a": T("a\nb\n"), "b": T("a\nx\nb\n")})
    check(T("@@ -1,0 +2 @@") in cu.out, "zero-count unified range pin")
    empty_u = run_checked(g, "diff", ["-u", "a", "b"],
                          files={"a": b"", "b": T("x\n")})
    check(T("@@ -0,0 +1 @@") in empty_u.out,
          "empty-file unified range pin")
    empty_c = run_checked(g, "diff", ["-c", "a", "b"],
                          files={"a": b"", "b": T("x\n")})
    check(T("*** 0 ****") in empty_c.out and
          T("--- 1 ----") in empty_c.out,
          "empty-file context range pin")


@case("diff: -b whitespace equivalence rules", "diff")
def _(g):
    # Trailing spaces/tabs equivalent; internal runs equivalent to runs;
    # run vs no-run and leading run vs none are different.
    pairs = (
        (T("a \t\n"), T("a\n"), 0),
        (T("a  b\n"), T("a\tb\n"), 0),
        (T(" \t\n"), T("\n"), 0),
        (T("a b\n"), T("ab\n"), 1),
        (T("a b\n"), T("a  b\n"), 0),
        (T(" a\n"), T("a\n"), 1),
        (T("a \n"), T("a b\n"), 1),
        (T("a\tb\t c  \n"), T("a b c\n"), 0),
    )
    for idx, (a, b, rc) in enumerate(pairs):
        r = run_checked(g, "diff", ["-b", "a", "b"],
                        files={"a": a, "b": b})
        eq("diff -b pair %d rc" % idx, r.rc, rc)
    # Without -b the same trailing-whitespace pair is a change.
    r = run_checked(g, "diff", ["a", "b"],
                    files={"a": T("a \t\n"), "b": T("a\n")})
    check(r.rc == 1, "without -b trailing whitespace must differ")


@case("diff: line/arena/DP limits and unterminated-tail pin", "diff")
def _(g):
    OOM = T("diff: input too large") + b"\x8d"
    for args, files, rc in (
        (["a", "b"], {"a": T("x\n" * 121), "b": T("x\n")}, 2),
        (["a", "b"], {"a": T("x\n"), "b": T("x\n" * 121)}, 2),
        (["a", "b"], {"a": T("x\n" * 120),
                      "b": T("x\n" * 120)}, 2),  # 121*121 DP cap
        (["a", "b"], {"a": T("x\n" * 99),
                      "b": T("x\n" * 99)}, 2),   # 10000 DP cap
        (["a", "b"], {"a": T("x\n" * 98),
                      "b": T("x\n" * 98)}, 0),   # 9801 under cap
        (["a", "b"], {"a": T("x" * 5998 + "\n"),
                      "b": T("y\n")}, 2),        # total arena 6000?
        (["a", "b"], {"a": T("x" * 5996 + "\n"),
                      "b": T("y\n")}, 1),
    ):
        r = run_checked(g, "diff", args, files=files)
        eq("diff limit rc %r" % (list(files["a"][:4]),), r.rc, rc)
        if rc == 2:
            eq("diff limit stderr", r.err, OOM)
        elif rc == 0:
            eq("diff limit stdout", r.out, b"")
    # Unterminated final line cases: B-side tail is normal; A-side tail
    # with nonempty B is the pinned shared-arena defect.
    r = run_checked(g, "diff", ["a", "b"],
                    files={"a": T("a\nb\n"), "b": T("a\nc")})
    check(r.rc == 1 and T("> c") + b"\x8d" in r.out,
          "unterminated B final line must compare normally")
    r = run_checked(g, "diff", ["a", "b"],
                    files={"a": T("a\nb"), "b": T("a\nc\n")})
    check(r.rc == 1 and T("< ba") + b"\x8d" in r.out,
          "pinned DIFF-UNTERM-SHARED-ARENA bytes")
    r = run_checked(g, "diff", ["a", "b"],
                    files={"a": T("a\nb"), "b": b""})
    check(r.rc == 1 and T("< b") + b"\x8d" in r.out,
          "unterminated A against empty B has no absorption")
    r = run_checked(g, "diff", ["-u", "a", "b"], files={
        "a": bytes([0xE1, 0x0A, 0xE2]) + b"\x8d",
        "b": bytes([0xE1, 0x0A, 0xE2]) + b"\x8d",
    })
    eq("diff literal LF byte not a delimiter", r.rc, 0)


@case("pr: parser usage, attached/separate values, 8-bit/junk quirks", "pr")
def _(g):
    f = {"a": T("x\ny\n")}
    bad_args = (
        ["-x", "a"], ["--help", "a"], ["--", "a"], ["-0", "a"],
        ["-?", "a"], ["-l"], ["-o"], ["-w"], ["-h"],
        ["-l", "a"], ["-o", "a"], ["-w", "a"],
        ["-l", "x", "a"], ["-l", "256", "a"],
        ["-l", "", "a"], ["-o", "-1", "a"], ["-o", "256", "a"],
        ["-w", "1x", "a"], ["-n:256", "a"], ["-n9x", "a"],
        ["-e:256", "a"], ["-e:2x", "a"], ["-i9x", "a"],
        ["-s", "a"],  # -s takes no value; a is a file (valid below)
    )
    for args in bad_args[:-1]:
        r = run_checked(g, "pr", args, files=f)
        check(r.rc == 2 and r.out == b"" and r.err == PR_USAGE,
              "pr usage pin %r" % (args,))
    # -s with no attached arg is valid and a is the file operand.
    r = run_checked(g, "pr", ["-s", "a"], files=f)
    check(r.rc == 0, "-s takes optional attached char only")
    # Attached/separate equivalence for value-taking options.
    pairs = (
        (["-t", "-l15", "a"], ["-t", "-l", "15", "a"]),
        (["-t", "-o2", "a"], ["-t", "-o", "2", "a"]),
        (["-t", "-hTITLE", "a"], ["-t", "-h", "TITLE", "a"]),
        (["-t", "-2", "-w20", "a"], ["-t", "-2", "-w", "20", "a"]),
    )
    for x, y in pairs:
        rx = run_checked(g, "pr", x, files=f)
        ry = run_checked(g, "pr", y, files=f)
        eq("pr attached/separate %r" % (x,), rx.out, ry.out)
    # Full 8-bit decimal range and trailing-junk parser quirks.
    r = run_checked(g, "pr", ["-t", "-o255", "a"], files=f)
    check(r.rc == 0 and r.out.startswith(b"\xa0" * 255),
          "-o 255 must emit 255 offset spaces")
    tx = run_checked(g, "pr", ["-tx", "a"], files=f)
    tt = run_checked(g, "pr", ["-t", "a"], files=f)
    eq("pr -tx junk suffix equals -t", tx.out, tt.out)
    abc = run_checked(g, "pr", ["-abc", "-t", "-2", "a"], files=f)
    aa = run_checked(g, "pr", ["-a", "-t", "-2", "a"], files=f)
    eq("pr -abc junk suffix equals -a", abc.out, aa.out)
    # -1 is accepted as single-column; -0 is usage; bare - is a file.
    run_checked(g, "pr", ["-1", "-t", "a"], files=f)
    r = run_checked(g, "pr", ["-t", "-"], files={})
    check(r.rc == 1 and r.err == T("pr: cannot open -") + b"\x8d",
          "pinned PR-DASH-FILE")
    r = run_checked(g, "pr", ["-m", "-"], stdin=T("stdin\n"), files={})
    check(r.rc == 0 and T("stdin") in r.out,
          "-m recognizes '-' as stdin")


@case("pr: -t lines, CR/LF/CRLF, blank/unterminated, cap200, -e tabs", "pr")
def _(g):
    # Only $8D splits lines; literal LF (0x0A/0x8A), CR (0x0D) and
    # LF/CR mixed stay content; blank lines and final unterminated line.
    mix = (T("alpha\n") + b"\xe2\x0a\xe3\x0d\x0a\xe4\x8d" +
           T("\nomega\n") + b"\xe5\x0a\xe6")
    r = run_checked(g, "pr", ["-t"], stdin=mix)
    check(r.rc == 0 and b"\x0a" in r.out and b"\x0d" in r.out and
          r.out.endswith(b"\xe6\x8d"),
          "pr -t must preserve non-$8D bytes and add final CR")
    run_checked(g, "pr", ["-t"], stdin=b"")
    run_checked(g, "pr", ["-t"], stdin=T("x" * 205 + "\n"))
    run_checked(g, "pr", ["-t", "-d"], stdin=T("a\nb\n"))
    # -e expansion: default tab$89 gap8; custom char/gap; default gap
    # fallback when gap is 0; no expansion of other tab chars.
    for data in (
        T("a\tb\n"),
        T("\tx\nabc\tdef\n1234567\tx\n"),
        T("12345678\tx\n"),
    ):
        run_checked(g, "pr", ["-t", "-e"], stdin=data)
    run_checked(g, "pr", ["-t", "-e:4"], stdin=T("a:b:c\n12:x\n"))
    run_checked(g, "pr", ["-t", "-e.2"], stdin=T("a.b\n"))
    run_checked(g, "pr", ["-t", "-e0"], stdin=T("a\tb\n"))
    r = run_checked(g, "pr", ["-t", "-e:4"], stdin=T("a\tb:c\n"))
    check(T("a\tb   c") not in r.out,
          "-e:4 expands colon but not the literal tab byte")
    # -e expansion also applies before the 200-byte line cap.
    run_checked(g, "pr", ["-t", "-e"], stdin=T("a\tb\n" + "x" * 210 +
                                                 "\n"))


@case("pr: headers, clock date, -h/-o/-l/-d/-F, +page, multi-file", "pr")
def _(g):
    one = {"a": T("x\ny\n")}
    # File header uses zero GFI stamp in cmdsim -> ??? ??; stdin uses
    # --clock date; -h replaces filename; empty -h yields two spaces.
    r = run_checked(g, "pr", ["a"], files=one)
    check(T("??? ?? a Page 1") + b"\x8d" in r.out and
          r.out.count(b"\x8d") == 66,
          "default file header/page padding pin")
    r = run_checked(g, "pr", [], stdin=T("x\n"), clock="9935220c")
    check(T("Dec 25 12:34 2026  Page 1") + b"\x8d" in r.out,
          "stdin header date/empty-name pin")
    run_checked(g, "pr", ["-h", "HDR", "a"], files=one)
    r = run_checked(g, "pr", ["-h", "A" * 45, "a"], files=one)
    check(T("A" * 39 + " Page 1") + b"\x8d" in r.out and
          T("A" * 40) not in r.out,
          "-h must truncate header text to 39 bytes")
    r = run_checked(g, "pr", ["-h", "", "a"], files=one)
    check(T("??? ??  Page 1") + b"\x8d" in r.out,
          "empty -h leaves empty header field")
    # -l boundaries: 11 has header + body + pad; 10 falls back no header;
    # 0/1 also no header/no pagination; 12 with -d and -F.
    p4 = {"a": T("1\n2\n3\n4\n")}
    r11 = run_checked(g, "pr", ["-l11", "a"], files=p4)
    check(r11.out.count(b"\x8d") == 44 and
          T(" Page 1") in r11.out and T(" Page 4") in r11.out,
          "-l11 page line count pin (4 pages x 11 lines)")
    r10 = run_checked(g, "pr", ["-l10", "a"], files=p4)
    check(T(" Page 1") not in r10.out and r10.out == p4["a"],
          "-l10 must fall back to headerless -t shape")
    for n in ("0", "1", "9", "10"):
        run_checked(g, "pr", ["-l", n, "a"], files=p4)
    run_checked(g, "pr", ["-l12", "-d", "a"], files=p4)
    run_checked(g, "pr", ["-l12", "-F", "-o2", "a"], files=p4)
    rF = run_checked(g, "pr", ["-l12", "-F", "a"], files=p4)
    check(b"\x8c" in rF.out and T(" Page 1") in rF.out,
          "-F must emit form feed instead of padding")
    # +page skip: only first all-digit word; +256 is a file operand.
    longf = {"a": T("".join("L%d\n" % i for i in range(1, 80)))}
    r1 = run_checked(g, "pr", ["+2", "-l12", "a"], files=longf)
    check(T(" Page 1") + b"\x8d" not in r1.out and
          T(" Page 2") + b"\x8d" in r1.out,
          "+2 must skip page 1 and print page 2")
    rskip = run_checked(g, "pr", ["+255", "a"], files=longf)
    check(rskip.rc == 0 and rskip.out == b"",
          "+255 (max page) must skip all pages with no output")
    rbadp = run_checked(g, "pr", ["+999", "a"], files=longf)
    check(rbadp.rc == 1 and rbadp.err ==
          T("pr: cannot open +999") + b"\x8d" and
          T("a Page 1") in rbadp.out,
          "+999 is outside the 8-bit page parser and opens as a file")
    run_checked(g, "pr", ["+01", "a"], files=one)
    run_checked(g, "pr", ["+2", "-t", "a"], files=one)
    run_checked(g, "pr", ["+x", "a"], files=one)
    run_checked(g, "pr", ["+256", "a"], files=one)
    # Multiple files: each restarts Page 1; missing file errors but later
    # file still prints; final exit status 1.
    multi = {"a": T("a\n"), "b": T("b\n")}
    r = run_checked(g, "pr", ["-l11", "a", "missing", "b"], files=multi)
    check(r.rc == 1 and r.err ==
          T("pr: cannot open missing") + b"\x8d" and
          r.out.count(T(" Page 1")) == 2 and
          T("a Page 1") in r.out and T("b Page 1") in r.out,
          "multi-file header/error continuation pin")
    r = run_checked(g, "pr", ["a"], files={"a": b""})
    check(r.rc == 0 and r.out == b"",
          "empty file produces no header/output")


@case("pr: -n numbering and -i space contraction interactions", "pr")
def _(g):
    simple = {"a": T("x\ny\n")}
    for args in (
        ["-t", "-n", "a"], ["-t", "-n5", "a"], ["-t", "-n:3", "a"],
        ["-t", "-n3", "a"], ["-t", "-n:", "a"], ["-t", "-n0", "a"],
        ["-t", "-n9", "a"], ["-t", "-n:10", "a"],
        ["-t", "-o2", "-n:3", "-d", "a"],
    ):
        run_checked(g, "pr", args, files=simple)
    # Width shorter than digit count must not truncate line number.
    twelve = {"a": T("".join("L%d\n" % i for i in range(1, 13)))}
    run_checked(g, "pr", ["-t", "-n:1", "a"], files=twelve)
    r = run_checked(g, "pr", ["-t", "-n:1", "a"], files=twelve)
    check(T("10:L10") in r.out and T("12:L12") in r.out,
          "number width 1 still prints two-digit numbers")
    # Numbering continues across page headers.
    run_checked(g, "pr", ["-l12", "-n:2", "a"], files=twelve)
    # -i default/custom gap contraction, trailing drop, lone space,
    # literal input tab column accounting, offset and -n padding.
    for args, data in (
        (["-t", "-i"], T("abcdefg  x\na b   \n")),
        (["-t", "-i:4"], T("abc  x\nab  y\n")),
        (["-t", "-i:4"], T("a   b\n")),
        (["-t", "-i", "-o", "7"], T("abcdefg  x\n")),
        (["-t", "-i"], bytes([0xE1, 0x8A, 0xE2, 0x8D])),
        (["-t", "-i", "-n", "-o", "7"], T("x\ny\n")),
        (["-t", "-i", "-n:2", "-o", "3"], T("x\n")),
    ):
        run_checked(g, "pr", args, stdin=data)
    ri = run_checked(g, "pr", ["-t", "-i"], stdin=T("a b   \n"))
    check(ri.out == T("a b\n"),
          "-i keeps lone space, drops trailing spaces")
    rtab = run_checked(g, "pr", ["-t", "-i:4"],
                       stdin=T("abcdefg  x\n"))
    check(rtab.out.startswith(T("abcdefg: ")),
          "-i:4 must emit custom colon at tab stop")


@case("pr: multi-column geometry -column/-a/-w/-s/-e/-i/-d/-F", "pr")
def _(g):
    five = {"a": T("1\n2\n3\n4\n5\n")}
    for args in (
        ["-t", "-2", "a"], ["-t", "-3", "a"],
        ["-t", "-2", "-a", "a"], ["-t", "-3", "-a", "a"],
        ["-t", "-4", "-a", "a"], ["-t", "-2", "-s", "a"],
        ["-t", "-2", "-s:", "a"],
        ["-t", "-2", "-a", "-s|", "a"],
        ["-t", "-2", "-w", "20", "a"],
        ["-t", "-2", "-w", "3", "a"],
        ["-t", "-2", "-w", "4", "a"],
        ["-t", "-2", "-w", "254", "a"],
        ["-t", "-2", "-w", "255", "-s", "a"],
        ["-t", "-2", "-w", "255", "-s:", "a"],
        ["-t", "-2", "-w", "2", "a"],
        ["-t", "-2", "-w", "0", "a"],
        ["-t", "-2", "-w", "255", "a"],
        ["-t", "-2", "-a", "-w", "8", "a"],
        ["-t", "-2", "-e:4", "a"],
        ["-t", "-2", "-i:4", "a"],
        ["-t", "-2", "-n", "-w", "20", "a"],
        ["-t", "-3", "-n:2", "-w", "14", "a"],
        ["-t", "-2", "-o3", "a"],
        ["-t", "-2", "-d", "a"],
        ["-t", "-2", "-F", "a"],
    ):
        # Data with spaces/custom colon for -e/-i variants.
        data = T("a:b:c\n12:x:y\nabc  d\n")
        run_checked(g, "pr", args, files={"a": data})
    # Narrow/wide geometry errors are rc 1 with exact source messages.
    for args, msg in (
        (["-2", "-w", "2", "a"], PR_NARROWMSG),
        (["-2", "-w", "0", "a"], PR_NARROWMSG),
        (["-2", "-w", "255", "a"], PR_WIDEMSG),
        (["-2", "-w", "255", "-s", "a"], None),
    ):
        r = run_checked(g, "pr", args, files={"a": T("x\n")})
        if msg is not None:
            eq("pr geometry error %r" % (args,), (r.rc, r.err), (1, msg))
    # Multi-page columns with -l, -d, -F and +page skip.
    many = {"a": T("".join("L%d\n" % i for i in range(1, 31)))}
    for args in (
        ["-2", "-l12", "a"], ["-2", "-l12", "-d", "a"],
        ["-2", "-l12", "-F", "a"], ["-3", "-l12", "-a", "a"],
        ["+2", "-2", "-l12", "a"], ["+2", "-2", "-l12", "-a", "a"],
        ["-2", "-t", "-l", "200", "a"],
    ):
        run_checked(g, "pr", args, files=many)
    # Column page capacity error (ROWSCAP*NCOLS > 1024).
    r = run_checked(g, "pr", ["-t", "-l", "255", "-5", "a"],
                    files={"a": T("x\n")})
    eq("pr column page-cap error", (r.rc, r.out, r.err),
       (1, b"", PR_PAGEMSG))
    # Short final page row balancing, down vs across and custom sep.
    data = T("a\nb\nc\nd\ne\n")
    down = run_checked(g, "pr", ["-t", "-2", "-s:", "a"],
                       files={"a": data})
    across = run_checked(g, "pr", ["-t", "-2", "-a", "-s:", "a"],
                         files={"a": data})
    check(down.out != across.out and T("a:d") in down.out and
          T("b:e") in down.out and T("a:b") in across.out and
          T("c:d") in across.out,
          "down/across short-page balancing pin")
    sep = run_checked(g, "pr", ["-t", "-2", "-a", "-s:", "a"],
                      files={"a": data})
    check(T("a:b") + b"\x8d" in sep.out,
          "custom column separator pin")
    assumed = run_checked(g, "pr", ["-t", "-2", "a"], files={"a": data})
    check(b"\x89" in assumed.out,
          "-column must assume -i and emit TABCH contraction")


@case("pr: -m merge columns, EOF/absent cells, truncation, errors", "pr")
def _(g):
    a = {"a": T("a1\na2\na3\n"), "b": T("b1\n")}
    for args, files, stdin, clock in (
        (["-m", "a", "b"], a, b"", None),
        (["-m", "-t", "a", "b"], a, b"", None),
        (["-m", "-t", "a", "b", "a"], a, b"", None),
        (["-m", "-t", "-n", "a", "b"], a, b"", None),
        (["-m", "-t", "-n:2", "-s:", "a", "b"], a, b"", None),
        (["-m", "-t", "-w", "4", "a", "b"], a, b"", None),
        (["-m", "-t", "-w", "2", "a", "b"], a, b"", None),
        (["-m", "-t", "-w", "1", "a", "b"], a, b"", None),
        (["-m", "-t", "-h", "HDR", "a", "b"], a, b"", None),
        (["-m", "a", "b"], a, b"", "9935220c"),
        (["-m", "-t", "-a", "a", "b"], a, b"", None),
        (["-m", "-l14", "-d", "a", "b"], a, b"", None),
        (["-m", "-l14", "-F", "a", "b"], a, b"", None),
        (["-m"], {}, T("x\ny\n"), "9935220c"),
        (["-m", "-"], {}, T("stdin\n"), None),
        (["-m", "-t", "-", "b"], {"b": T("b1\n")}, T("s1\ns2\n"),
         None),
        (["-m", "a", "missing", "b"], a, b"", None),
        (["-m", "-t", "-w", "0", "a"], a, b"", None),
    ):
        r = run_checked(g, "pr", args, stdin=stdin, files=files,
                        clock=clock)
        if "missing" in args:
            check(r.rc == 1 and r.err ==
                  T("pr: cannot open missing") + b"\x8d" and
                  T("a1") in r.out and T("b1") in r.out,
                  "-m missing file must continue remaining columns")
    # Lockstep absent-cell placement: file b ends after row 1; rows 2-3
    # show only a column with no leaked separator/text.
    r = run_checked(g, "pr", ["-m", "-t", "-s:", "a", "b"], files=a)
    check(T("a1:b1") + b"\x8d" in r.out and
          T("a2") + b"\x8d" + T("a3") + b"\x8d" in r.out,
          "merge absent-cell separator pin")
    # -m/-column conflict and >5 real-file cap (fd table).
    for args, msg in (
        (["-m", "-2", "a"], PR_MMSG),
        (["-m", "a", "b", "c", "d", "e", "f"], PR_MAXMSG),
        (["-m"] + ["a"] * 9, PR_MAXMSG),
    ):
        r = run_checked(g, "pr", args,
                        files={k: T("x\n") for k in "abcdef"})
        eq("pr merge error %r" % (args,), (r.rc, r.out, r.err),
           (1, b"", msg))
    # Five real files are accepted (cap boundary).
    files5 = {k: T("%s\n" % k) for k in "abcde"}
    r = run_checked(g, "pr", ["-m", "-t", "-s:",
                              "a", "b", "c", "d", "e"],
                    files=files5)
    check(r.rc == 0 and T("a:b:c:d:e") + b"\x8d" in r.out,
          "five-file merge cap boundary")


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
        raise SetupError("cmdsim harness compile failed:\n%s" %
                         r.stderr[-1500:])
    return exe


def cardless_check():
    checks = []

    def ck(cond, name, detail=""):
        checks.append((name, bool(cond), detail))

    suite = Path(__file__).resolve()
    ck(suite.is_file(), "tracked suite present: %s" % suite.name)
    ck(HARNESS.is_file(), "tracked cmdsim harness present: %s" %
       HARNESS.name)
    hc = HARNESS.read_text(encoding="utf-8", errors="replace") \
        if HARNESS.is_file() else ""
    for marker in (
        "SYSCALL_PC 0xFF00", "SYS_FDSTAT", "CMDSIM_STDIN_PIPE",
        "case 0xC4:", "case 0xC8:", "case 0xCA:", "case 0xCB:",
        "case 0xCC:", "--rfile", "--dumpdir", "--clock",
        "vrEmu6502",
    ):
        ck(marker in hc, "cmdsim harness marker: %s" % marker)
    src = suite.read_text(encoding="utf-8", errors="replace")
    bad_patterns = [
        ("usr-bin-path", re.compile("/usr/" + "bin/")),
        ("which-lookup", re.compile("shutil" + r"\.which\b")),
        ("system-shell", re.compile("os" + r"\.system\(")),
        ("host-tool-subprocess", re.compile(
            "subprocess" + r"\.(?:run|call|check_output)\(\s*\[[^\]]*"
            r"['\"](?:diff|pr)['\"]")),
    ]
    body = "\n".join(src.splitlines()[1:])
    for label, rx in bad_patterns:
        ck(not rx.search(body), "no host-tool oracle marker: %s" % label)
    head10 = "\n".join(src.splitlines()[:10])
    ck(not re.search(r"^# a2-host-only:\s*yes", head10, re.M),
       "card-dependent suite does not opt into --host-only")
    work_root = ROOT / "build" / "tmp"
    work_root.mkdir(parents=True, exist_ok=True)
    work = Path(tempfile.mkdtemp(prefix="a2-3682-cardless-",
                                 dir=str(work_root)))
    try:
        compile_harness(work)
        ck(True, "cmdsim harness compiles (-Werror, vendored vrEmu6502)")
    except SetupError as exc:
        ck(False, "cmdsim harness compiles (-Werror, vendored vrEmu6502)",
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
        print("A2-3682: FAIL (%d cardless structural failures)" % failed)
        return 1
    print("KNOWN GAP/DEFECT pins: " +
          ", ".join(ref for ref, _ in KNOWN_GAPS))
    print("SUMMARY: %d cardless structural checks passed; shipped-binary "
          "behavioral suite SKIPPED (no staged card; 0 guest runs, "
          "0 MAME boots)" % len(checks))
    print("A2-3682: SKIP (cardless structural stage passed; shipped-binary "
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
    for t in TOOLS:
        if t not in names:
            raise SetupError("/bin/%s is not present on %s" % (t, card))
        dst = bindir / t
        with open(dst, "wb") as fh:
            r = subprocess.run([str(a2minix), "cat", str(card),
                                "/bin/" + t], stdout=fh,
                               stderr=subprocess.PIPE)
        if r.returncode != 0:
            raise SetupError("a2minix cat /bin/%s failed: %s" %
                             (t, r.stderr.decode("latin1")[:200]))
        bins[t] = dst
    return bins


def verify_binaries(bins, source):
    for t in TOOLS:
        raw = bins[t].read_bytes()
        sha = hashlib.sha256(raw).hexdigest()
        size, want = PINNED[t]
        check(len(raw) == size and sha == want,
              "%s /bin/%s provenance mismatch: size=%d sha256=%s" %
              (source, t, len(raw), sha))


def main(argv=None):
    ap = argparse.ArgumentParser(
        description="A2-3682 shipped 65C02 diff/pr option and edge suite")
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
            bins = {t: bd / t for t in TOOLS}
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
            print("A2-3682 card: %s size=%d sha256=%s" %
                  (card, card.stat().st_size, card_sha))
        self_check_models()
        print("A2-3682 oracle: independent source-model self-check PASS")
        work_root = ROOT / "build" / "tmp"
        work_root.mkdir(parents=True, exist_ok=True)
        work = Path(tempfile.mkdtemp(prefix="a2-3682-", dir=str(work_root)))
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
                    print("PASS %-62s [%-4s] %3d runs" %
                          (name, tool, g.runs - before))
                except Exception as exc:
                    failures.append((name, str(exc)))
                    print("FAIL %-62s [%-4s] %3d runs" %
                          (name, tool, g.runs - before))
                    print("     %s" % str(exc).replace("\n", "\n     "))
                if g.runs <= before and tool in TOOLS:
                    failures.append((name, "case executed zero guest runs"))
            if card is not None and card_sha is not None:
                after = hashlib.sha256(card.read_bytes()).hexdigest()
                check(after == card_sha, "source card was modified")
            print("KNOWN GAP/DEFECT pins: " +
                  ", ".join(ref for ref, _ in KNOWN_GAPS))
            if failures:
                print("SUMMARY: %d cases, %d guest runs, %d failed, "
                      "0 MAME boots" % (len(CASES), g.runs, len(failures)))
                print("A2-3682: FAIL (%d failed cases)" % len(failures))
                return 1
            print("SUMMARY: %d cases, %d shipped-binary guest runs, "
                  "0 failed, 0 MAME boots" % (len(CASES), g.runs))
            print("A2-3682: PASS (%d cases, %d guest runs, 0 MAME boots; "
                  "shipped /bin/{diff,pr})" % (len(CASES), g.runs))
            return 0
        finally:
            if args.keep:
                print("work dir kept: %s" % work)
            else:
                shutil.rmtree(work, ignore_errors=True)
    except SetupError as exc:
        print("A2-3682: SETUP ERROR: %s" % exc, file=sys.stderr)
        return 2
    except Failure as exc:
        print("A2-3682: FAIL: %s" % exc, file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
