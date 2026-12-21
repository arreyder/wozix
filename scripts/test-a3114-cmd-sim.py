#!/usr/bin/env python3
"""A2-3114: shipped-65C02 /bin/{seq,tee,xargs} option/edge suite.

Runs the ACTUAL 65C02 binaries extracted from the shipped workstation card
(build/disks/maux-direct-workstation.hdv, /bin) in the real direct-boot
os/maux/a2boot/test/sim.c (vrEmu6502 + sp.S) kernel simulator.  The guest msh
matrix exercises the tools through the real kernel VFS, pipes and redirections
over a disposable copy of the same card:

  * seq: 1/2/3-operand forms, negative operands/options, --, -w equal-width
    padding including sign/zero cases, -s separated/attached/empty separators,
    help rc 0 vs usage rc 1, invalid/out-of-range integers, zero increment,
    huge (>16-bit) ranges, pipes/redirection/wc bounds;
  * tee: stdin from pipes and files, default truncate vs -a append, -i/-ii/
    -ai/-ia/repeated flags, --, multiple destinations up to the 5-file cap,
    6-file cap diagnostic, no-file/unknown-option usage status 2, open
    failure per-file diagnostics with rc 1 while other destinations and
    stdout still get bytes (missing parent, directory, read-only file),
    binary/NUL copy + cmp, empty input creates empty file, output redirection
    and pipeline chains;
  * xargs: default/explicit echo, -n/-s/-L batching and their 16-bit wraps
    and zero quirks, -s forward progress for oversized single tokens, -L
    line-ending/trailing-space quirk, -I line mode/substitution/attached arg
    and its ignoring of -n/-s/-E, -0 NUL items (empty drop, literal quoting,
    with -I, -E, -t, -p), -E eofstr in n/L modes, quotes/backslashes/adjacent
    concatenation/unmatched quote/long-token and -I line caps, blank stripping,
    -t traces, -p prompts declined on non-console stderr (also replacing -t),
    -r, --, utility/fixed args, PATH resolution (127) vs absolute spawn
    failure (126), child exit 1..127 -> 123 and >=128 -> 124 abort, pipes
    from echo/seq, and the 31/32 fixed-word MAXFIXED boundary via nested xargs.

Expected static bytes/status come from independent Python models of the
shipped LLVM-MOS seq.c and classic-asm tee.s/xargs*.s contracts.  No host GNU
tool is executed or mocked; 0 MAME boots.  Missing card/a2minix/sim
compiler/binaries or provenance drift FAIL (never SKIP).  /bin/yes is not
shipped on this card (sbase yes.c exists upstream but the card /bin has no
yes); the suite records that explicitly and fails closed if a future card
starts shipping /bin/yes without a yes oracle.

Known shipped xargs defects are pinned as characterization, not as the
intended contract (tracked in docs/BACKLOG.md "Known shipped command
defects"): XARGS-16BIT-WRAP (-n/-s/-L 16-bit accumulator, 65536 -> 0;
cases xa08/xa53/xa94) and XARGS-255-BYTE-TRUNCATION (silent truncation of a
300-byte token or -I line to 255 bytes with rc 0; cases xa37/xa39). Those
cases carry explicit KNOWN DEFECT labels so a native fix updates the pins
deliberately. Compound pipeline/redirection rows note when rc/stderr
belong to the trailing cat/wc/echo rather than the tool under test.
"""
import hashlib
import os
import re
import shutil
import subprocess
import sys
import tempfile
from dataclasses import dataclass
from pathlib import Path
from typing import Optional

ROOT = Path(__file__).resolve().parent.parent
TOOLS = ("seq", "tee", "xargs")
CALLERS = ("echo", "cat", "cmp", "wc", "sh", "true", "false")
CARD = Path(os.environ.get(
    "A2_3114_HDV", str(ROOT / "build" / "disks" / "maux-direct-workstation.hdv")))
A2MINIX = Path(os.environ.get(
    "A2_3114_A2MINIX", str(ROOT / "build" / "tools" / "a2minix")))
RUNROOT = "/root/a3114"

SEQ_USAGE = b"usage: seq [-w] [-s sep] [first [incr]] last\n"
SEQ_BADNUM = b"seq: invalid integer argument\n"
SEQ_ZEROINC = b"seq: zero increment\n"
SEQ_MISSING_S = b"seq: option requires an argument -- s\n"
TEE_USAGE = b"usage: tee [-ai] file...\n"
TEE_TOOMANY = b"tee: too many files (max 5)\n"
XARGS_USAGE = b"usage: xargs [-n num] [-s size] [-t]\n"
XARGS_UNMATCHED = b"xargs: unmatched quote\n"
XARGS_CANTINVOKE = b"xargs: cannot invoke utility\n"
XARGS_ABORT = b"xargs: utility exited abnormally; aborting\n"
XARGS_TOOLONG = b"xargs: argument list too long\n"

# Shipped xargs defects/gaps pinned by this suite (rows in docs/BACKLOG.md,
# "Known shipped command defects"); observed behavior only, not contract.
KNOWN_DEFECTS = (
    ("XARGS-16BIT-WRAP",
     "xargs -n/-s/-L parse_dec16 wraps mod 65536; 65536 -> 0"),
    ("XARGS-255-BYTE-TRUNCATION",
     "xargs token and -I line buffers silently cap at 255 bytes"),
)


def fail(msg):
    raise RuntimeError(msg)


def guest_norm(raw):
    """Guest maux text bytes -> plain ASCII LF lines for model comparison.
    verify_chunks also checks the raw bytes use maux high-bit text encoding
    (0x80-0xFF), except NUL bytes in the explicit binary-payload stdout cases."""
    out = bytearray()
    for b in raw:
        c = b & 0x7F
        out.append(0x0A if c == 0x0D else c)
    return bytes(out)


def maux_text(txt):
    """Plain ASCII LF text -> raw guest maux text (high-bit + CR)."""
    return bytes(((0x0D if c == 0x0A else c) | 0x80)
                 for c in txt.encode("latin-1"))


def run_cmd(cmd, *, cwd=None, env=None, timeout=300, allow_fail=False):
    r = subprocess.run([str(x) for x in cmd], cwd=None if cwd is None else str(cwd),
                       env=env, capture_output=True, timeout=timeout)
    if r.returncode != 0 and not allow_fail:
        tail = (r.stderr + r.stdout)[-2400:].decode("utf-8", "replace")
        raise RuntimeError("command failed (%d): %s\n%s" % (
            r.returncode, " ".join(str(x) for x in cmd), tail))
    return r


def build_env():
    env = os.environ.copy()
    env.setdefault("PYTHONDONTWRITEBYTECODE", "1")
    env.setdefault("GOFLAGS", "-buildvcs=false")
    env.setdefault("GOCACHE", str(ROOT / "build" / "gocache"))
    env.setdefault("GOPATH", str(ROOT / "build" / "gopath"))
    return env


def ensure_a2minix():
    if os.access(str(A2MINIX), os.X_OK):
        return A2MINIX
    exe = ROOT / "build" / "tools" / "a2minix"
    if os.access(str(exe), os.X_OK):
        return exe
    run_cmd(["go", "build", "-o", str(exe), "./cmd/a2minix"],
            cwd=ROOT, env=build_env(), timeout=300)
    if not os.access(str(exe), os.X_OK):
        fail("a2minix build did not produce %s" % exe)
    return exe


def sh_quote(s):
    if s == "":
        return "''"
    if re.fullmatch(r"[A-Za-z0-9_./:=+,-]+", s):
        return s
    return "'" + s.replace("'", "'\\''") + "'"


def cmd_join(prog, args):
    return prog + ((" " + " ".join(sh_quote(a) for a in args)) if args else "")


# --------------------------------------------------------------- models ----
def parse_long32(s):
    """seq.c parse_long: strtol base 10, full string, signed 32-bit long."""
    if not s or not re.fullmatch(r"[+-]?[0-9]+", s):
        return None
    v = int(s, 10)
    if v < -2147483648 or v > 2147483647:
        return None
    return v


def seq_num_width(v):
    if v < 0:
        return 1 + len(str(-v))
    return len(str(v))


def seq_fmt(v, width):
    s = str(abs(v))
    if v < 0:
        pad = width - len(s) - 1
        return "-" + ("0" * max(0, pad)) + s
    pad = width - len(s)
    return ("0" * max(0, pad)) + s


def seq_help_scan(args):
    # cli_help(argc, argv, CLI_H_PLAIN): option-looking words up to operand/--.
    for a in args:
        if not a.startswith("-"):
            break
        if a == "--":
            break
        if a == "--help" or a == "-h":
            return True
    return False


def seq_model(args):
    """Independent model of shipped apps/maux/seq.c (LLVM-MOS)."""
    if seq_help_scan(args):
        return 0, b"", SEQ_USAGE
    sep = "\n"
    equal_width = False
    i = 0
    while i < len(args) and args[i].startswith("-") and len(args[i]) > 1:
        a = args[i]
        if a == "--":
            i += 1
            break
        if len(a) >= 2 and "0" <= a[1] <= "9":
            break
        if a == "-w":
            equal_width = True
            i += 1
        elif a == "-s":
            if i + 1 >= len(args):
                return 1, b"", SEQ_MISSING_S
            sep = args[i + 1]
            i += 2
        elif a.startswith("-s"):
            sep = a[2:]
            i += 1
        else:
            return 1, b"", SEQ_USAGE
    pos = args[i:]
    if len(pos) < 1 or len(pos) > 3:
        return 1, b"", SEQ_USAGE
    first, incr, last = 1, 1, 1
    if len(pos) == 1:
        v = parse_long32(pos[0])
        if v is None:
            return 1, b"", SEQ_BADNUM
        last = v
    elif len(pos) == 2:
        v1 = parse_long32(pos[0])
        v2 = parse_long32(pos[1])
        if v1 is None or v2 is None:
            return 1, b"", SEQ_BADNUM
        first, last = v1, v2
    else:
        v1 = parse_long32(pos[0])
        v2 = parse_long32(pos[1])
        v3 = parse_long32(pos[2])
        if v1 is None or v2 is None or v3 is None:
            return 1, b"", SEQ_BADNUM
        first, incr, last = v1, v2, v3
    if incr == 0:
        return 1, b"", SEQ_ZEROINC
    w = 0
    if equal_width:
        endv = first
        if (incr > 0 and first <= last) or (incr < 0 and first >= last):
            steps = abs(last - first) // abs(incr)
            endv = first + steps * incr
        w = max(seq_num_width(first), seq_num_width(endv))
    vals = []
    if (incr > 0 and first <= last) or (incr < 0 and first >= last):
        cur = first
        if incr > 0:
            n = (last - first) // incr
        else:
            n = (first - last) // (-incr)
        vals = [first + k * incr for k in range(n + 1)]
    if not vals:
        return 0, b"", b""
    pieces = []
    for v in vals:
        pieces.append(seq_fmt(v, w) if equal_width else str(v))
    return 0, (sep.join(pieces) + "\n").encode("latin-1"), b""


def tee_model(args, stdin_norm, fail_open=frozenset()):
    """Independent model of shipped third_party maux tee.s (classic asm)."""
    i = 0
    while i < len(args):
        w = args[i]
        if not w.startswith("-") or w == "-":
            break
        if w == "--":
            i += 1
            break
        if w.startswith("--"):
            return 2, b"", TEE_USAGE
        for c in w[1:]:
            if c not in ("a", "i"):
                return 2, b"", TEE_USAGE
        i += 1
    files = args[i:]
    if not files:
        return 2, b"", TEE_USAGE
    if len(files) > 5:
        return 2, b"", TEE_TOOMANY
    err = bytearray()
    rc = 0
    for f in files:
        if f in fail_open:
            err.extend(b"tee: cannot open " + f.encode("latin-1") + b"\n")
            rc = 1
    return rc, stdin_norm, bytes(err)


XARGS_DIGITS = "0123456789"


def parse_dec16(s):
    """Shipped xargs parses -n/-s/-L into a 16-bit accumulator (KNOWN
    DEFECT XARGS-16BIT-WRAP, docs/BACKLOG.md): 65536 wraps to 0; -L 0 is
    rejected as usage, while -n/-s 0 mean one token per invocation."""
    if not s or any(c not in XARGS_DIGITS for c in s):
        return None
    v = 0
    for c in s:
        v = (v * 10 + (ord(c) - 48)) & 0xFFFF
    return v


def parse_xargs_options(args):
    opts = []
    i = 0
    while i < len(args):
        w = args[i]
        if not w.startswith("-") or w == "-":
            break
        if w == "--":
            i += 1
            break
        if w.startswith("--"):
            return None, None
        j = 1
        while j < len(w):
            c = w[j]
            if c not in "InsELrtp0":
                return None, None
            if c in "InsEL":
                if j + 1 < len(w):
                    opts.append((c, w[j + 1:]))
                    j = len(w)
                    break
                if i + 1 >= len(args):
                    return None, None
                opts.append((c, args[i + 1]))
                i += 1
                j = len(w)
                break
            opts.append((c, None))
            j += 1
        i += 1
    return opts, args[i:]


class _TokEOF(Exception):
    pass


class _Unmatched(Exception):
    pass


class XargsTok:
    """Lazy tokenizer mirroring xargs TOKREAD (normalized ASCII input).
    The 255-byte token buffer silently drops the rest of a longer token
    (KNOWN DEFECT XARGS-255-BYTE-TRUNCATION, docs/BACKLOG.md)."""

    def __init__(self, data, zflag):
        self.data = data
        self.pos = 0
        self.zflag = zflag

    def _getb(self):
        if self.pos >= len(self.data):
            return None
        b = self.data[self.pos]
        self.pos += 1
        return b

    def next(self):
        if self.zflag:
            return self._next0()
        return self._nextstd()

    def _next0(self):
        while True:
            buf = bytearray()
            while True:
                b = self._getb()
                if b is None:
                    if buf:
                        return bytes(buf), False
                    raise _TokEOF()
                if b == 0:
                    if buf:
                        return bytes(buf), False
                    break
                if len(buf) < 255:
                    buf.append(b)

    def _nextstd(self):
        while True:
            buf = bytearray()
            inq = 0
            while True:
                b = self._getb()
                if b is None:
                    if inq:
                        raise _Unmatched()
                    if buf:
                        return bytes(buf), False
                    raise _TokEOF()
                if b == 0x5C:  # backslash
                    if inq:
                        if len(buf) < 255:
                            buf.append(0x5C)
                        continue
                    b2 = self._getb()
                    if b2 is None:
                        if buf:
                            return bytes(buf), False
                        raise _TokEOF()
                    if len(buf) < 255:
                        buf.append(b2)
                    continue
                if inq == 2:
                    if b == 0x22:
                        inq = 0
                    elif len(buf) < 255:
                        buf.append(b)
                    continue
                if inq == 1:
                    if b == 0x27:
                        inq = 0
                    elif len(buf) < 255:
                        buf.append(b)
                    continue
                if b == 0x27:
                    inq = 1
                    continue
                if b == 0x22:
                    inq = 2
                    continue
                if b in (0x20, 0x09):
                    if buf:
                        return bytes(buf), False
                    continue
                if b == 0x0A:
                    if not buf:
                        continue
                    return bytes(buf), True
                if len(buf) < 255:
                    buf.append(b)


def xargs_next_line(data, pos, zflag):
    """xargs NEXTLINE + STRIPLEAD over normalized ASCII input. The 255-byte
    line buffer silently drops the rest of a longer -I line (KNOWN DEFECT
    XARGS-255-BYTE-TRUNCATION, docs/BACKLOG.md)."""
    while True:
        raw = bytearray()
        hit_eof = False
        while True:
            if pos >= len(data):
                hit_eof = True
                break
            b = data[pos]
            pos += 1
            if (zflag and b == 0) or (not zflag and b == 0x0A):
                break
            if len(raw) < 255:
                raw.append(b)
        if hit_eof and not raw:
            return None, pos
        nul = raw.find(b"\x00")
        if nul != -1:
            raw = raw[:nul]
        if not zflag:
            k = 0
            while k < len(raw) and raw[k] in (0x20, 0x09):
                k += 1
            line = bytes(raw[k:])
        else:
            line = bytes(raw)
        if not line:
            if hit_eof:
                return None, pos
            continue
        return line, pos


XARGS_EXEC_KIND = {
    "echo": "echo", "/bin/echo": "echo",
    "false": "false", "/bin/false": "false",
    "true": "true", "/bin/true": "true",
    "sh": "sh", "/bin/sh": "sh",
    "xargs": "xargs", "/bin/xargs": "xargs",
}
XARGS_BARE_OK = ("echo", "false", "true", "sh", "xargs")
XARGS_ARG_MAX = 1280
XARGS_MAXSLOTN = 127


def xargs_model(args, input_norm):
    """Independent model of shipped classic-asm xargs*.s."""
    opts, operands = parse_xargs_options(args)
    if opts is None:
        return 1, b"", XARGS_USAGE
    Iflag = False
    replstr = b""
    Nflag = False
    countval = 0
    Sflag = False
    sizeval = 0
    Lflag = False
    lval = 0
    Tflag = False
    Eflag = False
    eofstr = b""
    Pflag = False
    Zflag = False
    for c, arg in opts:
        if c == "I":
            Iflag = True
            replstr = arg.encode("latin-1")
        elif c == "n":
            v = parse_dec16(arg)
            if v is None:
                return 1, b"", XARGS_USAGE
            Nflag = True
            countval = v
        elif c == "s":
            v = parse_dec16(arg)
            if v is None:
                return 1, b"", XARGS_USAGE
            Sflag = True
            sizeval = v
        elif c == "t":
            Tflag = True
        elif c == "r":
            pass
        elif c == "E":
            Eflag = True
            eofstr = arg.encode("latin-1")
        elif c == "L":
            v = parse_dec16(arg)
            if v is None or v == 0:
                return 1, b"", XARGS_USAGE
            Lflag = True
            lval = v
        elif c == "p":
            Pflag = True
        elif c == "0":
            Zflag = True
    if not operands:
        origword = "echo"
        fixed = []
    else:
        origword = operands[0]
        fixed = operands[1:]
    fixedcnt = len(fixed)
    if fixedcnt >= 32:
        return 1, b"", XARGS_USAGE
    if origword.startswith("/"):
        respath = origword
    elif origword in XARGS_BARE_OK:
        respath = "/bin/" + origword
    else:
        return 127, b"", (b"xargs: " + origword.encode("latin-1") +
                          b": No such file or directory\n")
    orig_b = origword.encode("latin-1")
    fixed_b = [f.encode("latin-1") for f in fixed]
    out = bytearray()
    err = bytearray()
    finalcode = 0

    def subst(word, line):
        if not replstr:
            return word
        return word.replace(replstr, line)

    def invoke(argv_words):
        nonlocal finalcode
        if Pflag:
            err.extend(b" ".join(argv_words) + b"?...")
            return None
        if Tflag:
            err.extend(b" ".join(argv_words) + b"\n")
        kind = XARGS_EXEC_KIND.get(origword)
        if kind is None:
            err.extend(XARGS_CANTINVOKE)
            return 126
        status = 0
        if kind == "echo":
            out.extend(b" ".join(argv_words[1:]) + b"\n")
        elif kind == "false":
            status = 1
        elif kind == "true":
            status = 0
        elif kind == "sh":
            script = None
            for k in range(1, len(argv_words) - 1):
                if argv_words[k] == b"-c":
                    script = argv_words[k + 1].decode("latin-1")
                    break
            if script is None:
                raise RuntimeError("model sh invocation without -c")
            m = re.fullmatch(r"exit ([0-9]+)", script)
            m2 = re.fullmatch(r"echo z; exit ([0-9]+)", script)
            if m:
                status = int(m.group(1))
            elif m2:
                out.extend(b"z\n")
                status = int(m2.group(1))
            else:
                raise RuntimeError("model unhandled sh script %r" % script)
        elif kind == "xargs":
            child_args = [w.decode("latin-1") for w in argv_words[1:]]
            crc, cout, cerr = xargs_model(child_args, b"")
            out.extend(cout)
            err.extend(cerr)
            if crc == 0:
                status = 0
            elif crc >= 128:
                status = crc
            else:
                status = 1
        if status == 0:
            return None
        if status >= 128:
            err.extend(XARGS_ABORT)
            return 124
        finalcode = 123
        return None

    if Iflag:
        pos = 0
        while True:
            line, pos = xargs_next_line(input_norm, pos, Zflag)
            if line is None:
                break
            argv = [subst(orig_b, line)] + [subst(f, line) for f in fixed_b]
            rc = invoke(argv)
            if rc is not None:
                return rc, bytes(out), bytes(err)
        return finalcode, bytes(out), bytes(err)

    fixedbytes = len(orig_b) + 1 + sum(len(f) + 1 for f in fixed_b)
    if fixedbytes > XARGS_ARG_MAX or fixedcnt + 1 >= XARGS_MAXSLOTN:
        return 1, b"", XARGS_TOOLONG
    rembytes = XARGS_ARG_MAX - fixedbytes
    remslots = XARGS_MAXSLOTN - fixedcnt - 1
    effsize = min(sizeval, rembytes) if Sflag else rembytes
    effcnt = min(countval, remslots) if Nflag else remslots

    toks = XargsTok(input_norm, Zflag)
    pending = None
    at_eof = False

    def fillpend():
        nonlocal pending, at_eof
        if at_eof:
            return False
        if pending is not None:
            return True
        try:
            tok, eol = toks.next()
        except _TokEOF:
            return False
        if Eflag and tok == eofstr:
            at_eof = True
            return False
        pending = (tok, eol)
        return True

    while True:
        batch = []
        bb_bytes = 0
        bb_lines = 0
        try:
            while True:
                if not fillpend():
                    break
                tok, eol = pending
                need = len(tok) + 1
                if batch:
                    if len(batch) >= effcnt:
                        break
                    if bb_bytes + need > effsize:
                        break
                pending = None
                batch.append(tok)
                bb_bytes += need
                if Lflag and eol:
                    bb_lines += 1
                    if bb_lines >= lval:
                        break
        except _Unmatched:
            err.extend(XARGS_UNMATCHED)
            return 1, bytes(out), bytes(err)
        if not batch:
            break
        argv = [orig_b] + fixed_b + batch
        rc = invoke(argv)
        if rc is not None:
            return rc, bytes(out), bytes(err)
    return finalcode, bytes(out), bytes(err)


def self_check_models():
    checks = [
        (seq_model(["5"]), (0, b"1\n2\n3\n4\n5\n", b"")),
        (seq_model(["0"]), (0, b"", b"")),
        (seq_model(["-w", "-5", "5"]),
         (0, b"-5\n-4\n-3\n-2\n-1\n00\n01\n02\n03\n04\n05\n", b"")),
        (seq_model(["-s", "-w", "1", "3"]), (0, b"1-w2-w3\n", b"")),
        (seq_model(["1", "0", "5"]), (1, b"", SEQ_ZEROINC)),
        (seq_model(["--", "-h"]), (1, b"", SEQ_BADNUM)),
        (seq_model(["-", "-h"]), (0, b"", SEQ_USAGE)),
        (tee_model(["out"], b"hi\n"), (0, b"hi\n", b"")),
        (tee_model([], b"hi\n"), (2, b"", TEE_USAGE)),
        (xargs_model(["-n", "2", "echo"], b"1\n2\n3\n4\n5\n"),
         (0, b"1 2\n3 4\n5\n", b"")),
        (xargs_model(["-s", "5", "echo"], b"1\n2\n3\n4\n5\n"),
         (0, b"1 2\n3 4\n5\n", b"")),
        (xargs_model(["-n", "0", "echo"], b"1\n2\n"),
         (0, b"1\n2\n", b"")),
        (xargs_model(["-L", "1", "echo"], b"one   \ntwo\nthree\n"),
         (0, b"one two\nthree\n", b"")),
        (xargs_model(["-I", "X", "echo", "X"], b"one two\n\nthree\n"),
         (0, b"one two\nthree\n", b"")),
        (xargs_model(["-E", "STOP", "echo"], b"one\nSTOP\ntwo\n"),
         (0, b"one\n", b"")),
        (xargs_model(["-0", "echo"], b"one\x00two three\x00\x00four\x00"),
         (0, b"one two three four\n", b"")),
        (xargs_model(["-p", "echo"], b"A B C\n"),
         (0, b"", b"echo A B C?...")),
        (xargs_model(["-n", "1", "echo"], b"a\n'unterminated\n"),
         (1, b"", XARGS_UNMATCHED)),
        (xargs_model(["echo"], b"A" * 300 + b"\n"),
         (0, b"A" * 255 + b"\n", b"")),
        (xargs_model(["-t", "-n", "1", "sh", "-c", "exit 200"], b"1\n2\n"),
         (124, b"", b"sh -c exit 200 1\n" + XARGS_ABORT)),
    ]
    for got, want in checks:
        if got != want:
            fail("self-check mismatch: got=%r want=%r" % (got, want))


# --------------------------------------------------------------- fixtures --
def _nul_join(parts):
    return b"\x00".join(maux_text(p) for p in parts) + b"\x00"


FIXTURES = {
    # xargs inputs (maux text: high-bit + CR, normal files on this card)
    "x_hi.txt": maux_text("A B C\n"),
    "x_empty.txt": b"",
    "x_spaces.txt": maux_text("   \t  \n\n"),
    "x_nums.txt": maux_text("1\n2\n3\n4\n5\n"),
    "x_big.txt": maux_text(" ".join("item%02d" % i for i in range(1, 21)) + "\n"),
    "x_lines.txt": maux_text("one two\nthree four\nfive\n\nsix\n"),
    "x_lines_trail.txt": maux_text("one   \ntwo\nthree\n"),
    "x_stop.txt": maux_text("one\nSTOP\ntwo\n"),
    "x_stop_mid.txt": maux_text("a b STOP c d\n"),
    "x_quotes.txt": maux_text("a 'b c' \"d e\" f\\ g\n"),
    "x_adjacent.txt": maux_text("'a b'c d\"e f\"g h\\ i\n"),
    "x_quotes_bs.txt": maux_text("'a\\b' \"c\\d\" e\\ f\n"),
    "x_unmatched_dq.txt": maux_text('a "unterminated\n'),
    "x_mixed_unmatched.txt": maux_text("a\n'unterminated\n"),
    "x_mixed_unmatched_dq.txt": maux_text('a\n"unterminated\n'),
    "x_emptyquote.txt": maux_text("'' \"\" a\n"),
    "x_bs_eof.txt": maux_text("ab\\"),
    "x_backslash_nl.txt": maux_text("a\\\nb c\n"),
    "x_long.txt": maux_text("A" * 300 + "\n"),
    "x_long_I.txt": maux_text("A" * 300 + "\n"),
    "x_nul.txt": _nul_join(["one", "two three", "", "four"]),
    "x_nul_stop.txt": _nul_join(["a", "STOP", "b"]),
    "x_nul_special.txt": _nul_join(["a 'b c' \"d e\" f\\ g", "x y", "", "z"]),
    "x_nul_lead.txt": _nul_join(["  hi", "  there"]),
    "x_nul_no_trail.txt": maux_text("a") + b"\x00" + maux_text("b"),
    "x_nul_empty.txt": b"",
    "x_blank.txt": maux_text("   lead\ntrailing   \n\n  \nlast\n"),
    "x_fixed13.txt": maux_text(" ".join("b%d" % i for i in range(19, 32)) + "\n"),
    "x_fixed14.txt": maux_text(" ".join("b%d" % i for i in range(19, 33)) + "\n"),
    # tee inputs/initial files
    "t_quotes.txt": maux_text("a 'b c' \"d e\"\n"),
    "t_payload.bin": maux_text("AB\n") + b"\x00" + maux_text("CD\n"),
    "t_app.txt": maux_text("old\n"),
    "t_app2.txt": maux_text("old\n"),
    "t_app3.txt": maux_text("old\n"),
    "t_app4.txt": maux_text("old\n"),
    "t_app_multi.txt": maux_text("old1\nold2\n"),
    "t_trunc.txt": maux_text("old1\nold2\nold3\n"),
    "t_ro.txt": maux_text("locked\n"),
}
FIXTURE_MODES = {"t_ro.txt": 0o444}


# --------------------------------------------------------------- cases -----
@dataclass
class Case:
    cid: str
    tool: str
    cmd: str
    rc: int
    out: Optional[bytes]
    err: bytes
    note: str
    group: str = ""


CASES = []
_SEEN = set()


def register(cid, tool, cmd, rc, out, err, note, group=""):
    if cid in _SEEN:
        fail("duplicate case id %s" % cid)
    _SEEN.add(cid)
    CASES.append(Case(cid, tool, cmd, rc, out, err, note, group))


def reg_seq(cid, args, note, cmd=None):
    rc, out, err = seq_model(args)
    if cmd is None:
        cmd = cmd_join("seq", args)
    register(cid, "seq", cmd, rc, out, err, note)


def reg_static(cid, tool, cmd, rc, out, err, note, group=""):
    register(cid, tool, cmd, rc, out, err, note, group=group)


def tee_args_str(args):
    return (" " + " ".join(sh_quote(a) for a in args)) if args else ""


def reg_tee_echo(cid, args, note, payload="hi", fail_open=frozenset(),
                 cmd_extra="", group=""):
    stdin_norm = (payload + "\n").encode("latin-1")
    rc, out, err = tee_model(args, stdin_norm, fail_open)
    cmd = "echo " + sh_quote(payload) + " | tee" + tee_args_str(args) + cmd_extra
    register(cid, "tee", cmd, rc, out, err, note, group=group)


def reg_tee_input(cid, args, note, fixture, cmd=None,
                  fail_open=frozenset(), group=""):
    stdin_norm = guest_norm(FIXTURES[fixture])
    rc, out, err = tee_model(args, stdin_norm, fail_open)
    if cmd is None:
        cmd = "tee" + tee_args_str(args) + " < /root/a3114/" + fixture
    register(cid, "tee", cmd, rc, out, err, note, group=group)


def reg_tee_cmd(cid, args, note, stdin_norm, cmd, fail_open=frozenset(),
                group=""):
    rc, out, err = tee_model(args, stdin_norm, fail_open)
    register(cid, "tee", cmd, rc, out, err, note, group=group)


def reg_xargs(cid, args, note, fixture=None, input_norm=None, cmd=None,
              group=""):
    if input_norm is None:
        input_norm = guest_norm(FIXTURES[fixture])
    rc, out, err = xargs_model(args, input_norm)
    if cmd is None:
        cmd = "xargs" + ((" " + " ".join(sh_quote(a) for a in args))
                         if args else "") + " < /root/a3114/" + fixture
    register(cid, "xargs", cmd, rc, out, err, note, group=group)


def reg_xargs_pipe(cid, args, note, input_norm, cmd):
    rc, out, err = xargs_model(args, input_norm)
    register(cid, "xargs", cmd, rc, out, err, note)


def build_cases():
    # ------------------------------------------------------------- seq ----
    reg_seq("sq01", ["5"], "single LAST -> 1..5")
    reg_seq("sq02", ["1", "5"], "two operands FIRST LAST")
    reg_seq("sq03", ["1", "2", "9"], "three operands FIRST INCR LAST")
    reg_seq("sq04", ["5", "-2", "-7"], "negative increment descending")
    reg_seq("sq05", ["3", "-1", "-3"], "descending across zero")
    reg_seq("sq06", ["1", "3", "10"], "step 3 hits LAST exactly")
    reg_seq("sq07", ["1", "4", "10"], "step 4 stops before LAST")
    reg_seq("sq08", ["10", "-3", "1"], "negative step stops at 1")
    reg_seq("sq09", ["-3", "3"], "negative FIRST breaks option scan")
    reg_seq("sq10", ["--", "-3", "-1"], "-- ends options then negative operands")
    reg_seq("sq11", ["-w", "1", "10"], "-w pads to end width 2")
    reg_seq("sq12", ["-w", "-5", "5"], "-w sign/zero zero-padding -5..5")
    reg_seq("sq13", ["-w", "-12", "1", "-3"], "-w descending negative width 2")
    reg_seq("sq14", ["-w", "1", "10", "99"], "-w width uses last reachable value")
    reg_seq("sq15", ["-w", "99", "-2", "1"], "-w descending 99..1 width 2")
    reg_seq("sq16", ["-w", "5", "-2", "-3"], "-w descending 5..-3 mixed sign")
    reg_seq("sq17", ["-w", "1", "1"], "-w single value width 1")
    reg_seq("sq18", ["-w", "10", "10"], "-w single value width 2")
    reg_seq("sq19", ["-w", "0", "0"], "-w zero value")
    reg_seq("sq20", ["-w", "1", "3", "3"], "-w range yields only 1")
    reg_seq("sq21", ["-s", ",", "1", "5"], "-s comma separated output")
    reg_seq("sq22", ["-s,", "1", "5"], "-s, attached argument")
    reg_seq("sq23", ["-s", "-w", "1", "3"], "-s consumes -w as separator")
    reg_seq("sq24", ["-w", "-s", ",", "1", "3"], "-w then comma separator")
    reg_seq("sq25", ["-s", ";", "1", "3"], "-s semicolon separator")
    reg_seq("sq26", ["-s", "", "1", "3"], "-s empty separator concatenates")
    reg_seq("sq27", ["-s", "", "1"], "-s empty single value")
    reg_seq("sq28", ["-sx", "1", "3"], "-sx attached x separator")
    reg_seq("sq29", ["-s", ",", "1"], "-s comma single LAST")
    reg_seq("sq30", ["-s", ",", "5", "2"], "-s empty range rc 0")
    reg_seq("sq31", ["0"], "seq 0 has default first 1 > 0 -> empty rc 0")
    reg_seq("sq32", ["5", "2"], "positive step empty range rc 0")
    reg_seq("sq33", ["1", "-1", "3"], "negative step empty range rc 0")
    reg_seq("sq34", ["-0"], "-0 is negative-zero operand, not option -> empty")
    reg_seq("sq35", ["+5"], "leading plus accepted by strtol")
    reg_seq("sq36", ["65530", "65540"], "range above 16-bit boundary")
    reg_seq("sq37", ["-65540", "-65530"], "negative range above 16-bit boundary")
    reg_seq("sq38", ["2147483648"], "long overflow -> invalid integer rc 1")
    reg_seq("sq39", ["-2147483649"], "negative long overflow -> invalid integer")
    reg_seq("sq40", ["abc"], "non-numeric -> invalid integer rc 1")
    reg_seq("sq41", ["1", "abc"], "bad LAST after FIRST -> invalid integer")
    reg_seq("sq42", ["1", "0", "5"], "zero increment diagnostic rc 1")
    reg_seq("sq43", ["-h"], "-h help -> usage rc 0 stderr")
    reg_seq("sq44", ["--help"], "--help help -> usage rc 0 stderr")
    reg_seq("sq45", ["-h", "5"], "help scan wins before operand")
    reg_seq("sq46", ["-w", "-h", "5"], "help scan sees -h after -w")
    reg_seq("sq47", ["-s", "-h", "5"], "help scan sees -h as -s's apparent arg")
    reg_seq("sq48", ["-", "-h"], "help scan continues past lone '-'")
    reg_seq("sq49", ["--", "-h"], "-- stops help scan; -h operand invalid")
    reg_seq("sq50", ["-x", "5"], "unknown option -> usage rc 1")
    reg_seq("sq51", ["-ws,", "1", "3"], "clustered -ws, not accepted -> usage")
    reg_seq("sq52", [], "no operands -> usage rc 1")
    reg_seq("sq53", ["-s"], "-s missing argument -> specific diagnostic rc 1")
    reg_seq("sq54", ["-w", "1", "3", "-s", ","],
            "options after operand are operands -> npos 4 usage")
    reg_seq("sq55", ["--"], "-- with no operands -> usage rc 1")
    reg_seq("sq56", ["-", "3"], "- parses as invalid integer")
    reg_seq("sq57", ["5", "-h"], "-h after operand parses as invalid integer")
    reg_seq("sq58", ["1", "2", "3", "4"], "too many operands -> usage rc 1")
    reg_seq("sq59", ["1", "2", "abc"], "invalid LAST in 3-operand form")
    reg_seq("sq60", ["1.5"], "decimal literal -> invalid integer")
    reg_seq("sq61", ["99999999999999999999"], "huge integer overflow -> invalid")
    reg_seq("sq62", ["1", "3", "3"], "step 3 range yields only 1")
    reg_seq("sq63", ["1", "3"],
            "seq | cat pipeline (output-only; rc/stderr from trailing cat)",
            cmd="seq 1 3 | cat")
    reg_seq("sq64", ["1", "4"],
            "seq redirection to file then cat "
            "(output-only; rc/stderr from trailing cat)",
            cmd="seq 1 4 > /root/a3114/seq_out.txt; cat /root/a3114/seq_out.txt")
    reg_static("sq65", "seq", "seq 1 100 | wc -l", 0, b"100\n", b"",
               "seq 1 100 piped to wc -l bounded output "
               "(output-only; rc/stderr from trailing wc)")
    reg_static("sq66", "seq", "seq 1 1000 | wc -l", 0, b"1000\n", b"",
               "seq 1 1000 piped to wc -l bounded output "
               "(output-only; rc/stderr from trailing wc)")
    reg_static("sq67", "seq", "seq 5 2 | wc -l", 0, b"0\n", b"",
               "empty descending seq piped to wc -l "
               "(output-only; rc/stderr from trailing wc)")
    reg_static("sq68", "seq", "seq 1 5 | wc -l", 0, b"5\n", b"",
               "seq 1 5 piped to wc -l "
               "(output-only; rc/stderr from trailing wc)")

    # ------------------------------------------------------------- tee ----
    reg_tee_echo("te01", ["/root/a3114/out_basic.txt"],
                 "echo hi | tee file copies to stdout rc 0")
    reg_static("te02", "tee", "cat /root/a3114/out_basic.txt", 0, b"hi\n",
               b"", "tee destination file contains hi")
    reg_tee_input("te03", ["/root/a3114/out_in.txt"],
                  "tee input redirection copies maux text from file",
                  "t_quotes.txt")
    reg_static("te04", "tee", "cat /root/a3114/out_in.txt", 0,
               guest_norm(FIXTURES["t_quotes.txt"]), b"",
               "tee input-redirection destination matches source")
    reg_tee_echo("te05", ["--", "/root/a3114/out_dd.txt"],
                 "-- ends options, destination out_dd.txt")
    reg_static("te06", "tee", "cat /root/a3114/out_dd.txt", 0, b"hi\n",
               b"", "tee -- destination contains hi")
    reg_tee_echo("te07", ["/root/a3114/out_m1.txt", "/root/a3114/out_m2.txt"],
                 "tee two destinations copies to stdout", payload="X")
    reg_static("te08", "tee",
               "cat /root/a3114/out_m1.txt /root/a3114/out_m2.txt", 0,
               b"X\nX\n", b"", "tee two destinations both contain X")
    reg_tee_echo("te09", ["/root/a3114/out_f1.txt", "/root/a3114/out_f2.txt",
                          "/root/a3114/out_f3.txt", "/root/a3114/out_f4.txt",
                          "/root/a3114/out_f5.txt"],
                 "tee five destinations accepted at file cap")
    reg_static("te10", "tee",
               "cat /root/a3114/out_f1.txt /root/a3114/out_f2.txt "
               "/root/a3114/out_f3.txt /root/a3114/out_f4.txt "
               "/root/a3114/out_f5.txt", 0, b"hi\n" * 5, b"",
               "tee five destinations all receive hi")
    reg_tee_echo("te11", ["/root/a3114/out_x1.txt", "/root/a3114/out_x2.txt",
                          "/root/a3114/out_x3.txt", "/root/a3114/out_x4.txt",
                          "/root/a3114/out_x5.txt", "/root/a3114/out_x6.txt"],
                 "tee six destinations -> too many files rc 2")
    reg_tee_echo("te12", [], "tee with no file operand -> usage rc 2")
    reg_tee_echo("te13", ["-x", "/root/a3114/out_badopt.txt"],
                 "tee unknown -x -> usage rc 2")
    reg_tee_echo("te14", ["-h", "/root/a3114/out_badopt2.txt"],
                 "tee -h is unknown option (no cli_help) -> usage rc 2")
    reg_tee_echo("te15", ["--help", "/root/a3114/out_badopt3.txt"],
                 "tee --help parsed as unknown dash option -> usage rc 2")
    reg_tee_echo("te16", ["-iax", "/root/a3114/out_badopt4.txt"],
                 "tee unknown cluster -iax -> usage rc 2")
    reg_tee_echo("te17", ["/root/a3114/t_trunc.txt"],
                 "tee default truncates pre-existing longer file")
    reg_static("te18", "tee", "cat /root/a3114/t_trunc.txt", 0, b"hi\n",
               b"", "tee truncated destination has only hi")
    reg_static("te19", "tee", "wc -c < /root/a3114/t_trunc.txt", 0, b"3\n",
               b"", "tee truncated destination is exactly 3 bytes (hi+CR)")
    reg_tee_echo("te20", ["-a", "/root/a3114/t_app_multi.txt"],
                 "tee -a appends to pre-existing file")
    reg_static("te21", "tee", "cat /root/a3114/t_app_multi.txt", 0,
               b"old1\nold2\nhi\n", b"", "tee -a preserved old lines then hi")
    reg_tee_echo("te22", ["-a", "/root/a3114/out_newapp.txt"],
                 "tee -a creates nonexistent fresh file", payload="one")
    reg_tee_echo("te23", ["-a", "/root/a3114/out_newapp.txt"],
                 "tee -a second append to fresh file", payload="two")
    reg_static("te24", "tee", "cat /root/a3114/out_newapp.txt", 0,
               b"one\ntwo\n", b"", "tee -a fresh file accumulated one,two")
    reg_tee_echo("te25", ["-ai", "/root/a3114/t_app2.txt"],
                 "tee -ai combined append+ignore")
    reg_static("te26", "tee", "cat /root/a3114/t_app2.txt", 0,
               b"old\nhi\n", b"", "tee -ai appended hi preserving old")
    reg_tee_echo("te27", ["-ia", "/root/a3114/t_app3.txt"],
                 "tee -ia combined ignore+append")
    reg_static("te28", "tee", "cat /root/a3114/t_app3.txt", 0,
               b"old\nhi\n", b"", "tee -ia appended hi preserving old")
    reg_tee_echo("te29", ["-a", "-a", "/root/a3114/t_app4.txt"],
                 "tee repeated -a accepted")
    reg_static("te30", "tee", "cat /root/a3114/t_app4.txt", 0,
               b"old\nhi\n", b"", "tee repeated -a appended hi")
    reg_tee_echo("te31", ["-i", "/root/a3114/out_ti.txt"],
                 "tee -i accepted and copies")
    reg_static("te32", "tee", "cat /root/a3114/out_ti.txt", 0, b"hi\n",
               b"", "tee -i destination contains hi")
    reg_tee_echo("te33", ["-ii", "/root/a3114/out_tii.txt"],
                 "tee repeated -ii accepted and copies")
    reg_static("te34", "tee", "cat /root/a3114/out_tii.txt", 0, b"hi\n",
               b"", "tee -ii destination contains hi")
    reg_tee_echo("te35", ["-a", "/root/a3114/out_a1.txt",
                          "/root/a3114/out_a2.txt"],
                 "tee -a with two fresh destinations")
    reg_static("te36", "tee", "cat /root/a3114/out_a1.txt "
               "/root/a3114/out_a2.txt", 0, b"hi\nhi\n", b"",
               "tee -a two destinations both receive hi")
    bad_single = "/root/a3114/nodir/bad"
    reg_tee_echo("te37", [bad_single],
                 "tee missing-parent open failure still copies stdout rc 1",
                 fail_open={bad_single})
    bad1 = "/root/a3114/nodir/bad1"
    bad2 = "/root/a3114/nodir/bad2"
    reg_tee_echo("te38", [bad1, "/root/a3114/out_good1.txt",
                          bad2, "/root/a3114/out_good2.txt"],
                 "tee two open failures diagnosed in order, good files kept",
                 fail_open={bad1, bad2})
    reg_static("te39", "tee", "cat /root/a3114/out_good1.txt", 0, b"hi\n",
               b"", "tee good destination 1 written despite open errors")
    reg_static("te40", "tee", "cat /root/a3114/out_good2.txt", 0, b"hi\n",
               b"", "tee good destination 2 written despite open errors")
    reg_tee_echo("te41", ["/root/a3114"],
                 "tee directory destination open failure rc 1",
                 fail_open={"/root/a3114"})
    reg_tee_echo("te42", ["/root/a3114/t_ro.txt"],
                 "tee mode-0444 destination open failure rc 1",
                 fail_open={"/root/a3114/t_ro.txt"})
    reg_static("te43", "tee", "cat /root/a3114/t_ro.txt", 0, b"locked\n",
               b"", "tee failed open left read-only file unchanged")
    reg_tee_input("te44", ["/root/a3114/out_copy.bin"],
                  "tee copies binary/NUL payload byte-for-byte",
                  "t_payload.bin")
    reg_static("te45", "tee",
               "cmp /root/a3114/t_payload.bin /root/a3114/out_copy.bin; echo G=$?",
               0, b"G=0\n", b"", "cmp confirms tee binary copy is byte-identical "
               "(output-only; rc/stderr from trailing echo)")
    reg_static("te46", "tee", "cat /root/a3114/out_copy.bin", 0,
               guest_norm(FIXTURES["t_payload.bin"]), b"",
               "tee binary destination reads back with NUL/CR lines")
    reg_tee_cmd("te47", ["/root/a3114/out_empty.txt"],
                "tee empty stdin creates empty destination rc 0",
                b"", "true | tee /root/a3114/out_empty.txt")
    reg_static("te48", "tee", "wc -c < /root/a3114/out_empty.txt", 0,
               b"0\n", b"", "tee empty destination is 0 bytes")
    reg_tee_echo("te49", ["/root/a3114/out_pipe.txt"],
                 "tee in pipeline with cat forwards stdout "
                 "(output-only; rc/stderr from trailing cat)",
                 cmd_extra=" | cat")
    reg_static("te50", "tee", "cat /root/a3114/out_pipe.txt", 0, b"hi\n",
               b"", "tee destination written in pipeline chain")
    reg_tee_cmd("te51", ["/root/a3114/out_redir.txt"],
                "tee stdout redirected to a second file "
                "(output-only; rc/stderr from trailing cat)",
                b"hi\n",
                "echo hi | tee /root/a3114/out_redir.txt > "
                "/root/a3114/out_redir2.txt; cat /root/a3114/out_redir2.txt")
    reg_static("te52", "tee", "cat /root/a3114/out_redir.txt", 0, b"hi\n",
               b"", "tee named destination also written while stdout redirected")
    reg_tee_cmd("te53", ["/root/a3114/out_seq.txt"],
                "seq piped into tee copies three lines",
                b"1\n2\n3\n", "seq 1 3 | tee /root/a3114/out_seq.txt")
    reg_static("te54", "tee", "cat /root/a3114/out_seq.txt", 0,
               b"1\n2\n3\n", b"", "tee seq destination matches three lines")

    # ----------------------------------------------------------- xargs ----
    reg_xargs("xa01", [], "default utility echo tokenizes hi", "x_hi.txt")
    reg_xargs("xa02", ["echo"], "explicit echo tokenizes hi", "x_hi.txt")
    reg_xargs("xa03", ["-n", "2"], "default echo with -n 2 batches pairs",
              "x_nums.txt")
    reg_xargs("xa04", ["-n", "2", "echo"], "-n 2 explicit echo pairs",
              "x_nums.txt")
    reg_xargs("xa05", ["-n1", "echo"], "-n1 attached batches singletons",
              "x_nums.txt")
    reg_xargs("xa06", ["-n", "0", "echo"], "-n 0 yields one token per batch",
              "x_nums.txt")
    reg_xargs("xa07", ["-n", "65535", "echo"], "-n 65535 clamps to pointer cap",
              "x_nums.txt")
    # KNOWN DEFECT (XARGS-16BIT-WRAP, docs/BACKLOG.md): POSIX -n 65536 must
    # not wrap to 0; shipped xargs treats 0 as one token per invocation.
    reg_xargs("xa08", ["-n", "65536", "echo"],
              "KNOWN DEFECT (XARGS-16BIT-WRAP, docs/BACKLOG.md): "
              "-n 65536 wraps 16-bit to 0 (one token/batch)",
              "x_nums.txt")
    reg_xargs("xa09", ["-n", "125", "echo"], "-n 125 accepts all five tokens",
              "x_nums.txt")
    reg_xargs("xa10", ["-n", "3", "-s", "5", "echo"],
              "-n 3 -s 5: size bound prevents third token", "x_nums.txt")
    reg_xargs("xa11", ["-n", "1", "-s", "20", "echo"],
              "-n 1 -s 20: count bound wins", "x_nums.txt")
    reg_xargs("xa12", ["-n", "2", "echo", "prefix"],
              "fixed arg prefix before stdin batches", "x_nums.txt")
    reg_xargs("xa13", ["-n", "2", "echo", "prefix", "suffix"],
              "two fixed args before stdin batches", "x_nums.txt")
    reg_xargs("xa14", ["echo", "foo", "bar"],
              "fixed args foo bar appended with hi tokens", "x_hi.txt")
    reg_xargs("xa15", ["echo", "-x"],
              "options stop at utility: -x is a fixed arg", "x_hi.txt")
    reg_xargs("xa16", ["--", "echo"], "-- ends options before echo", "x_hi.txt")
    reg_xargs("xa17", ["-r", "echo"], "-r accepted no-op on input",
              "x_hi.txt")
    reg_xargs("xa18", ["-rn", "2", "echo"], "clustered -rn then separated 2",
              "x_nums.txt")
    reg_xargs("xa19", ["-rt", "echo"], "clustered -rt traces invocation",
              "x_hi.txt")
    reg_xargs("xa20", ["-0r", "echo"], "clustered -0r NUL items", "x_nul.txt")
    reg_xargs("xa21", ["-r", "echo"], "-r empty input runs nothing rc 0",
              "x_empty.txt")
    reg_xargs("xa22", ["echo"], "empty input runs nothing rc 0", "x_empty.txt")
    reg_xargs("xa23", ["-n", "2", "echo"], "whitespace-only input runs nothing",
              "x_spaces.txt")
    reg_xargs("xa24", ["-I", "X", "echo", "X"],
              "-I whitespace-only input runs nothing", "x_spaces.txt")
    reg_xargs("xa25", ["-n", "1", "true"], "-n 1 true utility rc 0 no output",
              "x_nums.txt")
    reg_xargs("xa26", ["-n", "2", "true"], "-n 2 true utility rc 0 no output",
              "x_nums.txt")
    reg_xargs("xa27", ["echo"], "single/double quotes split and strip",
              "x_quotes.txt")
    reg_xargs("xa28", ["echo"], "adjacent quote/unquoted segments concatenate",
              "x_adjacent.txt")
    reg_xargs("xa29", ["echo"], "backslash literal inside quotes, escapes space",
              "x_quotes_bs.txt")
    reg_xargs("xa30", ["echo"], "empty quoted tokens dropped", "x_emptyquote.txt")
    reg_xargs("xa31", ["echo"], "backslash at EOF ends pending token",
              "x_bs_eof.txt")
    reg_xargs("xa32", ["echo"], "unquoted backslash escapes newline into token",
              "x_backslash_nl.txt")
    reg_xargs("xa33", ["echo"], "unterminated double quote -> unmatched rc 1",
              "x_unmatched_dq.txt")
    reg_xargs("xa34", ["echo"], "unmatched quote after token fails before run",
              "x_mixed_unmatched.txt")
    reg_xargs("xa35", ["-n", "1", "echo"],
              "-n 1 lookahead sees unmatched quote before first invoke",
              "x_mixed_unmatched.txt")
    reg_xargs("xa36", ["echo"], "unmatched double quote after newline rc 1",
              "x_mixed_unmatched_dq.txt")
    # KNOWN DEFECT (XARGS-255-BYTE-TRUNCATION, docs/BACKLOG.md): silent
    # truncation/data loss of a 300-byte token to 255 bytes with rc 0.
    reg_xargs("xa37", ["echo"],
              "KNOWN DEFECT (XARGS-255-BYTE-TRUNCATION, docs/BACKLOG.md): "
              "300-byte token silently truncates at 255 bytes rc 0",
              "x_long.txt")
    reg_xargs("xa38", ["-s", "5", "echo"],
              "oversized single -s token still runs alone",
              "x_long.txt")
    # KNOWN DEFECT (XARGS-255-BYTE-TRUNCATION, docs/BACKLOG.md): silent
    # truncation/data loss of a 300-byte -I line to 255 bytes with rc 0.
    reg_xargs("xa39", ["-I", "X", "echo", "X"],
              "KNOWN DEFECT (XARGS-255-BYTE-TRUNCATION, docs/BACKLOG.md): "
              "-I line silently truncates 300-byte input line at 255",
              "x_long_I.txt")
    reg_xargs("xa40", ["-I", "X", "echo", "X"],
              "-I does not split or strip quotes, keeps line",
              "x_emptyquote.txt")
    reg_xargs("xa41", ["-I", "X", "echo", "X"],
              "-I keeps quotes/backslashes literally", "x_quotes.txt")
    reg_xargs("xa42", ["echo"], "blank text strips leading/trailing delimiters",
              "x_blank.txt")
    reg_xargs("xa43", ["-I", "X", "echo", "X"],
              "-I strips leading blanks, preserves trailing blanks",
              "x_blank.txt")
    reg_xargs("xa44", ["-I", "X", "echo", "X"],
              "-I preserves trailing spaces in line", "x_lines_trail.txt")
    reg_xargs("xa45", ["-L", "1", "echo"], "-L 1 line per invocation",
              "x_lines.txt")
    reg_xargs("xa46", ["-L", "2", "echo"], "-L 2 lines per invocation",
              "x_lines.txt")
    reg_xargs("xa47", ["-L", "3", "echo"], "-L 3 lines per invocation",
              "x_lines.txt")
    reg_xargs("xa48", ["-L", "1", "echo"],
              "-L 1 trailing-space line quirk groups two tokens",
              "x_lines_trail.txt")
    reg_xargs("xa49", ["-L", "2", "echo"],
              "-L 2 trailing-space line quirk groups all three tokens",
              "x_lines_trail.txt")
    reg_xargs("xa50", ["-n", "2", "-L", "2", "echo"],
              "-n 2 -L 2 count bound wins after first line", "x_lines.txt")
    reg_xargs("xa51", ["-n", "3", "-L", "1", "echo"],
              "-n 3 -L 1 line bound wins", "x_lines.txt")
    reg_xargs("xa52", ["-L", "65535", "echo"], "-L 65535 accepts all lines",
              "x_nums.txt")
    # KNOWN DEFECT (XARGS-16BIT-WRAP, docs/BACKLOG.md): POSIX -L 65536 is a
    # valid line count; shipped 16-bit wrap to 0 is rejected as usage rc 1.
    reg_xargs("xa53", ["-L", "65536", "echo"],
              "KNOWN DEFECT (XARGS-16BIT-WRAP, docs/BACKLOG.md): "
              "-L 65536 wraps 0 -> usage rc 1",
              "x_nums.txt")
    reg_xargs("xa54", ["-L", "2", "-t", "echo"], "-L 2 with trace",
              "x_lines.txt")
    reg_xargs("xa55", ["-I", "X", "echo", "pre", "X", "post"],
              "-I substitutes every occurrence in fixed arg", "x_lines.txt")
    reg_xargs("xa56", ["-I", "X", "echo", "X-X"],
              "-I substitutes multiple occurrences in one word", "x_lines.txt")
    reg_xargs("xa57", ["-I", "X", "echo", "X-X-X"],
              "-I substitutes repeated occurrences in one word", "x_hi.txt")
    reg_xargs("xa58", ["-IX", "echo", "preX", "post"],
              "-IX attached replacement string", "x_lines.txt")
    reg_xargs("xa59", ["-I", "X", "echo", "preXpostX"],
              "-I substitutes embedded occurrences in one word", "x_hi.txt")
    reg_xargs("xa60", ["-I", "", "echo", "X"],
              "-I empty replstr never matches, runs per line", "x_lines.txt")
    reg_xargs("xa61", ["-I", "X", "-n", "2", "-s", "1", "echo", "X"],
              "-I ignores -n and -s", "x_lines.txt")
    reg_xargs("xa62", ["-I", "X", "-t", "echo", "X"],
              "-I traces each substituted invocation", "x_lines.txt")
    reg_xargs("xa63", ["-I", "X", "-E", "STOP", "echo", "X"],
              "-I ignores -E eofstr", "x_stop.txt")
    reg_xargs("xa64", ["-I", "X", "echo", "X"],
              "-I empty input runs nothing", "x_empty.txt")
    reg_xargs("xa65", ["-0", "echo"], "-0 NUL items join via echo",
              "x_nul.txt")
    reg_xargs("xa66", ["-0", "-t", "echo"], "-0 with trace",
              "x_nul.txt")
    reg_xargs("xa67", ["-0", "echo"], "-0 empty input rc 0", "x_nul_empty.txt")
    reg_xargs("xa68", ["-0", "-I", "X", "echo", "X"],
              "-0 -I one NUL item per line", "x_nul.txt")
    reg_xargs("xa69", ["-0", "-I", "X", "echo", "pre", "X", "post"],
              "-0 -I substitution in fixed args", "x_nul.txt")
    reg_xargs("xa70", ["-0", "-I", "X", "-t", "echo", "X"],
              "-0 -I with per-item trace", "x_nul.txt")
    reg_xargs("xa71", ["-0", "-I", "X", "echo", "X"],
              "-0 -I keeps quotes/spaces literal", "x_nul_special.txt")
    reg_xargs("xa72", ["-0", "echo"],
              "-0 echo keeps special bytes literal, drops empty",
              "x_nul_special.txt")
    reg_xargs("xa73", ["-0", "-I", "X", "echo", "X"],
              "-0 -I preserves leading spaces (no strip)", "x_nul_lead.txt")
    reg_xargs("xa74", ["-0", "echo"], "-0 emits final item without trailing NUL",
              "x_nul_no_trail.txt")
    reg_xargs("xa75", ["-I", "X", "echo", "X"],
              "-I normal line ending on NUL-containing input truncates at NUL",
              "x_nul_no_trail.txt")
    reg_xargs("xa76", ["-0", "-E", "STOP", "echo"],
              "-0 -E stops at exact NUL item", "x_nul_stop.txt")
    reg_xargs("xa77", ["-0", "-p", "echo"],
              "-0 -p prompts construed command and declines", "x_nul.txt")
    reg_xargs("xa78", ["-E", "STOP", "echo"], "-E stops before STOP token",
              "x_stop.txt")
    reg_xargs("xa79", ["-ESTOP", "echo"], "-ESTOP attached eofstr",
              "x_stop.txt")
    reg_xargs("xa80", ["-E", "STOP", "echo"],
              "-E stops mid-line at exact token", "x_stop_mid.txt")
    reg_xargs("xa81", ["-E", "NOPE", "echo"], "-E unmatched marker processes all",
              "x_stop.txt")
    reg_xargs("xa82", ["-E", "STOP", "-n", "2", "echo"],
              "-E with -n 2 stops before STOP", "x_stop.txt")
    reg_xargs("xa83", ["-E", "STOP", "-L", "1", "echo"],
              "-E with -L 1 stops on line boundary", "x_stop.txt")
    reg_xargs("xa84", ["-E", "STOP", "-t", "echo"],
              "-E with trace shows only executed invocation", "x_stop.txt")
    reg_xargs("xa85", ["-E", "", "echo"], "empty eofstr never matches token",
              "x_hi.txt")
    reg_xargs("xa86", ["-s", "0", "echo"], "-s 0 forces one token per batch",
              "x_nums.txt")
    reg_xargs("xa87", ["-s", "1", "echo"], "-s 1 forces one token per batch",
              "x_nums.txt")
    reg_xargs("xa88", ["-s", "4", "echo"], "-s 4 packs two 2-byte tokens exactly",
              "x_nums.txt")
    reg_xargs("xa89", ["-s", "5", "echo"], "-s 5 packs two tokens",
              "x_nums.txt")
    reg_xargs("xa90", ["-s", "6", "echo"], "-s 6 packs three tokens exactly",
              "x_nums.txt")
    reg_xargs("xa91", ["-s", "7", "echo"], "-s 7 packs three tokens",
              "x_nums.txt")
    reg_xargs("xa92", ["-s", "8", "echo"], "-s 8 packs four tokens exactly",
              "x_nums.txt")
    reg_xargs("xa93", ["-s", "65535", "echo"], "-s 65535 clamps to ceiling",
              "x_nums.txt")
    # KNOWN DEFECT (XARGS-16BIT-WRAP, docs/BACKLOG.md): POSIX -s 65536 must
    # not wrap to 0; shipped xargs treats 0 as one token per invocation.
    reg_xargs("xa94", ["-s", "65536", "echo"],
              "KNOWN DEFECT (XARGS-16BIT-WRAP, docs/BACKLOG.md): "
              "-s 65536 wraps 0 -> singles",
              "x_nums.txt")
    reg_xargs("xa95", ["-s", "12", "echo", "prefix"],
              "-s 12 budget excludes fixed prefix bytes", "x_nums.txt")
    reg_xargs("xa96", ["-s", "20", "echo"], "-s 20 splits 20 items into pairs",
              "x_big.txt")
    reg_xargs("xa97", ["-x", "echo"], "-x not accepted -> usage rc 1",
              "x_hi.txt")
    reg_xargs("xa98", ["-P", "2", "echo"], "-P not accepted -> usage rc 1",
              "x_hi.txt")
    reg_xargs("xa99", ["-?", "echo"], "-? unknown -> usage rc 1", "x_hi.txt")
    reg_xargs("xa100", ["--help"], "--help unknown dash option -> usage rc 1",
              "x_hi.txt")
    reg_xargs("xa101", ["-h", "echo"], "-h unknown -> usage rc 1", "x_hi.txt")
    reg_xargs("xa102", ["-n", "abc", "echo"], "-n nonnumeric -> usage rc 1",
              "x_hi.txt")
    reg_xargs("xa103", ["-n", "-1", "echo"], "-n negative -> usage rc 1",
              "x_hi.txt")
    reg_xargs("xa104", ["-n"], "-n missing argument -> usage rc 1", "x_hi.txt")
    reg_xargs("xa105", ["-I"], "-I missing argument -> usage rc 1", "x_hi.txt")
    reg_xargs("xa106", ["-E"], "-E missing argument -> usage rc 1", "x_hi.txt")
    reg_xargs("xa107", ["-L"], "-L missing argument -> usage rc 1", "x_hi.txt")
    reg_xargs("xa108", ["-s"], "-s missing argument -> usage rc 1", "x_hi.txt")
    reg_xargs("xa109", ["-L", "0", "echo"], "-L 0 meaningless -> usage rc 1",
              "x_hi.txt")
    reg_xargs("xa110", ["-L", "abc", "echo"], "-L nonnumeric -> usage rc 1",
              "x_hi.txt")
    reg_xargs("xa111", ["-s", "abc", "echo"], "-s nonnumeric -> usage rc 1",
              "x_hi.txt")
    reg_xargs("xa112", ["-s", "-1", "echo"], "-s negative -> usage rc 1",
              "x_hi.txt")
    reg_xargs("xa113", ["-n2r", "echo"], "-n attached 2r fails PARSEDEC -> usage",
              "x_nums.txt")
    reg_xargs("xa114", ["nosuchcmd"], "bare missing utility -> rc 127",
              "x_hi.txt")
    reg_xargs("xa115", ["-t", "nosuchcmd"],
              "bare missing utility fails before trace -> rc 127", "x_hi.txt")
    reg_xargs("xa116", ["-"], "lone '-' is utility operand -> rc 127",
              "x_hi.txt")
    reg_xargs("xa117", ["/root/a3114/x_hi.txt"],
              "absolute non-executable path spawn failure -> rc 126",
              "x_hi.txt")
    reg_xargs("xa118", ["-t", "/root/a3114/x_hi.txt"],
              "trace printed before absolute spawn failure rc 126",
              "x_hi.txt")
    reg_xargs("xa119", ["/root/a3114/nosuch"],
              "absolute nonexistent path bypasses PATHRSLV, spawn failure 126",
              "x_hi.txt")
    reg_xargs("xa120", ["-t", "-n", "1", "false"],
              "false child exit 1 -> rc 123 with traces continues",
              "x_nums.txt")
    reg_xargs("xa121", ["-n", "2", "false"],
              "false child exit 1 per batch -> rc 123", "x_nums.txt")
    reg_xargs("xa122", ["-n", "1", "sh", "-c", "exit 2"],
              "sh child exit 2 -> rc 123", "x_nums.txt")
    reg_xargs("xa123", ["-t", "-n", "1", "sh", "-c", "echo z; exit 1"],
              "sh child exit 1 outputs z and continues, rc 123", "x_nums.txt")
    reg_xargs("xa124", ["-t", "-n", "1", "sh", "-c", "exit 127"],
              "sh child exit 127 -> rc 123 continues", "x_nums.txt")
    reg_xargs("xa125", ["-t", "-n", "1", "sh", "-c", "exit 128"],
              "sh child exit 128 -> fatal abort rc 124", "x_nums.txt")
    reg_xargs("xa126", ["-t", "-n", "1", "sh", "-c", "echo z; exit 200"],
              "sh child exit 200 outputs z then fatal abort rc 124",
              "x_nums.txt")
    reg_xargs("xa127", ["-t", "-n", "2", "false"],
              "false with -n 2 traces three invocations rc 123", "x_nums.txt")
    reg_xargs("xa128", ["-t", "-n", "1", "/bin/echo", "fixed"],
              "/bin/echo utility with fixed arg and trace", "x_nums.txt")
    reg_xargs("xa129", ["-t"], "default echo with -t trace", "x_hi.txt")
    reg_xargs("xa130", ["-p", "echo"],
              "-p prompt on non-console stderr declined rc 0", "x_hi.txt")
    reg_xargs("xa131", ["-p", "-t", "-n", "2", "echo"],
              "-p replaces -t trace with prompts, declined per batch",
              "x_nums.txt")
    reg_xargs("xa132", ["-p", "-I", "X", "echo", "X"],
              "-p -I prompts per line and declines", "x_lines.txt")
    reg_xargs("xa133", ["-p", "echo"], "-p empty input prints no prompt",
              "x_empty.txt")
    reg_xargs("xa134", ["-p", "-n", "1", "-t", "echo"],
              "-p with -t and -n 1 prompts only", "x_nums.txt")
    reg_xargs("xa135", ["-t", "-I", "X", "echo", "X"],
              "-I with trace on each line", "x_lines.txt")
    reg_xargs("xa136", ["-s", "10", "echo"], "-s 10 all three hi tokens fit",
              "x_hi.txt")
    rec_args = (["-t", "/bin/xargs", "echo", "b1", "b2", "b3", "b4", "b5",
                 "b6", "b7", "b8", "b9", "b10", "b11", "b12", "b13", "b14",
                 "b15", "b16", "b17", "b18"])
    reg_xargs("xa137", rec_args,
              "nested xargs reaches 31 fixed args and exits 0",
              "x_fixed13.txt")
    reg_xargs("xa138", rec_args,
              "nested xargs 32 fixed args hits MAXFIXED usage, outer rc 123",
              "x_fixed14.txt")
    reg_xargs_pipe("xa139", ["-n", "1", "echo"],
                   "echo builtin pipe into xargs -n 1",
                   b"a b c\n", "echo 'a b c' | xargs -n 1 echo")
    reg_xargs_pipe("xa140", ["-n", "2", "echo"],
                   "seq pipe into xargs -n 2",
                   b"1\n2\n3\n4\n", "seq 1 4 | xargs -n 2 echo")


# ------------------------------------------------------------ guest stage --
MAX_CHUNK = 2200


def script_for_chunk(chunk, idx):
    lines = [
        "L=%s/l%d" % (RUNROOT, idx),
        "O=%s/o%d" % (RUNROOT, idx),
        "true > $L",
        "true > $O",
    ]
    for c in chunk:
        lines.append("echo A3114X:%s >> $O" % c.cid)
        lines.append("echo A3114X:%s >> $L" % c.cid)
        lines.append("%s >> $O 2>> $L" % c.cmd)
        lines.append("echo A3114R:%s=$? >> $L" % c.cid)
        lines.append("echo A3114Y:%s >> $O" % c.cid)
    lines.append("sync")
    for ln in lines:
        if len(ln) > 250:
            fail("msh script line > 250 chars: %r" % ln)
    return ("\n".join(lines) + "\n").encode("ascii")


def build_blocks(cases):
    blocks = []
    i = 0
    while i < len(cases):
        c = cases[i]
        if c.group:
            g = c.group
            blk = []
            while i < len(cases) and cases[i].group == g:
                blk.append(cases[i])
                i += 1
            blocks.append(blk)
        else:
            blocks.append([c])
            i += 1
    return blocks


def chunk_cases(cases):
    chunks = []
    cur = []
    for blk in build_blocks(cases):
        if cur and len(script_for_chunk(cur + blk, len(chunks))) > MAX_CHUNK:
            chunks.append(cur)
            cur = list(blk)
        else:
            cur.extend(blk)
    if cur:
        chunks.append(cur)
    for i, ch in enumerate(chunks):
        s = script_for_chunk(ch, i)
        if len(s) > MAX_CHUNK + 300 or len(s) >= 3000:
            fail("chunk %d too large: %d B (grouped block or single case)" %
                 (i, len(s)))
    return chunks


def check_card_tools(a2m, card):
    listing = run_cmd([a2m, "ls", card, "/bin"]).stdout.decode("latin-1").split()
    for t in list(TOOLS) + list(CALLERS):
        if t not in listing:
            fail("/bin/%s missing from card /bin" % t)
    if "yes" in listing:
        fail("/bin/yes is on the card but A2-3114 has no shipped-yes oracle")
    print("  card /bin/yes absent (sbase yes.c exists upstream, not shipped here)")
    expected = {
        "seq": ROOT / "build" / "bin" / "maux-llvm" / "seq.bin",
        "tee": ROOT / "third_party" / "src" / "maux-patched" / "build" / "tee.bin",
        "xargs": ROOT / "third_party" / "src" / "maux-patched" / "build" / "xargs.bin",
    }
    bins = {}
    for t in TOOLS:
        p = "/bin/" + t
        data = run_cmd([a2m, "cat", card, p]).stdout
        if not data:
            fail("a2minix cat card %s returned empty" % p)
        st = run_cmd([a2m, "stat", card, p]).stdout.decode()
        m = re.search(r"mode:\s*([0-7]+)", st)
        if not m or not (int(m.group(1), 8) & 0o111):
            fail("card %s is not executable: %r" % (p, st))
        exp = expected[t]
        if not exp.exists():
            fail("local provenance target missing for %s: %s" % (t, exp))
        if exp.read_bytes() != data:
            fail("provenance drift: card %s differs from %s" % (p, exp))
        bins[t] = data
        print("  card /bin/%-5s %5d B sha256=%s (matches local target)" % (
            t, len(data), hashlib.sha256(data).hexdigest()[:16]))
    return bins


def compile_sim(tmp):
    vr = Path(os.environ.get(
        "A2_VRCPU", str(ROOT / "tools" / "vendor" / "vrEmu6502" / "src")))
    if not (vr / "vrEmu6502.c").exists():
        fail("vrEmu6502 source not found at %s (set A2_VRCPU)" % vr)
    sim = tmp / "sim"
    run_cmd(["gcc", "-std=gnu99", "-O2", "-DVR_EMU_6502_STATIC",
             "-I", vr, "-o", sim,
             ROOT / "os" / "maux" / "a2boot" / "test" / "sim.c",
             vr / "vrEmu6502.c"], timeout=120)
    mos = (ROOT / "toolchains" / ".install" / "llvm-mos-repaired" /
           "bin" / "mos-common-clang")
    if not os.access(str(mos), os.X_OK):
        fail("missing pinned llvm-mos compiler: %s" % mos)
    sp = tmp / "sp.bin"
    run_cmd([mos, "-mcpu=mos65c02", "-nostdlib", "-T",
             ROOT / "os" / "maux" / "direct" / "test" / "sp.ld",
             "-o", sp, ROOT / "os" / "maux" / "direct" / "test" / "sp.S"],
            timeout=120)
    return sim, sp


def run_guest(a2m, card, sim, sp, tmp, chunks):
    if RUNROOT in run_cmd([a2m, "ls", card, "/root"]).stdout.decode("latin-1").split():
        fail("card already contains %s; use a fresh card" % RUNROOT)
    run_card = tmp / "run.hdv"
    shutil.copyfile(str(card), str(run_card))
    run_cmd([a2m, "mkdir", run_card, RUNROOT, "--mode", "0755"])
    for name, data in FIXTURES.items():
        src = tmp / name
        src.write_bytes(data)
        mode = "%04o" % FIXTURE_MODES.get(name, 0o644)
        run_cmd([a2m, "put", run_card, src, "%s/%s" % (RUNROOT, name),
                 "--mode", mode])
    script_paths = []
    for ci, ch in enumerate(chunks):
        src = tmp / ("c%d.msh" % ci)
        src.write_bytes(script_for_chunk(ch, ci))
        dst = "%s/c%d.msh" % (RUNROOT, ci)
        run_cmd([a2m, "put", run_card, src, dst, "--mode", "0755"])
        script_paths.append(dst)
    master = tmp / "master.msh"
    master_bytes = ("\n".join("msh %s" % p for p in script_paths) + "\nsync\n").encode()
    if len(master_bytes) >= 2800:
        fail("master script too large: %d B" % len(master_bytes))
    master.write_bytes(master_bytes)
    run_cmd([a2m, "put", run_card, master, RUNROOT + "/master.msh", "--mode", "0755"])
    boot = tmp / "boot.bin"
    boot.write_bytes(card.read_bytes()[:512])
    saved = tmp / "after.hdv"
    r = run_cmd([
        sim, boot, sp, run_card, "--mockingboard",
        "--settle", "12000000", "--max", "6000000000",
        "--save", saved,
        "--on", "a2e0$", 'msh %s/master.msh; echo A""3114DONE\\r' % RUNROOT,
        "--until", "A3114DONE",
    ], timeout=300)
    if b"A3114DONE" not in r.stdout:
        fail("sim did not reach A3114DONE; tail=%r" % r.stdout[-400:])
    os.replace(str(saved), str(run_card))
    return run_card


def verify_chunks(a2m, run_card, chunks):
    fails = 0
    ran = 0
    for ci, chunk in enumerate(chunks):
        raw_out = run_cmd([a2m, "cat", run_card, "%s/o%d" % (RUNROOT, ci)]).stdout
        raw_log = run_cmd([a2m, "cat", run_card, "%s/l%d" % (RUNROOT, ci)]).stdout
        if b"\n" in raw_out or b"\r" in raw_out:
            fails += 1
            print("FAIL [sim] chunk %d stdout has raw CR/LF (not maux text): %r" % (
                ci, raw_out[:120]))
        if b"\n" in raw_log or b"\r" in raw_log:
            fails += 1
            print("FAIL [sim] chunk %d log has raw CR/LF: %r" % (
                ci, raw_log[:120]))
        out = guest_norm(raw_out)
        log = guest_norm(raw_log)
        pos_o = 0
        pos_l = 0
        for c in chunk:
            ran += 1
            hdr_o = ("A3114X:%s\n" % c.cid).encode()
            hdr_l = ("A3114X:%s\n" % c.cid).encode()
            raw_hdr = maux_text("A3114X:%s\n" % c.cid)
            if not out.startswith(hdr_o, pos_o):
                fails += 1
                print("FAIL [sim] %s missing stdout header at %d: %r" % (
                    c.cid, pos_o, out[pos_o:pos_o + 120]))
                break
            if not raw_out.startswith(raw_hdr, pos_o):
                fails += 1
                print("FAIL [sim] %s stdout header not maux high-bit text at %d: %r" % (
                    c.cid, pos_o, raw_out[pos_o:pos_o + 120]))
            pos_o += len(hdr_o)
            tail_o = ("A3114Y:%s\n" % c.cid).encode()
            end_o = out.find(tail_o, pos_o)
            if end_o < 0:
                fails += 1
                print("FAIL [sim] %s missing stdout trailer" % c.cid)
                break
            got_out = out[pos_o:end_o]
            # Raw stdout must be maux high-bit text; only the two explicit
            # binary payload cases te44/te46 (tee copies / cat reads
            # t_payload.bin) may carry its NUL byte.
            allow_low = (0,) if c.cid in ("te44", "te46") else ()
            bad_low = sorted({b for b in raw_out[pos_o:end_o]
                              if b < 0x80 and b not in allow_low})
            if bad_low:
                fails += 1
                print("FAIL [sim] %s raw stdout has low/non-maux bytes %s: %r" % (
                    c.cid, bad_low,
                    raw_out[pos_o:min(end_o, pos_o + 120)]))
            raw_tail = maux_text("A3114Y:%s\n" % c.cid)
            if not raw_out.startswith(raw_tail, end_o):
                fails += 1
                print("FAIL [sim] %s stdout trailer not maux high-bit text at %d: %r" % (
                    c.cid, end_o, raw_out[end_o:end_o + 120]))
            pos_o = end_o + len(tail_o)
            if not log.startswith(hdr_l, pos_l):
                fails += 1
                print("FAIL [sim] %s missing log header at %d: %r" % (
                    c.cid, pos_l, log[pos_l:pos_l + 120]))
                break
            if not raw_log.startswith(raw_hdr, pos_l):
                fails += 1
                print("FAIL [sim] %s log header not maux high-bit text at %d: %r" % (
                    c.cid, pos_l, raw_log[pos_l:pos_l + 120]))
            pos_l += len(hdr_l)
            rmk = ("A3114R:%s=" % c.cid).encode()
            end_l = log.find(rmk, pos_l)
            if end_l < 0:
                fails += 1
                print("FAIL [sim] %s missing rc marker" % c.cid)
                break
            eol = log.find(b"\n", end_l)
            if eol < 0:
                fails += 1
                print("FAIL [sim] %s unterminated rc marker" % c.cid)
                break
            got_err = log[pos_l:end_l]
            got_rc_s = log[end_l + len(rmk):eol]
            bad_err_low = sorted({b for b in raw_log[pos_l:end_l] if b < 0x80})
            if bad_err_low:
                fails += 1
                print("FAIL [sim] %s raw stderr has low/non-maux bytes %s: %r" % (
                    c.cid, bad_err_low,
                    raw_log[pos_l:min(end_l, pos_l + 120)]))
            raw_rmk = maux_text("A3114R:%s=" % c.cid)
            if not raw_log.startswith(raw_rmk, end_l) or raw_log[eol:eol + 1] != b"\x8d":
                fails += 1
                print("FAIL [sim] %s rc marker not maux high-bit text: %r" % (
                    c.cid, raw_log[end_l:eol + 1]))
            bad_rc_low = sorted({b for b in raw_log[end_l:eol + 1] if b < 0x80})
            if bad_rc_low:
                fails += 1
                print("FAIL [sim] %s raw rc line has low/non-maux bytes %s: %r" % (
                    c.cid, bad_rc_low, raw_log[end_l:eol + 1]))
            pos_l = eol + 1
            ok = True
            if got_rc_s != str(c.rc).encode():
                ok = False
                fails += 1
                print("FAIL [sim] %s rc got %r want %d (%s)" % (
                    c.cid, got_rc_s, c.rc, c.note))
            if got_err != c.err:
                ok = False
                fails += 1
                print("FAIL [sim] %s stderr mismatch (%d B != %d B) (%s)" % (
                    c.cid, len(got_err), len(c.err), c.note))
                print("  got  %r" % (got_err[:300],))
                print("  want %r" % (c.err[:300],))
            if got_out != c.out:
                ok = False
                fails += 1
                print("FAIL [sim] %s stdout mismatch (%d B != %d B) (%s)" % (
                    c.cid, len(got_out), len(c.out), c.note))
                print("  got  %r" % (got_out[:300],))
                print("  want %r" % (c.out[:300],))
            if ok:
                print("ok   [sim] %-5s rc=%d out=%-8s err=%3dB  %s" % (
                    c.cid, c.rc, "%d B" % len(got_out), len(got_err), c.note))
        if pos_o != len(out):
            fails += 1
            print("FAIL [sim] chunk %d trailing stdout at %d: %r" % (
                ci, pos_o, out[pos_o:pos_o + 120]))
        if pos_l != len(log):
            fails += 1
            print("FAIL [sim] chunk %d trailing log at %d: %r" % (
                ci, pos_l, log[pos_l:pos_l + 120]))
        if any(b < 0x80 for b in raw_out[pos_o:]):
            fails += 1
            print("FAIL [sim] chunk %d trailing stdout has low/non-maux bytes: %r" % (
                ci, raw_out[pos_o:pos_o + 120]))
        if any(b < 0x80 for b in raw_log[pos_l:]):
            fails += 1
            print("FAIL [sim] chunk %d trailing log has low/non-maux bytes: %r" % (
                ci, raw_log[pos_l:pos_l + 120]))
        print("  chunk %d: %d cases, stdout %d B, log %d B" % (
            ci, len(chunk), len(raw_out), len(raw_log)))
    return fails, ran


def main():
    if not CARD.is_file() or CARD.stat().st_size == 0:
        fail("workstation card missing/empty: %s (build scripts/build-direct-workstation-image.sh)" % CARD)
    card_sha = hashlib.sha256(CARD.read_bytes()).hexdigest()
    a2m = ensure_a2minix()
    print("A2-3114 card: %s sha256=%s" % (CARD, card_sha))
    print("A2-3114 binaries:")
    bins = check_card_tools(a2m, CARD)
    if len(bins) != len(TOOLS):
        fail("not all shipped tools extracted")
    self_check_models()
    print("A2-3114 oracle: independent model vectors self-check PASS")
    build_cases()
    chunks = chunk_cases(CASES)
    counts = {}
    for c in CASES:
        counts[c.tool] = counts.get(c.tool, 0) + 1
    print("A2-3114 matrix: %d cases in %d msh chunks (direct-boot sim): %s" % (
        len(CASES), len(chunks),
        " ".join("%s=%d" % (t, counts.get(t, 0)) for t in TOOLS)))
    tmp_base = ROOT / "build" / "tmp"
    tmp_base.mkdir(parents=True, exist_ok=True)
    tmp = Path(tempfile.mkdtemp(prefix="a2-3114-", dir=str(tmp_base)))
    try:
        sim, sp = compile_sim(tmp)
        run_card = run_guest(a2m, CARD, sim, sp, tmp, chunks)
        fails, ran = verify_chunks(a2m, run_card, chunks)
        after_card_sha = hashlib.sha256(CARD.read_bytes()).hexdigest()
        if after_card_sha != card_sha:
            fails += 1
            print("FAIL [sim] source card was modified")
        for t in TOOLS:
            got = run_cmd([a2m, "cat", run_card, "/bin/" + t]).stdout
            if got != bins[t]:
                fails += 1
                print("FAIL [sim] run card /bin/%s changed during suite" % t)
        fsck = run_cmd([a2m, "fsck", run_card], allow_fail=True)
        if fsck.returncode != 0 or b"clean" not in fsck.stdout:
            fails += 1
            print("FAIL [sim] run card fsck rc=%d out=%r" % (
                fsck.returncode, fsck.stdout[:200]))
        if fails:
            print("A2-3114: FAIL (%d checks, %d cases on card)" % (fails, ran))
            return 1
        print("KNOWN DEFECT pins (docs/BACKLOG.md): " +
              ", ".join(ref for ref, _ in KNOWN_DEFECTS))
        print("A2-3114: PASS (%d cases, %d chunks; shipped "
              "/bin/{seq,tee,xargs} on %s; /bin/yes absent) (%s)" % (
                  ran, len(chunks), CARD,
                  " ".join("%s=%d" % (t, counts.get(t, 0)) for t in TOOLS)))
        return 0
    finally:
        shutil.rmtree(str(tmp), ignore_errors=True)


if __name__ == "__main__":
    try:
        sys.exit(main())
    except Exception as exc:
        print("A2-3114: FAIL: %s" % exc)
        if os.environ.get("A2_3114_DEBUG"):
            raise
        sys.exit(1)
