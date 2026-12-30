#!/usr/bin/env python3
# a2-host-only: yes
"""A2-3154: option/edge/lines coverage for shipped /bin/{fold,expand,unexpand}.

Executes the actual 65C02 binaries from the direct-workstation card on the
standalone direct-boot cmdsim (vrEmu6502), with no MAME and no host GNU
mocks.  Every expected value is produced by an independent Python model of
the shipped maux sources (fold.s, expand.s, unexpand.s + uxrun.s and liba's
getopt.s/argv.s) at the raw-byte level, including maux's high-bit/CR ($8D)
text wire format.  A few key vectors are also pinned literally so the model
itself cannot silently drift.

Scope check: at the current base the direct-workstation card ships native
assembly fold, expand and unexpand (line endings normalized by A2-3321/
A2-3352: CR, LF and CRLF are one terminator and emit $8D).  /bin/rev is
NOT shipped on that card:
rev is an sbase C port carried by the maux-unix.po/coreutils-ext image, not
the direct-workstation card.  The suite records and asserts that absence
rather than testing a non-shipped binary as if it were present.

Coverage:
  * fold: -b/-s/-w and clusters, attached/separated -w, width 1..120 plus
    the digit-accumulator 8-bit wrap edges, --/- operand handling, missing
    files/dirs/multiple errors, per-file reset, LF/CR/$8D/CRLF/mixed bytes,
    CRLF folding (either polarity), tabs/backspace column math in both
    polarities, tab-overshoot/empty-row quirk, -s last-blank carryover/replay,
    raw-byte mode, 80/120/255/256/600-byte rows, chunked pipe/file I/O, long
    output >512 B.
  * expand: -t periodic vs explicit lists (comma and blank separators),
    default every 8, strictly-increasing/16-stop/120-cap parser edges and
    8-bit accumulation wrap, -t repeated, --/- operands, errors, both tab
    and backspace polarities, LF/CR/$8D/CRLF/mixed normalized to $8D,
    backspace floor, CR column reset, non-reset of column across files,
    saturation/wrap at column 250/256, long/chunked pipe/file I/O.
  * unexpand: -a/-t (and -t implies -a), option parsing/errors, leading-only
    vs every-run conversion, whole-run length rule (single blank never
    converts; one-byte segment in a >=2 run converts), tabs/spaces/backspace
    runs in both polarities, backspace floor, explicit-list past-last
    non-conversion, blank polarity normalization, CR/LF/CRLF normalized to
    $8D, per-file reset, 119/120 blank boundary, long/chunked pipe/file I/O.
  * provenance: card extraction SHA-256/size pins for fold/expand/unexpand,
    /bin/rev absence (cat + stat), source-card integrity re-check after the
    run, plus a fresh-checkout cardless structural stage.

An explicitly requested/env card, a2minix, simulator, provenance target or
prerequisite failure exits 2 (setup error); the script never reports SKIP.
With no staged card and no explicit request, a fresh checkout runs the
tracked cardless structural stage instead.
"""

import argparse
import hashlib
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path
from typing import Any, Dict, Iterator, List, Optional, Sequence, Tuple

ROOT = Path(__file__).resolve().parents[2]
CARD_CANDIDATES = (ROOT / "build" / "disks" / "maux-direct-workstation.hdv",)
TOOLS = ("fold", "expand", "unexpand")
ABSENT = ("rev",)

# Pinned shipped-binary provenance (size, SHA-256), clean base b951861e
# build from the pinned maux 1.0 + 49-patch stack (includes A2-3321 line
# ending normalization in expand/unexpand/uxrun and A2-3352 fold/head
# LF+CRLF acceptance).
EXPECTED = {
    "fold": (
        2388,
        "5ebb93ab2bdb48e072d4a57366cb6ec1763e92538d2fae323d58b32044a9f8af",
    ),
    "expand": (
        2264,
        "41613b9c512a41547a9ed19fa64841679f8b9b909f4a8e307cb9620771a1e9d0",
    ),
    "unexpand": (
        2620,
        "3e42be0bd0806e107848c69bfd191ce8a62e1288f8f46d3138173be5e27b43bc",
    ),
}

HARNESS_REL = Path("os/maux/direct/test/cmdsim_a2_3154.c")
USAGE = {
    "fold": b"usage: fold [-bs] [-w width] [file ...]\n",
    "expand": b"usage: expand [-t tablist] [file ...]\n",
    "unexpand": b"usage: unexpand [-a] [-t tablist] [file ...]\n",
}

TABCH = 0x89
BSCH = 0x88
BLANKSP = 0xA0
CRH = 0x8D
CRL = 0x0D
LF = 0x0A
MAXWIDTH = 120
MAXSTOPS = 16
PENDPCAP = 120


class SetupError(Exception):
    pass


class Failure(Exception):
    pass


# ---------------------------------------------------------------------------
# maux byte helpers and fixed fixtures
# ---------------------------------------------------------------------------
def hb(data: bytes) -> bytes:
    """Set bit 7 on every byte (maux high-bit argv/text)."""
    return bytes((b | 0x80) for b in data)


def hbs(text: str) -> bytes:
    return hb(text.encode("ascii"))


def text_enc(data: bytes) -> bytes:
    """maux text wire encoding: LF -> $8D, every byte high-bit set."""
    out = bytearray()
    for b in data:
        out.append(CRH if b == LF else (b | 0x80))
    return bytes(out)


def norm_lines(data: bytes) -> Iterator[int]:
    """GETBYTE line normalization (A2-3321/A2-3352): CR, LF or CRLF in
    either polarity is one $8D terminator; a CR looks ahead and swallows
    an immediately following LF.  Other bytes pass through unchanged."""
    cr_seen = False
    for b in data:
        if cr_seen:
            cr_seen = False
            if b == 0x0A or b == 0x8A:
                continue
        if b == 0x0D or b == 0x8D:
            cr_seen = True
            yield CRH
        elif b == 0x0A or b == 0x8A:
            yield CRH
        else:
            yield b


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


FIX: Dict[str, bytes] = {
    "EMPTY": b"",
    "UNTERM": b"abcdefghij",
    "ABC": b"abc",
    "LF": b"alpha\tbeta\n  two\n",
    "CR": b"alpha\tbeta\r  two\r",
    "APPLE": text_enc(b"alpha\tbeta\n  two\n"),
    "CRLF": b"alpha\tbeta\r\n  two\r\n",
    "ACRLF": text_enc(b"alpha\tbeta\n") + b"\n" +
             text_enc(b"  two\n") + b"\n",
    "MIX": b"ab\rcd\x8def\ngh\r\nij",
    "NUL": b"a\x00b\tc\r\x00d\x8d",
    "RAWTL": b"a\tb\x08c\n",
    "HILO": bytes([0x61, 0xE1, 0x20, 0xA0, 0x09, 0x89,
                   0x08, 0x88, 0x0A, 0x8A, 0x0D, 0x0A, 0x8D]),
    "FOLDTABS": text_enc(b"a\tb\n\tc\nabc\bd\n"),
    "FOLDLONG": b"G" * 600 + b"\x8d",
    "W80": b"A" * 80 + b"\x8d" + b"B" * 81 + b"\x8d",
    "W120": b"C" * 120 + b"\x8d" + b"D" * 121 + b"\x8d",
    "W255": b"E" * 255 + b"\x8d",
    "W256": b"F" * 256 + b"\x8d",
    "SFOLD": text_enc(b"ab cd efgh\n"),
    "SFOLD2": text_enc(b"a   b c  d\n"),
    "SW": text_enc(b"abc  defgh ij\n"),
    "ETAB_H": b"a\x89b",
    "ETAB_L": b"a\tb",
    "EBS_H": b"ab\x88\x89c",
    "EBS_L": b"ab\x08\tc",
    "EF1": b"ab",
    "EF2": b"\tc",
    "ELONG": b"a\t" * 100,
    "ECOL247": b"a" * 247 + b"\t" + b"b",
    "ECOL248": b"a" * 248 + b"\t" + b"b",
    "ECOL250": b"a" * 250 + b"\t" + b"b",
    "ECOL_SAT": b"a" * 260 + b"\t\tb",
    "EMIX": b"ab\tc\nX\tY\r\nZ\x8dQ\bR",
    "ETABMIX": text_enc(b"a\tb\n\tc\t\tX\b\tZ\n"),
    "U8": b"\xa0" * 8 + hbs("x"),
    "U7": b"\xa0" * 7 + hbs("x"),
    "U16": b"\xa0" * 16 + hbs("x"),
    "U9": b"\xa0" * 9 + hbs("x"),
    "U_DEF": b"\xa0" * 8 + hbs("ab") + b"\xa0" * 8 + hbs("cd"),
    "U_CROSS": hbs("1234567") + b"\xa0" * 2 + hbs("x"),
    "U_ONE": hbs("1234567") + b"\xa0" + hbs("x"),
    "U_BS1": hbs("ab") + b"\x88" + b"\xa0" * 8 + hbs("x"),
    "U_BS2": hbs("abcdefgh") + b"\x88" + b"\xa0" * 8 + hbs("x"),
    "U_BS0": b"\x88" * 2 + b"\xa0" * 2 + hbs("x"),
    "U_TABRUN": b"\x89\xa0" + hbs("x"),
    "U_SPACETAB": b"\xa0\x89" + hbs("x"),
    "U_LOW": b" " + b"\xa0" * 7 + hbs("x"),
    "U_LOW2": b" \t\x08" + hbs("x"),
    "U_16COL": hbs("ab") + b"\xa0" * 16 + hbs("x"),
    "U_PAST": b"\xa0" * 8 + hbs("x"),
    "U_MIX": (b"\xa0" * 8 + hbs("ab") + b"\xa0" * 8 + hbs("cd") + b"\x8d" +
              b"1234567  x\r" + b"\xa0" * 8 + hbs("y") + b"\x0a" +
              b"\xa0" * 8 + hbs("z")),
    "U_F1": b"\xa0" * 8 + hbs("ab"),
    "U_F2": b"\xa0" * 8 + hbs("cd"),
    "U_LONG": b"\xa0" * 8 + hbs("abcdefghij" * 60),
    "U120": b"\xa0" * 120 + hbs("x"),
    "U119": b"\xa0" * 119 + hbs("x"),
    "U_X": b"\xa0" * 8 + hbs("x") + b"\x8d",
    "U_Y": b"\xa0" * 8 + hbs("y") + b"\x8d",
    "U_LOWX": b" " + b"\xa0" * 7 + hbs("x") + b"\x8d",
    "U_CR": b"\xa0" * 8 + hbs("x") + b"\r" + b"\xa0" * 8 + hbs("y") + b"\x8d",
    "U_UNTERM": b"\xa0" * 8 + hbs("abc"),
}


def fdict(*names: str) -> Dict[str, bytes]:
    return {n: FIX[n] for n in names}


# ---------------------------------------------------------------------------
# independent source-level models
# ---------------------------------------------------------------------------
def parse_getopt(argv: Sequence[str], optspec: str
                 ) -> Optional[Tuple[List[Tuple[str, Optional[str]]],
                                     List[str]]]:
    """liba getopt.s: argv[0] is the program name; returns opts + operands."""
    flags = set()
    arg_letters = set()
    i = 0
    while i < len(optspec):
        c = optspec[i]
        i += 1
        if i < len(optspec) and optspec[i] == ":":
            arg_letters.add(c)
            i += 1
        else:
            flags.add(c)
    optind = 1
    pos = 0
    opts: List[Tuple[str, Optional[str]]] = []
    while True:
        if pos == 0:
            if optind >= len(argv):
                break
            word = argv[optind]
            if not word or word[0] != "-" or len(word) == 1:
                break
            if len(word) >= 2 and word[1] == "-" and len(word) == 2:
                optind += 1
                break
            pos = 1
        word = argv[optind]
        if pos >= len(word):
            optind += 1
            pos = 0
            continue
        ch = word[pos]
        pos += 1
        if ch not in flags and ch not in arg_letters:
            return None
        if ch in arg_letters:
            if pos < len(word):
                arg = word[pos:]
                optind += 1
                pos = 0
            else:
                optind += 1
                if optind >= len(argv):
                    return None
                arg = argv[optind]
                optind += 1
                pos = 0
            opts.append((ch, arg))
        else:
            opts.append((ch, None))
            if pos >= len(word):
                optind += 1
                pos = 0
    return opts, list(argv[optind:])


def parse_width(arg: str) -> Optional[int]:
    """fold.s PARSEW: 8-bit accumulator, 1..120, non-digit/empty -> None."""
    if not arg:
        return None
    acc = 0
    for ch in arg:
        if ch < "0" or ch > "9":
            return None
        if acc >= 26:
            return None
        acc = (acc * 10 + (ord(ch) - 48)) & 0xFF
    if acc == 0 or acc > MAXWIDTH:
        return None
    return acc


def parse_stops(arg: str) -> Optional[List[int]]:
    """expand.s/unexpand.s TPARSE: ascending 1..120, 16 max, 8-bit accum."""
    stops: List[int] = []
    n = len(arg)
    i = 0
    while True:
        while i < n and arg[i] in " ,":
            i += 1
        if i >= n:
            break
        acc = 0
        have = False
        while i < n and "0" <= arg[i] <= "9":
            if acc >= 26:
                return None
            acc = (acc * 10 + (ord(arg[i]) - 48)) & 0xFF
            have = True
            i += 1
        if not have:
            return None
        if acc == 0 or acc > MAXWIDTH:
            return None
        if stops:
            if len(stops) >= MAXSTOPS:
                return None
            if acc <= stops[-1]:
                return None
        stops.append(acc)
    if not stops:
        return None
    return stops


def mli_key(name: str) -> str:
    """cmdsim mli_path semantics: basename, ProDOS uppercase."""
    out = ""
    for ch in name:
        c = ord(ch) & 0x7F
        if c == ord("/"):
            out = ""
            continue
        out += chr(c)
    return out.upper()


def usage_result(tool: str) -> Tuple[int, bytes, bytes]:
    return 2, b"", text_enc(USAGE[tool])


def open_error(tool: str, name: str) -> bytes:
    return text_enc(("%s: cannot open %s\n" % (tool, name)).encode("ascii"))


def next_stop(col: int, stops: Sequence[int]) -> int:
    """NEXTSTOP/PERSTOP shared math; NEWCOL is a 1-byte store."""
    if len(stops) == 1:
        stop = stops[0]
        return (col + stop - (col % stop)) & 0xFF
    for s in stops:
        if s > col:
            return s
    return (col + 1) & 0xFF


def is_stop(col: int, stops: Sequence[int]) -> bool:
    if len(stops) == 1:
        return (col % stops[0]) == 0
    return col in stops


def parse_fold_opts(argv: Sequence[str]
                    ) -> Optional[Tuple[bool, bool, int, List[str]]]:
    r = parse_getopt(argv, "bsw:")
    if r is None:
        return None
    opts, operands = r
    want_b = False
    want_s = False
    width = 80
    for ch, arg in opts:
        if ch == "b":
            want_b = True
        elif ch == "s":
            want_s = True
        elif ch == "w":
            assert arg is not None
            w = parse_width(arg)
            if w is None:
                return None
            width = w
    return want_b, want_s, width, operands


def parse_expand_opts(argv: Sequence[str]
                      ) -> Optional[Tuple[List[int], List[str]]]:
    r = parse_getopt(argv, "t:")
    if r is None:
        return None
    opts, operands = r
    stops: Optional[List[int]] = None
    for _ch, arg in opts:
        assert arg is not None
        st = parse_stops(arg)
        if st is None:
            return None
        stops = st
    if stops is None:
        stops = [8]
    return stops, operands


def parse_unexpand_opts(argv: Sequence[str]
                        ) -> Optional[Tuple[bool, List[int], List[str]]]:
    r = parse_getopt(argv, "at:")
    if r is None:
        return None
    opts, operands = r
    want_a = False
    stops: Optional[List[int]] = None
    for ch, arg in opts:
        if ch == "a":
            want_a = True
        elif ch == "t":
            assert arg is not None
            st = parse_stops(arg)
            if st is None:
                return None
            stops = st
            want_a = True
    if stops is None:
        stops = [8]
    return want_a, stops, operands


def resolve_sources(tool: str, operands: Sequence[str],
                    files: Dict[str, bytes], dirs: Sequence[str],
                    stdin: bytes) -> Tuple[List[bytes], bytes]:
    out_err = bytearray()
    srcs: List[bytes] = []
    if not operands:
        srcs.append(stdin)
        return srcs, bytes(out_err)
    files_up = {k.upper(): v for k, v in files.items()}
    dirs_up = {d.upper() for d in dirs}
    for name in operands:
        key = mli_key(name)
        if key in files_up and key not in dirs_up:
            srcs.append(files_up[key])
        else:
            out_err.extend(open_error(tool, name))
    return srcs, bytes(out_err)


def fold_stream(data: bytes, want_b: bool, want_s: bool, width: int,
                out: bytearray) -> None:
    row = bytearray()
    col = 0

    def place(b: int) -> None:
        if len(row) < 140:  # BUFCAP
            row.append(b)

    def flushrow() -> None:
        nonlocal row, col
        if want_s:
            last = -1
            for idx, b in enumerate(row):
                nb = b | 0x80
                if nb == BLANKSP or nb == TABCH:
                    last = idx
            if last >= 0:
                cut = last + 1
                out.extend(row[:cut])
                out.append(CRH)
                carry = bytes(row[cut:])
                col = 0
                for b in carry:
                    nb = b | 0x80
                    if want_b:
                        col = (col + 1) & 0xFF
                    elif nb == TABCH:
                        col = ((col & 0xF8) + 8) & 0xFF
                    elif nb == BSCH:
                        if col != 0:
                            col -= 1
                    else:
                        col = (col + 1) & 0xFF
                row = bytearray(carry)
                return
        out.extend(row)
        out.append(CRH)
        row = bytearray()
        col = 0

    def append1(b: int) -> None:
        nonlocal col, row
        while True:
            if want_b:
                newcol = (col + 1) & 0xFF
                if newcol <= width or col == 0:
                    col = newcol
                    place(b)
                    return
                flushrow()
                continue
            nb = b | 0x80
            if nb == TABCH:
                newcol = ((col & 0xF8) + 8) & 0xFF
                if newcol <= width or col == 0:
                    col = newcol
                    place(b)
                    return
                flushrow()
                continue
            if nb == BSCH:
                if col != 0:
                    col -= 1
                place(b)
                return
            newcol = (col + 1) & 0xFF
            if newcol <= width or col == 0:
                col = newcol
                place(b)
                return
            flushrow()

    for b in norm_lines(data):
        if b == CRH:
            out.extend(row)
            out.append(CRH)
            row = bytearray()
            col = 0
        else:
            append1(b)
    if row:
        out.extend(row)
        row = bytearray()
        col = 0


def model_fold(argv: Sequence[str], files: Dict[str, bytes],
               dirs: Sequence[str], stdin: bytes) -> Tuple[int, bytes, bytes]:
    p = parse_fold_opts(argv)
    if p is None:
        return usage_result("fold")
    want_b, want_s, width, operands = p
    srcs, err = resolve_sources("fold", operands, files, dirs, stdin)
    out = bytearray()
    for data in srcs:
        fold_stream(data, want_b, want_s, width, out)
    rc = 1 if err else 0
    return rc, bytes(out), err


def model_expand(argv: Sequence[str], files: Dict[str, bytes],
                 dirs: Sequence[str], stdin: bytes) -> Tuple[int, bytes, bytes]:
    p = parse_expand_opts(argv)
    if p is None:
        return usage_result("expand")
    stops, operands = p
    srcs, err = resolve_sources("expand", operands, files, dirs, stdin)
    out = bytearray()
    col = 0
    for data in srcs:
        for b in norm_lines(data):
            nb = b | 0x80
            if b == CRH:
                out.append(CRH)
                col = 0
            elif nb == TABCH:
                newcol = next_stop(col, stops)
                while col < newcol:
                    out.append(BLANKSP)
                    col = (col + 1) & 0xFF
                col = newcol
            elif nb == BSCH:
                out.append(BSCH)
                if col != 0:
                    col -= 1
            else:
                out.append(b)
                if col < 250:
                    col += 1
    rc = 1 if err else 0
    return rc, bytes(out), err


def model_unexpand(argv: Sequence[str], files: Dict[str, bytes],
                   dirs: Sequence[str],
                   stdin: bytes) -> Tuple[int, bytes, bytes]:
    p = parse_unexpand_opts(argv)
    if p is None:
        return usage_result("unexpand")
    want_a, stops, operands = p
    srcs, err = resolve_sources("unexpand", operands, files, dirs, stdin)
    out = bytearray()
    for data in srcs:
        col = 0
        passthru = False
        pendbuf = bytearray()
        pendcnt = 0
        runstcol = 0

        def flush_run() -> None:
            nonlocal col, pendcnt, pendbuf
            if pendcnt < 2:
                out.extend(pendbuf[:pendcnt])
                pendcnt = 0
                pendbuf = bytearray()
                return
            col = runstcol
            segstart = 0
            ridx = 0
            while ridx < pendcnt:
                b = pendbuf[ridx] if ridx < len(pendbuf) else 0
                if b == TABCH:
                    col = next_stop(col, stops)
                elif b == BSCH:
                    if col != 0:
                        col -= 1
                else:
                    if col < 250:
                        col += 1
                if is_stop(col, stops):
                    out.append(TABCH)
                    segstart = ridx + 1
                ridx += 1
            end = pendcnt if pendcnt < len(pendbuf) else len(pendbuf)
            out.extend(pendbuf[segstart:end])
            pendcnt = 0
            pendbuf = bytearray()

        for b in norm_lines(data):
            if b == CRH:
                if pendcnt:
                    flush_run()
                out.append(CRH)
                col = 0
                pendcnt = 0
                passthru = False
                pendbuf = bytearray()
                continue
            if passthru:
                out.append(b)
                continue
            nb = b | 0x80
            if nb == BLANKSP or nb == TABCH or nb == BSCH:
                if pendcnt == 0:
                    runstcol = col
                if len(pendbuf) < PENDPCAP:
                    pendbuf.append(nb)
                pendcnt = (pendcnt + 1) & 0xFF
                if nb == TABCH:
                    col = next_stop(col, stops)
                elif nb == BSCH:
                    if col != 0:
                        col -= 1
                else:
                    if col < 250:
                        col += 1
            else:
                if pendcnt:
                    flush_run()
                out.append(b)
                if col < 250:
                    col += 1
                if not want_a:
                    passthru = True
        if pendcnt:
            flush_run()
    rc = 1 if err else 0
    return rc, bytes(out), err


MODELS = {
    "fold": model_fold,
    "expand": model_expand,
    "unexpand": model_unexpand,
}


# ---------------------------------------------------------------------------
# host runner / staging
# ---------------------------------------------------------------------------
def run_cmd(argv: Sequence[str], timeout: int = 120,
            env: Optional[Dict[str, str]] = None,
            allow_fail: bool = False) -> subprocess.CompletedProcess:
    try:
        p = subprocess.run([str(a) for a in argv], capture_output=True,
                           timeout=timeout, env=env)
    except subprocess.TimeoutExpired:
        raise Failure("command timed out: %s" % " ".join(map(str, argv)))
    if p.returncode != 0 and not allow_fail:
        raise SetupError("command failed rc=%d: %s\n%s" %
                         (p.returncode, " ".join(map(str, argv)),
                          p.stderr.decode("utf-8", "replace")[-2000:]))
    return p


def ensure_a2minix() -> Path:
    a2m = ROOT / "build" / "tools" / "a2minix"
    if a2m.is_file() and os.access(str(a2m), os.X_OK):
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
    envp = os.environ.get("A2_3154_HDV")
    if envp:
        p = Path(envp)
        if p.is_file() and p.stat().st_size > 0:
            return p
        raise SetupError("A2_3154_HDV missing/empty: %s" % p)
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
        print("ok   /bin/%s absent from shipped card %s "
              "(recorded: sbase/coreutils-ext image, not direct workstation)"
              % (name, card))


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

    def run(self, tool: str, argv: Sequence[str], *,
            files: Optional[Dict[str, bytes]] = None,
            dirs: Sequence[str] = (),
            stdin: Optional[bytes] = None,
            in_fds: Optional[Dict[int, bytes]] = None,
            fdstat: Optional[Dict[int, int]] = None,
            read_chunk: Optional[Dict[int, int]] = None,
            write_chunk: Optional[Dict[int, int]] = None,
            log_io: bool = False,
            want_log: bool = False,
            cycle_limit: int = 80000000) -> RunResult:
        self.runs += 1
        rd = self.work / ("run_%05d" % self.runs)
        rd.mkdir(parents=True, exist_ok=True)
        opts: List[str] = []
        for a in argv:
            opts += ["--arg", a]
        files = files or {}
        check(len(files) <= 16, "too many fixture files for cmdsim")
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
        if b"unimplemented syscall" in p.stderr:
            raise Failure("harness hit unimplemented syscall: %s" %
                          p.stderr.decode("utf-8", "replace")[-500:])
        log = logp.read_text(errors="replace") if logp.is_file() else ""
        events = [ln for ln in log.splitlines() if ln.strip()]
        if p.returncode == 125:
            raise SetupError("cmdsim harness failure (%s): %s" %
                             (self.current_case,
                              p.stderr.decode("utf-8", "replace")[-1000:]))
        if p.returncode == 124:
            raise Failure("guest timeout (%s): %s" %
                          (self.current_case,
                           p.stderr.decode("utf-8", "replace")))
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


def expect_model(g: Guest, tool: str, argv: Sequence[str],
                 files: Optional[Dict[str, bytes]] = None,
                 dirs: Sequence[str] = (),
                 stdin: bytes = b"",
                 what: str = "",
                 **kw: Any) -> RunResult:
    files = files or {}
    r = g.run(tool, argv, files=files, dirs=dirs, stdin=stdin, **kw)
    mrc, mout, merr = MODELS[tool](argv, files, dirs, stdin)
    expect(r, rc=mrc, out=mout, err=merr,
           what=("%s [%s] %r" % (what, tool, list(argv))).strip())
    return r


# ---------------------------------------------------------------------------
# test cases
# ---------------------------------------------------------------------------
CASES: List[Tuple[str, str, Any]] = []


def case(name: str, tool: str):
    def deco(fn):
        CASES.append((name, tool, fn))
        return fn
    return deco


@case("fold_usage_options_and_errors", "fold")
def fold_options(g: Guest) -> None:
    usage = text_enc(USAGE["fold"])
    data = fdict("SFOLD")
    # unknown/malformed options and missing -w argument -> usage rc 2
    bad = [
        ["fold", "-h"], ["fold", "--help"], ["fold", "-x"],
        ["fold", "-b", "-h"], ["fold", "-s", "-x"], ["fold", "-w"],
        ["fold", "-w", "0"], ["fold", "-w0"], ["fold", "-w", "121"],
        ["fold", "-w121"], ["fold", "-w", "256"], ["fold", "-w", "260"],
        ["fold", "-w", "999"], ["fold", "-w", ""], ["fold", "-w", "4x"],
        ["fold", "-w4s"], ["fold", "-w", "-1"], ["fold", "-w", "+4"],
        ["fold", "-bw"], ["fold", "-bsx"], ["fold", "-w4", "-w0"],
        ["fold", "-w4", "-x"], ["fold", "--bogus"],
    ]
    for argv in bad:
        r = g.run("fold", argv, files=data, stdin=FIX["SFOLD"])
        mrc, mout, merr = model_fold(argv, data, (), FIX["SFOLD"])
        check(mrc == 2 and mout == b"" and merr == usage,
              "model expected fold usage for %r" % (argv,))
        expect(r, rc=2, out=b"", err=usage, what="fold usage %r" % (argv,))
    # width parser accepts leading zeros, 1/120 endpoints, and the 8-bit
    # accumulator wrap (257->1, 258->2, 259->3) just like the shipped code.
    accepted = [
        ["fold", "-w1"], ["fold", "-w4"], ["fold", "-w", "0004"],
        ["fold", "-w", "120"], ["fold", "-w120"], ["fold", "-w", "000120"],
        ["fold", "-w", "26"], ["fold", "-w", "257"], ["fold", "-w", "258"],
        ["fold", "-w", "259"], ["fold", "-w0000000004"],
    ]
    for argv in accepted:
        r = expect_model(g, "fold", argv, files=data, stdin=FIX["SFOLD"],
                         what="fold accepted width")
        check(r.rc == 0, "accepted width returned %r" % argv)
    # clusters, attached/separated -w, ordering and repeated -w (last wins)
    for argv in (
        ["fold", "-bs"], ["fold", "-sb"], ["fold", "-b", "-s"],
        ["fold", "-bw4"], ["fold", "-sw4"], ["fold", "-w4", "-s"],
        ["fold", "-w", "5", "-w", "3"], ["fold", "-w3", "-w5"],
        ["fold", "-s", "-b", "-w4"], ["fold", "-w4", "--"],
    ):
        expect_model(g, "fold", argv, files=data, stdin=FIX["SFOLD"],
                     what="fold option form")
    # -- ends options; bare - is a (missing) operand, not stdin
    r = expect_model(g, "fold", ["fold", "--"], stdin=FIX["SFOLD"],
                     what="fold -- stdin")
    expect(r, rc=0, out=FIX["SFOLD"], err=b"",
           what="fold -- stdin literal")
    r = expect_model(g, "fold", ["fold", "--", "-w4"], stdin=b"",
                     what="fold -- -w4 operand")
    check(r.rc == 1 and r.err == open_error("fold", "-w4"), "fold -- -w4")
    r = expect_model(g, "fold", ["fold", "-"], stdin=b"",
                     what="fold bare - operand")
    check(r.rc == 1 and r.err == open_error("fold", "-"), "fold bare -")
    # operating on files: missing, dir, multiple errors, continue good files
    files = {"GOOD": b"abcde\r", "GOOD2": b"123456789\r", "EMPTY": b""}
    expect_model(g, "fold", ["fold", "GOOD"], files=files,
                 stdin=b"", what="fold good file")
    expect_model(g, "fold", ["fold", "-w4", "GOOD", "MISSING", "GOOD2"],
                 files=files, stdin=b"", what="fold missing middle")
    expect_model(g, "fold", ["fold", "MISSING", "GOOD", "nope", "DIR"],
                 files=files, dirs=["DIR"], stdin=b"",
                 what="fold multiple errors/dir")
    expect_model(g, "fold", ["fold", "EMPTY"], files=files, stdin=b"",
                 what="fold empty file")
    expect_model(g, "fold", ["fold"], files=files, stdin=b"",
                 what="fold stdin empty")
    # full-path operand succeeds via basename; missing full path echoed raw
    expect_model(g, "fold", ["fold", "/ROOT/A3154/P/GOOD"], files=files,
                 stdin=b"", what="fold full path")
    expect_model(g, "fold", ["fold", "/ROOT/A3154/P/nope"], files=files,
                 stdin=b"", what="fold missing full path")
    # options after first operand become operands
    expect_model(g, "fold", ["fold", "GOOD", "-w4"], files=files,
                 stdin=b"", what="fold options after operand")
    # usage wins before any file is opened
    expect_model(g, "fold", ["fold", "-h", "MISSING"], files=files,
                 stdin=b"", what="fold usage precedence")
    # lowercase operand resolves the uppercase harness file, error preserves it
    expect_model(g, "fold", ["fold", "-w4", "good", "missing_file"],
                 files=files, stdin=b"", what="fold case")


@case("fold_line_endings_and_files", "fold")
def fold_lines_files(g: Guest) -> None:
    # Every line-ending form through stdin pipe and file fdstat, and as a file
    for name in ("LF", "CR", "APPLE", "CRLF", "ACRLF", "MIX", "NUL",
                 "RAWTL", "HILO", "EMPTY", "UNTERM", "FOLDTABS"):
        files = fdict(name)
        expect_model(g, "fold", ["fold", "-b"], files=files, stdin=b"",
                     what="fold file %s -b" % name)
        expect_model(g, "fold", ["fold"], files=files, stdin=b"",
                     what="fold file %s default" % name)
        for typ in (1, 3):
            r = expect_model(g, "fold", ["fold", "-b"], stdin=FIX[name],
                             fdstat={0: typ, 1: typ},
                             what="fold stdin %s fdstat%d" % (name, typ))
            expect_model(g, "fold", ["fold", "-w5"], stdin=FIX[name],
                         fdstat={0: typ, 1: typ},
                         what="fold stdin %s -w5 fd%d" % (name, typ))
    # explicit literals pin the shipped CR/LF/CRLF -> $8D normalization
    r = expect_model(g, "fold", ["fold", "-b"], stdin=b"a\r\nb\r\n",
                     what="fold CRLF literal")
    expect(r, rc=0, out=b"a\x8db\x8d", err=b"",
           what="fold CRLF exact bytes")
    r = expect_model(g, "fold", ["fold", "-b"], stdin=b"a\nb\rc\x8dd\r",
                     what="fold mixed literal")
    expect(r, rc=0, out=b"a\x8db\x8dc\x8dd\x8d", err=b"",
           what="fold mixed exact bytes")
    r = expect_model(g, "fold", ["fold", "-w", "4"], stdin=b"abcdefgh\r",
                     what="fold w4 literal")
    expect(r, rc=0, out=b"abcd\x8defgh\x8d", err=b"",
           what="fold w4 exact bytes")
    # multiple files are independent (no carried row/column across operands);
    # missing file between good ones contributes only its stderr line.
    files = {"A": b"abcde", "B": b"fghij", "C": b"xy\r"}
    r = expect_model(g, "fold", ["fold", "-w4", "A", "B"], files=files,
                     stdin=b"", what="fold two files reset")
    expect(r, rc=0, out=b"abcd\x8defghi\x8dj", err=b"",
           what="fold two files exact")
    r = expect_model(g, "fold", ["fold", "-w4", "A", "NOPE", "B"],
                     files=files, stdin=b"", what="fold missing between files")
    expect(r, rc=1, out=b"abcd\x8defghi\x8dj",
           err=open_error("fold", "NOPE"),
           what="fold missing between exact")
    # one valid file followed by error: errflag 1 but payload still exactly once
    expect_model(g, "fold", ["fold", "C", "NOPE"], files=files, stdin=b"",
                 what="fold error after file")
    # empty stdin vs empty file both exit 0 with no bytes
    expect_model(g, "fold", ["fold"], stdin=b"", what="fold empty stdin")
    # model matrix across fixtures x widths/modes, all through pipe and file
    for name in ("LF", "CR", "APPLE", "CRLF", "MIX", "FOLDTABS", "RAWTL",
                 "UNTERM", "FOLDLONG"):
        for opts in (["-b"], [], ["-s"], ["-w5"], ["-b", "-w7"],
                     ["-s", "-w5"], ["-s", "-b", "-w6"]):
            expect_model(g, "fold", ["fold"] + opts + ["D"],
                         files={"D": FIX[name]}, stdin=b"",
                         what="fold matrix %s %r" % (name, opts))
            expect_model(g, "fold", ["fold"] + opts, stdin=FIX[name],
                         fdstat={0: 3, 1: 2},
                         what="fold stdin matrix %s %r" % (name, opts))


@case("fold_columns_tabs_bs_and_widths", "fold")
def fold_columns(g: Guest) -> None:
    # tab expansion, backspace, overshoot and width boundary vectors
    for width in range(1, 13):
        for name in ("FOLDTABS", "RAWTL", "HILO", "SFOLD2", "SW"):
            expect_model(g, "fold", ["fold", "-w", str(width), "D"],
                         files={"D": FIX[name]}, stdin=b"",
                         what="fold col w%d %s" % (width, name))
    # tab/BS differences between column mode and -b (low-bit tab/BS are raw)
    for argv in (
        ["fold", "-w4"], ["fold", "-b", "-w4"],
        ["fold", "-w5"], ["fold", "-b", "-w5"],
        ["fold", "-w8"], ["fold", "-b", "-w8"],
    ):
        for data in (FIX["FOLDTABS"], FIX["RAWTL"], FIX["HILO"],
                     text_enc(b"\t\t\n"), text_enc(b"abcd\b\b\bX\n"),
                     text_enc(b"\tX"), b"\tX\r", b"\x08\x08X\r"):
            expect_model(g, "fold", argv, stdin=data,
                         what="fold tab/bs %r %r" % (argv, data[:8]))
    # explicit width boundary literal
    r = expect_model(g, "fold", ["fold", "-w", "8"], stdin=b"12345678\r",
                     what="fold width8 exact")
    expect(r, rc=0, out=b"12345678\x8d", err=b"",
           what="fold width8 exact bytes")
    expect_model(g, "fold", ["fold", "-w", "8"], stdin=b"123456789\r",
                 what="fold width9 overflow")
    # 80/120/255/256/600 byte rows, stdout >512 and chunked I/O
    for name in ("W80", "W120", "W255", "W256", "FOLDLONG"):
        for opts in ([], ["-w120"], ["-w7"], ["-b"]):
            expect_model(g, "fold", ["fold"] + opts + ["D"],
                         files={"D": FIX[name]}, stdin=b"",
                         what="fold long %s %r" % (name, opts))
    r = expect_model(g, "fold", ["fold", "-w", "120", "FOLDLONG"],
                     files=fdict("FOLDLONG"), stdin=b"",
                     read_chunk={3: 7}, write_chunk={1: 13},
                     log_io=True, fdstat={1: 3}, what="fold chunked long")
    check(len([e for e in r.events if e.startswith("read fd=3 ")]) > 10,
          "fold chunked expected many file reads: %d" % len(r.events))
    check(len([e for e in r.events if e.startswith("write fd=1 ")]) > 10,
          "fold chunked expected many writes: %d" % len(r.events))
    # stdin pipe chunked + output file type
    r = expect_model(g, "fold", ["fold", "-w", "10"], stdin=FIX["FOLDLONG"],
                     fdstat={0: 1, 1: 2}, read_chunk={0: 3},
                     write_chunk={1: 7}, log_io=True,
                     what="fold pipe chunked")
    check(len([e for e in r.events if e.startswith("read fd=0 ")]) > 100,
          "fold pipe expected many reads")
    check(len([e for e in r.events if e.startswith("write fd=1 ")]) > 50,
          "fold pipe expected many writes")
    # stdout fdstat types all yield the same bytes
    for typ in (1, 2, 3, 0x80):
        expect_model(g, "fold", ["fold", "-w6", "D"],
                     files={"D": FIX["FOLDTABS"]}, stdin=b"",
                     fdstat={1: typ}, what="fold stdout fdstat %d" % typ)


@case("fold_s_break_columns", "fold")
def fold_s_breaks(g: Guest) -> None:
    # -s breaks after last high-bit blank; low-bit space/tab are NOT blanks
    for argv in (
        ["fold", "-s", "-w5"], ["fold", "-w5"],
        ["fold", "-s", "-w6"], ["fold", "-s", "-b", "-w5"],
        ["fold", "-s", "-b", "-w6"], ["fold", "-s", "-w4"],
    ):
        for data in (
            FIX["SFOLD"], FIX["SFOLD2"], FIX["SW"],
            text_enc(b"a b c d e f\n"),
            text_enc(b"  ab  cd  ef\n"),
            b"a b c d e f\r",
            b"ab cd efgh\r",
            b"\xa0X Y\r",
        ):
            expect_model(g, "fold", argv, stdin=data,
                         what="fold -s %r %r" % (argv, data[:12]))
    # header vectors and blank-at-boundary/trailing-blank carryover
    for data, want in (
        (text_enc(b"ab cd efgh\n"),
         text_enc(b"ab \n") + text_enc(b"cd \n") + hbs("efgh") + b"\x8d"),
        (text_enc(b"a   b c  d\n"),
         text_enc(b"a   \n") + hbs("b c  ") + b"\x8d" +
         hbs("d") + b"\x8d"),
        (text_enc(b"a b c d e\n"),
         text_enc(b"a b \n") + hbs("c d e") + b"\x8d"),
    ):
        r = expect_model(g, "fold", ["fold", "-s", "-w5"], stdin=data,
                         what="fold -s exact")
        expect(r, rc=0, out=want, err=b"", what="fold -s exact bytes")
    # blank exactly on width boundary and all-blank rows
    for data in (text_enc(b"abcde fgh\n"), text_enc(b"     \n"),
                 text_enc(b"   abcd\n"), text_enc(b"abcd   \n")):
        for opts in (["-s", "-w5"], ["-b", "-s", "-w5"], ["-s", "-w3"]):
            expect_model(g, "fold", ["fold"] + opts, stdin=data,
                         what="fold -s boundary")
    # carryover can exceed width via a later tab/BS; model must match
    for data in (text_enc(b"a\t\t\tX\n"), text_enc(b"ab\bcd efgh\n"),
                 text_enc(b"a\tb\tc\td\te\n")):
        for width in (3, 5, 8, 15):
            for opts in ([f"-w{width}"], ["-s", f"-w{width}"],
                         ["-s", "-b", f"-w{width}"]):
                expect_model(g, "fold", ["fold"] + opts, stdin=data,
                             what="fold -s tricky")
    # large width -s line with blanks
    big = (hbs("word ") * 80) + b"\x8d"
    r = expect_model(g, "fold", ["fold", "-s", "-w", "120"], stdin=big,
                     what="fold -s long")
    check(r.rc == 0 and len(r.out) > 400, "fold -s long output too small")
    # multi-file independent state under -s
    files = {"A": text_enc(b"ab cd ef\n"), "B": text_enc(b"12 34 56\n")}
    expect_model(g, "fold", ["fold", "-s", "-w4", "A", "B"], files=files,
                 stdin=b"", what="fold -s multi-file")


@case("expand_usage_options_and_stops", "expand")
def expand_options(g: Guest) -> None:
    usage = text_enc(USAGE["expand"])
    data = fdict("ETAB_H")
    bad = [
        ["expand", "-a"], ["expand", "-h"], ["expand", "--help"],
        ["expand", "-x"], ["expand", "-t"], ["expand", "-t", ""],
        ["expand", "-t", ","], ["expand", "-t", " "],
        ["expand", "-t", "0"], ["expand", "-t0"],
        ["expand", "-t", "121"], ["expand", "-t121"],
        ["expand", "-t", "256"], ["expand", "-t", "260"],
        ["expand", "-t", "269"], ["expand", "-t", "4,10,10"],
        ["expand", "-t", "10,4"],
        ["expand", "-t", "4x"], ["expand", "-t", "+4"],
        ["expand", "-t", "-4"], ["expand", "-t", "4,0"],
        ["expand", "-t", "0,4"], ["expand", "-t", "5 5"],
        ["expand", "-t", "1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17"],
        ["expand", "-t", "4", "-x"], ["expand", "-t4", "-t", "bad"],
    ]
    for argv in bad:
        r = g.run("expand", argv, files=data, stdin=FIX["ETAB_H"])
        mrc, mout, merr = model_expand(argv, data, (), FIX["ETAB_H"])
        check(mrc == 2 and mout == b"" and merr == usage,
              "model expected expand usage for %r" % (argv,))
        expect(r, rc=2, out=b"", err=usage, what="expand usage %r" % (argv,))
    accepted = [
        ["expand", "-t4"], ["expand", "-t", "4"],
        ["expand", "-t", "0004"], ["expand", "-t4,10"],
        ["expand", "-t", "4 10"], ["expand", "-t", "4 , 10"],
        ["expand", "-t", "4,,8"],
        ["expand", "-t", "1"], ["expand", "-t", "120"],
        ["expand", "-t", "000120"], ["expand", "-t", "26"],
        ["expand", "-t", "257"], ["expand", "-t", "258"],
        ["expand", "-t", "259"], ["expand", "-t", ",".join(
            str(i) for i in range(1, 17))],
        ["expand", "-t4", "-t8"], ["expand", "-t4,10", "-t", "2,5"],
        ["expand", "-t", "4", "--"],
    ]
    for argv in accepted:
        expect_model(g, "expand", argv, files=data, stdin=FIX["ETAB_H"],
                     what="expand accepted")
    # -- and operands
    r = expect_model(g, "expand", ["expand", "--"], stdin=FIX["ETAB_H"],
                     what="expand -- stdin")
    expect(r, rc=0, out=b"a" + b"\xa0" * 7 + b"b", err=b"",
           what="expand default tab exact")
    expect_model(g, "expand", ["expand", "-"], stdin=b"",
                 what="expand bare - operand")
    expect_model(g, "expand", ["expand", "--", "-t4"], stdin=b"",
                 what="expand -- operand")
    # files, errors, continue, options after operand
    files = {"GOOD": FIX["ETAB_H"], "GOOD2": b"x\ty\r", "EMPTY": b""}
    expect_model(g, "expand", ["expand", "GOOD"], files=files, stdin=b"",
                 what="expand file")
    expect_model(g, "expand", ["expand", "-t4", "GOOD", "MISS", "GOOD2"],
                 files=files, stdin=b"", what="expand missing middle")
    expect_model(g, "expand", ["expand", "MISS", "GOOD", "nope", "DIR"],
                 files=files, dirs=["DIR"], stdin=b"",
                 what="expand multiple errors")
    expect_model(g, "expand", ["expand", "EMPTY"], files=files, stdin=b"",
                 what="expand empty")
    expect_model(g, "expand", ["expand", "GOOD", "-t4"], files=files,
                 stdin=b"", what="expand options after operand")
    expect_model(g, "expand", ["expand", "-h", "MISS"], files=files,
                 stdin=b"", what="expand usage precedence")
    expect_model(g, "expand", ["expand", "/ROOT/GOOD"], files=files,
                 stdin=b"", what="expand path operand")
    expect_model(g, "expand", ["expand", "/ROOT/missing"], files=files,
                 stdin=b"", what="expand missing path")
    expect_model(g, "expand", ["expand", "good"], files=files, stdin=b"",
                 what="expand lowercase operand")


@case("expand_line_endings_and_columns", "expand")
def expand_lines(g: Guest) -> None:
    # explicit tab math/backspace/CR vectors
    r = expect_model(g, "expand", ["expand", "-t4"], stdin=b"ab\tc\r",
                     what="expand -t4 literal")
    expect(r, rc=0, out=b"ab\xa0\xa0c\x8d", err=b"",
           what="expand -t4 exact bytes")
    r = expect_model(g, "expand", ["expand", "-t4,10"],
                     stdin=b"ab\tc\tX\r", what="expand -t4,10 literal")
    expect(r, rc=0, out=b"ab\xa0\xa0c\xa0\xa0\xa0\xa0\xa0X\x8d", err=b"",
           what="expand -t4,10 exact bytes")
    # default every 8, periodic advance from an exact stop, past last stop
    for arg in ("4", "8", "1", "3", "4,10", "1,2,4", "120"):
        for data in (FIX["ETAB_H"], FIX["ETAB_L"], FIX["EBS_H"],
                     FIX["EBS_L"], FIX["EMIX"], FIX["ETABMIX"],
                     FIX["APPLE"], FIX["LF"], FIX["CR"], FIX["CRLF"],
                     FIX["MIX"], FIX["NUL"], FIX["HILO"], b"abc\x00"):
            expect_model(g, "expand", ["expand", "-t", arg], stdin=data,
                         what="expand tab matrix")
            if data is not None:
                expect_model(g, "expand", ["expand", "-t", arg, "D"],
                             files={"D": data}, stdin=b"",
                             what="expand tab matrix file")
    # backspace never below 0, both polarities written as high BS
    for data in (b"\x08\x08a\tb\r", b"\x88\x88a\x89b\x8d",
                 b"abc\x08\x08\x08\x08\td\r", b"ab\t\x08\tX\r"):
        for arg in ("4", "8", "4,10"):
            expect_model(g, "expand", ["expand", "-t", arg], stdin=data,
                         what="expand backspace")
    # line ending exact vectors: CR, LF and CRLF each emit one $8D
    r = expect_model(g, "expand", ["expand"], stdin=b"a\r\nb\x8d\nc",
                     what="expand line ending literal")
    expect(r, rc=0, out=b"a\x8db\x8dc", err=b"",
           what="expand line endings exact")
    # column carries ACROSS files (unlike fold/unexpand) and resets on CR
    files = {"F1": b"ab", "F2": b"\tc", "F3": b"x\ry"}
    r = expect_model(g, "expand", ["expand", "F1", "F2"], files=files,
                     stdin=b"", what="expand cross-file col")
    expect(r, rc=0, out=b"ab" + b"\xa0" * 6 + b"c", err=b"",
           what="expand cross-file col exact")
    expect_model(g, "expand", ["expand", "F1", "MISS", "F2"], files=files,
                 stdin=b"", what="expand error between files")
    expect_model(g, "expand", ["expand", "F1", "F3", "F2"], files=files,
                 stdin=b"", what="expand CR resets before F2")
    # column saturation at 250 and the periodic NEWCOL 8-bit wrap
    for name in ("ECOL247", "ECOL248", "ECOL250", "ECOL_SAT"):
        for opts in ([], ["-t", "4"], ["-t", "8"], ["-t", "1"],
                     ["-t", "4,10"]):
            expect_model(g, "expand", ["expand"] + opts + ["D"],
                         files={"D": FIX[name]}, stdin=b"",
                         what="expand col boundary %s %r" % (name, opts))
    # chunked pipe/file I/O; output > 512 B
    for typ in (1, 3):
        r = expect_model(g, "expand", ["expand", "D"],
                         files={"D": FIX["ELONG"]}, stdin=b"",
                         fdstat={1: typ}, read_chunk={3: 7},
                         write_chunk={1: 11}, log_io=True,
                         what="expand chunked file fd%d" % typ)
        check(len([e for e in r.events if e.startswith("read fd=3 ")]) > 10,
              "expand chunked expected many reads")
        check(len([e for e in r.events if e.startswith("write fd=1 ")]) > 10,
              "expand chunked expected many writes")
        check(len(r.out) > 512, "expand chunked output not >512")
        r = expect_model(g, "expand", ["expand"], stdin=FIX["ELONG"],
                         fdstat={0: typ, 1: typ}, read_chunk={0: 5},
                         write_chunk={1: 9}, log_io=True,
                         what="expand chunked stdin fd%d" % typ)
        check(len([e for e in r.events if e.startswith("read fd=0 ")]) > 20,
              "expand stdin expected many reads")


@case("unexpand_usage_options_and_errors", "unexpand")
def unexpand_options(g: Guest) -> None:
    usage = text_enc(USAGE["unexpand"])
    data = fdict("U8")
    bad = [
        ["unexpand", "-b"], ["unexpand", "-h"], ["unexpand", "--help"],
        ["unexpand", "-x"], ["unexpand", "-t"], ["unexpand", "-t", ""],
        ["unexpand", "-t", ","], ["unexpand", "-t", "0"],
        ["unexpand", "-t0"], ["unexpand", "-t", "121"],
        ["unexpand", "-t121"], ["unexpand", "-t", "256"],
        ["unexpand", "-t", "260"], ["unexpand", "-t", "269"],
        ["unexpand", "-t", "4,10,10"], ["unexpand", "-t", "10,4"],
 ["unexpand", "-t", "4x"],
        ["unexpand", "-t", "+4"], ["unexpand", "-t", "-4"],
        ["unexpand", "-t", "4,0"], ["unexpand", "-t", "1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17"],
        ["unexpand", "-a", "-x"], ["unexpand", "-t4", "-t", "bad"],
        ["unexpand", "-ta4"],
    ]
    for argv in bad:
        r = g.run("unexpand", argv, files=data, stdin=FIX["U8"])
        mrc, mout, merr = model_unexpand(argv, data, (), FIX["U8"])
        check(mrc == 2 and mout == b"" and merr == usage,
              "model expected unexpand usage for %r" % (argv,))
        expect(r, rc=2, out=b"", err=usage, what="unexpand usage %r" % (argv,))
    accepted = [
        ["unexpand"], ["unexpand", "-a"], ["unexpand", "-t4"],
        ["unexpand", "-t", "4"], ["unexpand", "-a", "-t", "4"],
        ["unexpand", "-t4", "-a"], ["unexpand", "-at4"],
        ["unexpand", "-a", "-t4"], ["unexpand", "-t", "4 10"],
        ["unexpand", "-t", "4,10"], ["unexpand", "-t", "120"],
        ["unexpand", "-t", "4,,8"],
        ["unexpand", "-t", "26"], ["unexpand", "-t", "257"],
        ["unexpand", "-t", "259"], ["unexpand", "-t4", "-t8"],
        ["unexpand", "-a", "-a"], ["unexpand", "-t", "4", "--"],
        ["unexpand", "-t", ",".join(str(i) for i in range(1, 17))],
    ]
    for argv in accepted:
        expect_model(g, "unexpand", argv, files=data, stdin=FIX["U8"],
                     what="unexpand accepted")
    r = expect_model(g, "unexpand", ["unexpand", "--"], stdin=FIX["U8"],
                     what="unexpand -- stdin")
    expect(r, rc=0, out=b"\x89" + hbs("x"), err=b"",
           what="unexpand default exact")
    expect_model(g, "unexpand", ["unexpand", "-"], stdin=b"",
                 what="unexpand bare - operand")
    expect_model(g, "unexpand", ["unexpand", "--", "-t4"], stdin=b"",
                 what="unexpand -- operand")
    files = {"GOOD": FIX["U8"], "GOOD2": FIX["U16"], "EMPTY": b""}
    expect_model(g, "unexpand", ["unexpand", "GOOD"], files=files, stdin=b"",
                 what="unexpand file")
    expect_model(g, "unexpand", ["unexpand", "-t4", "GOOD", "MISS",
                                 "GOOD2"], files=files, stdin=b"",
                 what="unexpand missing middle")
    expect_model(g, "unexpand", ["unexpand", "MISS", "GOOD", "nope", "DIR"],
                 files=files, dirs=["DIR"], stdin=b"",
                 what="unexpand multiple errors")
    expect_model(g, "unexpand", ["unexpand", "EMPTY"], files=files,
                 stdin=b"", what="unexpand empty")
    expect_model(g, "unexpand", ["unexpand", "GOOD", "-a"], files=files,
                 stdin=b"", what="unexpand options after operand")
    expect_model(g, "unexpand", ["unexpand", "-h", "MISS"], files=files,
                 stdin=b"", what="unexpand usage precedence")
    expect_model(g, "unexpand", ["unexpand", "/ROOT/GOOD"], files=files,
                 stdin=b"", what="unexpand path")
    expect_model(g, "unexpand", ["unexpand", "/ROOT/missing"], files=files,
                 stdin=b"", what="unexpand missing path")
    expect_model(g, "unexpand", ["unexpand", "good"], files=files, stdin=b"",
                 what="unexpand lowercase operand")


@case("unexpand_conversion_and_lines", "unexpand")
def unexpand_convert(g: Guest) -> None:
    # explicit vectors from unexpand.s/uxrun.s headers
    r = expect_model(g, "unexpand", ["unexpand", "U_DEF"], files=fdict("U_DEF"),
                     stdin=b"", what="unexpand default exact")
    expect(r, rc=0, out=b"\x89" + hbs("ab") + b"\xa0" * 8 + hbs("cd"),
           err=b"", what="unexpand default exact bytes")
    r = expect_model(g, "unexpand", ["unexpand", "-a", "U_DEF"],
                     files=fdict("U_DEF"), stdin=b"",
                     what="unexpand -a interior exact")
    expect(r, rc=0,
           out=b"\x89" + hbs("ab") + b"\x89" + b"\xa0" * 2 + hbs("cd"),
           err=b"", what="unexpand -a exact bytes")
    r = expect_model(g, "unexpand", ["unexpand", "-t4"],
                     stdin=FIX["U_CROSS"], what="unexpand cross-stop literal")
    expect(r, rc=0, out=hbs("1234567") + b"\x89\xa0" + hbs("x"), err=b"",
           what="unexpand cross-stop exact bytes")
    # default leading-only vs -a vs -t implies -a; single blank never converts
    for argv in (
        ["unexpand"], ["unexpand", "-a"], ["unexpand", "-t4"],
        ["unexpand", "-t8"], ["unexpand", "-t", "4,10"],
        ["unexpand", "-a", "-t", "4,10"], ["unexpand", "-t", "3,7"],
        ["unexpand", "-t1"], ["unexpand", "-at2"],
    ):
        for name in ("U8", "U7", "U16", "U9", "U_DEF", "U_CROSS",
                     "U_ONE", "U_BS1", "U_BS2", "U_BS0", "U_TABRUN",
                     "U_SPACETAB", "U_LOW", "U_LOW2", "U_16COL",
                     "U_PAST", "U_MIX", "U_LOWX", "U_CR"):
            expect_model(g, "unexpand", argv + ["D"],
                         files={"D": FIX[name]}, stdin=b"",
                         what="unexpand matrix %s %r" % (name, argv))
    # LF/CR/$8D/CRLF/mixed exact behavior: all normalize to $8D and reset
    r = expect_model(g, "unexpand", ["unexpand"],
                     stdin=FIX["U_CR"], what="unexpand low CR literal")
    expect(r, rc=0,
           out=b"\x89" + hbs("x") + b"\x8d\x89" + hbs("y") + b"\x8d",
           err=b"", what="unexpand low CR exact bytes")
    r = expect_model(g, "unexpand", ["unexpand", "-a"], stdin=FIX["U_CR"],
                     what="unexpand -a low CR literal")
    expect(r, rc=0,
           out=b"\x89" + hbs("x") + b"\x8d\x89" + hbs("y") + b"\x8d",
           err=b"", what="unexpand -a low CR exact bytes")
    # per-file reset (unlike expand)
    files = {"F1": FIX["U_F1"], "F2": FIX["U_F2"]}
    r = expect_model(g, "unexpand", ["unexpand", "F1", "F2"], files=files,
                     stdin=b"", what="unexpand per-file reset")
    expect(r, rc=0, out=b"\x89" + hbs("ab") + b"\x89" + hbs("cd"), err=b"",
           what="unexpand per-file reset exact")
    expect_model(g, "unexpand", ["unexpand", "F1", "MISS", "F2"],
                 files=files, stdin=b"", what="unexpand error between files")
    # 119/120 blank boundary and long output >512 with chunked I/O
    for name in ("U119", "U120", "U_LONG"):
        for argv in (["unexpand"], ["unexpand", "-a"],
                     ["unexpand", "-t", "4"], ["unexpand", "-t", "4,120"]):
            expect_model(g, "unexpand", argv + ["D"],
                         files={"D": FIX[name]}, stdin=b"",
                         what="unexpand boundary %s %r" % (name, argv))
    for typ in (1, 3, 0x80):
        r = expect_model(g, "unexpand", ["unexpand", "-a", "D"],
                         files={"D": FIX["U_LONG"]}, stdin=b"",
                         fdstat={1: typ}, read_chunk={3: 7},
                         write_chunk={1: 13}, log_io=True,
                         what="unexpand chunked file fd%d" % typ)
        check(len([e for e in r.events if e.startswith("read fd=3 ")]) > 10,
              "unexpand chunked expected many reads")
        check(len([e for e in r.events if e.startswith("write fd=1 ")]) > 10,
              "unexpand chunked expected many writes")
        check(len(r.out) > 512, "unexpand chunked output not >512")
        r = expect_model(g, "unexpand", ["unexpand", "-a"],
                         stdin=FIX["U_LONG"], fdstat={0: typ, 1: typ},
                         read_chunk={0: 5}, write_chunk={1: 9},
                         log_io=True, what="unexpand chunked stdin fd%d" % typ)
        check(len([e for e in r.events if e.startswith("read fd=0 ")]) > 50,
              "unexpand stdin expected many reads")
    # all line endings matrix
    for name in ("LF", "CR", "APPLE", "CRLF", "ACRLF", "MIX", "NUL",
                 "RAWTL", "HILO", "EMPTY", "UNTERM", "U_UNTERM"):
        for argv in (["unexpand"], ["unexpand", "-a"],
                     ["unexpand", "-t", "4"]):
            expect_model(g, "unexpand", argv + ["D"],
                         files={"D": FIX[name]}, stdin=b"",
                         what="unexpand endings %s %r" % (name, argv))
            expect_model(g, "unexpand", argv, stdin=FIX[name],
                         fdstat={0: 1, 1: 3},
                         what="unexpand stdin endings %s %r" % (name, argv))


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

    script = ROOT / "scripts" / "host-tests.d" / "test-a2-3154-cmd-opt.py"
    harness = ROOT / HARNESS_REL
    ck(script.is_file(), "suite script tracked")
    ck(harness.is_file(), "cmdsim_a2_3154.c harness tracked")
    htext = harness.read_text(errors="replace") if harness.is_file() else ""
    for need in ("SYSCALL_PC 0xFF00", "case 2:", "case 7:", "case 9:",
                 "case 10:", "case 11:", "case 12:", "case 14:",
                 "case 15:", "case 16:", "case 0xC0:", "case 0xC1:",
                 "case 0xC4:", "case 0xC6:", "case 0xC7:", "case 0xC8:",
                 "case 0xCA:", "case 0xCB:", "case 0xCC:", "case 0xCD:",
                 "case 0xCE:", "case 0xCF:", "case 0xD0:", "case 0xD1:",
                 "--in-fd", "--fdstat", "--read-chunk", "--write-chunk",
                 "--log-io", "cmdsim_a2_3154"):
        ck(need in htext, "harness shim marker %r" % need)
    # Repo-tracked SDK/libc contracts the raw-byte model uses as context.
    for rel in ("sdk/maux/llvm-mos/rw.c", "sdk/maux/llvm-mos/crt0.S",
                "sdk/maux/common/proc.c", "sdk/maux/common/posixproc.c"):
        ck((ROOT / rel).is_file(), "tracked source %s" % rel)
    src = script.read_text(errors="replace") if script.is_file() else ""
    for marker in ("maux-direct-workstation.hdv", "a2minix", "EXPECTED =",
                   'ABSENT = ("rev",)', "cardless_check", "model_fold",
                   "model_expand", "model_unexpand", "parse_stops",
                   "parse_width", "cmdsim_a2_3154", "--read-chunk",
                   "--write-chunk", "--fdstat", "unexpand", "fold"):
        ck(marker in src, "suite marker %r" % marker)
    forbidden: List[str] = []
    for t in TOOLS:
        forbidden += ["shutil." + 'which("%s")' % t,
                      "shutil." + "which('%s')" % t]
    forbidden += ["host" + "-gnu"] + ["/usr/bin/" + t for t in TOOLS]
    for bad in forbidden:
        ck(bad not in src, "no host-GNU mock marker %r" % bad)
    dropin = ROOT / "scripts" / "host-tests.d" / "test-a2-3154-cmd-opt.py"
    ck(dropin.is_file(), "suite tracked as scripts/host-tests.d drop-in")
    ck((ROOT / "scripts" / "host-tests.d" / "README.md").is_file(),
       "host-tests.d drop-in contract present")
    runner = ROOT / "scripts" / "run-host-dropins.sh"
    rt = runner.read_text(errors="replace") if runner.is_file() else ""
    ck("*.py" in rt and "python3 -I -B" in rt and "a2-host-only" in rt,
       "run-host-dropins.sh auto-discovers *.py and honors a2-host-only")
    host_sh = ROOT / "scripts" / "test-host-scripts.sh"
    trunk_sh = ROOT / "scripts" / "test-trunk-ci.sh"
    hh = host_sh.read_text(errors="replace") if host_sh.is_file() else ""
    tt = trunk_sh.read_text(errors="replace") if trunk_sh.is_file() else ""
    ck("run-host-dropins.sh" in hh and "host-tests.d" in hh,
       "scripts/test-host-scripts.sh runs host-tests.d drop-ins")
    ck("run-host-dropins.sh" in tt and "host-tests.d" in tt,
       "scripts/test-trunk-ci.sh --host-only runs host-tests.d drop-ins")
    top10 = "\n".join(src.splitlines()[:10])
    ck("# a2-host-only: yes" in top10,
       "suite marked '# a2-host-only: yes' for --host-only discovery")
    # Upstream maux sources are seeded/untracked in fresh checkouts; when a
    # seeded worktree is present, verify the exact target sources and markers.
    for tree in ("maux", "maux-patched"):
        base = ROOT / "third_party" / "src" / tree
        if not (base / "src" / "bin").is_dir():
            continue
        for rel, need in (
            ("src/bin/fold.s", "FOLDOPTS"),
            ("src/bin/fold.s", "CANTOPEN"),
            ("src/bin/fold.s", "PARSEW"),
            ("src/bin/expand.s", "TPARSE"),
            ("src/bin/expand.s", "EXPOPTS"),
            ("src/bin/unexpand.s", "TPARSE"),
            ("src/bin/unexpand.s", "UXOPTS"),
            ("src/bin/uxrun.s", "FLUSHRUN"),
            ("src/bin/uxrun.s", "ISSTOP"),
            ("src/liba/getopt.s", "OPTINIT"),
            ("src/liba/getopt.s", "takesarg"),
        ):
            p = base / rel
            ck(p.is_file(), "%s source %s" % (tree, rel))
            txt = p.read_text(errors="replace") if p.is_file() else ""
            ck(need in txt, "%s source marker %r in %s" %
               (tree, need, rel))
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
        print("A2-3154: FAIL (%d structural failures)" % len(failures))
        return 1
    print("SUMMARY: %d structural checks passed (cardless; shipped-binary "
          "stage needs the staged card)" % len(checks))
    print("A2-3154: PASS (cardless structural stage, 0 MAME boots; stage "
          "build/disks/maux-direct-workstation.hdv to run the shipped "
          "binary suite; /bin/rev recorded absent)")
    return 0


def main(argv: Optional[Sequence[str]] = None) -> int:
    ap = argparse.ArgumentParser(
        description="A2-3154 shipped 65C02 fold/expand/unexpand option + "
                    "edge-case HOST suite")
    ap.add_argument("--card", help="workstation card HDV (default "
                    "build/disks/maux-direct-workstation.hdv)")
    ap.add_argument("--bin-dir", help="directory containing shipped "
                    "fold/expand/unexpand binaries")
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
            print("A2-3154 card: %s size=%d sha256=%s" %
                  (card, card.stat().st_size, card_sha))
        work_root = ROOT / "build" / "tmp"
        work_root.mkdir(parents=True, exist_ok=True)
        work = Path(tempfile.mkdtemp(prefix="a2-3154-", dir=str(work_root)))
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
                    print("PASS %-46s [%-8s] %3d runs" %
                          (name, tool, g.runs - before))
                except Failure as e:
                    failures.append((name, str(e)))
                    print("FAIL %-46s [%-8s] %3d runs" %
                          (name, tool, g.runs - before))
                    print("     %s" % str(e).replace("\n", "\n     "))
                except Exception as e:
                    failures.append((name, "%s: %s" % (type(e).__name__, e)))
                    print("FAIL %-46s [%-8s] %3d runs" %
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
                print("A2-3154: FAIL (%d failed cases)" % len(failures))
                return 1
            print("SUMMARY: %d cases, %d shipped-binary guest runs, "
                  "0 failed, 0 MAME boots" % (len(CASES), g.runs))
            print("A2-3154: PASS (%d cases, %d guest runs, 0 MAME boots; "
                  "shipped /bin/{fold,expand,unexpand}; /bin/rev recorded "
                  "absent)" % (len(CASES), g.runs))
            return 0
        finally:
            if args.keep:
                print("work dir kept: %s" % work)
            else:
                shutil.rmtree(work, ignore_errors=True)
    except SetupError as e:
        print("A2-3154: SETUP ERROR: %s" % e, file=sys.stderr)
        return 2
    except Failure as e:
        print("A2-3154: FAIL: %s" % e, file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
