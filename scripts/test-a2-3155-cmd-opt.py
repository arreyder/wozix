#!/usr/bin/env python3
"""A2-3155: deterministic HOST option/edge-case suite for the shipped 65C02
/bin/{dirname,basename,realpath,readlink} binaries on the maux direct
workstation card.

The four tools are extracted from build/disks/maux-direct-workstation.hdv
(or --bin-dir) and executed as real 65C02 code under vrEmu6502 through
os/maux/direct/test/cmdsim_a2_3155.c, a HOST $FF00 syscall shim.  No host
GNU coreutils implementation stands in for a guest binary: expected bytes,
exit codes and diagnostics come from independent models of the shipped
sources (maux src/bin/{dirname,basename,realpath}.s, apps/maux/readlink.c,
sdk/maux/common/{fileio.c,posixextra.c,stat.c,stub_readlink.c}) pinned to the
provenance hashes below.

Coverage:
* options and invalid options (dirname/basename have none; realpath -E/-e
  clusters/precedence/--; readlink -f clusters/--; usage rc 2);
* exit codes 0 success, 1 tool/diagnostic failure, 2 usage;
* slash/dot/trailing/duplicate/root canonicalization and suffix stripping;
* realpath -E/-e existence checks (single component vs parent vs full) over
  GFI fixtures, multiple operands continuing after errors, relative paths
  against GETPFX prefixes, prefix failure, empty prefix, and file/dir cases;
* readlink plain ENOSYS diagnostics vs -f SDK realpath success/failure,
  case/slash/dot normalization, relative/prefix resolution;
* boundary/truncation: 8-bit argv length wrap (255/256), 95/96 output
  buffers, realpath 218/219 raw and 158/159 canonical caps, 64-char MKPATH,
  readlink 64/65 path and 65-byte full-buffer limits;
* LF/CR/$8D/CRLF/mixed bytes in operands/suffixes and in ignored stdin;
* stdin/pipe/file descriptor setup: tools never read stdin and emit identical
  bytes with stdout/stderr as pipe or file (fdstat overrides).

Usage:
    python3 -I -B scripts/test-a2-3155-cmd-opt.py [--card HDV]
        [--bin-dir DIR] [--cardless] [--keep]

The default card is build/disks/maux-direct-workstation.hdv (or
A2_3155_HDV).  Without a staged card the script runs its tracked structural
checks only (clearly reported); an explicit missing --card/--bin-dir or a
wrong provenance hash is a fail-closed SETUP ERROR rc 2.  No MAME, no Docker.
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
from typing import Dict, List, Optional, Sequence, Tuple

ROOT = Path(__file__).resolve().parent.parent
TOOLS = ("dirname", "basename", "realpath", "readlink")
CR = 0x8D
SLASH = 0xAF          # high-bit '/'
DOT = 0xAE            # high-bit '.'
DASH = 0xAD           # high-bit '-'

EXPECTED = {
    "dirname": (1463, "fb20d64bf3d5b92dc8def2495b522ba6db8b559184d377dbc6eeefde6b705ccc"),
    "basename": (1533, "822df43ed26c4334dd2d1837dbb26990146ec2f13e2ad99d98fac1e1488393cc"),
    "realpath": (2471, "93de3c58ac263ac7c333e1ae9547f3cc5e957b6788ff22f9f6177dcec9fa43b2"),
    # pin-ok: A2-3894 stat.c directory-size fix rebuilt readlink (A2-3907); behavior model unchanged.
    "readlink": (6496, "82e99784a6ac1d1d6df641bc0cba68d422415a2fcfc74072e6fcd4764f5dcda0"),  # pin-ok: A2-3907 exact-head provenance refresh
}
BUILD_PATHS = {
    "dirname": ROOT / "third_party" / "src" / "maux-patched" / "build" / "dirname.bin",
    "basename": ROOT / "third_party" / "src" / "maux-patched" / "build" / "basename.bin",
    "realpath": ROOT / "third_party" / "src" / "maux-patched" / "build" / "realpath.bin",
    "readlink": ROOT / "build" / "bin" / "maux-llvm" / "readlink.bin",
}
DEFAULT_CARD = ROOT / "build" / "disks" / "maux-direct-workstation.hdv"
DEFAULT_PREFIX = b"/IN"
MAX_CYCLES = 50_000_000
HPFX = "usage: realpath [-E|-e] file...\r"
HPFX_NOENT = ": No such file or directory"
HPFX_NOCWD = ": no current directory to resolve against"
HPFX_LONG = ": file name too long"
HPFX_INVALID = ": invalid pathname"
RL_USAGE = b"usage: readlink [-f] path\n"
RL_UNSUP = b": operation not supported on this filesystem\n"


def hb(s) -> bytes:
    if isinstance(s, str):
        s = s.encode("latin1")
    return bytes((b | 0x80) for b in s)


def text_encode(data: bytes) -> bytes:
    """rw.c write(1/2) maux text mode: LF -> $8D, then bit 7 set."""
    return bytes(((0x0D if b == 0x0A else b) | 0x80) for b in data)


def arg_bytes(a) -> bytes:
    if isinstance(a, bytes):
        return a
    return str(a).encode("latin1")


def stage(a) -> bytes:
    """Harness argv staging: every byte | 0x80 (maux high-bit argv)."""
    return bytes((b | 0x80) for b in arg_bytes(a))


def strip_arg(a) -> bytes:
    """LLVM-MOS crt0 startup clears bit 7 of every argv byte."""
    return bytes((b & 0x7F) for b in stage(a))


def norm_guest(raw: bytes) -> bytes:
    """Same normalization as cmdsim_a2_3155 norm_guest_path (7-bit bytes)."""
    out = bytearray()
    for b in raw:
        c = b & 0x7F
        if 0x61 <= c <= 0x7A:
            c -= 32
        if c == 0x2F:
            if not out or out[-1] != 0x2F:
                out.append(0x2F)
        else:
            out.append(c)
    if not out:
        out.append(0x2F)
    elif len(out) > 1 and out[-1] == 0x2F:
        out.pop()
    if out[0] != 0x2F:
        out.insert(0, 0x2F)
    return bytes(out)


def norm_mlipath(raw: bytes, prefix: bytes) -> bytes:
    """Harness mli_path: relative MLI paths resolve against GETPFX prefix."""
    if raw and raw[0] != 0x2F:
        if prefix:
            p = prefix
            joined = p + (b"" if p.endswith(b"/") else b"/") + raw
        else:
            joined = b"/" + raw
        return norm_guest(joined)
    return norm_guest(raw)


class Env:
    def __init__(self, files: Optional[Dict] = None, dirs: Sequence = (),
                 prefix: bytes = DEFAULT_PREFIX,
                 pfx_error: Optional[int] = None):
        self.fix: Dict[bytes, str] = {}
        for d in dirs:
            self.fix[norm_guest(arg_bytes(d))] = "d"
        for k in (files or {}):
            self.fix[norm_guest(arg_bytes(k))] = "f"
        self.prefix = arg_bytes(prefix)
        self.pfx_error = pfx_error

    def exists(self, raw_mli: bytes) -> bool:
        return norm_mlipath(raw_mli, self.prefix) in self.fix


# ---------------------------------------------------------------------------
# models: dirname/basename (maux src/bin/*.s, liba high-bit text)
# ---------------------------------------------------------------------------
def dirname_model(argv: List[bytes]) -> Tuple[int, bytes, bytes]:
    sargs = [stage(a) for a in argv]
    if len(sargs) != 2:
        return 2, b"", hb("usage: dirname string\r")
    arg = sargs[1]
    n = len(arg)
    if n >= 256:
        n = 0                      # STY sets no flags: INY wrap -> length 0
    if n == 0:
        return 0, bytes([DOT, CR]), b""
    if all(b == SLASH for b in arg[:n]):
        return 0, bytes([SLASH, CR]), b""
    end = n
    while end > 0 and arg[end - 1] == SLASH:
        end -= 1
    if not any(b == SLASH for b in arg[:end]):
        return 0, bytes([DOT, CR]), b""
    end2 = 0
    y = 0
    while y < end:                 # source skips the byte after a slash
        if arg[y] == SLASH:
            y += 1
            end2 = y
        y += 1
    while end2 > 0 and arg[end2 - 1] == SLASH:
        end2 -= 1
    if end2 == 0:
        return 0, bytes([SLASH, CR]), b""
    if end2 > 95:                  # WBUFSZ=96, copy loop allows 95 chars
        return 1, b"", hb("dirname: string too long\r")
    return 0, arg[:end2] + bytes([CR]), b""


def basename_model(argv: List[bytes]) -> Tuple[int, bytes, bytes]:
    sargs = [stage(a) for a in argv]
    if len(sargs) not in (2, 3):
        return 2, b"", hb("usage: basename string [suffix]\r")
    arg = sargs[1]
    n = len(arg)
    if n >= 256:
        n = 0
    if n == 0:
        return 0, bytes([CR]), b""
    if all(b == SLASH for b in arg[:n]):
        return 0, bytes([SLASH, CR]), b""
    end = n
    while end > 0 and arg[end - 1] == SLASH:
        end -= 1
    start = 0
    y = 0
    while y < end:
        if arg[y] == SLASH:
            start = y + 1
        y += 1
    if len(sargs) == 3:
        suf = sargs[2]
        sl = len(suf)
        if sl >= 256:
            sl = 0
        if sl > 0:
            baselen = end - start
            if sl < baselen and arg[end - sl:end] == suf[:sl]:
                end -= sl
    base = arg[start:end]
    if len(base) > 95:
        return 1, b"", hb("basename: string too long\r")
    return 0, base + bytes([CR]), b""


# ---------------------------------------------------------------------------
# model: realpath (maux src/bin/realpath.s, liba high-bit domain)
# ---------------------------------------------------------------------------
def parse_realpath(argv: List[bytes]):
    """Port of liba getopt.s for OPTLIST asc "Ee" plus realpath.s."""
    sargs = [stage(a) for a in argv]
    ind = 1
    pos = 0
    mode = 0                      # 0 = -E (default), 1 = -e
    while True:
        if pos == 0:
            if ind >= len(sargs):
                break
            w = sargs[ind]
            if not w or w[0] != DASH:
                break
            if len(w) == 1:       # bare "-" is an operand
                break
            if len(w) == 2 and w[1] == DASH:  # exact "--"
                ind += 1
                break
            pos = 1
        w = sargs[ind]
        if pos >= len(w):
            ind += 1
            pos = 0
            continue
        ch = w[pos]
        pos += 1
        lc = ch & 0x7F
        if lc == ord("E"):
            mode = 0
        elif lc == ord("e"):
            mode = 1
        else:
            return None, [], True
    return mode, sargs[ind:], False


def realpath_resolve(operand: bytes, env: Env):
    """RP_RESOLVE: returns (error_code, canonical_high_bit or None)."""
    if operand and operand[0] == SLASH:
        raw = bytearray()
        for b in operand:
            if len(raw) >= 219:
                return 2, None
            raw.append(b)
    else:
        if env.pfx_error is not None or not env.prefix:
            return 1, None
        pfx_hi = bytes((b | 0x80) for b in env.prefix)
        if len(pfx_hi) >= 218:
            return 2, None
        raw = bytearray(pfx_hi)
        raw.append(SLASH)
        for b in operand:
            if len(raw) >= 219:
                return 2, None
            raw.append(b)
    canon = bytearray()
    i = 0
    raw = bytes(raw)
    while i < len(raw):
        if raw[i] == SLASH:
            i += 1
            continue
        start = i
        while i < len(raw) and raw[i] != SLASH:
            i += 1
        comp = raw[start:i]
        if len(comp) == 1 and comp[0] == DOT:
            continue
        if len(comp) == 2 and comp[0] == DOT and comp[1] == DOT:
            idx = -1
            for k in range(len(canon) - 1, -1, -1):
                if canon[k] == SLASH:
                    idx = k
                    break
            if idx > 0:
                del canon[idx:]
            else:
                canon.clear()
            continue
        if len(canon) >= 158:
            return 2, None
        canon.append(SLASH)
        for b in comp:
            if len(canon) >= 159:
                return 2, None
            canon.append(b)
    if not canon:
        canon.append(SLASH)
    return 0, bytes(canon)


def realpath_gfi_ok(canon: bytes, env: Env) -> bool:
    p7 = bytes(b & 0x7F for b in canon)
    if not p7 or len(p7) > 64:    # liba MKPATH max 64 chars
        return False
    return env.exists(p7)


def realpath_model(argv: List[bytes], env: Env):
    mode, operands, unknown = parse_realpath(argv)
    if unknown or not operands:
        return 2, b"", hb(HPFX)
    out = bytearray()
    err = bytearray()
    rc = 0
    for operand in operands:
        ecode, canon = realpath_resolve(operand, env)
        if ecode:
            tail = {1: HPFX_NOCWD, 2: HPFX_LONG}.get(ecode, HPFX_INVALID)
            # RP_SAYERR prints the string (which already ends in $8D) then
            # PUTC $8D, so realpath diagnostics end in two $8D bytes.
            err += hb("realpath: ") + operand + hb(tail) + bytes([CR, CR])
            rc = 1
            continue
        assert canon is not None
        idx = -1
        for k in range(len(canon) - 1, -1, -1):
            if canon[k] == SLASH:
                idx = k
                break
        if idx <= 0:
            ok = True if mode == 0 else realpath_gfi_ok(canon, env)
        elif mode == 0:
            ok = realpath_gfi_ok(canon[:idx], env)
        else:
            ok = realpath_gfi_ok(canon, env)
        if ok:
            out += canon + bytes([CR])
        else:
            err += hb("realpath: ") + operand + hb(HPFX_NOENT) + bytes([CR, CR])
            rc = 1
    return rc, bytes(out), bytes(err)


# ---------------------------------------------------------------------------
# model: readlink (apps/maux/readlink.c + sdk/maux/common/{fileio,posixextra,
# stat,stub_readlink}.c; C 7-bit argv, text-mode output)
# ---------------------------------------------------------------------------
def parse_readlink(argv: List[bytes]):
    cargs = [strip_arg(a) for a in argv]
    canonical = False
    ops: List[bytes] = []
    i = 1
    bad = False
    while i < len(cargs):
        a = cargs[i]
        if a and a[0] == 0x2D and len(a) > 1 and a[1] != 0x2D:
            for ch in a[1:]:
                if ch == ord("f"):
                    canonical = True
                else:
                    bad = True
                    break
            if bad:
                break
            i += 1
        elif a == b"--":
            i += 1
            break
        elif a and a[0] == 0x2D and len(a) > 1:
            bad = True
            break
        else:
            ops.append(a)
            i += 1
    if not bad:
        while i < len(cargs):
            ops.append(cargs[i])
            i += 1
    if bad or len(ops) != 1:
        return None, None, True
    return canonical, ops[0], False


def c_isdot(s: bytes, i: int) -> int:
    if s[i] != 0x2E:
        return 0
    if i + 1 == len(s) or s[i + 1] == 0x2F:
        return 1
    if s[i + 1] == 0x2E and (i + 2 == len(s) or s[i + 2] == 0x2F):
        return 2
    return 0


def maux_mkpath_model(name: bytes, env: Env):
    """sdk/maux/common/fileio.c maux_mkpath -> (error, 7-bit MLI path)."""
    dots = False
    for i in range(len(name)):
        if (i == 0 or name[i - 1] == 0x2F) and c_isdot(name, i):
            dots = True
            break
    if not dots:
        out = bytearray()
        for ch in name:
            if ch == 0x2F and out and out[-1] == 0x2F:
                continue
            if len(out) == 64:
                return 0x40, b""
            out.append(ch & 0x7F)
        if len(out) > 1 and out[-1] == 0x2F:
            out.pop()
        if not out:
            return 0x40, b""
        return 0, bytes(out)
    out = bytearray()
    if not name.startswith(b"/"):
        if env.pfx_error is not None:
            return env.pfx_error, b""
        out.extend(bytes(b & 0x7F for b in env.prefix))
        if len(out) > 1 and out[-1] == 0x2F:
            out.pop()
    i = 0
    while i < len(name):
        while i < len(name) and name[i] == 0x2F:
            i += 1
        if i >= len(name):
            break
        k = c_isdot(name, i)
        if k:
            if k == 2:
                while out:
                    ch = out.pop()
                    if ch == 0x2F:
                        break
            i += k
            continue
        if len(out) == 64:
            return 0x40, b""
        out.append(0x2F)
        while i < len(name) and name[i] != 0x2F:
            if len(out) == 64:
                return 0x40, b""
            out.append(name[i] & 0x7F)
            i += 1
    if not out:
        out.append(0x2F)
    return 0, bytes(out)


def stat_ok(path: bytes, env: Env) -> bool:
    e, mli = maux_mkpath_model(path, env)
    if e:
        return False
    return env.exists(mli)


def getcwd_model(env: Env):
    if env.pfx_error is not None:
        return None
    pfx = bytes(b & 0x7F for b in env.prefix)
    n = len(pfx)
    if n > 1 and pfx[n - 1] == 0x2F:
        n -= 1
    if n + 1 > 65:
        return None
    return pfx[:n]


def sdk_realpath_model(path: bytes, env: Env):
    if not path or not stat_ok(path, env):
        return None
    if path.startswith(b"/"):
        e, tmp = maux_mkpath_model(path, env)
        return tmp if e == 0 else None
    full = getcwd_model(env)
    if full is None:
        return None
    # Avoid the C getcwd buffer under-read for an empty prefix; realpath.s's
    # own empty-prefix path is covered separately.  The shipped C helper is
    # not defined for full == "" in posixextra.c's strlen(full)-1 probe.
    if not full:
        return None
    if len(full) + len(path) + 2 > 65:
        return None
    if not full.endswith(b"/"):
        full += b"/"
    full += path
    e, tmp = maux_mkpath_model(full, env)
    return tmp if e == 0 else None


def readlink_model(argv: List[bytes], env: Env):
    canonical, path, bad = parse_readlink(argv)
    if bad or path is None:
        return 2, b"", text_encode(RL_USAGE)
    if canonical:
        res = sdk_realpath_model(path, env)
        if res is not None:
            return 0, text_encode(res + b"\n"), b""
    msg = b"readlink: '" + path + b"'" + RL_UNSUP
    return 1, b"", text_encode(msg)


def model_for(tool: str, argv: List[bytes], env: Env):
    if tool == "dirname":
        return dirname_model(argv)
    if tool == "basename":
        return basename_model(argv)
    if tool == "realpath":
        return realpath_model(argv, env)
    return readlink_model(argv, env)


# ---------------------------------------------------------------------------
# harness build/extract and guest runner
# ---------------------------------------------------------------------------
class SetupError(Exception):
    pass


class Failure(Exception):
    pass


def run_cmd(cmd, cwd=None, env=None, timeout=300):
    try:
        return subprocess.run(cmd, cwd=None if cwd is None else str(cwd),
                              env=env, capture_output=True, timeout=timeout)
    except subprocess.TimeoutExpired as e:
        raise SetupError("command timed out: %s (%s)" %
                         (" ".join(str(x) for x in cmd), e))


def find_a2minix() -> Path:
    exe = ROOT / "build" / "tools" / "a2minix"
    if exe.is_file() and os.access(str(exe), os.X_OK):
        return exe
    go = shutil.which("go") or os.path.expanduser("~/.local/bin/go")
    if not os.path.isfile(go):
        raise SetupError("go is required to build build/tools/a2minix")
    env = os.environ.copy()
    env.setdefault("CARGO_TARGET_DIR",
                   str(ROOT.parent / ".cargo-target" / "agent-7"))
    env.setdefault("GOCACHE", str(ROOT / "build" / "gocache"))
    env.setdefault("GOPATH", str(ROOT / "build" / "gopath"))
    env.setdefault("GOTMPDIR", str(ROOT / "build" / "gotmp"))
    env.setdefault("GOFLAGS", "-buildvcs=false")
    for k in ("GOCACHE", "GOPATH", "GOTMPDIR"):
        Path(env[k]).mkdir(parents=True, exist_ok=True)
    exe.parent.mkdir(parents=True, exist_ok=True)
    r = run_cmd([go, "build", "-o", str(exe), "./cmd/a2minix"],
                cwd=ROOT, env=env, timeout=600)
    if r.returncode != 0 or not os.access(str(exe), os.X_OK):
        raise SetupError("build a2minix failed: %s" %
                         ((r.stderr + r.stdout)[-1000:].decode("utf-8", "replace")))
    return exe


def compile_harness(work: Path) -> Path:
    src = ROOT / "os" / "maux" / "direct" / "test" / "cmdsim_a2_3155.c"
    vr = ROOT / "tools" / "vendor" / "vrEmu6502" / "src"
    for p in (src, vr / "vrEmu6502.c", vr / "vrEmu6502.h"):
        if not p.is_file():
            raise SetupError("missing harness source: %s" % p)
    gcc = shutil.which("gcc")
    if not gcc:
        raise SetupError("gcc is required to build the cmdsim harness")
    out = work / "cmdsim_a2_3155"
    r = run_cmd([gcc, "-std=gnu99", "-O2", "-Wall", "-Wextra", "-Werror",
                 "-Wno-error=maybe-uninitialized", "-DVR_EMU_6502_STATIC",
                 "-I", str(vr), "-o", str(out), str(src),
                 str(vr / "vrEmu6502.c")], timeout=180)
    if r.returncode != 0:
        raise SetupError("harness compile failed:\n%s" %
                         ((r.stderr + r.stdout)[-3000:].decode("utf-8", "replace")))
    return out


def extract_bins(card: Path, work: Path) -> Dict[str, Path]:
    a2minix = find_a2minix()
    bindir = work / "shipped-bin"
    bindir.mkdir()
    bins: Dict[str, Path] = {}
    for tool in TOOLS:
        p = bindir / tool
        r = run_cmd([str(a2minix), "cat", str(card), "/bin/" + tool], timeout=120)
        if r.returncode != 0 or not r.stdout:
            raise SetupError("cannot extract /bin/%s from card %s: rc=%d %s" %
                             (tool, card, r.returncode,
                              r.stderr.decode("utf-8", "replace")[-500:]))
        p.write_bytes(r.stdout)
        bins[tool] = p
    return bins


def verify_binaries(bins: Dict[str, Path], where: str) -> None:
    for tool in TOOLS:
        p = bins[tool]
        if not p.is_file():
            raise SetupError("shipped /bin/%s is missing in %s: %s" %
                             (tool, where, p))
        data = p.read_bytes()
        want_size, want_sha = EXPECTED[tool]
        sha = hashlib.sha256(data).hexdigest()
        if len(data) != want_size or sha != want_sha:
            raise SetupError(
                "shipped /bin/%s does not match A2-3155 provenance: "
                "got %d bytes sha256 %s, expected %d bytes sha256 %s" %
                (tool, len(data), sha, want_size, want_sha))
        print("ok   /bin/%-8s %5d bytes sha256 %s" % (tool, len(data), sha[:16]))
        bp = BUILD_PATHS[tool]
        if bp.is_file():
            bdata = bp.read_bytes()
            bsha = hashlib.sha256(bdata).hexdigest()
            if len(bdata) != want_size or bsha != want_sha:
                raise SetupError(
                    "seed-built %s does not match shipped /bin/%s: "
                    "%d bytes sha256 %s" % (bp, tool, len(bdata), bsha))
            print("ok   seed-built %s matches shipped bytes" % bp.relative_to(ROOT))


def find_card(explicit: Optional[str]) -> Optional[Path]:
    if explicit:
        c = Path(explicit)
        if not c.is_file() or c.stat().st_size == 0:
            raise SetupError("--card is not a non-empty file: %s" % c)
        return c
    env = os.environ.get("A2_3155_HDV")
    if env:
        c = Path(env)
        if not c.is_file() or c.stat().st_size == 0:
            raise SetupError("A2_3155_HDV is not a non-empty file: %s" % c)
        return c
    if DEFAULT_CARD.is_file() and DEFAULT_CARD.stat().st_size > 0:
        return DEFAULT_CARD
    return None


class Result:
    def __init__(self, rc, out, err, events, exit_line, hstderr):
        self.rc = rc
        self.out = out
        self.err = err
        self.events = events
        self.exit_line = exit_line
        self.hstderr = hstderr


class Guest:
    def __init__(self, bins: Dict[str, Path], sim: Path, work: Path):
        self.bins = bins
        self.sim = sim
        self.work = work
        self.runs = 0
        self.counter = 0
        self.current_case = ""

    def run(self, tool: str, args: Sequence = (), *,
            fixtures: Optional[Dict] = None, dirs: Sequence = (),
            stdin: bytes = b"", env: Optional[Env] = None,
            fdstat: Sequence[str] = (), log_io: bool = False,
            max_cycles: int = MAX_CYCLES) -> Result:
        if env is None:
            env = Env(fixtures, dirs)
        self.counter += 1
        self.runs += 1
        d = self.work / ("r%04d" % self.counter)
        d.mkdir()
        inp = d / "stdin"
        outp = d / "out"
        errp = d / "err"
        logp = d / "log"
        inp.write_bytes(stdin)
        cmd: List[bytes] = [
            os.fsencode(str(self.sim)), os.fsencode(str(self.bins[tool])),
            os.fsencode(str(inp)), os.fsencode(str(outp)),
            os.fsencode(str(errp)), str(max_cycles).encode(),
            b"--log", os.fsencode(str(logp)),
            b"--prefix", env.prefix,
        ] + ([b"--prefix-error", str(env.pfx_error).encode()]
             if env.pfx_error is not None else [])
        for a in (tool, *args):
            cmd += [b"--arg", arg_bytes(a)]
        for i, (gpath, content) in enumerate((fixtures or {}).items()):
            hp = d / ("fix_%03d" % i)
            hp.write_bytes(arg_bytes(content))
            spec = arg_bytes(gpath) + b"=" + os.fsencode(str(hp))
            cmd += [b"--rfile", spec]
        for i, gpath in enumerate(dirs):
            hp = d / ("dir_%03d" % i)
            hp.mkdir()
            spec = arg_bytes(gpath)
            cmd += [b"--dir", spec]
        for fd in fdstat:
            cmd += [b"--fdstat", fd.encode()]
        if log_io:
            cmd += [b"--log-io"]
        try:
            r = subprocess.run(cmd, capture_output=True, timeout=120)
        except subprocess.TimeoutExpired:
            raise Failure("harness timed out for %s %r" % (tool, args))
        hstderr = r.stderr.decode("utf-8", "replace")
        if r.returncode in (124, 125):
            raise Failure("harness status %d for %s %r\n%s" %
                          (r.returncode, tool, args, hstderr[-2000:]))
        if "unimplemented syscall" in hstderr:
            raise Failure("unimplemented syscall for %s %r:\n%s" %
                          (tool, args, hstderr[-2000:]))
        out = outp.read_bytes()
        err = errp.read_bytes()
        logtxt = logp.read_text(errors="replace") if logp.is_file() else ""
        lines = logtxt.splitlines()
        if not lines or not lines[-1].startswith("exit status="):
            raise Failure("missing exit status line for %s %r: %r" %
                          (tool, args, lines[-3:]))
        exit_line = lines[-1]
        events = lines[:-1]
        m = re.match(r"exit status=(-?\d+) ", exit_line)
        if not m or int(m.group(1)) != r.returncode:
            raise Failure("exit line %r disagrees with process rc %d" %
                          (exit_line, r.returncode))
        return Result(r.returncode, out, err, events, exit_line, hstderr)


def eq(what: str, got, want) -> None:
    if got == want:
        return
    if isinstance(got, bytes) and isinstance(want, bytes):
        raise Failure("%s mismatch\n  got  %r\n       %s\n  want %r\n       %s" %
                      (what, got, got.hex(), want, want.hex()))
    raise Failure("%s mismatch\n  got  %r\n  want %r" % (what, got, want))


def vcheck(g: Guest, tool: str, args: Sequence, *,
           fixtures: Optional[Dict] = None, dirs: Sequence = (),
           prefix: bytes = DEFAULT_PREFIX, pfx_error: Optional[int] = None,
           stdin: bytes = b"", fdstat: Sequence[str] = (),
           log_io: bool = False, no_read: bool = False) -> Result:
    env = Env(fixtures, dirs, prefix, pfx_error)
    res = g.run(tool, args, env=env, fixtures=fixtures, dirs=dirs,
                stdin=stdin, fdstat=fdstat, log_io=log_io)
    argv = [tool.encode()] + [arg_bytes(a) for a in args]
    want_rc, want_out, want_err = model_for(tool, argv, env)
    eq("%s %r rc" % (tool, args), res.rc, want_rc)
    eq("%s %r stdout" % (tool, args), res.out, want_out)
    eq("%s %r stderr" % (tool, args), res.err, want_err)
    # Every output/error byte from these tools is maux high-bit text; a raw
    # LF or CR or low-bit byte is a regression in the text contract.
    for label, blob in (("stdout", res.out), ("stderr", res.err)):
        for b in blob:
            if b < 0x80:
                raise Failure("%s %r %s has low-bit 0x%02X: %r" %
                              (tool, args, label, b, blob))
    if no_read:
        reads = [e for e in res.events if e.startswith("read ")]
        eq("%s %r stdin read events" % (tool, args), reads, [])
    return res


CASES = []


def case(name: str, tool: str):
    def deco(fn):
        CASES.append((name, tool, fn))
        return fn
    return deco


# ---------------------------------------------------------------------------
# cases: dirname / basename
# ---------------------------------------------------------------------------
@case("dirname_usage_and_lexing", "dirname")
def dirname_usage_and_lexing(g: Guest) -> None:
    for args in ([], ["a", "b"], ["a", "b", "c"], []):
        vcheck(g, "dirname", args)
    # No option parser: option-looking words are path operands.
    for op in ["-h", "--help", "--", "-", "--version", "-E"]:
        r = vcheck(g, "dirname", [op])
        eq("dirname %s stdout" % op, r.out, bytes([DOT, CR]))


@case("dirname_slash_component_matrix", "dirname")
def dirname_slash_component_matrix(g: Guest) -> None:
    paths = [
        "", ".", "..", "a", "a/", "/", "//", "///", "////",
        "/a", "//a", "///a", "/a/", "//a//", "a/b", "a/b/", "a//b",
        "a///b", "a/b//", "/a/b", "/a/b/", "//a//b//", "/a/b/c",
        "/a/b/c/", "a/b/c", "a/b/c/", "foo/bar.txt", "foo/bar.txt/",
        "/mnt/VOL/DIR/FILE", "/mnt/VOL/DIR/FILE/", "x.y/z.w",
    ]
    for p in paths:
        vcheck(g, "dirname", [p])


@case("dirname_length_and_encoding_boundaries", "dirname")
def dirname_length_and_encoding_boundaries(g: Guest) -> None:
    # WBUFSZ=96: output 95 allowed, 96 is "string too long" rc 1.
    for n in (0, 1, 94, 95, 96, 97):
        p = "a" * n + "/z"
        vcheck(g, "dirname", [p])
    for n in (0, 1, 94, 95, 96, 97):
        # Output length n via trailing slash component removal from n+1 prefix.
        p = "/" + "b" * n + "/z"
        vcheck(g, "dirname", [p])
    # 8-bit length scan wraps at 256: 255 is scanned, >=256 sees length 0.
    longbase = ("d" * 60 + "/") * 4 + "z"
    for n in (254, 255, 256, 257, 300):
        vcheck(g, "dirname", ["a" * n])
        vcheck(g, "dirname", [longbase[:n]])
    # LF/CR/$8D/CRLF/mixed bytes in high-bit argv; only '/' is a separator.
    for blob in (b"a\nb/c", b"a\rb/c", b"a\x8db/c", b"a\r\nb/c",
                 b"a\n\r\x8d\r\nb/c", b"/a\nb/c\rd", b"a\n/b\rc\x8d/d\r\n"):
        vcheck(g, "dirname", [blob])
    # Path names with spaces, punctuation, high-bit text preserved.
    for op in ["a b/c d", "a\tb/c", "a\\b/c", "-/--", "a/ b /c", "ä/ö"]:
        vcheck(g, "dirname", [op])


@case("basename_usage_and_lexing", "basename")
def basename_usage_and_lexing(g: Guest) -> None:
    for args in ([], ["a", "b", "c"], ["a", "b", "c", "d"]):
        vcheck(g, "basename", args)
    for op in ["-h", "--help", "--", "-", "-E"]:
        r = vcheck(g, "basename", [op])
        eq("basename %s stdout" % op, r.out, hb(op) + bytes([CR]))
    vcheck(g, "basename", ["--help", "suffix"])


@case("basename_path_suffix_matrix", "basename")
def basename_path_suffix_matrix(g: Guest) -> None:
    paths = [
        "", ".", "..", "a", "a/", "/", "//", "///", "/a", "//a", "/a/",
        "a/b", "a/b/", "a//b", "a///b", "/a/b", "/a/b/", "//a//b//",
        "a/b/c", "/a/b/c/", "foo/bar.txt", "foo/bar.txt/", "x.y/z.w",
        "/mnt/VOL/DIR/FILE",
    ]
    for p in paths:
        vcheck(g, "basename", [p])
    pairs = [
        ("foo.txt", ".txt"), ("foo.txt", "txt"), ("foo.txt", ".TXT"),
        ("foo.txt", ""), ("foo.txt", "foo.txt"), ("foo.txt", "oo.txt"),
        ("foo", ".txtlong"), ("foo", "foo"), ("a.txt", "a.txt"),
        ("a.txt", "x.txt"), (".txt", ".txt"), ("ab.txt", ".txt"),
        ("a/b.tar.gz", ".gz"), ("a/b.tar.gz", "tar.gz"), ("a/b.tar.gz", "z"),
        ("/a/b/", "b"), ("/a/b/", "/b"), ("a//b//", "b"), ("a/b", "b/"),
        ("a/b", ""), ("", "x"), ("/", "x"), ("//", "/"), ("foo.txt", ".*"),
        ("a/b.txt", ".txt"), ("a/b.txt", "b.txt"),
    ]
    for p, s in pairs:
        vcheck(g, "basename", [p, s])


@case("basename_length_suffix_boundaries", "basename")
def basename_length_suffix_boundaries(g: Guest) -> None:
    for n in (94, 95, 96, 97, 200):
        vcheck(g, "basename", ["a" * n])
        vcheck(g, "basename", ["a" * n, "z"])
    # Suffix stripping brings a long base under the 95-byte copy cap.
    for n, suf in ((96, "z"), (100, "a" * 10), (101, "a" * 10),
                   (97, ".txt"), (102, ".txt"), (95, ""), (96, "a" * 96)):
        vcheck(g, "basename", ["a" * n + (suf if suf and suf != ".txt" else ""), suf])
        vcheck(g, "basename", ["x" * n, suf])
    # 8-bit length scan wrap at 256 for operand and suffix.
    for n in (254, 255, 256, 257, 300):
        vcheck(g, "basename", ["a" * n])
        vcheck(g, "basename", ["a" * n, "a"])
        vcheck(g, "basename", ["a", "b" * n])
    # LF/CR/$8D/CRLF/mixed in operand and suffix.
    blobs = [b"a\nb", b"a\rb", b"a\x8db", b"a\r\nb", b"a\n\r\x8d\r\nb"]
    for blob in blobs:
        vcheck(g, "basename", [blob])
        vcheck(g, "basename", [b"p/" + blob, blob])
        vcheck(g, "basename", [b"p/" + blob, b"\n"])
        vcheck(g, "basename", [blob + b".txt", b".txt"])
    vcheck(g, "basename", ["a b/c d", "-/--", "ä/ö"])


# ---------------------------------------------------------------------------
# cases: realpath
# ---------------------------------------------------------------------------
@case("realpath_usage_and_option_errors", "realpath")
def realpath_usage_and_option_errors(g: Guest) -> None:
    for args in ([], ["-e"], ["-E"], ["-e", "-E"], ["--"], ["-h"],
                 ["--help"], ["--version"], ["-x"], ["-?"], ["-Ex"],
                 ["-xE"], ["-e-"], ["-eeeX"], ["--E"], ["--e"], ["---"],
                 ["-e", "--bad"], ["-h", "/in/a"]):
        vcheck(g, "realpath", args)


@case("realpath_option_precedence_and_lexing", "realpath")
def realpath_option_precedence_and_lexing(g: Guest) -> None:
    files = {"/IN/A": b"x"}
    dirs = ["/IN"]
    # -e requires full path; -E checks parent only (and accepts single
    # component without GFI).  Single-component /in proves the distinction.
    for opts in ([], ["-E"], ["-e"], ["-eE"], ["-Ee"], ["-ee"], ["-EE"],
                 ["-e", "-E"], ["-E", "-e"], ["-e", "-e"], ["-E", "-E"]):
        vcheck(g, "realpath", opts + ["/in"], dirs=dirs, fixtures=files)
        vcheck(g, "realpath", opts + ["/in/a"], dirs=dirs, fixtures=files)
    # -- ends options; a bare - and option-looking words are operands.
    vcheck(g, "realpath", ["--", "/in/a"], dirs=dirs, fixtures=files)
    vcheck(g, "realpath", ["-e", "--", "/in/a"], dirs=dirs, fixtures=files)
    vcheck(g, "realpath", ["-e", "--", "-e"], dirs=dirs, fixtures=files)
    vcheck(g, "realpath", ["--", "-e", "--"], dirs=dirs, fixtures=files)
    vcheck(g, "realpath", ["-"], dirs=dirs, fixtures=files)
    vcheck(g, "realpath", ["-e", "-"], dirs=dirs, fixtures=files)
    # Option parsing stops at the first operand; later -e is a path.
    vcheck(g, "realpath", ["/in/a", "-e"], dirs=dirs, fixtures=files)
    vcheck(g, "realpath", ["-e", "/in/a", "-E"], dirs=dirs, fixtures=files)


@case("realpath_canonicalization_matrix", "realpath")
def realpath_canonicalization_matrix(g: Guest) -> None:
    # Fixture tree makes -E parent checks (or -e full checks) succeed.
    dirs = ["/", "/IN", "/IN/A", "/IN/A/B", "/A", "/A/B", "/C", "/MNT",
            "/MNT/VOL", "/MNT/VOL/DIR"]
    files = {"/IN/A/F": b"x", "/A/B/C": b"y", "/C": b"z"}
    paths = [
        "", ".", "..", "./", "../", "a", "a/", "a//", "a/b", "a/b/",
        "a//b", "a/./b", "a/../b", "a/b/..", "a/b/../..", "a/../../b",
        "../a", "../../a", "./a", "././a", "a/.", "a/..", ".",
        "/", "//", "///", "/.", "/..", "/a", "/a/", "//a//", "/a/./b",
        "/a/../b", "/a/b/..", "/a/b/../..", "/a/../../b", "/IN",
        "/IN/", "/IN/A", "/IN/A/", "/IN/A/B", "/IN/A/B/", "/in/a/b",
        "/IN//A///B", "/IN/./A/../A/B", "/IN/A/../../A", "/C",
        "/MNT/VOL/DIR", "/MNT/VOL/DIR/..", "/MNT/VOL/DIR/../..",
        "/mnt/vol/dir", "/A/B/C", "/A/B/./C", "/A/B/../B/C",
    ]
    for p in paths:
        vcheck(g, "realpath", ["-E", p], dirs=dirs, fixtures=files)
        vcheck(g, "realpath", ["-e", p], dirs=dirs, fixtures=files)


@case("realpath_existence_multi_operand", "realpath")
def realpath_existence_multi_operand(g: Guest) -> None:
    dirs = ["/IN", "/IN/A", "/IN/A/DIR"]
    files = {"/IN/A/F": b"file", "/IN/A/DIR/G": b"deep", "/IN/Z": b"z"}
    # -E single component accepts even absent; -e requires GFI.
    vcheck(g, "realpath", ["-E", "/missing"], dirs=dirs, fixtures=files)
    vcheck(g, "realpath", ["-e", "/missing"], dirs=dirs, fixtures=files)
    vcheck(g, "realpath", ["/missing"], dirs=dirs, fixtures=files)
    # -E multi-component checks parent; -e checks full.
    vcheck(g, "realpath", ["-E", "/in/a/f"], dirs=dirs, fixtures=files)
    vcheck(g, "realpath", ["-e", "/in/a/f"], dirs=dirs, fixtures=files)
    vcheck(g, "realpath", ["-E", "/in/a/no"], dirs=dirs, fixtures=files)
    vcheck(g, "realpath", ["-e", "/in/a/no"], dirs=dirs, fixtures=files)
    vcheck(g, "realpath", ["-E", "/in/no/f"], dirs=dirs, fixtures=files)
    vcheck(g, "realpath", ["-e", "/in/no/f"], dirs=dirs, fixtures=files)
    vcheck(g, "realpath", ["-E", "/in/a/dir/g"], dirs=dirs, fixtures=files)
    vcheck(g, "realpath", ["-e", "/in/a/dir/g"], dirs=dirs, fixtures=files)
    # Case-insensitive guest fixtures, preserving operand case in output.
    vcheck(g, "realpath", ["-e", "/In/A/F"], dirs=dirs, fixtures=files)
    vcheck(g, "realpath", ["/In/A/f"], dirs=dirs, fixtures=files)
    # Multiple operands: diagnose-and-continue preserves order and rc 1.
    vcheck(g, "realpath", ["-e", "/in/a/f", "/missing", "/in/z"],
           dirs=dirs, fixtures=files)
    vcheck(g, "realpath", ["-E", "/in/a/f", "/in/no/x", "/in/z"],
           dirs=dirs, fixtures=files)
    vcheck(g, "realpath", ["-e", "/no1", "/no2", "/no3"],
           dirs=dirs, fixtures=files)
    vcheck(g, "realpath", ["-E", "/in/a/f", "/in/a/f", "/in/a/f"],
           dirs=dirs, fixtures=files)
    # Root exists only when the fixture tree supplies it.
    vcheck(g, "realpath", ["-e", "/"], dirs=dirs, fixtures=files)
    vcheck(g, "realpath", ["-e", "/"], dirs=["/IN"], fixtures=files)
    vcheck(g, "realpath", ["-E", "/"], dirs=["/IN"], fixtures=files)


@case("realpath_relative_prefix_and_errors", "realpath")
def realpath_relative_prefix_and_errors(g: Guest) -> None:
    dirs = ["/IN", "/IN/A", "/VOL", "/VOL/DIR", "/VOL/DIR/SUB", "/"]
    files = {"/IN/A/F": b"x", "/VOL/DIR/SUB/F": b"y"}
    # Default /IN prefix.
    for p in ("a/f", "a", "a/f/", "./a/f", "a/../a/f", "../in/a/f"):
        vcheck(g, "realpath", ["-E", p], dirs=dirs, fixtures=files)
        vcheck(g, "realpath", ["-e", p], dirs=dirs, fixtures=files)
    # Custom prefixes, trailing slash, root, deep prefix.
    vcheck(g, "realpath", ["-E", "dir/sub/f"], dirs=dirs, fixtures=files,
           prefix=b"/VOL")
    vcheck(g, "realpath", ["-E", "sub/f"], dirs=dirs, fixtures=files,
           prefix=b"/VOL/DIR/")
    vcheck(g, "realpath", ["-E", "in/a/f"], dirs=dirs, fixtures=files,
           prefix=b"/")
    vcheck(g, "realpath", ["-E", "a/f"], dirs=dirs, fixtures=files,
           prefix=b"/IN/")
    vcheck(g, "realpath", ["-E", "a/f"], dirs=dirs, fixtures=files,
           prefix=b"/" + b"P" * 20)
    # Empty prefix -> error 1 "no current directory to resolve against".
    for p in ("", "a", "a/f", ".", ".."):
        vcheck(g, "realpath", [p], dirs=dirs, fixtures=files, prefix=b"")
    # GETPFX syscall failure -> same error 1 diagnostic; absolute operands
    # never consult GETPFX.
    for p in ("a", ".", "a/f"):
        vcheck(g, "realpath", [p], dirs=dirs, fixtures=files,
               pfx_error=0x45)
        vcheck(g, "realpath", ["-e", p], dirs=dirs, fixtures=files,
               pfx_error=0xE2)
    vcheck(g, "realpath", ["/in/a/f"], dirs=dirs, fixtures=files,
           pfx_error=0x45)
    # Multiple operands across prefix errors.
    vcheck(g, "realpath", ["a", "/in/a/f", "b"], dirs=dirs, fixtures=files,
           prefix=b"")
    vcheck(g, "realpath", ["a", "/in/a/f"], dirs=dirs, fixtures=files,
           pfx_error=0x45)


@case("realpath_boundaries_and_diagnostics", "realpath")
def realpath_boundaries_and_diagnostics(g: Guest) -> None:
    # MKPATH accepts exactly 64 chars; 65+ canonical is GFI failure (ENOENT
    # diagnostic); canonical folding >159 is error 2 (file name too long).
    base = b"/" + b"a" * 62             # 63 chars
    for extra in (0, 1, 2):             # 63, 64, 65 chars
        p = base + b"a" * extra
        name = norm_guest(p)
        fixtures = {name: b"x"}
        vcheck(g, "realpath", ["-e", p], fixtures=fixtures)
        vcheck(g, "realpath", ["-E", p], fixtures=fixtures)
        vcheck(g, "realpath", ["-e", p])
        vcheck(g, "realpath", ["-E", p])
    # Single-component canonical >64: -E accepts without MKPATH; -e fails.
    for clen in (65, 100, 158, 159, 160):
        p = "/" + "a" * (clen - 1)
        vcheck(g, "realpath", ["-E", p])
        vcheck(g, "realpath", ["-e", p])
    # Raw buffer RP_RAWSZ=220: absolute 219 accepted, 220 -> error 2.
    # Use repeated "/./" to keep canonical folding tiny (/a) at long raw.
    for raw_len in (218, 219, 220):
        p = b"/a" + b"/." * ((raw_len - 2) // 2)
        if len(p) < raw_len:
            p += b"/" * (raw_len - len(p))
        assert len(p) == raw_len
        vcheck(g, "realpath", ["-E", p])
        vcheck(g, "realpath", ["-e", p], fixtures={"/A": b"x"})
    # Relative buffer: prefix /IN (3) + "/" + operand; max total 219.
    for olen in (214, 215, 216, 217):
        op = (b"./" * (olen // 2) + b"a")[:olen]
        assert len(op) == olen
        vcheck(g, "realpath", ["-E", op], dirs=["/IN"], fixtures={})
        vcheck(g, "realpath", ["-e", op], dirs=["/IN"], fixtures={"/IN/A": b"x"})
    # Canonical push boundary: one 158-char component -> 159 canonical ok;
    # 159-char component -> 160 canonical -> error 2.
    for clen in (157, 158, 159):
        p = b"/" + b"z" * (clen - 1)
        vcheck(g, "realpath", ["-E", p])
        vcheck(g, "realpath", ["-e", p])
        vcheck(g, "realpath", ["-e", p], fixtures={norm_guest(p): b"x"})
    # Relative prefix length near raw cap; long prefix output accepted.
    pref = b"/" + b"P" * 30
    vcheck(g, "realpath", ["-E", "a"], dirs=[pref], prefix=pref)
    vcheck(g, "realpath", ["x", "/missing", "a"], dirs=["/IN"],
           fixtures={"/IN/A": b"x"})
    # Diagnostic echo preserves operand bytes (including controls/case).
    for op in (b"/no\nsuch", b"/no\rsuch", b"/no\x8dsuch", b"/no\r\nsuch",
               b"/MIXED/Case", b"/a/../no/such"):
        vcheck(g, "realpath", ["-e", op], dirs=["/A"], fixtures={})
    vcheck(g, "realpath", ["-E", "/a/b/c"], fixtures={"/A": b"x"},
           dirs=["/A"])
    vcheck(g, "realpath", ["-e", "/a/./b/../c"], dirs=["/A"], fixtures={})


# ---------------------------------------------------------------------------
# cases: readlink
# ---------------------------------------------------------------------------
@case("readlink_usage_and_option_matrix", "readlink")
def readlink_usage_and_option_matrix(g: Guest) -> None:
    for args in ([], ["-h"], ["--help"], ["--version"], ["-x"], ["-F"],
                 ["-fx"], ["-xf"], ["--x"], ["---"], ["-f"], ["-ff"],
                 ["-f", "-f"], ["a", "b"], ["--", "a", "b"], ["a", "-f"],
                 ["--foo", "a"], ["-f", "--help"], ["--"]):
        vcheck(g, "readlink", args)
    # Valid option forms with a path.
    files = {"/IN/A": b"x"}
    for args in (["-f", "/in/a"], ["-ff", "/in/a"], ["-fff", "/in/a"],
                 ["-f", "-f", "/in/a"], ["-f", "--", "/in/a"],
                 ["--", "-f"], ["--", "--"], ["-"], ["-f", "-"],
                 ["/in/a", "-f"], ["/in/a"]):
        vcheck(g, "readlink", args, dirs=["/IN"], fixtures=files)
    # Unknown/extra operands really fail, including after --.
    vcheck(g, "readlink", ["--", "-f"], dirs=["/IN"], fixtures=files)
    vcheck(g, "readlink", ["-f", "--", "-f"], dirs=["/IN"], fixtures=files)
    vcheck(g, "readlink", ["--", "a", "b"], dirs=["/IN"], fixtures=files)


@case("readlink_plain_unsupported_matrix", "readlink")
def readlink_plain_unsupported_matrix(g: Guest) -> None:
    paths = [
        "", ".", "..", "a", "/", "//", "/in/a", "/in/missing", "-",
        "a b", "/a/b/c", "/IN/A", "a/./b/../c",
    ]
    for p in paths:
        r = vcheck(g, "readlink", [p], dirs=["/IN"], fixtures={"/IN/A": b"x"})
        eq("readlink plain rc %r" % p, r.rc, 1)
        eq("readlink plain events %r" % p,
           [e for e in r.events if e.startswith("read")], [])
    # Option-looking words become plain path operands only after --.
    for p in ("-f", "--help", "--", "-x"):
        vcheck(g, "readlink", ["--", p], dirs=["/IN"], fixtures={"/IN/A": b"x"})
        vcheck(g, "readlink", ["-f", "--", p], dirs=["/IN"],
               fixtures={"/IN/A": b"x"})
    for p in (b"a\nb", b"a\rb", b"a\x8db", b"a\r\nb", b"a\n\r\x8d\r\nb"):
        vcheck(g, "readlink", [p])


@case("readlink_f_canonical_resolution", "readlink")
def readlink_f_canonical_resolution(g: Guest) -> None:
    dirs = ["/IN", "/IN/A", "/IN/A/B", "/IN/DIR", "/VOL", "/VOL/X", "/"]
    files = {"/IN/A": b"f", "/IN/A/B/F": b"deep", "/VOL/X/Y": b"y",
             "/IN/FILE.TXT": b"text"}
    paths = [
        "/in/a", "/IN/A", "/in/file.txt", "/IN/FILE.TXT", "/in/a/b/f",
        "/in/a/", "/in//a", "/in//a///b//f/", "/in/./a", "/in/a/../a",
        "/in/a/b/../b/f", "/in/a/../../in/a", "/in/a/../../../../..",
        "/", "//", "///", "/in/dir", "/in/dir/", "/in/a/b/f/..",
        "/in/nonexistent", "/in/a/missing", "/no/path",
    ]
    for p in paths:
        vcheck(g, "readlink", ["-f", p], dirs=dirs, fixtures=files)
    # Relative operands use GETPFX prefix (/IN by default).
    rels = ["a", "a/", "a/b/f", "./a", "a/./b/../f", "../in/a",
            "../a", "dir", "file.txt", ".", "..", "./", "../"]
    for p in rels:
        vcheck(g, "readlink", ["-f", p], dirs=dirs, fixtures=files)
    # Custom prefixes and trailing slash stripping in getcwd.
    vcheck(g, "readlink", ["-f", "x/y"], dirs=dirs, fixtures=files,
           prefix=b"/VOL")
    vcheck(g, "readlink", ["-f", "x/y"], dirs=dirs, fixtures=files,
           prefix=b"/VOL/")
    vcheck(g, "readlink", ["-f", "in/a"], dirs=dirs, fixtures=files,
           prefix=b"/")
    vcheck(g, "readlink", ["-f", "a"], dirs=dirs, fixtures=files,
           prefix=b"/IN/")
    vcheck(g, "readlink", ["-f", "/in/a"], dirs=dirs, fixtures=files,
           prefix=b"/OTHER")
    # File stat opens/reads EOF; directory stat uses GFI alone.
    vcheck(g, "readlink", ["-f", "/in/file.txt"], dirs=dirs, fixtures=files)
    vcheck(g, "readlink", ["-f", "/in/dir"], dirs=dirs, fixtures=files)
    vcheck(g, "readlink", ["-f", "/in/a/b/f"], dirs=dirs, fixtures=files)
    # -f before/after -- and duplicate f.
    vcheck(g, "readlink", ["-f", "--", "/in/a"], dirs=dirs, fixtures=files)
    vcheck(g, "readlink", ["-ff", "/in/a"], dirs=dirs, fixtures=files)


@case("readlink_f_missing_and_boundaries", "readlink")
def readlink_f_missing_and_boundaries(g: Guest) -> None:
    # Missing path/stat failures fall back to the ENOSYS diagnostic rc 1.
    for p in ("/in/missing", "/no/file", "/in/a/b/c",
              b"/in/no\nsuch", b"/in/no\rsuch", b"/in/no\x8dsuch",
              b"/in/no\r\nsuch"):
        vcheck(g, "readlink", ["-f", p], dirs=["/IN"], fixtures={"/IN/A": b"x"})
    vcheck(g, "readlink", ["-f", ""], dirs=["/IN"], fixtures={"/IN/A": b"x"})
    # GETPFX failure on relative -f: stat relative without dots can still
    # resolve through the harness prefix, while absolute never needs GETPFX;
    # dot/.. relative paths need GETPFX in maux_mkpath and fail.
    vcheck(g, "readlink", ["-f", "./a"], dirs=["/IN"], fixtures={"/IN/A": b"x"},
           pfx_error=0x45)
    vcheck(g, "readlink", ["-f", "/in/a"], dirs=["/IN"], fixtures={"/IN/A": b"x"},
           pfx_error=0x45)
    # Absolute path length 64 accepted; 65 fails -> unsupported error.
    for n in (63, 64, 65, 66, 80):
        p = b"/" + b"a" * (n - 1)
        vcheck(g, "readlink", ["-f", p], fixtures={norm_guest(p): b"x"})
    # Relative path cap: full[65] check len(full)+len(path)+2 > 65 with
    # prefix "/IN" (len 3): max operand len is 60.
    for n in (58, 59, 60, 61, 62):
        p = b"a" * n
        vcheck(g, "readlink", ["-f", p], dirs=["/IN"],
               fixtures={norm_guest(b"/IN/" + p): b"x"})
    # Longer prefix shrinks the relative cap; absolute is unaffected.
    pref = b"/" + b"P" * 20
    for n in (40, 41, 42, 43):
        p = b"b" * n
        vcheck(g, "readlink", ["-f", p], dirs=[pref],
               fixtures={norm_guest(pref + b"/" + p): b"x"}, prefix=pref)
    # Dots in relative/absolute paths at the 64-char MKPATH cap.
    for p in (b"/in/a/./b/../file.txt", b"a/./b/../file.txt",
              b"../in/a", b"/in//a", b"/in/a/"):
        vcheck(g, "readlink", ["-f", p],
               dirs=["/IN", "/IN/A", "/IN/A/B"],
               fixtures={"/IN/A": b"f", "/IN/A/B/FILE.TXT": b"x"})


@case("stdin_pipe_file_and_text_mode_all_tools", "all")
def stdin_pipe_file_and_text_mode_all_tools(g: Guest) -> None:
    # Tools take paths in argv, never stdin; varied LF/CR/$8D/CRLF/mixed
    # stdin must not change stdout/stderr/rc and must generate no SYS_READ.
    stdins = [b"", b"line\n", b"line\r", b"line\x8d", b"line\r\n",
              b"a\nb\rc\x8dd\r\ne\x00f\n", b"\n\r\x8d\r\n"]
    fixtures = {
        "/IN/A": b"file\nwith\r\r\n\x8d mixed\n",
        "/IN/B": b"\r\n\x8d\n",
    }
    dirs = ["/IN", "/IN/D"]
    calls = [
        ("dirname", ["a/b"]),
        ("basename", ["a/b", "b"]),
        ("realpath", ["-e", "/in/a"]),
        ("readlink", ["-f", "/in/a"]),
        ("readlink", ["/in/a"]),
    ]
    for tool, args in calls:
        for data in stdins:
            vcheck(g, tool, args, dirs=dirs, fixtures=fixtures, stdin=data,
                   log_io=True, no_read=True)
    # Pipe/file stdout & stderr fdstat types do not change output.
    for fds in (["1:2", "2:2"], ["1:3", "2:3"], ["1:0x80", "2:0x80"],
                ["1:1", "2:1"]):
        for tool, args in calls:
            vcheck(g, tool, args, dirs=dirs, fixtures=fixtures,
                   fdstat=fds, log_io=True, no_read=True)
    # File fixtures with binary and line-ending content only affect stat
    # existence, never the printed canonical path or diagnostics.
    for content in (b"", b"\n", b"\r\n", b"\x8d", b"\x00\xff" * 300):
        f = {"/IN/A": content}
        vcheck(g, "realpath", ["-e", "/in/a"], dirs=dirs, fixtures=f)
        vcheck(g, "readlink", ["-f", "/in/a"], dirs=dirs, fixtures=f)
        vcheck(g, "readlink", ["-f", "/in/missing"], dirs=dirs, fixtures=f)


@case("text_encoding_lf_cr_8d_crlf_mixed", "all")
def text_encoding_lf_cr_8d_crlf_mixed(g: Guest) -> None:
    blobs = [
        b"a\nb", b"a\rb", b"a\x8db", b"a\r\nb", b"a\n\rb",
        b"a\r\x8d\nb", b"\n", b"\r", b"\x8d", b"\r\n", b"\n\r\x8d\r\n",
        b"dir/file\nname", b"dir/file\rname", b"dir/file\x8dname",
        b"dir/file\r\nname", b"x\ny/z\rw",
    ]
    for blob in blobs:
        vcheck(g, "dirname", [blob])
        vcheck(g, "basename", [blob])
        vcheck(g, "basename", [b"p/" + blob, blob])
        vcheck(g, "realpath", ["-e", blob], dirs=["/IN"], fixtures={})
        vcheck(g, "realpath", ["-e", b"/" + blob], dirs=["/"])
        vcheck(g, "realpath", [b"../" + blob], dirs=["/IN"])
        vcheck(g, "readlink", [blob])
        vcheck(g, "readlink", ["-f", blob], dirs=["/IN"])
        vcheck(g, "readlink", ["-f", b"/" + blob], dirs=["/"])
    # Suffix containing LF/CR/$8D/CRLF/mixed (high-bit assembly suffix).
    for suf in (b"\n", b"\r", b"\x8d", b"\r\n", b"\n\r\x8d"):
        for base in (b"a/b" + suf, b"a/b" + suf + b"x", b"p/" + suf):
            vcheck(g, "basename", [base, suf])
            vcheck(g, "basename", [base, suf + b"y"])
    # Explicit CR vs $8D vs CRLF argument bytes for every tool, plus
    # readlink C argv bit-7 stripping and text-mode LF/CR -> $8D output.
    for arg in (b"line\nend", b"line\rend", b"line\x8dend",
                b"line\r\nend", b"line\n\r\x8d\r\nend"):
        vcheck(g, "readlink", [arg])
        vcheck(g, "readlink", ["-f", arg], dirs=["/IN"])
        vcheck(g, "realpath", ["-E", arg], dirs=["/IN"])
    # File fixture whose path is referred to with mixed line-ending bytes
    # never matches a normal ASCII fixture path (diagnostic echo pinned).
    vcheck(g, "readlink", ["-f", b"/in/a\nb"], dirs=["/IN"],
           fixtures={"/IN/A": b"x"})
    vcheck(g, "realpath", ["-e", b"/in/a\nb"], dirs=["/IN"],
           fixtures={"/IN/A": b"x"})


# ---------------------------------------------------------------------------
# structural / cardless checks
# ---------------------------------------------------------------------------
def cardless_checks():
    checks: List[Tuple[bool, str, str]] = []

    def ck(cond, name, detail=""):
        checks.append((bool(cond), name, detail))

    script = ROOT / "scripts" / "test-a2-3155-cmd-opt.py"
    harness = ROOT / "os" / "maux" / "direct" / "test" / "cmdsim_a2_3155.c"
    text = script.read_text() if script.is_file() else ""
    htext = harness.read_text() if harness.is_file() else ""
    hh = (ROOT / "scripts" / "test-host-scripts.sh").read_text()
    tt = (ROOT / "scripts" / "test-trunk-ci.sh").read_text()
    ck(harness.is_file(), "cmdsim_a2_3155.c harness tracked")
    ck("cmdsim_a2_3155" in htext, "harness marker cmdsim_a2_3155")
    ck("case 0xC4:" in htext and "case 0xC7:" in htext,
       "harness models MLI GFI and GETPFX")
    ck("--prefix" in htext and "norm_guest_path" in htext,
       "harness prefix and normalized path fixtures")
    ck("system(" not in htext and "popen(" not in htext,
       "harness has no host shell escape")
    for tool in TOOLS:
        ck("/usr/bin/%s" % tool not in text,
           "no host-GNU mock marker /usr/bin/%s" % tool)
        ck(bool(re.search(r"def %s_model\(" % tool, text)),
           "independent %s model" % tool)
    ck("usage: dirname string" in text, "dirname usage literal model")
    ck("usage: basename string [suffix]" in text, "basename usage literal model")
    ck("usage: realpath [-E|-e] file..." in text, "realpath usage literal model")
    ck("usage: readlink [-f] path" in text, "readlink usage literal model")
    ck("len(raw) >= 219" in text and "len(canon) >= 158" in text,
       "realpath raw/canonical boundary model")
    ck("end2 > 95" in text and "len(base) > 95" in text,
       "dirname/basename 96-byte buffer boundary model")
    ck("operation not supported on this filesystem" in text,
       "readlink ENOSYS diagnostic model")
    ck("stdin" in text and "fdstat" in text and "LF/CR" in text,
       "stdin/pipe/file and line-ending cases present")
    ck("test-a2-3155-cmd-opt.py" in hh,
       "suite wired into scripts/test-host-scripts.sh")
    ck("test-a2-3155-cmd-opt.py" in tt and
       "maux-direct-workstation.hdv" in tt,
       "suite wired into scripts/test-trunk-ci.sh --host-only")
    ds = ROOT / "third_party" / "src" / "maux" / "src" / "bin" / "dirname.s"
    bs = ROOT / "third_party" / "src" / "maux" / "src" / "bin" / "basename.s"
    rs = ROOT / "third_party" / "src" / "maux" / "src" / "bin" / "realpath.s"
    rc = ROOT / "apps" / "maux" / "readlink.c"
    stub = ROOT / "sdk" / "maux" / "common" / "stub_readlink.c"
    for p, marker in ((ds, "WBUFSZ      equ   96"),
                      (bs, "BN_SUFLEN"),
                      (rs, "RP_RAWSZ    equ   220"),
                      (rc, "operation not supported on this filesystem"),
                      (stub, "errno = ENOSYS")):
        ck(p.is_file() and marker in p.read_text(),
           "shipped source marker %s" % p.name)
    try:
        compile(text, str(script), "exec")
        ck(True, "script Python syntax clean")
    except Exception as e:
        ck(False, "script Python syntax clean", str(e))
    failures = 0
    for ok, name, detail in checks:
        if ok:
            print("ok   structure %s" % name)
        else:
            failures += 1
            print("FAIL structure %s%s" % (name, (": " + detail) if detail else ""))
    if failures:
        print("A2-3155: FAIL (%d structural failures)" % failures)
        return 1
    print("SUMMARY: %d structural checks passed (cardless; shipped-binary "
          "stage needs the staged card)" % len(checks))
    print("A2-3155: PASS (cardless structural stage, 0 MAME boots; stage "
          "build/disks/maux-direct-workstation.hdv to run the shipped "
          "binary suite)")
    return 0


def main(argv: Optional[Sequence[str]] = None) -> int:
    ap = argparse.ArgumentParser(
        description="A2-3155 shipped 65C02 dirname/basename/realpath/readlink "
                    "option + edge-case HOST suite")
    ap.add_argument("--card", help="workstation card HDV (default "
                    "build/disks/maux-direct-workstation.hdv)")
    ap.add_argument("--bin-dir", help="directory containing shipped "
                    "dirname/basename/realpath/readlink binaries")
    ap.add_argument("--cardless", action="store_true",
                    help="force the tracked structural stage only")
    ap.add_argument("--keep", action="store_true",
                    help="keep temporary harness/fixture work directory")
    args = ap.parse_args(argv)
    if args.cardless:
        return cardless_checks()
    try:
        bins: Optional[Dict[str, Path]] = None
        card: Optional[Path] = None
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
                return cardless_checks()
        work = Path(tempfile.mkdtemp(prefix="a2-3155-"))
        try:
            if bins is None:
                assert card is not None
                print("binaries: card %s" % card)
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
                    print("PASS %-45s [%-8s] %3d runs" %
                          (name, tool, g.runs - before))
                except Failure as e:
                    failures.append((name, str(e)))
                    print("FAIL %-45s [%-8s] %3d runs" %
                          (name, tool, g.runs - before))
                    print("     %s" % str(e).replace("\n", "\n     "))
                except Exception as e:
                    failures.append((name, "%s: %s" % (type(e).__name__, e)))
                    print("FAIL %-45s [%-8s] %3d runs" %
                          (name, tool, g.runs - before))
                    import traceback
                    traceback.print_exc()
            if failures:
                print("SUMMARY: %d cases, %d guest runs, %d failed, "
                      "0 MAME boots" % (len(CASES), g.runs, len(failures)))
                print("A2-3155: FAIL (%d failed cases)" % len(failures))
                return 1
            print("SUMMARY: %d cases, %d shipped-binary guest runs, "
                  "0 failed, 0 MAME boots" % (len(CASES), g.runs))
            print("A2-3155: PASS (%d cases, %d guest runs, 0 MAME boots)" %
                  (len(CASES), g.runs))
            return 0
        finally:
            if args.keep:
                print("work dir kept: %s" % work)
            else:
                shutil.rmtree(work, ignore_errors=True)
    except SetupError as e:
        print("A2-3155: SETUP ERROR: %s" % e, file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
