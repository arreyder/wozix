#!/usr/bin/env python3
"""A2-3203: deterministic shipped-binary option/IO coverage for the 65C02
/bin/{nice,nohup,time,timeout} tools on maux-direct-workstation.hdv.

Two stages:
  * shipped-binary stage (card present, or --card): boot the card in the
    standalone 6502 simulator (os/maux/a2boot/test/sim.c, vrEmu6502), extract
    the four actual shipped binaries with build/tools/a2minix and print their
    size + SHA-256 provenance (informational only; no exact size/hash pins),
    then drive them through msh script chunks. Expectations come from
    independent Python models of the shipped command contracts plus literal
    error pins; no host GNU command is used as an oracle.
  * cardless structural stage (--cardless, or no card in this checkout):
    validate the tracked hooks, source syntax, independent model vectors,
    matrix construction and known-defect annotations without a card, a2minix
    or simulator build.

Known guest defects observed by this suite are pinned to one exact observed
status/byte stream and marked KNOWN DEFECT with a lab tracking reference:
A2-775 (nice>=12 1-tick-quantum parent STATUS_TRAP $85 -> msh rc 128),
A2-3285 (nice VFS spawn errno 2 -> EUNKNOWN 85 / rc 126 instead of 127), and
A2-3285 (nohup NOHUP.OUT-directory path does not fall back to $HOME).

Coverage:
  * nice: bare/print, -n/-nN/-N/--N/-- options, last-option precedence,
    clamp -20..+19 (including huge-number parser caps), help/usage/bad-option
    precedence, exit-code forwarding, spawn errors, raw stdin/pipe payloads.
  * nohup: no option parsing, argv forwarding, env preservation, missing/
    non-executable commands, usage, FD_NULL/non-tty passthrough, fd1/fd2
    terminal redirection to NOHUP.OUT (create/append), notice bytes, stderr/
    both-tty fanout, blocked NOHUP.OUT error path, raw payload no-truncation.
  * time: concise/-p reports on fd2 (dynamic fields validated structurally),
    repeated -p, --, help/usage/illegal-option precedence, exit-status
    forwarding, PATH/noexec/missing errors, stdin/pipe payload + report split.
  * timeout: -f/-p/-k/-s clustered/attached/separate options, duration
    seconds/fractional seconds/minutes/hours, max/overflow/invalid syntax,
    signal names/numbers 0..255, non-timeout child exit forwarding, timeout
    124, -p preserved status (128 through msh's signal job status), -k KILL
    fallback, usage/spawn errors, stdin/pipe payloads.

Input payloads exercise LF, CR, CRLF, Apple high-bit CR ($8D), blank lines,
NUL/0xFF/0x7F bytes, >600/>1100-byte records, >4 KiB total, and a final
unterminated line, asserting exact raw output bytes (no silent truncation).

The shipped-binary stage FAILS on missing/corrupt card tools, missing
a2minix/simulator/toolchain, or any failed case; the cardless stage runs the
same model/matrix checks and FAILS on any structural failure. This script
never reports SKIP.
"""

import argparse
import dataclasses
import hashlib
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path
from typing import Callable, List, Optional, Tuple

ROOT = Path(__file__).resolve().parent.parent
CARD = Path(os.environ.get(
    "A2_3203_HDV", str(ROOT / "build" / "disks" / "maux-direct-workstation.hdv")))
A2MINIX = Path(os.environ.get(
    "A2_MINIX", str(ROOT / "build" / "tools" / "a2minix")))
RUNROOT = "/root/a3203"

TOOLS = ("nice", "nohup", "time", "timeout")
HELPERS = ("sh", "cat", "true", "false", "echo", "sleep")
# Known guest defects observed by this matrix; each carries one pinned
# observed result and a lab tracking reference (see case notes below).
KNOWN_DEFECTS = (
    ("A2-775", "nice>=12 spawn/wait parent dies STATUS_TRAP $85 -> msh rc 128"),
    ("A2-3285", "nice spawn error: raw VFS errno 2 maps to EUNKNOWN 85"),
    ("A2-3285", "nohup NOHUP.OUT directory path skips $HOME fallback; rc 1"),
)

NICE_USAGE = b"usage: nice [-n N] [--] command [args...]\n"
TIME_USAGE = b"usage: time [-p] command [args...]\n"
TIMEOUT_USAGE = (
    b"usage: timeout [-fp] [-k time] [-s signal] duration utility "
    b"[argument...]\n")
NOHUP_USAGE = b"usage: nohup utility [argument...]\n"
NOHUP_NOTICE = b"nohup: appending output to nohup.out\n\n"

NICE_LIMIT = 40
NICE_ADJ_DEFAULT = 10
TIMEOUT_MAXVAL = 9999

# Exact raw payload used by every stdin/pipe/truncation artifact case.
PAYLOAD = (
    b"alpha\n"
    b"beta\r"
    b"gamma\r\n"
    b"\n"
    b"\r\n"
    b"apple\x8dline\x8d"
    b"nul\x00byte\xff\x7f\n"
    + b"A" * 300 + b"\n"
    + b"B" * 600 + b"\r"
    + b"C" * 1100 + b"\r\n"
    + b"D" * 2048 + b"\n"
    + b"tail-unterminated"
)
TAIL_PAYLOAD = b"TAIL-RAW\n"
NOHUP_OLD = b"OLD-RAW\n"
HOME_OLD = b"HOME-OLD\n"
NOEXEC_BYTES = b"#!/bin/sh\nexit 0\n"

# Guest artifact paths (all inside the test RUNROOT).
P_PAYLOAD = RUNROOT + "/payload.bin"
P_TAIL = RUNROOT + "/tail.bin"
P_NOEXEC = RUNROOT + "/noexec"
P_NICE_OUT_RAW = RUNROOT + "/out_nice_raw"
P_NICE_ERR_RAW = RUNROOT + "/err_nice_raw"
P_NICE_OUT_PIPE = RUNROOT + "/out_nice_pipe"
P_NICE_ERR_PIPE = RUNROOT + "/err_nice_pipe"
P_NICE_OUT_EXIT7 = RUNROOT + "/out_nice_exit7"
P_NICE_ERR_EXIT7 = RUNROOT + "/err_nice_exit7"
P_TIME_OUT_RAW = RUNROOT + "/out_time_raw"
P_TIME_LOG_RAW = RUNROOT + "/log_time_raw"
P_TIME_OUT_PIPE = RUNROOT + "/out_time_pipe"
P_TIME_LOG_PIPE = RUNROOT + "/log_time_pipe"
P_TIME_OUT_EXIT7 = RUNROOT + "/out_time_exit7"
P_TIME_LOG_EXIT7 = RUNROOT + "/log_time_exit7"
P_TIMEOUT_OUT_RAW = RUNROOT + "/out_timeout_raw"
P_TIMEOUT_ERR_RAW = RUNROOT + "/err_timeout_raw"
P_TIMEOUT_OUT_PIPE = RUNROOT + "/out_timeout_pipe"
P_TIMEOUT_ERR_PIPE = RUNROOT + "/err_timeout_pipe"
P_TIMEOUT_OUT_EXIT7 = RUNROOT + "/out_timeout_exit7"
P_TIMEOUT_ERR_EXIT7 = RUNROOT + "/err_timeout_exit7"
P_NOHUP_OUT_RAW = RUNROOT + "/out_nohup_raw"
P_NOHUP_ERR_RAW = RUNROOT + "/err_nohup_raw"
P_NOHUP_OUT_PIPE = RUNROOT + "/out_nohup_pipe"
P_NOHUP_ERR_PIPE = RUNROOT + "/err_nohup_pipe"
P_NOHUP_OUT_EXIT7 = RUNROOT + "/out_nohup_exit7"
P_NOHUP_ERR_EXIT7 = RUNROOT + "/err_nohup_exit7"
P_NOHUP_OUT_PAIR = RUNROOT + "/out_nohup_pair"
P_NOHUP_ERR_PAIR = RUNROOT + "/err_nohup_pair"
P_NOHUP_OUT_STDERR = RUNROOT + "/out_nohup_stderr"
P_LOG_NH_APPEND = RUNROOT + "/log_nh_append"
P_LOG_NH_TAIL = RUNROOT + "/log_nh_tail"
P_LOG_NH_CREATE = RUNROOT + "/log_nh_create"
P_LOG_NH_TTYOUT = RUNROOT + "/log_nh_ttyout"
P_LOG_NH_EXIT7 = RUNROOT + "/log_nh_exit7"
P_LOG_NH_BLOCK = RUNROOT + "/log_nh_block"
P_LOG_NH_BLOCK2 = RUNROOT + "/log_nh_block2"
P_LOG_NH_NULL = RUNROOT + "/log_nh_null"

FIXTURE_DIRS = (
    "nh_append", "nh_create", "nh_ttyout", "nh_both", "nh_stderr",
    "nh_exit7", "nh_block", "nh_block2", "nh_home", "nh_null",
)


def fail(msg):
    print("A2-3203: FAIL: %s" % msg)
    sys.exit(1)


# --------------------------------------------------------------------------
# maux text wire format (maux stdio: LF -> $8D, every text byte has bit 7)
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
    if isinstance(norm, str):
        norm = norm.encode()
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


def cmd_join(cmd, args):
    return " ".join([cmd] + [sh_quote(a) for a in args])


def sh_cmd(inner):
    if '"' in inner:
        fail("internal: sh_cmd inner contains a double quote: %r" % inner)
    return 'sh -c "%s"' % inner


# --------------------------------------------------------------------------
# Independent command models
# --------------------------------------------------------------------------

def nice_num(s):
    """nice_core.h nice_num(): [sign]digits, saturating at +/-NICE_LIMIT."""
    if not s:
        return None
    i = 0
    neg = False
    if s[0] in "+-":
        neg = s[0] == "-"
        i = 1
    if i >= len(s):
        return None
    v = 0
    for ch in s[i:]:
        if ch < "0" or ch > "9":
            return None
        if v <= NICE_LIMIT:
            v = v * 10 + (ord(ch) - 48)
    if v > NICE_LIMIT:
        v = NICE_LIMIT
    return -v if neg else v


def nice_clamp(v):
    return -20 if v < -20 else 19 if v > 19 else v


def nice_cli_help(args):
    """cli_help.h CLI_H_PLAIN scan: -h/--help before first operand or --."""
    for a in args:
        if not a.startswith("-"):
            break
        if a == "--":
            break
        if a == "--help" or a == "-h":
            return True
    return False


def nice_parse(args):
    """nice_core.h nice_parse() on argv[1:], or None for usage error.

    Returns (adj, cmd_index) where cmd_index == len(args) means no command.
    """
    i = 0
    adj = NICE_ADJ_DEFAULT
    n = len(args)
    while i < n:
        s = args[i]
        if not s or s[0] != "-" or len(s) == 1:
            break
        if s == "--":
            i += 1
            break
        if s[1] == "n":
            if len(s) > 2:
                v = s[2:]
            else:
                i += 1
                if i >= n:
                    return None
                v = args[i]
            val = nice_num(v)
            if val is None:
                return None
            adj = val
        elif s[1] == "-" and nice_num(s[1:]) is not None:
            adj = nice_num(s[1:])
        elif nice_num(s[1:]) is not None:
            adj = nice_num(s[1:])
        else:
            return None
        i += 1
    return adj, i


def nice_spawn_err(arg):
    return b"nice: " + arg.encode() + b": Unknown error 085\n"


def time_cli_help(args):
    """time.c calls cli_help(CLI_H_PLAIN) before its -p/-- parse."""
    for a in args:
        if not a.startswith("-"):
            break
        if a == "--":
            break
        if a == "--help" or a == "-h":
            return True
    return False


def time_cli_model(args):
    """Return (rc, out, err) for help/usage, or ('run', posix, cmd_argv)."""
    if time_cli_help(args):
        return 0, b"", TIME_USAGE
    posix = False
    sep = False
    i = 0
    n = len(args)
    while i < n:
        a = args[i]
        if not sep and a == "-p":
            posix = True
        elif not sep and a == "--":
            sep = True
        elif not sep and a.startswith("-") and len(a) > 1:
            return 2, b"", TIME_USAGE
        else:
            break
        i += 1
    if i >= n:
        return 2, b"", TIME_USAGE
    return ("run", posix, args[i:])


def time_spawn_err(name, missing):
    if missing:
        return 127, b"", ("time: %s: command not found\n" % name).encode()
    return 126, b"", ("time: %s: cannot execute\n" % name).encode()


TIME_CONCISE_RE = re.compile(
    r"real (\d+)\.(\d{2})  user (\d+)\.(\d{2})  sys 0\.00\n")
TIME_POSIX_RE = re.compile(
    r"real (\d+)\.(\d{2})\nuser (\d+)\.(\d{2})\nsys 0\.00\n")


def _time_report_fails(text, posix):
    fails = []
    if not isinstance(text, (bytes, bytearray)):
        return ["validator wants bytes"]
    s = text.decode("latin-1")
    rx = TIME_POSIX_RE if posix else TIME_CONCISE_RE
    m = rx.fullmatch(s)
    if not m:
        return ["not a %s time report: %r" % (
            "posix" if posix else "concise", s[:160])]
    real_cs = int(m.group(1)) * 100 + int(m.group(2))
    user_cs = int(m.group(3)) * 100 + int(m.group(4))
    if not (1 <= real_cs <= 6000):
        fails.append("real %d.%02d s outside (0, 60] s" % (
            real_cs // 100, real_cs % 100))
    if not (0 <= user_cs <= real_cs):
        fails.append("user %d.%02d s outside [0, real]" % (
            user_cs // 100, user_cs % 100))
    return fails


def time_validator_concise(text):
    return _time_report_fails(text, False)


def time_validator_posix(text):
    return _time_report_fails(text, True)


def timeout_parse_duration(s):
    """timeoutparse.s: [digits][.digit][s|m|h], ticks at 60 Hz; None bad."""
    if not s:
        return None
    i = 0
    whole = ""
    while i < len(s) and "0" <= s[i] <= "9":
        whole += s[i]
        i += 1
    if not whole:
        return None
    val = 0
    for ch in whole:
        val = val * 10 + (ord(ch) - 48)
        if val > TIMEOUT_MAXVAL:
            return None
    frac = None
    if i < len(s) and s[i] == ".":
        i += 1
        if i >= len(s) or not ("0" <= s[i] <= "9"):
            return None
        frac = ord(s[i]) - 48
        i += 1
        if i < len(s) and "0" <= s[i] <= "9":
            return None
    unit = 0
    if i < len(s):
        ch = s[i]
        i += 1
        if i != len(s):
            return None
        if ch == "s":
            unit = 0
        elif ch == "m":
            unit = 1
        elif ch == "h":
            unit = 2
        else:
            return None
    per = (60, 3600, 216000)
    tenth = (6, 360, 21600)
    ticks = val * per[unit]
    if frac is not None:
        ticks += frac * tenth[unit]
    return ticks


def timeout_parse_sig(s):
    """timeoutsig.s: numeric 0..255 or case-insensitive TERM/KILL/HUP/INT/QUIT."""
    if s and "0" <= s[0] <= "9":
        v = 0
        for ch in s:
            if ch < "0" or ch > "9":
                return None
            v = v * 10 + (ord(ch) - 48)
            if v > 255:
                return None
        return v
    return {
        "TERM": 15, "KILL": 9, "HUP": 1, "INT": 2, "QUIT": 3,
    }.get(s.upper())


def timeout_parse(args):
    """timeout.s getopt("fpk:s:") + duration parse; None = usage 125."""
    f = False
    p = False
    kticks = None
    sig = 15
    i = 0
    n = len(args)
    while i < n:
        a = args[i]
        if a == "--":
            i += 1
            break
        if not a or a[0] != "-" or a == "-":
            break
        j = 1
        while j < len(a):
            ch = a[j]
            j += 1
            if ch == "f":
                f = True
            elif ch == "p":
                p = True
            elif ch in ("k", "s"):
                if j < len(a):
                    val = a[j:]
                    j = len(a)
                else:
                    i += 1
                    if i >= n:
                        return None
                    val = args[i]
                if ch == "k":
                    vt = timeout_parse_duration(val)
                    if vt is None:
                        return None
                    kticks = vt
                else:
                    vt = timeout_parse_sig(val)
                    if vt is None:
                        return None
                    sig = vt
            else:
                return None
        i += 1
    if n - i < 2:
        return None
    dur = timeout_parse_duration(args[i])
    if dur is None:
        return None
    return {
        "f": f, "p": p, "k": kticks, "s": sig, "duration": dur,
        "opers": args[i:],
    }


def timeout_model_rc(parsed, child_rc=0, timed_out=False, signaled=False):
    if not timed_out:
        return child_rc
    if parsed["p"]:
        # timeout exits 0x80|signo; msh's WJ job decode turns a high-bit exit
        # status into a signalled job and wait_one reports 128.
        return 128 if signaled else child_rc
    return 124


def timeout_spawn_err(name, missing):
    if missing:
        return 127, b"", ("timeout: %s: not found\n" % name).encode()
    return 126, b"", ("timeout: %s: cannot execute\n" % name).encode()


def nohup_spawn_err(name, missing):
    if missing:
        return ("nohup: %s: not found\n" % name).encode()
    return ("nohup: %s: cannot execute\n" % name).encode()


def nohup_model(args):
    """Only the optionless argv contract: no args -> usage 2, else utility."""
    if not args:
        return 2, b"", NOHUP_USAGE
    return 0, args[0], args[1:]


# --------------------------------------------------------------------------
# Cases
# --------------------------------------------------------------------------

@dataclasses.dataclass
class Case:
    cid: str
    tool: str
    cmd: str
    rc: Optional[int]
    note: str
    out: bytes = b""
    err: bytes = b""
    out_validator: Optional[Callable[[bytes], List[str]]] = None
    err_validator: Optional[Callable[[bytes], List[str]]] = None


CASES: List[Case] = []
_SEEN = set()


def add_case(cid, tool, cmd, rc, note, out=b"", err=b"",
             out_validator=None, err_validator=None):
    if cid in _SEEN:
        fail("duplicate case id: %s" % cid)
    if len(cmd) + 14 > 250:
        fail("case %s command too long (%d chars) for 250-col msh limit" % (
            cid, len(cmd)))
    if not isinstance(rc, int):
        fail("case %s must pin one integer rc, got %r" % (cid, rc))
    _SEEN.add(cid)
    CASES.append(Case(cid=cid, tool=tool, cmd=cmd, rc=rc, note=note,
                      out=out, err=err, out_validator=out_validator,
                      err_validator=err_validator))


def add_static(cid, tool, cmd, rc, out, err, note, **kw):
    add_case(cid, tool, cmd, rc, note, out=out, err=err, **kw)


def add_nice_nice(cid, args, note, rc=0):
    p = nice_parse(args)
    if p is None:
        fail("internal: nice model rejected %s" % (args,))
    adj, cmdidx = p
    if cmdidx == len(args):
        out = b"0\n"
    else:
        if args[cmdidx:] != ["nice"]:
            fail("internal: add_nice_nice command is not bare nice: %s" % (args,))
        out = ("%d\n" % nice_clamp(adj)).encode()
    add_case(cid, "nice", cmd_join("nice", args), rc, note,
             out=out, err=b"")


def add_nice_err(cid, args, rc, err, note):
    add_static(cid, "nice", cmd_join("nice", args), rc, b"", err, note)


def add_time_run(cid, args, child_rc, posix, out=b"", note=""):
    parsed = time_cli_model(args)
    if not (isinstance(parsed, tuple) and len(parsed) == 3
            and parsed[0] == "run"):
        fail("internal: time model did not produce run for %s: %r" % (
            args, parsed))
    _, model_posix, _ = parsed
    if model_posix != posix:
        fail("internal: time posix mismatch for %s" % (args,))
    validator = time_validator_posix if posix else time_validator_concise
    add_case(cid, "time", cmd_join("time", args), child_rc, note,
             out=out, err=None, err_validator=validator)


def add_time_cli(cid, args, note):
    res = time_cli_model(args)
    if isinstance(res, tuple) and len(res) == 3 and res[0] == "run":
        fail("internal: time model run in cli helper: %s" % (args,))
    rc, out, err = res
    add_static(cid, "time", cmd_join("time", args), rc, out, err, note)


def add_time_spawn(cid, cmd, name, missing, note):
    rc, out, err = time_spawn_err(name, missing)
    add_static(cid, "time", cmd, rc, out, err, note)


def add_timeout_ok(cid, args, note, child_rc=0, timed_out=False,
                   signaled=False, out=b"", err=b""):
    parsed = timeout_parse(args)
    if parsed is None:
        fail("internal: timeout model rejected %s" % (args,))
    rc = timeout_model_rc(parsed, child_rc=child_rc, timed_out=timed_out,
                          signaled=signaled)
    add_case(cid, "timeout", cmd_join("timeout", args), rc, note,
             out=out, err=err)


def add_timeout_usage(cid, args, note):
    if timeout_parse(args) is not None:
        fail("internal: timeout model accepted invalid args %s" % (args,))
    add_static(cid, "timeout", cmd_join("timeout", args), 125, b"",
               TIMEOUT_USAGE, note)


def add_timeout_spawn(cid, args, name, missing, note):
    if timeout_parse(args) is None:
        fail("internal: timeout model rejected spawn case %s" % (args,))
    rc, out, err = timeout_spawn_err(name, missing)
    add_static(cid, "timeout", cmd_join("timeout", args), rc, out, err, note)


def add_nohup_err(cid, args, rc, err, note):
    add_static(cid, "nohup", cmd_join("nohup", args), rc, b"", err, note)


def build_cases():
    # ===== nice =====
    add_nice_nice("nice_bare", [], "bare nice prints caller nice 0")
    add_nice_nice("nice_n5_no_command", ["-n", "5"],
                  "-n 5 alone still prints caller nice")
    add_nice_nice("nice_neg100_no_command", ["-n", "-100"],
                  "-n -100 alone prints caller nice, no set")
    add_nice_nice("nice_n5_nice", ["-n", "5", "nice"],
                  "-n 5 child sees 5")
    add_nice_nice("nice_n5_attached", ["-n5", "nice"],
                  "attached -n5 form")
    add_nice_nice("nice_hist_plus5", ["-5", "nice"],
                  "historical -N is +N")
    add_nice_nice("nice_hist_neg5", ["--5", "nice"],
                  "historical --N is -N")
    add_nice_nice("nice_n_plus7", ["-n", "+7", "nice"],
                  "-n accepts +sign")
    add_nice_nice("nice_n_zero", ["-n", "0", "nice"],
                  "-n 0 preserves 0")
    add_nice_nice("nice_n11_nice", ["-n", "11", "nice"],
                  "-n 11 child sees 11")
    add_nice_nice("nice_n_neg20", ["-n", "-20", "nice"],
                  "lower clamp boundary -20")
    add_nice_nice("nice_n_neg21", ["-n", "-21", "nice"],
                  "-21 clamps to -20")
    add_nice_nice("nice_neg100_nice", ["-n", "-100", "nice"],
                  "-100 parser cap 40 clamps to -20")
    add_nice_nice("nice_clamp_upper30", ["-n", "30", "nice"],
                  "KNOWN DEFECT (A2-775 SIGTRAP family): +30 clamps 19; "
                  "nice>=12 parent dies BRK/STATUS_TRAP $85 -> msh rc 128",
                  rc=128)
    add_nice_nice("nice_clamp_upper_huge", ["-n", "999999999999", "nice"],
                  "KNOWN DEFECT (A2-775 SIGTRAP family): huge caps 40 -> "
                  "clamp 19; parent dies BRK/STATUS_TRAP $85 -> msh rc 128",
                  rc=128)
    add_nice_nice("nice_neg_huge", ["-n", "-999999999999", "nice"],
                  "huge negative caps 40, kernel clamps -20")
    add_nice_nice("nice_multi_opts_last", ["-n", "3", "-n", "5", "nice"],
                  "later -n wins")
    add_nice_nice("nice_hist_then_n", ["-5", "-n", "2", "nice"],
                  "historical +5 then -n 2: last wins")
    add_static("nice_dd_echo", "nice", "nice -- echo HI", 0,
               b"HI\n", b"", "-- ends options, echo runs")
    add_static("nice_n5_dd_echo", "nice", "nice -n 5 -- echo hi", 0,
               b"hi\n", b"", "-n 5 then -- then child")
    add_static("nice_echo_args", "nice", "nice -n 5 echo a b", 0,
               b"a b\n", b"", "nice passes child args unchanged")
    add_static("nice_echo_h_arg", "nice", "nice echo -h", 0,
               b"-h\n", b"", "child -h is not nice help")
    add_static("nice_abs_echo", "nice", "nice /bin/echo HI", 0,
               b"HI\n", b"", "absolute child path")
    add_static("nice_n5_echo", "nice", "nice -n 5 echo HI", 0,
               b"HI\n", b"", "child stdout preserved under -n 5")
    add_static("nice_sh_exit7", "nice", "nice sh -c 'exit 7'", 7,
               b"", b"", "child exit 7 forwarded")
    add_static("nice_n5_sh_exit42", "nice", "nice -n 5 sh -c 'exit 42'", 42,
               b"", b"", "child exit 42 forwarded")
    add_static("nice_false", "nice", "nice false", 1, b"", b"",
               "child false exit 1 forwarded")
    add_nice_err("nice_help_h", ["-h"], 0, NICE_USAGE,
                 "-h usage on stderr rc 0")
    add_nice_err("nice_help_long", ["--help"], 0, NICE_USAGE,
                 "--help usage on stderr rc 0")
    add_nice_err("nice_help_operand", ["--help", "x"], 0, NICE_USAGE,
                 "help wins before operand")
    add_nice_err("nice_help_after_unknown", ["-q", "--help"], 0, NICE_USAGE,
                 "help later before operand wins over unknown -q")
    add_nice_err("nice_usage_n_missing", ["-n"], 125, NICE_USAGE,
                 "-n missing value -> usage rc 125")
    add_nice_err("nice_usage_n_bad", ["-n", "x", "true"], 125, NICE_USAGE,
                 "non-numeric -n value -> usage rc 125")
    add_nice_err("nice_usage_unknown", ["-q", "true"], 125, NICE_USAGE,
                 "unknown option -> usage rc 125")
    add_nice_err("nice_usage_n5_help", ["-n", "5", "--help"], 125, NICE_USAGE,
                 "-n 5 --help: value stops cli_help, parser rejects --help")
    add_nice_err("nice_usage_n5_h", ["-n", "5", "-h"], 125, NICE_USAGE,
                 "-n 5 -h -> usage rc 125")
    kd_nice = "KNOWN DEFECT (A2-3285 VFS spawn errno 2 maps to EUNKNOWN 85): "
    add_nice_err("nice_dd_dash5", ["--", "-5"], 126,
                 nice_spawn_err("-5"), kd_nice + "-- exposes -5 as command")
    add_nice_err("nice_notfound", ["nosuch"], 126,
                 nice_spawn_err("nosuch"),
                 kd_nice + "missing command reports Unknown error 085 rc 126")
    add_nice_err("nice_dir", ["/bin"], 126,
                 nice_spawn_err("/bin"), kd_nice + "directory command")
    add_nice_err("nice_noexec_abs", [P_NOEXEC], 126,
                 nice_spawn_err(P_NOEXEC),
                 kd_nice + "non-executable absolute file")
    add_static("nice_path_missing", "nice", "PATH=/nonexistent nice true",
               126, b"", nice_spawn_err("true"),
               kd_nice + "PATH miss")
    add_nice_err("nice_path_noexec", ["noexec"], 126,
                 nice_spawn_err("noexec"),
                 kd_nice + "PATH noexec placeholder (PATH overridden below)")
    # Replace the last case with the actual PATH=/root/a3203 invocation.
    CASES[-1].cmd = "PATH=" + RUNROOT + " nice noexec"
    CASES[-1].note = kd_nice + "PATH non-executable file"
    add_nice_err("nice_plus5_cmd", ["+5", "true"], 126,
                 nice_spawn_err("+5"),
                 kd_nice + "+5 is not an option; command +5")

    # nice payload / pipe / alias artifacts (inner sh owns the redirections).
    add_static("nice_cat_raw", "nice",
               sh_cmd("nice -n 5 cat < %s > %s 2> %s" % (
                   P_PAYLOAD, P_NICE_OUT_RAW, P_NICE_ERR_RAW)),
               0, b"", b"", "nice -n 5 cat raw payload -> exact artifact")
    add_static("nice_cat_pipe", "nice",
               sh_cmd("cat %s | nice cat > %s 2> %s" % (
                   P_PAYLOAD, P_NICE_OUT_PIPE, P_NICE_ERR_PIPE)),
               0, b"", b"", "pipe through nice cat -> exact artifact")
    add_static("nice_cat_exit7", "nice",
               sh_cmd("nice -n 5 sh -c 'cat; exit 7' < %s > %s 2> %s" % (
                   P_PAYLOAD, P_NICE_OUT_EXIT7, P_NICE_ERR_EXIT7)),
               7, b"", b"", "stdin cat then exit 7 -> payload artifact")

    # ===== nohup =====
    add_nohup_err("nohup_usage_noargs", [], 2, NOHUP_USAGE,
                  "no utility -> usage rc 2")
    add_static("nohup_echo_ab", "nohup", "nohup echo A B", 0,
               b"A B\n", b"", "argv forwarded, no tty -> no notice")
    add_static("nohup_echo_h", "nohup", "nohup echo -h", 0,
               b"-h\n", b"", "nohup does not parse child -h")
    add_static("nohup_true", "nohup", "nohup true", 0, b"", b"",
               "child true status 0")
    add_static("nohup_false", "nohup", "nohup false", 1, b"", b"",
               "child false status 1")
    add_static("nohup_sh_exit7", "nohup", "nohup sh -c 'exit 7'", 7,
               b"", b"", "child exit 7 forwarded")
    add_static("nohup_env_preserve", "nohup",
               "FOO=bar nohup sh -c 'echo $FOO'", 0,
               b"bar\n", b"", "environment passed through unchanged")
    add_static("nohup_path_bin", "nohup", "PATH=/bin nohup true", 0,
               b"", b"", "PATH=/bin resolves true")
    add_static("nohup_notfound", "nohup", "nohup nosuch", 127,
               b"", nohup_spawn_err("nosuch", True), "missing utility rc 127")
    add_static("nohup_path_missing", "nohup",
               "PATH=/nonexistent nohup true", 127,
               b"", nohup_spawn_err("true", True), "PATH miss rc 127")
    add_static("nohup_dir", "nohup", "nohup /bin", 126,
               b"", nohup_spawn_err("/bin", False), "directory utility rc 126")
    add_static("nohup_noexec_abs", "nohup", "nohup " + P_NOEXEC, 126,
               b"", nohup_spawn_err(P_NOEXEC, False),
               "absolute non-executable utility rc 126")
    add_static("nohup_noexec_path", "nohup",
               "PATH=%s nohup noexec" % RUNROOT, 126,
               b"", nohup_spawn_err("noexec", False),
               "PATH non-executable utility rc 126")
    add_static("nohup_dd_echo", "nohup", "nohup -- echo hi", 127,
               b"", nohup_spawn_err("--", True),
               "-- is the utility word (no options in nohup)")
    add_static("nohup_n_flag", "nohup", "nohup -n 5 true", 127,
               b"", nohup_spawn_err("-n", True),
               "-n is the utility word (no options in nohup)")
    add_static("nohup_h_utility", "nohup", "nohup -h", 127,
               b"", nohup_spawn_err("-h", True), "nohup has no -h help option")
    add_static("nohup_help_utility", "nohup", "nohup --help", 127,
               b"", nohup_spawn_err("--help", True),
               "nohup has no --help option")

    # nohup raw/pipe/pair payload artifacts (no tty redirect path).
    add_static("nohup_cat_raw", "nohup",
               sh_cmd("nohup cat < %s > %s 2> %s" % (
                   P_PAYLOAD, P_NOHUP_OUT_RAW, P_NOHUP_ERR_RAW)),
               0, b"", b"", "nohup cat raw payload -> exact artifact")
    add_static("nohup_cat_pipe", "nohup",
               sh_cmd("cat %s | nohup cat > %s 2> %s" % (
                   P_PAYLOAD, P_NOHUP_OUT_PIPE, P_NOHUP_ERR_PIPE)),
               0, b"", b"", "pipe through nohup cat -> exact artifact")
    add_static("nohup_cat_exit7", "nohup",
               sh_cmd("nohup sh -c 'cat; exit 7' < %s > %s 2> %s" % (
                   P_PAYLOAD, P_NOHUP_OUT_EXIT7, P_NOHUP_ERR_EXIT7)),
               7, b"", b"", "stdin cat then exit 7 -> payload artifact")
    add_static("nohup_pair_files", "nohup",
               sh_cmd("nohup sh -c 'echo P; echo Q >&2' > %s 2> %s" % (
                   P_NOHUP_OUT_PAIR, P_NOHUP_ERR_PAIR)),
               0, b"", b"", "no tty: stdout/stderr stay in files, no notice")
    add_static("nohup_fd_null_not_tty", "nohup",
               sh_cmd("cd %s/nh_null; nohup echo HI > /dev/null 2>> %s" % (
                   RUNROOT, P_LOG_NH_NULL)),
               0, b"", b"", "fd1=/dev/null (FD_NULL) is not a tty")

    # nohup tty redirection cases: outer sh lets inner redirections pick tty.
    add_static("nohup_tty_append_payload", "nohup",
               sh_cmd("cd %s/nh_append; nohup cat < %s > /dev/tty1 2>> %s" % (
                   RUNROOT, P_PAYLOAD, P_LOG_NH_APPEND)),
               0, b"", b"", "fd1 tty: append raw payload to NOHUP.OUT")
    add_static("nohup_tty_append_tail", "nohup",
               sh_cmd("cd %s/nh_append; nohup cat < %s > /dev/tty1 2>> %s" % (
                   RUNROOT, P_TAIL, P_LOG_NH_TAIL)),
               0, b"", b"", "fd1 tty: second append preserves prior bytes")
    add_static("nohup_tty_create", "nohup",
               sh_cmd("cd %s/nh_create; nohup cat < %s > /dev/tty1 2>> %s" % (
                   RUNROOT, P_PAYLOAD, P_LOG_NH_CREATE)),
               0, b"", b"", "fd1 tty: create NOHUP.OUT with raw payload")
    add_static("nohup_tty_stdout_stderr", "nohup",
               sh_cmd("cd %s/nh_ttyout; nohup sh -c 'echo O; echo E >&2' "
                      "> /dev/tty1 2>> %s" % (
                          RUNROOT, P_LOG_NH_TTYOUT)),
               0, b"", b"", "fd1 tty/open, fd2 file: notice+E to log, O to NOHUP.OUT")
    add_static("nohup_tty_both", "nohup",
               sh_cmd("cd %s/nh_both; nohup sh -c 'echo O3; echo E3 >&2' "
                      "> /dev/tty1 2> /dev/tty1" % RUNROOT),
               0, b"", b"", "fd1+fd2 tty: both child streams append to NOHUP.OUT")
    add_static("nohup_tty_stderr_only", "nohup",
               sh_cmd("cd %s/nh_stderr; nohup sh -c 'echo O2; echo E2 >&2' "
                      "> %s 2> /dev/tty1" % (
                          RUNROOT, P_NOHUP_OUT_STDERR)),
               0, b"", b"", "fd2 tty only: O stays file, E appends NOHUP.OUT")
    add_static("nohup_tty_exit7", "nohup",
               sh_cmd("cd %s/nh_exit7; nohup sh -c 'echo X; exit 7' "
                      "> /dev/tty1 2>> %s" % (
                          RUNROOT, P_LOG_NH_EXIT7)),
               7, b"", b"", "child exit 7 forwarded on tty-redirect path")
    add_static("nohup_tty_block_home", "nohup",
               sh_cmd("cd %s/nh_block; HOME=%s/nh_home nohup echo FALL "
                      "> /dev/tty1 2>> %s" % (
                          RUNROOT, RUNROOT, P_LOG_NH_BLOCK)),
               1, b"", b"",
               "KNOWN DEFECT (A2-3285 nohup): NOHUP.OUT dir skips $HOME "
               "fallback; child write fails rc 1, HOME untouched")
    add_static("nohup_tty_block_nohome", "nohup",
               sh_cmd("cd %s/nh_block2; HOME= nohup echo BAD "
                      "> /dev/tty1 2>> %s" % (
                          RUNROOT, P_LOG_NH_BLOCK2)),
               1, b"", b"",
               "KNOWN DEFECT (A2-3285 nohup): NOHUP.OUT dir and empty HOME "
               "still pin observed rc 1")

    # ===== time =====
    add_time_run("time_concise_true", ["true"], 0, False,
                 note="concise report on fd2")
    add_time_run("time_posix_true", ["-p", "true"], 0, True,
                 note="-p POSIX report on fd2")
    add_time_run("time_stdout_preserved", ["-p", "echo", "hello"], 0, True,
                 out=b"hello\n", note="child stdout untouched, -p report fd2")
    add_time_run("time_echo_p_arg", ["-p", "echo", "-p"], 0, True,
                 out=b"-p\n", note="-p after command goes to child")
    add_time_run("time_dd_echo_p", ["--", "echo", "-p"], 0, False,
                 out=b"-p\n", note="-- ends options, concise report")
    add_time_run("time_pp_true", ["-p", "-p", "true"], 0, True,
                 note="repeated -p accepted once")
    add_time_run("time_abs_true", ["/bin/true"], 0, False,
                 note="absolute child path")
    add_time_run("time_child_h", ["echo", "-h"], 0, False,
                 out=b"-h\n", note="child -h is not time help")
    add_time_run("time_false", ["false"], 1, False,
                 note="child exit 1 forwarded concise")
    add_time_run("time_p_false", ["-p", "false"], 1, True,
                 note="child exit 1 forwarded -p")
    add_time_run("time_sh_exit7", ["-p", "sh", "-c", "exit 7"], 7, True,
                 note="child exit 7 forwarded")
    add_time_run("time_sh_exit42", ["sh", "-c", "exit 42"], 42, False,
                 note="child exit 42 forwarded concise")
    add_time_run("time_abs_sh_exit5", ["-p", "/bin/sh", "-c", "exit 5"],
                 5, True, note="absolute /bin/sh exit 5 forwarded")
    add_time_run("time_dd_true", ["--", "true"], 0, False,
                 note="-- ends options")
    add_time_cli("time_help_h", ["-h"], "-h usage on stderr rc 0")
    add_time_cli("time_help_long", ["--help"], "--help usage on stderr rc 0")
    add_time_cli("time_help_operand", ["-h", "foo"],
                 "help before operand wins rc 0")
    add_time_cli("time_help_later_unknown", ["-x", "-h", "true"],
                 "later -h before operand wins over -x")
    add_time_cli("time_help_first_bad", ["-h", "-x", "true"],
                 "first -h wins over later bad option")
    add_time_cli("time_help_q_h", ["-q", "-h"],
                 "-q -h: help later wins")
    add_time_cli("time_usage_noargs", [], "no command -> usage rc 2")
    add_time_cli("time_usage_p_only", ["-p"], "-p without command rc 2")
    add_time_cli("time_usage_dd_only", ["--"], "-- without command rc 2")
    add_time_cli("time_usage_unknown", ["-q", "true"],
                 "illegal option -> usage rc 2")
    add_time_cli("time_usage_pp", ["-pp", "true"],
                 "combined -pp is illegal for time -> usage rc 2")
    add_time_spawn("time_notfound", "time nosuch", "nosuch", True,
                   "PATH miss rc 127")
    add_time_spawn("time_dash", "time -", "-", True,
                   "lone - is a command name, miss rc 127")
    add_time_spawn("time_dd_p_missing", "time -- -p", "-p", True,
                   "-- makes -p a command, miss rc 127")
    add_time_spawn("time_path_missing", "PATH=/nonexistent time true",
                   "true", True, "PATH without true -> rc 127")
    add_time_spawn("time_path_assign", "time PATH= /bin/true",
                   "PATH=", True, "PATH= is command name, miss rc 127")
    add_time_spawn("time_dir", "time /bin", "/bin", False,
                   "directory -> cannot execute rc 126")
    add_time_spawn("time_noexec_abs", "time -p " + P_NOEXEC, P_NOEXEC,
                   False, "absolute non-executable rc 126")
    add_time_spawn("time_noexec_path",
                   "PATH=%s time noexec" % RUNROOT, "noexec", False,
                   "PATH non-executable rc 126")

    add_static("time_cat_raw", "time",
               sh_cmd("time -p cat < %s > %s 2> %s" % (
                   P_PAYLOAD, P_TIME_OUT_RAW, P_TIME_LOG_RAW)),
               0, b"", b"", "time -p cat raw payload + report split")
    add_static("time_cat_pipe", "time",
               sh_cmd("cat %s | time -p cat > %s 2> %s" % (
                   P_PAYLOAD, P_TIME_OUT_PIPE, P_TIME_LOG_PIPE)),
               0, b"", b"", "pipe through time -p cat -> raw payload + report")
    add_static("time_cat_exit7", "time",
               sh_cmd("time -p sh -c 'cat; exit 7' < %s > %s 2> %s" % (
                   P_PAYLOAD, P_TIME_OUT_EXIT7, P_TIME_LOG_EXIT7)),
               7, b"", b"", "stdin payload + child exit 7 + report artifact")

    # ===== timeout =====
    add_timeout_ok("timeout_true", ["5", "true"], "quick child exits 0")
    add_timeout_ok("timeout_false", ["5", "false"], "quick child exits 1",
                   child_rc=1)
    add_timeout_ok("timeout_echo_p", ["5", "echo", "-p"],
                   "utility arg -p forwarded", out=b"-p\n")
    add_timeout_ok("timeout_sh_exit7", ["5", "sh", "-c", "exit 7"],
                   "child exit 7 forwarded", child_rc=7)
    add_timeout_ok("timeout_p_sh_exit42",
                   ["-p", "5", "sh", "-c", "exit 42"],
                   "-p forwards non-timeout exit 42", child_rc=42)
    add_timeout_ok("timeout_p_echo_hello", ["-p", "5", "echo", "hello"],
                   "-p with quick child stdout", out=b"hello\n")
    add_timeout_ok("timeout_f_true", ["-f", "5", "true"],
                   "-f foreground accepted as no-op")
    add_timeout_ok("timeout_fp_true", ["-fp", "5", "true"],
                   "clustered -fp accepted")
    add_timeout_ok("timeout_pp_true", ["-p", "-p", "5", "true"],
                   "repeated -p accepted")
    add_timeout_ok("timeout_dd_true", ["--", "5", "true"],
                   "-- ends options before duration")
    add_timeout_ok("timeout_duration_01", ["01", "true"],
                   "leading zero duration accepted")
    add_timeout_ok("timeout_duration_1_0", ["1.0", "true"],
                   "fractional .0 seconds accepted")
    add_timeout_ok("timeout_duration_1_5s", ["1.5s", "true"],
                   "fractional seconds suffix accepted")
    add_timeout_ok("timeout_duration_1_5m", ["1.5m", "true"],
                   "fractional minute suffix accepted")
    add_timeout_ok("timeout_duration_1_5h", ["1.5h", "true"],
                   "fractional hour suffix accepted")
    add_timeout_ok("timeout_duration_9999", ["9999", "true"],
                   "maximum raw duration 9999 accepted")
    add_timeout_ok("timeout_sig_term", ["-s", "TERM", "5", "true"],
                   "signal name TERM accepted")
    add_timeout_ok("timeout_sig_case", ["-s", "term", "5", "true"],
                   "signal name case-insensitive")
    add_timeout_ok("timeout_sig_attached", ["-sKILL", "5", "true"],
                   "attached -sKILL accepted")
    add_timeout_ok("timeout_sig_num0", ["-s", "0", "5", "true"],
                   "numeric signal 0 accepted")
    add_timeout_ok("timeout_sig_num255", ["-s", "255", "5", "true"],
                   "numeric signal 255 accepted")
    add_timeout_ok("timeout_sig_hup", ["-s", "hup", "5", "true"],
                   "signal name HUP accepted")
    add_timeout_ok("timeout_sig_int", ["-s", "INT", "5", "true"],
                   "signal name INT accepted")
    add_timeout_ok("timeout_sig_quit", ["-s", "QUIT", "5", "true"],
                   "signal name QUIT accepted")
    add_timeout_ok("timeout_sig_repeat",
                   ["-s", "15", "-s", "TERM", "5", "true"],
                   "last -s wins")
    add_timeout_ok("timeout_k_attached", ["-k1", "0.1", "sleep", "2"],
                   "attached -k grace with short expiry",
                   timed_out=True, signaled=True)
    add_timeout_ok("timeout_k_frac", ["-k", "0.1", "0.1", "sleep", "2"],
                   "fractional -k and duration",
                   timed_out=True, signaled=True)
    add_timeout_ok("timeout_expire", ["0.1", "sleep", "2"],
                   "deadline -> 124", timed_out=True, signaled=True)
    add_timeout_ok("timeout_expire_p", ["-p", "0.1", "sleep", "2"],
                   "-p after TERM timeout -> preserved status 128",
                   timed_out=True, signaled=True)
    add_timeout_ok("timeout_kill_sig",
                   ["-s", "KILL", "0.1", "sleep", "2"],
                   "-s KILL timeout -> 124", timed_out=True, signaled=True)
    add_timeout_ok("timeout_p_kill_sig",
                   ["-p", "-s", "KILL", "0.1", "sleep", "2"],
                   "-p -s KILL timeout -> preserved status 128",
                   timed_out=True, signaled=True)
    add_timeout_ok("timeout_grace_kill",
                   ["-s", "0", "-k", "0.1", "0.1", "sleep", "2"],
                   "signal 0 then -k KILL grace -> 124",
                   timed_out=True, signaled=True)
    add_timeout_ok("timeout_p_grace_kill",
                   ["-p", "-s", "0", "-k", "0.1", "0.1", "sleep", "2"],
                   "-p grace KILL timeout -> preserved status 128",
                   timed_out=True, signaled=True)
    add_timeout_ok("timeout_child_io",
                   ["5", "sh", "-c", "echo OUT; echo ERR >&2; exit 9"],
                   "child stdout/stderr split and exit 9", child_rc=9,
                   out=b"OUT\n", err=b"ERR\n")

    add_timeout_usage("timeout_usage_noargs", [],
                      "no duration/utility -> usage rc 125")
    add_timeout_usage("timeout_usage_one_operand", ["5"],
                      "duration without utility -> usage rc 125")
    add_timeout_usage("timeout_usage_h", ["-h", "5", "true"],
                      "timeout has no help option -> usage rc 125")
    add_timeout_usage("timeout_usage_help", ["--help", "5", "true"],
                      "timeout has no --help option -> usage rc 125")
    add_timeout_usage("timeout_usage_q", ["-q", "5", "true"],
                      "unknown option -> usage rc 125")
    add_timeout_usage("timeout_usage_dur_10000", ["10000", "true"],
                      "duration over 9999 -> usage rc 125")
    add_timeout_usage("timeout_usage_dur_1_55", ["1.55", "true"],
                      "two fractional digits -> usage rc 125")
    add_timeout_usage("timeout_usage_dur_dot5", [".5", "true"],
                      "fraction without whole part -> usage rc 125")
    add_timeout_usage("timeout_usage_dur_dotend", ["1.", "true"],
                      "trailing dot without digit -> usage rc 125")
    add_timeout_usage("timeout_usage_dur_fracx", ["1.5x", "true"],
                      "bad suffix after fraction -> usage rc 125")
    add_timeout_usage("timeout_usage_dur_empty", ["", "true"],
                      "empty duration -> usage rc 125")
    add_timeout_usage("timeout_usage_dur_suffixjunk", ["1sx", "true"],
                      "trailing garbage after suffix -> usage rc 125")
    add_timeout_usage("timeout_usage_dur_neg", ["-1", "true"],
                      "-1 parses as unknown option -> usage rc 125")
    add_timeout_usage("timeout_usage_k_bad", ["-k", "abc", "1", "true"],
                      "non-numeric -k -> usage rc 125")
    add_timeout_usage("timeout_usage_k_fracbad",
                      ["-k", "1.55", "1", "true"],
                      "-k two fractional digits -> usage rc 125")
    add_timeout_usage("timeout_usage_k_missing", ["-k"],
                      "-k missing value -> usage rc 125")
    add_timeout_usage("timeout_usage_s_missing", ["-s"],
                      "-s missing value -> usage rc 125")
    add_timeout_usage("timeout_usage_s_256", ["-s", "256", "5", "true"],
                      "signal >255 -> usage rc 125")
    add_timeout_usage("timeout_usage_s_neg", ["-s", "-1", "5", "true"],
                      "negative signal -> usage rc 125")
    add_timeout_usage("timeout_usage_s_badname",
                      ["-s", "STOP", "5", "true"],
                      "unknown signal name -> usage rc 125")
    add_timeout_usage("timeout_usage_s_trailing",
                      ["-s", "15x", "5", "true"],
                      "trailing junk in signal -> usage rc 125")

    add_timeout_spawn("timeout_notfound", ["5", "nosuch"], "nosuch", True,
                      "missing utility rc 127")
    add_timeout_spawn("timeout_notfound_p", ["-p", "5", "nosuch"],
                      "nosuch", True, "-p does not hide missing utility")
    add_timeout_spawn("timeout_path_missing",
                      ["5", "true"], "true", True, "PATH miss rc 127")
    CASES[-1].cmd = "PATH=/nonexistent timeout 5 true"
    CASES[-1].note = "PATH without true -> not found rc 127"
    add_timeout_spawn("timeout_dir", ["5", "/bin"], "/bin", False,
                      "directory utility rc 126")
    add_timeout_spawn("timeout_noexec_abs", ["5", P_NOEXEC], P_NOEXEC,
                      False, "absolute non-executable rc 126")
    add_timeout_spawn("timeout_noexec_path", ["5", "noexec"], "noexec",
                      False, "PATH non-executable rc 126")
    CASES[-1].cmd = "PATH=" + RUNROOT + " timeout 5 noexec"
    CASES[-1].note = "PATH non-executable -> cannot execute rc 126"
    add_timeout_spawn("timeout_dd_utility", ["5", "--", "echo", "hi"],
                      "--", True, "utility word -- is not found")
    add_timeout_spawn("timeout_help_as_utility", ["5", "--help"],
                      "--help", True, "utility word --help is not found")

    add_static("timeout_cat_raw", "timeout",
               sh_cmd("timeout 5 cat < %s > %s 2> %s" % (
                   P_PAYLOAD, P_TIMEOUT_OUT_RAW, P_TIMEOUT_ERR_RAW)),
               0, b"", b"", "timeout cat raw payload -> exact artifact")
    add_static("timeout_cat_pipe", "timeout",
               sh_cmd("cat %s | timeout 5 cat > %s 2> %s" % (
                   P_PAYLOAD, P_TIMEOUT_OUT_PIPE, P_TIMEOUT_ERR_PIPE)),
               0, b"", b"", "pipe through timeout cat -> exact artifact")
    add_static("timeout_cat_exit7", "timeout",
               sh_cmd("timeout 5 sh -c 'cat; exit 7' < %s > %s 2> %s" % (
                   P_PAYLOAD, P_TIMEOUT_OUT_EXIT7, P_TIMEOUT_ERR_EXIT7)),
               7, b"", b"", "stdin cat then exit 7 -> payload artifact")


# --------------------------------------------------------------------------
# Script generation / card preparation / simulator run
# --------------------------------------------------------------------------

def script_for_chunk(chunk, idx):
    # Compact markers: one stdout header per case (the next header or chunk
    # EOF delimits the previous stdout) and one stderr/rc marker per case
    # (the previous rc marker delimits the next stderr).  This cuts the
    # external /bin/echo spawns per case from four to two.
    lines = ["L=%s/l%d" % (RUNROOT, idx), "O=%s/o%d" % (RUNROOT, idx),
             "true > $L", "true > $O"]
    for c in chunk:
        w = ["echo A3203X:%s >> $O" % c.cid,
             "%s >> $O 2>> $L" % c.cmd,
             "echo A3203R:%s=$? >> $L" % c.cid]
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
    overhead = len("\n".join(["L=%s/l00" % RUNROOT, "O=%s/o00" % RUNROOT,
                              "true > $L", "true > $O", "sync"])) + 6
    for c in cases:
        wlen = sum(len(x) + 1 for x in (
            "echo A3203X:%s >> $O" % c.cid,
            "%s >> $O 2>> $L" % c.cmd,
            "echo A3203R:%s=$? >> $L" % c.cid))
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
    listing = run_cmd([a2m, "ls", card, "/bin"]).stdout.decode("latin-1").split()
    for t in TOOLS:
        if t not in listing:
            fail("/bin/%s missing from card /bin" % t)
    for h in HELPERS:
        if h not in listing:
            fail("helper /bin/%s missing from card /bin" % h)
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
        got_sha = hashlib.sha256(data).hexdigest()
        bins[t] = data
        print("  card /bin/%-7s %5d B sha256=%s (provenance)" % (
            t, len(data), got_sha))
    for h in HELPERS:
        st = run_cmd([a2m, "stat", card, "/bin/" + h]).stdout.decode()
        m = re.search(r"mode:\s*([0-7]+)", st)
        if not m or not (int(m.group(1), 8) & 0o111):
            fail("card helper /bin/%s is not executable: %r" % (h, st))
    return bins


def put_guest(a2m, card, tmp, name, data, guestpath, mode="0644"):
    src = tmp / name
    src.write_bytes(data)
    run_cmd([a2m, "put", card, src, guestpath, "--mode", mode])


def prepare_guest(a2m, card, tmp):
    if "a3203" in run_cmd([a2m, "ls", card, "/root"]).stdout.decode(
            "latin-1").split():
        fail("card already contains %s; use a fresh card" % RUNROOT)
    run_cmd([a2m, "mkdir", card, RUNROOT, "--mode", "0755"])
    for d in FIXTURE_DIRS:
        run_cmd([a2m, "mkdir", card, "%s/%s" % (RUNROOT, d),
                 "--mode", "0755"])
    put_guest(a2m, card, tmp, "payload.bin", PAYLOAD, P_PAYLOAD)
    put_guest(a2m, card, tmp, "tail.bin", TAIL_PAYLOAD, P_TAIL)
    put_guest(a2m, card, tmp, "noexec", NOEXEC_BYTES, P_NOEXEC, "0644")
    put_guest(a2m, card, tmp, "nohup_append.out", NOHUP_OLD,
              RUNROOT + "/nh_append/NOHUP.OUT")
    put_guest(a2m, card, tmp, "nohup_home.out", HOME_OLD,
              RUNROOT + "/nh_home/NOHUP.OUT")
    run_cmd([a2m, "mkdir", card, RUNROOT + "/nh_block/NOHUP.OUT",
             "--mode", "0755"])
    run_cmd([a2m, "mkdir", card, RUNROOT + "/nh_block2/NOHUP.OUT",
             "--mode", "0755"])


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
    run_card = tmp / "run_main.hdv"
    shutil.copyfile(str(card), str(run_card))
    prepare_guest(a2m, run_card, tmp)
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
    saved = tmp / "after_main.hdv"
    argv = [
        sim, boot, sp, run_card,
        "--mockingboard",
        "--settle", "12000000", "--max", "2500000000",
        "--save", saved,
        "--on", "a2e0$",
        'msh %s/master.msh; echo A3""203DONE\\r' % RUNROOT,
        "--until", "A3203DONE",
    ]
    r = run_cmd(argv, timeout=300)
    if b"A3203DONE" not in r.stdout:
        fail("sim did not reach A3203DONE; tail=%r" % (r.stdout[-400:]))
    os.replace(str(saved), str(run_card))
    return run_card


# --------------------------------------------------------------------------
# Verification
# --------------------------------------------------------------------------

def verify_chunks(a2m, run_card, chunks):
    fails = 0
    ran = 0
    for ci, chunk in enumerate(chunks):
        raw_out = run_cmd([a2m, "cat", run_card,
                           "%s/o%d" % (RUNROOT, ci)]).stdout
        raw_log = run_cmd([a2m, "cat", run_card,
                           "%s/l%d" % (RUNROOT, ci)]).stdout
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
        for ci_case, c in enumerate(chunk):
            ran += 1
            hdr_o = ("A3203X:%s\n" % c.cid).encode()
            if not out.startswith(hdr_o, pos_o):
                fails += 1
                print("FAIL [sim] %s missing stdout header at %d: %r" % (
                    c.cid, pos_o, out[pos_o:pos_o + 120]))
                break
            pos_o += len(hdr_o)
            if ci_case + 1 < len(chunk):
                next_hdr = ("A3203X:%s\n" % chunk[ci_case + 1].cid).encode()
                end_o = out.find(next_hdr, pos_o)
                if end_o < 0:
                    fails += 1
                    print("FAIL [sim] %s missing next stdout header %s" % (
                        c.cid, chunk[ci_case + 1].cid))
                    break
            else:
                end_o = len(out)
            got_out = out[pos_o:end_o]
            pos_o = end_o
            rmk = ("A3203R:%s=" % c.cid).encode()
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
                print("FAIL [sim] %s rc got %r want %d (%s)" % (
                    c.cid, got_rc_s, c.rc, c.note))
            if c.err_validator is not None:
                vf = c.err_validator(got_err)
                if vf:
                    ok = False
                    fails += len(vf)
                    print("FAIL [sim] %s dynamic stderr check (%s):" % (
                        c.cid, c.note))
                    for msg in vf[:8]:
                        print("  %s" % msg)
                    print("  got  %r" % (got_err[:300],))
            elif got_err != c.err:
                ok = False
                fails += 1
                print("FAIL [sim] %s stderr mismatch (%d B != %d B) (%s)" % (
                    c.cid, len(got_err), len(c.err), c.note))
                print("  got  %r" % (got_err[:300],))
                print("  want %r" % (c.err[:300],))
            if c.out_validator is not None:
                vf = c.out_validator(got_out)
                if vf:
                    ok = False
                    fails += len(vf)
                    print("FAIL [sim] %s dynamic stdout check (%s):" % (
                        c.cid, c.note))
                    for msg in vf[:8]:
                        print("  %s" % msg)
                    print("  got  %r" % (got_out[:300],))
            elif got_out != c.out:
                ok = False
                fails += 1
                print("FAIL [sim] %s stdout mismatch (%d B != %d B) (%s)" % (
                    c.cid, len(got_out), len(c.out), c.note))
                print("  got  %r" % (got_out[:300],))
                print("  want %r" % (c.out[:300],))
            if ok:
                print("ok   [sim] %-5s %-28s rc=%-5s out=%-8s err=%3dB  %s" % (
                    c.tool, c.cid, str(c.rc), "%d B" % len(got_out),
                    len(got_err), c.note))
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

    def note(ok, msg):
        nonlocal fails
        if not ok:
            fails += 1
            print("FAIL [art] " + msg)
        else:
            print("ok   [art] " + msg)

    def raw(label, path, want):
        p = run_cmd([a2m, "cat", run_card, path], allow_fail=True)
        if p.returncode != 0:
            note(False, "%s missing/unreadable: rc=%d %r" % (
                label, p.returncode, p.stderr[:120]))
            return
        got = p.stdout
        if got == want:
            note(True, "%s exact raw (%d B)" % (label, len(got)))
        else:
            note(False, "%s raw mismatch: got %d B %r want %d B %r" % (
                label, len(got), got[:80], len(want), want[:80]))

    def text_norm(label, path):
        p = run_cmd([a2m, "cat", run_card, path], allow_fail=True)
        if p.returncode != 0:
            note(False, "%s missing/unreadable: rc=%d %r" % (
                label, p.returncode, p.stderr[:120]))
            return None
        raw = p.stdout
        if b"\n" in raw or b"\r" in raw or any(b < 0x80 for b in raw):
            note(False, "%s is not raw maux text: %r" % (label, raw[:120]))
            return None
        return guest_norm(raw)

    def norm_eq(label, path, want):
        got = text_norm(label, path)
        if got is None:
            return
        if got == want:
            note(True, "%s exact text %r" % (label, got.decode("latin-1")))
        else:
            note(False, "%s text mismatch: got %r want %r" % (
                label, got.decode("latin-1"), want.decode("latin-1")))

    def report(label, path):
        got = text_norm(label, path)
        if got is None:
            return
        vf = time_validator_posix(got)
        if vf:
            note(False, "%s time -p report invalid: %s; got %r" % (
                label, "; ".join(vf), got[:160]))
        else:
            note(True, "%s time -p report valid %r" % (
                label, got.decode("latin-1").replace("\n", " | ")))

    # Raw payload preservation / no truncation for all four tools.
    for label, path in (
        ("nice raw stdin", P_NICE_OUT_RAW),
        ("nice pipe stdin", P_NICE_OUT_PIPE),
        ("nice cat exit7", P_NICE_OUT_EXIT7),
        ("time raw stdin", P_TIME_OUT_RAW),
        ("time pipe stdin", P_TIME_OUT_PIPE),
        ("time cat exit7", P_TIME_OUT_EXIT7),
        ("timeout raw stdin", P_TIMEOUT_OUT_RAW),
        ("timeout pipe stdin", P_TIMEOUT_OUT_PIPE),
        ("timeout cat exit7", P_TIMEOUT_OUT_EXIT7),
        ("nohup raw stdin", P_NOHUP_OUT_RAW),
        ("nohup pipe stdin", P_NOHUP_OUT_PIPE),
        ("nohup cat exit7", P_NOHUP_OUT_EXIT7),
        ("nohup tty create", RUNROOT + "/nh_create/NOHUP.OUT"),
    ):
        raw(label, path, PAYLOAD)

    for label, path in (
        ("nice raw stderr", P_NICE_ERR_RAW),
        ("nice pipe stderr", P_NICE_ERR_PIPE),
        ("nice exit7 stderr", P_NICE_ERR_EXIT7),
        ("timeout raw stderr", P_TIMEOUT_ERR_RAW),
        ("timeout pipe stderr", P_TIMEOUT_ERR_PIPE),
        ("timeout exit7 stderr", P_TIMEOUT_ERR_EXIT7),
        ("nohup raw stderr", P_NOHUP_ERR_RAW),
        ("nohup pipe stderr", P_NOHUP_ERR_PIPE),
        ("nohup exit7 stderr", P_NOHUP_ERR_EXIT7),
        ("nohup null log", P_LOG_NH_NULL),
    ):
        raw(label, path, b"")

    raw("nohup append payload+tail",
        RUNROOT + "/nh_append/NOHUP.OUT", NOHUP_OLD + PAYLOAD + TAIL_PAYLOAD)
    norm_eq("nohup append notice", P_LOG_NH_APPEND, NOHUP_NOTICE)
    norm_eq("nohup tail notice", P_LOG_NH_TAIL, NOHUP_NOTICE)
    norm_eq("nohup create notice", P_LOG_NH_CREATE, NOHUP_NOTICE)
    norm_eq("nohup stdout-tty log", P_LOG_NH_TTYOUT,
            NOHUP_NOTICE + b"E\n")
    raw("nohup stdout-tty O", RUNROOT + "/nh_ttyout/NOHUP.OUT",
        guest_encode(b"O\n"))
    raw("nohup both-tty NOHUP.OUT", RUNROOT + "/nh_both/NOHUP.OUT",
        guest_encode(b"O3\nE3\n"))
    raw("nohup stderr-tty O file", P_NOHUP_OUT_STDERR,
        guest_encode(b"O2\n"))
    raw("nohup stderr-tty E NOHUP.OUT",
        RUNROOT + "/nh_stderr/NOHUP.OUT", guest_encode(b"E2\n"))
    norm_eq("nohup exit7 notice", P_LOG_NH_EXIT7, NOHUP_NOTICE)
    raw("nohup exit7 NOHUP.OUT", RUNROOT + "/nh_exit7/NOHUP.OUT",
        guest_encode(b"X\n"))
    norm_eq("nohup block HOME notice", P_LOG_NH_BLOCK, NOHUP_NOTICE)
    norm_eq("nohup block noHOME notice", P_LOG_NH_BLOCK2, NOHUP_NOTICE)
    raw("nohup block HOME untouched", RUNROOT + "/nh_home/NOHUP.OUT",
        HOME_OLD)
    st = run_cmd([a2m, "stat", run_card,
                  RUNROOT + "/nh_block/NOHUP.OUT"], allow_fail=True)
    note(st.returncode == 0 and b"type: directory" in st.stdout,
         "nohup block NOHUP.OUT remains directory")
    st = run_cmd([a2m, "stat", run_card,
                  RUNROOT + "/nh_block2/NOHUP.OUT"], allow_fail=True)
    note(st.returncode == 0 and b"type: directory" in st.stdout,
         "nohup block2 NOHUP.OUT remains directory")
    ls = run_cmd([a2m, "ls", run_card, RUNROOT + "/nh_null"]).stdout
    note(b"NOHUP.OUT" not in ls, "nohup FD_NULL dir has no NOHUP.OUT")
    raw("nohup pair stdout", P_NOHUP_OUT_PAIR, guest_encode(b"P\n"))
    raw("nohup pair stderr", P_NOHUP_ERR_PAIR, guest_encode(b"Q\n"))

    # time reports produced alongside raw payload files.
    report("time raw report", P_TIME_LOG_RAW)
    report("time pipe report", P_TIME_LOG_PIPE)
    report("time exit7 report", P_TIME_LOG_EXIT7)

    return fails


# --------------------------------------------------------------------------
# Independent model self-check
# --------------------------------------------------------------------------

def self_check_models():
    # Payload properties: LF/CR/CRLF/Apple-CR, blanks, binary bytes, long
    # records >255/512/1024, total >4 KiB, final unterminated line.
    assert len(PAYLOAD) > 4096
    assert b"\n" in PAYLOAD and b"\r" in PAYLOAD and b"\r\n" in PAYLOAD
    assert b"\x8d" in PAYLOAD and b"\x00" in PAYLOAD and b"\xff" in PAYLOAD
    assert b"\n\n" in PAYLOAD
    assert not PAYLOAD.endswith(b"\n")
    assert max(len(x) for x in PAYLOAD.replace(b"\r", b"\n").split(b"\n")) > 1024

    # nice grammar/clamp vectors.
    assert nice_num("10") == 10 and nice_num("+7") == 7
    assert nice_num("-20") == -20 and nice_num("0") == 0
    assert nice_num("999999999999") == NICE_LIMIT
    assert nice_num("-999999999999") == -NICE_LIMIT
    for bad in ("", "-", "+", "1x", "x", "--1", " 1"):
        assert nice_num(bad) is None
    assert nice_clamp(-21) == -20 and nice_clamp(-20) == -20
    assert nice_clamp(19) == 19 and nice_clamp(30) == 19
    assert nice_parse(["nice"]) == (10, 0)
    assert nice_parse(["-n", "5", "nice"]) == (5, 2)
    assert nice_parse(["-n5", "nice"]) == (5, 1)
    assert nice_parse(["-5", "nice"]) == (5, 1)
    assert nice_parse(["--5", "nice"]) == (-5, 1)
    assert nice_parse(["--", "-5"]) == (10, 1)
    assert nice_parse(["-n", "3", "-n", "5", "nice"]) == (5, 4)
    assert nice_parse(["-n"]) is None
    assert nice_parse(["-n", "x", "true"]) is None
    assert nice_parse(["-n", "5", "--help"]) is None
    assert nice_cli_help(["-h"]) and nice_cli_help(["--help", "x"])
    assert nice_cli_help(["-q", "--help"])
    assert not nice_cli_help(["--", "-h"])
    assert not nice_cli_help(["echo", "-h"])
    assert nice_spawn_err("-5") == b"nice: -5: Unknown error 085\n"

    # time option grammar and report validators.
    assert time_cli_model(["-h"]) == (0, b"", TIME_USAGE)
    assert time_cli_model(["--help"]) == (0, b"", TIME_USAGE)
    assert time_cli_model(["-x", "-h", "true"]) == (0, b"", TIME_USAGE)
    assert time_cli_model([]) == (2, b"", TIME_USAGE)
    assert time_cli_model(["-p"]) == (2, b"", TIME_USAGE)
    assert time_cli_model(["-pp", "true"]) == (2, b"", TIME_USAGE)
    assert time_cli_model(["-q", "true"]) == (2, b"", TIME_USAGE)
    assert time_cli_model(["-p", "true"]) == ("run", True, ["true"])
    assert time_cli_model(["--", "echo", "-p"]) == (
        "run", False, ["echo", "-p"])
    assert time_cli_model(["-"]) == ("run", False, ["-"])
    assert time_spawn_err("nosuch", True) == (
        127, b"", b"time: nosuch: command not found\n")
    assert time_spawn_err("/bin", False) == (
        126, b"", b"time: /bin: cannot execute\n")
    good_c = b"real 0.43  user 0.00  sys 0.00\n"
    assert time_validator_concise(good_c) == []
    assert time_validator_concise(b"real 0.43  user 0.00  sys 0.01\n")
    assert time_validator_concise(b"real 0.43  user 0.50  sys 0.00\n")
    good_p = b"real 2.61\nuser 0.13\nsys 0.00\n"
    assert time_validator_posix(good_p) == []
    assert time_validator_posix(b"real 0.00\nuser 0.00\nsys 0.00\n")

    # timeout duration/signal/option parsing and status model.
    assert timeout_parse_duration("1.5") == 90
    assert timeout_parse_duration("1.5s") == 90
    assert timeout_parse_duration("1.5m") == 5400
    assert timeout_parse_duration("1.5h") == 324000
    assert timeout_parse_duration("01") == 60
    assert timeout_parse_duration("0") == 0
    assert timeout_parse_duration("9999") == 9999 * 60
    for bad in ("", ".5", "1.", "1.55", "1.5x", "1sx", "10000", "-1", "1.5mm"):
        assert timeout_parse_duration(bad) is None, bad
    assert timeout_parse_sig("TERM") == 15
    assert timeout_parse_sig("term") == 15
    assert timeout_parse_sig("KILL") == 9
    assert timeout_parse_sig("HUP") == 1
    assert timeout_parse_sig("INT") == 2
    assert timeout_parse_sig("QUIT") == 3
    assert timeout_parse_sig("0") == 0 and timeout_parse_sig("255") == 255
    assert timeout_parse_sig("0255") == 255
    for bad in ("256", "0256", "-1", "+1", "15x", "STOP", ""):
        assert timeout_parse_sig(bad) is None, bad
    p = timeout_parse(["-fp", "-k", "0.1", "-s", "0",
                       "0.1", "sleep", "2"])
    assert p is not None and p["p"] and p["f"]
    assert p["k"] == 6 and p["s"] == 0 and p["duration"] == 6
    assert p["opers"] == ["0.1", "sleep", "2"]
    assert timeout_parse([]) is None
    assert timeout_parse(["5"]) is None
    assert timeout_parse(["-h", "5", "true"]) is None
    assert timeout_parse(["--help", "5", "true"]) is None
    assert timeout_parse(["-k1", "0.1", "sleep", "2"])["k"] == 60
    assert timeout_parse(["--", "5", "true"])["opers"] == ["5", "true"]
    assert timeout_parse(["5", "--", "echo", "hi"])["opers"] == [
        "5", "--", "echo", "hi"]
    q = timeout_parse(["0.1", "sleep", "2"])
    assert timeout_model_rc(q, timed_out=True, signaled=True) == 124
    qp = timeout_parse(["-p", "0.1", "sleep", "2"])
    assert timeout_model_rc(qp, timed_out=True, signaled=True) == 128
    assert timeout_model_rc(qp, child_rc=42) == 42
    assert timeout_spawn_err("nosuch", True) == (
        127, b"", b"timeout: nosuch: not found\n")
    assert timeout_spawn_err("/bin", False) == (
        126, b"", b"timeout: /bin: cannot execute\n")

    # nohup optionless contract and maux text wire format.
    assert nohup_model([]) == (2, b"", NOHUP_USAGE)
    assert nohup_model(["echo", "A"]) == (0, "echo", ["A"])
    assert nohup_spawn_err("nosuch", True) == b"nohup: nosuch: not found\n"
    assert nohup_spawn_err("/bin", False) == b"nohup: /bin: cannot execute\n"
    assert NOHUP_NOTICE == b"nohup: appending output to nohup.out\n\n"
    raw = guest_encode(b"A\tB\n%\n")
    assert all(b >= 0x80 for b in raw) and 0x8D in raw
    assert guest_norm(raw) == b"A\tB\n%\n"
    assert guest_encode(b"O\n") == b"\xcf\x8d"



# --------------------------------------------------------------------------
# Cardless structural stage
# --------------------------------------------------------------------------

def cardless_check():
    """Validate tracked wiring, models, matrix and KNOWN labels without a card."""
    checks = []

    def ck(cond, name, detail=""):
        checks.append((name, bool(cond), detail))

    suite = Path(__file__).resolve()
    host_sh = ROOT / "scripts" / "test-host-scripts.sh"
    trunk = ROOT / "scripts" / "test-trunk-ci.sh"
    for path in (suite, host_sh, trunk):
        ck(path.is_file(), "tracked file present: %s" % path.name, str(path))
    hs = host_sh.read_text(encoding="utf-8", errors="replace") \
        if host_sh.is_file() else ""
    tr = trunk.read_text(encoding="utf-8", errors="replace") \
        if trunk.is_file() else ""
    src = suite.read_text(encoding="utf-8", errors="replace") \
        if suite.is_file() else ""
    hook = "scripts/test-a2-3203-cmd-opt.py"
    ck(hook in hs, "test-host-scripts.sh wires A2-3203 suite")
    ck(hook in tr, "test-trunk-ci.sh wires A2-3203 suite")
    ck(hs.count(hook) == 1, "test-host-scripts.sh has one A2-3203 hook")
    ck(tr.count(hook) == 1, "test-trunk-ci.sh has one A2-3203 hook")
    ck("--cardless" in src, "suite declares --cardless mode")
    ck("A2-3203" in tr and "--host-only" in tr,
       "trunk host-only carries A2-3203 hook")
    for marker in ("vrEmu6502", "a2minix", "os" + os.sep + "maux",
                   "KNOWN DEFECT", "A2-775", "A2-3285"):
        ck(marker in src, "suite marker: %s" % marker)
    # Models and the matrix must build without card/a2minix/simulator.
    model_err = ""
    try:
        self_check_models()
        build_cases()
    except SystemExit as exc:
        model_err = "model self-check exited rc=%r" % (exc.code,)
    except Exception as exc:  # pragma: no cover - structural failure detail
        model_err = "%s: %s" % (type(exc).__name__, exc)
    ck(not model_err, "independent model vectors self-check", model_err)
    by_id = {c.cid: c for c in CASES}
    counts = {t: sum(1 for c in CASES if c.tool == t) for t in TOOLS}
    ck(len(CASES) > 0 and all(counts[t] > 0 for t in TOOLS),
       "all four tools have matrix cases",
       " ".join("%s=%d" % (t, counts[t]) for t in TOOLS))
    ck(all(isinstance(c.rc, int) for c in CASES),
       "every case pins one exact integer rc")
    ck(("rc_" + "allowed") not in {f.name for f in dataclasses.fields(Case)},
       "case schema has no multi-status allowance")
    bad_notes = [c.cid for c in CASES if not c.note.strip()]
    ck(not bad_notes, "every case carries a note", ",".join(bad_notes[:5]))
    kd_expect = (
        ("nice_clamp_upper30", "A2-775"),
        ("nice_clamp_upper_huge", "A2-775"),
        ("nice_notfound", "A2-3285"),
        ("nice_noexec_abs", "A2-3285"),
        ("nohup_tty_block_home", "A2-3285"),
        ("nohup_tty_block_nohome", "A2-3285"),
    )
    for cid, ref in kd_expect:
        note = by_id[cid].note if cid in by_id else ""
        ck(cid in by_id and "KNOWN DEFECT" in note and ref in note,
           "known-defect label with %s on %s" % (ref, cid), note)
    ck(by_id.get("nice_clamp_upper30") is not None
       and by_id["nice_clamp_upper30"].rc == 128
       and by_id["nice_clamp_upper30"].out == b"19\n",
       "upper clamp pins observed out 19 + rc 128")
    ck(by_id.get("nice_clamp_upper_huge") is not None
       and by_id["nice_clamp_upper_huge"].rc == 128
       and by_id["nice_clamp_upper_huge"].out == b"19\n",
       "huge upper clamp pins observed out 19 + rc 128")
    # No exact binary size/hash enforcement or host-tool oracle in source.
    body = "\n".join(src.splitlines()[1:])  # skip interpreter shebang
    ck(not re.search(r"\bPINNED\b", body),
       "no exact binary pin table in suite")
    ck(not re.search(r"\b" + "rc_" + "allowed" + r"\b", body),
       "no multi-rc allowance in suite")
    ck(not re.search(r"\b[0-9a-f]{64}\b", body),
       "no hard-coded 64-hex binary hashes in suite")
    ck(not re.search(r"rc" + r"\s*=\s*None", body),
       "no unpinned None-rc case")
    bad_patterns = [
        ("usr-bin-path", re.compile("/usr/" + "bin/")),
        ("which-lookup", re.compile("shutil" + r"\.which\b")),
        ("system-shell", re.compile("os" + r"\.system\(")),
        ("host-tool-subprocess", re.compile(
            "subprocess" + r"\.(?:run|call|check_output)\(\s*\[[^\]]*"
            r"['\"](?:nice|nohup|time|timeout)['\"]")),
    ]
    for label, rx in bad_patterns:
        ck(not rx.search(body), "no host-tool oracle marker: %s" % label)
    syntax_ok = True
    detail = ""
    if suite.is_file():
        try:
            compile(src, str(suite), "exec")
        except SyntaxError as exc:
            syntax_ok = False
            detail = str(exc)
    ck(syntax_ok, "suite script syntax clean", detail)
    # Re-run build_cases fresh for the printed count even if a check failed.
    case_total = len(CASES)
    counts_txt = " ".join("%s=%d" % (t, counts[t]) for t in TOOLS)
    failed = 0
    for name, ok, detail in checks:
        if ok:
            print("ok   structure %s" % name)
        else:
            failed += 1
            print("FAIL structure %s %s" % (name, detail))
    if failed:
        print("A2-3203: FAIL (%d structural failures, cardless)" % failed)
        return 1
    print("A2-3203 known defects pinned:")
    for ref, text in KNOWN_DEFECTS:
        print("  KNOWN DEFECT (%s): %s" % (ref, text))
    print("A2-3203 matrix: %d cases: %s" % (case_total, counts_txt))
    print("A2-3203: PASS (cardless structural stage, 0 MAME boots; "
          "%d checks; %d pinned cases: %s; shipped-binary stage needs "
          "the workstation card)" % (len(checks), case_total, counts_txt))
    return 0


def main():
    ap = argparse.ArgumentParser(
        description="A2-3203 shipped 65C02 nice/nohup/time/timeout "
                    "option/IO suite (cardless structural fallback)")
    ap.add_argument("--cardless", action="store_true",
                    help="run structural/model checks only (no card boot)")
    ap.add_argument("--card", help="workstation card HDV (default: "
                    "A2_3203_HDV or build/disks/maux-direct-workstation.hdv)")
    args = ap.parse_args()
    global CARD
    if args.card:
        CARD = Path(args.card)
    if args.cardless:
        return cardless_check()
    if args.card and (not CARD.is_file() or CARD.stat().st_size == 0):
        fail("workstation card missing/empty: %s" % CARD)
    if not CARD.is_file() or CARD.stat().st_size == 0:
        print("A2-3203: workstation card not present in this checkout: %s" %
              CARD)
        print("A2-3203: running cardless structural stage; build the card "
              "with scripts/build-direct-workstation-image.sh for the "
              "shipped-binary stage")
        return cardless_check()
    card_sha = hashlib.sha256(CARD.read_bytes()).hexdigest()
    a2m = ensure_a2minix()
    print("A2-3203 card: %s sha256=%s" % (CARD, card_sha))
    print("A2-3203 binaries:")
    bins = check_card_tools(a2m, CARD)
    if len(bins) != len(TOOLS):
        fail("not all shipped tools extracted")
    self_check_models()
    print("A2-3203 oracle: independent model vectors self-check PASS")
    build_cases()
    counts = {}
    for c in CASES:
        if c.tool not in TOOLS:
            fail("unknown tool in case %s: %s" % (c.cid, c.tool))
        counts[c.tool] = counts.get(c.tool, 0) + 1
    tmp_base = ROOT / "build" / "tmp"
    tmp_base.mkdir(parents=True, exist_ok=True)
    tmp = Path(tempfile.mkdtemp(prefix="a2-3203-", dir=str(tmp_base)))
    try:
        sim, sp = compile_sim(tmp)
        chunks = chunk_cases(CASES)
        print("A2-3203 matrix: %d cases in %d msh chunks: %s" % (
            len(CASES), len(chunks),
            " ".join("%s=%d" % (t, counts.get(t, 0)) for t in TOOLS)))
        run_card = run_guest(a2m, CARD, sim, sp, tmp, chunks)
        total_fails, total_ran = verify_chunks(a2m, run_card, chunks)
        total_fails += verify_artifacts(a2m, run_card)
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
        after_card_sha = hashlib.sha256(CARD.read_bytes()).hexdigest()
        if after_card_sha != card_sha:
            total_fails += 1
            print("FAIL [sim] source card was modified")
        if total_fails:
            print("A2-3203: FAIL (%d checks, %d cases on card)" % (
                total_fails, total_ran))
            return 1
        print("A2-3203: PASS (%d cases/1 boot; shipped "
              "/bin/{nice,nohup,time,timeout} on %s) (%s)" % (
                  total_ran, CARD,
                  " ".join("%s=%d" % (t, counts.get(t, 0)) for t in TOOLS)))
        return 0
    finally:
        shutil.rmtree(str(tmp), ignore_errors=True)


if __name__ == "__main__":
    try:
        sys.exit(main())
    except Exception as exc:
        print("A2-3203: FAIL: %s" % exc)
        if os.environ.get("A2_3203_DEBUG"):
            raise
        sys.exit(1)
