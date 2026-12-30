#!/usr/bin/env python3
"""A2-3170: option/edge/I/O coverage for shipped /bin/{grep,strings}.

Executes the actual 65C02 binaries from the direct-workstation card on the
standalone direct-boot cmdsim (vrEmu6502), with no MAME and no host GNU
mocks.  Every expected value is produced by an independent Python model of
the shipped maux sources (grepbody.s + liba getopt/regex; strings.s +
strfmt.s) at the raw-byte level, including maux's high-bit/CR ($8D) wire
formatting and the exact maux high-bit / Raw-ASCII matching rules.

Scope check: at base 7aa9836e the direct-workstation card ships /bin/grep
(the native assembly grepbody.s build), /bin/strings (native assembly),
and does NOT ship /bin/egrep or /bin/fgrep.  Those two names are asserted
absent (a2minix cat + stat) and recorded rather than skipped or replaced
with host mocks.

Coverage:
  * grep: -c/-e/-f/-F/-i/-l/-n/-q/-s/-v/-x and clusters, positional vs
    -e/-f patterns, 1..8 pattern set plus 9th refusal, empty -f file and
    empty-line patterns, -F metachar quoting plus its 255-byte refusal and
    -x anchor rewriting plus its 255-byte refusal, -x length and escaped-$
    interactions, LF/CR/$8D/CRLF line endings (only $8D splits), NUL
    truncation, 255-byte line truncation, raw-byte output preservation,
    stdin/pipe/file I/O, multiple-file prefixes/count/name behavior,
    per-file resets, exit codes 0/1/2 and error precedence, read/write
    failure handling, chunked I/O and a 2000-line / ~18 KB stress file.
  * strings: -a/-n/-t and clusters, 1..255 numeric cap plus 16-bit
    accumulator wrap edges, -t d/o/x offset formatting (no padding/zeros),
    LF/CR/$8D/CRLF/raw-byte handling, $20-$7E/$A0-$FE printability and
    MAKEHI output, exact run thresholds, long runs >255 streaming without
    a run cap, offsets including 0/9/10/255/256/300/4095/4096 and 16-bit
    wrap, stdin/pipe/file I/O, multi-file offset reset, missing/dir
    continuation, exit codes 0/1/2, chunked I/O, read/write failure
    handling and a ~16 KB stress file.
  * provenance: card extraction SHA-256/size pins for grep/strings,
    /bin/egrep + /bin/fgrep absence, source-card integrity re-check after
    the run, plus a fresh-checkout cardless structural stage.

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
from typing import Any, Dict, List, Optional, Sequence, Tuple

ROOT = Path(__file__).resolve().parent.parent
CARD_CANDIDATES = (ROOT / "build" / "disks" / "maux-direct-workstation.hdv",)
TOOLS = ("grep", "strings")
ABSENT = ("egrep", "fgrep")

# Pinned shipped-binary provenance, clean base 7aa9836e workstation build
# from the pinned maux 1.0 + patch stack (native assembly grepbody.s and
# strings.s/strfmt.s; same provenance discipline as A2-3154/A2-3162).
EXPECTED = {
    "grep": (
        6469,
        "020578d64bf5574fbf6f61d3ed49651d3bc06130dbb66ce1320bcf69f87f54d0",  # pin-ok: A2-3474 native grep provenance pin
    ),
    "strings": (
        2645,
        "ec85099b7462c48c5e8d35ede8f49cc3a9bb4d01ec590a2e837921ea2302a2f9",
    ),
}

HARNESS_REL = Path("os/maux/direct/test/cmdsim_a2_3170.c")
GREP_USAGE = b"usage: grep [-cFilnqsvx][-e RE][-f F] RE..\n"
STR_USAGE = b"usage: strings [-a] [-n number] [-t d|o|x] [file...]\n"
GREP_OPTS = "cnvilse:qxFf:"
STR_OPTS = "an:t:"

CRH = 0x8D
LF = 0x0A
NUL = 0x00
SPH = 0xA0                 # high-bit space
COLONH = 0xBA              # high-bit ':'
HAT = 0xDE                 # high-bit '^'
DOLLARH = 0xA4             # high-bit '$'
DOTH = 0xAE                # high-bit '.'
STARH = 0xAA               # high-bit '*'
LBRACKH = 0xDB             # high-bit '['
RBRACKH = 0xDD             # high-bit ']'
BSLASHH = 0xDC             # high-bit '\'
DASHH = 0xAD               # high-bit '-'
PATMAX = 8
LINEMAX = 255


class SetupError(Exception):
    pass


class Failure(Exception):
    pass


# ---------------------------------------------------------------------------
# maux byte helpers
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


def err_line(text: str) -> bytes:
    return text_enc(text.encode("ascii") + b"\n")


def hbdec(n: int) -> bytes:
    return bytes((ord(c) | 0x80) for c in str(n))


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


# ---------------------------------------------------------------------------
# liba getopt + source-level independent models
# ---------------------------------------------------------------------------
def scan_options(argv: Sequence[str], optspec: str
                 ) -> Tuple[List[Tuple[str, Optional[str]]], List[str]]:
    """liba getopt.s: returns option tokens in order (with ('?', None) on
    the first malformed/unknown option) plus the remaining operands."""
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
    tokens: List[Tuple[str, Optional[str]]] = []
    optind = 1
    pos = 0
    while True:
        if pos == 0:
            if optind >= len(argv):
                break
            word = argv[optind]
            if not word or word[0] != "-" or len(word) == 1:
                break
            if len(word) == 2 and word[1] == "-":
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
            tokens.append(("?", None))
            return tokens, []
        if ch in arg_letters:
            if pos < len(word):
                arg = word[pos:]
                optind += 1
                pos = 0
            else:
                optind += 1
                if optind >= len(argv):
                    tokens.append(("?", None))
                    return tokens, []
                arg = argv[optind]
                optind += 1
                pos = 0
            tokens.append((ch, arg))
        else:
            tokens.append((ch, None))
            if pos >= len(word):
                optind += 1
                pos = 0
    return tokens, list(argv[optind:])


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


def split_records(data: bytes) -> List[bytes]:
    """grep GETLINE (A2-3474): CR ($0D/$8D), LF ($0A/$8A) and CRLF
    (either polarity) each end one logical line; truncate each line at
    255 bytes; include a final unterminated line only when non-empty."""
    out: List[bytes] = []
    buf = bytearray()
    i = 0
    n = len(data)
    while i < n:
        b = data[i]
        lo = b & 0x7F
        if lo == 0x0D:
            out.append(bytes(buf))
            buf = bytearray()
            if i + 1 < n and (data[i + 1] & 0x7F) == 0x0A:
                i += 2
            else:
                i += 1
        elif lo == 0x0A:
            out.append(bytes(buf))
            buf = bytearray()
            i += 1
        else:
            if len(buf) < LINEMAX:
                buf.append(b)
            i += 1
    if buf:
        out.append(bytes(buf))
    return out


# -- a small byte-level BRE engine for the shipped grep patterns -----------
def parse_bre_class(pat: bytes, i: int) -> Tuple[Tuple[Any, ...], int]:
    """Parse [...] starting at pat[i] == '[' (high-bit)."""
    n = len(pat)
    j = i + 1
    neg = False
    if j < n and pat[j] == HAT:
        neg = True
        j += 1
    items: List[Tuple[Any, ...]] = []
    first = True
    while j < n:
        c = pat[j]
        if c == RBRACKH and not first:
            j += 1
            break
        first = False
        if c == BSLASHH and j + 1 < n:
            j += 1
            c = pat[j]
            j += 1
            items.append(("lit", c))
            continue
        if (j + 2 < n and pat[j + 1] == DASHH and
                pat[j + 2] != RBRACKH):
            lo, hi = c, pat[j + 2]
            items.append(("range", lo, hi))
            j += 3
            continue
        items.append(("lit", c))
        j += 1
    return ("class", neg, items), j


def parse_bre(pat: bytes) -> List[Tuple[Any, ...]]:
    nodes: List[Tuple[Any, ...]] = []
    i = 0
    n = len(pat)
    while i < n:
        b = pat[i]
        if b == HAT:
            nodes.append(("anchor_start",))
            i += 1
            continue
        if b == DOLLARH:
            nodes.append(("anchor_end",))
            i += 1
            continue
        if b == DOTH:
            atom: Tuple[Any, ...] = ("any",)
            i += 1
        elif b == LBRACKH:
            atom, i = parse_bre_class(pat, i)
        elif b == BSLASHH:
            if i + 1 < n:
                atom = ("lit", pat[i + 1])
                i += 2
            else:
                atom = ("lit", b)
                i += 1
        elif b == STARH:
            atom = ("lit", b)
            i += 1
        else:
            atom = ("lit", b)
            i += 1
        star = False
        if i < n and pat[i] == STARH:
            star = True
            i += 1
        nodes.append(("atom", atom, star))
    return nodes


def match_atom(atom: Tuple[Any, ...], b: int) -> bool:
    kind = atom[0]
    if kind == "any":
        return True
    if kind == "lit":
        return b == atom[1]
    if kind == "class":
        neg = atom[1]
        hit = False
        for item in atom[2]:
            if item[0] == "lit":
                if b == item[1]:
                    hit = True
                    break
            else:
                if item[1] <= b <= item[2]:
                    hit = True
                    break
        return (not hit) if neg else hit
    return False


def match_nodes(nodes: Sequence[Tuple[Any, ...]], idx: int, pos: int,
                line: bytes) -> bool:
    if idx == len(nodes):
        return True
    node = nodes[idx]
    if node[0] == "anchor_start":
        return pos == 0 and match_nodes(nodes, idx + 1, pos, line)
    if node[0] == "anchor_end":
        return pos == len(line) and match_nodes(nodes, idx + 1, pos, line)
    atom, star = node[1], node[2]
    if not star:
        if pos < len(line) and match_atom(atom, line[pos]):
            return match_nodes(nodes, idx + 1, pos + 1, line)
        return False
    maxk = 0
    while pos + maxk < len(line) and match_atom(atom, line[pos + maxk]):
        maxk += 1
    for k in range(maxk, -1, -1):
        if match_nodes(nodes, idx + 1, pos + k, line):
            return True
    return False


def bre_search(pat: bytes, line: bytes) -> bool:
    nodes = parse_bre(pat)
    if nodes and nodes[0][0] == "anchor_start":
        return match_nodes(nodes, 0, 0, line)
    for start in range(len(line) + 1):
        if match_nodes(nodes, 0, start, line):
            return True
    return False


# -- grep model -------------------------------------------------------------
META_F = {DOTH, STARH, LBRACKH, BSLASHH, HAT, DOLLARH}


def foldcopy(pat: bytes) -> bytes:
    """FOLDCOPY: lowercase ASCII A-Z in either polarity, keep other bytes."""
    out = bytearray()
    for b in pat:
        m = b & 0x7F
        if 0x41 <= m <= 0x5A:
            out.append(b | 0x20)
        else:
            out.append(b)
    return bytes(out)


def fescape(pat: bytes) -> Optional[bytes]:
    """FESCAPE: quote . * [ \\ ^ $, refuse >=255 quoted bytes or >255 raw."""
    if len(pat) > 255:
        return None
    metas = sum(1 for b in pat if b in META_F)
    if metas == 0:
        return pat
    if len(pat) + metas >= 255:
        return None
    out = bytearray()
    for b in pat:
        if b in META_F:
            out.append(BSLASHH)
        out.append(b)
    return bytes(out)


def xanchor(pat: bytes) -> Optional[bytes]:
    """XANCHOR: add missing ^ / unescaped-$ anchors, refuse >255 total."""
    n = len(pat)
    if n > 255:
        return None
    needp = 0 if (n > 0 and pat[0] == HAT) else 1
    needs = 0
    if n == 0:
        needs = 1
    else:
        last = pat[n - 1]
        if last == DOLLARH:
            if n - 1 > 0 and pat[n - 2] == BSLASHH:
                needs = 1
        else:
            needs = 1
    if n + needp + needs > 255:
        return None
    return (bytes([HAT]) if needp else b"") + pat + \
           (bytes([DOLLARH]) if needs else b"")


def _grep_pat_arg(arg: str) -> bytes:
    return hbs(arg)


def _grep_err_open(name: str) -> bytes:
    return hbs("grep: cannot open ") + hbs(name) + bytes([CRH])


def _grep_err_dir(name: str) -> bytes:
    return hbs("grep: ") + hbs(name) + hbs(": Is a directory") + bytes([CRH])


def model_grep(argv: Sequence[str], files: Dict[str, bytes],
               dirs: Sequence[str], stdin: bytes) -> Tuple[int, bytes, bytes]:
    usage = err_line(GREP_USAGE.decode("ascii").rstrip("\n"))
    files_up = {k.upper(): v for k, v in files.items()}
    dirs_up = {d.upper() for d in dirs}
    tokens, rest = scan_options(argv, GREP_OPTS)
    want_v = want_n = want_c = want_e = want_i = False
    want_l = want_s = want_q = want_x = want_f = False
    patterns: List[bytes] = []
    out = bytearray()
    err = bytearray()

    for ch, arg in tokens:
        if ch == "?":
            return 2, b"", usage
        if ch == "v":
            want_v = True
        elif ch == "n":
            want_n = True
        elif ch == "c":
            want_c = True
        elif ch == "i":
            want_i = True
        elif ch == "l":
            want_l = True
        elif ch == "s":
            want_s = True
        elif ch == "q":
            want_q = True
        elif ch == "x":
            want_x = True
        elif ch == "F":
            want_f = True
        elif ch == "e":
            want_e = True
            assert arg is not None
            if len(patterns) >= PATMAX:
                return 2, b"", err_line("grep: too many patterns")
            patterns.append(_grep_pat_arg(arg))
        elif ch == "f":
            want_e = True
            assert arg is not None
            key = mli_key(arg)
            if key in dirs_up:
                return 2, b"", _grep_err_dir(arg)
            if key not in files_up:
                return 2, b"", err_line("grep: cannot open pattern file")
            plines = split_records(files_up[key])
            if not plines:
                if len(patterns) >= PATMAX:
                    return 2, b"", err_line("grep: too many patterns")
                patterns.append(b"")
            else:
                for pl in plines:
                    # A2-3474: -f lines are normalized to the high-bit
                    # encoding (LF/CR/CRLF pattern files, either polarity).
                    raw = pl.split(b"\x00", 1)[0]
                    pat = bytes(b | 0x80 for b in raw)
                    if len(patterns) >= PATMAX:
                        return 2, b"", err_line("grep: too many patterns")
                    patterns.append(pat)
        else:
            return 2, b"", usage

    if not want_e:
        if not rest:
            return 2, b"", usage
        patterns.append(_grep_pat_arg(rest[0]))
        rest = rest[1:]

    prepared: List[bytes] = []
    for raw in patterns:
        pat = raw
        if want_f:
            escaped = fescape(pat)
            if escaped is None:
                return 2, b"", err_line(
                    "grep: -F pattern too long once quoted")
            pat = escaped
        if want_i:
            pat = foldcopy(pat)
        if want_x:
            anchored = xanchor(pat)
            if anchored is None:
                return 2, b"", usage
            pat = anchored
        prepared.append(pat)

    pfx = len(rest) >= 2
    matched = False
    errflag = 0
    operands = list(rest)

    def normalize(line: bytes) -> bytes:
        buf = bytearray()
        for b in line:
            buf.append(b | 0x80)
        if want_i:
            return foldcopy(bytes(buf))
        return bytes(buf)

    def run_stream(data: bytes, display: Optional[str]) -> Optional[int]:
        """Returns 0 if -q selects a line (immediate whole-program exit)."""
        nonlocal matched
        nline = 0
        nhit = 0
        for raw_line in split_records(data):
            nline = (nline + 1) & 0xFFFF
            eff = raw_line.split(b"\x00", 1)[0]
            norm = normalize(eff)
            hit = False
            for pat in prepared:
                if bre_search(pat, norm):
                    hit = True
                    break
            selected = (not hit) if want_v else hit
            if not selected:
                continue
            matched = True
            if want_q:
                return 0
            if want_l:
                name = display if display is not None else "(standard input)"
                out.extend(hbs(name))
                out.append(CRH)
                break
            nhit = (nhit + 1) & 0xFFFF
            if want_c:
                continue
            if pfx and display is not None:
                out.extend(hbs(display))
                out.append(COLONH)
            if want_n:
                out.extend(hbdec(nline))
                out.append(COLONH)
            out.extend(eff)
            out.append(CRH)
        if want_c and not want_q and not want_l:
            if pfx and display is not None:
                out.extend(hbs(display))
                out.append(COLONH)
            out.extend(hbdec(nhit))
            out.append(CRH)
        return None

    if not operands:
        qrc = run_stream(stdin, None)
        if qrc is not None:
            return qrc, bytes(out), bytes(err)
    else:
        for name in operands:
            key = mli_key(name)
            if key in files_up and key not in dirs_up:
                qrc = run_stream(files_up[key], name)
                if qrc is not None:
                    return qrc, bytes(out), bytes(err)
            elif key in dirs_up:
                if not want_s:
                    err.extend(_grep_err_dir(name))
                errflag = 2
            else:
                if not want_s:
                    err.extend(_grep_err_open(name))
                errflag = 2

    if errflag:
        return 2, bytes(out), bytes(err)
    if matched:
        return 0, bytes(out), bytes(err)
    return 1, bytes(out), bytes(err)


# -- strings model ----------------------------------------------------------
def strings_parse_num16(arg: str) -> Optional[int]:
    """PARSENUM: ASCII digits only, 16-bit wrapping accumulator."""
    if not arg:
        return None
    acc = 0
    for ch in arg:
        if ch < "0" or ch > "9":
            return None
        acc = (acc * 10 + (ord(ch) - 48)) & 0xFFFF
    return acc


def model_strings(argv: Sequence[str], files: Dict[str, bytes],
                  dirs: Sequence[str], stdin: bytes
                  ) -> Tuple[int, bytes, bytes]:
    usage = err_line(STR_USAGE.decode("ascii").rstrip("\n"))
    files_up = {k.upper(): v for k, v in files.items()}
    dirs_up = {d.upper() for d in dirs}
    tokens, operands = scan_options(argv, STR_OPTS)
    number = 4
    tflag = 0
    for ch, arg in tokens:
        if ch == "?":
            return 2, b"", usage
        if ch == "a":
            pass
        elif ch == "n":
            assert arg is not None
            val = strings_parse_num16(arg)
            if val is None or (val & 0xFF00) != 0 or (val & 0xFF) == 0:
                return 2, b"", usage
            number = val & 0xFF
        elif ch == "t":
            assert arg is not None
            if len(arg) != 1 or arg not in ("d", "o", "x"):
                return 2, b"", usage
            tflag = {"d": 1, "o": 2, "x": 3}[arg]
        else:
            return 2, b"", usage

    out = bytearray()
    err = bytearray()
    bad = False

    def fmt_off(val: int) -> bytes:
        if tflag == 1:
            s = str(val)
        elif tflag == 2:
            s = format(val, "o")
        else:
            s = format(val, "x")
        return bytes((ord(c) | 0x80) for c in s)

    def scan(data: bytes) -> None:
        offset = 0
        runbuf: List[int] = []
        stream = False
        runstart = 0
        for b in data:
            printable = (0x20 <= b <= 0x7E) or (0xA0 <= b <= 0xFE)
            if printable:
                if stream:
                    out.append(b | 0x80)
                else:
                    if not runbuf:
                        runstart = offset
                    runbuf.append(b)
                    if len(runbuf) == number:
                        if tflag:
                            out.extend(fmt_off(runstart))
                            out.append(SPH)
                        for x in runbuf:
                            out.append(x | 0x80)
                        stream = True
                        runbuf = []
            else:
                if stream:
                    out.append(CRH)
                stream = False
                runbuf = []
            offset = (offset + 1) & 0xFFFF
        if stream:
            out.append(CRH)

    if not operands:
        scan(stdin)
        return (1 if bad else 0), bytes(out), bytes(err)
    for name in operands:
        key = mli_key(name)
        if key in files_up and key not in dirs_up:
            scan(files_up[key])
        else:
            err.extend(hbs("strings: cannot open ") + hbs(name) +
                       bytes([CRH]))
            bad = True
    return (1 if bad else 0), bytes(out), bytes(err)


MODELS = {
    "grep": model_grep,
    "strings": model_strings,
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
    envp = os.environ.get("A2_3170_HDV")
    if envp:
        p = Path(envp)
        if p.is_file() and p.stat().st_size > 0:
            return p
        raise SetupError("A2_3170_HDV missing/empty: %s" % p)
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
        src = ("native src/bin/grepbody.s" if tool == "grep"
               else "native src/bin/strings.s + strfmt.s")
        print("ok   /bin/%s size=%d sha256=%s (%s; %s)" %
              (tool, len(data), sha, where, src))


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
              "(recorded: not shipped on the direct workstation card)"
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
            read_error: Optional[Dict[str, int]] = None,
            write_error_fd: Optional[Dict[int, int]] = None,
            log_io: bool = False,
            want_log: bool = False,
            cycle_limit: int = 120000000) -> RunResult:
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
            ("--read-error", read_error),
            ("--write-error-fd", write_error_fd),
        ):
            for fd, val in (mp or {}).items():
                opts += [flag, "%s:%d" % (fd, val)]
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
# fixtures
# ---------------------------------------------------------------------------
def mk_grep_stress() -> bytes:
    lines = []
    for i in range(2000):
        if i % 7 == 0:
            lines.append(b"hit%04d" % i)
        elif i % 11 == 0:
            lines.append(b"BETA%04d" % i)
        else:
            lines.append(b"miss%04d" % i)
    return CRH.to_bytes(1, "little").join(lines) + bytes([CRH])


def mk_str_stress() -> bytes:
    parts: List[bytes] = []
    for i in range(650):
        parts.append(hbs("RUN%04d-token" % i))
        parts.append(b"\x00\xff\x1f")
        parts.append(hbs("x"))          # below default minimum 4
        parts.append(b"\x7f")
    parts.append(b"END" + b"A" * 600 + b"Z")
    return b"".join(parts)


FIX: Dict[str, bytes] = {
    # grep inputs
    "G_LF": b"alpha\nbeta\nALPHA\nbeta\n",
    "G_CR": b"alpha\rbeta\rALPHA\r",
    "G_APPLE": text_enc(b"alpha\nbeta\nALPHA\nbeta\n"),
    "G_CRLF": b"alpha\r\nbeta\r\nALPHA\r\n",
    "G_MIX": b"alpha\rbeta\x8dgamma\nbeta\r\n\x8d\x8d",
    "G_NUL": b"alpha\x00beta\x8dbeta\x00alpha\x8d\x00\x8d",
    "G_EMPTY": b"",
    "G_UNTERM": b"alpha\x8dbeta",
    "G_255KEEP": b"A" * 254 + b"X\x8d",
    "G_256DROP": b"A" * 255 + b"X\x8d",
    "G_LONG300": b"A" * 300 + b"\x8d",
    "G_HILO": bytes([0x61, 0xE1, 0x20, 0xA0, 0x0A, 0x8D,
                     0x41, 0xC1, 0x5A, 0xDA, 0x00, 0x62]) + b"\x8d",
    "G_A": b"alpha\x8da\x8dbeta\x8dALPHA\x8d",
    "G_B": b"beta\x8dalpha\x8d",
    "G_C": b"zzz\x8d",
    "G_PATS": b"zeta\x8dbeta\x8dgamma\x8dalpha\x8d",
    "G_META": b"a.b\x8daxb\x8d[a]\x8da[b]\x8da\\b\x8d^a$\x8da*b\x8d",
    "G_STRESS": mk_grep_stress(),
    # strings inputs
    "S_BASIC": b"abc\x00hello\x00\xa0\xa1\xa2\xa3\xa4\x00z",
    "S_LF": b"abc\ndef\nghi\n",
    "S_CR": b"abc\rdef\rghi\r",
    "S_8D": b"abc\x8ddef\x8dghi\x8d",
    "S_CRLF": b"abc\r\ndef\r\nghi\r\n",
    "S_MIX": b"ab\ncd\r\nef\x8dgh\x00ij\xffkl",
    "S_EMPTY": b"",
    "S_UNTERM": b"abc\x00wxyz",
    "S_RUNS": b"ab\x00abc\x00abcd\x00abcde\x00\x00abcdabcd",
    "S_RUN300": b"A" * 300 + b"\x00" + b"B" * 254 + b"\x00" + b"C" * 255,
    "S_HI": bytes(range(0x00, 0x100)),
    "S_BOUND": bytes([0x1F, 0x20, 0x21, 0x7E, 0x7F,
                      0x80, 0x9F, 0xA0, 0xA1, 0xFE, 0xFF]),
    "S_OFF": b"xx\x00abcd\x00\xffzz\x00",
    "S_OFF300": b"\x00" * 300 + b"ABCD",
    "S_OFF4096": b"\x00" * 4096 + b"WXYZ",
    "S_WRAP": b"\x00" * 65533 + b"ABCD\x00EF\x00",
    "S_A": b"abcd\x00ab\x00",
    "S_STRESS": mk_str_stress(),
}


def fdict(*names: str) -> Dict[str, bytes]:
    return {n: FIX[n] for n in names}


# ---------------------------------------------------------------------------
# test cases
# ---------------------------------------------------------------------------
CASES: List[Tuple[str, str, Any]] = []


def case(name: str, tool: str):
    def deco(fn):
        CASES.append((name, tool, fn))
        return fn
    return deco


@case("grep_usage_options_and_errors", "grep")
def grep_options(g: Guest) -> None:
    usage = err_line(GREP_USAGE.decode("ascii").rstrip("\n"))
    data = {"F": FIX["G_A"]}
    bad = [
        ["grep"], ["grep", "-i"], ["grep", "-Z", "a", "F"],
        ["grep", "--help"],
        ["grep", "-e"], ["grep", "-f"], ["grep", "-ie"],
        ["grep", "-fP"], ["grep", "-e", "a", "-Z", "F"],
        ["grep", "-nZ"], ["grep", "-x"], ["grep", "--"],
    ]
    # -fP opens a missing pattern file (NOPATF), not a usage error; it is
    # covered by the -f error case below.
    bad.remove(["grep", "-fP"])
    for argv in bad:
        r = g.run("grep", argv, files=data, stdin=FIX["G_A"])
        mrc, mout, merr = model_grep(argv, data, (), FIX["G_A"])
        check(mrc == 2 and mout == b"" and merr == usage,
              "model expected grep usage for %r" % (argv,))
        expect(r, rc=2, out=b"", err=usage, what="grep usage %r" % (argv,))
    accepted = [
        ["grep", "alpha", "F"], ["grep", "-i", "alpha", "F"],
        ["grep", "-nivx", "alpha", "F"], ["grep", "-ealpha", "F"],
        ["grep", "-e", "alpha", "F"], ["grep", "--", "-i", "F"],
        ["grep", "--"], ["grep", "-"], ["grep", "--", "-x", "F"],
        ["grep", "-i", "-i", "alpha", "F"],
        ["grep", "-v", "-c", "alpha", "F"],
    ]
    for argv in accepted:
        expect_model(g, "grep", argv, files=data, stdin=FIX["G_A"],
                     what="grep accepted option")
    # -- ends options; bare - is a pattern (or missing file when after RE)
    r = expect_model(g, "grep", ["grep", "--", "alpha"], files=data,
                     stdin=FIX["G_A"], what="grep -- stdin")
    expect(r, rc=0, out=b"alpha\x8d", err=b"",
           what="grep -- stdin exact")
    r = expect_model(g, "grep", ["grep", "alpha"], files=data,
                     stdin=FIX["G_A"], what="grep stdin literal")
    expect(r, rc=0, out=b"alpha\x8d", err=b"",
           what="grep stdin exact")
    expect_model(g, "grep", ["grep", "-"], stdin=b"a-\x8db-\x8d\x8d",
                 what="grep bare - pattern")
    expect_model(g, "grep", ["grep", "-"], stdin=b"",
                 what="grep bare - pattern no input")
    # files, paths, case-insensitive basename resolution, errors, -s
    files = {"GOOD": FIX["G_A"], "GOOD2": FIX["G_B"], "EMPTY": b""}
    expect_model(g, "grep", ["grep", "alpha", "GOOD"], files=files,
                 stdin=b"", what="grep good file")
    expect_model(g, "grep", ["grep", "alpha", "good"], files=files,
                 stdin=b"", what="grep lowercase operand")
    expect_model(g, "grep", ["grep", "alpha", "/ROOT/A2/GOOD"],
                 files=files, stdin=b"", what="grep path operand")
    expect_model(g, "grep", ["grep", "alpha", "MISS"], files=files,
                 stdin=b"", what="grep missing file")
    expect_model(g, "grep", ["grep", "-s", "alpha", "MISS"], files=files,
                 stdin=b"", what="grep -s missing")
    expect_model(g, "grep", ["grep", "-s", "alpha", "GOOD", "MISS"],
                 files=files, stdin=b"", what="grep -s mixed")
    expect_model(g, "grep", ["grep", "alpha", "GOOD", "MISS"],
                 files=files, stdin=b"", what="grep mixed open error")
    r = expect_model(g, "grep", ["grep", "alpha", "DIR"], files=files,
                     dirs=["DIR"], stdin=b"", what="grep dir operand")
    expect(r, rc=2, out=b"",
           err=hbs("grep: ") + hbs("DIR") + hbs(": Is a directory") +
               bytes([CRH]),
           what="grep dir operand exact (A2-3474)")
    r = expect_model(g, "grep", ["grep", "-s", "alpha", "DIR"],
                     files=files, dirs=["DIR"], stdin=b"",
                     what="grep -s dir operand")
    expect(r, rc=2, out=b"", err=b"", what="grep -s dir silent exit 2")
    expect_model(g, "grep", ["grep", "alpha", "EMPTY"], files=files,
                 stdin=b"", what="grep empty file")
    expect_model(g, "grep", ["grep", "alpha", "GOOD", "-i"],
                 files=files, stdin=b"",
                 what="grep option after operand treated as file")
    # -f error precedence happens as GETOPT consumes options
    r = g.run("grep", ["grep", "-f", "MISS", "-Z", "F"], files=data,
              stdin=b"")
    expect(r, rc=2, out=b"",
           err=err_line("grep: cannot open pattern file"),
           what="grep -f error before later bad option")
    r = g.run("grep", ["grep", "-Z", "-f", "MISS"], files=data, stdin=b"")
    expect(r, rc=2, out=b"", err=usage,
           what="grep bad option before -f")


@case("grep_patterns_e_f_x_F_i", "grep")
def grep_patterns(g: Guest) -> None:
    usage = err_line(GREP_USAGE.decode("ascii").rstrip("\n"))
    files = {"F": FIX["G_PATS"], "P": b"", "Q": b""}
    # -e positional replacement, repeatable sets up to PATMAX
    for argv in (
        ["grep", "-e", "alpha", "F"],
        ["grep", "-e", "alpha", "-e", "gamma", "F"],
        ["grep", "-e", "alpha", "-e", "missing", "F"],
        ["grep", "-e", "", "F"],
        ["grep", "-e", "alpha", "-e", "beta", "-e", "gamma",
         "-e", "delta", "-e", "epsilon", "-e", "zeta", "-e", "eta",
         "-e", "theta", "F"],
        ["grep", "-e", "alpha", "-i", "-e", "GAMMA", "F"],
        ["grep", "-i", "-e", "alpha", "F"],
        ["grep", "-ealpha", "F"],
        ["grep", "-e", "-alpha", "F"],
    ):
        expect_model(g, "grep", argv, files=files, stdin=b"",
                     what="grep -e set")
    # -f pattern files: high-bit lines match; low-bit/LF files do not;
    # empty file adds one null pattern; LF is not a separator
    pf = {
        "F": FIX["G_PATS"],
        "HB": hb(b"beta\x8dalpha\x8d"),
        "HB2": hb(b"gamma\x8d"),
        "LOW": b"alpha\x8dbeta\x8d",
        "LF": hb(b"alpha\nbeta\n"),
        "EMPTY": b"",
        "BLANK": hb(b"\x8d"),
        "EIGHT": hb(b"1\x8d2\x8d3\x8d4\x8d5\x8d6\x8d7\x8d8\x8d"),
        "NINE": hb(b"1\x8d2\x8d3\x8d4\x8d5\x8d6\x8d7\x8d8\x8d9\x8d"),
        "NUL": b"\x00alpha\x8dbeta\x8d",
        "LONG": hb(b"A" * 300) + b"\x8d",
        "LONGDATA": b"A" * 255 + b"\x8d" + b"A" * 254 + b"\x8d",
    }
    for argv in (
        ["grep", "-f", "HB", "F"],
        ["grep", "-fHB", "F"],
        ["grep", "-f", "HB", "-f", "HB2", "F"],
        ["grep", "-f", "LOW", "F"],
        ["grep", "-f", "LF", "F"],
        ["grep", "-f", "EMPTY", "F"],
        ["grep", "-f", "BLANK", "F"],
        ["grep", "-f", "NUL", "F"],
        ["grep", "-f", "LONG", "LONGDATA"],
        ["grep", "-f", "EIGHT", "F"],
        ["grep", "-e", "zeta", "-f", "HB2", "F"],
    ):
        expect_model(g, "grep", argv, files=pf, stdin=b"",
                     what="grep -f pattern file")
    for argv in (
        ["grep", "-f", "NINE", "F"],
        ["grep", "-e", "a", "-e", "b", "-e", "c", "-e", "d",
         "-e", "e", "-e", "f", "-e", "g", "-e", "h", "-e", "i", "F"],
        ["grep", "-f", "EIGHT", "-f", "BLANK", "F"],
        ["grep", "-e", "a", "-e", "b", "-e", "c", "-e", "d",
         "-e", "e", "-e", "f", "-e", "g", "-e", "h", "-f", "EMPTY", "F"],
    ):
        r = g.run("grep", argv, files=pf, stdin=b"")
        expect(r, rc=2, out=b"", err=err_line("grep: too many patterns"),
               what="grep too many patterns %r" % (argv,))
    r = g.run("grep", ["grep", "-f", "MISS", "F"], files=pf, stdin=b"")
    expect(r, rc=2, out=b"",
           err=err_line("grep: cannot open pattern file"),
           what="grep -f open error MISS")
    r = g.run("grep", ["grep", "-f", "DIR", "F"], files=pf,
              dirs=("DIR",), stdin=b"")
    expect(r, rc=2, out=b"",
           err=hbs("grep: ") + hbs("DIR") + hbs(": Is a directory") +
               bytes([CRH]),
           what="grep -f directory refused (A2-3474)")
    for argv in (["grep", "-fDIR", "F"],):
        r = g.run("grep", argv, files=pf, dirs=("DIR",), stdin=b"")
        expect(r, rc=2, out=b"",
               err=hbs("grep: ") + hbs("DIR") + hbs(": Is a directory") +
                   bytes([CRH]),
               what="grep -fDIR directory refused (A2-3474)")
    # -F quoting and length cap boundary (127 metas allowed, 128 refused)
    mf = {"F": FIX["G_META"], "DOTS": b"." * 127 + b"\x8d" +
          b"." * 128 + b"\x8d"}
    for pat in ("a.b", "[a]", "a\\b", "^a$", "a*b", "a+b", "a?b"):
        for opts in ([], ["-F"], ["-F", "-x"], ["-F", "-i"]):
            expect_model(g, "grep", ["grep"] + opts + [pat, "F"],
                         files=mf, stdin=b"", what="grep -F meta %r %r" %
                         (pat, opts))
    for argv in (
        ["grep", "-F", "." * 127, "DOTS"],
        ["grep", "-F", "." * 126 + "ab", "DOTS"],
        ["grep", "-F", "." * 128, "DOTS"],
        ["grep", "-F", "." * 126 + "a" * 3, "DOTS"],
    ):
        if argv[2] == "." * 128 or len(argv[2]) + sum(
                1 for c in argv[2] if c in ".*[\\^$") >= 255:
            r = g.run("grep", argv, files=mf, stdin=b"")
            expect(r, rc=2, out=b"",
                   err=err_line("grep: -F pattern too long once quoted"),
                   what="grep -F too long %d" % len(argv[2]))
        else:
            expect_model(g, "grep", argv, files=mf, stdin=b"",
                         what="grep -F length %d" % len(argv[2]))
    # -x anchoring and length cap (253 fits, 254 needs both -> usage)
    xf = {"F": b"abc\x8dxabcx\x8dabcd\x8d"
                 b"^abc$\x8dabc$\x8d$abc\x8d\x8d"}
    for argv in (
        ["grep", "-x", "abc", "F"],
        ["grep", "-x", "^abc$", "F"],
        ["grep", "-x", "^abc", "F"],
        ["grep", "-x", "abc$", "F"],
        ["grep", "-x", "", "F"],
        ["grep", "-x", "^", "F"],
        ["grep", "-x", "$", "F"],
        ["grep", "-x", "\\$", "F"],
        ["grep", "-x", "^", "F"],
        ["grep", "-x", "abc$", "F"],
        ["grep", "-ix", "ABC", "F"],
        ["grep", "-Fx", "a.b", "F"],
    ):
        expect_model(g, "grep", argv, files=xf, stdin=b"",
                     what="grep -x forms")
    big = {"F": b"x\x8d"}
    expect_model(g, "grep", ["grep", "-x", "A" * 253, "F"], files=big,
                 stdin=b"", what="grep -x len253")
    for pat in ("A" * 254, "A" * 255, "A" * 254 + "$", "^" + "A" * 254,
                "$" + "A" * 253):
        r = g.run("grep", ["grep", "-x", pat, "F"], files=big, stdin=b"")
        expect(r, rc=2, out=b"", err=usage,
               what="grep -x too long len=%d" % len(pat))
    for pat in ("^" + "A" * 253 + "$", "^" + "A" * 253):
        expect_model(g, "grep", ["grep", "-x", pat, "F"], files=big,
                     stdin=b"", what="grep -x already anchored")
    # -i folding of pattern and line, classes
    ifiles = {"F": hb(b"AbC\x8dxyZ\x8d123\x8d") + b"AbC\x8d"}
    for argv in (
        ["grep", "-i", "abc", "F"],
        ["grep", "-i", "ABC", "F"],
        ["grep", "-i", "[a-z]", "F"],
        ["grep", "-i", "[A-Z]", "F"],
        ["grep", "-i", "-e", "ABC", "-e", "xyz", "F"],
        ["grep", "abc", "F"],
    ):
        expect_model(g, "grep", argv, files=ifiles, stdin=b"",
                     what="grep -i forms")


@case("grep_line_endings_and_io", "grep")
def grep_lines_io(g: Guest) -> None:
    # LF / CR / CRLF / $8D / mixed / NUL / unterminated / HILO matrix
    for name in ("G_LF", "G_CR", "G_APPLE", "G_CRLF", "G_MIX",
                 "G_NUL", "G_EMPTY", "G_UNTERM", "G_HILO"):
        data = FIX[name]
        for pat in ("alpha", "beta", "ALPHA", "gamma", ""):
            expect_model(g, "grep", ["grep", pat, "F"],
                         files={"F": data}, stdin=b"",
                         what="grep lines file %s pat=%r" % (name, pat))
            expect_model(g, "grep", ["grep", "-n", pat, "F"],
                         files={"F": data}, stdin=b"",
                         what="grep lines -n %s pat=%r" % (name, pat))
    # explicit line-ending pins (A2-3474): CR/LF/CRLF all split; content
    # bytes stay raw and every printed line ends with one $8D.
    r = expect_model(g, "grep", ["grep", "beta"],
                     stdin=b"alpha\nbeta\n\x8dgamma\rbeta\r",
                     what="grep LF/CR pin")
    expect(r, rc=0, out=b"beta\x8d" + b"beta\x8d", err=b"",
           what="grep LF/CR pin exact")
    r = expect_model(g, "grep", ["grep", "beta"],
                     stdin=b"alpha\rbeta\x8dgamma\r\nbeta\r\n",
                     what="grep $8D pin")
    expect(r, rc=0, out=b"beta\x8d" + b"beta\x8d", err=b"",
           what="grep $8D pin exact")
    # high-bit CRLF ($8D $8A), blank lines and final unterminated line
    r = expect_model(g, "grep", ["grep", "-n", "beta"],
                     stdin=b"alpha\x8d\x8abeta\x8d\x8a\x8d\x8agamma",
                     what="grep high-bit CRLF pin")
    expect(r, rc=0, out=hbs("2:") + b"beta\x8d", err=b"",
           what="grep high-bit CRLF pin exact")
    r = expect_model(g, "grep", ["grep", "-c", ""],
                     stdin=b"\n\r\n\r\x8a\x8d\x8a\x8d",
                     what="grep blank-line count pin")
    expect(r, rc=0, out=hbdec(5) + b"\x8d", err=b"",
           what="grep blank-line count exact")
    # NUL truncates matching and printed bytes
    r = expect_model(g, "grep", ["grep", "alpha", "F"],
                     files={"F": b"alpha\x00beta\x8dbeta\x00alpha\x8d"},
                     stdin=b"", what="grep NUL pin")
    expect(r, rc=0, out=b"alpha\x8d", err=b"",
           what="grep NUL pin exact")
    r = expect_model(g, "grep", ["grep", "beta", "F"],
                     files={"F": b"alpha\x00beta\x8d"}, stdin=b"",
                     what="grep NUL hide pin")
    expect(r, rc=1, out=b"", err=b"", what="grep NUL hide exact")
    # 255-byte line truncation boundary: 255th kept, 256th dropped
    r = expect_model(g, "grep", ["grep", "X"], stdin=FIX["G_255KEEP"],
                     what="grep 255 keep")
    expect(r, rc=0, out=FIX["G_255KEEP"][:-1] + b"\x8d", err=b"",
           what="grep 255 keep exact")
    expect_model(g, "grep", ["grep", "X"], stdin=FIX["G_256DROP"],
                 what="grep 256 drop")
    r = expect_model(g, "grep", ["grep", "A"], stdin=FIX["G_LONG300"],
                     what="grep 300 truncate")
    expect(r, rc=0, out=b"A" * 255 + b"\x8d", err=b"",
           what="grep 300 truncate exact")
    # every chunk size around the 255-byte read buffer and line boundary
    for chunk in (1, 7, 250, 254, 255, 256):
        expect_model(g, "grep", ["grep", "X", "F"],
                     files={"F": FIX["G_255KEEP"]}, stdin=b"",
                     read_chunk={3: chunk},
                     what="grep chunk %d keep" % chunk)
        expect_model(g, "grep", ["grep", "X", "F"],
                     files={"F": FIX["G_256DROP"]}, stdin=b"",
                     read_chunk={3: chunk},
                     what="grep chunk %d drop" % chunk)
    # stdin / pipe / file fdstat + chunked stdout (output > 512 B)
    for typ in (1, 2, 3, 0x80):
        r = expect_model(g, "grep", ["grep", "-n", "hit", "F"],
                         files={"F": FIX["G_STRESS"]}, stdin=b"",
                         fdstat={1: typ}, read_chunk={3: 7},
                         write_chunk={1: 11}, log_io=True,
                         what="grep chunked file fdstat%d" % typ)
        check(len([e for e in r.events if e.startswith("read fd=3 ")]) > 20,
              "grep chunked expected many reads")
        check(len([e for e in r.events if e.startswith("write fd=1 ")]) > 20,
              "grep chunked expected many writes")
        check(len(r.out) > 2000, "grep chunked output not large: %d" %
              len(r.out))
        r = expect_model(g, "grep", ["grep", "hit"],
                         stdin=FIX["G_STRESS"], fdstat={0: typ, 1: typ},
                         read_chunk={0: 13}, write_chunk={1: 9}, log_io=True,
                         what="grep chunked pipe fdstat%d" % typ)
        check(len([e for e in r.events if e.startswith("read fd=0 ")]) > 50,
              "grep pipe expected many reads")
        check(len([e for e in r.events if e.startswith("write fd=1 ")]) > 50,
              "grep pipe expected many writes")
    # read failure is treated as EOF; write failure turns exit 0 into 1
    r = g.run("grep", ["grep", "a", "F"], files={"F": b"a\x8d"},
              stdin=b"", read_error={"F": 5})
    expect(r, rc=1, out=b"", err=b"", what="grep read error -> EOF")
    r = g.run("grep", ["grep", "a", "F"], files={"F": b"a\x8d"},
              stdin=b"", write_error_fd={1: 5})
    expect(r, rc=1, out=b"", err=b"", what="grep write error rc1")
    r = g.run("grep", ["grep", "-v", "a", "F"], files={"F": b"a\x8d"},
              stdin=b"", write_error_fd={1: 5})
    expect(r, rc=1, out=b"", err=b"", what="grep write error no match")


@case("grep_flags_output_exit_codes", "grep")
def grep_flags(g: Guest) -> None:
    files = {"F": FIX["G_A"], "G": FIX["G_B"], "Z": FIX["G_C"],
             "E": b"", "N": FIX["G_NUL"]}
    # single-file and stdin flag behavior
    for argv in (
        ["grep", "-v", "alpha"], ["grep", "-vn", "alpha"],
        ["grep", "-vc", "alpha"], ["grep", "-c", "alpha"],
        ["grep", "-n", "alpha"], ["grep", "-l", "alpha"],
        ["grep", "-ln", "alpha"], ["grep", "-lc", "alpha"],
        ["grep", "-cl", "alpha"], ["grep", "-q", "alpha"],
        ["grep", "-qc", "alpha"], ["grep", "-ql", "alpha"],
        ["grep", "-qx", "alpha"], ["grep", "-qn", "alpha"],
        ["grep", "-s", "alpha"], ["grep", "-sv", "alpha"],
        ["grep", "-vnxc", "alpha"],
    ):
        expect_model(g, "grep", argv, stdin=FIX["G_A"],
                     what="grep flags stdin")
    # empty / no match / match exit status matrix
    for argv in (
        ["grep", "alpha"], ["grep", "nomatch"],
        ["grep", "-v", "nomatch"], ["grep", "-c", "nomatch"],
        ["grep", "-l", "nomatch"], ["grep", "-q", "nomatch"],
        ["grep", "-x", "nomatch"], ["grep", ""],
    ):
        expect_model(g, "grep", argv, stdin=FIX["G_A"],
                     what="grep exit matrix")
    # multi-file prefixes, line numbers/counts reset, -l names, -q early
    for argv in (
        ["grep", "alpha", "F", "G"],
        ["grep", "-n", "alpha", "F", "G"],
        ["grep", "-c", "alpha", "F", "G"],
        ["grep", "-cv", "alpha", "F", "G"],
        ["grep", "-l", "alpha", "F", "G"],
        ["grep", "-l", "nomatch", "F", "G"],
        ["grep", "-ln", "alpha", "F", "G"],
        ["grep", "-lc", "alpha", "F", "G"],
        ["grep", "-q", "alpha", "F", "G"],
        ["grep", "-q", "nomatch", "F", "G"],
        ["grep", "alpha", "F", "MISS"],
        ["grep", "-n", "alpha", "F", "MISS"],
        ["grep", "-c", "alpha", "F", "MISS"],
        ["grep", "-l", "alpha", "F", "MISS"],
        ["grep", "-q", "alpha", "MISS", "F"],
        ["grep", "-q", "nomatch", "MISS"],
        ["grep", "-s", "alpha", "F", "MISS"],
        ["grep", "-c", "alpha", "E", "G", "Z"],
        ["grep", "-n", "alpha", "Z", "F", "G"],
        ["grep", "alpha", "/X/f", "/Y/g"],
    ):
        expect_model(g, "grep", argv, files=files, dirs=("DIR",),
                     stdin=b"", what="grep multi-file")
    # explicit exit / output pins
    r = expect_model(g, "grep", ["grep", "alpha", "F", "G"],
                     files=files, stdin=b"", what="grep multi pin")
    expect(r, rc=0, out=hbs("F:") + b"alpha\x8d" + hbs("G:") + b"alpha\x8d",
           err=b"", what="grep multi pin exact")
    r = expect_model(g, "grep", ["grep", "-c", "alpha", "F", "G"],
                     files=files, stdin=b"", what="grep -c multi pin")
    expect(r, rc=0, out=hbs("F:") + b"\xb1\x8d" + hbs("G:") + b"\xb1\x8d", err=b"",
           what="grep -c multi pin exact")
    r = expect_model(g, "grep", ["grep", "-l", "alpha"],
                     stdin=FIX["G_A"], what="grep -l stdin pin")
    expect(r, rc=0,
           out=hb(b"(standard input)") + b"\x8d", err=b"",
           what="grep -l stdin pin exact")
    r = expect_model(g, "grep", ["grep", "alpha", "F", "MISS"],
                     files=files, stdin=b"",
                     what="grep err outranks match model")
    expect(r, rc=2, out=hbs("F:") + b"alpha\x8d",
           err=hbs("grep: cannot open ") + hbs("MISS") + b"\x8d",
           what="grep err outranks match exact")
    r = expect_model(g, "grep", ["grep", "-q", "alpha", "MISS", "F"],
                     files=files, stdin=b"",
                     what="grep -q err then match model")
    expect(r, rc=0, out=b"",
           err=hbs("grep: cannot open ") + hbs("MISS") + b"\x8d",
           what="grep -q err then match exact")
    r = expect_model(g, "grep", ["grep", "-q", "nomatch", "MISS"],
                     files=files, stdin=b"", what="grep -q miss err")
    expect(r, rc=2, out=b"",
           err=hbs("grep: cannot open ") + hbs("MISS") + b"\x8d",
           what="grep -q miss err exact")
    # -l stops reading each file after the first selected line; lower-case
    # and path operands are echoed AS TYPED
    r = expect_model(g, "grep", ["grep", "-l", "alpha", "f", "/Q/g"],
                     files=files, stdin=b"", what="grep -l as typed")
    expect(r, rc=0, out=hbs("f") + b"\x8d" + hbs("/Q/g") + b"\x8d",
           err=b"", what="grep -l as typed exact")


@case("grep_stress_and_caps", "grep")
def grep_stress(g: Guest) -> None:
    files = {"S": FIX["G_STRESS"]}
    for argv in (
        ["grep", "hit", "S"],
        ["grep", "-n", "hit", "S"],
        ["grep", "-c", "hit", "S"],
        ["grep", "-v", "hit", "S"],
        ["grep", "-vc", "hit", "S"],
        ["grep", "-l", "hit", "S"],
        ["grep", "-q", "hit", "S"],
        ["grep", "-x", "hit0000", "S"],
        ["grep", "-n", "-e", "hit", "-e", "BETA", "S"],
    ):
        r = expect_model(g, "grep", argv, files=files, stdin=b"",
                         what="grep stress %r" % (argv,))
        if argv[:2] in (["grep", "hit"], ["grep", "-n"],
                        ["grep", "-v"], ["grep", "-e"]):
            check(len(r.out) > 500,
                  "grep stress output unexpectedly small")
    # 8-pattern full set and -F quoted long pattern over stress
    pats = ["hit", "BETA", "miss0001", "miss0002", "miss0003",
            "miss0004", "miss0005", "miss0006"]
    argv = ["grep", "-c"]
    for p in pats:
        argv += ["-e", p]
    argv.append("S")
    expect_model(g, "grep", argv, files=files, stdin=b"",
                 what="grep stress 8 patterns")
    expect_model(g, "grep", ["grep", "-F", "miss0001", "S"],
                 files=files, stdin=b"", what="grep stress -F literal")
    # several 255-byte lines and over-long lines in one file
    blob = b"\x8d".join([
        b"A" * 254 + b"X",
        b"B" * 255 + b"X",
        b"C" * 300,
        b"X" + b"D" * 260,
        b"alpha",
        b"",
        b"omega",
    ]) + b"\x8d"
    for argv in (
        ["grep", "X", "L"], ["grep", "-n", "X", "L"],
        ["grep", "-c", "X", "L"], ["grep", "-vc", "X", "L"],
        ["grep", "-x", "X" + "D" * 254, "L"],
        ["grep", "-x", "B" * 255 + "X", "L"],
    ):
        expect_model(g, "grep", argv, files={"L": blob}, stdin=b"",
                     what="grep caps %r" % (argv,))
    # line number formatting across a few hundred lines (high-bit digits)
    small = b"\x8d".join(b"L%d" % i for i in range(1, 301)) + b"\x8d"
    r = expect_model(g, "grep", ["grep", "-n", "L25", "M"],
                     files={"M": small}, stdin=b"",
                     what="grep -n 300 lines")
    check(r.rc == 0, "grep -n 300 rc")
    check(b"L25" in r.out and b"L250" in r.out,
          "grep -n 300 expected L25/L250")


@case("strings_usage_options_and_caps", "strings")
def strings_options(g: Guest) -> None:
    usage = err_line(STR_USAGE.decode("ascii").rstrip("\n"))
    data = {"F": FIX["S_BASIC"]}
    bad = [
        ["strings", "-Z", "F"], ["strings", "--help"],
        ["strings", "-n"], ["strings", "-t"],
        ["strings", "-n", ""], ["strings", "-n", "0"],
        ["strings", "-n", "000"], ["strings", "-n", "-1"],
        ["strings", "-n", "abc"], ["strings", "-n", "4x"],
        ["strings", "-n", "256"], ["strings", "-n256"],
        ["strings", "-n", "257"], ["strings", "-n", "65535"],
        ["strings", "-n", "65536"], ["strings", "-n", "131072"],
        ["strings", "-n", "99999999999999"],
        ["strings", "-t", ""], ["strings", "-t", "q"],
        ["strings", "-t", "D"], ["strings", "-t", "dx"],
        ["strings", "-t", "x ", "F"], ["strings", "-txq", "F"],
        ["strings", "-an", "F"], ["strings", "-anx", "F"],
        ["strings", "-a", "-n", "0", "F"],
        ["strings", "-a", "-t", "z", "F"],
        ["strings", "-n", "3", "-t", "q", "F"],
    ]
    for argv in bad:
        r = g.run("strings", argv, files=data, stdin=b"")
        mrc, mout, merr = model_strings(argv, data, (), b"")
        check(mrc == 2 and mout == b"" and merr == usage,
              "model expected strings usage for %r" % (argv,))
        expect(r, rc=2, out=b"", err=usage, what="strings usage %r" % (argv,))
    accepted = [
        ["strings"], ["strings", "-a"], ["strings", "-n1"],
        ["strings", "-n", "1"], ["strings", "-n", "003"],
        ["strings", "-n", "255"], ["strings", "-n255"],
        ["strings", "-n", "65537"], ["strings", "-n", "65540"],
        ["strings", "-n", "131073"],
        ["strings", "-td", "F"], ["strings", "-t", "o", "F"],
        ["strings", "-t", "x", "F"], ["strings", "-t", "d", "F"],
        ["strings", "-an3", "F"], ["strings", "-a", "-n", "3", "-tx", "F"],
        ["strings", "-n3", "-n5", "F"], ["strings", "-t", "d", "-t", "x", "F"],
        ["strings", "--", "F"], ["strings", "--"], ["strings", "-"],
        ["strings", "-a", "-a", "F"],
    ]
    for argv in accepted:
        expect_model(g, "strings", argv, files=data, stdin=FIX["S_BASIC"],
                     what="strings accepted option")
    # options after first operand become file operands, not options
    files = {"F": FIX["S_BASIC"], "G": FIX["S_A"]}
    for argv in (
        ["strings", "F", "-n", "1"], ["strings", "F", "MISS", "G"],
        ["strings", "MISS", "F"], ["strings", "-n3", "F", "G"],
        ["strings", "--", "-n", "F"], ["strings", "-"],
    ):
        expect_model(g, "strings", argv, files=files, dirs=("DIR",),
                     stdin=b"", what="strings operand handling")
    expect_model(g, "strings", ["strings", "DIR"], files=files,
                 dirs=("DIR",), stdin=b"", what="strings dir operand")
    r = expect_model(g, "strings", ["strings", "MISS"],
                     files=files, stdin=b"", what="strings only missing")
    expect(r, rc=1, out=b"",
           err=hbs("strings: cannot open ") + hbs("MISS") + b"\x8d",
           what="strings only missing exact")
    # numeric format pins for -n and -t
    r = expect_model(g, "strings", ["strings", "-n", "3", "F"],
                     files=data, stdin=b"", what="strings -n3 pin")
    expect(r, rc=0, out=b"\xe1\xe2\xe3\x8d" + b"\xe8\xe5\xec\xec\xef\x8d" +
           b"\xa0\xa1\xa2\xa3\xa4\x8d", err=b"",
           what="strings -n3 pin exact")
    r = expect_model(g, "strings", ["strings", "-n", "1", "-t", "d", "F"],
                     files=data, stdin=b"", what="strings -n1 -td pin")
    check(r.rc == 0, "strings -n1 -td rc")
    check(r.out.startswith(b"\xb0\xa0\xe1\xe2\xe3"), "strings -n1 -td start")
    # 16-bit accumulator acceptance pins: 65537 -> 1, 131073 -> 1
    for nstr in ("65537", "131073"):
        r = expect_model(g, "strings", ["strings", "-n", nstr, "F"],
                         files={"F": b"abcd\x00"}, stdin=b"",
                         what="strings numeric wrap %s" % nstr)
        check(r.rc == 0, "strings wrap rc")
        expect(r, rc=0, out=b"\xe1\xe2\xe3\xe4\x8d", err=b"",
               what="strings wrap exact %s" % nstr)


@case("strings_line_endings_and_io", "strings")
def strings_lines_io(g: Guest) -> None:
    # LF/CR/$8D/CRLF raw-byte treatment (none is special beyond nonprintable)
    for name in ("S_LF", "S_CR", "S_8D", "S_CRLF", "S_MIX", "S_EMPTY",
                 "S_UNTERM"):
        data = FIX[name]
        for opts in ([], ["-n", "3"], ["-n", "3", "-t", "d"],
                     ["-n", "1", "-t", "x"]):
            expect_model(g, "strings", ["strings"] + opts + ["F"],
                         files={"F": data}, stdin=b"",
                         what="strings lines file %s %r" % (name, opts))
            expect_model(g, "strings", ["strings"] + opts, stdin=data,
                         what="strings lines stdin %s %r" % (name, opts))
    r = expect_model(g, "strings", ["strings", "-n", "3", "-t", "d"],
                     stdin=FIX["S_CRLF"], what="strings CRLF offset pin")
    expect(r, rc=0,
           out=b"\xb0\xa0\xe1\xe2\xe3\x8d\xb5\xa0\xe4\xe5\xe6\x8d"
               b"\xb1\xb0\xa0\xe7\xe8\xe9\x8d",
           err=b"", what="strings CRLF offset pin exact")
    r = expect_model(g, "strings", ["strings", "-n", "3", "-t", "d"],
                     stdin=FIX["S_LF"], what="strings LF offset pin")
    expect(r, rc=0,
           out=b"\xb0\xa0\xe1\xe2\xe3\x8d\xb4\xa0\xe4\xe5\xe6\x8d"
               b"\xb8\xa0\xe7\xe8\xe9\x8d",
           err=b"", what="strings LF offset pin exact")
    # stdin pipe type, stdout types and chunked I/O > 512 B
    for typ in (1, 2, 3, 0x80):
        r = expect_model(g, "strings", ["strings", "-n", "3", "-t", "x",
                                        "F"],
                         files={"F": FIX["S_STRESS"]}, stdin=b"",
                         fdstat={1: typ}, read_chunk={3: 7},
                         write_chunk={1: 13}, log_io=True,
                         what="strings chunked file fdstat%d" % typ)
        check(len([e for e in r.events if e.startswith("read fd=3 ")]) > 100,
              "strings chunked expected many reads")
        check(len([e for e in r.events if e.startswith("write fd=1 ")]) > 50,
              "strings chunked expected many writes")
        check(len(r.out) > 5000, "strings chunked output not large")
        r = expect_model(g, "strings", ["strings", "-n", "4", "-t", "o"],
                         stdin=FIX["S_STRESS"], fdstat={0: typ, 1: typ},
                         read_chunk={0: 5}, write_chunk={1: 7}, log_io=True,
                         what="strings chunked pipe fdstat%d" % typ)
        check(len([e for e in r.events if e.startswith("read fd=0 ")]) > 100,
              "strings pipe expected many reads")
        check(len([e for e in r.events if e.startswith("write fd=1 ")]) > 100,
              "strings pipe expected many writes")
    # read failure = EOF; write failure turns exit 0 into 1
    r = g.run("strings", ["strings", "F"], files={"F": b"abcd\x00"},
              stdin=b"", read_error={"F": 5})
    expect(r, rc=0, out=b"", err=b"", what="strings read error -> EOF")
    r = g.run("strings", ["strings", "F"], files={"F": b"abcd\x00"},
              stdin=b"", write_error_fd={1: 5})
    expect(r, rc=1, out=b"", err=b"", what="strings write error rc1")
    r = g.run("strings", ["strings", "MISS"], files={}, stdin=b"",
              write_error_fd={1: 5})
    expect(r, rc=1, out=b"",
           err=hbs("strings: cannot open ") + hbs("MISS") + b"\x8d",
           what="strings open error + write error")
    # multi-file offset reset and error continuation
    files = {"A": b"abcd\x00", "B": b"\x00\x00wxyz\x00",
             "C": b"zz\x00"}
    r = expect_model(g, "strings", ["strings", "-n", "3", "-t", "d",
                                    "A", "B", "C"],
                     files=files, stdin=b"", what="strings multi offsets")
    expect(r, rc=0,
           out=b"\xb0\xa0\xe1\xe2\xe3\xe4\x8d\xb2\xa0\xf7\xf8\xf9\xfa\x8d",
           err=b"", what="strings multi offsets exact")
    for argv in (
        ["strings", "-n3", "A", "MISS", "B"],
        ["strings", "MISS", "A", "DIR", "B"],
        ["strings", "-n3", "-t", "o", "MISS"],
    ):
        expect_model(g, "strings", argv, files=files, dirs=("DIR",),
                     stdin=b"", what="strings multi errors %r" % (argv,))


@case("strings_runs_printable_and_offsets", "strings")
def strings_runs(g: Guest) -> None:
    # threshold matrix default 4 and -n 1..5 on runs of 1..6
    for n in (1, 2, 3, 4, 5):
        for data in (
            b"a\x00ab\x00abc\x00abcd\x00abcde\x00abcdef",
            b"\x00" * 3 + b"XYZW" + b"\x00" * 4 + b"123",
            FIX["S_RUNS"],
        ):
            expect_model(g, "strings", ["strings", "-n", str(n)],
                         stdin=data, what="strings threshold n%d" % n)
            expect_model(g, "strings", ["strings", "-n", str(n), "F"],
                         files={"F": data}, stdin=b"",
                         what="strings threshold file n%d" % n)
    # -a accepted as a no-op across the threshold/long-run cases
    for data in (FIX["S_RUNS"], FIX["S_RUN300"], b"abc\x00abcd\x00"):
        expect_model(g, "strings", ["strings", "-a"], stdin=data,
                     what="strings -a no-op")
        expect_model(g, "strings", ["strings", "-a", "-n", "2"], stdin=data,
                     what="strings -a -n2")
    # long runs >255: no run cap, buffered prefix then streaming rest
    for n in (2, 4, 254, 255):
        r = expect_model(g, "strings", ["strings", "-n", str(n),
                                        "-t", "d", "F"],
                         files={"F": FIX["S_RUN300"]}, stdin=b"",
                         what="strings long runs n%d" % n)
        check(len(r.out) > (800 if n <= 4 else 500),
              "strings long runs output too small")
    r = expect_model(g, "strings", ["strings", "-n", "255", "-t", "x"],
                     stdin=b"A" * 255 + b"\x00" + b"B" * 254 + b"\x00" +
                            b"C" * 255,
                     what="strings n255 boundary pin")
    expect(r, rc=0,
           out=b"\xb0\xa0" + b"\xc1" * 255 + b"\x8d" +
               b"\xb1\xe6\xe6\xa0" + b"\xc3" * 255 + b"\x8d",
           err=b"", what="strings n255 boundary exact")
    # printability sweep 0x00..0xFF and boundary byte pin
    r = expect_model(g, "strings", ["strings", "-n", "1", "-t", "x"],
                     stdin=FIX["S_HI"], what="strings full byte sweep")
    check(r.rc == 0, "strings sweep rc")
    r = expect_model(g, "strings", ["strings", "-n", "1", "-t", "d"],
                     stdin=FIX["S_BOUND"], what="strings boundary pin")
    expect(r, rc=0,
           out=(b"\xb1\xa0\xa0\xa1\xfe\x8d"   # offsets 1..3: space ! ~
                b"\xb7\xa0\xa0\xa1\xfe\x8d"),  # offsets 7..9: A0 A1 FE
           err=b"", what="strings boundary pin exact")
    # high-bit input bytes are makehi'd (unchanged), low-bit become high-bit
    r = expect_model(g, "strings", ["strings", "-n", "3"],
                     stdin=b"abc\x00\xa1\xa2\xa3\x00", what="strings makehi")
    expect(r, rc=0, out=b"\xe1\xe2\xe3\x8d\xa1\xa2\xa3\x8d", err=b"",
           what="strings makehi exact")
    # offsets: decimal/octal/hex no padding/leading zeros; reset per file
    for tflag in ("d", "o", "x"):
        for name in ("S_OFF", "S_OFF300", "S_OFF4096"):
            expect_model(g, "strings", ["strings", "-n", "2", "-t", tflag, "F"],
                         files={"F": FIX[name]}, stdin=b"",
                         what="strings offsets %s %s" % (name, tflag))
    r = expect_model(g, "strings", ["strings", "-n", "2", "-t", "d", "F"],
                     files={"F": FIX["S_OFF"]}, stdin=b"",
                     what="strings offsets decimal pin")
    expect(r, rc=0,
           out=b"\xb0\xa0\xf8\xf8\x8d\xb3\xa0\xe1\xe2\xe3\xe4\x8d"
               b"\xb9\xa0\xfa\xfa\x8d", err=b"",
           what="strings offsets decimal exact")
    r = expect_model(g, "strings", ["strings", "-n", "2", "-t", "o", "F"],
                     files={"F": FIX["S_OFF"]}, stdin=b"",
                     what="strings offsets octal pin")
    expect(r, rc=0,
           out=b"\xb0\xa0\xf8\xf8\x8d\xb3\xa0\xe1\xe2\xe3\xe4\x8d"
               b"\xb1\xb1\xa0\xfa\xfa\x8d", err=b"",
           what="strings offsets octal exact")
    r = expect_model(g, "strings", ["strings", "-n", "2", "-t", "x", "F"],
                     files={"F": FIX["S_OFF300"]}, stdin=b"",
                     what="strings offset 300 hex pin")
    expect(r, rc=0, out=b"\xb1\xb2\xe3\xa0\xc1\xc2\xc3\xc4\x8d",
           err=b"", what="strings offset 300 hex exact")
    # 16-bit offset wrap: runs at 65533 and after wrap at 0/3
    r = expect_model(g, "strings", ["strings", "-n", "2", "-t", "d", "F"],
                     files={"F": FIX["S_WRAP"]}, stdin=b"",
                     what="strings 16-bit offset wrap",
                     cycle_limit=400000000)
    check(r.rc == 0, "strings 16-bit wrap rc")
    expect(r, rc=0,
           out=b"\xb6\xb5\xb5\xb3\xb3\xa0\xc1\xc2\xc3\xc4\x8d"
               b"\xb2\xa0\xc5\xc6\x8d",
           err=b"", what="strings 16-bit wrap exact")
    # 16KB stress with offsets / min length / pipe and chunking
    r = expect_model(g, "strings", ["strings", "-n", "4", "-t", "x", "F"],
                     files={"F": FIX["S_STRESS"]}, stdin=b"",
                     what="strings stress 16KB offsets")
    check(r.rc == 0, "strings stress rc")
    check(len(r.out) > 5000, "strings stress output too small")
    r = expect_model(g, "strings", ["strings", "-n", "255", "F"],
                     files={"F": FIX["S_STRESS"]}, stdin=b"",
                     read_chunk={3: 255}, write_chunk={1: 19}, log_io=True,
                     what="strings stress n255 chunks")
    check(len([e for e in r.events if e.startswith("read fd=3 ")]) > 20,
          "strings stress expected many reads")
    expect_model(g, "strings", ["strings", "-n", "3", "-t", "x"],
                 stdin=FIX["S_CR"], what="strings CR offsets")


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

    script = ROOT / "scripts" / "test-a2-3170-cmd-opt.py"
    harness = ROOT / HARNESS_REL
    ck(script.is_file(), "suite script tracked")
    ck(harness.is_file(), "cmdsim_a2_3170.c harness tracked")
    htext = harness.read_text(errors="replace") if harness.is_file() else ""
    for need in ("SYSCALL_PC 0xFF00", "case 2:", "case 7:", "case 9:",
                 "case 10:", "case 11:", "case 12:", "case 14:",
                 "case 15:", "case 16:", "case 0xC0:", "case 0xC1:",
                 "case 0xC4:", "case 0xC6:", "case 0xC7:", "case 0xC8:",
                 "case 0xCA:", "case 0xCB:", "case 0xCC:", "case 0xCD:",
                 "case 0xCE:", "case 0xCF:", "case 0xD0:", "case 0xD1:",
                 "--in-fd", "--fdstat", "--read-chunk", "--write-chunk",
                 "--read-error", "--write-error-fd", "--log-io",
                 "cmdsim_a2_3170"):
        ck(need in htext, "harness shim marker %r" % need)
    for rel in ("sdk/maux/llvm-mos/rw.c", "sdk/maux/llvm-mos/crt0.S",
                "sdk/maux/common/proc.c", "sdk/maux/common/posixproc.c"):
        ck((ROOT / rel).is_file(), "tracked source %s" % rel)
    src = script.read_text(errors="replace") if script.is_file() else ""
    for marker in ("maux-direct-workstation.hdv", "a2minix", "EXPECTED =",
                   'ABSENT = ("egrep", "fgrep")', "cardless_check",
                   "model_grep", "model_strings", "bre_search",
                   "strings_parse_num16", "cmdsim_a2_3170", "--read-chunk",
                   "--write-chunk", "--fdstat", "--read-error",
                   "--write-error-fd", "grep", "strings", "egrep", "fgrep"):
        ck(marker in src, "suite marker %r" % marker)
    forbidden: List[str] = []
    for t in TOOLS + ABSENT:
        forbidden += ["shutil." + 'which("%s")' % t,
                      "shutil." + "which('%s')" % t]
    forbidden += ["host" + "-gnu"] + ["/usr/bin/" + t for t in TOOLS + ABSENT]
    for bad in forbidden:
        ck(bad not in src, "no host-GNU mock marker %r" % bad)
    host_sh = ROOT / "scripts" / "test-host-scripts.sh"
    hh = host_sh.read_text(errors="replace") if host_sh.is_file() else ""
    ck("test-a2-3170-cmd-opt.py" in hh,
       "suite wired into scripts/test-host-scripts.sh")
    for tree in ("maux", "maux-patched"):
        base = ROOT / "third_party" / "src" / tree
        if not (base / "src" / "bin").is_dir():
            continue
        for rel, need in (
            ("src/bin/grepbody.s", "FESCAPE"),
            ("src/bin/grepbody.s", "XANCHOR"),
            ("src/bin/grepbody.s", "PATFILE"),
            ("src/bin/grepbody.s", "PATMAX"),
            ("src/bin/grepbody.s", "WANT_Q"),
            ("src/bin/grepbody.s", "GREPOPTS"),
            ("src/bin/strings.s", "ISPRINT"),
            ("src/bin/strings.s", "SFFLUSH"),
            ("src/bin/strings.s", "PARSENUM"),
            ("src/bin/strings.s", "STRFILE"),
            ("src/bin/strfmt.s", "PRHEXV"),
            ("src/bin/strfmt.s", "PROCTV"),
            ("src/liba/getopt.s", "OPTINIT"),
            ("src/liba/getopt.s", "takesarg"),
            ("src/liba/regex.s", "RE_MATCH"),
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
        print("A2-3170: FAIL (%d structural failures)" % len(failures))
        return 1
    print("SUMMARY: %d structural checks passed (cardless; shipped-binary "
          "stage needs the staged card)" % len(checks))
    print("A2-3170: PASS (cardless structural stage, 0 MAME boots; stage "
          "build/disks/maux-direct-workstation.hdv to run the shipped "
          "binary suite; /bin/egrep and /bin/fgrep recorded absent)")
    return 0


def main(argv: Optional[Sequence[str]] = None) -> int:
    ap = argparse.ArgumentParser(
        description="A2-3170 shipped 65C02 grep/strings option + edge-case "
                    "HOST suite")
    ap.add_argument("--card", help="workstation card HDV (default "
                    "build/disks/maux-direct-workstation.hdv)")
    ap.add_argument("--bin-dir", help="directory containing shipped "
                    "grep/strings binaries")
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
            print("A2-3170 card: %s size=%d sha256=%s" %
                  (card, card.stat().st_size, card_sha))
        work_root = ROOT / "build" / "tmp"
        work_root.mkdir(parents=True, exist_ok=True)
        work = Path(tempfile.mkdtemp(prefix="a2-3170-", dir=str(work_root)))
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
                print("A2-3170: FAIL (%d failed cases)" % len(failures))
                return 1
            print("SUMMARY: %d cases, %d shipped-binary guest runs, "
                  "0 failed, 0 MAME boots" % (len(CASES), g.runs))
            print("A2-3170: PASS (%d cases, %d guest runs, 0 MAME boots; "
                  "shipped /bin/{grep,strings}; /bin/{egrep,fgrep} recorded "
                  "absent)" % (len(CASES), g.runs))
            return 0
        finally:
            if args.keep:
                print("work dir kept: %s" % work)
            else:
                shutil.rmtree(work, ignore_errors=True)
    except SetupError as e:
        print("A2-3170: SETUP ERROR: %s" % e, file=sys.stderr)
        return 2
    except Failure as e:
        print("A2-3170: FAIL: %s" % e, file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
