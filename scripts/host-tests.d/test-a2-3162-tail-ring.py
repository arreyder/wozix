#!/usr/bin/env python3
"""A2-3162 -- shipped 65C02 tail -c byte-ring wrap regression + edge HOST suite.

Runs the actual 65C02 native /bin/tail binary under cmdsim_a2_3162.c /
vrEmu6502 with a deterministic host $FF00 syscall shim.  The binary is
extracted from the staged maux-direct-workstation.hdv when that card ships
the native tail; when the card ships the A2-3093 promoted sbase tail, this
suite verifies the fixed native tail from third_party/src/maux-patched/
build/tail.bin (the promoted card binary is covered by
scripts/test-a2-3157-cmd-opt.py).  No host GNU mock implementation is
exercised: every assertion below is against the shipped guest binary, with
expected bytes derived from an independent source-level model of tail.s /
tailin.s (and literal byte pins on critical vectors).

The A2-3157 finding: tail.s :bploop computed its -c ring index as
(PRINTSTRT + PIDX) & 0xFF and subtracted CNBYTES only when that low byte was
>= CNBYTES; the dropped 6502 ADC carry duplicated/dropped ring slots for
CNBYTES >= 129 once the sum crossed $100.  A2-3162 fixes :bploop to keep a
running 8-bit CURIDX that starts at PRINTSTRT and wraps modulo CNBYTES.
This suite pins the corrected bytes, including the minimal 257-byte
A*256+B / -c 255 vector (expects 254 A's + B), every n=1..255 at a wrapped
PRINTSTRT=n-1, and every PRINTSTRT offset for n=255.

Coverage:
  * tail_usage_options_and_errors -- -n/-N/-c forms, invalid options and caps,
    sticky -c/shared accumulator quirks, --, stdin/file/pipe, open/read/dir
    errors, -f stdin vs file tick refusal, chunked reads, exit codes 0/1/2.
  * tail_line_endings_and_files -- LF/CR/$8D/CRLF/mixed, unterminated EOF,
    NUL truncation, empty input, stdin/file/pipe, chunked reads, literal pins.
  * tail_line_ring_caps_and_split -- 70-line ring, 64-line cap and 65/huge
    rejection, forced 255-byte splits, 255+CR empty line, chunked file.
  * tail_byte_ring_fix_regression -- minimal repro, 300-byte pattern, all
    n=1..255 wrapped rings, all 255 PRINTSTRT offsets at n=255, boundary
    sizes, -c cap rejection, raw NUL, chunked file/stdin/pipe.
  * tail_stress_2000_lines_and_16k -- 2,000-line >=16 KiB corpora with CR,
    CRLF, LF-only (forced 255-byte split chain), and high-bit $8D endings;
    default, -n64, -c255, stdin/pipe, chunked file/stdin, rc0/no errors.

Cardless mode is explicit (`--cardless`) and checks the tracked
harness/script/patch/wiring structural invariants and the model self-check
only; it reports STRUCTURAL ONLY / shipped binary NOT RUN and never claims a
behavioral PASS.  Normal mode requires the staged card (or --card/--bin-dir)
and exits 2 with SETUP ERROR when no card is present (the script never reports
SKIP).

Known pre-existing limitations pinned by this suite (unchanged by A2-3162;
see the PR body follow-up note): a guest read error is treated as EOF with rc
0, LF ($0A) is not a line terminator, line mode truncates at NUL, -n counts
wrap at 16 bits, and the -c/-n accumulator is sticky.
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

ROOT = Path(__file__).resolve().parents[2]  # scripts/host-tests.d/<name>.py
CARD_CANDIDATES = (ROOT / "build" / "disks" / "maux-direct-workstation.hdv",)
TOOLS = ("tail",)
ABSENT: Tuple[str, ...] = ()

# Pin the fixed shipped binary (size, sha256).  The card is rebuilt
# deterministically with SOURCE_DATE_EPOCH=1767225600.  Base (pre-A2-3162)
# /bin/tail was 3279 B 9a2f80ddf7c24f10825aa49ea5b981247c1a867e96f1e6159b94d852fb1805c6.
EXPECTED = {
    "tail": (
        3286,
        "298dbf7c3d7f55331b7bc59d0d0573488362b0d0e75294a5671e3c983bf9f640",
    ),
}
# A2-3093/A2-3356/A2-3452: exact pin of the promoted sbase /bin/tail.  When
# the card ships these bytes, the native fixed tail regression binary comes
# from the patched maux build tree (same bytes as EXPECTED above).
SBASE_PROMOTED_TAIL = (
    19551,
    "003386c7df0cb39d48f4d9df265544617077dabe736fe1dc7762497500de3c0e",  # pin-ok: A2-3907 follow-up PD_STAT stat.c/layout pin; deterministic SOURCE_DATE_EPOCH card build; sbase tail promoted by A2-3093/A2-3356/A2-3452
)
NATIVE_TAIL_REL = Path("third_party/src/maux-patched/build/tail.bin")

HARNESS_REL = Path("os/maux/direct/test/cmdsim_a2_3162.c")
PATCH_REL = Path("third_party/patches/maux/0044-A2-3162-tail-c-ring-index.patch")
TAIL_USAGE = b"usage: tail [-f] [-n N | -N | -c N] [file]"

# ---------------------------------------------------------------------------
# byte helpers / independent source-level models
# ---------------------------------------------------------------------------
class SetupError(Exception):
    pass


class Failure(Exception):
    pass


def hbs(text: str) -> bytes:
    return bytes(b | 0x80 for b in text.encode("ascii"))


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


# -- tail model (src/bin/tail.s + tailin.s) ---------------------------------
def tail_split_lines(data: bytes) -> List[bytes]:
    """RDLINE: $8D/$0D terminate; forced break at 255 stored bytes."""
    lines: List[bytes] = []
    pos = 0
    while True:
        buf = bytearray()
        eof = False
        while True:
            if len(buf) >= 255:
                break
            if pos >= len(data):
                eof = True
                break
            b = data[pos]
            pos += 1
            if b in (0x8D, 0x0D):
                break
            buf.append(b)
        if eof and not buf:
            break
        lines.append(bytes(buf))
        if eof:
            break
    return lines


def tail_c_ring_output(data: bytes, n: int) -> bytes:
    """Model the fixed tail.s -c byte ring (A2-3162).

    tail.s :bploop used to compute RING[(PRINTSTRT + PIDX) & 0xFF] and
    subtract CNBYTES only when that low byte was >= CNBYTES; the dropped
    6502 ADC carry duplicated and dropped ring slots for CNBYTES >= 129 once
    PRINTSTRT+PIDX crossed $100.  The A2-3162 fix keeps a running 8-bit
    CURIDX that starts at PRINTSTRT, emits RING[CURIDX], and wraps to 0 at
    CNBYTES for every emitted byte.
    """
    if n <= 0:
        return b""
    ring = bytearray(n)
    cnt = 0
    wb = 0
    for b in data:
        ring[wb] = b
        wb += 1
        if wb == n:
            wb = 0
        if cnt < 0xFFFF:
            cnt += 1
    if cnt < n:
        printcnt = cnt
        printstrt = 0
    else:
        printcnt = n
        printstrt = wb
    out = bytearray()
    pidx = 0
    cur = printstrt
    while pidx != printcnt:
        out.append(ring[cur])
        pidx = (pidx + 1) & 0xFF
        cur += 1
        if cur == n:
            cur = 0
    return bytes(out)


def model_selfcheck() -> None:
    """Assert the fixed ring model equals data[-n:] across every -c count."""
    for n in range(1, 256):
        lengths = sorted({0, 1, max(0, n - 1), n, n + 1, 2 * n - 1, 300, 511})
        for length in lengths:
            data = bytes((i * 37 + 11) & 0xFF for i in range(length))
            want = data[-n:]
            got = tail_c_ring_output(data, n)
            check(got == want,
                  "tail_c_ring_output n=%d len=%d" % (n, length))
    check(tail_c_ring_output(b"A" * 256 + b"B", 255) == b"A" * 254 + b"B",
          "A2-3162 257/255 minimal regression oracle")
    check(tail_c_ring_output(b"A" * 256 + b"B", 255) != b"A" * 255,
          "A2-3162 oracle diverges from pre-fix buggy output")


def tail_model(argv: Sequence[str], files: Optional[Dict[str, bytes]] = None,
               dirs: Sequence[str] = (), stdin: bytes = b"",
               open_errors: Optional[Dict[str, int]] = None,
               read_errors: Optional[Dict[str, int]] = None) -> Tuple[int, bytes, bytes]:
    files = files or {}
    open_errors = {norm_name(k): v for k, v in (open_errors or {}).items()}
    read_errors = {norm_name(k): v for k, v in (read_errors or {}).items()}
    opts, operands, bad = asm_getopt(argv, "0123456789n:c:f")
    if bad or opts is None or operands is None:
        return 2, b"", hbs(TAIL_USAGE.decode()) + b"\x8d"
    newn = 0
    haveopt = False
    modebyte = False
    fflag = False
    usage_err = hbs(TAIL_USAGE.decode()) + b"\x8d"
    for ch, arg in opts:
        if ch == "f":
            fflag = True
            continue
        if ch in ("n", "c"):
            if ch == "c":
                modebyte = True
            haveopt = True
            assert arg is not None
            if not arg or any(c not in "0123456789" for c in arg):
                return 2, b"", usage_err
            for c in arg:
                newn = (newn * 10 + int(c)) & 0xFFFF
        else:
            haveopt = True
            newn = (newn * 10 + int(ch)) & 0xFFFF
    if haveopt:
        if modebyte:
            if (newn >> 8) != 0:
                return 2, b"", hbs("tail: -c count too large (max 255)") + b"\x8d"
            cnbytes = newn & 0xFF
            nlines = 0
        else:
            if (newn >> 8) != 0 or (newn & 0xFF) >= 65:
                return 2, b"", hbs("tail: -N too large (max 64)") + b"\x8d"
            nlines = newn & 0xFF
            cnbytes = 0
    else:
        nlines = 10
        cnbytes = 0
    if len(operands) >= 2:
        return 2, b"", usage_err
    havefile = False
    if operands:
        name = operands[0]
        data = lookup_file(files, name)
        key = norm_name(name)
        if find_dirs(dirs, name) or data is None or key in open_errors:
            return 1, b"", hbs("tail: cannot open ") + hbs(name) + b"\x8d"
        havefile = True
        if key in read_errors:
            data = b""
    else:
        data = stdin
    out = bytearray()
    err = bytearray()
    if modebyte:
        if cnbytes:
            out += tail_c_ring_output(data, cnbytes)
    else:
        if nlines:
            lines = tail_split_lines(data)
            kept = lines[-nlines:]
            for line in kept:
                out += line.split(b"\x00", 1)[0] + b"\x8d"
    rc = 0
    if fflag and havefile:
        err += hbs("tail: -f: no timer (needs a mouse card or Mockingboard)") + b"\x8d"
        rc = 1
    return rc, bytes(out), bytes(err)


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
    envp = os.environ.get("A2_3162_HDV")
    if envp:
        p = Path(envp)
        if p.is_file() and p.stat().st_size > 0:
            return p
        raise SetupError("A2_3162_HDV missing/empty: %s" % p)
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


@case("tail_usage_options_and_errors", "tail")
def tail_usage_options(g: Guest) -> None:
    f = {
        "F": b"abcdefghij\r" * 4,
        "A": b"a1\r",
        "B": b"b1\r",
        "W": b"first\rsecond\r",
        "-": b"dash\r",
    }
    usage = hbs("usage: tail [-f] [-n N | -N | -c N] [file]") + b"\x8d"
    # Valid forms and literal pins.
    r = g.run("tail", ["tail", "-n", "2", "F"], files=f)
    expect(r, rc=0, out=b"abcdefghij\x8d" * 2, err=b"",
           what="tail -n 2")
    r = g.run("tail", ["tail", "-3", "F"], files=f)
    expect(r, rc=0, out=b"abcdefghij\x8d" * 3, err=b"",
           what="tail -3")
    r = g.run("tail", ["tail", "-n3", "F"], files=f)
    expect(r, rc=0, out=b"abcdefghij\x8d" * 3, err=b"",
           what="tail -n3 attached")
    r = g.run("tail", ["tail", "-c", "3", "F"], files=f)
    expect(r, rc=0, out=b"ij\r", err=b"", what="tail -c 3")
    r = g.run("tail", ["tail", "-n0", "F"], files=f)
    expect(r, rc=0, out=b"", err=b"", what="tail -n0")
    r = g.run("tail", ["tail", "-0", "F"], files=f)
    expect(r, rc=0, out=b"", err=b"", what="tail -0")
    r = g.run("tail", ["tail", "-c", "0", "F"], files=f)
    expect(r, rc=0, out=b"", err=b"", what="tail -c 0")
    r = g.run("tail", ["tail", "-c3", "F"], files=f)
    expect(r, rc=0, out=b"ij\r", err=b"", what="tail -c3 attached")
    # Known pre-existing quirks pinned as-is (follow-up candidates; not
    # introduced by A2-3162): sticky -c/shared accumulator and 16-bit -n wrap.
    r = g.run("tail", ["tail", "-c", "3", "-n", "1", "F"], files=f)
    expect(r, rc=0, out=f["F"][-31:], err=b"", what="tail -c3 -n1 sticky")
    r = g.run("tail", ["tail", "-n", "2", "-c", "3", "F"], files=f)
    expect(r, rc=0, out=f["F"][-23:], err=b"", what="tail -n2 -c3 shared acc")
    r = g.run("tail", ["tail", "-n", "65536", "W"], files=f)
    expect(r, rc=0, out=b"", err=b"", what="tail -n 65536 16-bit wrap")
    r = g.run("tail", ["tail", "-n", "65537", "W"], files=f)
    expect(r, rc=0, out=b"second\x8d", err=b"",
           what="tail -n 65537 16-bit wrap")
    # --, bare -, operand positions.
    r = g.run("tail", ["tail", "--", "A"], files=f)
    expect(r, rc=0, out=b"a1\x8d", err=b"", what="tail -- A")
    r = g.run("tail", ["tail", "-"], files=f)
    expect(r, rc=0, out=b"dash\x8d", err=b"", what="tail bare - is filename")
    # Parse/usage errors (rc 2, exact embedded usage + CR).
    for args, what in (
        (["-x", "F"], "unknown option"),
        (["--help"], "long help unsupported"),
        (["-n"], "missing -n arg"),
        (["-c"], "missing -c arg"),
        (["-n", "x", "F"], "non-digit n"),
        (["-n", "-1", "F"], "negative n"),
        (["-c", "-1", "F"], "negative c"),
        (["-c", "10x", "F"], "partial c"),
        (["-n", "2x", "F"], "partial n"),
        (["-n", "", "F"], "empty n arg"),
        (["-c", "", "F"], "empty c arg"),
        (["A", "B"], "two operands"),
        (["A", "-n"], "trailing option-like operand"),
    ):
        r = g.run("tail", ["tail"] + args, files=f, stdin=b"")
        expect(r, rc=2, out=b"", err=usage, what="tail usage " + what)
    # Count caps with their specific diagnostics.
    for args, msg, what in (
        (["-n", "65", "W"], "tail: -N too large (max 64)", "-n 65"),
        (["-n", "1000000", "W"], "tail: -N too large (max 64)", "-n huge"),
        (["-c", "256", "W"], "tail: -c count too large (max 255)", "-c 256"),
        (["-c", "1000", "W"], "tail: -c count too large (max 255)", "-c 1000"),
    ):
        r = g.run("tail", ["tail"] + args, files=f)
        expect(r, rc=2, out=b"", err=hbs(msg) + b"\x8d",
               what="tail cap " + what)
    # Open/read/dir/file errors.
    r = g.run("tail", ["tail", "MISS"], files=f)
    expect(r, rc=1, out=b"", err=hbs("tail: cannot open MISS") + b"\x8d",
           what="tail missing file")
    r = g.run("tail", ["tail", "A"], files=f, open_errors={"A": 0x2B})
    expect(r, rc=1, out=b"", err=hbs("tail: cannot open A") + b"\x8d",
           what="tail open error")
    # Known limitation pinned as-is (follow-up: read errors should not report
    # success with empty output); pre-existing behavior, not changed here.
    r = g.run("tail", ["tail", "A"], files=f, read_errors={"A": 0x45})
    expect(r, rc=0, out=b"", err=b"", what="tail read error as EOF")
    r = g.run("tail", ["tail", "D"], files=f, dirs=["D"])
    expect(r, rc=1, out=b"", err=hbs("tail: cannot open D") + b"\x8d",
           what="tail dir operand")
    # -f: stdin ignored; file attempts timer and refuses rc 1; missing still rc 1.
    r = g.run("tail", ["tail", "-f"], stdin=b"x\ry\r")
    expect(r, rc=0, out=b"x\x8dy\x8d", err=b"", what="tail -f stdin")
    r = g.run("tail", ["tail", "-f", "A"], files=f)
    expect(r, rc=1, out=b"a1\x8d",
           err=hbs("tail: -f: no timer (needs a mouse card or "
                   "Mockingboard)") + b"\x8d",
           what="tail -f file no timer")
    r = g.run("tail", ["tail", "-f", "MISS"], files=f)
    expect(r, rc=1, out=b"", err=hbs("tail: cannot open MISS") + b"\x8d",
           what="tail -f missing")
    # Chunked reads.
    r = g.run("tail", ["tail", "-n", "3", "F"], files=f, read_chunk={3: 7})
    expect(r, rc=0, out=b"abcdefghij\x8d" * 3, err=b"",
           what="tail chunked file")
    r = g.run("tail", ["tail", "-n", "2"], stdin=b"ab\rcd\r",
              read_chunk={0: 1})
    expect(r, rc=0, out=b"ab\x8dcd\x8d", err=b"", what="tail chunked stdin")


@case("tail_line_endings_and_files", "tail")
def tail_line_endings(g: Guest) -> None:
    cases = {
        "LF": b"l1\nl2\nl3\n",
        "CR": b"c1\rc2\rc3\r",
        "HI": b"\xC8\xB1\x8D\xC8\xB2\x8D\xC8\xB3\x8D",
        "CRLF": b"a\r\nb\r\n",
        "MIX": b"1\r2\r3\x8d4\n5\r6",
        "NOEOL": b"unterminated",
        "NUL": b"ab\x00cd\r",
        "EMPTY": b"",
    }
    for name, data in cases.items():
        f = {"F": data}
        for args, stdin in (
            (["tail", "F"], None),
            (["tail"], data),
            (["tail", "-n", "2", "F"], None),
        ):
            want = tail_model(["tail"] + args[1:], f, stdin=data)
            r = g.run("tail", args, files=f if stdin is None else {},
                      stdin=stdin)
            expect(r, rc=want[0], out=want[1], err=b"",
                   what="tail %s %s" % (name, " ".join(args[1:])))
    # Literal line-ending pins.  Known limitations pinned as-is (follow-up;
    # pre-existing): LF is data, not a line terminator, and line mode stops at
    # an embedded NUL via PUTS.
    r = g.run("tail", ["tail", "-n", "1"], stdin=cases["LF"])
    expect(r, rc=0, out=b"l1\nl2\nl3\n\x8d", err=b"",
           what="tail LF-only one payload line")
    r = g.run("tail", ["tail"], stdin=cases["CRLF"])
    expect(r, rc=0, out=b"a\x8d\nb\x8d\n\x8d", err=b"",
           what="tail CRLF split")
    r = g.run("tail", ["tail", "M"], files={"M": cases["MIX"]})
    expect(r, rc=0, out=b"1\x8d2\x8d3\x8d4\n5\x8d6\x8d", err=b"",
           what="tail mixed endings")
    r = g.run("tail", ["tail", "N"], files={"N": cases["NUL"]})
    expect(r, rc=0, out=b"ab\x8d", err=b"", what="tail line mode NUL stop")
    r = g.run("tail", ["tail", "N"], files={"N": cases["NOEOL"]})
    expect(r, rc=0, out=b"unterminated\x8d", err=b"",
           what="tail unterminated EOF line")
    r = g.run("tail", ["tail", "-n", "2", "H"], files={"H": cases["HI"]})
    expect(r, rc=0, out=b"\xC8\xB2\x8D\xC8\xB3\x8D", err=b"",
           what="tail high-bit $8D lines")
    r = g.run("tail", ["tail", "-n", "2"], stdin=b"p1\rp2\rp3\r",
              fdstat={0: 1})
    expect(r, rc=0, out=b"p2\x8dp3\x8d", err=b"", what="tail pipe fd0")
    # Chunked file and stdin across mixed endings.
    r = g.run("tail", ["tail", "F"], files={"F": cases["MIX"]},
              read_chunk={3: 1})
    expect(r, rc=0, out=b"1\x8d2\x8d3\x8d4\n5\x8d6\x8d", err=b"",
           what="tail chunked mixed file")
    r = g.run("tail", ["tail", "-n", "3"], stdin=cases["CR"],
              fdstat={0: 1}, read_chunk={0: 2})
    expect(r, rc=0, out=b"c1\x8dc2\x8dc3\x8d", err=b"",
           what="tail chunked pipe")


@case("tail_line_ring_caps_and_split", "tail")
def tail_line_ring(g: Guest) -> None:
    lines70 = b"".join(b"%02d\r" % i for i in range(1, 71))
    lines100 = b"".join(b"%03d\r" % i for i in range(1, 101))
    lines64 = b"".join(b"%02d\r" % i for i in range(1, 65))
    f = {
        "L70": lines70,
        "L100": lines100,
        "L64": lines64,
        "L300": b"A" * 300 + b"\r",
        "L255": b"B" * 255 + b"\r",
        "E": b"",
    }
    r = g.run("tail", ["tail", "L70"], files=f)
    expect(r, rc=0,
           out=b"".join(b"%02d\x8d" % i for i in range(61, 71)),
           err=b"", what="tail 70 default 10")
    r = g.run("tail", ["tail", "-n", "64", "L70"], files=f)
    expect(r, rc=0,
           out=b"".join(b"%02d\x8d" % i for i in range(7, 71)),
           err=b"", what="tail -n 64 from 70")
    r = g.run("tail", ["tail", "-n", "64", "L64"], files=f)
    expect(r, rc=0,
           out=b"".join(b"%02d\x8d" % i for i in range(1, 65)),
           err=b"", what="tail -n 64 exact")
    r = g.run("tail", ["tail", "-n", "64", "L100"], files=f)
    expect(r, rc=0,
           out=b"".join(b"%03d\x8d" % i for i in range(37, 101)),
           err=b"", what="tail -n 64 from 100")
    r = g.run("tail", ["tail", "-n", "65", "L70"], files=f)
    expect(r, rc=2, out=b"", err=hbs("tail: -N too large (max 64)") + b"\x8d",
           what="tail -n 65 reject")
    r = g.run("tail", ["tail", "-n", "2", "L300"], files=f)
    expect(r, rc=0, out=b"A" * 255 + b"\x8d" + b"A" * 45 + b"\x8d",
           err=b"", what="tail forced 255 split")
    r = g.run("tail", ["tail", "-n", "1", "L255"], files=f)
    expect(r, rc=0, out=b"\x8d", err=b"",
           what="tail 255+CR empty line only")
    r = g.run("tail", ["tail", "-n", "2", "L255"], files=f)
    expect(r, rc=0, out=b"B" * 255 + b"\x8d\x8d", err=b"",
           what="tail 255+CR two lines")
    r = g.run("tail", ["tail", "-n", "1", "E"], files=f)
    expect(r, rc=0, out=b"", err=b"", what="tail empty line ring")
    r = g.run("tail", ["tail", "-n", "64", "L70"], files=f,
              read_chunk={3: 3})
    expect(r, rc=0,
           out=b"".join(b"%02d\x8d" % i for i in range(7, 71)),
           err=b"", what="tail chunked 70 line ring")
    r = g.run("tail", ["tail", "-c", "255", "L70"], files=f)
    expect(r, rc=0, out=lines70[-255:], err=b"", what="tail L70 -c 255")


@case("tail_byte_ring_fix_regression", "tail")
def tail_byte_ring(g: Guest) -> None:
    # A2-3157's minimal finding repro: pre-fix emitted 255 A's and dropped B.
    r = g.run("tail", ["tail", "-c", "255", "F257"],
              files={"F257": b"A" * 256 + b"B"})
    expect(r, rc=0, out=b"A" * 254 + b"B", err=b"",
           what="A2-3162 minimal 257/255 repro")
    data300 = bytes((i % 251) + 1 for i in range(300))
    r = g.run("tail", ["tail", "-c", "255", "F300"], files={"F300": data300})
    expect(r, rc=0, out=data300[-255:], err=b"",
           what="A2-3162 300/255 patterned")
    # Every -c count n=1..255 with a wrapped ring at PRINTSTRT=n-1; for
    # n>=129 PRINTSTRT+PIDX crosses $100 (the old code's failure zone).
    for n in range(1, 256):
        ln = 2 * n - 1
        data = bytes((i * 29 + n * 7 + 3) & 0xFF for i in range(ln))
        r = g.run("tail", ["tail", "-c", str(n), "F"], files={"F": data})
        expect(r, rc=0, out=data[-n:], err=b"",
               what="tail -c %d wrapped len %d" % (n, ln))
    # Every PRINTSTRT offset p=0..254 for the 255-byte ring: len=255+p.
    for p in range(255):
        ln = 255 + p
        data = bytes((i * 37 + p * 13 + 5) & 0xFF for i in range(ln))
        r = g.run("tail", ["tail", "-c", "255", "F"], files={"F": data})
        expect(r, rc=0, out=data[-255:], err=b"",
               what="tail -c 255 PRINTSTRT offset %d" % p)
    # Boundary lengths across small and large ring sizes.
    pattern = bytes((i * 7 + 1) & 0xFF for i in range(512))
    sizes = (1, 2, 3, 17, 128, 129, 130, 200, 254, 255)
    lengths = lambda n: sorted({0, 1, max(0, n - 1), n, n + 1,
                                min(512, 2 * n - 1), min(512, 2 * n), 512})
    for n in sizes:
        for ln in lengths(n):
            data = pattern[:ln]
            r = g.run("tail", ["tail", "-c", str(n), "F"],
                      files={"F": data})
            expect(r, rc=0, out=data[-n:], err=b"",
                   what="tail -c %d len %d boundary" % (n, ln))
    # Raw NUL, cap rejections, chunked file/stdin/pipe.
    r = g.run("tail", ["tail", "-c", "6"], stdin=b"ab\x00cd\r")
    expect(r, rc=0, out=b"ab\x00cd\r", err=b"", what="tail -c raw NUL")
    for count in ("256", "1000"):
        r = g.run("tail", ["tail", "-c", count, "F300"],
                  files={"F300": data300})
        expect(r, rc=2, out=b"",
               err=hbs("tail: -c count too large (max 255)") + b"\x8d",
               what="tail -c %s cap" % count)
    r = g.run("tail", ["tail", "-c", "255", "F300"],
              files={"F300": data300}, read_chunk={3: 13})
    expect(r, rc=0, out=data300[-255:], err=b"",
           what="tail -c 255 chunked file")
    r = g.run("tail", ["tail", "-c", "255"], stdin=data300,
              fdstat={0: 1}, read_chunk={0: 31})
    expect(r, rc=0, out=data300[-255:], err=b"",
           what="tail -c 255 chunked pipe stdin")


@case("tail_stress_2000_lines_and_16k", "tail")
def tail_stress(g: Guest) -> None:
    cr = b"".join(b"LINE%04d\r" % i for i in range(1, 2001))
    crlf = b"".join(b"LINE%04d\r\n" % i for i in range(1, 2001))
    lf = b"".join(b"LINE%04d\n" % i for i in range(1, 2001))
    hi = b"".join(bytes((c | 0x80) for c in (b"LINE%04d" % i)) + b"\x8d"
                  for i in range(1, 2001))
    corpora = {"CR2000": cr, "CRLF2000": crlf, "LF2000": lf, "HI2000": hi}
    for name, data in corpora.items():
        check(len(data) >= 16384, "%s corpus is >=16 KiB (%d)" %
              (name, len(data)))
        check(name != "CR2000" or data.count(b"\r") == 2000,
              "CR2000 corpus has 2,000 CR lines")
    want_cr10 = b"".join(b"LINE%04d\x8d" % i for i in range(1991, 2001))
    want_cr64 = b"".join(b"LINE%04d\x8d" % i for i in range(1937, 2001))
    r = g.run("tail", ["tail", "CR2000"], files={"CR2000": cr})
    expect(r, rc=0, out=want_cr10, err=b"", what="CR2000 default 10")
    r = g.run("tail", ["tail", "-n", "64", "CR2000"],
              files={"CR2000": cr})
    expect(r, rc=0, out=want_cr64, err=b"", what="CR2000 -n 64")
    r = g.run("tail", ["tail", "-c", "255", "CR2000"],
              files={"CR2000": cr})
    expect(r, rc=0, out=cr[-255:], err=b"", what="CR2000 -c 255")
    r = g.run("tail", ["tail"], stdin=cr)
    expect(r, rc=0, out=want_cr10, err=b"", what="CR2000 stdin default")
    r = g.run("tail", ["tail"], stdin=cr, fdstat={0: 1},
              read_chunk={0: 127})
    expect(r, rc=0, out=want_cr10, err=b"", what="CR2000 pipe stdin")
    r = g.run("tail", ["tail", "-n", "64", "CR2000"],
              files={"CR2000": cr}, read_chunk={3: 127})
    expect(r, rc=0, out=want_cr64, err=b"", what="CR2000 chunked file")
    want_crlf64 = tail_model(["tail", "-n", "64", "CRLF2000"],
                             {"CRLF2000": crlf})[1]
    r = g.run("tail", ["tail", "-n", "64", "CRLF2000"],
              files={"CRLF2000": crlf})
    expect(r, rc=0, out=want_crlf64, err=b"", what="CRLF2000 -n 64")
    r = g.run("tail", ["tail", "-c", "255", "CRLF2000"],
              files={"CRLF2000": crlf})
    expect(r, rc=0, out=crlf[-255:], err=b"", what="CRLF2000 -c 255")
    want_lf10 = tail_model(["tail", "LF2000"], {"LF2000": lf})[1]
    want_lf64 = tail_model(["tail", "-n", "64", "LF2000"],
                           {"LF2000": lf})[1]
    r = g.run("tail", ["tail", "LF2000"], files={"LF2000": lf})
    expect(r, rc=0, out=want_lf10, err=b"", what="LF2000 default split chain")
    r = g.run("tail", ["tail", "-n", "64", "LF2000"],
              files={"LF2000": lf})
    expect(r, rc=0, out=want_lf64, err=b"", what="LF2000 -n 64 split chain")
    r = g.run("tail", ["tail", "-c", "255", "LF2000"],
              files={"LF2000": lf})
    expect(r, rc=0, out=lf[-255:], err=b"", what="LF2000 -c 255")
    want_hi10 = tail_model(["tail", "HI2000"], {"HI2000": hi})[1]
    want_hi64 = tail_model(["tail", "-n", "64", "HI2000"],
                           {"HI2000": hi})[1]
    r = g.run("tail", ["tail", "HI2000"], files={"HI2000": hi})
    expect(r, rc=0, out=want_hi10, err=b"",
           what="HI2000 default $8D lines")
    r = g.run("tail", ["tail", "-n", "64", "HI2000"],
              files={"HI2000": hi})
    expect(r, rc=0, out=want_hi64, err=b"", what="HI2000 -n 64 $8D lines")
    r = g.run("tail", ["tail", "-c", "255", "HI2000"],
              files={"HI2000": hi})
    expect(r, rc=0, out=hi[-255:], err=b"", what="HI2000 -c 255")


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

    script = ROOT / "scripts" / "host-tests.d" / "test-a2-3162-tail-ring.py"
    harness = ROOT / HARNESS_REL
    patch = ROOT / PATCH_REL
    ck(script.is_file(), "suite script tracked")
    ck(not (ROOT / "scripts" / "test-a2-3162-tail-ring.py").exists(),
       "stale scripts/test-a2-3162-tail-ring.py absent")
    ck(harness.is_file(), "cmdsim_a2_3162.c harness tracked")
    ck(patch.is_file(), "A2-3162 maux patch tracked")
    htext = harness.read_text(errors="replace") if harness.is_file() else ""
    for need in ("SYSCALL_PC 0xFF00", "case 2:", "case 7:", "case 10:",
                 "case 11:", "case 0xCA:", "case 0xCB:", "case 0xCC:",
                 "case 0xCE:", "case 0xCF:", "case 0xD0:", "case 0xD1:",
                 "--in-fd", "--open-error", "--read-error", "--write-error",
                 "--read-error-fd", "--write-error-fd", "--read-chunk",
                 "--write-chunk", "--log-io", "cmdsim_a2_3162"):
        ck(need in htext, "harness shim marker %r" % need)
    ptxt = patch.read_text(errors="replace") if patch.is_file() else ""
    for need in ("A2-3162", "src/bin/tail.s", "bhavecnt", "CURIDX",
                 "inc   CURIDX", "cmp   CNBYTES",
                 "-            adc   PIDX", "+            stz   CURIDX"):
        ck(need in ptxt, "A2-3162 patch marker %r" % need)
    tracked = [
        "os/maux/direct/test/cmdsim_a2_3162.c",
        "scripts/test-host-scripts.sh",
        "scripts/test-trunk-ci.sh",
        "tools/vendor/vrEmu6502/src/vrEmu6502.c",
        "third_party/patches/maux/0042-A2-2218-kstat-shim-ticks.patch",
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
    dropins_sh = ROOT / "scripts" / "run-host-dropins.sh"
    hh = host_sh.read_text(errors="replace") if host_sh.is_file() else ""
    tt = trunk_sh.read_text(errors="replace") if trunk_sh.is_file() else ""
    dd = dropins_sh.read_text(errors="replace") if dropins_sh.is_file() else ""
    for label, txt in (("scripts/test-host-scripts.sh", hh),
                       ("scripts/test-trunk-ci.sh", tt)):
        ck("run-host-dropins.sh" in txt and "host-tests.d" in txt,
           "%s invokes scripts/run-host-dropins.sh on scripts/host-tests.d"
           % label)
    ck(dropins_sh.is_file(), "drop-in runner tracked")
    ck("python3 -I -B" in dd and "*.py" in dd and "a2-host-only" in dd,
       "run-host-dropins.sh runs zero-arg python3 -I -B drop-ins")
    for tree in ("maux", "maux-patched"):
        base = ROOT / "third_party" / "src" / tree
        if not (base / "src" / "bin").is_dir():
            continue
        for rel, need in (
            ("src/bin/tail.s", "MAXLINES    equ   64"),
            ("src/bin/tail.s", "CNBYTES"),
            ("src/bin/tail.s", "usage: tail [-f]"),
            ("src/bin/tail.s", "tail: -c count too large (max 255)"),
            ("src/bin/tailin.s", "forced break"),
        ):
            p = base / rel
            ck(p.is_file(), "%s source %s" % (tree, rel))
            txt = p.read_text(errors="replace") if p.is_file() else ""
            ck(need in txt, "%s source marker %r in %s" % (tree, need, rel))
    fixed = ROOT / "third_party" / "src" / "maux-patched" / "src" / "bin" / "tail.s"
    if fixed.is_file():
        ftxt = fixed.read_text(errors="replace")
        for need in ("A2-3162: running ring index", "sta   CURIDX",
                     "inc   CURIDX", "cmp   CNBYTES", "stz   CURIDX"):
            ck(need in ftxt, "fixed maux-patched tail.s marker %r" % need)
    try:
        model_selfcheck()
        ck(True, "fixed tail ring model self-check")
    except Failure as e:
        ck(False, "fixed tail ring model self-check", str(e))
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
        print("A2-3162: FAIL (%d structural failures)" % len(failures))
        return 1
    print("SUMMARY: %d structural checks passed (explicit --cardless; "
          "shipped /bin/tail NOT RUN)" % len(checks))
    print("A2-3162: STRUCTURAL ONLY (cardless structural stage; shipped "
          "/bin/tail NOT RUN; stage build/disks/maux-direct-workstation.hdv "
          "and run without --cardless for the shipped-binary suite)")
    return 0


def main(argv: Optional[Sequence[str]] = None) -> int:
    ap = argparse.ArgumentParser(
        description="A2-3162 shipped 65C02 tail -c byte-ring regression + "
                    "option/edge HOST suite")
    ap.add_argument("--card", help="workstation card HDV (default "
                    "build/disks/maux-direct-workstation.hdv)")
    ap.add_argument("--bin-dir", help="directory containing shipped "
                    "tail binary")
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
        promoted_sbase_tail = False
        if args.bin_dir:
            bd = Path(args.bin_dir)
            if not bd.is_dir():
                raise SetupError("--bin-dir is not a directory: %s" % bd)
            bins = {t: bd / t for t in TOOLS}
            verify_binaries(bins, "bin-dir %s" % bd)
        else:
            card = find_card(args.card)
            if card is None:
                want = args.card or str(CARD_CANDIDATES[0])
                raise SetupError(
                    "no staged card found at %s; build the card, pass "
                    "--card/--bin-dir, or use --cardless for the explicit "
                    "structural-only check (shipped /bin/tail NOT RUN)" % want)
            card_sha = hashlib.sha256(card.read_bytes()).hexdigest()
            print("A2-3162 card: %s size=%d sha256=%s" %
                  (card, card.stat().st_size, card_sha))
        work = Path(tempfile.mkdtemp(prefix="a2-3162-"))
        try:
            if bins is None:
                assert card is not None
                check_absent(card)
                bins = extract_bins(card, work)
                card_tail = bins["tail"].read_bytes()
                card_tail_key = (len(card_tail),
                                 hashlib.sha256(card_tail).hexdigest())
                if card_tail_key == SBASE_PROMOTED_TAIL:
                    promoted_sbase_tail = True
                    native_tail = ROOT / NATIVE_TAIL_REL
                    if not native_tail.is_file():
                        raise SetupError(
                            "card /bin/tail is promoted sbase tail (A2-3093), "
                            "but native tail regression binary is missing: %s "
                            "(run os/maux/build.sh patched)" % native_tail)
                    bins["tail"] = native_tail
                    verify_binaries(bins, "patched native %s" % NATIVE_TAIL_REL)
                    print("ok   card /bin/tail is promoted sbase tail "
                          "(%d B %s); A2-3162 native-tail regression uses %s "
                          "(shipped sbase tail covered by "
                          "scripts/test-a2-3157-cmd-opt.py)" %
                          (len(card_tail), card_tail_key[1], NATIVE_TAIL_REL))
                elif card_tail_key != EXPECTED["tail"]:
                    raise Failure(
                        "tail binary provenance mismatch (card %s): "
                        "size=%d sha256=%s want native %d:%s or promoted "
                        "sbase %d:%s" %
                        (card, len(card_tail), card_tail_key[1],
                         EXPECTED["tail"][0], EXPECTED["tail"][1],
                         SBASE_PROMOTED_TAIL[0], SBASE_PROMOTED_TAIL[1]))
                else:
                    verify_binaries(bins, "card %s" % card)
            sim = compile_harness(work)
            model_selfcheck()
            print("ok   fixed tail ring model self-check "
                  "(all n=1..255 plus minimal 257/255 repro)")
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
                print("A2-3162: FAIL (%d failed cases)" % len(failures))
                return 1
            print("SUMMARY: %d cases, %d shipped-binary guest runs, "
                  "0 failed, 0 MAME boots" % (len(CASES), g.runs))
            tail_label = ("patched native tail" if promoted_sbase_tail
                          else "shipped /bin/tail")
            print("A2-3162: PASS (%d cases, %d guest runs, 0 MAME boots; "
                  "%s fixed ring)" %
                  (len(CASES), g.runs, tail_label))
            return 0
        finally:
            if args.keep:
                print("work dir kept: %s" % work)
            else:
                shutil.rmtree(work, ignore_errors=True)
    except SetupError as e:
        print("A2-3162: SETUP ERROR: %s" % e, file=sys.stderr)
        return 2
    except Failure as e:
        print("A2-3162: FAIL: %s" % e, file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
