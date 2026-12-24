#!/usr/bin/env python3
"""A2-3543: shipped 65C02 command option/edge suite for remaining
coreutils/text tools on maux-direct-workstation.hdv.

Covers the previously untested native assembly tools:
  * pathchk  -- option parsing/clusters/--, ProDOS vs -p limits, -P,
                existence checks, exit codes.
  * sum      -- V7 rotating checksum, 512-byte block counts, raw binary
                LF/CR/CRLF bytes, stdin/pipe/file, missing/dir operands.
  * tsort    -- DAG/cycle/odd-token behavior, tie-break, token truncation,
                CR/LF/CRLF/space/tab delimiters in both polarities.
  * uuencode -- historical and -m base64 alphabets, chunk/line boundaries,
                padding/trailers, binary input, stdin/file, usage.
  * uudecode -- header/noise scan, LF/CR/CRLF/high-bit normalization,
                -o attached/separated//dev/stdout, base64 padding, truncated
                and malformed bodies, output truncation/partial writes.

The suite extracts the actual shipped binaries from the workstation card
with build/tools/a2minix, pins size + SHA-256 provenance, compiles the
tracked $FF00 cmdsim harness (os/maux/direct/test/cmdsim_a2_3204.c), and
executes every fixture under vrEmu6502.  Stdout/stderr/exit status and the
final virtual file set (including guest-created/truncated files) are compared
against independent source-derived Python models and literal byte pins; no
host text utility is used as an oracle.  CMDSIM_STDIN_PIPE models pipe stdin.

Observed native gaps/defects are pinned explicitly and labeled:
  * SUM-BLOCK-16BIT-WRAP -- sum.s adds BYTES+511 in 16 bits, so saturated
    or >=65025-byte inputs produce wrapped block counts (e.g. 65537 -> 0).
  * (A2-3617 fixed the former TSORT-LF-NOT-DELIMITER gap in tsortp.s;
    LF/CR/CRLF delimiters are now modeled and pinned by this suite.)
A correct native fix must deliberately update these pins.

The cardless structural stage (--cardless) validates tracked wiring, compiles
the cmdsim harness and self-checks the models; without a staged card it
reports SKIP (never PASS) and runs 0 guest binaries and 0 MAME boots.

Usage: test-a2-3543-command-options.py [--card HDV] [--bin-dir DIR]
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
TOOLS = ("pathchk", "sum", "tsort", "uuencode", "uudecode")

# Shipped native 65C02 assembly binaries on the workstation card (size,
# sha256).  These are provenance pins, not the behavioral oracle.
PINNED = {
    "pathchk": (2238, "42a930b970c092f8a5d416a688356f08deabfeae8610d43eb1db81c0a4ec6277"),
    "sum": (1979, "957b296955392c132daf5bb07717af87334b0ff8904b7c558757fa271f36230e"),
    "tsort": (2268, "b1bc45041b86d19347dcf40237497d5c0db09508e3129eda1d45cb2f3df77dd2"),
    "uuencode": (2497, "c7179b19b3d77c17696e71a93ea41daf838942a79e801fa1ce3fc291f29c48fb"),
    "uudecode": (3203, "6db088a0b9cf33a0d0ba963f4147f6de5bde48a9bcb9005406807cf6978054ea"),
}

KNOWN_GAPS = (
    ("SUM-BLOCK-16BIT-WRAP",
     "sum.s BLOCKS adds BYTES+511 and drops carry, so >=65025 bytes wraps"),
)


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
        raise Failure("%s mismatch:\n  got  %r\n  want %r" % (what, got, want))


def maux_encode(text):
    """Model liba text output: bit 7 set, LF/CR -> $8D."""
    if isinstance(text, str):
        text = text.encode("ascii")
    return bytes(0x8D if c in (0x0A, 0x0D) else (c | 0x80) for c in text)


def hb_arg(text):
    """Model argv staging / liba asc: every ASCII byte high-bit-set."""
    return bytes(c | 0x80 for c in text.encode("latin1"))


def maux_line(text):
    return maux_encode(text) + b"\x8D"


def mli_base(name):
    """cmdsim mli_path(): final path segment, 7-bit ProDOS, uppercased."""
    if isinstance(name, bytes):
        raw = bytes(b & 0x7F for b in name)
        seg = raw.split(b"/")[-1]
        return seg.upper().decode("latin1")
    seg = name.split("/")[-1]
    seg = "".join(chr(ord(ch) & 0x7F) for ch in seg)
    return seg.upper()


def initial_files(files, wfiles):
    out = {}
    for mapping in (files or {}, wfiles or {}):
        for name, data in mapping.items():
            out[name.upper().lower()] = bytes(data)
    return out


# --------------------------------------------------------------- getopt model

def getopt_parse(args, optdefs, prog):
    """Source model of liba/getopt.s. Returns (opts, operands, unknown)."""
    argv = [prog] + list(args)
    i = 1
    pos = 0
    opts = []
    while True:
        if pos == 0:
            if i >= len(argv):
                break
            w = argv[i]
            if not w.startswith("-") or w == "-":
                break
            if w.startswith("--"):
                if w == "--":
                    i += 1
                    break
                return opts, [], True
            pos = 1
        else:
            if i >= len(argv):
                break
            w = argv[i]
        if pos >= len(w):
            i += 1
            pos = 0
            continue
        ch = w[pos]
        pos += 1
        if ch not in optdefs:
            return opts, [], True
        if optdefs[ch]:
            if pos < len(w):
                opts.append((ch, w[pos:]))
                i += 1
                pos = 0
            else:
                i += 1
                if i >= len(argv):
                    return opts, [], True
                opts.append((ch, argv[i]))
                i += 1
                pos = 0
        else:
            opts.append((ch, None))
    return opts, argv[i:], False


# ------------------------------------------------------------------ sum model

def v7_sum(data):
    ck = 0
    for b in data:
        ck = ((ck >> 1) | ((ck & 1) << 15)) & 0xFFFF
        ck = (ck + b) & 0xFFFF
    return ck


def sum_line(data, name=None):
    ck = v7_sum(data)
    sat = min(len(data), 65535)
    # sum.s BLOCKS: (BYTES+511) in 16 bits, then >>9.  Known defect: the
    # 16-bit add wraps for >=65025 (and saturated 65535 -> 0 blocks).
    blocks = ((sat + 511) & 0xFFFF) >> 9
    out = maux_encode("%05d %d" % (ck, blocks))
    if name is not None:
        out += b"\xA0" + hb_arg(name)
    return out + b"\x8D"


def sum_model(args, stdin=b"", files=None, wfiles=None, dirs=()):
    files = files or {}
    wfiles = wfiles or {}
    final = initial_files(files, wfiles)
    files_u = {}
    for mapping in (files, wfiles):
        for k, v in mapping.items():
            files_u[k.upper()] = bytes(v)
    dirs_u = {d.upper() for d in dirs}
    out = bytearray()
    err = bytearray()
    rc = 0
    if not args:
        out += sum_line(stdin)
        return 0, bytes(out), b"", final
    for arg in args:
        key = mli_base(arg)
        if key in dirs_u or key not in files_u:
            err += maux_encode("sum: cannot open ") + hb_arg(arg) + b"\x8D"
            rc = 1
        else:
            out += sum_line(files_u[key], arg)
    return rc, bytes(out), bytes(err), final


# -------------------------------------------------------------- pathchk model

def _is_letter(ch):
    return ("A" <= ch <= "Z") or ("a" <= ch <= "z")


def _is_dp(ch):
    return _is_letter(ch) or ("0" <= ch <= "9") or ch == "."


def _is_port(ch):
    return _is_letter(ch) or ("0" <= ch <= "9") or ch in "._-"


def pathchk_model(args, stdin=b"", files=None, wfiles=None, dirs=()):
    files = files or {}
    wfiles = wfiles or {}
    final = initial_files(files, wfiles)
    files_u = {}
    for mapping in (files, wfiles):
        for k, v in mapping.items():
            files_u[k.upper()] = bytes(v)
    dirs_u = {d.upper() for d in dirs}
    opts, operands, unknown = getopt_parse(args, {"p": False, "P": False},
                                           "pathchk")
    if unknown:
        return 2, b"", maux_line("usage: pathchk [-p] [-P] pathname..."), final
    pflag = False
    bigflag = False
    for ch, _ in opts:
        if ch == "p":
            pflag = True
        elif ch == "P":
            bigflag = True
    out = b""
    err = bytearray()
    rc = 0
    for operand in operands:
        # PC_STRLN is an 8-bit Y counter; paths in this suite stay <256.
        ln = len(operand) & 0xFF
        bad = False
        if bigflag and ln == 0:
            bad = True
        if pflag:
            if ln >= 255:
                bad = True
        else:
            if ln >= 65:
                bad = True
        if ln != 0:
            for comp in operand.split("/"):
                clen = len(comp)
                if not pflag:
                    if clen >= 16:
                        bad = True
                    if clen > 0:
                        if not _is_letter(comp[0]):
                            bad = True
                        for ch in comp:
                            if not _is_dp(ch):
                                bad = True
                else:
                    if clen >= 15:
                        bad = True
                    for ch in comp:
                        if not _is_port(ch):
                            bad = True
                if bigflag and clen > 0 and comp[0] == "-":
                    bad = True
            if not pflag:
                # CKEXIST: absolute paths skip the leading volume component;
                # every later '/'-terminated prefix is GFI'd through MKPATH
                # (cmdsim matches by final basename).
                if operand.startswith("/"):
                    slash = operand.find("/", 1)
                    start = None if slash < 0 else slash + 1
                else:
                    start = 0
                if start is not None:
                    for pos in range(start, len(operand)):
                        if operand[pos] != "/":
                            continue
                        prefix = operand[:pos]
                        key = mli_base(prefix)
                        if key in dirs_u:
                            continue
                        if key in files_u:
                            bad = True
        if bad:
            rc = 1
            err += maux_encode("pathchk: ") + hb_arg(operand) + b"\x8D"
    return rc, out, bytes(err), final


# ----------------------------------------------------------------- tsort model

TS_WS = {0x8D, 0x0D, 0xA0, 0x89, 0x20, 0x09, 0x0A, 0x8A}


def tsort_model(args, stdin=b"", files=None, wfiles=None, dirs=()):
    files = files or {}
    wfiles = wfiles or {}
    final = initial_files(files, wfiles)
    files_u = {}
    for mapping in (files, wfiles):
        for k, v in mapping.items():
            files_u[k.upper()] = bytes(v)
    dirs_u = {d.upper() for d in dirs}
    if len(args) >= 2:
        return 2, b"", maux_line("usage: tsort [file]"), final
    if args:
        key = mli_base(args[0])
        if key in dirs_u or key not in files_u:
            return (1, b"",
                    maux_encode("tsort: cannot open ") + hb_arg(args[0]) + b"\x8D",
                    final)
        data = files_u[key]
    else:
        data = stdin
    # READTOK/SKIPWS (A2-3617): delimiters are CR/LF/space/tab in both
    # bit polarities; bit 7 is folded, original token bytes preserved.
    tokens = []
    i = 0
    n = len(data)
    while True:
        while i < n and data[i] in TS_WS:
            i += 1
        if i >= n:
            break
        tok = bytearray()
        if len(tok) < 15:
            tok.append(data[i])
        i += 1
        while i < n and data[i] not in TS_WS:
            if len(tok) < 15:
                tok.append(data[i])
            i += 1
        tokens.append(bytes(tok))
    if len(tokens) % 2:
        return 1, b"", maux_line("tsort: odd number of tokens"), final
    names = []
    edges = []

    def lookup(tok):
        for idx, nm in enumerate(names):
            if nm == tok:
                return idx
        if len(names) >= 32:
            return 31
        names.append(tok)
        return len(names) - 1

    for j in range(0, len(tokens), 2):
        a = lookup(tokens[j])
        b = lookup(tokens[j + 1])
        if a != b and len(edges) < 64:
            edges.append((a, b))
    nnodes = len(names)
    indeg = [0] * nnodes
    outflag = [False] * nnodes
    for _, v in edges:
        indeg[v] += 1
    out = bytearray()
    err = bytearray()
    cycleflag = False
    warndone = False
    outcnt = 0
    while outcnt < nnodes:
        chosen = None
        for idx in range(nnodes):
            if not outflag[idx] and indeg[idx] == 0:
                chosen = idx
                break
        if chosen is None:
            for idx in range(nnodes):
                if not outflag[idx]:
                    chosen = idx
                    break
            cycleflag = True
            if not warndone:
                warndone = True
                err += maux_encode("tsort: cycle in data") + b"\x8D"
                for idx in range(nnodes):
                    if not outflag[idx]:
                        err += names[idx] + b"\x8D"
        outflag[chosen] = True
        outcnt += 1
        out += names[chosen] + b"\x8D"
        for u, v in edges:
            if u == chosen:
                indeg[v] -= 1
    return (1 if cycleflag else 0), bytes(out), bytes(err), final


# -------------------------------------------------------------- uuencode model

B64TAB = b"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/"


def _enc6_u(v):
    return 0xE0 if v == 0 else ((v + 32) | 0x80)


def _split3(b0, b1, b2):
    v0 = b0 >> 2
    v1 = ((b0 & 3) << 4) | (b1 >> 4)
    v2 = ((b1 & 15) << 2) | (b2 >> 6)
    v3 = b2 & 63
    return v0, v1, v2, v3


def uuencode_model(args, stdin=b"", files=None, wfiles=None, dirs=()):
    files = files or {}
    wfiles = wfiles or {}
    final = initial_files(files, wfiles)
    files_u = {}
    for mapping in (files, wfiles):
        for k, v in mapping.items():
            files_u[k.upper()] = bytes(v)
    dirs_u = {d.upper() for d in dirs}
    opts, operands, unknown = getopt_parse(args, {"m": False}, "uuencode")
    mflag = any(ch == "m" for ch, _ in opts)
    if unknown or len(operands) not in (1, 2):
        return 2, b"", maux_line("usage: uuencode [-m] [file] decode_pathname"), final
    if len(operands) == 1:
        data = stdin
        decname = operands[0]
    else:
        src, decname = operands
        key = mli_base(src)
        if key in dirs_u or key not in files_u:
            return (1, b"",
                    maux_encode("uuencode: cannot open ") + hb_arg(src) + b"\x8D",
                    final)
        data = files_u[key]
    out = bytearray()
    if mflag:
        out += maux_encode("begin-base64 644 ") + hb_arg(decname) + b"\x8D"
        for off in range(0, len(data), 57):
            chunk = data[off:off + 57]
            remain = len(chunk)
            pos = 0
            while remain > 0:
                b0 = chunk[pos] if pos < len(chunk) else 0
                b1 = chunk[pos + 1] if pos + 1 < len(chunk) else 0
                b2 = chunk[pos + 2] if pos + 2 < len(chunk) else 0
                v0, v1, v2, v3 = _split3(b0, b1, b2)
                out.append(B64TAB[v0] | 0x80)
                out.append(B64TAB[v1] | 0x80)
                if remain < 2:
                    out.append(0xBD)
                    out.append(0xBD)
                elif remain < 3:
                    out.append(B64TAB[v2] | 0x80)
                    out.append(0xBD)
                else:
                    out.append(B64TAB[v2] | 0x80)
                    out.append(B64TAB[v3] | 0x80)
                if remain < 4:
                    break
                remain -= 3
                pos += 3
            out.append(0x8D)
        out += b"\xBD\xBD\xBD\xBD\x8D"
    else:
        out += maux_encode("begin 644 ") + hb_arg(decname) + b"\x8D"
        for off in range(0, len(data), 45):
            chunk = data[off:off + 45]
            n = len(chunk)
            out.append((n + 32) | 0x80)
            for pos in range(0, n, 3):
                b0 = chunk[pos] if pos < n else 0
                b1 = chunk[pos + 1] if pos + 1 < n else 0
                b2 = chunk[pos + 2] if pos + 2 < n else 0
                v0, v1, v2, v3 = _split3(b0, b1, b2)
                for v in (v0, v1, v2, v3):
                    out.append(_enc6_u(v))
            out.append(0x8D)
        out += b"\xE0\x8D" + maux_encode("end") + b"\x8D"
    return 0, bytes(out), b"", final


# -------------------------------------------------------------- uudecode model

def _b64dec(code):
    if code == ord("="):
        return "pad", 0
    if code == ord("+"):
        return "data", 62
    if code == ord("/"):
        return "data", 63
    if ord("0") <= code <= ord("9"):
        return "data", code - ord("0") + 52
    if ord("A") <= code <= ord("Z"):
        return "data", code - ord("A")
    if ord("a") <= code <= ord("z"):
        return "data", code - ord("a") + 26
    return "bad", 0xFF


def _recon(v0, v1, v2, v3):
    return bytes([
        ((v0 << 2) | (v1 >> 4)) & 0xFF,
        (((v1 & 15) << 4) | (v2 >> 2)) & 0xFF,
        (((v2 & 3) << 6) | v3) & 0xFF,
    ])


def _getline(data, pos):
    """Source model of uudecode GETLINE(). Returns (line_or_None, newpos)."""
    if pos >= len(data):
        return None, pos
    line = bytearray()
    while pos < len(data):
        c = data[pos] & 0x7F
        pos += 1
        if c == 0x0D:
            if pos < len(data) and (data[pos] & 0x7F) == 0x0A:
                pos += 1
            return bytes(line), pos
        if c == 0x0A:
            return bytes(line), pos
        if len(line) < 99:
            line.append(c)
    return bytes(line), pos


def uudecode_model(args, stdin=b"", files=None, wfiles=None, dirs=()):
    files = files or {}
    wfiles = wfiles or {}
    final = initial_files(files, wfiles)
    files_u = {}
    for mapping in (files, wfiles):
        for k, v in mapping.items():
            files_u[k.upper()] = bytes(v)
    dirs_u = {d.upper() for d in dirs}
    opts, operands, unknown = getopt_parse(args, {"o": True}, "uudecode")
    outarg = None
    for ch, arg in opts:
        if ch == "o":
            outarg = arg
    if unknown or len(operands) > 1:
        return (2, b"", maux_line("usage: uudecode [-o outfile] [file]"),
                final)
    if operands:
        key = mli_base(operands[0])
        if key in dirs_u or key not in files_u:
            return (1, b"",
                    maux_encode("uudecode: cannot open ") + hb_arg(operands[0]) + b"\x8D",
                    final)
        data = files_u[key]
    else:
        data = stdin
    pos = 0
    mode = None
    hskip = 0
    line = None
    while True:
        cur, pos = _getline(data, pos)
        if cur is None:
            return (1, b"",
                    b'uudecode: missing or bad "begin" line\x8D', final)
        if cur.startswith(b"begin-base64 "):
            mode = "b64"
            hskip = 13
            line = cur
            break
        if cur.startswith(b"begin "):
            mode = "uu"
            hskip = 6
            line = cur
            break
    i = hskip
    while i < len(line) and ord("0") <= line[i] <= ord("9"):
        i += 1
    if i < len(line) and line[i] == 0x20:
        i += 1
    hdrname = line[i:i + 64]
    stdout_mode = False
    out_dump_key = None
    output = bytearray()
    if outarg is not None:
        if outarg == "/dev/stdout":
            stdout_mode = True
        else:
            outkey = mli_base(outarg)
    else:
        outkey = mli_base(hdrname)
    if not stdout_mode:
        if outkey in dirs_u:
            return (1, b"", maux_line("uudecode: cannot create output file"),
                    final)
        out_dump_key = outkey.lower()
        final[out_dump_key] = b""

    def emit(buf):
        output.extend(buf)

    err = b""
    rc = 0
    if mode == "uu":
        while True:
            cur, pos = _getline(data, pos)
            if cur is None:
                err = maux_line("uudecode: short file")
                rc = 1
                break
            if len(cur) == 0:
                err = maux_line("uudecode: malformed body")
                rc = 1
                break
            code = cur[0]
            if code < 0x20 or code > 0x60:
                err = maux_line("uudecode: malformed body")
                rc = 1
                break
            val = (code - 0x20) & 0x3F
            if val == 0:
                endline, pos = _getline(data, pos)
                if endline is None:
                    err = maux_line("uudecode: short file")
                    rc = 1
                elif endline != b"end":
                    err = maux_line("uudecode: malformed body")
                    rc = 1
                break
            if val >= 46:
                err = maux_line("uudecode: malformed body")
                rc = 1
                break
            ofs = 1
            remain = val
            bad = False
            while True:
                if ofs + 4 > len(cur):
                    bad = True
                    break
                vals = []
                for ch in cur[ofs:ofs + 4]:
                    if ch < 0x20 or ch > 0x60:
                        bad = True
                        break
                    vals.append((ch - 0x20) & 0x3F)
                if bad:
                    break
                dec = _recon(*vals)
                take = min(remain, 3)
                emit(dec[:take])
                ofs += 4
                if remain < 4:
                    break
                remain -= 3
            if bad:
                err = maux_line("uudecode: malformed body")
                rc = 1
                break
    else:
        while True:
            cur, pos = _getline(data, pos)
            if cur is None:
                err = maux_line("uudecode: short file")
                rc = 1
                break
            if len(cur) == 0:
                err = maux_line("uudecode: malformed body")
                rc = 1
                break
            if cur[0] == ord("="):
                break
            ofs = 0
            bad = False
            while ofs < len(cur):
                k0, v0 = _b64dec(cur[ofs])
                if k0 != "data":
                    bad = True
                    break
                ofs += 1
                if ofs >= len(cur):
                    bad = True
                    break
                k1, v1 = _b64dec(cur[ofs])
                if k1 != "data":
                    bad = True
                    break
                ofs += 1
                if ofs >= len(cur):
                    bad = True
                    break
                k2, v2 = _b64dec(cur[ofs])
                if k2 == "data":
                    ofs += 1
                    if ofs >= len(cur):
                        bad = True
                        break
                    k3, v3 = _b64dec(cur[ofs])
                    if k3 == "data":
                        ofs += 1
                        emit(_recon(v0, v1, v2, v3))
                        continue
                    if k3 == "pad":
                        ofs += 1
                        if ofs != len(cur):
                            bad = True
                            break
                        emit(_recon(v0, v1, v2, 0)[:2])
                        break
                    bad = True
                    break
                if k2 == "pad":
                    ofs += 1
                    if ofs >= len(cur):
                        bad = True
                        break
                    k3, _ = _b64dec(cur[ofs])
                    if k3 != "pad":
                        bad = True
                        break
                    ofs += 1
                    if ofs != len(cur):
                        bad = True
                        break
                    emit(_recon(v0, v1, 0, 0)[:1])
                    break
                bad = True
                break
            if bad:
                err = maux_line("uudecode: malformed body")
                rc = 1
                break
    if stdout_mode:
        return rc, bytes(output), err, final
    if out_dump_key is not None:
        final[out_dump_key] = bytes(output)
    return rc, b"", err, final


MODELS = {
    "sum": sum_model,
    "pathchk": pathchk_model,
    "tsort": tsort_model,
    "uuencode": uuencode_model,
    "uudecode": uudecode_model,
}


# -------------------------------------------------------------------- harness

class Guest:
    def __init__(self, bins, harness, work):
        self.bins = bins
        self.harness = harness
        self.work = work
        self.runs = 0

    def run(self, tool, args, stdin=b"", files=None, wfiles=None, dirs=(),
            pipe=True, maxcycles=200000000):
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
        dumpdir = d / "dump"
        dumpdir.mkdir()
        cmd += ["--dumpdir", str(dumpdir)]
        env = dict(os.environ)
        env.pop("CMDSIM_TRACE", None)
        if pipe:
            env["CMDSIM_STDIN_PIPE"] = "1"
        else:
            env.pop("CMDSIM_STDIN_PIPE", None)
        r = subprocess.run(cmd, capture_output=True, timeout=120, env=env)
        out = (d / "stdout").read_bytes()
        err = (d / "stderr").read_bytes()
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
        for p in sorted(dumpdir.iterdir()):
            if p.is_file():
                files_out[p.name] = p.read_bytes()
        return Result(r.returncode, out, err, files_out, wout, cycles)


def run_checked(g, tool, args, stdin=b"", files=None, wfiles=None, dirs=(),
                pipe=True, maxcycles=200000000):
    files = files or {}
    wfiles = wfiles or {}
    res = g.run(tool, list(args), stdin=stdin, files=files, wfiles=wfiles,
                dirs=dirs, pipe=pipe, maxcycles=maxcycles)
    expected = MODELS[tool](list(args), stdin=stdin, files=files,
                            wfiles=wfiles, dirs=dirs)
    mrc, mout, merr, mfiles = expected
    eq("%s %r exit status" % (tool, list(args)), res.rc, mrc)
    eq("%s %r stdout" % (tool, list(args)), res.out, mout)
    eq("%s %r stderr" % (tool, list(args)), res.err, merr)
    eq("%s %r final files" % (tool, list(args)), res.files, mfiles)
    for name in wfiles:
        key = name.lower()
        want = mfiles.get(key)
        eq("%s %r wfile %s" % (tool, list(args), name),
           res.wfiles[name], want)
    return res


# -------------------------------------------------------------- self-check

UU_USAGE = maux_line("usage: uuencode [-m] [file] decode_pathname")
UUD_USAGE = maux_line("usage: uudecode [-o outfile] [file]")
PATHCHK_USAGE = maux_line("usage: pathchk [-p] [-P] pathname...")
TSORT_USAGE = maux_line("usage: tsort [file]")

UU_CAT = (b"\xE2\xE5\xE7\xE9\xEE\xA0\xB6\xB4\xB4\xA0\xEE\xE1\xED\xE5\x8D"
          b"\xA3\xB0\xD6\xA5\xD4\x8D"
          b"\xE0\x8D\xE5\xEE\xE4\x8D")
UUB64_CAT = (b"\xE2\xE5\xE7\xE9\xEE\xAD\xE2\xE1\xF3\xE5\xB6\xB4\xA0\xB6"
             b"\xB4\xB4\xA0\xEE\xE1\xED\xE5\x8D"
             b"\xD1\xB2\xC6\xB0\x8D\xBD\xBD\xBD\xBD\x8D")


def self_check_models():
    # sum literal vectors from sum.s algorithm / observed guest pins.
    for data, text in ((b"", "00000 0"), (b"a", "00097 1"),
                       (b"ab", "32914 1"), (b"abc", "16556 1"),
                       (b"hello\r\n", "18501 1")):
        rc, out, err, fl = sum_model([], stdin=data)
        eq("sum self-check %r" % data, (rc, out, err, fl),
           (0, maux_line(text), b"", {}))
    # 65537 bytes: byte count saturates at 65535 and BYTES+511 wraps
    # 16-bit -> 0 blocks (SUM-BLOCK-16BIT-WRAP).
    big = b"abcd" * (65537 // 4) + b"a"
    rc, out, err, fl = sum_model([], stdin=big)
    eq("sum saturation/block-wrap self-check",
       (rc, out, err), (0, sum_line(big), b""))
    eq("sum 65537 literal", out, maux_line("43198 0"))
    # pathchk option/model pins.
    rc, out, err, fl = pathchk_model(["-p", "f/leaf"], files={"F": b"X"})
    eq("pathchk -p no existence self-check", (rc, out, err, fl),
       (0, b"", b"", {"f": b"X"}))
    rc, out, err, fl = pathchk_model(["f/leaf"], files={"F": b"X"})
    eq("pathchk existence self-check", (rc, out, err, fl),
       (1, b"", maux_encode("pathchk: f/leaf") + b"\x8D", {"f": b"X"}))
    rc, out, err, fl = pathchk_model(["-x"])
    eq("pathchk usage self-check", (rc, out, err), (2, b"", PATHCHK_USAGE))
    # tsort DAG/cycle/odd/token-truncation pins.
    rc, out, err, fl = tsort_model([], stdin=b"a b\x8db c\x8d")
    eq("tsort chain self-check", (rc, out, err, fl),
       (0, b"a\x8db\x8dc\x8d", b"", {}))
    rc, out, err, fl = tsort_model([], stdin=b"a b\x8db a\x8d")
    eq("tsort cycle self-check", (rc, out, err, fl),
       (1, b"a\x8db\x8d",
        maux_encode("tsort: cycle in data") + b"\x8Da\x8Db\x8D", {}))
    rc, out, err, fl = tsort_model([], stdin=b"a b\x8dc\x8d")
    eq("tsort odd self-check", (rc, out, err, fl),
       (1, b"", maux_line("tsort: odd number of tokens"), {}))
    rc, out, err, fl = tsort_model([], stdin=b"a" * 20 + b" " + b"b" * 20 + b"\x8d")
    eq("tsort token truncation self-check", out,
       b"a" * 15 + b"\x8D" + b"b" * 15 + b"\x8D")
    rc, out, err, fl = tsort_model([], stdin=b"a b\r\nc d\n")
    eq("tsort LF/CRLF delimiter self-check", (rc, out, err, fl),
       (0, b"a\x8Db\x8Dc\x8Dd\x8D", b"", {}))
    # uuencode literal Cat pins / empty trailers / usage.
    rc, out, err, fl = uuencode_model(["name"], stdin=b"Cat")
    eq("uuencode Cat literal", (rc, out, err, fl), (0, UU_CAT, b"", {}))
    rc, out, err, fl = uuencode_model(["-m", "name"], stdin=b"Cat")
    eq("uuencode -m Cat literal", (rc, out, err, fl),
       (0, UUB64_CAT, b"", {}))
    rc, out, err, fl = uuencode_model(["-m", "name"], stdin=b"")
    eq("uuencode -m empty", out, maux_encode("begin-base64 644 name") +
       b"\x8D\xBD\xBD\xBD\xBD\x8D")
    rc, out, err, fl = uuencode_model(["name"], stdin=b"")
    eq("uuencode empty", out, maux_encode("begin 644 name") +
       b"\x8D\xE0\x8D\xE5\xEE\xE4\x8D")
    rc, out, err, fl = uuencode_model([])
    eq("uuencode usage self-check", (rc, out, err), (2, b"", UU_USAGE))
    # uudecode literal pins: LF/CR/CRLF, padding, low-bit no-begin quirk.
    enc_uu = b"begin 644 out\r#0V%T\r`\rend\r"
    for label, raw in (
            ("CR", enc_uu),
            ("LF", enc_uu.replace(b"\r", b"\n")),
            ("CRLF", enc_uu.replace(b"\r", b"\r\n")),
            ("high-bit", bytes(0x8D if b == 0x0D else (b | 0x80)
                               for b in enc_uu))):
        rc, out, err, fl = uudecode_model(["-o", "out"], stdin=raw)
        eq("uudecode %s self-check" % label,
           (rc, out, err, fl), (0, b"", b"", {"out": b"Cat"}))
    rc, out, err, fl = uudecode_model(["-o", "/dev/stdout"], stdin=enc_uu)
    eq("uudecode stdout self-check",
       (rc, out, err, fl), (0, b"Cat", b"", {}))
    rc, out, err, fl = uudecode_model(["-o", "out"], stdin=b"hello\r")
    eq("uudecode no-begin lowbit self-check",
       (rc, out, err, fl),
       (1, b"", b'uudecode: missing or bad "begin" line\x8D', {}))
    rc, out, err, fl = uudecode_model(["-o", "out"], stdin=b"begin-base64 644 out\rQQ==\r====\r")
    eq("uudecode b64 pad self-check",
       (rc, out, err, fl), (0, b"", b"", {"out": b"A"}))
    rc, out, err, fl = uudecode_model(["-o"])
    eq("uudecode usage self-check", (rc, out, err), (2, b"", UUD_USAGE))


# ------------------------------------------------------------------- cases

CASES = []


def case(name, tool):
    def deco(fn):
        CASES.append((name, tool, fn))
        return fn
    return deco


@case("provenance: shipped /bin/{pathchk,sum,tsort,uuencode,uudecode}",
      "all")
def _(g):
    for t in TOOLS:
        p = g.bins[t]
        check(p.is_file(), "missing extracted /bin/%s" % t)
        raw = p.read_bytes()
        sha = hashlib.sha256(raw).hexdigest()
        n, h = PINNED[t]
        check(len(raw) == n and sha == h,
              "/bin/%s provenance mismatch: size=%d sha256=%s" %
              (t, len(raw), sha))
        print("  provenance /bin/%-8s size=%-5d sha256=%s" %
              (t, len(raw), sha))


@case("pathchk: options, clusters, --, bare - and operand ordering",
      "pathchk")
def _(g):
    usage_cases = (["-x"], ["--bad"], ["-p-"], ["-x", "name"],
                   ["-p", "-x", "name"])
    for args in usage_cases:
        r = run_checked(g, "pathchk", args)
        eq("pathchk usage %r" % args, (r.rc, r.out, r.err),
           (2, b"", PATHCHK_USAGE))
    for args in ([], ["--"], ["-p"], ["-P"], ["-pP"], ["-Pp"]):
        r = run_checked(g, "pathchk", args)
        eq("pathchk no-operand %r" % args, (r.rc, r.out, r.err),
           (0, b"", b""))
    # clusters, option termination and bare "-" operand
    run_checked(g, "pathchk", ["-pP", "x_y"])
    r = run_checked(g, "pathchk", ["-pP", "--", "-x"])
    eq("pathchk -pP -- -x", (r.rc, r.out, r.err),
       (1, b"", maux_encode("pathchk: -x") + b"\x8D"))
    r = run_checked(g, "pathchk", ["-p", "-"])
    eq("pathchk -p bare -", (r.rc, r.out, r.err), (0, b"", b""))
    r = run_checked(g, "pathchk", ["-pP", "--", "-"])
    eq("pathchk -pP -", (r.rc, r.out, r.err),
       (1, b"", maux_encode("pathchk: -") + b"\x8D"))
    r = run_checked(g, "pathchk", ["-"])
    eq("pathchk default bare -", (r.rc, r.out, r.err),
       (1, b"", maux_encode("pathchk: -") + b"\x8D"))
    # first non-option ends option parsing: trailing -p is an operand
    r = run_checked(g, "pathchk", ["file", "-p"])
    eq("pathchk option after operand", (r.rc, r.out, r.err),
       (1, b"", maux_encode("pathchk: -p") + b"\x8D"))
    r = run_checked(g, "pathchk", ["--", "-p"])
    eq("pathchk -- -p", (r.rc, r.out, r.err),
       (1, b"", maux_encode("pathchk: -p") + b"\x8D"))


@case("pathchk: default limits, charset and intermediate-dir existence",
      "pathchk")
def _(g):
    valid = ["name.txt", "a" * 15, "x..y", "a//b", "A.B",
             "a" * 15 + "/" + "b" * 15 + "/" + "c" * 15 + "/" + "d" * 15 + "/"]
    for operand in valid:
        r = run_checked(g, "pathchk", [operand])
        eq("pathchk valid %r" % operand, (r.rc, r.out, r.err),
           (0, b"", b""))
    invalid = ["a" * 16, "_x", "x_y", "a" * 15 + "/" + "a" * 16,
               "a" * 15 + "/" + "b" * 15 + "/" + "c" * 15 + "/" + "d" * 15 + "e/"]
    for operand in invalid:
        r = run_checked(g, "pathchk", [operand])
        eq("pathchk invalid %r" % operand, (r.rc, r.out, r.err),
           (1, b"", maux_encode("pathchk: " + operand) + b"\x8D"))
    # existence: existing regular prefix fails, directory/missing pass,
    # leaf is never checked, and an absolute path skips its volume component
    existence = (
        (["f/leaf"], {"F": b"X"}, (), 1),
        (["d/leaf"], {}, ("D",), 0),
        (["missing/leaf"], {}, (), 0),
        (["f"], {"F": b"X"}, (), 0),
        (["/VOL/f/leaf"], {"F": b"X"}, (), 1),
        (["/VOL/d/leaf"], {}, ("D",), 0),
        (["/VOL/leaf"], {}, (), 0),
    )
    for args, files, dirs, want_rc in existence:
        r = run_checked(g, "pathchk", args, files=files, dirs=dirs)
        want_err = (maux_encode("pathchk: " + args[0]) + b"\x8D"
                    if want_rc else b"")
        eq("pathchk existence %r" % args, (r.rc, r.out, r.err),
           (want_rc, b"", want_err))
    r = run_checked(g, "pathchk",
                    ["f/leaf", "d/leaf", "missing/leaf", "ok"],
                    files={"F": b"X"}, dirs=("D",))
    eq("pathchk multi-operand continue", (r.rc, r.out, r.err),
       (1, b"", maux_encode("pathchk: f/leaf") + b"\x8D"))


@case("pathchk: -p portable charset/limits and -P empty/hyphen rules",
      "pathchk")
def _(g):
    for operand in ("f/leaf", "_x", "a-b.c", "a" * 14, a_port_path(254)):
        r = run_checked(g, "pathchk", ["-p", operand], files={"F": b"X"})
        eq("pathchk -p valid %r" % operand, (r.rc, r.out, r.err),
           (0, b"", b""))
    for operand in ("a" * 15, "a" * 15 + "/b", a_port_path(255)):
        r = run_checked(g, "pathchk", ["-p", operand])
        eq("pathchk -p invalid %r" % operand, (r.rc, r.out, r.err),
           (1, b"", maux_encode("pathchk: " + operand) + b"\x8D"))
    r = run_checked(g, "pathchk", ["-p", ""])
    eq("pathchk -p empty passes", (r.rc, r.out, r.err), (0, b"", b""))
    r = run_checked(g, "pathchk", ["-P", ""])
    eq("pathchk -P empty fails", (r.rc, r.out, r.err),
       (1, b"", maux_encode("pathchk: ") + b"\x8D"))
    for args in (["-P", "--", "-x"], ["-pP", "--", "-"], ["-P", "--", "-"]):
        r = run_checked(g, "pathchk", args)
        eq("pathchk -P %r" % args, (r.rc, r.out, r.err),
           (1, b"", maux_encode("pathchk: " + args[-1]) + b"\x8D"))
    r = run_checked(g, "pathchk", ["-P", "a//b"])
    eq("pathchk -P empty internal component", (r.rc, r.out, r.err),
       (0, b"", b""))


def a_port_path(total):
    """Build a -p path of total chars with 18 components <=14."""
    assert total >= 18 + 17
    sumlen = total - 17
    comps = [14] * 16
    rest = sumlen - sum(comps)
    assert 2 <= rest <= 28, rest
    a = min(14, rest - 1)
    comps += [a, rest - a]
    assert len(comps) == 18 and sum(comps) == sumlen
    return "/".join("a" * c for c in comps)


@case("sum: V7 checksum, block boundaries, LF/CR/CRLF and pipe stdin",
      "sum")
def _(g):
    literal = ((b"", "00000 0"), (b"a", "00097 1"), (b"ab", "32914 1"),
               (b"abc", "16556 1"), (b"hello\r\n", "18501 1"))
    for data, text in literal:
        for pipe in (True, False):
            r = run_checked(g, "sum", [], stdin=data, pipe=pipe)
            eq("sum literal %r pipe=%s" % (data, pipe),
               (r.rc, r.out, r.err), (0, maux_line(text), b""))
    # raw byte matrix / 511/512/513 block boundaries / binary high-bit
    matrices = (
        b"a\nb\r\nc\x8d",
        bytes(range(256)),
        bytes(range(255, -1, -1)),
        b"\x00" * 511,
        b"x" * 512,
        b"\xff" * 513,
        b"\x8d" * 1024,
    )
    for data in matrices:
        for pipe in (True, False):
            r = run_checked(g, "sum", [], stdin=data, pipe=pipe)
            eq("sum matrix pipe=%s len=%d" % (pipe, len(data)),
               (r.rc, r.out, r.err), (0, sum_line(data), b""))
    r = run_checked(g, "sum", [], stdin=b"x" * 512)
    eq("sum 512B block literal", r.out, sum_line(b"x" * 512))
    check(r.out.endswith(b"\xA0\xB1\x8D"), "sum 512B expected 1 block")
    r = run_checked(g, "sum", [], stdin=b"\xff" * 513)
    eq("sum 513B block literal", r.out,
       sum_line(b"\xff" * 513))


@case("sum: multi-file names, missing/dir/-- operands and exit statuses",
      "sum")
def _(g):
    files = {"F": b"abc", "G": b"x" * 512}
    r = run_checked(g, "sum", ["f", "g"], files=files, pipe=False)
    eq("sum multi-file", r.out,
       sum_line(b"abc", "f") + sum_line(b"x" * 512, "g"))
    r = run_checked(g, "sum", ["f", "missing", "g"], files=files)
    eq("sum continues after missing", (r.rc, r.out, r.err),
       (1, sum_line(b"abc", "f") + sum_line(b"x" * 512, "g"),
        maux_encode("sum: cannot open ") + hb_arg("missing") + b"\x8D"))
    for arg in ("nope", "--", "-x", "", "d"):
        r = run_checked(g, "sum", [arg], dirs=("d",) if arg == "d" else ())
        eq("sum operand %r" % arg, (r.rc, r.out, r.err),
           (1, b"", maux_encode("sum: cannot open ") + hb_arg(arg) + b"\x8D"))
    # source has no getopt: -- and -x are file operands, not options
    r = run_checked(g, "sum", ["--"], files=files)
    eq("sum -- not an option", r.rc, 1)
    # file input remains untouched
    r = run_checked(g, "sum", ["f"], files=files)
    eq("sum input unchanged", r.files["f"], b"abc")


@case("sum: 16-bit byte-count saturation and block-add wrap (KNOWN DEFECT)",
      "sum")
def _(g):
    # 65024: (65024+511)=65535 -> 127 blocks (no wrap)
    d65024 = b"a" * 65024
    r = run_checked(g, "sum", [], stdin=d65024)
    eq("sum 65024 blocks literal", r.out, sum_line(d65024))
    check(r.out.endswith(b"\xB1\xB2\xB7\x8D"), "sum 65024 expected 127 blocks: %r" % r.out)
    # KNOWN DEFECT (SUM-BLOCK-16BIT-WRAP): 65025+511 wraps 16-bit to 0.
    d65025 = b"a" * 65025
    r = run_checked(g, "sum", [], stdin=d65025)
    eq("sum 65025 wrap literal", r.out, sum_line(d65025))
    check(r.out.endswith(b"\xB0\x8D"), "sum 65025 expected wrapped 0 blocks: %r" % r.out)
    # 65537: BYTES saturates at 65535, checksum still covers all bytes,
    # blocks wraps to 0.  Literal pin from source model/guest observation.
    d65537 = b"abcd" * (65537 // 4) + b"a"
    r = run_checked(g, "sum", ["f"], files={"F": d65537})
    eq("sum 65537 literal", r.out,
       maux_encode("43198 0") + b"\xA0" + hb_arg("f") + b"\x8D")
    print("  KNOWN DEFECT SUM-BLOCK-16BIT-WRAP pinned at >=65025 bytes")


@case("tsort: DAG tie-break, declarations, whitespace and file/stdin/pipe",
      "tsort")
def _(g):
    cases = (
        (b"a b\x8da c\x8db d\x8dc d\x8d", b"a\x8db\x8dc\x8dd\x8d"),
        (b"x x\x8dy y\x8d", b"x\x8dy\x8d"),
        (b"b a\x8dc b\x8d", b"c\x8db\x8da\x8d"),
        (b"a b\x8da b\x8db c\x8d", b"a\x8db\x8dc\x8d"),
        (b"a b \t\x8d", b"a\x8db\x8d"),
        (b"a\xA0b\x8Dc\x89d\x8D", b"a\x8Db\x8Dc\x8Dd\x8D"),
        (b"  \t\x8d\x89", b""),
        (b"", b""),
    )
    for data, want in cases:
        for pipe in (True, False):
            r = run_checked(g, "tsort", [], stdin=data, pipe=pipe)
            eq("tsort stdin %r pipe=%s" % (data, pipe),
               (r.rc, r.out, r.err), (0, want, b""))
    hi = maux_encode("a b\rc d\r")
    for pipe in (True, False):
        r = run_checked(g, "tsort", [], stdin=hi, pipe=pipe)
        eq("tsort high-bit stdin pipe=%s" % pipe,
           (r.rc, r.out, r.err),
           (0, b"\xE1\x8D\xE2\x8D\xE3\x8D\xE4\x8D", b""))
    r = run_checked(g, "tsort", ["f"], files={"F": hi})
    eq("tsort file high-bit", (r.rc, r.out, r.err),
       (0, b"\xE1\x8D\xE2\x8D\xE3\x8D\xE4\x8D", b""))
    r = run_checked(g, "tsort", ["f"], files={"F": b"a b\x8d"})
    eq("tsort file low-bit", (r.rc, r.out, r.err),
       (0, b"a\x8Db\x8D", b""))
    eq("tsort input unchanged", r.files["f"], b"a b\x8d")


@case("tsort: usage, missing file, odd tokens, cycles and token truncation",
      "tsort")
def _(g):
    for args in (["a", "b"], ["f", "g"]):
        r = run_checked(g, "tsort", args)
        eq("tsort usage %r" % args, (r.rc, r.out, r.err),
           (2, b"", TSORT_USAGE))
    r = run_checked(g, "tsort", ["missing"])
    eq("tsort missing file", (r.rc, r.out, r.err),
       (1, b"", maux_encode("tsort: cannot open ") + hb_arg("missing") + b"\x8D"))
    r = run_checked(g, "tsort", ["d"], dirs=("D",))
    eq("tsort dir operand", (r.rc, r.out, r.err),
       (1, b"", maux_encode("tsort: cannot open ") + hb_arg("d") + b"\x8D"))
    for data in (b"a b\x8dc\x8d", b"a b\x8dc\x8d ",
                 b"a b\nc\n", b"a b\r\nc\r\n", b"a b\nc",
                 bytes(c | 0x80 for c in b"a b\nc\n")):
        r = run_checked(g, "tsort", [], stdin=data)
        eq("tsort odd %r" % data, (r.rc, r.out, r.err),
           (1, b"", maux_line("tsort: odd number of tokens")))
    r = run_checked(g, "tsort", [], stdin=b"a b\x8db a\x8d")
    eq("tsort cycle", (r.rc, r.out, r.err),
       (1, b"a\x8Db\x8D",
        maux_encode("tsort: cycle in data") + b"\x8Da\x8Db\x8D"))
    r = run_checked(g, "tsort", [], stdin=b"r a\x8da b\x8db a\x8d")
    eq("tsort prefix+cycle", (r.rc, r.out, r.err),
       (1, b"r\x8Da\x8Db\x8D",
        maux_encode("tsort: cycle in data") + b"\x8Da\x8Db\x8D"))
    # token >15 chars truncates to 15; same 15-char prefix aliases one node
    r = run_checked(g, "tsort", [], stdin=b"a" * 20 + b" " + b"b" * 20 + b"\x8d")
    eq("tsort long tokens", r.out,
       b"a" * 15 + b"\x8D" + b"b" * 15 + b"\x8D")
    r = run_checked(g, "tsort", [],
                    stdin=b"a" * 15 + b"X " + b"a" * 15 + b"Y\x8d")
    eq("tsort truncated-prefix alias", (r.rc, r.out, r.err),
       (0, b"a" * 15 + b"\x8D", b""))
    # A2-3617: LF is a delimiter in both polarities; CRLF is two adjacent
    # delimiters (no phantom token); final unterminated line works too.
    hb = lambda raw: bytes(c | 0x80 for c in raw)
    lf_cases = (
        (b"a b\x8dc d\n", b"a\x8Db\x8Dc\x8Dd\x8D"),
        (b"a b\nc d\n", b"a\x8Db\x8Dc\x8Dd\x8D"),
        (hb(b"a b\nc d\n"), b"\xE1\x8D\xE2\x8D\xE3\x8D\xE4\x8D"),
        (b"a b\r\nc d\r\n", b"a\x8Db\x8Dc\x8Dd\x8D"),
        (b"\n\r\n\r\r\na b\n\n", b"a\x8Db\x8D"),
        (b"a b\nc d", b"a\x8Db\x8Dc\x8Dd\x8D"),
    )
    for data, want in lf_cases:
        for pipe in (True, False):
            r = run_checked(g, "tsort", [], stdin=data, pipe=pipe)
            eq("tsort LF delim %r pipe=%s" % (data, pipe),
               (r.rc, r.out, r.err), (0, want, b""))
    r = run_checked(g, "tsort", ["f"], files={"F": b"a b\nc d\n"})
    eq("tsort LF file", (r.rc, r.out, r.err),
       (0, b"a\x8Db\x8Dc\x8Dd\x8D", b""))


@case("uuencode: usage/options/--, file selection and error exits",
      "uuencode")
def _(g):
    for args in ([], ["-m"], ["-x", "name"], ["--bad", "name"],
                 ["a", "b", "c"], ["-m", "a", "b", "c"]):
        r = run_checked(g, "uuencode", args)
        eq("uuencode usage %r" % args, (r.rc, r.out, r.err),
           (2, b"", UU_USAGE))
    r = run_checked(g, "uuencode", ["missing", "name"])
    eq("uuencode missing input", (r.rc, r.out, r.err),
       (1, b"", maux_encode("uuencode: cannot open ") + hb_arg("missing") + b"\x8D"))
    r = run_checked(g, "uuencode", ["d", "name"], dirs=("D",))
    eq("uuencode dir input", (r.rc, r.out, r.err),
       (1, b"", maux_encode("uuencode: cannot open ") + hb_arg("d") + b"\x8D"))
    # first operand is the file: "name -m" tries to open file name, not -m
    r = run_checked(g, "uuencode", ["name", "-m"], stdin=b"Cat")
    eq("uuencode option after operand is filename", r.rc, 1)
    # file input + -- decode pathname starting '-'; clusters accepted
    r = run_checked(g, "uuencode", ["f", "out.bin"], files={"F": b"Cat"})
    eq("uuencode file Cat literal", (r.rc, r.out, r.err),
       (0, UU_CAT.replace(maux_encode("begin 644 name"),
                          maux_encode("begin 644 out.bin")), b""))
    r = run_checked(g, "uuencode", ["--", "-name"], stdin=b"a")
    eq("uuencode -- decode name", (r.rc, r.out, r.err),
       (0, maux_encode("begin 644 -name") +
        b"\x8D\xA1\xB8\xB0\xE0\xE0\x8D\xE0\x8D\xE5\xEE\xE4\x8D", b""))
    r = run_checked(g, "uuencode", ["-mm", "name"], stdin=b"Cat")
    eq("uuencode -m cluster", (r.rc, r.out, r.err),
       (0, UUB64_CAT, b""))
    r = run_checked(g, "uuencode", ["-m", "--", "/path/Name.bin"],
                    stdin=b"Cat")
    eq("uuencode -m -- path header", (r.rc, r.out, r.err),
       (0, maux_encode("begin-base64 644 /path/Name.bin") +
        b"\x8D\xD1\xB2\xC6\xB0\x8D\xBD\xBD\xBD\xBD\x8D", b""))


@case("uuencode: historical chunks, backquote zero groups and binary input",
      "uuencode")
def _(g):
    for data in (b"", b"Cat", b"\x00\x00\x00", b"\x00\x01\x02",
                 bytes(range(46)), bytes(range(256)),
                 b"\xff\x00\x80" * 100, b"a" * 45, b"a" * 46, b"a" * 90):
        for pipe in (True, False):
            r = run_checked(g, "uuencode", ["name"], stdin=data, pipe=pipe)
            eq("uuencode uu len=%d pipe=%s" % (len(data), pipe),
               (r.rc, r.out, r.err), (0, uuencode_model(["name"], stdin=data)[1], b""))
    # line/chunk structure pins: 45-byte chunks, 60 body chars + CR,
    # 45/46 boundaries and empty input trailer
    r = run_checked(g, "uuencode", ["name"], stdin=b"a" * 45)
    lines = r.out.split(b"\x8D")
    eq("uuencode 45 lines", len(lines), 5)  # header, one body, backtick, end, tail
    eq("uuencode 45 body length", len(lines[1]), 61)  # 1 length + 60 chars
    r = run_checked(g, "uuencode", ["name"], stdin=b"a" * 46)
    lines = r.out.split(b"\x8D")
    eq("uuencode 46 lines", len(lines), 6)
    eq("uuencode 46 line lens", [len(lines[1]), len(lines[2])], [61, 5])
    r = run_checked(g, "uuencode", ["name"], stdin=b"")
    eq("uuencode empty literal", r.out,
       maux_encode("begin 644 name") + b"\x8D\xE0\x8D\xE5\xEE\xE4\x8D")


@case("uuencode: -m base64 alphabet, 57-byte chunks, padding and trailer",
      "uuencode")
def _(g):
    for data in (b"", b"A", b"AB", b"ABC", b"Cat", bytes(range(256)),
                 b"b" * 56, b"b" * 57, b"b" * 58, b"b" * 114, b"b" * 115):
        for pipe in (True, False):
            r = run_checked(g, "uuencode", ["-m", "name"], stdin=data,
                            pipe=pipe)
            eq("uuencode -m len=%d pipe=%s" % (len(data), pipe),
               (r.rc, r.out, r.err),
               (0, uuencode_model(["-m", "name"], stdin=data)[1], b""))
    r = run_checked(g, "uuencode", ["-m", "name"], stdin=b"Cat")
    eq("uuencode -m Cat literal", r.out, UUB64_CAT)
    r = run_checked(g, "uuencode", ["-m", "name"], stdin=b"b" * 57)
    lines = r.out.split(b"\x8D")
    eq("uuencode -m 57 lines", len(lines), 4)
    eq("uuencode -m 57 body len", len(lines[1]), 76)
    r = run_checked(g, "uuencode", ["-m", "name"], stdin=b"")
    eq("uuencode -m empty literal", r.out,
       maux_encode("begin-base64 644 name") + b"\x8D\xBD\xBD\xBD\xBD\x8D")


@case("uudecode: usage/options, -o attached/separated/last and errors",
      "uudecode")
def _(g):
    for args in (["-x"], ["-o"], ["f", "g"], ["-o", "x", "f", "g"]):
        r = run_checked(g, "uudecode", args, stdin=b"")
        eq("uudecode usage %r" % args, (r.rc, r.out, r.err),
           (2, b"", UUD_USAGE))
    enc = b"begin 644 out\r#0V%T\r`\rend\r"
    r = run_checked(g, "uudecode", ["-oout"], stdin=enc)
    eq("uudecode -o attached", (r.rc, r.out, r.err, r.files),
       (0, b"", b"", {"out": b"Cat"}))
    r = run_checked(g, "uudecode", ["-o", "a", "-ob"], stdin=enc)
    eq("uudecode -o last wins", (r.rc, r.out, r.err, r.files),
       (0, b"", b"", {"b": b"Cat"}))
    r = run_checked(g, "uudecode", ["--", "src"], files={"SRC": enc})
    eq("uudecode -- file", (r.rc, r.out, r.err, r.files),
       (0, b"", b"", {"out": b"Cat", "src": enc}))
    r = run_checked(g, "uudecode", ["src"], files={"SRC": enc})
    eq("uudecode file input", (r.rc, r.out, r.err, r.files),
       (0, b"", b"", {"out": b"Cat", "src": enc}))
    r = run_checked(g, "uudecode", ["missing"], stdin=enc)
    eq("uudecode missing source", (r.rc, r.out, r.err, r.files),
       (1, b"", maux_encode("uudecode: cannot open ") + hb_arg("missing") + b"\x8D",
        {}))
    r = run_checked(g, "uudecode", ["-"], stdin=enc)
    eq("uudecode dash opens literal file", (r.rc, r.out, r.err, r.files),
       (1, b"", maux_encode("uudecode: cannot open ") + hb_arg("-") + b"\x8D",
        {}))
    # first operand ends options -> two operands = usage
    r = run_checked(g, "uudecode", ["src", "-o", "x"], files={"SRC": enc})
    eq("uudecode option after operand usage", (r.rc, r.out, r.err),
       (2, b"", UUD_USAGE))


@case("uudecode: LF/CR/CRLF/high-bit normalization, noise and headers",
      "uudecode")
def _(g):
    enc_uu = b"begin 644 out\r#0V%T\r`\rend\r"
    enc_b64 = b"begin-base64 644 out\rQ2F0\r====\r"
    variants = (
        ("uu CR", enc_uu, b"Cat"),
        ("uu LF", enc_uu.replace(b"\r", b"\n"), b"Cat"),
        ("uu CRLF", enc_uu.replace(b"\r", b"\r\n"), b"Cat"),
        ("uu high-bit CR", bytes(0x8D if b == 0x0D else (b | 0x80)
                                 for b in enc_uu), b"Cat"),
        ("b64 CR", enc_b64, b"Cat"),
        ("b64 LF", enc_b64.replace(b"\r", b"\n"), b"Cat"),
        ("b64 CRLF", enc_b64.replace(b"\r", b"\r\n"), b"Cat"),
        ("b64 high-bit LF", bytes(0x8D if b == 0x0D else
                                  ((0x8D if b == 0x0A else b) | 0x80)
                                  for b in enc_b64.replace(b"\r", b"\n")),
         b"Cat"),
    )
    for label, raw, want in variants:
        for pipe in (True, False):
            r = run_checked(g, "uudecode", ["-o", "out"], stdin=raw,
                            pipe=pipe)
            eq("uudecode %s pipe=%s" % (label, pipe),
               (r.rc, r.out, r.err, r.files),
               (0, b"", b"", {"out": want}))
    # leading mail/banner noise and trailing garbage after trailer
    noisy = (b"From: someone\r\nSubject: test\n\n"
             + enc_uu.replace(b"\r", b"\r\n") + b"trailing junk\n")
    r = run_checked(g, "uudecode", ["-o", "out"], stdin=noisy)
    eq("uudecode noise+trailing", (r.rc, r.out, r.err, r.files),
       (0, b"", b"", {"out": b"Cat"}))
    # header mode digits are skipped/discarded; header name used when no -o
    hdrname_enc = b"begin 999/CASE Name.txt\r#0V%T\r`\rend\r"
    r = run_checked(g, "uudecode", [], stdin=hdrname_enc)
    eq("uudecode header name", (r.rc, r.out, r.err, r.files),
       (0, b"", b"", {"case name.txt": b"Cat"}))
    # -o /dev/stdout writes decoded bytes raw, creates no file
    for payload in (b"", b"Cat", bytes(range(256))):
        for mode in ("-m", None):
            args = (["-m", "name"] if mode else ["name"])
            enc = uuencode_model(args, stdin=payload)[1]
            r = run_checked(g, "uudecode", ["-o", "/dev/stdout"], stdin=enc)
            eq("uudecode stdout roundtrip len=%d mode=%s" % (len(payload), mode),
               (r.rc, r.out, r.err, r.files),
               (0, payload, b"", {}))


@case("uudecode: padding/all groups, truncated/malformed bodies and errors",
      "uudecode")
def _(g):
    enc_uu = b"begin 644 out\r#0V%T\r`\rend\r"
    enc_b64 = b"begin-base64 644 out\rQ2F0\r====\r"
    # no-begin diagnostic is the source's low-bit single-quoted string
    for raw in (b"hello\n", b"", b"beginx\r\n"):
        r = run_checked(g, "uudecode", ["-o", "out"], stdin=raw)
        eq("uudecode no-begin %r" % raw, (r.rc, r.out, r.err, r.files),
           (1, b"", b'uudecode: missing or bad "begin" line\x8D', {}))
    # short/truncated bodies leave the created output with decoded prefix
    short_cases = (
        (b"begin 644 out\r", "short empty"),
        (b"begin 644 out\r#0V%T\r", "short after body"),
        (b"begin-base64 644 out\rQ2F0\r", "b64 short"),
    )
    for raw, label in short_cases:
        r = run_checked(g, "uudecode", ["-o", "out"], stdin=raw)
        want = b"Cat" if b"Q2F0" in raw or b"#0V%T" in raw else b""
        eq("uudecode %s" % label, (r.rc, r.out, r.err, r.files),
           (1, b"", maux_line("uudecode: short file"), {"out": want}))
    malformed = (
        (b"begin 644 out\r\r#0V%T\r`\rend\r", "blank uu body"),
        (b"begin 644 out\rN0V%T\r`\rend\r", "uu length >=46"),
        (b"begin 644 out\r#0V\x7fT\r`\rend\r", "uu invalid body char"),
        (b"begin 644 out\r#0V%T\r`\rend \r", "uu bad end line"),
        (b"begin-base64 644 out\rQ2F0?\r====\r", "b64 invalid char"),
        (b"begin-base64 644 out\rQ===\r====\r", "b64 misplaced pad"),
        (b"begin-base64 644 out\rQUI=AAAA\r====\r", "b64 extra after pad"),
        (b"begin-base64 644 out\rQ2F0\r\r====\r", "b64 blank body line"),
    )
    for raw, label in malformed:
        r = run_checked(g, "uudecode", ["-o", "out"], stdin=raw)
        eq("uudecode malformed %s" % label,
           (r.rc, r.out, r.err), (1, b"", maux_line("uudecode: malformed body")))
    # base64 padding 1 and 2 bytes, multi-line
    for payload in (b"A", b"AB", b"ABC", b"A" * 57, b"A" * 58, bytes(range(255))):
        enc = uuencode_model(["-m", "name"], stdin=payload)[1]
        r = run_checked(g, "uudecode", ["-o", "out"], stdin=enc)
        eq("uudecode b64 decode len=%d" % len(payload),
           (r.rc, r.out, r.err, r.files),
           (0, b"", b"", {"out": payload}))
    # destination directory -> create error, no output file
    r = run_checked(g, "uudecode", ["-o", "d"], stdin=enc_uu, dirs=("D",))
    eq("uudecode create fails on dir", (r.rc, r.out, r.err, r.files),
       (1, b"", maux_line("uudecode: cannot create output file"), {}))


@case("uudecode: output truncation, partial errors and /dev/stdout prefix",
      "uudecode")
def _(g):
    enc_uu = b"begin 644 out\r#0V%T\r`\rend\r"
    # existing longer file is truncated to exact decoded bytes
    r = run_checked(g, "uudecode", ["-o", "out"], stdin=enc_uu,
                    wfiles={"OUT": b"OLD-LONG-CONTENT"})
    eq("uudecode truncate existing", (r.rc, r.out, r.err, r.wfiles["OUT"]),
       (0, b"", b"", b"Cat"))
    # malformed body after one good line keeps only decoded prefix
    partial = b"begin 644 out\r#0V%T\r#0V\x7fT\r`\rend\r"
    r = run_checked(g, "uudecode", ["-o", "out"], stdin=partial,
                    wfiles={"OUT": b"OLD-LONG-CONTENT"})
    eq("uudecode partial malformed", (r.rc, r.out, r.err, r.wfiles["OUT"]),
       (1, b"", maux_line("uudecode: malformed body"), b"Cat"))
    # header-only short truncates existing output to empty
    r = run_checked(g, "uudecode", ["-o", "out"], stdin=b"begin 644 out\r",
                    wfiles={"OUT": b"OLD-LONG-CONTENT"})
    eq("uudecode header-only truncates", (r.rc, r.wfiles["OUT"]),
       (1, b""))
    # no begin line never opens/truncates output
    r = run_checked(g, "uudecode", ["-o", "out"], stdin=b"noise\r",
                    wfiles={"OUT": b"OLD-LONG-CONTENT"})
    eq("uudecode no-begin preserves existing",
       (r.rc, r.out, r.err, r.wfiles["OUT"]),
       (1, b"", b'uudecode: missing or bad "begin" line\x8D',
        b"OLD-LONG-CONTENT"))
    # /dev/stdout partial output before malformed body
    r = run_checked(g, "uudecode", ["-o", "/dev/stdout"], stdin=partial)
    eq("uudecode stdout partial", (r.rc, r.out, r.err, r.files),
       (1, b"Cat", maux_line("uudecode: malformed body"), {}))


@case("round-trip: uuencode -> uudecode both alphabets and line endings",
      "all")
def _(g):
    payloads = (b"", b"Cat", bytes(range(256)), b"\x00\xffline1\r\nline2\n\x8d")
    for payload in payloads:
        for mode in (None, "-m"):
            enc_args = ["name"] if mode is None else ["-m", "name"]
            r1 = run_checked(g, "uuencode", enc_args, stdin=payload)
            encoded = r1.out
            r2 = run_checked(g, "uudecode", ["-o", "decoded"], stdin=encoded)
            eq("roundtrip len=%d mode=%s" % (len(payload), mode),
               (r2.rc, r2.out, r2.err, r2.files),
               (0, b"", b"", {"decoded": payload}))
            # convert high-bit maux CR text to low-bit wire LF/CRLF text
            low = bytes((b & 0x7F) for b in encoded)
            low = low.replace(b"\r", b"\n")
            r3 = run_checked(g, "uudecode", ["-o", "decoded"], stdin=low)
            eq("roundtrip low LF len=%d mode=%s" % (len(payload), mode),
               (r3.rc, r3.out, r3.err, r3.files),
               (0, b"", b"", {"decoded": payload}))
            crlf = bytes((b & 0x7F) for b in encoded).replace(b"\r", b"\r\n")
            r4 = run_checked(g, "uudecode", ["-o", "decoded"], stdin=crlf)
            eq("roundtrip low CRLF len=%d mode=%s" % (len(payload), mode),
               (r4.rc, r4.out, r4.err, r4.files),
               (0, b"", b"", {"decoded": payload}))
    print("  round-trip matrix (uu+base64 x high-bit/LF/CRLF) PASS")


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
                         r.stderr[-1000:])
    return exe


def cardless_check():
    checks = []

    def ck(cond, name, detail=""):
        checks.append((name, bool(cond), detail))

    suite = Path(__file__).resolve()
    ck(suite.is_file(), "tracked suite present: %s" % suite.name)
    ck(HARNESS.is_file(), "tracked cmdsim harness present: %s" % HARNESS.name)
    hc = HARNESS.read_text(encoding="utf-8", errors="replace") \
        if HARNESS.is_file() else ""
    for marker in ("SYSCALL_PC 0xFF00", "SYS_FDSTAT", "CMDSIM_STDIN_PIPE",
                   "case 0xC0:", "case 0xC1:", "case 0xC4:",
                   "case 0xC8:", "case 0xCA:", "case 0xCB:",
                   "case 0xCC:", "case 0xD0:", "--rfile", "--wfile",
                   "--dir", "--dumpdir", "vrEmu6502"):
        ck(marker in hc, "cmdsim harness marker: %s" % marker)
    src = suite.read_text(encoding="utf-8", errors="replace")
    bad_patterns = [
        ("usr-bin-path", re.compile("/usr/" + "bin/")),
        ("which-lookup", re.compile("shutil" + r"\.which\b")),
        ("system-shell", re.compile("os" + r"\.system\(")),
        ("host-tool-subprocess", re.compile(
            "subprocess" + r"\.(?:run|call|check_output)\(\s*\[[^\]]*"
            r"['\"](?:pathchk|sum|tsort|uuencode|uudecode)['\"]")),
    ]
    body = "\n".join(src.splitlines()[1:])
    for label, rx in bad_patterns:
        ck(not rx.search(body), "no host-tool oracle marker: %s" % label)
    # Tracked drop-in contract: no cardless host-only opt-in marker; the
    # behavioral suite needs a staged card and must fail closed without one.
    head10 = "\n".join(src.splitlines()[:10])
    ck(not re.search(r"^# a2-host-only:\s*yes", head10, re.M),
       "card-dependent suite does not opt into --host-only")
    work_root = ROOT / "build" / "tmp"
    work_root.mkdir(parents=True, exist_ok=True)
    work = Path(tempfile.mkdtemp(prefix="a2-3543-cardless-",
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
        print("A2-3543: FAIL (%d cardless structural failures)" % failed)
        return 1
    print("KNOWN GAP/DEFECT pins: " + ", ".join(ref for ref, _ in KNOWN_GAPS))
    print("SUMMARY: %d cardless structural checks passed; shipped-binary "
          "behavioral suite SKIPPED (no staged card; 0 guest runs, "
          "0 MAME boots)" % len(checks))
    print("A2-3543: SKIP (cardless structural stage passed; shipped-binary "
          "behavioral suite skipped without a staged card)")
    # A2_ALLOW_SKIP: explicit --cardless structural-stage contract; never PASS.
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


def verify_binaries(bins, source):
    for t in TOOLS:
        raw = bins[t].read_bytes()
        sha = hashlib.sha256(raw).hexdigest()
        n, h = PINNED[t]
        check(len(raw) == n and sha == h,
              "%s /bin/%s provenance mismatch: size=%d sha256=%s" %
              (source, t, len(raw), sha))


def main(argv=None):
    ap = argparse.ArgumentParser(
        description="A2-3543 shipped 65C02 pathchk/sum/tsort/uuencode/"
                    "uudecode option and edge suite")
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
            print("A2-3543 card: %s size=%d sha256=%s" %
                  (card, card.stat().st_size, card_sha))
        self_check_models()
        print("A2-3543 oracle: independent source-model self-check PASS")
        work_root = ROOT / "build" / "tmp"
        work_root.mkdir(parents=True, exist_ok=True)
        work = Path(tempfile.mkdtemp(prefix="a2-3543-", dir=str(work_root)))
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
                    print("PASS %-66s [%-8s] %2d runs" %
                          (name, tool, g.runs - before))
                except Exception as e:
                    failures.append((name, str(e)))
                    print("FAIL %-66s [%-8s] %2d runs" %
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
                print("A2-3543: FAIL (%d failed cases)" % len(failures))
                return 1
            print("KNOWN GAP/DEFECT pins: " +
                  ", ".join(ref for ref, _ in KNOWN_GAPS))
            print("SUMMARY: %d cases, %d shipped-binary guest runs, "
                  "0 failed, 0 MAME boots" % (len(CASES), g.runs))
            print("A2-3543: PASS (%d cases, %d guest runs, 0 MAME boots; "
                  "shipped /bin/{pathchk,sum,tsort,uuencode,uudecode})" %
                  (len(CASES), g.runs))
            return 0
        finally:
            if args.keep:
                print("work dir kept: %s" % work)
            else:
                shutil.rmtree(work, ignore_errors=True)
    except SetupError as e:
        print("A2-3543: SETUP ERROR: %s" % e, file=sys.stderr)
        return 2
    except Failure as e:
        print("A2-3543: FAIL: %s" % e, file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
