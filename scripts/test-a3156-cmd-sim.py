#!/usr/bin/env python3
"""A2-3156: shipped /bin/{sleep,true,false} option/edge coverage.

Runs the actual 65C02 binaries shipped on maux-direct-workstation.hdv in the
standalone direct-boot 6502 simulator (vrEmu6502 + os/maux/a2boot/test/sim.c),
through the real Wozix kernel, msh shell and console.  Expected results come
from a small independent model of the shipped assembly contracts and the
upstream maux documentation, never from host GNU tools.

Coverage:
  * card inventory: /bin/sleep, /bin/true and /bin/false are present,
    executable and byte-identical to this checkout's patched maux build;
    /bin/yes is absent (no shipped 65C02 yes on this card).
  * /bin/true and /bin/false: bare invocation, ignored options/operands/`--`/
    `-`/empty/long arguments, raw stdin from files and pipes with LF, CR,
    Apple-$8D, CRLF, mixed bytes, empty, 511-byte unterminated and 1280-byte
    payloads, and file operands.  msh has builtin true/false, so every case
    invokes the absolute /bin/true or /bin/false path to run the shipped ELF
    and verify its own exit status and empty stdout/stderr.
  * /bin/sleep: exactly one decimal operand; leading zeros; empty/non-digit/
    sign/space/decimal/slash/extra-operand/option/`--` handling; MAXSECS
    boundary (9999 accepted and blocks, killed by guest timeout -> 124;
    10000/65535/99999/20-digit/zero-padded overflow rejected -> 1);
    16-bit wraparound regression cases (65536 wrapped to 0, 70000 to
    4464, 75535 to 9999 before the A2-3156 parser guard); sleep 0 cooldown
    and sleep 1 real wait checked with the guest /bin/time report; stdin
    files and pipes with all line-ending payload encodings.
  * maux text wire integrity in every captured stdout/stderr file, unchanged
    card binaries and payload bytes, and a clean run-card fsck.

Missing card, a2minix, simulator, provenance target or prerequisites FAIL;
this script never reports SKIP.  It boots only the deterministic sim and
never uses MAME, Docker, hardware, or host GNU coreutils as an oracle.
"""

import dataclasses
import hashlib
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path
from typing import Callable, Dict, List, Optional, Tuple

ROOT = Path(__file__).resolve().parent.parent
CARD = Path(os.environ.get(
    "A2_3156_HDV", str(ROOT / "build" / "disks" / "maux-direct-workstation.hdv")))
A2MINIX = Path(os.environ.get(
    "A2_MINIX", str(ROOT / "build" / "tools" / "a2minix")))
RUNROOT = "/root/a3156"
PAYDIR = RUNROOT + "/p"
TOOLS = ("sleep", "true", "false")
HELPERS = ("cat", "time", "timeout", "sh", "sync")
ABSENT_TOOLS = ("yes",)
USAGE = b"usage: sleep SECONDS\n"
TAG = "A3156"

# Raw stdin/pipe/file payloads: every requested text line-ending encoding,
# empty input, an unterminated truncation boundary and a >1 KiB payload.
PAYLOADS: Dict[str, bytes] = {
    "lf": b"A2-3156 lf line one\nlf line two\n",
    "cr": b"A2-3156 cr line one\rcr line two\r",
    "8d": b"A2-3156 8d line one\x8d8d line two\x8d",
    "crlf": b"A2-3156 crlf line one\r\ncrlf line two\r\n",
    "mixed": (b"mixed: lf\ncr\r8d\x8dcrlf\r\n"
              b"raw\x00\xff\x1a tail without newline"),
    "empty": b"",
    "trunc": b"T" * 511,
    "big": b"".join(b"line%05d\n" % i for i in range(128)),
}

TIME_POSIX_RE = re.compile(
    r"real ([0-9]+\.[0-9]{2})\n"
    r"user ([0-9]+\.[0-9]{2})\n"
    r"sys ([0-9]+\.[0-9]{2})\n")
TIME_REPORTS: Dict[str, Tuple[float, float, float]] = {}


def fail(msg):
    print("A2-3156: FAIL: %s" % msg)
    sys.exit(1)


# --------------------------------------------------------------------------
# maux text wire format (newline is $8D, every text byte has bit 7 set)
# --------------------------------------------------------------------------

def guest_norm(raw):
    """Guest maux text bytes -> plain ASCII with LF line endings."""
    out = bytearray()
    for b in raw:
        c = b & 0x7F
        out.append(0x0A if b == 0x8D or c in (0x0A, 0x0D) else c)
    return bytes(out)


def guest_encode(norm):
    """Plain ASCII expected text -> raw guest maux text bytes."""
    out = bytearray()
    for b in norm:
        if b > 0x7F:
            fail("internal: non-ASCII byte %#x in model text" % b)
        out.append(0x8D if b == 0x0A else (b | 0x80))
    return bytes(out)


def run_cmd(argv, timeout=60, allow_fail=False, cwd=None, env=None):
    p = subprocess.run([str(a) for a in argv], stdout=subprocess.PIPE,
                       stderr=subprocess.PIPE, timeout=timeout,
                       cwd=(str(cwd) if cwd is not None else None), env=env)
    if p.returncode != 0 and not allow_fail:
        raise RuntimeError("command failed rc=%d: %s\nstdout: %r\nstderr: %r" % (
            p.returncode, " ".join(str(a) for a in argv),
            p.stdout[:300], p.stderr[:300]))
    return p


def build_env():
    env = os.environ.copy()
    env.setdefault("PYTHONDONTWRITEBYTECODE", "1")
    env.setdefault("GOFLAGS", "-buildvcs=false")
    env.setdefault("GOCACHE", str(ROOT / "build" / "gocache"))
    env.setdefault("GOPATH", str(ROOT / "build" / "gopath"))
    return env


def ensure_a2minix():
    if A2MINIX.is_file() and os.access(str(A2MINIX), os.X_OK):
        return A2MINIX
    exe = ROOT / "build" / "tools" / "a2minix"
    if not os.access(str(exe), os.X_OK):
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
    return "'" + s.replace("'", "'\"'\"'") + "'"


# --------------------------------------------------------------------------
# Independent shipped-command model
# --------------------------------------------------------------------------

def sleep_parse(operand: str) -> Optional[int]:
    """Model sleep.s PARSESECS: decimal digits only, value <= 9999."""
    if operand == "":
        return None
    if any(c < "0" or c > "9" for c in operand):
        return None
    value = 0
    for c in operand:
        value = value * 10 + (ord(c) - ord("0"))
        if value > 9999:
            return None
    return value


def sleep_model(args: List[str]) -> Tuple[int, bytes, bytes]:
    """Model the shipped sleep contract on a tick-equipped card."""
    if len(args) != 1 or sleep_parse(args[0]) is None:
        return 1, b"", USAGE
    return 0, b"", b""


def bool_model(name: str, args: List[str]) -> Tuple[int, bytes, bytes]:
    """Model true.s/false.s: argv is ignored completely, no output."""
    return (0 if name == "true" else 1), b"", b""


def parse_time_posix(text: bytes) -> Optional[Tuple[float, float, float]]:
    m = TIME_POSIX_RE.fullmatch(text.decode("latin-1"))
    if not m:
        return None
    return tuple(float(x) for x in m.groups())


def time_validator(cid: str, min_real: float, max_real: float):
    def validate(text: bytes) -> List[str]:
        vals = parse_time_posix(text)
        if vals is None:
            return ["not a POSIX time report: %r" % (text[:160],)]
        real, user, sys_t = vals
        TIME_REPORTS[cid] = vals
        errs = []
        if not (min_real <= real <= max_real):
            errs.append("real %.2f outside [%.2f, %.2f]" % (
                real, min_real, max_real))
        if user < 0 or sys_t < 0:
            errs.append("negative user/sys time")
        return errs
    return validate


def self_check_models():
    assert sleep_parse("0") == 0
    assert sleep_parse("0000") == 0
    assert sleep_parse("0" * 40) == 0
    assert sleep_parse("9999") == 9999
    for bad in ("", "x", "0x", "-1", "-0", "+0", " 0", "0 ", "1.0",
                "1/2", "10000", "65535", "65536", "65537", "655360",
                "70000", "75535", "99999", "99990",
                "18446744073709551616", "00010000", "0" * 40 + "10000"):
        assert sleep_parse(bad) is None, bad
    assert sleep_model([]) == (1, b"", USAGE)
    assert sleep_model(["0", "0"]) == (1, b"", USAGE)
    assert sleep_model(["x"]) == (1, b"", USAGE)
    assert sleep_model(["10000"]) == (1, b"", USAGE)
    assert sleep_model(["0"]) == (0, b"", b"")
    for args in ([], ["-h"], ["--help"], ["-x", "foo"], [""]):
        assert bool_model("true", args) == (0, b"", b"")
        assert bool_model("false", args) == (1, b"", b"")
    assert parse_time_posix(b"real 1.00\nuser 0.00\nsys 0.00\n") == (
        1.0, 0.0, 0.0)
    assert parse_time_posix(b"real 0.46\nuser 0.03\nsys 0.00\n") == (
        0.46, 0.03, 0.0)
    assert parse_time_posix(b"real 1.00\nuser 0.00\nsys 0.00") is None
    assert parse_time_posix(b"real 1.0\nuser 0.00\nsys 0.00\n") is None
    raw = guest_encode(b"usage: sleep SECONDS\n")
    assert all(b >= 0x80 for b in raw) and 0x8D in raw
    assert guest_norm(raw) == b"usage: sleep SECONDS\n"
    raw2 = guest_encode(b"a\tb\n%\n")
    assert guest_norm(raw2) == b"a\tb\n%\n"


# --------------------------------------------------------------------------
# Case table
# --------------------------------------------------------------------------

@dataclasses.dataclass
class Case:
    cid: str
    tool: str
    cmd: str
    rc: int
    note: str
    out: bytes = b""
    err: bytes = b""
    err_validator: Optional[Callable[[bytes], List[str]]] = None


CASES: List[Case] = []

_TRUE = "/bin/true"
_FALSE = "/bin/false"
_SLEEP = "/bin/sleep"
_CAT = "/bin/cat"
_TIME = "/bin/time"
_TIMEOUT = "/bin/timeout"


def add(cid, tool, cmd, rc, note, err=b"", out=b"", err_validator=None):
    CASES.append(Case(cid, tool, cmd, rc, note, out, err, err_validator))


def payload_path(name):
    return PAYDIR + "/" + name


def build_cases():
    # ===== /bin/true =====
    add("t_bare", "true", _TRUE, 0, "true exits 0 with no output")
    add("t_h", "true", _TRUE + " -h", 0, "true ignores -h")
    add("t_help", "true", _TRUE + " --help", 0, "true ignores --help")
    add("t_x", "true", _TRUE + " -x", 0, "true ignores illegal-looking -x")
    add("t_ddash", "true", _TRUE + " --", 0, "true ignores --")
    add("t_dash", "true", _TRUE + " -", 0, "true ignores bare -")
    add("t_operands", "true",
        _TRUE + " 0 1 2 x --help -h", 0, "true ignores all operands")
    add("t_empty", "true", _TRUE + " ''", 0, "true ignores empty argument")
    add("t_long", "true", _TRUE + " " + sh_quote("A" * 120), 0,
        "true ignores 120-byte argument")
    add("t_fileop", "true", _TRUE + " " + payload_path("mixed"), 0,
        "true treats file operand as ignored argv")
    for name in PAYLOADS:
        add("t_red_" + name, "true",
            "%s < %s" % (_TRUE, payload_path(name)), 0,
            "true ignores stdin redirect %s" % name)
    for name in ("lf", "8d", "crlf", "mixed", "trunc", "big"):
        add("t_pipe_" + name, "true",
            "%s %s | %s" % (_CAT, payload_path(name), _TRUE), 0,
            "true ignores piped %s stdin" % name)

    # ===== /bin/false =====
    add("f_bare", "false", _FALSE, 1, "false exits 1 with no output")
    add("f_h", "false", _FALSE + " -h", 1, "false ignores -h")
    add("f_help", "false", _FALSE + " --help", 1, "false ignores --help")
    add("f_x", "false", _FALSE + " -x", 1, "false ignores illegal-looking -x")
    add("f_ddash", "false", _FALSE + " --", 1, "false ignores --")
    add("f_dash", "false", _FALSE + " -", 1, "false ignores bare -")
    add("f_operands", "false",
        _FALSE + " 0 1 2 x --help -h", 1, "false ignores all operands")
    add("f_empty", "false", _FALSE + " ''", 1, "false ignores empty argument")
    add("f_long", "false", _FALSE + " " + sh_quote("A" * 120), 1,
        "false ignores 120-byte argument")
    add("f_fileop", "false", _FALSE + " " + payload_path("mixed"), 1,
        "false treats file operand as ignored argv")
    for name in PAYLOADS:
        add("f_red_" + name, "false",
            "%s < %s" % (_FALSE, payload_path(name)), 1,
            "false ignores stdin redirect %s" % name)
    for name in ("lf", "8d", "crlf", "mixed", "trunc", "big"):
        add("f_pipe_" + name, "false",
            "%s %s | %s" % (_CAT, payload_path(name), _FALSE), 1,
            "false ignores piped %s stdin" % name)

    # ===== /bin/sleep: usage / rejected operands =====
    add("s_none", "sleep", _SLEEP, 1, "sleep without operand -> usage",
        err=USAGE)
    add("s_two", "sleep", _SLEEP + " 0 0", 1, "sleep rejects two operands",
        err=USAGE)
    add("s_three", "sleep", _SLEEP + " 1 2 3", 1,
        "sleep rejects three operands", err=USAGE)
    add("s_alpha", "sleep", _SLEEP + " x", 1, "sleep rejects non-digit",
        err=USAGE)
    add("s_alpha2", "sleep", _SLEEP + " 0x", 1,
        "sleep rejects trailing non-digit", err=USAGE)
    add("s_neg", "sleep", _SLEEP + " -1", 1, "sleep rejects negative",
        err=USAGE)
    add("s_neg0", "sleep", _SLEEP + " -0", 1, "sleep rejects -0",
        err=USAGE)
    add("s_plus", "sleep", _SLEEP + " +0", 1, "sleep rejects +0",
        err=USAGE)
    add("s_lead_space", "sleep", _SLEEP + " " + sh_quote(" 0"), 1,
        "sleep rejects leading space", err=USAGE)
    add("s_trail_space", "sleep", _SLEEP + " " + sh_quote("0 "), 1,
        "sleep rejects trailing space", err=USAGE)
    add("s_dot", "sleep", _SLEEP + " 1.0", 1, "sleep rejects decimal point",
        err=USAGE)
    add("s_empty", "sleep", _SLEEP + " ''", 1, "sleep rejects empty operand",
        err=USAGE)
    add("s_h", "sleep", _SLEEP + " -h", 1, "sleep rejects -h", err=USAGE)
    add("s_help", "sleep", _SLEEP + " --help", 1, "sleep rejects --help",
        err=USAGE)
    add("s_x", "sleep", _SLEEP + " -x", 1, "sleep rejects -x", err=USAGE)
    add("s_ddash", "sleep", _SLEEP + " --", 1, "sleep rejects --",
        err=USAGE)
    add("s_ddash_0", "sleep", _SLEEP + " -- 0", 1,
        "sleep has no -- option terminator", err=USAGE)
    add("s_dash", "sleep", _SLEEP + " -", 1, "sleep rejects bare -",
        err=USAGE)
    add("s_slash", "sleep", _SLEEP + " 1/2", 1, "sleep rejects slash",
        err=USAGE)
    add("s_over_10000", "sleep", _SLEEP + " 10000", 1,
        "sleep rejects just above MAXSECS 9999", err=USAGE)
    add("s_over_99999", "sleep", _SLEEP + " 99999", 1,
        "sleep rejects 99999 rather than wrapping", err=USAGE)
    add("s_over_65535", "sleep", _SLEEP + " 65535", 1,
        "sleep rejects 65535", err=USAGE)
    add("s_over_65536", "sleep", _SLEEP + " 65536", 1,
        "sleep rejects 16-bit wrap 65536->0 (A2-3156)", err=USAGE)
    add("s_wrap_655360", "sleep", _SLEEP + " 655360", 1,
        "sleep rejects multi-zero wrap 655360->0 (A2-3156)", err=USAGE)
    add("s_wrap_65537", "sleep",
        "%s 1 %s 65537" % (_TIMEOUT, _SLEEP), 1,
        "sleep rejects 16-bit wrap 65537->7 (bounded by guest timeout)",
        err=USAGE)
    add("s_wrap_70000", "sleep",
        "%s 1 %s 70000" % (_TIMEOUT, _SLEEP), 1,
        "sleep rejects multiply wrap 70000->4464 (bounded by timeout)",
        err=USAGE)
    add("s_wrap_75535", "sleep",
        "%s 1 %s 75535" % (_TIMEOUT, _SLEEP), 1,
        "sleep rejects 16-bit wrap 75535->9999 (bounded by timeout)",
        err=USAGE)
    add("s_over_20digit", "sleep", _SLEEP + " 18446744073709551616", 1,
        "sleep rejects 20-digit overflow", err=USAGE)
    add("s_over_leading", "sleep", _SLEEP + " 00010000", 1,
        "sleep rejects zero-padded 10000", err=USAGE)
    add("s_over_longzeros", "sleep",
        _SLEEP + " " + "0" * 40 + "10000", 1,
        "sleep rejects long zero-padded 10000", err=USAGE)
    add("s_fileop", "sleep", _SLEEP + " " + payload_path("lf"), 1,
        "sleep treats file name operand as invalid seconds", err=USAGE)

    # ===== /bin/sleep: accepted operands and input boundaries =====
    add("s_zero", "sleep", _SLEEP + " 0", 0, "sleep 0 returns promptly")
    add("s_zero_lead", "sleep", _SLEEP + " 0000", 0,
        "sleep accepts leading zeros")
    add("s_zero_long", "sleep", _SLEEP + " " + "0" * 40, 0,
        "sleep accepts 40 leading zero digits")
    for name in PAYLOADS:
        add("s_red_" + name, "sleep",
            "%s 0 < %s" % (_SLEEP, payload_path(name)), 0,
            "sleep 0 ignores stdin redirect %s" % name)
    for name in ("lf", "8d", "crlf", "mixed", "trunc", "big"):
        add("s_pipe_" + name, "sleep",
            "%s %s | %s 0" % (_CAT, payload_path(name), _SLEEP), 0,
            "sleep 0 ignores piped %s stdin" % name)
    add("s_time_0", "sleep",
        "%s -p %s 0" % (_TIME, _SLEEP), 0,
        "guest time reports sleep 0 promptly",
        err_validator=time_validator("s_time_0", 0.0, 2.0))
    add("s_time_1", "sleep",
        "%s -p %s 1" % (_TIME, _SLEEP), 0,
        "guest time proves sleep 1 really waits",
        err_validator=time_validator("s_time_1", 0.80, 5.0))
    add("s_max_timeout", "sleep",
        "%s 1 %s 9999" % (_TIMEOUT, _SLEEP), 124,
        "MAXSECS 9999 is accepted and blocks until timeout kills it")


# --------------------------------------------------------------------------
# Script generation and verification
# --------------------------------------------------------------------------

def script_for_chunk(chunk, idx):
    lines = ["L=%s/l%d" % (RUNROOT, idx),
             "O=%s/o%d" % (RUNROOT, idx),
             "true > $L", "true > $O"]
    for c in chunk:
        w = ["echo %sX:%s >> $O" % (TAG, c.cid),
             "echo %sX:%s >> $L" % (TAG, c.cid),
             "%s >> $O 2>> $L" % c.cmd,
             "echo %sR:%s=$? >> $L" % (TAG, c.cid),
             "echo %sY:%s >> $O" % (TAG, c.cid)]
        for line in w:
            if len(line) > 250:
                fail("case %s wrapper line is %d chars (>250): %r" % (
                    c.cid, len(line), line))
        lines.extend(w)
    lines.append("sync")
    data = ("\n".join(lines) + "\n").encode()
    if len(data) > 2150:
        fail("chunk %d script too large (%d B) for msh" % (idx, len(data)))
    return data


def chunk_cases(cases):
    chunks = []
    cur = []
    cur_len = 0
    overhead = len("\n".join(
        ["L=%s/l00" % RUNROOT, "O=%s/o00" % RUNROOT,
         "true > $L", "true > $O", "sync"])) + 6
    for c in cases:
        wlen = sum(len(x) + 1 for x in (
            "echo %sX:%s >> $O" % (TAG, c.cid),
            "echo %sX:%s >> $L" % (TAG, c.cid),
            "%s >> $O 2>> $L" % c.cmd,
            "echo %sR:%s=$? >> $L" % (TAG, c.cid),
            "echo %sY:%s >> $O" % (TAG, c.cid)))
        if cur and cur_len + wlen + overhead > 1900:
            chunks.append(cur)
            cur = []
            cur_len = 0
        cur.append(c)
        cur_len += wlen
    if cur:
        chunks.append(cur)
    return chunks


def check_card_tools(a2m, card):
    listing = run_cmd([a2m, "ls", card, "/bin"]).stdout.decode(
        "latin-1").split()
    for t in TOOLS + HELPERS:
        if t not in listing:
            fail("/bin/%s missing from card /bin" % t)
    for t in ABSENT_TOOLS:
        if t in listing:
            fail("/bin/%s is present but the task says verify shipped "
                 "inventory: yes has no workstation-card binary" % t)
    st = run_cmd([a2m, "stat", card, "/bin/yes"], allow_fail=True)
    if st.returncode == 0:
        fail("a2minix stat card /bin/yes unexpectedly succeeded")
    print("  card /bin/yes absent (no shipped 65C02 yes on this card)")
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
        exp = ROOT / "third_party" / "src" / "maux-patched" / "build" / (
            t + ".bin")
        if not exp.is_file():
            fail("local provenance target missing for %s: %s" % (t, exp))
        if exp.read_bytes() != data:
            fail("provenance drift: card %s differs from %s" % (p, exp))
        bins[t] = data
        print("  card /bin/%-6s %5d B sha256=%s (matches local patched "
              "target)" % (t, len(data), hashlib.sha256(data).hexdigest()[:16]))
    for h in HELPERS:
        st = run_cmd([a2m, "stat", card, "/bin/" + h]).stdout.decode()
        m = re.search(r"mode:\s*([0-7]+)", st)
        if not m or not (int(m.group(1), 8) & 0o111):
            fail("card helper /bin/%s is not executable: %r" % (h, st))
    return bins


def compile_sim(tmp):
    vr = Path(os.environ.get(
        "A2_VRCPU",
        "~/wozix/tools/vendor/vrEmu6502/src"))
    if not (vr / "vrEmu6502.c").exists():
        fail("vrEmu6502 source not found at %s (set A2_VRCPU)" % vr)
    sim = tmp / "sim"
    run_cmd(["gcc", "-std=gnu99", "-O2", "-DVR_EMU_6502_STATIC",
             "-I", vr, "-o", sim,
             ROOT / "os" / "maux" / "a2boot" / "test" / "sim.c",
             vr / "vrEmu6502.c"], timeout=120)
    mos = (ROOT / "toolchains" / ".install" / "llvm-mos-repaired" / "bin" /
           "mos-common-clang")
    if not os.access(str(mos), os.X_OK):
        fail("missing pinned llvm-mos compiler: %s" % mos)
    sp = tmp / "sp.bin"
    run_cmd([mos, "-mcpu=mos65c02", "-nostdlib", "-T",
             ROOT / "os" / "maux" / "direct" / "test" / "sp.ld",
             "-o", sp, ROOT / "os" / "maux" / "direct" / "test" / "sp.S"],
            timeout=120)
    return sim, sp


def run_guest(a2m, card, sim, sp, tmp, chunks):
    if RUNROOT in run_cmd([a2m, "ls", card, "/root"]).stdout.decode(
            "latin-1").split():
        fail("card already contains %s; use a fresh card" % RUNROOT)
    run_card = tmp / "run.hdv"
    shutil.copyfile(str(card), str(run_card))
    run_cmd([a2m, "mkdir", run_card, RUNROOT, "--mode", "0755"])
    run_cmd([a2m, "mkdir", run_card, PAYDIR, "--mode", "0755"])
    payload_tmp = tmp / "payload"
    payload_tmp.mkdir()
    for name, data in PAYLOADS.items():
        src = payload_tmp / (name + ".bin")
        src.write_bytes(data)
        run_cmd([a2m, "put", run_card, src,
                 "%s/%s" % (PAYDIR, name), "--mode", "0644"])
    script_paths = []
    for ci, ch in enumerate(chunks):
        src = tmp / ("c%d.msh" % ci)
        src.write_bytes(script_for_chunk(ch, ci))
        dst = "%s/c%d.msh" % (RUNROOT, ci)
        run_cmd([a2m, "put", run_card, src, dst, "--mode", "0755"])
        script_paths.append(dst)
    master = tmp / "master.msh"
    master_bytes = ("\n".join("msh %s" % p for p in script_paths) +
                    "\nsync\n").encode()
    if len(master_bytes) >= 2800:
        fail("master script too long: %d B" % len(master_bytes))
    master.write_bytes(master_bytes)
    run_cmd([a2m, "put", run_card, master,
             "%s/master.msh" % RUNROOT, "--mode", "0755"])
    boot = tmp / "boot.bin"
    boot.write_bytes(card.read_bytes()[:512])
    saved = tmp / "after.hdv"
    argv = [
        sim, boot, sp, run_card,
        "--mockingboard",
        "--settle", "12000000", "--max", "3000000000",
        "--save", saved,
        "--on", "a2e0$",
        'msh %s/master.msh; echo A""3156DONE\\r' % RUNROOT,
        "--until", "A3156DONE",
    ]
    r = run_cmd(argv, timeout=300)
    if b"A3156DONE" not in r.stdout:
        fail("sim did not reach A3156DONE; tail=%r" % (r.stdout[-400:],))
    os.replace(str(saved), str(run_card))
    return run_card


def verify_chunks(a2m, run_card, chunks):
    fails = 0
    ran = 0
    for ci, chunk in enumerate(chunks):
        raw_out = run_cmd([a2m, "cat", run_card,
                           "%s/o%d" % (RUNROOT, ci)]).stdout
        raw_log = run_cmd([a2m, "cat", run_card,
                           "%s/l%d" % (RUNROOT, ci)]).stdout
        # All maux text output is high-bit ASCII with $8D newlines; raw LF/CR
        # or low-bit bytes mean a tool bypassed maux stdio or corrupted text.
        for label, raw in (("stdout", raw_out), ("log", raw_log)):
            if b"\n" in raw or b"\r" in raw:
                fails += 1
                print("FAIL [sim] %s chunk %d has raw CR/LF: %r" % (
                    label, ci, raw[:120]))
            low = [b for b in raw if b < 0x80]
            if low:
                fails += 1
                print("FAIL [sim] %s chunk %d has %d low-bit bytes "
                      "(not maux text): %r" % (
                          label, ci, len(low), raw[:120]))
        out = guest_norm(raw_out)
        log = guest_norm(raw_log)
        pos_o = 0
        pos_l = 0
        for c in chunk:
            ran += 1
            hdr = ("%sX:%s\n" % (TAG, c.cid)).encode()
            if not out.startswith(hdr, pos_o):
                fails += 1
                print("FAIL [sim] %s missing stdout header at %d: %r" % (
                    c.cid, pos_o, out[pos_o:pos_o + 120]))
                break
            pos_o += len(hdr)
            tail = ("%sY:%s\n" % (TAG, c.cid)).encode()
            end_o = out.find(tail, pos_o)
            if end_o < 0:
                fails += 1
                print("FAIL [sim] %s missing stdout trailer" % c.cid)
                break
            got_out = out[pos_o:end_o]
            pos_o = end_o + len(tail)
            if not log.startswith(hdr, pos_l):
                fails += 1
                print("FAIL [sim] %s missing log header at %d: %r" % (
                    c.cid, pos_l, log[pos_l:pos_l + 120]))
                break
            pos_l += len(hdr)
            rmk = ("%sR:%s=" % (TAG, c.cid)).encode()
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
            pos_l = eol + 1
            ok = True
            if got_rc_s != str(c.rc).encode():
                ok = False
                fails += 1
                print("FAIL [sim] %s %s rc got %r want %d (%s)" % (
                    c.tool, c.cid, got_rc_s, c.rc, c.note))
            if got_out != c.out:
                ok = False
                fails += 1
                print("FAIL [sim] %s %s stdout mismatch (%d B != %d B): "
                      "got %r want %r (%s)" % (
                          c.tool, c.cid, len(got_out), len(c.out),
                          got_out[:160], c.out[:160], c.note))
            if c.err_validator is not None:
                verrs = c.err_validator(got_err)
                if verrs:
                    ok = False
                    fails += len(verrs)
                    print("FAIL [sim] %s %s dynamic stderr check (%s):" % (
                        c.tool, c.cid, c.note))
                    for msg in verrs[:8]:
                        print("  %s" % msg)
                    print("  got  %r" % (got_err[:300],))
            elif got_err != c.err:
                ok = False
                fails += 1
                print("FAIL [sim] %s %s stderr mismatch (%d B != %d B): "
                      "got %r want %r (%s)" % (
                          c.tool, c.cid, len(got_err), len(c.err),
                          got_err[:160], c.err[:160], c.note))
            if ok:
                shown = ("time-report" if c.err_validator is not None
                         else "%dB" % len(got_err))
                print("ok   [sim] %-5s %-20s rc=%-3d err=%-11s %s" % (
                    c.tool, c.cid, c.rc, shown, c.note))
        if pos_o != len(out):
            fails += 1
            print("FAIL [sim] chunk %d trailing stdout at %d: %r" % (
                ci, pos_o, out[pos_o:pos_o + 120]))
        if pos_l != len(log):
            fails += 1
            print("FAIL [sim] chunk %d trailing log at %d: %r" % (
                ci, pos_l, log[pos_l:pos_l + 120]))
        print("  chunk %d: %d cases, stdout %d B, log %d B" % (
            ci, len(chunk), len(raw_out), len(raw_log)))
    return fails, ran


def verify_artifacts(a2m, run_card):
    fails = 0
    for name, want in PAYLOADS.items():
        got = run_cmd([a2m, "cat", run_card,
                       "%s/%s" % (PAYDIR, name)]).stdout
        if got != want:
            fails += 1
            print("FAIL [art] payload %s raw bytes changed: got %d B "
                  "want %d B" % (name, len(got), len(want)))
        else:
            print("ok   [art] payload %-5s %4d B preserved exact bytes" % (
                name, len(want)))
    return fails


def main():
    if not CARD.is_file() or CARD.stat().st_size == 0:
        fail("workstation card missing/empty: %s "
             "(build scripts/build-direct-workstation-image.sh)" % CARD)
    card_sha = hashlib.sha256(CARD.read_bytes()).hexdigest()
    a2m = ensure_a2minix()
    print("A2-3156 card: %s sha256=%s" % (CARD, card_sha))
    print("A2-3156 binaries:")
    bins = check_card_tools(a2m, CARD)
    if len(bins) != len(TOOLS):
        fail("not all shipped tools extracted")
    self_check_models()
    print("A2-3156 model self-check PASS")
    build_cases()
    counts: Dict[str, int] = {}
    for c in CASES:
        counts[c.tool] = counts.get(c.tool, 0) + 1
    chunks = chunk_cases(CASES)
    tmp_base = ROOT / "build" / "tmp"
    tmp_base.mkdir(parents=True, exist_ok=True)
    tmp = Path(tempfile.mkdtemp(prefix="a2-3156-", dir=str(tmp_base)))
    try:
        sim, sp = compile_sim(tmp)
        print("A2-3156 matrix: %d cases in %d msh chunks: %s" % (
            len(CASES), len(chunks),
            " ".join("%s=%d" % (t, counts.get(t, 0)) for t in TOOLS)))
        run_card = run_guest(a2m, CARD, sim, sp, tmp, chunks)
        total_fails, total_ran = verify_chunks(a2m, run_card, chunks)
        total_fails += verify_artifacts(a2m, run_card)
        if "s_time_0" in TIME_REPORTS and "s_time_1" in TIME_REPORTS:
            delta = TIME_REPORTS["s_time_1"][0] - TIME_REPORTS["s_time_0"][0]
            if delta < 0.40:
                total_fails += 1
                print("FAIL [sim] time delta sleep1-sleep0 = %.2f s (<0.40)" %
                      delta)
            else:
                print("ok   [sim] guest time delta sleep1-sleep0 = %.2f s "
                      "(sleep 0 %.2f s, sleep 1 %.2f s)" % (
                          delta, TIME_REPORTS["s_time_0"][0],
                          TIME_REPORTS["s_time_1"][0]))
        else:
            total_fails += 1
            print("FAIL [sim] missing sleep timing report(s)")
        for t in TOOLS:
            got = run_cmd([a2m, "cat", run_card, "/bin/" + t]).stdout
            if got != bins[t]:
                total_fails += 1
                print("FAIL [sim] run card /bin/%s changed during suite" % t)
        fsck = run_cmd([a2m, "fsck", run_card], allow_fail=True)
        if fsck.returncode != 0 or b"clean" not in fsck.stdout:
            total_fails += 1
            print("FAIL [sim] run card fsck rc=%d out=%r" % (
                fsck.returncode, fsck.stdout[:200]))
        after_sha = hashlib.sha256(CARD.read_bytes()).hexdigest()
        if after_sha != card_sha:
            total_fails += 1
            print("FAIL [sim] source card was modified")
        if total_fails:
            print("A2-3156: FAIL (%d checks, %d cases on card)" % (
                total_fails, total_ran))
            return 1
        print("A2-3156: PASS (%d cases/1 boot; shipped /bin/{sleep,true,false} "
              "on %s; /bin/yes absent) (%s)" % (
                  total_ran, CARD,
                  " ".join("%s=%d" % (t, counts.get(t, 0)) for t in TOOLS)))
        return 0
    finally:
        shutil.rmtree(str(tmp), ignore_errors=True)


if __name__ == "__main__":
    try:
        sys.exit(main())
    except Exception as exc:
        print("A2-3156: FAIL: %s" % exc)
        if os.environ.get("A2_3156_DEBUG"):
            raise
        sys.exit(1)
