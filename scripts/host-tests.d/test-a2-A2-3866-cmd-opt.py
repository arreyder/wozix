#!/usr/bin/env python3
"""A2-3866: shipped 65C02 /bin/{unzx02,dmesg} option/edge differential suite.

P1-COMMAND-OPTION-TEST-COVERAGE (batch-1, author mode). The shipped
maux-direct-workstation.hdv /bin/unzx02 and /bin/dmesg had no dedicated
shipped-binary option/edge host suite. This drop-in closes that gap against
the actual 65C02 binaries, with independent source-derived Python models:

  * unzx02 (apps/maux/unzx02.c + unzx02_core.h):
      - CLI/help: cli_help scans leading dash tokens (so -h/--help also win
        when consumed as an -o value or after an unknown leading dash), stops
        at an operand/--; help prints usage on stderr and exits 0; parse
        errors print usage on stderr and exit 2; -o takes the next token
        verbatim, options may follow the input operand, repeated -o is
        last-wins, "-" is not an option, "--" is not an end-of-options marker
        in unzx02's own parser, and an empty argv[1] is an empty input name.
      - Output naming: .zx02 suffix stripped (only when len > 5), otherwise
        ".out" appended; "-" as input without an explicit output still infers
        "-.out" (a file), while -o - / positional "-" selects binary stdout;
        the 96-byte outname buffer boundary reports "output name too long".
      - ZX02 stream model: literal runs (including 256 encoded as 0), repeat
        matches, new offsets (including rawLSB/offHi and the 4096-byte ring
        window/offset reject), end-of-stream via Elias(256) wrap, trailing
        bytes ignored, bad back-references/truncation/empty input rejected.
      - 512-byte output buffering: exact 511/512/513-byte boundaries; on a
        decode error the final partial buffer is dropped (out_flush is
        short-circuited) while already-flushed 512-byte chunks remain on
        stdout; file output is truncated on open and unlinked on failure
        (including pre-existing files), unless unlink itself fails.
      - Binary I/O: full 0x00..0xFF payload including LF $0A / CR $0D /
        high-bit $8A/$8D must pass unchanged on file and "-" stdin/stdout
        paths (maux_set_binary on fds 0/1); diagnostics use maux text mode
        (bit 7 set, LF -> $8D).
      - Error paths: missing/dir input, missing/dir target, injected
        SYS_OPEN/SYS_CREAT/SYS_READ/SYS_WRITE/SYS_UNLINK failures, file and
        fd read/write errors, partial read/write chunks, and log-I/O pins for
        the 512-byte READ/WRITE request sizes.
  * dmesg (apps/maux/dmesg.c + logfmt.h lf_tail):
      - CLI/options: exact token parsing of -c, -n, -f, -h/--help; missing
        operand, unknown token, empty argument, attached forms (-n2), "--"
        and positional operands print usage on stderr + rc 2; -h/--help win
        when encountered but are swallowed verbatim after -n/-f (e.g. "-n
        -h", "-f --help"); option order/repetition (last -n/-f wins, -c
        sticky) and operand swallowing (-n -c, -f -c) match the C loop.
      - Tail selection: last N lines counted on raw LF bytes (trailing LF
        ignored for the count, output still includes it), N<=0/garbage via
        C strtol prints all, no trailing LF, CR-only data, bare LF file,
        NUL truncates fputs early, empty file, paths with directories,
        default /usr/log/dmesg, and >512-byte text output.
      - Text/binary boundary: the log file is read raw (fd >= 3) but stdout
        is maux text mode, so every LF and CR becomes high-bit $8D and all
        bytes get bit 7 set; diagnostics and usage are high-bit text too.
      - Clear/error paths: -c truncates the file only after a successful
        read and still prints selected lines; missing default/-f file,
        empty -f name, directory input, open/read injection failures leave
        the file untouched and print "dmesg: cannot read <path>" + rc 1.

The suite extracts the actual shipped binaries from the staged
maux-direct-workstation.hdv with build/tools/a2minix, pins size + SHA-256
provenance, compiles the tracked $FF00 cmdsim harnesses
(os/maux/direct/test/cmdsim_a2_3188.c for error injection/chunks/files and
cmdsim_a2_3204.c for exact final virtual-file-tree dumps) with vendored
vrEmu6502 under -Werror, and runs every fixture under vrEmu6502. Exit status,
stdout bytes, stderr bytes and final file state are compared against the
independent source-derived Python models. No host GNU utility is used as an
oracle. HOST simulation only (0 MAME boots, 0 Docker, 0 physical access).

The cardless structural stage (--cardless) validates tracked wiring, compiles
the harnesses and self-checks the models; without a staged card this reports
SKIP (never PASS) and runs 0 guest binaries. A normal run without a staged
card fails closed (exit 2).

Usage: test-a2-A2-3866-cmd-opt.py [--card HDV] [--bin-dir DIR]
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
HARNESS_3188 = ROOT / "os" / "maux" / "direct" / "test" / "cmdsim_a2_3188.c"
HARNESS_3204 = ROOT / "os" / "maux" / "direct" / "test" / "cmdsim_a2_3204.c"
TOOLS = ("unzx02", "dmesg")

# Shipped binaries on the staged workstation card (size, sha256). These are
# provenance pins, not behavioral oracles.
PINNED = {
    "unzx02": (
        7203,
        "71d3f4bd9363b3e5fa05c7cc952e23e5e5a7ef655deae35e8f13a374b2e0f7b0",
    ),
    "dmesg": (
        14198,
        "395d818fcc9d47f11880f27aa538d2071e228cf53cd6a9b1ad576b954517699c",
    ),
}

UZ_WINDOW = 4096
UZ_MAX_OUT = 0x400000

MAX_CYCLES = 30_000_000
MAX_CYCLES_LARGE = 160_000_000


class Failure(AssertionError):
    pass


class SetupError(RuntimeError):
    pass


class Result:
    def __init__(self, rc, out, err, files, runs):
        self.rc = rc
        self.out = out
        self.err = err
        self.files = files
        self.runs = runs


def check(cond, msg):
    if not cond:
        raise Failure(msg)


def eq(what, got, want):
    if got != want:
        raise Failure("%s mismatch:\n  got  %r\n  want %r" %
                      (what, got, want))


# ---------------------------------------------------------- source models

def maux_text(data):
    """sdk/maux/llvm-mos/rw.c text-mode write: LF->CR and set bit 7."""
    if isinstance(data, str):
        data = data.encode("ascii")
    return bytes(0x8D if c in (0x0A, 0x0D) else (c | 0x80) for c in data)


UNZX_USAGE = maux_text("usage: unzx02 [-o out] in.zx02 [out]\n")
UNZX_TOO_LONG = maux_text("unzx02: output name too long\n")
UNZX_BAD_STREAM = maux_text("unzx02: malformed, truncated or over-long stream\n")

DMESG_USAGE = maux_text("usage: dmesg [-c] [-n lines] [-f file]\n")


def fs_key(name):
    """cmdsim mli_path(): final path component, 7-bit, upper-case."""
    if isinstance(name, bytes):
        name = name.decode("latin1")
    seg = name.split("/")[-1]
    seg = "".join(chr(ord(c) & 0x7F) for c in seg)
    return seg.upper()


def mli_base(name):
    return fs_key(name)


# --------------------------------------------------------------- ZX02 model

class BitWriter:
    """Format-level ZX02 bit writer (docs in internal/zx02/zx02.go)."""

    def __init__(self):
        self.out = bytearray()
        self.bitpos = None
        self.mask = 0

    def bit(self, b):
        if self.mask == 0:
            self.bitpos = len(self.out)
            self.out.append(0)
            self.mask = 0x80
        if b:
            self.out[self.bitpos] |= self.mask
        self.mask >>= 1

    def byte(self, b):
        self.out.append(b & 0xFF)

    def elias(self, v):
        hi = 0
        while (1 << (hi + 1)) <= v:
            hi += 1
        for i in range(hi - 1, -1, -1):
            self.bit(1)
            self.bit((v >> i) & 1)
        self.bit(0)

    def new_offset(self, offset, length):
        d = offset - 1
        msb = (d >> 7) + 1
        self.elias(msb)
        x = length - 1
        hi = 0
        while (1 << (hi + 1)) <= x:
            hi += 1
        first_ctrl = 1 if hi > 0 else 0
        raw_lsb = ((d & 0x7F) << 1) | first_ctrl
        self.byte(raw_lsb)
        for i in range(hi - 1, -1, -1):
            self.bit((x >> i) & 1)
            self.bit(1 if i > 0 else 0)


def build_stream(tokens, end=True):
    """Build a ZX02 bitstream from explicit tokens.

    Tokens are ("lit", bytes), ("new", offset, length), ("rep", length).
    """
    bw = BitWriter()
    state = "lit"          # decoder always starts in the literal state
    first = True
    for tok in tokens:
        kind = tok[0]
        if not first:
            if state == "lit":
                if kind == "rep":
                    bw.bit(0)
                    state = "rep"
                elif kind == "new":
                    bw.bit(1)
                    state = "new"
                else:
                    raise Failure("invalid lit->lit transition")
            else:
                if kind == "lit":
                    bw.bit(0)
                    state = "lit"
                elif kind == "new":
                    bw.bit(1)
                    state = "new"
                else:
                    raise Failure("invalid %s->rep transition" % state)
        if kind == "lit":
            data = tok[1]
            check(1 <= len(data) <= 256, "literal run length")
            bw.elias(len(data))
            for b in data:
                bw.byte(b)
            state = "lit"
        elif kind == "rep":
            length = tok[1]
            check(1 <= length <= 256, "rep length")
            bw.elias(length)
            state = "rep"
        elif kind == "new":
            offset, length = tok[1], tok[2]
            check(1 <= offset <= 32768, "new offset range")
            check(2 <= length <= 256, "new length range")
            bw.new_offset(offset, length)
            state = "new"
        else:
            raise Failure("unknown token %r" % (tok,))
        first = False
    if end:
        bw.bit(1)            # transition to new_off state
        bw.elias(256)        # wraps to msb 0 = end of stream
    return bytes(bw.out)


def simulate_tokens(tokens):
    """Independent expected plaintext for a valid token list."""
    out = bytearray()
    last_off = 1              # decoder initial offset is 1
    for tok in tokens:
        kind = tok[0]
        if kind == "lit":
            out += tok[1]
        elif kind == "new":
            off, length = tok[1], tok[2]
            if not (1 <= off <= len(out) and off <= UZ_WINDOW):
                raise Failure("fixture bad new offset %d at %d" %
                              (off, len(out)))
            last_off = off
            for _ in range(length):
                out.append(out[-off])
        elif kind == "rep":
            if not (1 <= last_off <= len(out) and last_off <= UZ_WINDOW):
                raise Failure("fixture bad rep offset")
            for _ in range(tok[1]):
                out.append(out[-last_off])
        else:
            raise Failure("unknown token")
    return bytes(out)


def zx02_decode_model(data):
    """Source model of unzx02_core.h uz_decode + unzx02's output buffering.

    Returns (ok, flushed, pending): flushed is bytes written to the sink
    before a decode failure (for stdout); pending is the final <512-byte
    buffer that is only flushed when uz_decode succeeds.
    """
    pos = 0
    bitr = 0x80
    out = bytearray()
    flushed = bytearray()
    pending = bytearray()
    state = 0
    off = 1

    def read_byte():
        nonlocal pos
        if pos >= len(data):
            return None
        b = data[pos]
        pos += 1
        return b

    def asl():
        nonlocal bitr
        c = 1 if (bitr & 0x80) else 0
        bitr = (bitr << 1) & 0xFF
        return c

    def elias(init, have_first=False, first_c=0):
        nonlocal bitr
        a = init
        if have_first:
            c = first_c
            while c:
                if bitr == 0x80:
                    return None
                a = ((a << 1) | asl()) & 0xFF
                c = asl()
                if bitr == 0:
                    b = read_byte()
                    if b is None:
                        return None
                    c = 1 if (b & 0x80) else 0
                    bitr = ((b << 1) | 1) & 0xFF
            return a
        while True:
            c = asl()
            if bitr == 0:
                b = read_byte()
                if b is None:
                    return None
                c = 1 if (b & 0x80) else 0
                bitr = ((b << 1) | 1) & 0xFF
            if c == 0:
                return a
            if bitr == 0x80:
                return None
            a = ((a << 1) | asl()) & 0xFF

    def emit(c):
        pending.append(c)
        if len(pending) == 512:
            flushed.extend(pending)
            pending.clear()
        return True

    def copy(offset, count):
        nonlocal out
        if offset == 0 or offset > len(out) or offset > UZ_WINDOW:
            return False
        for _ in range(count):
            if len(out) >= UZ_MAX_OUT:
                return False
            c = out[-offset]
            out.append(c)
            emit(c)
        return True

    while True:
        if state == 0:
            e = elias(1)
            if e is None:
                return False, bytes(flushed), bytes(pending)
            cnt = e if e else 256
            for _ in range(cnt):
                b = read_byte()
                if b is None:
                    return False, bytes(flushed), bytes(pending)
                if len(out) >= UZ_MAX_OUT:
                    return False, bytes(flushed), bytes(pending)
                out.append(b)
                emit(b)
            if bitr == 0x80:
                return False, bytes(flushed), bytes(pending)
            state = 2 if asl() else 1
        elif state == 1:
            e = elias(1)
            if e is None:
                return False, bytes(flushed), bytes(pending)
            cnt = e if e else 256
            if not copy(off, cnt):
                return False, bytes(flushed), bytes(pending)
            if bitr == 0x80:
                return False, bytes(flushed), bytes(pending)
            state = 2 if asl() else 0
        else:
            msb = elias(1)
            if msb is None:
                return False, bytes(flushed), bytes(pending)
            if msb == 0:
                return True, bytes(flushed), bytes(pending)
            msb = (msb - 1) & 0xFF
            b = read_byte()
            if b is None:
                return False, bytes(flushed), bytes(pending)
            raw = b
            offhi = msb >> 1
            offlo = ((msb & 1) << 7) | (raw >> 1)
            off = ((offhi << 8) | offlo) + 1
            if off > len(out) or off > UZ_WINDOW:
                return False, bytes(flushed), bytes(pending)
            xe = elias(1, True, raw & 1)
            if xe is None:
                return False, bytes(flushed), bytes(pending)
            cnt = (xe + 1) & 0xFF
            if cnt == 0:
                cnt = 256
            if not copy(off, cnt):
                return False, bytes(flushed), bytes(pending)
            if bitr == 0x80:
                return False, bytes(flushed), bytes(pending)
            state = 2 if asl() else 0


class UnzxModelResult:
    def __init__(self, rc, out, err, files):
        self.rc = rc
        self.out = out
        self.err = err
        self.files = files


def unzx02_model(args, stdin=b"", files=None, wfiles=None, dirs=(),
                 create_error=None, unlink_error=None, open_error=None,
                 read_error=None, write_error=None,
                 read_error_fd=None, write_error_fd=None,
                 stderr_write_error=False):
    """Source model of shipped /bin/unzx02 (unzx02.c + unzx02_core.h).

    args excludes argv[0]. Error maps are sets of normalized mli_path names
    (or fd numbers for *_error_fd); their values are irrelevant to the
    observable behavior except that any injected failure fails the call.
    """
    argv = ["unzx02"] + list(args)
    files = files or {}
    wfiles = wfiles or {}
    def norm_names(items):
        return {fs_key(x) for x in (items or ())}

    create_error = norm_names(create_error)
    unlink_error = norm_names(unlink_error)
    open_error = norm_names(open_error)
    read_error = norm_names(read_error)
    write_error = norm_names(write_error)
    read_error_fd = set(read_error_fd or ())
    write_error_fd = set(write_error_fd or ())

    def errtext(s):
        if stderr_write_error or 2 in write_error_fd:
            return b""
        return maux_text(s)

    def usage_result(rc):
        return UnzxModelResult(rc, b"", errtext("usage: unzx02 [-o out] "
                                                "in.zx02 [out]\n"), {})

    # cli_help.h CLI_H_PLAIN: leading dash tokens until operand or --.
    for a in argv[1:]:
        if not a.startswith("-") or a == "--":
            break
        if a == "--help" or a == "-h":
            return usage_result(0)

    inpath = None
    outpath = None
    i = 1
    while i < len(argv):
        s = argv[i]
        if s == "-o" and i + 1 < len(argv):
            outpath = argv[i + 1]
            i += 2
            continue
        if s.startswith("-") and len(s) > 1 and s != "-":
            return usage_result(2)
        if inpath is None:
            inpath = s
        elif outpath is None:
            outpath = s
        else:
            return usage_result(2)
        i += 1
    if inpath is None:
        return usage_result(2)

    if outpath is None:
        if len(inpath) > 5 and inpath.endswith(".zx02"):
            if len(inpath) - 5 >= 96:
                return UnzxModelResult(1, b"", errtext(
                    "unzx02: output name too long\n"), {})
            outpath = inpath[:-5]
        else:
            if len(inpath) + 5 >= 96:
                return UnzxModelResult(1, b"", errtext(
                    "unzx02: output name too long\n"), {})
            outpath = inpath + ".out"

    state = {}
    for mapping in (files, wfiles):
        for name, data in mapping.items():
            state[fs_key(name)] = bytearray(data or b"")
    dirs_k = {fs_key(d) for d in dirs}

    next_fd = 3
    input_fd = None
    if inpath == "-":
        if 0 in read_error_fd:
            data = b""
        else:
            data = bytes(stdin)
    else:
        ik = fs_key(inpath)
        if (not inpath or len(inpath) > 64 or ik in dirs_k or
                ik not in state or ik in open_error):
            return UnzxModelResult(1, b"", errtext(
                "unzx02: cannot open " + inpath + "\n"),
                {k: bytes(v) for k, v in state.items()})
        input_fd = next_fd
        next_fd += 1
        if ik in read_error or input_fd in read_error_fd:
            data = b""
        else:
            data = bytes(state[ik])

    made = False
    out_key = None
    out_fd = None
    if outpath != "-":
        made = True
        out_key = fs_key(outpath)
        if not outpath or len(outpath) > 64:
            # open() maps the path before SYS_CREAT.
            return UnzxModelResult(1, b"", errtext(
                "unzx02: cannot create " + outpath + "\n"),
                {k: bytes(v) for k, v in state.items()})
        if out_key in create_error or out_key in dirs_k:
            return UnzxModelResult(1, b"", errtext(
                "unzx02: cannot create " + outpath + "\n"),
                {k: bytes(v) for k, v in state.items()})
        if out_key not in state:
            state[out_key] = bytearray()
        if out_key in open_error or out_key in dirs_k:
            return UnzxModelResult(1, b"", errtext(
                "unzx02: cannot create " + outpath + "\n"),
                {k: bytes(v) for k, v in state.items()})
        out_fd = next_fd
        next_fd += 1
        state[out_key] = bytearray()       # O_TRUNC via SYS_SETEOF

    out_bytes = bytearray()

    # Re-run the decoder with the exact 512-byte sink semantics. zx02_decode_model
    # already models the buffer split on failure; on success we append pending.
    ok, flushed, pending = zx02_decode_model(data)

    def write_fails():
        if outpath == "-":
            return 1 in write_error_fd
        return (out_key in write_error) or (out_fd in write_error_fd)

    # The harness error injectors fail every SYS_WRITE/SYS_READ, so a sink
    # failure means no chunk was ever committed.
    wfails = write_fails()
    if not ok:
        # uz_decode returned -1: main short-circuits out_flush, keeping only
        # chunks already written before the failure.
        if outpath == "-":
            if not wfails:
                out_bytes.extend(flushed)
        if made:
            if out_key in unlink_error:
                # Flushed chunks remain in the file when unlink fails.
                state[out_key] = bytearray() if wfails else bytearray(flushed)
            else:
                state.pop(out_key, None)
        return UnzxModelResult(1, bytes(out_bytes), errtext(
            "unzx02: malformed, truncated or over-long stream\n"),
            {k: bytes(v) for k, v in state.items()})

    # Success: main calls out_flush, which writes the final pending bytes.
    final_chunk = bytes(flushed) + bytes(pending)
    if wfails:
        if made:
            if out_key not in unlink_error:
                state.pop(out_key, None)
            else:
                state[out_key] = bytearray()
        return UnzxModelResult(1, bytes(out_bytes), errtext(
            "unzx02: malformed, truncated or over-long stream\n"),
            {k: bytes(v) for k, v in state.items()})
    if outpath == "-":
        out_bytes.extend(final_chunk)
    else:
        state[out_key] = bytearray(final_chunk)
    return UnzxModelResult(
        0, bytes(out_bytes), b"",
        {k: bytes(v) for k, v in state.items()})


def c_strtol_dec(text):
    """Minimal C strtol(text, NULL, 10) as used by dmesg -n."""
    i = 0
    while i < len(text) and text[i] in " \t\n\v\f\r":
        i += 1
    sign = 1
    if i < len(text) and text[i] in "+-":
        if text[i] == "-":
            sign = -1
        i += 1
    start = i
    while i < len(text) and text[i].isdigit():
        i += 1
    if i == start:
        return 0
    return sign * int(text[start:i])


def maux_path_ok(name):
    return bool(name) and len(name) <= 64


def dmesg_model(args, files=None, wfiles=None, dirs=(),
                open_error=None, read_error=None, read_error_fd=None):
    """Source model of apps/maux/dmesg.c + logfmt.h lf_tail.

    Returns (rc, stdout_bytes, stderr_bytes, guest_files) where guest_files
    maps normalized final-path keys to bytes (absent keys omitted).
    """
    files = files or {}
    wfiles = wfiles or {}
    state = {}
    for mapping in (files, wfiles):
        for name, data in mapping.items():
            if data is not None:
                state[fs_key(name)] = bytearray(data)
    dirs_k = {fs_key(d) for d in dirs}
    open_error = {fs_key(x) for x in (open_error or ())}
    read_error = {fs_key(x) for x in (read_error or ())}
    read_error_fd = set(read_error_fd or {})

    file = None
    nlines = 0
    clear = False
    i = 1
    argv = ["dmesg"] + list(args)
    while i < len(argv):
        a = argv[i]
        if a == "-c":
            clear = True
        elif a == "-n" and i + 1 < len(argv):
            nlines = c_strtol_dec(argv[i + 1])
            i += 1
        elif a == "-f" and i + 1 < len(argv):
            file = argv[i + 1]
            i += 1
        elif a == "-h" or a == "--help":
            return 0, b"", DMESG_USAGE, {
                k: bytes(v) for k, v in state.items()}
        else:
            return 2, b"", DMESG_USAGE, {
                k: bytes(v) for k, v in state.items()}
        i += 1
    if file is None:
        # dmesg's default probe: file = "/usr/log/dmesg"; if
        # (access(file, R_OK) != 0 && access("/var/log/dmesg", R_OK) == 0)
        # file = "/var/log/dmesg".  In cmdsim_a2_3188 the GFI reply leaves
        # the access byte (gfi[3]) zero, so the first access() fails R_OK
        # but stat()'s fallback OPEN stores gfi[3]=0x83; the static gfi
        # then makes the second access() succeed for an existing regular
        # file.  Both paths map to basename DMESG, so only the diagnostic
        # path (and the host file truncation target) differs.
        default_key = fs_key("/usr/log/dmesg")
        if default_key in state and default_key not in dirs_k:
            file = "/var/log/dmesg"
        else:
            file = "/usr/log/dmesg"
    key = fs_key(file) if maux_path_ok(file) else None
    available = (key is not None and key in state and key not in dirs_k and
                 key not in open_error and key not in read_error and
                 3 not in read_error_fd)
    if not available:
        return 1, b"", maux_text("dmesg: cannot read " + file + "\n"), {
            k: bytes(v) for k, v in state.items()}
    data = bytes(state[key])
    size = len(data)
    end = size
    if end > 0 and data[end - 1] == 0x0A:
        end -= 1
    start = 0
    if nlines > 0 and end > 0:
        seen = 0
        j = end
        while j > 0:
            j -= 1
            if data[j] == 0x0A:
                seen += 1
                if seen == nlines:
                    start = j + 1
                    break
        if seen < nlines:
            start = 0
    # fputs stops at the first NUL; stdout is in maux text mode.
    out_raw = data[start:]
    nul = out_raw.find(b"\x00")
    if nul >= 0:
        out_raw = out_raw[:nul]
    out = maux_text(out_raw)
    if clear:
        state[key] = bytearray()
    return 0, out, b"", {k: bytes(v) for k, v in state.items()}


# --------------------------------------------------------------- self-check

def self_check_models():
    eq("maux_text LF", maux_text("A\nB\r"), b"\xC1\x8D\xC2\x8D")
    eq("maux_text high bit", maux_text(b"\x0A\x8D\xFF"),
       b"\x8D\x8D\xFF")

    valid_samples = [
        ([("lit", b"A")], b"A"),
        ([("lit", bytes(range(256)))], bytes(range(256))),
        ([("lit", b"AB"), ("new", 2, 4)], b"ABABAB"),
        ([("lit", b"ABC"), ("rep", 2)], b"ABCCC"),
        ([("lit", b"XYZ"), ("new", 3, 2), ("lit", b"Q"),
          ("rep", 3)], b"XYZXYQXYQ"),
        ([("lit", b"0123456789"), ("new", 10, 3), ("new", 2, 2)],
         b"0123456789012" + b"12"),
        ([("lit", b"A" * 256), ("rep", 1), ("lit", b"B" * 255)],
         b"A" * 257 + b"B" * 255),
    ]
    for tokens, want in valid_samples:
        plain = simulate_tokens(tokens)
        eq("token simulation", plain, want)
        stream = build_stream(tokens)
        ok, flushed, pending = zx02_decode_model(stream)
        check(ok, "model decoder rejected valid fixture %r" % (tokens[:1],))
        eq("model decode", flushed + pending, want)

    # 256-entry literal run encoded as Elias(256) wraps to count 0 (=256).
    stream_256 = build_stream([("lit", bytes(range(256)))])
    ok, flushed, pending = zx02_decode_model(stream_256)
    check(ok, "literal-256 stream decodes")
    eq("literal-256 output", flushed + pending, bytes(range(256)))

    # Bad back-reference precedes the output start.
    bad = build_stream([("lit", b"A"), ("new", 2, 2)])
    ok, flushed, pending = zx02_decode_model(bad)
    check(not ok, "bad back-reference must fail")

    # Truncated / empty inputs fail.
    for bad in (b"", stream_256[:1], stream_256[:2]):
        ok, _, _ = zx02_decode_model(bad)
        check(not ok, "truncated stream should fail: %r" % bad)

    # Partial output on failure: 600 output bytes -> one 512-byte flush, then
    # the remaining 88 bytes stay unflushed in the final buffer.
    tok600 = [("lit", b"A" * 256), ("rep", 1),
              ("lit", b"B" * 256), ("rep", 1), ("lit", b"C" * 86)]
    plain600 = simulate_tokens(tok600)
    eq("600 fixture length", len(plain600), 600)
    trunc600 = build_stream(tok600, end=False)
    ok, flushed, pending = zx02_decode_model(trunc600)
    check(not ok, "unterminated 600-byte stream must fail")
    eq("partial flush count", len(flushed), 512)
    check(len(pending) < 512, "partial pending buffer")

    # CLI model: help on stderr rc 0, usage rc 2, too-long output name.
    r = unzx02_model(["-h"])
    eq("help rc", r.rc, 0)
    eq("help stdout", r.out, b"")
    eq("help stderr", r.err, UNZX_USAGE)
    r = unzx02_model([])
    eq("empty usage rc", r.rc, 2)
    eq("empty usage err", r.err, UNZX_USAGE)
    r = unzx02_model(["-x", "--help"])
    eq("cli_help scans unknown leading dash", r.rc, 0)
    r = unzx02_model(["a" * 96 + ".zx02"])
    eq("long .zx02 outname rc", r.rc, 1)
    eq("long .zx02 outname err", r.err, UNZX_TOO_LONG)
    r = unzx02_model(["b" * 91])
    eq("long .out outname rc", r.rc, 1)
    eq("long .out outname err", r.err, UNZX_TOO_LONG)

    # Simple success file model with .zx02 suffix strip and pre-existing
    # output truncation.
    tiny = build_stream([("lit", b"hi")])
    r = unzx02_model(["decomp.zx02"], files={"decomp.zx02": tiny})
    eq("model default strip rc", r.rc, 0)
    eq("model default strip out", r.files["DECOMP"], b"hi")
    r = unzx02_model(["-o", "out.bin", "in.zx02"],
                     files={"in.zx02": tiny},
                     wfiles={"out.bin": b"old contents"})
    eq("model overwrite rc", r.rc, 0)
    eq("model overwrite bytes", r.files["OUT.BIN"], b"hi")

    # Malformed decode removes a pre-existing output file.
    r = unzx02_model(["-o", "out.bin", "bad.zx02"],
                     files={"bad.zx02": b"\x00"},
                     wfiles={"out.bin": b"old"})
    eq("model cleanup rc", r.rc, 1)
    check("OUT.BIN" not in r.files, "model malformed cleanup leaves no file")

    # unzx02 fixes: empty names, normalized inject sets, sink failure has no
    # committed bytes.
    r = unzx02_model(["-o", "", "in.zx02"], files={"in.zx02": tiny})
    eq("model empty out rc", r.rc, 1)
    eq("model empty out err", r.err,
       maux_text("unzx02: cannot create \n"))
    r = unzx02_model(["-o", "out.bin", "in.zx02"],
                     files={"in.zx02": tiny},
                     wfiles={"out.bin": b"old"},
                     open_error={"OUT.BIN"})
    eq("model normalized open_error rc", r.rc, 1)
    eq("model normalized open_error file", r.files.get("OUT.BIN"), b"old")
    r = unzx02_model(["-o", "-", "-"], stdin=build_stream(tok600),
                     write_error_fd={1: 0x27})
    eq("model write fail stdout empty", (r.rc, r.out), (1, b""))
    r = unzx02_model(["-o", "out.bin", "in.zx02"],
                     files={"in.zx02": build_stream(tok600)},
                     wfiles={"out.bin": None},
                     unlink_error={"out.bin"}, write_error_fd={4: 0x27})
    eq("model write fail + unlink fail", r.files.get("OUT.BIN"), b"")

    # dmesg model: option parse, help/usage, tail selection, text mode,
    # clear, errors.
    r = dmesg_model([], files={"dmesg": b"a\nb\n"})
    eq("dm all", (r[0], r[1], r[2]),
       (0, maux_text(b"a\nb\n"), b""))
    r = dmesg_model(["-n", "1"], files={"dmesg": b"a\nb\n"})
    eq("dm n1", r[1], maux_text(b"b\n"))
    r = dmesg_model(["-n", "0"], files={"dmesg": b"a\nb\n"})
    eq("dm n0", r[1], maux_text(b"a\nb\n"))
    r = dmesg_model(["-n", "2abc"], files={"dmesg": b"a\nb\n"})
    eq("dm strtol garbage", r[1], maux_text(b"a\nb\n"))
    r = dmesg_model(["-n", "1"], files={"dmesg": b"a\rb\r"})
    eq("dm cr only no LF", r[1], maux_text(b"a\rb\r"))
    r = dmesg_model([], files={"dmesg": b"a\x00b\nc\n"})
    eq("dm nul stops fputs", r[1], maux_text(b"a"))
    r = dmesg_model(["-h"])
    eq("dm help", (r[0], r[1], r[2]), (0, b"", DMESG_USAGE))
    r = dmesg_model(["-n"])
    eq("dm missing -n value", (r[0], r[1], r[2]), (2, b"", DMESG_USAGE))
    r = dmesg_model(["-n", "-h"], files={"dmesg": b"a\n"})
    eq("dm -n swallows -h", (r[0], r[1]), (0, maux_text(b"a\n")))
    r = dmesg_model(["-f", ""], files={"dmesg": b"a\n"})
    eq("dm empty -f", (r[0], r[2]),
       (1, maux_text("dmesg: cannot read \n")))
    r = dmesg_model(["-c", "-n", "1"], files={"dmesg": b"a\nb\nc\n"})
    eq("dm clear n1 stdout", r[1], maux_text(b"c\n"))
    eq("dm clear n1 file", r[3].get("DMESG"), b"")
    r = dmesg_model(["-f", "target"], files={})
    eq("dm missing -f", (r[0], r[2]),
       (1, maux_text("dmesg: cannot read target\n")))
    r = dmesg_model([], files={})
    eq("dm missing default", (r[0], r[2]),
       (1, maux_text("dmesg: cannot read /usr/log/dmesg\n")))
    r = dmesg_model([], files={"dmesg": b"a\n"},
                    read_error={"dmesg"})
    eq("dm read error existing file uses /var", (r[0], r[2]),
       (1, maux_text("dmesg: cannot read /var/log/dmesg\n")))
    r = dmesg_model([], files={"dmesg": b"a\n"},
                    open_error={"dmesg"})
    eq("dm open error existing file uses /var", (r[0], r[2]),
       (1, maux_text("dmesg: cannot read /var/log/dmesg\n")))
    r = dmesg_model(["-c"], wfiles={"target": b"a\n"},
                    dirs=("dmesg",))
    eq("dm dir default uses /usr", (r[0], r[2]),
       (1, maux_text("dmesg: cannot read /usr/log/dmesg\n")))


# ------------------------------------------------------------ guest runner

class Guest:
    def __init__(self, bins, harnesses, work):
        self.bins = bins
        self.harnesses = harnesses
        self.work = work
        self.runs = 0
        self.seq = 0

    def run(self, tool, args, stdin=b"", files=None, wfiles=None, dirs=(),
            harness="3188", maxcycles=MAX_CYCLES, create_error=(),
            unlink_error=(), open_error=(), read_error=(), write_error=(),
            read_error_fd=None, write_error_fd=None,
            read_chunk=None, write_chunk=None,
            fdstat=None, ttygeo=None, ttygeo_fail=(), log_io=False):
        self.runs += 1
        self.seq += 1
        d = self.work / ("r%04d-%s" % (self.seq, tool))
        d.mkdir()
        inp = d / "stdin"
        inp.write_bytes(stdin)
        outp = d / "out"
        errp = d / "err"
        logp = d / "sim.log"
        cmd = [
            str(self.harnesses[harness]), str(self.bins[tool]),
            str(inp), str(outp), str(errp), str(maxcycles),
        ]
        for a in [tool] + list(args):
            cmd += ["--arg", a]
        files = files or {}
        wfiles = wfiles or {}
        wpaths = {}
        for idx, (name, data) in enumerate(sorted(files.items())):
            p = d / ("r_%d" % idx)
            p.write_bytes(data)
            cmd += ["--rfile", "%s=%s" % (name, p)]
        for idx, (name, data) in enumerate(sorted(wfiles.items())):
            p = d / ("w_%d" % idx)
            if data is not None:
                p.write_bytes(data)
            wpaths[name] = (p, data)
            cmd += ["--wfile", "%s=%s" % (name, p)]
        for name in dirs:
            cmd += ["--dir", name]
        dumpdir = None
        if harness == "3204":
            dumpdir = d / "dump"
            dumpdir.mkdir()
            cmd += ["--dumpdir", str(dumpdir)]
        if harness == "3188":
            for name in create_error:
                cmd += ["--create-error", "%s:0x27" % name]
            for name in unlink_error:
                cmd += ["--unlink-error", "%s:0x27" % name]
            for name in open_error:
                cmd += ["--open-error", "%s:0x27" % name]
            for name in read_error:
                cmd += ["--read-error", "%s:0x27" % name]
            for name in write_error:
                cmd += ["--write-error", "%s:0x27" % name]
            for fd, code in sorted((read_error_fd or {}).items()):
                cmd += ["--read-error-fd", "%d:%d" % (fd, code)]
            for fd, code in sorted((write_error_fd or {}).items()):
                cmd += ["--write-error-fd", "%d:%d" % (fd, code)]
            for fd, n in sorted((read_chunk or {}).items()):
                cmd += ["--read-chunk", "%d:%d" % (fd, n)]
            for fd, n in sorted((write_chunk or {}).items()):
                cmd += ["--write-chunk", "%d:%d" % (fd, n)]
            for fd, val in sorted((fdstat or {}).items()):
                cmd += ["--fdstat", "%d:%d" % (fd, val)]
            for fd, cols, rows in (ttygeo or ()):
                cmd += ["--ttygeo", "%d:%dx%d" % (fd, cols, rows)]
            for fd in ttygeo_fail:
                cmd += ["--ttygeo-fail", "%d" % fd]
            if log_io:
                cmd += ["--log-io", "--log", str(logp)]
        else:
            check(not (create_error or unlink_error or open_error or
                       read_error or write_error or read_error_fd or
                       write_error_fd or read_chunk or write_chunk or
                       fdstat or ttygeo or ttygeo_fail),
                  "3204 cannot inject options")
        r = subprocess.run(cmd, capture_output=True, timeout=180)
        out = outp.read_bytes() if outp.is_file() else b""
        err = errp.read_bytes() if errp.is_file() else b""
        if r.returncode == 124 or r.returncode == 125:
            raise Failure("cmdsim %s rc=%d stderr=%s" %
                          (tool, r.returncode,
                           r.stderr.decode("latin1")[-400:]))
        final_files = {}
        if harness == "3204":
            for p in sorted(dumpdir.iterdir()):
                if p.is_file():
                    final_files[p.name.upper()] = p.read_bytes()
        else:
            # 3188 leaves an initially pre-existing --wfile host path alone
            # when the guest destroys it (present=0 is skipped on writeback);
            # an initially absent --wfile path stays absent on destroy and is
            # materialized on success.
            for name, (p, orig) in wpaths.items():
                k = fs_key(name)
                if k in final_files:
                    continue
                if p.is_file():
                    final_files[k] = p.read_bytes()
                elif orig is not None:
                    final_files[k] = orig
        return Result(r.returncode, out, err, final_files, self.runs)


def check_unzx(g, args, stdin=b"", files=None, wfiles=None, dirs=(),
               harness="3204", maxcycles=MAX_CYCLES, compare_files=True,
               **inject):
    files = files or {}
    wfiles = wfiles or {}
    exp = unzx02_model(args, stdin=stdin, files=files, wfiles=wfiles,
                       dirs=dirs,
                       create_error=inject.get("create_error"),
                       unlink_error=inject.get("unlink_error"),
                       open_error=inject.get("open_error"),
                       read_error=inject.get("read_error"),
                       write_error=inject.get("write_error"),
                       read_error_fd=inject.get("read_error_fd"),
                       write_error_fd=inject.get("write_error_fd"),
                       stderr_write_error=inject.get(
                           "stderr_write_error", False))
    got = g.run("unzx02", args, stdin=stdin, files=files, wfiles=wfiles,
                dirs=dirs, harness=harness, maxcycles=maxcycles,
                create_error=inject.get("create_error", ()),
                unlink_error=inject.get("unlink_error", ()),
                open_error=inject.get("open_error", ()),
                read_error=inject.get("read_error", ()),
                write_error=inject.get("write_error", ()),
                read_error_fd=inject.get("read_error_fd"),
                write_error_fd=inject.get("write_error_fd"),
                read_chunk=inject.get("read_chunk"),
                write_chunk=inject.get("write_chunk"),
                log_io=inject.get("log_io", False))
    eq("unzx02 args=%r rc" % (args,), got.rc, exp.rc)
    eq("unzx02 args=%r stdout" % (args,), got.out, exp.out)
    eq("unzx02 args=%r stderr" % (args,), got.err, exp.err)
    if compare_files and harness == "3204":
        eq("unzx02 args=%r files" % (args,), got.files, exp.files)
    if compare_files and harness == "3188":
        # Compare all final host paths derivable from --wfile and (if any)
        # guest-created outputs we deliberately stage as absent --wfile.
        expect_host = {}
        for name, data in wfiles.items():
            k = fs_key(name)
            if k in exp.files:
                expect_host[k] = exp.files[k]
            elif data is not None:
                # 3188 quirk: destroyed pre-existing wfile host is unchanged.
                expect_host[k] = data
            else:
                pass
        eq("unzx02 args=%r host wfiles" % (args,), got.files, expect_host)
    return got, exp


def check_dmesg(g, args, files=None, wfiles=None, dirs=(),
                open_error=None, read_error=None, read_error_fd=None):
    files = files or {}
    wfiles = wfiles or {}
    exp_rc, exp_out, exp_err, exp_files = dmesg_model(
        args, files=files, wfiles=wfiles, dirs=dirs,
        open_error=open_error, read_error=read_error,
        read_error_fd=read_error_fd)
    got = g.run("dmesg", args, files=files, wfiles=wfiles, dirs=dirs,
                harness="3188", open_error=open_error or (),
                read_error=read_error or (),
                read_error_fd=read_error_fd)
    eq("dmesg args=%r rc" % (args,), got.rc, exp_rc)
    eq("dmesg args=%r stdout" % (args,), got.out, exp_out)
    eq("dmesg args=%r stderr" % (args,), got.err, exp_err)
    expect_host = {}
    for name, data in wfiles.items():
        k = fs_key(name)
        if k in exp_files:
            expect_host[k] = exp_files[k]
        elif data is not None:
            expect_host[k] = data
    eq("dmesg args=%r host wfiles" % (args,), got.files, expect_host)
    return got


# --------------------------------------------------------------- test cases

def fixtures():
    f = {}
    f["tiny_stream"] = build_stream([("lit", b"hi")])
    f["tiny_plain"] = b"hi"
    f["range_stream"] = build_stream([("lit", bytes(range(256)))])
    f["range_plain"] = bytes(range(256))
    f["crlf_stream"] = build_stream([
        ("lit", b"line1\nline2\rline3\r\n\x8a\x8d\x0a\x0d end"),
    ])
    f["crlf_plain"] = b"line1\nline2\rline3\r\n\x8a\x8d\x0a\x0d end"
    f["abab"] = build_stream([("lit", b"AB"), ("new", 2, 4)])
    f["abab_plain"] = b"ABABAB"
    xyz_tokens = [("lit", b"XYZ"), ("new", 3, 2),
                  ("lit", b"Q"), ("rep", 3)]
    f["xyz"] = build_stream(xyz_tokens)
    f["xyz_plain"] = simulate_tokens(xyz_tokens)
    for n in (511, 512, 513):
        if n == 511:
            tokens = [("lit", b"A" * 256), ("rep", 1), ("lit", b"B" * 254)]
        elif n == 512:
            tokens = [("lit", b"A" * 256), ("rep", 1), ("lit", b"B" * 255)]
        else:
            tokens = [("lit", b"A" * 256), ("rep", 1), ("lit", b"B" * 256)]
        f["size%d_stream" % n] = build_stream(tokens)
        f["size%d_plain" % n] = simulate_tokens(tokens)
    tok600 = [("lit", b"A" * 256), ("rep", 1),
              ("lit", b"B" * 256), ("rep", 1), ("lit", b"C" * 86)]
    f["plain600"] = simulate_tokens(tok600)
    f["valid600_stream"] = build_stream(tok600)
    f["trunc600_stream"] = build_stream(tok600, end=False)
    f["bad_ref"] = build_stream([("lit", b"A"), ("new", 2, 2)])
    f["bad_ref_tail"] = f["tiny_stream"] + b"\xDE\xAD\xBE\xEF"
    f["trunc_tiny_1"] = f["tiny_stream"][:1]
    f["trunc_tiny_2"] = f["tiny_stream"][:2]
    f["trunc_range_mid"] = f["range_stream"][:7]
    # 16 literal runs of 256 bytes separated by 1-byte rep matches:
    # 16*256 + 15 = 4111 bytes; then an offset-4096 5-byte copy exercises the
    # full ring window and wrap. An offset-4097 request is rejected.
    chunks = []
    for idx in range(16):
        if idx:
            chunks.append(("rep", 1))
        chunks.append(("lit", bytes((idx * 17 + i) & 0xFF
                                    for i in range(256))))
    f["ring_tokens"] = chunks
    f["ring_base_plain"] = simulate_tokens(chunks)
    ring_ok_tokens = list(chunks) + [("new", 4096, 5)]
    f["ring_ok_stream"] = build_stream(ring_ok_tokens)
    f["ring_ok_plain"] = simulate_tokens(ring_ok_tokens)
    ring_bad_tokens = list(chunks) + [("new", 4097, 2)]
    f["ring_bad_stream"] = build_stream(ring_bad_tokens)
    # dmesg fixtures: raw log files whose bytes go through lf_tail and then
    # stdout's maux text mode (LF/CR -> $8D, bit 7 set on every byte).
    f["dm_basic"] = b"a\nb\nc\n"
    f["dm_empty"] = b""
    f["dm_nolf"] = b"one\rtwo\r"
    f["dm_no_nl"] = b"a\nb"
    f["dm_only_nl"] = b"\n"
    f["dm_two_nl"] = b"a\n\n"
    f["dm_lead_nl"] = b"\na\nb\n"
    f["dm_mixed"] = (b"alpha\rbeta\ngamma\r\n"
                     b"HIGH\x8a\x8d\x0a\x0d\x00tail\nlast")
    f["dm_long"] = b"L" * 600 + b"\n"
    return f


def case_cli_help_unzx(g, f):
    # cli_help scans leading dash tokens, stops at operand/--; help writes
    # usage on stderr and exits 0.
    for args in ([], ["-h"], ["--help"], ["-h", "missing.zx02"],
                 ["--help", "missing.zx02"], ["-o", "-h"],
                 ["-o", "--help"], ["-x", "--help"]):
        check_unzx(g, args, harness="3188")
    # Invalid/extra operands: rc 2 usage on stderr, no file changes.
    for args in (["-x"], ["--"], ["--", "in.zx02"], ["-o"],
                 ["-o", "out"], ["in.zx02", "-h"],
                 ["in.zx02", "--help"], ["in.zx02", "-x"],
                 ["in.zx02", "out", "extra"],
                 ["-o", "out", "in.zx02", "extra"],
                 ["-o", "out", "in.zx02", "out2"],
                 ["-o", "out", "in.zx02", "out3", "-o", "x"],
                 ["-ofoo"], ["-o-"], ["-h", "in.zx02", "extra"]):
        check_unzx(g, args, harness="3188")
    # Empty argv[1] is an input operand (maux_mkpath rejects it).
    check_unzx(g, [""], harness="3188")
    check_unzx(g, ["-o", "", "in.zx02"],
               files={"in.zx02": f["tiny_stream"]}, harness="3188")
    check_unzx(g, ["in.zx02", ""],
               files={"in.zx02": f["tiny_stream"]}, harness="3188")


def case_unzx_options_order(g, f):
    tiny = f["tiny_stream"]
    files = {"in.zx02": tiny}
    # Options may follow the operand; repeated -o is last-wins; positional
    # output before -o is never opened.
    check_unzx(g, ["in.zx02", "-o", "out.bin"], files=files,
               wfiles={"out.bin": None}, harness="3204")
    check_unzx(g, ["-o", "a.out", "-o", "b.out", "in.zx02"], files=files,
               wfiles={"a.out": None, "b.out": None}, harness="3204")
    check_unzx(g, ["in.zx02", "first.out", "-o", "second.out"],
               files=files,
               wfiles={"first.out": b"KEEP", "second.out": None},
               harness="3204")
    # Positional output and explicit stdout.
    check_unzx(g, ["in.zx02", "out.bin"], files=files,
               wfiles={"out.bin": None}, harness="3204")
    check_unzx(g, ["-o", "-", "in.zx02"], files=files, harness="3204")
    check_unzx(g, ["in.zx02", "-"], files=files, harness="3204")


def case_unzx_output_names(g, f):
    tiny = f["tiny_stream"]
    # .zx02 suffix stripped only when len > 5; otherwise .out appended.
    check_unzx(g, ["prog.zx02"], files={"prog.zx02": tiny},
               wfiles={"prog": None}, harness="3204")
    check_unzx(g, ["data.bin"], files={"data.bin": tiny},
               wfiles={"data.bin.out": None}, harness="3204")
    check_unzx(g, [".zx02"], files={".zx02": tiny},
               wfiles={".zx02.out": None}, harness="3204")
    # Input "-" with no explicit output infers "-.out" (a file), not stdout.
    check_unzx(g, ["-"], stdin=tiny, wfiles={"-.out": None},
               harness="3204")
    # Explicit "-o -" or positional "-" emits binary stdout.
    check_unzx(g, ["-o", "-", "-"], stdin=tiny, harness="3204")
    check_unzx(g, ["-", "-"], stdin=tiny, harness="3204")
    # Empty stdin is a truncated stream (fails after opening output).
    check_unzx(g, ["-o", "-", "-"], stdin=b"", harness="3204")
    # Output-name length checks happen before any open.
    check_unzx(g, ["a" * 96 + ".zx02"], harness="3204")
    check_unzx(g, ["b" * 91], harness="3204")


def case_unzx_decode(g, f):
    # Literal only, full 0x00..0xff payload (LF/CR/high-bit preserved raw),
    # CR/LF/lone-high-bit payload, new offset + rep states.
    for name, stream, plain in (
        ("tiny", f["tiny_stream"], f["tiny_plain"]),
        ("range", f["range_stream"], f["range_plain"]),
        ("crlf", f["crlf_stream"], f["crlf_plain"]),
        ("abab", f["abab"], f["abab_plain"]),
        ("xyz", f["xyz"], f["xyz_plain"]),
    ):
        check_unzx(g, ["in.zx02"], files={"in.zx02": stream},
                   wfiles={"in": None}, harness="3204")
        check_unzx(g, ["-o", "-", "-"], stdin=stream, harness="3204")
    # Trailing bytes after the end marker are ignored.
    check_unzx(g, ["in.zx02"], files={"in.zx02": f["bad_ref_tail"]},
               wfiles={"in": None}, harness="3204")
    # Streams that fail before any output or at malformed references.
    for stream in (f["bad_ref"], f["trunc_tiny_1"], f["trunc_tiny_2"],
                   f["trunc_range_mid"], b"", b"\x00"):
        check_unzx(g, ["in.zx02"], files={"in.zx02": stream},
                   wfiles={"in": None}, harness="3204")
        check_unzx(g, ["-o", "-", "-"], stdin=stream, harness="3204")


def case_unzx_buffer_and_errors(g, f):
    # Exact 511/512/513-byte decoder output buffering on stdout and file;
    # 600-byte stream truncated/failed: exactly one 512-byte chunk reaches
    # stdout, final 88 bytes are not flushed, file output is removed.
    for n in (511, 512, 513):
        check_unzx(g, ["-o", "-", "-"], stdin=f["size%d_stream" % n],
                   harness="3204")
        check_unzx(g, ["in.zx02"], files={"in.zx02": f["size%d_stream" % n]},
                   wfiles={"in": None}, harness="3204")
    check_unzx(g, ["-o", "-", "-"], stdin=f["trunc600_stream"],
               harness="3204")
    check_unzx(g, ["in.zx02"], files={"in.zx02": f["trunc600_stream"]},
               wfiles={"in": None}, harness="3204")
    # Pre-existing output is truncated on success and unlinked on failure.
    check_unzx(g, ["-o", "out.bin", "in.zx02"],
               files={"in.zx02": f["tiny_stream"]},
               wfiles={"out.bin": b"OLD-CONTENT-LONGER"},
               harness="3204")
    check_unzx(g, ["-o", "out.bin", "bad.zx02"],
               files={"bad.zx02": f["bad_ref"]},
               wfiles={"out.bin": b"OLD-CONTENT"}, harness="3204")
    # Natural input open failures (missing, directory); output target dir.
    check_unzx(g, ["missing.zx02"], harness="3204")
    check_unzx(g, ["-o", "out.bin", "indir"], dirs=("indir",),
               harness="3188")
    check_unzx(g, ["-o", "outdir", "in.zx02"],
               files={"in.zx02": f["tiny_stream"]}, dirs=("outdir",),
               harness="3204")


def case_unzx_ring_window(g, f):
    # Full 4096-byte window copy (and ring wrap) succeeds; offset 4097 is
    # rejected even though it is <= dpos.
    check_unzx(g, ["-o", "ring.bin", "ring.zx02"],
               files={"ring.zx02": f["ring_ok_stream"]},
               wfiles={"ring.bin": None}, harness="3204",
               maxcycles=MAX_CYCLES_LARGE)
    check_unzx(g, ["-o", "ring.bin", "ring.zx02"],
               files={"ring.zx02": f["ring_bad_stream"]},
               wfiles={"ring.bin": None}, harness="3204",
               maxcycles=MAX_CYCLES_LARGE)


def case_unzx_injections(g, f):
    tiny = f["tiny_stream"]
    # Input open failure via SYS_OPEN error; output is never touched/created.
    check_unzx(g, ["-o", "out.bin", "in.zx02"],
               files={"in.zx02": tiny}, wfiles={"out.bin": None},
               harness="3188", open_error={"in.zx02"})
    # Output create/open failures (pre-existing and absent targets).
    check_unzx(g, ["-o", "out.bin", "in.zx02"],
               files={"in.zx02": tiny}, wfiles={"out.bin": None},
               harness="3188", create_error={"out.bin"})
    check_unzx(g, ["-o", "out.bin", "in.zx02"],
               files={"in.zx02": tiny}, wfiles={"out.bin": b"KEEP"},
               harness="3188", open_error={"out.bin"})
    # Read failures on file and stdin; output cleaned up.
    check_unzx(g, ["-o", "out.bin", "in.zx02"],
               files={"in.zx02": tiny}, wfiles={"out.bin": None},
               harness="3188", read_error={"in.zx02"})
    check_unzx(g, ["-o", "-", "-"], stdin=tiny, harness="3188",
               read_error_fd={0: 0x27})
    # Write failures on file output (small final flush and 600-byte mid
    # stream flush) and on binary stdout.
    check_unzx(g, ["-o", "out.bin", "in.zx02"],
               files={"in.zx02": tiny}, wfiles={"out.bin": None},
               harness="3188", write_error={"out.bin"})
    check_unzx(g, ["-o", "out.bin", "in.zx02"],
               files={"in.zx02": f["valid600_stream"]},
               wfiles={"out.bin": None}, harness="3188",
               write_error={"out.bin"})
    check_unzx(g, ["-o", "-", "-"], stdin=tiny, harness="3188",
               write_error_fd={1: 0x27})
    check_unzx(g, ["-o", "-", "-"], stdin=f["valid600_stream"],
               harness="3188", write_error_fd={1: 0x27})
    # Unlink failure leaves the truncated (empty) output file in place.
    check_unzx(g, ["-o", "out.bin", "bad.zx02"],
               files={"bad.zx02": f["bad_ref"]}, wfiles={"out.bin": None},
               harness="3188", unlink_error={"out.bin"})
    # stderr write failure suppresses the diagnostic, keeps rc/cleanup.
    check_unzx(g, ["in.zx02"], files={"in.zx02": f["bad_ref"]},
               wfiles={"in": None}, harness="3188",
               write_error_fd={2: 0x27})


def case_unzx_chunks_and_logio(g, f):
    # Partial SYS_READ/SYS_WRITE chunks and the 512-byte READ/WRITE sizes.
    stream600 = f["valid600_stream"]
    plain600 = f["plain600"]
    check_unzx(g, ["-o", "out.bin", "in.zx02"],
               files={"in.zx02": stream600}, wfiles={"out.bin": None},
               harness="3188", read_chunk={3: 7}, write_chunk={4: 11},
               log_io=True)
    check_unzx(g, ["-o", "-", "-"], stdin=stream600, harness="3188",
               write_chunk={1: 17}, log_io=True)
    # Verify the tool asks for 512-byte reads/writes in the harness log.
    got = g.run("unzx02", ["-o", "out.bin", "in.zx02"], harness="3188",
                stdin=b"", files={"in.zx02": stream600},
                wfiles={"out.bin": None}, log_io=True)
    log = (g.work / ("r%04d-unzx02" % g.seq) / "sim.log").read_text(
        encoding="latin1", errors="replace")
    check("syscall?" not in log, "unexpected log marker")
    # logline format in cmdsim_a2_3188: read/write records include req/trans.
    check(re.search(r"read fd=3 req=512", log) is not None,
          "expected 512-byte SYS_READ requests in log:\n%s" % log[:1200])
    check(re.search(r"write fd=4 .*req=512", log) is not None,
          "expected 512-byte SYS_WRITE request in log:\n%s" % log[:1200])
    # The success above must have written the exact 600-byte output.
    eq("logio plain600", got.files.get("OUT.BIN"), plain600)


def case_dmesg_cli_options(g, f):
    basic = f["dm_basic"]
    wf = {"dmesg": basic, "target": b"T1\nT2\n"}
    # Bare default, repeated/ordered options, last -f/-n wins, -c sticky.
    for args in (
        [], ["-n", "1"], ["-n", "2"], ["-n", "3"], ["-n", "99"],
        ["-n", "0"], ["-n", "-1"], ["-n", "+2"], ["-n", " 2"],
        ["-n", "2abc"], ["-n", ""], ["-n", "1", "-n", "2"],
        ["-f", "target"], ["-f", "dmesg"],
        ["-f", "target", "-f", "dmesg"],
        ["-f", "dmesg", "-f", "target"],
        ["-c"], ["-c", "-c"], ["-c", "-n", "1"],
        ["-n", "1", "-c"], ["-f", "target", "-c"],
        ["-h"], ["--help"], ["-h", "extra"], ["--help", "-c"],
        ["-c", "-h"], ["-n", "2", "-h"], ["-h", "-x"],
        # -n/-f swallow the next token verbatim, even -h/--help/-c.
        ["-n", "-h"], ["-n", "--help"], ["-n", "-c"],
        ["-f", "-c"], ["-f", "--help"], ["-f", "-n"],
        # Unknown first token beats later help; all malformed forms rc 2.
        ["-x", "-h"], ["-n"], ["-f"], ["-x"], ["--"], ["-"], [""],
        ["foo"], ["-n2"], ["-cn"], ["-ch"], ["--n"], ["-f=x"],
        ["-n", "2", "extra"], ["-c", "extra"],
        ["-n", "1", "foo"], ["-f", "target", "--"],
    ):
        check_dmesg(g, args, wfiles=wf)


def case_dmesg_tail_selection(g, f):
    # Default and explicit paths, raw-byte tail selection edges, CR/LF/
    # high-bit/NUL data, empty/no-trailing/naked-LF files, and >512-byte
    # text output.
    check_dmesg(g, [], files={"dmesg": f["dm_basic"]})
    check_dmesg(g, ["-f", "/usr/log/dmesg"],
                files={"dmesg": f["dm_basic"]})
    check_dmesg(g, ["-f", "some/dir/dmesg", "-n", "2"],
                files={"dmesg": f["dm_basic"]})
    check_dmesg(g, ["-f", "target"], files={"target": f["dm_basic"]})
    for data in (f["dm_empty"], f["dm_nolf"], f["dm_no_nl"],
                 f["dm_only_nl"], f["dm_two_nl"], f["dm_lead_nl"],
                 f["dm_mixed"], f["dm_long"]):
        for args in ([], ["-n", "1"], ["-n", "2"], ["-n", "3"],
                     ["-n", "99"], ["-n", "0"], ["-n", "-5"]):
            check_dmesg(g, args, files={"dmesg": data})


def case_dmesg_errors_and_clear(g, f):
    # Missing/empty/dir paths and injected open/read failures: rc 1, exact
    # error path, file untouched, no clear side effect.
    check_dmesg(g, [])
    check_dmesg(g, ["-f", "target"])
    check_dmesg(g, ["-f", "/nope/file"])
    check_dmesg(g, ["-f", ""])
    check_dmesg(g, ["-f", "target", "-c"])
    check_dmesg(g, ["-f", "target", "-c"], wfiles={"target": b"KEEP\n"})
    check_dmesg(g, ["-f", "indir"], dirs=("indir",))
    check_dmesg(g, ["-f", "indir", "-c"], dirs=("indir",))
    check_dmesg(g, ["-c"], wfiles={"target": b"KEEP\n"},
                dirs=("dmesg",))
    check_dmesg(g, ["-f", "target"], files={"target": b"T\n"},
                open_error={"target"})
    check_dmesg(g, ["-f", "target"], files={"target": b"T\n"},
                open_error={"TARGET"})
    check_dmesg(g, ["-c"], wfiles={"dmesg": b"a\nb\n"},
                open_error={"dmesg"})
    check_dmesg(g, ["-c"], wfiles={"target": b"T\n"},
                open_error={"target"})
    check_dmesg(g, [], files={"dmesg": b"a\nb\n"},
                read_error={"dmesg"})
    check_dmesg(g, ["-f", "target", "-c"],
                wfiles={"target": b"a\nb\n"}, read_error={"target"})
    check_dmesg(g, [], wfiles={"dmesg": b"a\nb\n"},
                read_error_fd={3: 0x27})
    # Clear only after a successful read; selected lines print first.
    check_dmesg(g, ["-c"], wfiles={"dmesg": f["dm_basic"]})
    check_dmesg(g, ["-c", "-n", "1"], wfiles={"dmesg": f["dm_basic"]})
    check_dmesg(g, ["-c", "-n", "2"], wfiles={"dmesg": f["dm_basic"]})
    check_dmesg(g, ["-c"], wfiles={"dmesg": f["dm_mixed"]})
    check_dmesg(g, ["-c"], wfiles={"dmesg": f["dm_no_nl"]})
    check_dmesg(g, ["-c"], wfiles={"dmesg": f["dm_empty"]})
    check_dmesg(g, ["-c", "-h"], wfiles={"dmesg": f["dm_basic"]})
    check_dmesg(g, ["-c", "-x"], wfiles={"dmesg": f["dm_basic"]})


CASES = [
    ("unzx02-cli-help", lambda g, f: case_cli_help_unzx(g, f)),
    ("unzx02-option-order", lambda g, f: case_unzx_options_order(g, f)),
    ("unzx02-output-names", lambda g, f: case_unzx_output_names(g, f)),
    ("unzx02-decode", lambda g, f: case_unzx_decode(g, f)),
    ("unzx02-buffer-errors", lambda g, f: case_unzx_buffer_and_errors(g, f)),
    ("unzx02-ring-window", lambda g, f: case_unzx_ring_window(g, f)),
    ("unzx02-injections", lambda g, f: case_unzx_injections(g, f)),
    ("unzx02-chunks-logio", lambda g, f: case_unzx_chunks_and_logio(g, f)),
    ("dmesg-cli-options", lambda g, f: case_dmesg_cli_options(g, f)),
    ("dmesg-tail-selection", lambda g, f: case_dmesg_tail_selection(g, f)),
    ("dmesg-errors-clear", lambda g, f: case_dmesg_errors_and_clear(g, f)),
]


# --------------------------------------------------------------- card stage

def find_card(path):
    if path:
        p = Path(path)
        return p if p.is_file() else None
    return CARD_DEFAULT if CARD_DEFAULT.is_file() else None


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
        n, h = PINNED[t]
        check(len(raw) == n and sha == h,
              "%s /bin/%s provenance mismatch: size=%d sha256=%s" %
              (source, t, len(raw), sha))


def compile_harness(harness, exe, work):
    if not harness.is_file():
        raise SetupError("missing harness %s" % harness)
    vr = ROOT / "tools" / "vendor" / "vrEmu6502" / "src"
    cmd = [
        "gcc", "-std=gnu99", "-O2", "-Wall", "-Wextra", "-Werror",
        "-Wno-error=maybe-uninitialized", "-DVR_EMU_6502_STATIC",
        "-I", str(vr), "-o", str(exe), str(harness),
        str(vr / "vrEmu6502.c"),
    ]
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode != 0:
        raise SetupError("%s compile failed:\n%s" %
                         (harness.name, r.stderr[-1500:]))
    return exe


# --------------------------------------------------------------- cardless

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
            r"['\"](?:unzx02|dmesg|zx02)['\"]")),
    ]
    for label, rx in bad_patterns:
        ck(not rx.search(body), "no host-tool oracle marker: %s" % label)
    head10 = "\n".join(src.splitlines()[:10])
    ck(not re.search(r"^# a2-host-only:\s*yes", head10, re.M),
       "card-dependent suite does not opt into --host-only")
    ck("--cardless" in src and "A2_ALLOW_SKIP" in src,
       "cardless structural mode and explicit SKIP guard present")
    ck("def zx02_decode_model(" in src and "def unzx02_model(" in src and
       "def dmesg_model(" in src and "def build_stream(" in src and
       "def simulate_tokens(" in src,
       "independent source-derived models present")
    ck('TOOLS = ("unzx02", "dmesg")' in src and
       PINNED["unzx02"] == (
           7203,
           "71d3f4bd9363b3e5fa05c7cc952e23e5e5a7ef655deae35e8f13a374b2e0f7b0") and
       PINNED["dmesg"] == (
           14198,
           "395d818fcc9d47f11880f27aa538d2071e228cf53cd6a9b1ad576b954517699c"),
       "shipped /bin/unzx02 and /bin/dmesg provenance pins present")
    ck(not re.search(r"shutil\.which|os\.system|subprocess\.getoutput",
                     body), "no host PATH/GNU shim markers")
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
    markers_3188 = (
        "SYSCALL_PC 0xFF00", "SYS_OPEN", "SYS_READ", "SYS_WRITE",
        "case 0xC0:", "case 0xC1:", "case 0xC8:", "case 0xCA:",
        "case 0xCB:", "case 0xCC:", "case 0xD0:", "--rfile",
        "--wfile", "--dir", "--create-error", "--unlink-error",
        "--open-error", "--read-error", "--write-error",
        "--read-error-fd", "--write-error-fd", "--read-chunk",
        "--write-chunk", "--ttygeo", "--ttygeo-fail", "--log-io",
        "vrEmu6502",
    )
    markers_3204 = (
        "SYSCALL_PC 0xFF00", "case 0xC0:", "case 0xC1:", "case 0xC8:",
        "case 0xCA:", "case 0xCB:", "case 0xCC:", "case 0xD0:",
        "--rfile", "--wfile", "--dir", "--dumpdir", "vrEmu6502",
    )
    for harness, markers in ((HARNESS_3188, markers_3188),
                             (HARNESS_3204, markers_3204)):
        ck(harness.is_file(),
           "tracked cmdsim harness present: %s" % harness.name)
        htext = harness.read_text(encoding="utf-8", errors="replace") \
            if harness.is_file() else ""
        for marker in markers:
            ck(marker in htext,
               "%s marker: %s" % (harness.name, marker))
    work_root = ROOT / "build" / "tmp"
    work_root.mkdir(parents=True, exist_ok=True)
    work = Path(tempfile.mkdtemp(prefix="a2-3866-cardless-",
                                 dir=str(work_root)))
    try:
        for name, harness in (("3188", HARNESS_3188),
                              ("3204", HARNESS_3204)):
            try:
                compile_harness(harness, work / ("cmdsim_" + name), work)
                ck(True, "cmdsim_a2_%s compiles (-Werror, vrEmu6502)" % name)
            except SetupError as exc:
                ck(False, "cmdsim_a2_%s compiles (-Werror, vrEmu6502)" % name,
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
        print("A2-3866: FAIL (%d cardless structural failures)" % failed)
        return 1
    print("SUMMARY: %d cardless structural checks passed; shipped-binary "
          "behavioral suite SKIPPED (no staged card; 0 guest runs, "
          "0 MAME boots)" % len(checks))
    print("A2-3866: SKIP (cardless structural stage passed; shipped-binary "
          "behavioral suite skipped without a staged card)")
    # A2_ALLOW_SKIP: explicit --cardless structural-stage contract; never PASS.
    return 0


def main(argv=None):
    ap = argparse.ArgumentParser(
        description="A2-3866 shipped 65C02 unzx02/dmesg option and edge "
                    "suite")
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
            for t in TOOLS:
                p = bd / t
                if not p.is_file():
                    raise SetupError("missing %s in --bin-dir" % p)
                bins[t] = p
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
            print("A2-3866 card: %s size=%d sha256=%s" %
                  (card, card.stat().st_size, card_sha))
        self_check_models()
        print("A2-3866 oracle: independent source-model self-check PASS")
        work_root = ROOT / "build" / "tmp"
        work_root.mkdir(parents=True, exist_ok=True)
        work = Path(tempfile.mkdtemp(prefix="a2-3866-", dir=str(work_root)))
        try:
            if bins is None:
                bins = extract_bins(card, work)
                verify_binaries(bins, "card %s" % card)
            harnesses = {
                "3188": compile_harness(HARNESS_3188,
                                         work / "cmdsim_3188", work),
                "3204": compile_harness(HARNESS_3204,
                                         work / "cmdsim_3204", work),
            }
            g = Guest(bins, harnesses, work)
            fixtures_map = fixtures()
            failures = []
            for name, fn in CASES:
                before = g.runs
                try:
                    fn(g, fixtures_map)
                    print("PASS %-58s %3d runs" %
                          (name, g.runs - before))
                except Exception as exc:
                    failures.append((name, str(exc)))
                    print("FAIL %-58s %3d runs" %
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
                print("A2-3866: FAIL (%d failed cases)" % len(failures))
                return 1
            print("SUMMARY: %d cases, %d shipped-binary guest runs, "
                  "0 failed, 0 MAME boots" % (len(CASES), g.runs))
            print("A2-3866: PASS (%d cases, %d guest runs, 0 MAME boots; "
                  "shipped /bin/unzx02 and /bin/dmesg)" %
                  (len(CASES), g.runs))
            return 0
        finally:
            if args.keep:
                print("work dir kept: %s" % work)
            else:
                shutil.rmtree(work, ignore_errors=True)
    except SetupError as exc:
        print("A2-3866: SETUP ERROR: %s" % exc, file=sys.stderr)
        return 2
    except Failure as exc:
        print("A2-3866: FAIL: %s" % exc, file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
