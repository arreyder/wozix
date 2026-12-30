#!/usr/bin/env python3
"""A2-3103: deterministic HOST option/edge-case suite for the SHIPPED 65C02
/bin/{ps,kill,sleep,whoami} binaries extracted from the maux direct
workstation card (build/disks/maux-direct-workstation.hdv).

No host-GNU mocks: the actual shipped 65C02 binaries run under
os/maux/direct/test/cmdsim_a2_3103.c (vrEmu6502 + $FF00 syscall shim, host
gcc build), with maux's startup ABI (argc $0200, argv pointers $0201,
high-bit strings $0300+).  The C tool (whoami) gets the libc startup wrapper
that clears bit 7 of argv; assembly liba tools (ps, kill, sleep) see the raw
high-bit argv.  Every case compares exact stdout bytes, exact stderr bytes,
the guest exit status, and (where behavior depends on syscalls) the exact
semantic syscall log from the harness.

Coverage:
  * ps: process-table traversal over slots 1..47 (unused/skipped slots, slot
    0 not listed, state letters R/S/Z/T and out-of-range '-'), PID/BANK/PPID
    column formatting, signed NI values -20..19 and the "  -" refusal (op 7
    error/out-of-range pid), basic header, ignored extra args, argv JOIN
    validation (argc 0/128/255, pointer lo/hi, printable polarity/control/DEL,
    empty/trailing/leading spaces, all-spaces fallback, 63-char truncation,
    malformed later argv cut short), pathname-tag fallback BASENAME
    (slash/last component, trailing slash, empty tag, high/low polarity,
    width truncation), PSTAT mode-0 skip and mode-1/2 errors, TTYGEO width
    clamp 8..63 (cols 0/18/22/24/30/31/40/80/85/86/255, rows ignored),
    truncation then trailing-space trim / empty fallback, empty table.
  * kill: -l list ignoring extra operands; usage errors (no args, no pids,
    malformed -s names/numbers, -HUP, -sTERM, --, --help, -); pid parse
    boundaries 0/47/48/255/256/300/leading zeros/long strings and full
    operand echo in diagnostics; exact "no such process"/"cannot kill"/"bad
    pid" text; error ordering; mixed success/failure exit statuses (0/1/2);
    default TERM 15, -9, -s names case-insensitive, numeric -s 0..255,
    signal 0 liveness probe, root-tier refusal (parent 0), unused/zombie
    refusal (zombie checked before parent), stopped/blocked targets, repeat
    kill in one invocation (first success turns target zombie), kill events.
    The harness SYS_KILL shim models the default-termination/error/liveness
    subset of maux kernel PRC_KILL (third_party/src/maux/src/kernel/
    procspawn2.s PRC_KILL and third_party/src/maux/inc/sc.proc.equ SYS_KILL
    note, pinned maux 599db10; trap dispositions and the self-pid lane are
    not modeled); these cases verify /bin/kill's operand/signal parsing,
    SYS_KILL error-code-to-diagnostic mapping and exit-status aggregation
    against that documented policy, not kernel enforcement of the policy.
  * sleep: usage errors and exit status 1 (empty/missing/extra args,
    non-digits, signs, whitespace, 10000+, leading-zero overflow), exact
    decimal parse boundaries 0000/00042/9999/leading-zero padding, target
    arithmetic now + N*60 with 32-bit wrap, mouse (mode 1) and Mockingboard
    (mode 2) tick sources, COOP/mode 0 refusal, SLPUNTIL ERR_NOSYS/ERR_INTR/
    other errors, tick syscall failure (tick-fail), and exact diagnostics.
    The pre-fix shipped PARSESECS 16-bit wrap operands (65536 -> 0, 65537
    -> 1, 70000 -> 4464, 70001 -> 4465, 75535 -> 9999, 655360000000 -> 0)
    are KNOWN-WRONG XFAIL tied to defect SLEEP-PARSESECS-16BIT-WRAP in
    docs/BACKLOG.md: each case accepts either the correct rejection (usage
    rc 1) or the exact pinned shipped wrap, and fails any third behavior.
  * whoami: usage exit 2 for operands/flags/-- forms; libc text encoding;
    /etc/passwd lookup by effective uid (root/bin/apple, duplicate uid first
    wins, comments/blank/malformed lines skipped, CRLF, ID length/value
    limits, 23-char name truncation, 2047-byte slurp cap), missing/empty/
    directory/unmatched fallback to numeric uid, `--` accepted, and
    A2-3519 SYS_CRED op 0/1 failure fail-closed (stderr diagnostic, exit 1,
    no partial uid, no /etc/passwd lookup, never root).

Provenance: the four binaries are extracted from the staged card via
build/tools/a2minix; their sizes and SHA-256 digests are printed as
provenance, and each card binary is compared byte-for-byte against the
worktree build output (failing closed in gate/card mode when that build
output is missing or differs).  The behavioral cases, not hard-coded hash
pins, judge the binaries.  ps, kill and sleep are the patched maux assembly
builds; whoami is the LLVM-MOS build.  A bare invocation with no card,
--card, --bin-dir or A2_3103_HDV reports SKIP (never PASS) and exits 2 after
structural checks; an explicitly requested missing card/bin-dir is a setup
failure (rc 2), never a pass.  Gate callers invoke the suite after the card
build with an explicit --card <staged card> so a missing card fails closed.

Usage: test-a2-3103-cmd-sim.py [--card HDV] [--bin-dir DIR] [--keep]
"""
import argparse
import hashlib
import os
import shutil
import subprocess
import sys
import tempfile
from dataclasses import dataclass, field
from pathlib import Path
from typing import Dict, Iterable, List, Optional, Sequence, Tuple

ROOT = Path(__file__).resolve().parent.parent
TOOLS = ("ps", "kill", "sleep", "whoami")
CARD_CANDIDATES = (ROOT / "build" / "disks" / "maux-direct-workstation.hdv",)
DEFAULT_CYCLES = 20_000_000
KNOWN_BUG_SLEEP_PARSESECS = "SLEEP-PARSESECS-16BIT-WRAP"
BUILD_PATHS = {
    "ps": ROOT / "third_party" / "src" / "maux-patched" / "build" / "ps.bin",
    "kill": ROOT / "third_party" / "src" / "maux-patched" / "build" / "kill.bin",
    "sleep": ROOT / "third_party" / "src" / "maux-patched" / "build" / "sleep.bin",
    "whoami": ROOT / "build" / "bin" / "maux-llvm" / "whoami.bin",
}

CR = 0x8D
A0 = 0xA0
DELHI = 0x7F


# ---------------------------------------------------------------------------
# encoding and shared text helpers
# ---------------------------------------------------------------------------
def hb(s) -> bytes:
    if isinstance(s, str):
        s = s.encode("latin1")
    return bytes((b | 0x80) for b in s)


def hi(s) -> bytes:
    return hb(s) + bytes([CR])


def text_encode(data: bytes) -> bytes:
    """rw.c write(1/2) maux text mode: LF -> $8D, then bit 7 set."""
    return bytes(((0x0D if b == 0x0A else b) | 0x80) for b in data)


def guest_arg_bytes(a) -> bytes:
    if isinstance(a, bytes):
        return a
    return str(a).encode("latin1")


def staged_arg(a) -> bytes:
    return bytes((b | 0x80) for b in guest_arg_bytes(a))


def arg_text(a) -> bytes:
    return bytes((b & DELHI) for b in guest_arg_bytes(a))


PS_HEADER = hi(" PID S BANK PPID  NI COMMAND")
KILL_USAGE = hi("usage: kill [-s name | -signo] pid ... | kill -l")
KILL_LIST = hi("HUP INT QUIT KILL TERM")
SLEEP_USAGE = hi("usage: sleep SECONDS")
SLEEP_TICKFAIL = hi("sleep: tick syscall failed")
SLEEP_NOTICK = hi("sleep: no timer (needs a mouse card or Mockingboard)")
WHOAMI_USAGE = text_encode(b"usage: whoami\n")
WHOAMI_CRED_ERR = text_encode(b"whoami: cannot read credentials\n")

STATETAB = (0xAD, 0xD2, 0xD2, 0xD3, 0xDA, 0xD4)


# ---------------------------------------------------------------------------
# fast pure-Python oracles for the shipped 65C02 programs
# ---------------------------------------------------------------------------
def prcol(v: int, width: int) -> bytes:
    digits = str(v & 0xFF).encode("ascii")
    pad = max(0, width - len(digits))
    return b"\xa0" * pad + hb(digits)


def prhex2(v: int) -> bytes:
    return hb("%02X" % (v & 0xFF))


def prnice(nice: int, cred_fail: bool, pid: int) -> bytes:
    if cred_fail or pid >= 48:
        return hb("  -")
    a = nice & 0xFF
    if a < 0x80:
        return prcol(a, 3)
    ab = ((a ^ 0xFF) + 1) & 0xFF
    pre = b"\xa0" if ab < 10 else b""
    return pre + hb("-") + prcol(ab, 1)


def trim_cmd(out: bytearray) -> Optional[bytes]:
    while out and (out[-1] & DELHI) == 0x20:
        out.pop()
    if not out:
        return None
    return bytes(out)


def join_cmd(blk: bytes, cmdw: int) -> Optional[bytes]:
    if len(blk) < 320:
        blk = blk + bytes(320 - len(blk))
    argc = blk[0]
    if argc == 0 or argc >= 128:
        return None
    pos = 0
    out = bytearray()
    argi = 0
    while True:
        if blk[1 + 2 * argi] != pos or blk[2 + 2 * argi] != 3:
            return None
        while True:
            if pos >= 64:
                return trim_cmd(out)
            raw = blk[0x100 + pos]
            if raw == 0:
                pos += 1
                argi += 1
                if argi >= argc:
                    return trim_cmd(out)
                if len(out) >= cmdw:
                    return trim_cmd(out)
                out.append(A0)
                break
            masked = raw & DELHI
            if masked < 0x20 or masked >= 0x7F:
                return None
            if len(out) >= cmdw:
                return trim_cmd(out)
            out.append(raw)
            pos += 1


def basename_cmd(tag: bytes, cmdw: int) -> bytes:
    pth_len = len(tag)
    if pth_len >= 65:
        pth_len = 64
    pth = bytes([pth_len]) + bytes(tag[:pth_len])
    x = pth_len
    while x != 0 and (pth[x] & DELHI) != 0x2F:
        x -= 1
    lim = cmdw - 1
    out = bytearray([0xA8])
    while len(out) < lim:
        x += 1
        if x == pth_len:
            out.append(pth[x])
            continue
        if x > pth_len:
            break
        out.append(pth[x])
    out.append(0xA9)
    return bytes(out)


@dataclass
class Proc:
    slot: int
    pid: int
    state: int
    bank: int
    parent: int
    nice: int = 0
    block: Optional[bytes] = None
    tag: Optional[bytes] = None
    err_modes: Tuple[int, ...] = ()


def fixture_opts(
    procs: Sequence[Proc] = (),
    ttygeo: Optional[Tuple[int, int]] = None,
    tick: Optional[Tuple[int, int]] = None,
    tick_fail: bool = False,
    slp: Optional[str] = None,
    cred: Optional[Tuple[int, int]] = None,
    cred_fail_ops: Sequence[int] = (),
) -> List[str]:
    opts: List[str] = []
    for p in procs:
        opts += ["--proc", "%d:%d:%d:%d:%d:%d" %
                 (p.slot, p.pid, p.state, p.bank, p.parent, p.nice)]
        if p.block is not None:
            opts += ["--pstat-block", "%d=%s" % (p.slot, p.block.hex())]
        if p.tag is not None:
            opts += ["--pstat-tag", "%d=%s" % (p.slot, p.tag.hex())]
        for m in p.err_modes:
            opts += ["--pstat-error", "%d:%d" % (m, p.slot)]
    if ttygeo is not None:
        cols, rows = ttygeo
        opts += ["--ttygeo", "%dx%d" % (cols, rows)]
    if tick is not None:
        opts += ["--tick", "%d:%d" % tick]
    if tick_fail:
        opts += ["--tick-fail"]
    if slp is not None:
        opts += ["--slp", slp]
    if cred is not None:
        opts += ["--cred", "%d:%d" % cred]
    for op in cred_fail_ops:
        opts += ["--cred-fail-op", str(op)]
    return opts


def argv_block(strings: Sequence, argc: Optional[int] = None,
               ptr_override: Optional[Dict[int, Tuple[int, int]]] = None,
               offset: int = 0x100) -> bytes:
    """Build a 320-byte $0200-$033F block with spawn's pointer layout.

    strings are raw bytes/str placed NUL-terminated from block+offset.  The
    default pointer for argv[i] is the absolute $0300+relative address.
    """
    blk = bytearray(320)
    pos = 0
    ptrs: List[Tuple[int, int]] = []
    for s in strings:
        if isinstance(s, str):
            s = s.encode("latin1")
        addr = 0x0200 + offset + pos
        ptrs.append((addr & 0xFF, (addr >> 8) & 0xFF))
        end = offset + pos + len(s)
        if end > len(blk):
            raise ValueError("argv block strings exceed 64 bytes")
        blk[offset + pos:end] = s
        pos += len(s)
        blk[offset + pos] = 0
        pos += 1
    n = len(strings) if argc is None else argc
    blk[0] = n & 0xFF
    for i, (lo, hi) in enumerate(ptrs):
        if ptr_override and i in ptr_override:
            lo, hi = ptr_override[i]
        blk[1 + 2 * i] = lo
        blk[2 + 2 * i] = hi
    return bytes(blk)


def raw_block(argc: int, ptrs: Sequence[Tuple[int, int]], data: bytes,
              offset: int = 0x100) -> bytes:
    blk = bytearray(320)
    blk[0] = argc & 0xFF
    for i, (lo, hi) in enumerate(ptrs):
        blk[1 + 2 * i] = lo & 0xFF
        blk[2 + 2 * i] = hi & 0xFF
    end = offset + len(data)
    if end > len(blk):
        raise ValueError("raw block data too large")
    blk[offset:end] = data
    return bytes(blk)


def ps_cmd_width(ttygeo: Optional[Tuple[int, int]]) -> int:
    if ttygeo is None:
        return 63
    cols = ttygeo[0] & 0xFF
    if cols < 22:
        return 8
    diff = cols - 22
    if diff < 8:
        return 8
    if diff >= 64:
        return 63
    return diff


def ps_model(procs: Sequence[Proc], ttygeo: Optional[Tuple[int, int]] = None,
             cred_fail: bool = False) -> Tuple[int, bytes, bytes, List[str]]:
    by_slot = {p.slot: p for p in procs}
    cmdw = ps_cmd_width(ttygeo)
    out = bytearray(PS_HEADER)
    events: List[str] = []
    for slot in range(1, 48):
        p = by_slot.get(slot)
        if p is not None and 0 in p.err_modes:
            continue
        state = p.state if p is not None else 0
        if state == 0:
            continue
        pid = p.pid if p is not None else 0
        bank = p.bank if p is not None else 0
        parent = p.parent if p is not None else 0
        out += prcol(pid, 4)
        out += b"\xa0"
        out += bytes([STATETAB[state if state < 6 else 0]])
        out += b"\xa0\xa0\xa0"
        out += prhex2(bank)
        out += b"\xa0"
        out += prcol(parent, 4)
        out += b"\xa0"
        nice_p = by_slot.get(pid)
        nice_v = nice_p.nice if nice_p is not None else 0
        if cred_fail:
            events.append("cred op=7 a=%d b=0 result=0xE2" % pid)
        elif pid >= 48:
            events.append("cred op=7 a=%d b=0 result=0xE1" % pid)
        else:
            events.append("cred op=7 a=%d b=0 result=ok val=%d" %
                          (pid, nice_v & 0xFF))
        out += prnice(nice_v, cred_fail, pid)
        out += b"\xa0"
        if state == 4:
            cmd = hb("<defunct>")
        elif parent == 0:
            cmd = hb("[init]") if pid == 1 else hb("[idle]")
        else:
            cmd = None
            if p is not None and 1 not in p.err_modes:
                cmd = join_cmd(p.block if p.block is not None else bytes(320),
                               cmdw)
            if cmd is None:
                if p is not None and p.tag is not None and 2 not in p.err_modes:
                    cmd = basename_cmd(p.tag, cmdw)
                else:
                    cmd = hb("?")
        out += cmd
        out += bytes([CR])
    return 0, bytes(out), b"", events


def parse_pid8(text: bytes) -> Optional[int]:
    if not text:
        return None
    value = 0
    for b in text:
        if b < 0x30 or b > 0x39:
            return None
        value = value * 10 + (b - 0x30)
        if value > 255:
            return None
    return value


KILL_SIGS = {
    b"hup": 1, b"int": 2, b"quit": 3, b"kill": 9, b"term": 15,
}


def match_sig(text: bytes) -> Optional[int]:
    if text and 0x30 <= text[0] <= 0x39:
        return parse_pid8(text)
    return KILL_SIGS.get(text.lower())


def kill_model(args: Sequence, procs: Sequence[Proc] = ()
               ) -> Tuple[int, bytes, bytes, List[str]]:
    raw = [guest_arg_bytes(a) for a in args]
    st = [staged_arg(a) for a in args]
    tx = [arg_text(a) for a in args]
    if not args:
        return 2, b"", KILL_USAGE, []
    out = bytearray()
    err = bytearray()
    events: List[str] = []
    table: Dict[int, Dict[str, int]] = {
        p.slot: {"state": p.state, "parent": p.parent} for p in procs
    }
    signo = 15
    errflag = 0
    npids = 0
    pidx = 0
    if tx[0].startswith(b"-"):
        if tx[0] == b"-l":
            return 0, KILL_LIST, b"", []
        if tx[0] == b"-s":
            if len(args) < 2:
                return 2, b"", KILL_USAGE, []
            sig = match_sig(tx[1])
            if sig is None:
                return 2, b"", KILL_USAGE, []
            signo = sig
            pidx = 2
        else:
            pv = parse_pid8(tx[0][1:])
            if pv is None:
                return 2, b"", KILL_USAGE, []
            signo = pv
            pidx = 1

    def sys_kill(pid: int, sig: int) -> Tuple[str, int]:
        if pid == 0 or pid >= 48 or pid not in table:
            return "E7", 0
        ent = table[pid]
        if ent["state"] == 0 or ent["state"] == 4:
            return "E7", ent["state"]
        if ent["parent"] == 0:
            return "E1", ent["state"]
        if sig == 0:
            return "ok", ent["state"]
        ent["state"] = 4
        return "ok", 4

    for idx in range(pidx, len(args)):
        pv = parse_pid8(tx[idx])
        if pv is None:
            err += hb("kill: ") + st[idx] + hb(": bad pid") + bytes([CR])
            errflag = 1
            continue
        npids += 1
        res, after = sys_kill(pv, signo)
        if res == "ok":
            events.append("kill pid=%d signo=%d result=ok state=%d" %
                          (pv, signo, after))
        else:
            code = 0xE7 if res == "E7" else 0xE1
            events.append("kill pid=%d signo=%d result=0x%02X state=%d" %
                          (pv, signo, code, after))
            err += hb("kill: ") + st[idx]
            if res == "E7":
                err += hb(": no such process") + bytes([CR])
            else:
                err += hb(": cannot kill") + bytes([CR])
            errflag = 1
    if npids == 0:
        err += KILL_USAGE
        return 2, bytes(out), bytes(err), events
    return errflag, bytes(out), bytes(err), events


def sleep_model(args: Sequence, tick_mode: int = 1, tick_count: int = 0,
                slp: str = "ok", tick_fail: bool = False
                ) -> Tuple[int, bytes, bytes, List[str]]:
    def usage():
        return 1, b"", SLEEP_USAGE, []

    if len(args) != 1:
        return usage()
    eff = [b & DELHI for b in guest_arg_bytes(args[0])]
    if not eff:
        return usage()
    # PARSESECS does 16-bit MUL10SECS/add arithmetic and checks MAXSECS
    # after each wrapped step, and refuses a 256th digit when Y wraps to 0.
    secs = 0
    ndigits = 0
    for b in eff:
        if b < 0x30 or b > 0x39:
            return usage()
        secs = (secs * 10 + (b - 0x30)) & 0xFFFF
        if secs > 9999:
            return usage()
        ndigits += 1
        if ndigits >= 256:
            return usage()
    events: List[str] = []
    if tick_fail:
        events.append("tick mode=%d count=%d result=0x%02X" %
                      (tick_mode, tick_count, 0xE2))
        return 1, b"", SLEEP_TICKFAIL, events
    events.append("tick mode=%d count=%d result=ok" % (tick_mode, tick_count))
    target = (tick_count + secs * 60) & 0xFFFFFFFF
    if tick_mode not in (1, 2):
        e = 0xE2
    elif slp == "nosys":
        e = 0xE2
    elif slp == "intr":
        e = 0xE8
    elif slp == "err":
        e = 0xE1
    else:
        e = 0
    if not e:
        events.append("slpuntil target=%d result=ok" % target)
        return 0, b"", b"", events
    events.append("slpuntil target=%d result=0x%02X" % (target, e))
    if e == 0xE8:
        return 1, b"", b"", events
    return 1, b"", SLEEP_NOTICK, events


def pwd_pp_id(field: bytes) -> Optional[int]:
    if len(field) < 1 or len(field) > 5:
        return None
    v = 0
    for b in field:
        if b < 0x30 or b > 0x39:
            return None
        v = v * 10 + (b - 0x30)
    if v > 65535:
        return None
    return v


def pwd_find_uid(data: bytes, uid: int) -> Optional[bytes]:
    data = data[:2047]
    i = 0
    n = len(data)
    while i < n:
        eol = data.find(b"\n", i)
        if eol < 0:
            eol = n
        line = data[i:eol]
        i = eol + 1
        if not line or line[0] in (0x23, 0x0D, 0x0A):
            continue
        fields = line.split(b":")
        if len(fields) < 4:
            continue
        name = fields[0]
        if not name:
            continue
        u = pwd_pp_id(fields[2])
        g = pwd_pp_id(fields[3])
        if u is None or g is None:
            continue
        if u == uid:
            return name[:23]
    return None


def whoami_model(args: Sequence, uid: int = 0, passwd: Optional[bytes] = None,
                 passwd_is_dir: bool = False, cred_fail_ops: Sequence[int] = ()
                 ) -> Tuple[int, bytes, bytes, List[str]]:
    eff = [arg_text(a) for a in args]
    i = 0
    ops = 0
    user: Optional[bytes] = None
    while i < len(eff):
        a = eff[i]
        if a == b"--":
            i += 1
            break
        if a.startswith(b"-") and len(a) > 1:
            return 2, b"", WHOAMI_USAGE, []
        break
    while i < len(eff):
        if ops == 0:
            user = eff[i]
        ops += 1
        i += 1
    if ops > 1 or user is not None:
        return 2, b"", WHOAMI_USAGE, []

    fails = set(cred_fail_ops)
    events: List[str] = []

    # A2-3519: maux_getcred stops at the first failed op (no fallback root).
    low = 0
    high = 0
    for op in (0, 1):
        if op in fails:
            events.append("cred op=%d a=0 b=0 result=0xE2" % op)
            return 1, b"", WHOAMI_CRED_ERR, events
        val = (uid >> (8 * op)) & 0xFF
        events.append("cred op=%d a=0 b=0 result=ok val=%d" % (op, val))
        if op == 0:
            low = val
        else:
            high = val
    got_uid = low | (high << 8)
    name = None
    if passwd is not None and not passwd_is_dir:
        events.append("open path=/etc/passwd result=ok")
        name = pwd_find_uid(passwd, got_uid)
    else:
        events.append("open path=/etc/passwd result=0x44")
    if name is not None:
        return 0, text_encode(name + b"\n"), b"", events
    return 0, text_encode(str(got_uid).encode() + b"\n"), b"", events


# ---------------------------------------------------------------------------
# guest runner and checks
# ---------------------------------------------------------------------------
@dataclass
class Result:
    rc: int
    out: bytes
    err: bytes
    events: List[str]
    exit_line: str
    harness_stderr: bytes

    def __iter__(self):
        yield self.rc
        yield self.out
        yield self.err
        yield self.events


class Guest:
    def __init__(self, harness: Path, bindir: Path, tmp: Path):
        self.harness = harness
        self.bindir = bindir
        self.tmp = tmp
        self.n = 0
        self.checks = 0
        self.xfails = 0

    def run(self, tool: str, args: Sequence = (), files: Optional[Dict] = None,
            dirs: Iterable[str] = (), stdin: bytes = b"",
            opts: Sequence[str] = (), max_cycles: int = DEFAULT_CYCLES
            ) -> Result:
        self.n += 1
        d = self.tmp / ("c%d" % self.n)
        d.mkdir()
        inp = d / "in"
        out = d / "out"
        err = d / "err"
        log = d / "log"
        if isinstance(stdin, str):
            stdin = stdin.encode("latin1")
        inp.write_bytes(stdin)
        cmd: List = [self.harness, self.bindir / tool, inp, out, err,
                     str(max_cycles), "--log", log]
        for a in [tool] + list(args):
            cmd += ["--arg", guest_arg_bytes(a)]
        for name, data in (files or {}).items():
            # Guest paths like /etc/passwd may contain '/'; the host fixture
            # file is flat, the guest name is passed verbatim via --rfile.
            safe = str(name).replace("/", "_").lstrip("_") or "file"
            p = d / ("r_" + safe)
            p.write_bytes(data)
            cmd += ["--rfile", "%s=%s" % (name, p)]
        for name in dirs:
            cmd += ["--dir", str(name)]
        cmd += list(opts)
        bcmd = [c if isinstance(c, bytes) else os.fsencode(str(c)) for c in cmd]
        r = subprocess.run(bcmd, capture_output=True, timeout=120)
        if b"unimplemented syscall" in r.stderr:
            raise AssertionError("%s %r: unimplemented syscall stderr=%r" %
                                 (tool, args, r.stderr[:400]))
        if r.returncode == 125:
            raise AssertionError("%s %r: harness failure rc=125 stderr=%r" %
                                 (tool, args, r.stderr[:400]))
        if r.returncode == 124:
            raise AssertionError("%s %r: guest cycle timeout (124) stderr=%r" %
                                 (tool, args, r.stderr[-200:]))
        ob = out.read_bytes() if out.exists() else b""
        eb = err.read_bytes() if err.exists() else b""
        events: List[str] = []
        exit_line = ""
        if log.exists():
            lines = log.read_text(errors="replace").splitlines()
            if lines and lines[-1].startswith("exit status="):
                exit_line = lines[-1]
                events = lines[:-1]
            else:
                events = lines
        if exit_line and r.returncode != 124:
            if not exit_line.startswith("exit status=%d " % r.returncode):
                raise AssertionError("%s %r: log exit line %r != rc %d" %
                                     (tool, args, exit_line, r.returncode))
        self.checks += 1
        return Result(r.returncode, ob, eb, events, exit_line, r.stderr)


CASES = []


def case(name: str, tool: str):
    def deco(fn):
        CASES.append((name, tool, fn))
        return fn
    return deco


def eq(what: str, got, want) -> None:
    if got != want:
        raise AssertionError("%s mismatch:\n got =%r\n want=%r" %
                             (what, got, want))


def verify(g: Guest, tool: str, args: Sequence, opts: Sequence[str] = (),
           files: Optional[Dict] = None, dirs: Iterable[str] = (),
           stdin: bytes = b"", want=None, events: Optional[List[str]] = None,
           max_cycles: int = DEFAULT_CYCLES) -> Result:
    res = g.run(tool, args, files=files, dirs=dirs, stdin=stdin, opts=opts,
                max_cycles=max_cycles)
    if want is None:
        raise AssertionError("verify needs explicit want for %s %r" %
                             (tool, args))
    wrc, wout, werr = want[:3]
    eq("rc %s %r" % (tool, list(args)), res.rc, wrc)
    eq("stdout %s %r" % (tool, list(args)), res.out, wout)
    eq("stderr %s %r" % (tool, list(args)), res.err, werr)
    wevents = want[3] if len(want) > 3 else events
    if wevents is not None:
        eq("events %s %r" % (tool, list(args)), res.events, wevents)
    return res


# ---------------------------------------------------------------------------
# ps cases
# ---------------------------------------------------------------------------
@case("ps_basic_table_state_letters_and_columns", "ps")
def _(g):
    procs = [
        Proc(0, 0, 1, 1, 0, 0, block=argv_block([hb("ignored-slot0")])),
        Proc(1, 1, 1, 1, 0, 0),
        Proc(2, 2, 2, 2, 0, 0),
        Proc(3, 3, 3, 3, 1, 0, block=argv_block([hb("sh")])),
        Proc(4, 4, 4, 4, 3, 10, block=argv_block([hb("clob")])),
        Proc(5, 5, 5, 5, 3, -15, block=argv_block([hb("sleep"), hb("30")])),
        Proc(6, 6, 6, 0xAB, 3, 19, block=argv_block([hb("a")])),
        Proc(47, 47, 2, 0x0A, 1, 0, block=argv_block([hb("last")])),
    ]
    want_out = (PS_HEADER +
                hb("   1 R   01    0   0 [init]\r") +
                hb("   2 R   02    0   0 [idle]\r") +
                hb("   3 S   03    1   0 sh\r") +
                hb("   4 Z   04    3  10 <defunct>\r") +
                hb("   5 T   05    3 -15 sleep 30\r") +
                hb("   6 -   AB    3  19 a\r") +
                hb("  47 R   0A    1   0 last\r"))
    want_events = [
        "cred op=7 a=1 b=0 result=ok val=0",
        "cred op=7 a=2 b=0 result=ok val=0",
        "cred op=7 a=3 b=0 result=ok val=0",
        "cred op=7 a=4 b=0 result=ok val=10",
        "cred op=7 a=5 b=0 result=ok val=241",
        "cred op=7 a=6 b=0 result=ok val=19",
        "cred op=7 a=47 b=0 result=ok val=0",
    ]
    opts = fixture_opts(procs)
    verify(g, "ps", [], opts, want=(0, want_out, b"", want_events))
    # model agrees with the hand-authored bytes
    eq("ps model basic", ps_model(procs), (0, want_out, b"", want_events))


@case("ps_ignores_all_operands_and_options", "ps")
def _(g):
    procs = [Proc(1, 1, 1, 1, 0, 0), Proc(3, 3, 3, 3, 1, 7,
                                          block=argv_block(["msh"]))]
    opts = fixture_opts(procs)
    want = ps_model(procs)
    for args in ([], ["-h"], ["--help"], ["-l"], ["foo"], ["-x", "1", "2"],
                 ["--"], [""]):
        verify(g, "ps", args, opts, want=want)


@case("ps_argv_join_polarity_spaces_and_empty_fallback", "ps")
def _(g):
    def p(slot, block, tag=None, pid=None):
        return Proc(slot, pid if pid is not None else slot, 1, slot,
                    max(0, slot - 1), 0, block=block, tag=tag)

    procs = [
        p(3, argv_block([hb("echo"), hb("hello")])),
        p(4, argv_block([b"echo", b"hello"])),
        p(5, argv_block([b"one", hb("two"), b"THREE"])),
        p(6, argv_block([hb("echo"), hb("")])),
        p(7, argv_block([hb("echo"), hb("hi   ")])),
        p(8, argv_block([hb("  hi  ")])),
        p(9, argv_block([hb("   ")]), tag=hb("/bin/fallback")),
        p(10, argv_block([hb("abc   "), hb("   ")]),
          tag=hb("/bin/fallback2")),
        p(11, argv_block([b"tab\there"]), tag=hb("/bin/tagged")),
        p(12, argv_block([b"del\x7fhere"]), tag=hb("/bin/tagged")),
        p(13, argv_block([b"ctl\x1fhere"]), tag=hb("/bin/tagged")),
        p(14, argv_block([b"\x80here"]), tag=hb("/bin/tagged")),
        p(15, argv_block([hb("a"), hb("b")])),
        p(16, argv_block([hb("A" * 63)])),
        p(17, argv_block([hb(""), hb("x")])),
        p(18, argv_block([hb("x"), hb("")])),
        p(19, argv_block([]), tag=hb("/bin/emptyargv")),
    ]
    opts = fixture_opts(procs)
    verify(g, "ps", [], opts, want=ps_model(procs))
    # a few literal pins independent of the model
    rc, out, err, _ = g.run("ps", [], opts=opts)
    eq("ps join rc", rc, 0)
    eq("ps join err", err, b"")
    for line in (
        PS_HEADER,
        hb("   3 R   03    2   0 echo hello\r"),
        hb("   6 R   06    5   0 echo\r"),
        hb("   7 R   07    6   0 echo hi\r"),
        hb("   8 R   08    7   0   hi\r"),
        hb("   9 R   09    8   0 (fallback)\r"),
        hb("  11 R   0B   10   0 (tagged)\r"),
        hb("  15 R   0F   14   0 a b\r"),
        hb("  16 R   10   15   0 " + "A" * 63 + "\r"),
        hb("  17 R   11   16   0  x\r"),
        hb("  19 R   13   18   0 (emptyargv)\r"),
    ):
        if line not in out:
            raise AssertionError("ps join literal line missing: %r" % line)
    # low-bit argv output keeps low-bit command bytes under the high-bit prefix
    want_low = (hb("   4 R   04    3   0 ") + b"echo" + b"\xa0" +
                b"hello" + bytes([CR]))
    if want_low not in out:
        raise AssertionError("low-bit argv line not preserved")
    # mixed polarity is preserved per byte; the JOIN separator is always $A0
    want_mixed = (hb("   5 R   05    4   0 ") + b"one" + b"\xa0" +
                  hb("two") + b"\xa0" + b"THREE" + bytes([CR]))
    if want_mixed not in out:
        raise AssertionError("mixed-polarity argv line not preserved")


@case("ps_argv_block_validation_edges", "ps")
def _(g):
    def p(slot, block, tag=None, err_modes=()):
        return Proc(slot, slot, 1, slot, 1, 0, block=block, tag=tag,
                    err_modes=err_modes)

    bad_ptrs = [
        raw_block(0, [], b"\x00"),                            # argc 0
        raw_block(128, [(0, 3)], b"\x80\x00" + b"A\x00"),     # bmi >127
        raw_block(255, [(0, 3)], b"\xff\x00" + b"A\x00"),
        raw_block(2, [(1, 3), (2, 3)], b"A\x00B\x00"),        # argv0 lo != 0
        raw_block(1, [(0, 2)], b"\x01\x00A\x00"),             # argv0 hi != 3
        raw_block(2, [(0, 3), (3, 3)], b"A\x00B\x00"),        # argv1 lo wrong
        raw_block(2, [(0, 3), (2, 4)], b"A\x00B\x00"),        # argv1 hi wrong
        raw_block(1, [(0, 3)], b"\x00"),                       # empty arg
        raw_block(1, [(0, 3)], b"\xa0\xa0\x00"),              # high spaces
        raw_block(1, [(0, 3)], b"\x20\x20\x00"),              # low spaces
    ]
    procs = [p(3 + i, b, tag=hb("/bin/tag%d" % i))
             for i, b in enumerate(bad_ptrs)]
    # valid long first arg cuts at CMDW before validating malformed argv1 ptr
    long_block = bytearray(argv_block([hb("A" * 63)], argc=2))
    long_block[3] = 9
    long_block[4] = 2
    procs.append(p(20, bytes(long_block),
                   tag=hb("/bin/should-not-show")))
    # two args with a malformed second pointer only after a long valid first
    # arg: default CMDW cuts at 63 chars mid-argv0, so JOIN succeeds.
    procs.append(p(21, argv_block([hb("echo"), hb("world")])))
    # argc 2 valid empty first arg then high-bit x
    procs.append(p(22, raw_block(2, [(0, 3), (1, 3)],
                                 b"\x00" + hb("x") + b"\x00")))
    # high-bit 0xFF (masked DEL) rejected
    procs.append(p(23, raw_block(1, [(0, 3)], b"\xff\x00"),
                   tag=hb("/bin/nope")))
    opts = fixture_opts(procs)
    verify(g, "ps", [], opts, want=ps_model(procs))
    rc, out, err, _ = g.run("ps", [], opts=opts)
    eq("ps block rc", rc, 0)
    eq("ps block err", err, b"")
    for i in range(10):
        slot = 3 + i
        needle = hb("  %2d R   %02X    1   0 (tag%d)\r" %
                    (slot, slot, i))
        if needle not in out:
            raise AssertionError("ps fallback tag line missing for slot %d" %
                                 slot)
    # slot 20 prints 63 A's, not the tag; slot 22 prints leading-space " x"
    if hb("  20 R   14    1   0 " + "A" * 63 + "\r") not in out:
        raise AssertionError("ps long first arg cut line missing")
    if hb("  22 R   16    1   0  x\r") not in out:
        raise AssertionError("ps empty-first-arg leading space line missing")


@case("ps_pathname_tag_basename_edges", "ps")
def _(g):
    procs = [
        # mode 1 failed => BASENAME from tag
        Proc(3, 3, 1, 3, 1, 0, tag=hb("/bin/foo"), err_modes=(1,)),
        Proc(4, 4, 1, 4, 1, 0, block=argv_block([hb("ok")]),
             tag=hb("/bin/bar")),
        Proc(5, 5, 1, 5, 1, 0, tag=hb("usr/bin/echo")),
        Proc(6, 6, 1, 6, 1, 0, tag=hb("/bin/trailing/")),
        Proc(7, 7, 1, 7, 1, 0, tag=hb("NO_SLASH")),
        Proc(8, 8, 1, 8, 1, 0, tag=hb("")),
        Proc(9, 9, 1, 9, 1, 0, tag=hb("/BIN/SLEEP")),
        Proc(10, 10, 1, 10, 1, 0, tag=b"/bin/low"),
        Proc(11, 11, 1, 11, 1, 0, tag=hb("/bin/x"), err_modes=(2,)),
        Proc(12, 12, 1, 12, 1, 0, tag=hb("z" * 64)),
        Proc(13, 13, 1, 13, 1, 0, err_modes=(1, 2)),
        Proc(14, 14, 1, 14, 1, 0, tag=hb("/bin/hi")),
    ]
    opts = fixture_opts(procs)
    verify(g, "ps", [], opts, want=ps_model(procs))
    rc, out, err, _ = g.run("ps", [], opts=opts)
    eq("ps tag rc", rc, 0)
    for line in (
        hb("   3 R   03    1   0 (foo)\r"),
        hb("   5 R   05    1   0 (echo)\r"),
        hb("   6 R   06    1   0 ()\r"),
        hb("   7 R   07    1   0 (NO_SLASH)\r"),
        hb("   8 R   08    1   0 ()\r"),
        hb("   9 R   09    1   0 (SLEEP)\r"),
        hb("  10 R   0A    1   0 (") + b"low" + hb(")\r"),
        hb("  11 R   0B    1   0 ?\r"),
        hb("  12 R   0C    1   0 (" + "z" * 61 + ")\r"),
        hb("  13 R   0D    1   0 ?\r"),
    ):
        if line not in out:
            raise AssertionError("ps tag literal line missing: %r" % line)
    # high-bit tag stays high-bit inside high-bit parens
    if hb("  14 R   0E    1   0 (hi)\r") not in out:
        raise AssertionError("ps high-bit tag line missing")
    # narrow console truncates the BASENAME component to CMDW-2 chars
    opts_w = fixture_opts(procs, ttygeo=(40, 24))
    verify(g, "ps", [], opts_w, want=ps_model(procs, ttygeo=(40, 24)))
    rc, out_w, _, _ = g.run("ps", [], opts=opts_w)
    eq("ps tag width rc", rc, 0)
    if hb("  12 R   0C    1   0 (" + "z" * 16 + ")\r") not in out_w:
        raise AssertionError("ps narrow tag truncation line missing")


@case("ps_ttygeo_widths_and_truncation_trim", "ps")
def _(g):
    long_cmd = hb("C" * 63)
    trim_cmd_arg = hb("abc" + " " * 20 + "xyz")
    space_cmd = hb(" " * 30)
    procs = [
        Proc(3, 3, 1, 3, 1, 0, block=argv_block([long_cmd])),
        Proc(4, 4, 1, 4, 1, 0, block=argv_block([trim_cmd_arg])),
        Proc(5, 5, 1, 5, 1, 0, block=argv_block([space_cmd]),
             tag=hb("/bin/sp")),
    ]
    for width in (None, (0, 24), (18, 24), (22, 24), (24, 24),
                  (30, 24), (31, 24), (40, 25), (80, 24), (85, 24),
                  (86, 24), (255, 24)):
        opts = fixture_opts(procs, ttygeo=width)
        verify(g, "ps", [], opts, want=ps_model(procs, ttygeo=width))
    # explicit pins: 40 cols -> 18 CMD chars, trim leaves "abc"
    opts = fixture_opts(procs, ttygeo=(40, 25))
    rc, out, err, _ = g.run("ps", [], opts=opts)
    eq("ps tty rc", rc, 0)
    for line in (
        hb("   3 R   03    1   0 " + "C" * 18 + "\r"),
        hb("   4 R   04    1   0 abc\r"),
        hb("   5 R   05    1   0 (sp)\r"),
    ):
        if line not in out:
            raise AssertionError("ps width literal line missing: %r" % line)
    # 80 cols -> 58 chars; 18 cols -> minimum 8
    verify(g, "ps", [], fixture_opts(procs, ttygeo=(80, 24)),
           want=(0, PS_HEADER +
                 hb("   3 R   03    1   0 " + "C" * 58 + "\r") +
                 hb("   4 R   04    1   0 abc" + " " * 20 + "xyz\r") +
                 hb("   5 R   05    1   0 (sp)\r"), b""))


@case("ps_pstat_errors_and_kernel_markers", "ps")
def _(g):
    procs = [
        Proc(2, 2, 1, 2, 1, 0, block=argv_block(["hidden"]),
             err_modes=(0,)),
        Proc(3, 3, 0, 3, 1, 0, block=argv_block(["unused"])),
        Proc(4, 4, 1, 4, 1, 0, block=argv_block([hb("bad")]),
             tag=hb("/bin/tagged"), err_modes=(1,)),
        Proc(5, 5, 1, 5, 1, 0, tag=hb("/bin/no"), err_modes=(2,)),
        Proc(6, 6, 1, 6, 0, 0),
        Proc(7, 7, 4, 7, 0, 0),
        Proc(1, 1, 1, 1, 0, 0),
    ]
    opts = fixture_opts(procs)
    want = ps_model(procs)
    verify(g, "ps", [], opts, want=want)
    rc, out, err, _ = g.run("ps", [], opts=opts)
    eq("ps pstat rc", rc, 0)
    for line in (
        hb("   1 R   01    0   0 [init]\r"),
        hb("   4 R   04    1   0 (tagged)\r"),
        hb("   5 R   05    1   0 ?\r"),
        hb("   6 R   06    0   0 [idle]\r"),
        hb("   7 Z   07    0   0 <defunct>\r"),
    ):
        if line not in out:
            raise AssertionError("ps pstat literal line missing: %r" % line)
    # pstat mode-0 error slot 2 must be absent; unused slot 3 absent
    if hb("   2 ") in out or hb("   3 ") in out:
        raise AssertionError("ps listed skipped slots 2/3")


@case("ps_nice_formatting_and_cred_refusal", "ps")
def _(g):
    nice_vals = [-20, -11, -10, -1, 0, 9, 10, 19]
    procs = []
    for i, nv in enumerate(nice_vals, start=3):
        procs.append(Proc(i, i, 1, i, 1, nv,
                          block=argv_block([hb("p%d" % i)])))
    procs.append(Proc(12, 255, 1, 0x0F, 1, 0,
                      block=argv_block([hb("odd")])))
    opts = fixture_opts(procs)
    verify(g, "ps", [], opts, want=ps_model(procs))
    # explicit nice column pins
    rc, out, err, _ = g.run("ps", [], opts=opts)
    eq("ps nice rc", rc, 0)
    for line in (
        hb("   3 R   03    1 -20 p3\r"),
        hb("   4 R   04    1 -11 p4\r"),
        hb("   5 R   05    1 -10 p5\r"),
        hb("   6 R   06    1  -1 p6\r"),
        hb("   8 R   08    1   9 p8\r"),
        hb("   9 R   09    1  10 p9\r"),
        hb("  10 R   0A    1  19 p10\r"),
        hb(" 255 R   0F    1   - odd\r"),
    ):
        if line not in out:
            raise AssertionError("ps nice literal line missing: %r" % line)
    # kernel refuses SYS_CRED op 7 wholesale -> "  -" everywhere
    opts2 = fixture_opts(procs, cred_fail_ops=(7,))
    verify(g, "ps", [], opts2,
           want=ps_model(procs, cred_fail=True))


@case("ps_empty_process_table", "ps")
def _(g):
    verify(g, "ps", [], [], want=(0, PS_HEADER, b"", []))
    verify(g, "ps", ["ignored"], [], want=(0, PS_HEADER, b"", []))


# ---------------------------------------------------------------------------
# kill cases
# ---------------------------------------------------------------------------
def kill_fixture() -> List[Proc]:
    return [
        Proc(1, 1, 1, 1, 0, 0),   # root tier init
        Proc(2, 2, 2, 2, 0, 0),   # root tier idle
        Proc(3, 3, 1, 3, 1, 0),   # live runnable
        Proc(4, 4, 4, 4, 3, 0),   # zombie
        Proc(5, 5, 3, 5, 2, 0),   # blocked
        Proc(6, 6, 5, 6, 2, 0),   # stopped
        Proc(8, 8, 4, 8, 0, 0),   # zombie root tier (zombie wins)
        Proc(9, 9, 1, 9, 1, 0),   # probe target
        Proc(10, 10, 0, 10, 0, 0),  # unused root slot
        Proc(47, 47, 1, 47, 1, 0),  # slot 47 live
    ]


@case("kill_list_and_usage_errors", "kill")
def _(g):
    opts = fixture_opts(kill_fixture())
    verify(g, "kill", ["-l"], opts, want=(0, KILL_LIST, b"", []))
    verify(g, "kill", ["-l", "extra", "-9", "3"], opts,
           want=(0, KILL_LIST, b"", []))
    verify(g, "kill", ["-l", "-s"], opts, want=(0, KILL_LIST, b"", []))
    usage_args = [
        [], ["-9"], ["-s"], ["-s", "TERM"], ["-s", "BAD", "3"],
        ["-s", "-1", "3"], ["-s", "1x", "3"], ["-s", "256", "3"],
        ["-s", "999", "3"], ["-x", "3"], ["--", "3"], ["-"],
        ["--help"], ["-HUP", "3"], ["-sTERM", "3"], ["-L"],
        ["-999", "3"], ["-256", "3"], ["-0"], ["-1"], ["-s", ""],
        ["-s", "termx", "3"], ["-s", "0x9", "3"],
    ]
    for args in usage_args:
        verify(g, "kill", args, opts, want=(2, b"", KILL_USAGE, []))
        eq("kill model usage %r" % (args,), kill_model(args, kill_fixture()),
           (2, b"", KILL_USAGE, []))


@case("kill_pid_parse_diagnostics_and_exit_status", "kill")
def _(g):
    procs = kill_fixture()
    opts = fixture_opts(procs)

    def diag(staged: bytes, tail: str) -> bytes:
        return hb("kill: ") + staged + hb(tail) + bytes([CR])

    # bad pid only: diagnostic echoed, then usage because NPIDS == 0
    bad_only = ["", "x", "3x", "256", "300", "999999999999999999999999",
                "9" * 100, "+3", " 3", "3 "]
    for arg in bad_only:
        want = (2, b"", diag(staged_arg(arg), ": bad pid") + KILL_USAGE, [])
        verify(g, "kill", [arg], opts, want=want)
        eq("kill model badpid %r" % arg,
           kill_model([arg], procs), want)

    # parsed pid that fails in the kernel: diagnostic only, exit 1
    for arg, tail in (("0", ": no such process"), ("48", ": no such process"),
                      ("255", ": no such process"), ("1", ": cannot kill"),
                      ("2", ": cannot kill"), ("4", ": no such process"),
                      ("7", ": no such process"), ("8", ": no such process"),
                      ("10", ": no such process")):
        want_model = kill_model([arg], procs)
        want = (1, b"", diag(staged_arg(arg), tail), want_model[3])
        verify(g, "kill", [arg], opts, want=want)
        eq("kill model fail %r" % arg, want_model, want)

    # mixed bad pid and successful kill: NPIDS > 0, exit 1, no usage
    for args in (["3", "4x"], ["4x", "3"], ["3", "300"], ["x", "3"]):
        want = kill_model(args, procs)
        verify(g, "kill", args, opts, want=want)
        eq("kill model mixed %r" % (args,), want[0], 1)
        if KILL_USAGE in want[2]:
            raise AssertionError("mixed kill unexpectedly printed usage")

    # two bad pids: two diagnostics plus usage, exit 2
    for args in (["x", "y"], ["300", "4x"]):
        want = kill_model(args, procs)
        verify(g, "kill", args, opts, want=want)
        eq("kill model bad2 %r" % (args,), want, (2, b"",
           b"".join(diag(staged_arg(a), ": bad pid") for a in args) +
           KILL_USAGE, []))

    # leading zeros accepted; operand echo only on failure
    for arg, pid in (("000000003", 3), ("0" * 100 + "3", 3),
                     ("000", 0), ("000000048", 48)):
        want = kill_model([arg], procs)
        verify(g, "kill", [arg], opts, want=want)
        if pid == 3:
            eq("kill leading-zero events %r" % arg, want[3],
               ["kill pid=3 signo=15 result=ok state=4"])
        else:
            eq("kill leading-zero diag %r" % arg, want[2],
               diag(staged_arg(arg), ": no such process"))


@case("kill_process_policy_signals_and_repeat", "kill")
def _(g):
    procs = kill_fixture()
    opts = fixture_opts(procs)

    def one(args, want_rc, want_err, want_events):
        want = (want_rc, b"", want_err, want_events)
        verify(g, "kill", args, opts, want=want)
        eq("kill model %r" % (args,), kill_model(args, procs), want)

    one(["3"], 0, b"", ["kill pid=3 signo=15 result=ok state=4"])
    one(["-9", "5"], 0, b"", ["kill pid=5 signo=9 result=ok state=4"])
    one(["-15", "3"], 0, b"", ["kill pid=3 signo=15 result=ok state=4"])
    one(["-255", "3"], 0, b"", ["kill pid=3 signo=255 result=ok state=4"])
    one(["-1", "3"], 0, b"", ["kill pid=3 signo=1 result=ok state=4"])
    one(["47"], 0, b"", ["kill pid=47 signo=15 result=ok state=4"])
    one(["-0", "9"], 0, b"", ["kill pid=9 signo=0 result=ok state=1"])
    one(["-0", "6"], 0, b"", ["kill pid=6 signo=0 result=ok state=5"])
    one(["-0", "3", "3"], 0, b"", [
        "kill pid=3 signo=0 result=ok state=1",
        "kill pid=3 signo=0 result=ok state=1"])
    one(["-0", "7"], 1,
        hb("kill: 7: no such process\r"),
        ["kill pid=7 signo=0 result=0xE7 state=0"])
    one(["-0", "1"], 1,
        hb("kill: 1: cannot kill\r"),
        ["kill pid=1 signo=0 result=0xE1 state=1"])
    one(["3", "3"], 1,
        hb("kill: 3: no such process\r"),
        ["kill pid=3 signo=15 result=ok state=4",
         "kill pid=3 signo=15 result=0xE7 state=4"])
    one(["1", "3"], 1,
        hb("kill: 1: cannot kill\r"),
        ["kill pid=1 signo=15 result=0xE1 state=1",
         "kill pid=3 signo=15 result=ok state=4"])
    one(["3", "4", "1", "7"], 1,
        hb("kill: 4: no such process\r") +
        hb("kill: 1: cannot kill\r") +
        hb("kill: 7: no such process\r"),
        ["kill pid=3 signo=15 result=ok state=4",
         "kill pid=4 signo=15 result=0xE7 state=4",
         "kill pid=1 signo=15 result=0xE1 state=1",
         "kill pid=7 signo=15 result=0xE7 state=0"])
    one(["10"], 1,
        hb("kill: 10: no such process\r"),
        ["kill pid=10 signo=15 result=0xE7 state=0"])
    one(["8"], 1,
        hb("kill: 8: no such process\r"),
        ["kill pid=8 signo=15 result=0xE7 state=4"])


@case("kill_symbolic_and_numeric_signal_forms", "kill")
def _(g):
    procs = kill_fixture()
    opts = fixture_opts(procs)
    forms = [
        (["-s", "HUP", "3"], 1), (["-s", "hup", "3"], 1),
        (["-s", "HuP", "3"], 1), (["-s", "INT", "3"], 2),
        (["-s", "int", "3"], 2), (["-s", "QUIT", "3"], 3),
        (["-s", "qUiT", "3"], 3), (["-s", "KILL", "3"], 9),
        (["-s", "kill", "3"], 9), (["-s", "TERM", "3"], 15),
        (["-s", "tErM", "3"], 15), (["-s", "0", "9"], 0),
        (["-s", "000", "9"], 0), (["-s", "015", "3"], 15),
        (["-s", "0009", "3"], 9), (["-s", "255", "3"], 255),
        (["-s", "10", "3"], 10), (["-s", "99", "3"], 99),
        (["-9", "3"], 9), (["-0009", "3"], 9),
        (["-s", "TERM", "3", "5"], 15),
    ]
    for args, signo in forms:
        want = kill_model(args, procs)
        verify(g, "kill", args, opts, want=want)
        if signo == 0:
            eq("kill probe signo %r" % (args,), want[3],
               ["kill pid=%d signo=0 result=ok state=%d" %
                (parse_pid8(arg_text(args[-1])), procs[[p.slot for p in procs].index(parse_pid8(arg_text(args[-1])))].state)])
        else:
            # every form here targets live non-root pid 3, 5 or 9 only for
            # single-pid cases except "-s TERM 3 5" which kills both.
            if args == ["-s", "TERM", "3", "5"]:
                eq("kill multi newline", want[3], [
                    "kill pid=3 signo=15 result=ok state=4",
                    "kill pid=5 signo=15 result=ok state=4"])
            else:
                pid = parse_pid8(arg_text(args[-1]))
                eq("kill form event %r" % (args,), want[3],
                   ["kill pid=%d signo=%d result=ok state=4" %
                    (pid, signo)])
    # signal spelling errors all collapse to usage (also covered above)
    for args in (["-s", "TERMX", "3"], ["-s", "HUPX", "3"],
                 ["-s", "+1", "3"],
                 ["-HUP", "3"], ["-sTERM", "3"], ["-s", "TERM", "3x"]):
        want = kill_model(args, procs)
        verify(g, "kill", args, opts, want=want)
        eq("kill sig err %r" % (args,), want[0], 2)


# ---------------------------------------------------------------------------
# sleep cases
# ---------------------------------------------------------------------------
@case("sleep_usage_errors_exit_one", "sleep")
def _(g):
    invalid = [
        [], ["1", "2"], [""], ["abc"], ["-1"], ["-0"], ["+1"], ["+0"],
        ["1.5"], [" 1"], ["1 "], ["1x"], ["x1"], ["\t1"], ["1\n"],
        ["10000"], ["99999"], ["999999999999"],
        ["000010000"], ["--"], ["1", "extra", "more"],
        ["131072"], ["75536"], ["0" * 255 + "1"],
    ]
    for args in invalid:
        want = (1, b"", SLEEP_USAGE, [])
        verify(g, "sleep", args, fixture_opts(tick=(1, 1000)), want=want)
        eq("sleep model usage %r" % (args,),
           sleep_model(args, tick_mode=1, tick_count=1000), want)


@case("sleep_valid_targets_32bit_arithmetic", "sleep")
def _(g):
    runs = [
        (["0"], 1, 1000, 1000),
        (["1"], 1, 1000, 1060),
        (["42"], 1, 1000, 3520),
        (["00042"], 1, 1000, 3520),
        (["0000"], 1, 1000, 1000),
        (["9999"], 1, 1000, 600940),
        (["000000000000000000000000000000000000000000000001"],
         1, 1000, 1060),
        (["1"], 2, 5000, 5060),
        (["1"], 1, 0xFFFFFFF0, (0xFFFFFFF0 + 60) & 0xFFFFFFFF),
        (["9999"], 1, 0xFFFFFFFF, (0xFFFFFFFF + 599940) & 0xFFFFFFFF),
        (["1"], 2, 0xFFFFFFFA, (0xFFFFFFFA + 60) & 0xFFFFFFFF),
        # 255 digits are accepted (Y does not wrap); 256 are refused.
        (["0" * 254 + "1"], 1, 1000, 1060),
    ]
    for args, mode, count, target in runs:
        opts = fixture_opts(tick=(mode, count))
        want = (0, b"", b"", [
            "tick mode=%d count=%d result=ok" % (mode, count),
            "slpuntil target=%d result=ok" % target])
        verify(g, "sleep", args, opts, want=want)
        eq("sleep model %r" % (args,),
           sleep_model(args, tick_mode=mode, tick_count=count), want)

    # KNOWN-WRONG shipped PARSESECS 16-bit wrap (defect
    # SLEEP-PARSESECS-16BIT-WRAP in docs/BACKLOG.md): 65536 wraps to 0,
    # 65537 to 1, 70000 to 4464; multiplying zero stays zero.  Report the
    # observed shipped behavior as XFAIL, accept the correct usage rejection
    # once the separately tracked sleep fix lands, and fail any other outcome.
    wrap_runs = [
        (["65536"], 1, 1000, 1000),
        (["65537"], 1, 1000, 1060),
        (["70000"], 1, 1000, 1000 + 4464 * 60),
        (["70001"], 1, 1000, 1000 + 4465 * 60),
        (["75535"], 1, 1000, 1000 + 9999 * 60),
        (["655360000000"], 1, 1000, 1000),
    ]
    for args, mode, count, target in wrap_runs:
        opts = fixture_opts(tick=(mode, count))
        bug_want = (0, b"", b"", [
            "tick mode=%d count=%d result=ok" % (mode, count),
            "slpuntil target=%d result=ok" % target])
        eq("sleep wrap model %r" % (args,),
           sleep_model(args, tick_mode=mode, tick_count=count), bug_want)
        res = g.run("sleep", args, opts=opts)
        got = (res.rc, res.out, res.err, res.events)
        if got == (1, b"", SLEEP_USAGE, []):
            print("PASS sleep_wrap_fixed %r (usage rc 1; %s resolved)" %
                  (args, KNOWN_BUG_SLEEP_PARSESECS))
        elif got == bug_want:
            g.xfails += 1
            print("XFAIL KNOWN-BUG %s sleep %r: shipped 16-bit PARSESECS "
                  "wrap target=%d (usage rc 1 expected once fixed)" %
                  (KNOWN_BUG_SLEEP_PARSESECS, args, target))
        else:
            raise AssertionError(
                "sleep %r unexpected result rc=%r out=%r err=%r events=%r "
                "(expected fixed usage rc 1 or %s pinned wrap %r)" %
                (args, res.rc, res.out, res.err, res.events,
                 KNOWN_BUG_SLEEP_PARSESECS, bug_want))


@case("sleep_refusal_intr_and_tick_failure_paths", "sleep")
def _(g):
    # no tick source (mode 0 / 3) refuses even sleep 0
    for mode in (0, 3, 4, 255):
        for args in (["0"], ["1"]):
            opts = fixture_opts(tick=(mode, 1234))
            want = (1, b"", SLEEP_NOTICK, [
                "tick mode=%d count=1234 result=ok" % mode,
                "slpuntil target=%d result=0xE2" %
                ((1234 + int(args[0]) * 60) & 0xFFFFFFFF)])
            verify(g, "sleep", args, opts, want=want)
            eq("sleep mode model %d %r" % (mode, args),
               sleep_model(args, tick_mode=mode, tick_count=1234), want)
    # SLPUNTIL errors while tick source exists
    for slp, code, msg in (("nosys", 0xE2, SLEEP_NOTICK),
                           ("err", 0xE1, SLEEP_NOTICK),
                           ("intr", 0xE8, b"")):
        args = ["1"]
        opts = fixture_opts(tick=(1, 1000), slp=slp)
        want = (1, b"", msg, [
            "tick mode=1 count=1000 result=ok",
            "slpuntil target=1060 result=0x%02X" % code])
        verify(g, "sleep", args, opts, want=want)
        eq("sleep slp model %s" % slp,
           sleep_model(args, tick_mode=1, tick_count=1000, slp=slp), want)
    # SYS_TICK failure: no SLPUNTIL call, exact diagnostic
    for args in (["0"], ["1"], ["9999"]):
        opts = fixture_opts(tick=(1, 1000), tick_fail=True)
        want = (1, b"", SLEEP_TICKFAIL, [
            "tick mode=1 count=1000 result=0xE2"])
        verify(g, "sleep", args, opts, want=want)
        eq("sleep tickfail model %r" % (args,),
           sleep_model(args, tick_mode=1, tick_count=1000, tick_fail=True),
           want)
    # invalid operand never reaches SYS_TICK even when tick-fail is armed
    opts = fixture_opts(tick=(1, 1000), tick_fail=True)
    verify(g, "sleep", ["10000"], opts,
           want=(1, b"", SLEEP_USAGE, []))


# ---------------------------------------------------------------------------
# whoami cases
# ---------------------------------------------------------------------------
PASSWD_STD = (b"root:x:0:0:Super User:/root:/bin/msh\n"
              b"bin:*:1:1:System Binaries:/bin:/bin/false\n"
              b"apple:x:1000:100:Apple User:/home/apple:/bin/msh\n")


@case("whoami_usage_errors_exit_two", "whoami")
def _(g):
    invalid = [
        ["root"], ["-x"], ["--help"], ["-h"], ["-"], ["--", "root"],
        ["--", "--"], ["a", "b"], ["a", "--"], ["", ""],
        ["root", "--", "x"], ["-u", "root"], [""], ["--", ""],
        ["-n", "apple"], ["--", "-n"],
    ]
    for args in invalid:
        want = (2, b"", WHOAMI_USAGE, [])
        verify(g, "whoami", args, fixture_opts(cred=(1000, 100)),
               files={"/etc/passwd": PASSWD_STD}, want=want)
        eq("whoami model usage %r" % (args,),
           whoami_model(args, uid=1000, passwd=PASSWD_STD), want)


@case("whoami_passwd_lookup_and_numeric_fallback", "whoami")
def _(g):
    for uid, want_name, low, high in (
        (0, b"root", 0, 0),
        (1, b"bin", 1, 0),
        (1000, b"apple", 232, 3),
        (256, b"256", 0, 1),
        (4660, b"4660", 52, 18),
        (65535, b"65535", 255, 255),
    ):
        args = []
        opts = fixture_opts(cred=(uid, 100))
        want = whoami_model(args, uid=uid, passwd=PASSWD_STD)
        verify(g, "whoami", args, opts, files={"/etc/passwd": PASSWD_STD},
               want=want)
        eq("whoami literal %d" % uid, want[1],
           hb(want_name + b"\r"))
        # A2-3519: one cred pair, then /etc/passwd open (logged with the
        # full normalized path); the numeric fallback does not re-read creds
        cred_events = [
            "cred op=0 a=0 b=0 result=ok val=%d" % low,
            "cred op=1 a=0 b=0 result=ok val=%d" % high,
        ]
        expected_events = cred_events + ["open path=/etc/passwd result=ok"]
        eq("whoami events %d" % uid, want[3], expected_events)
    # bare -- is accepted as no operand
    opts = fixture_opts(cred=(1000, 100))
    verify(g, "whoami", ["--"], opts, files={"/etc/passwd": PASSWD_STD},
           want=whoami_model(["--"], uid=1000, passwd=PASSWD_STD))
    # uid 0 with passwd absent falls back to literal 0
    opts = fixture_opts(cred=(0, 0))
    verify(g, "whoami", [], opts,
           want=whoami_model([], uid=0, passwd=None))


@case("whoami_passwd_parser_edges_and_slurp_cap", "whoami")
def _(g):
    # duplicate uid: first valid entry wins
    dup = (b"first:x:42:42::/:/bin/sh\n"
           b"second:x:42:42::/:/bin/sh\n")
    verify(g, "whoami", [], fixture_opts(cred=(42, 42)),
           files={"/etc/passwd": dup},
           want=whoami_model([], uid=42, passwd=dup))

    # comments, blank/CR lines, malformed lines and ID limits are skipped
    messy = (b"#root:x:0:0:Comment:/:/bin/sh\n"
             b"\n"
             b"\r\n"
             b"#apple:x:1000:100:Comment:/:/bin/sh\n"
             b"badline\n"
             b"noid:x:abc:100::/:/bin/sh\n"
             b"short:x:12\n"
             b"toolong:x:123456:123456::/:/bin/sh\n"
             b"over:x:65536:65536::/:/bin/sh\n"
             b"good:x:7:7:G:/:/bin/sh\n"
             b"crlf:x:8:8:G:/:/bin/sh\r\n"
             b"badid:x:000007:7::/:/bin/sh\n"
             b"vmax:x:65535:65535:G:/:/bin/sh\n")
    for uid, name in ((0, b"0"), (7, b"good"), (8, b"crlf"),
                      (65535, b"vmax"), (1000, b"1000")):
        verify(g, "whoami", [], fixture_opts(cred=(uid, 0)),
               files={"/etc/passwd": messy},
               want=whoami_model([], uid=uid, passwd=messy))
        eq("whoami messy literal %d" % uid,
           whoami_model([], uid=uid, passwd=messy)[1], hb(name + b"\r"))

    # over-long name truncates to 23 chars
    longline = b"u" * 30 + b":x:7:7:G:/:/bin/sh\n"
    verify(g, "whoami", [], fixture_opts(cred=(7, 7)),
           files={"/etc/passwd": longline},
           want=whoami_model([], uid=7, passwd=longline))
    eq("whoami long name literal",
       whoami_model([], uid=7, passwd=longline)[1], hb(b"u" * 23 + b"\r"))

    # 2047-byte slurp cap: entry before cap found, entry after cap ignored
    filler = b"# " + b"x" * 60 + b"\n"
    prefix = filler * ((2040) // len(filler))
    pad = b"#" + b"y" * (2040 - len(prefix) - 2) + b"\n"
    start = (prefix + pad).ljust(2040, b"#")
    # ensure exactly 2040 bytes then an entry starts at 2041, straddling cap
    start = start[:2040]
    late = start + b"late:x:1234:0:G:/:/bin/sh\n"
    verify(g, "whoami", [], fixture_opts(cred=(1234, 0)),
           files={"/etc/passwd": late},
           want=whoami_model([], uid=1234, passwd=late))
    eq("whoami late entry fallback",
       whoami_model([], uid=1234, passwd=late)[1], hb("1234\r"))
    early = b"early:x:1234:0:G:/:/bin/sh\n" + b"#" * 2050 + b"\n"
    verify(g, "whoami", [], fixture_opts(cred=(1234, 0)),
           files={"/etc/passwd": early},
           want=whoami_model([], uid=1234, passwd=early))
    eq("whoami early entry", whoami_model([], uid=1234, passwd=early)[1],
       hb("early\r"))


@case("whoami_missing_empty_directory_and_cred_failures", "whoami")
def _(g):
    # missing /etc/passwd -> numeric fallback (no second cred read)
    for uid in (0, 1234, 65535):
        verify(g, "whoami", [], fixture_opts(cred=(uid, 0)),
               want=whoami_model([], uid=uid, passwd=None))
    # directory at /etc/passwd and empty/unmatched file -> numeric fallback
    verify(g, "whoami", [], fixture_opts(cred=(1000, 100)),
           dirs=("/etc/passwd",),
           want=whoami_model([], uid=1000, passwd=None,
                             passwd_is_dir=True))
    verify(g, "whoami", [], fixture_opts(cred=(1000, 100)),
           files={"/etc/passwd": b""},
           want=whoami_model([], uid=1000, passwd=b""))
    verify(g, "whoami", [], fixture_opts(cred=(1001, 100)),
           files={"/etc/passwd": PASSWD_STD},
           want=whoami_model([], uid=1001, passwd=PASSWD_STD))

    # A2-3519: cred op 0 failure is fail-closed: no partial uid, no passwd
    # lookup, error on stderr and exit 1 (never root)
    uid = 0x03E8  # 1000
    opts = fixture_opts(cred=(uid, 100), cred_fail_ops=(0,))
    want = whoami_model([], uid=uid, passwd=PASSWD_STD, cred_fail_ops=(0,))
    verify(g, "whoami", [], opts, files={"/etc/passwd": PASSWD_STD},
           want=want)
    eq("whoami op0 fail stderr", want[2], WHOAMI_CRED_ERR)
    eq("whoami op0 fail events", want[3], [
        "cred op=0 a=0 b=0 result=0xE2",
    ])

    # cred op 1 failure: stop at the failed op, never use the low byte
    opts = fixture_opts(cred=(uid, 100), cred_fail_ops=(1,))
    want = whoami_model([], uid=uid, passwd=PASSWD_STD, cred_fail_ops=(1,))
    verify(g, "whoami", [], opts, files={"/etc/passwd": PASSWD_STD},
           want=want)
    eq("whoami op1 fail events", want[3], [
        "cred op=0 a=0 b=0 result=ok val=232",
        "cred op=1 a=0 b=0 result=0xE2",
    ])

    # both ops fail: same fail-closed error, never root from PASSWD_STD
    opts = fixture_opts(cred=(uid, 100), cred_fail_ops=(0, 1))
    want = whoami_model([], uid=uid, passwd=PASSWD_STD,
                        cred_fail_ops=(0, 1))
    verify(g, "whoami", [], opts, files={"/etc/passwd": PASSWD_STD},
           want=want)
    eq("whoami both fail stderr", want[2], WHOAMI_CRED_ERR)
    eq("whoami both fail events", want[3], [
        "cred op=0 a=0 b=0 result=0xE2",
    ])

    # a partial failure cannot map to a bogus passwd entry either
    pw768 = PASSWD_STD + b"weird:x:768:100:G:/:/bin/msh\n"
    opts = fixture_opts(cred=(uid, 100), cred_fail_ops=(0,))
    want = whoami_model([], uid=uid, passwd=pw768, cred_fail_ops=(0,))
    verify(g, "whoami", [], opts, files={"/etc/passwd": pw768}, want=want)
    eq("whoami mapped uid fail closed", want[1], b"")


# ---------------------------------------------------------------------------
# structural (cardless) checks, setup and main
# ---------------------------------------------------------------------------
def cardless_check() -> int:
    failures = []
    checks = []

    def ck(cond, name, detail=""):
        checks.append((name, cond, detail))
        if not cond:
            failures.append(name + (": " + detail if detail else ""))

    script = ROOT / "scripts" / "test-a2-3103-cmd-sim.py"
    harness = ROOT / "os" / "maux" / "direct" / "test" / "cmdsim_a2_3103.c"
    ck(script.is_file(), "suite script tracked")
    ck(harness.is_file(), "cmdsim_a2_3103.c harness tracked")
    htext = harness.read_text(errors="replace") if harness.is_file() else ""
    for need in ("SYSCALL_PC 0xFF00", "case 6:", "case 10:", "case 12:",
                 "case 13:", "case 26:", "case 36:", "cmdsim_a2_3103",
                 "PRC_KILL", "open path="):
        ck(need in htext, "harness shim marker %r" % need)
    for rel in ("apps/maux/whoami.c", "apps/maux/id.c",
                "apps/maux/id_common.h", "apps/maux/id_core.h",
                "apps/maux/groups.c", "sdk/maux/common/posixextra.c",
                "sdk/maux/include/unistd.h",
                "sdk/maux/common/pwd.c", "sdk/maux/common/pwd_parse.c",
                "sdk/maux/include/tinyfmt.h",
                "third_party/patches/maux/0034-A2-1619-ps-ni-column.patch"):
        ck((ROOT / rel).is_file(), "tracked source %s" % rel)
    # A2-3519 fail-closed credential source contract (gh#45)
    cred_src = (ROOT / "sdk/maux/common/posixextra.c").read_text(errors="replace")
    ck("int maux_getcred(" in cred_src and "cred_byte" in cred_src,
       "SYS_CRED reader exposes fail-closed maux_getcred")
    ck("r & 0x100 ? 0" not in cred_src,
       "no failed SYS_CRED -> 0/root fallback in cred reader")
    who_src = (ROOT / "apps/maux/whoami.c").read_text(errors="replace")
    ck("maux_getcred" in who_src and "cannot read credentials" in who_src,
       "whoami fails closed on credential error")
    id_src = (ROOT / "apps/maux/id_common.h").read_text(errors="replace")
    ck("maux_getcred" in id_src and "return -2" in id_src,
       "id self resolution fails closed on credential error")
    grp_src = (ROOT / "apps/maux/groups.c").read_text(errors="replace")
    ck("cannot read credentials" in grp_src,
       "groups fails closed on credential error")
    backlog = ROOT / "docs" / "BACKLOG.md"
    btext = backlog.read_text(errors="replace") if backlog.is_file() else ""
    ck(KNOWN_BUG_SLEEP_PARSESECS in btext,
       "defect %s tracked in docs/BACKLOG.md" % KNOWN_BUG_SLEEP_PARSESECS)
    src = script.read_text(errors="replace") if script.is_file() else ""
    forbidden_markers = []
    for t in TOOLS:
        forbidden_markers += [
            "shutil." + 'which("%s")' % t,
            "shutil." + "which('%s')" % t,
        ]
    forbidden_markers += ["host" + "-gnu"] + ["/usr/bin/" + t for t in TOOLS]
    for forbidden in forbidden_markers:
        ck(forbidden not in src, "no host-GNU mock marker %r" % forbidden)
    host_sh = ROOT / "scripts" / "test-host-scripts.sh"
    trunk_sh = ROOT / "scripts" / "test-trunk-ci.sh"
    hh = host_sh.read_text(errors="replace") if host_sh.is_file() else ""
    tt = trunk_sh.read_text(errors="replace") if trunk_sh.is_file() else ""
    ck(any("test-a2-3103-cmd-sim.py" in ln and "--card" in ln
           for ln in hh.splitlines()),
       "suite wired into scripts/test-host-scripts.sh with explicit --card")
    ck(any("test-a2-3103-cmd-sim.py" in ln and "--card" in ln
           for ln in tt.splitlines()),
       "suite wired into scripts/test-trunk-ci.sh with explicit --card")
    mp = ROOT / "third_party" / "src" / "maux-patched"
    for rel in ("src/bin/ps.s", "src/bin/kill.s", "src/bin/sleep.s"):
        p = mp / rel
        if p.parent.is_dir():
            ck(p.is_file(), "patched maux source %s" % rel)
    for name, cond, detail in checks:
        if cond:
            print("ok   structure %s" % name)
        else:
            print("FAIL structure %s %s" % (name, detail))
    if failures:
        print("A2-3103: FAIL (%d structural failures)" % len(failures))
        return 1
    print("SUMMARY: %d structural checks passed (no staged card; shipped "
          "binary stage NOT run)" % len(checks))
    print("A2-3103: SKIP (no staged card; shipped-binary stage requires "
          "--card <build/disks/maux-direct-workstation.hdv> or A2_3103_HDV; "
          "0 guest runs, 0 MAME boots)")
    return 2


def run_cmd(cmd, cwd=None, env=None, timeout=300):
    try:
        return subprocess.run([str(c) for c in cmd],
                              cwd=None if cwd is None else str(cwd),
                              env=env, capture_output=True, timeout=timeout)
    except subprocess.TimeoutExpired:
        raise RuntimeError("command timed out: %s" % " ".join(map(str, cmd)))


def find_card(arg):
    if arg:
        p = Path(arg)
        if not p.is_file() or p.stat().st_size == 0:
            raise RuntimeError("--card is not a non-empty file: %s" % p)
        return p.resolve()
    envval = os.environ.get("A2_3103_HDV")
    if envval:
        p = Path(envval)
        if not p.is_file() or p.stat().st_size == 0:
            raise RuntimeError("A2_3103_HDV is not a non-empty file: %s" % p)
        return p.resolve()
    for p in CARD_CANDIDATES:
        if p.is_file() and p.stat().st_size > 0:
            return p.resolve()
    return None


def ensure_a2minix():
    exe = ROOT / "build" / "tools" / "a2minix"
    if os.access(str(exe), os.X_OK):
        return exe
    go = shutil.which("go") or os.path.expanduser("~/.local/bin/go")
    if not os.path.exists(go):
        raise RuntimeError("go toolchain not found; cannot build a2minix")
    env = os.environ.copy()
    env.setdefault("GOFLAGS", "-buildvcs=false")
    env.setdefault("GOCACHE", str(ROOT / "build" / "gocache"))
    env.setdefault("GOPATH", str(ROOT / "build" / "gopath"))
    env.setdefault("GOTMPDIR", str(ROOT / "build" / "gotmp"))
    for key in ("GOCACHE", "GOPATH", "GOTMPDIR"):
        Path(env[key]).mkdir(parents=True, exist_ok=True)
    (ROOT / "build" / "tools").mkdir(parents=True, exist_ok=True)
    r = run_cmd([go, "build", "-o", str(exe), "./cmd/a2minix"], cwd=ROOT,
                env=env, timeout=600)
    if r.returncode != 0 or not os.access(str(exe), os.X_OK):
        raise RuntimeError("build a2minix failed: %s" %
                           ((r.stderr + r.stdout)[-1000:]
                            .decode("utf-8", "replace")))
    return exe


def compile_harness(work: Path) -> Path:
    src = ROOT / "os" / "maux" / "direct" / "test" / "cmdsim_a2_3103.c"
    vr = ROOT / "tools" / "vendor" / "vrEmu6502" / "src"
    for p in (src, vr / "vrEmu6502.c", vr / "vrEmu6502.h"):
        if not p.is_file():
            raise RuntimeError("missing harness source: %s" % p)
    gcc = shutil.which("gcc")
    if not gcc:
        raise RuntimeError("gcc is required to build the cmdsim harness")
    out = work / "cmdsim_a2_3103"
    r = run_cmd([gcc, "-std=gnu99", "-O2", "-Wall", "-Wextra",
                 "-Werror", "-Wno-error=maybe-uninitialized",
                 "-DVR_EMU_6502_STATIC", "-I", str(vr), "-o", str(out),
                 str(src), str(vr / "vrEmu6502.c")], timeout=180)
    if r.returncode != 0:
        raise RuntimeError("harness compile failed:\n%s" %
                           ((r.stderr + r.stdout)[-3000:]
                            .decode("utf-8", "replace")))
    return out


def verify_binaries(bindir: Path, card_note: str = "",
                    require_build: bool = False) -> None:
    """Print binary provenance and compare card bytes to the worktree build.

    No hard-coded hash/size pins: legitimate tool/libc/toolchain changes must
    not fail setup before behavior is tested.  In gate/card mode
    (require_build=True) a missing worktree build output fails closed; a
    mismatch between the staged card binary and the freshly built binary also
    fails closed.
    """
    print("binaries: %s" % (card_note or bindir))
    for tool in TOOLS:
        p = bindir / tool
        if not p.is_file():
            raise RuntimeError("missing shipped binary: %s" % p)
        data = p.read_bytes()
        got_sha = hashlib.sha256(data).hexdigest()
        print("ok   shipped  /bin/%-6s %6d B sha256 %s" %
              (tool, len(data), got_sha))
        built = BUILD_PATHS[tool]
        if not built.is_file():
            if require_build:
                raise RuntimeError(
                    "gate mode: worktree build output missing: %s" % built)
            print("note /bin/%s: worktree build output absent (%s); "
                  "provenance is the shipped-card digest only" %
                  (tool, built))
            continue
        built_data = built.read_bytes()
        if built_data != data:
            raise RuntimeError(
                "card /bin/%s differs from worktree build %s "
                "(card %d B sha256 %s vs build %d B sha256 %s)" %
                (tool, built, len(data), got_sha, len(built_data),
                 hashlib.sha256(built_data).hexdigest()))
        print("ok   build    /bin/%-6s %6d B sha256 %s (matches card)" %
              (tool, len(built_data),
               hashlib.sha256(built_data).hexdigest()))


def extract_binaries(card: Path, bindir: Path) -> Path:
    a2m = ensure_a2minix()
    raw = card.read_bytes()
    print("binaries: HDV %s (staged workstation card)" % card)
    print("ok   card     %s %d B sha256 %s" %
          (card, len(raw), hashlib.sha256(raw).hexdigest()))
    bindir.mkdir(parents=True, exist_ok=True)
    for tool in TOOLS:
        guest_path = "/bin/" + tool
        r = run_cmd([a2m, "cat", card, guest_path], timeout=60)
        if r.returncode != 0 or not r.stdout:
            raise RuntimeError("cannot extract non-empty %s from %s" %
                               (guest_path, card))
        st_r = run_cmd([a2m, "stat", card, guest_path], timeout=30)
        if (st_r.returncode != 0 or
                "aux: $0800" not in st_r.stdout.decode("utf-8", "replace")):
            raise RuntimeError("unexpected card stat for %s" % guest_path)
        (bindir / tool).write_bytes(r.stdout)
    return bindir


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--card", default=None,
                    help="workstation HDV (default "
                         "build/disks/maux-direct-workstation.hdv)")
    ap.add_argument("--bin-dir", default=None,
                    help="pre-extracted /bin directory (provenance printed; "
                         "compared to worktree build outputs when present)")
    ap.add_argument("--keep", action="store_true", help="keep temp work dir")
    a = ap.parse_args()

    if not a.card and not a.bin_dir and not os.environ.get("A2_3103_HDV"):
        card = find_card(None)
        if card is None:
            print("== A2-3103 shipped 65C02 ps/kill/sleep/whoami cmdsim suite ==")
            return cardless_check()
    tmp = Path(tempfile.mkdtemp(prefix="a2-3103-cmdsim."))
    try:
        print("== A2-3103 shipped 65C02 ps/kill/sleep/whoami cmdsim suite ==")
        try:
            harness = compile_harness(tmp)
            if a.bin_dir:
                bindir = Path(a.bin_dir)
                verify_binaries(bindir, "pre-extracted %s" % bindir,
                                require_build=False)
            else:
                card = find_card(a.card)
                if card is None:
                    print("FAIL: workstation card not found (build "
                          "build/disks/maux-direct-workstation.hdv or pass "
                          "--card); require the real shipped binaries",
                          file=sys.stderr)
                    return 2
                bindir = extract_binaries(card, tmp / "bin")
                verify_binaries(bindir, "HDV %s (staged card)" % card,
                                require_build=True)
        except Exception as e:
            print("FAIL: setup: %s" % e, file=sys.stderr)
            return 2

        g = Guest(harness, bindir, tmp)
        passed = failed = 0
        per_tool = {t: 0 for t in TOOLS}
        for name, tool, fn in CASES:
            try:
                fn(g)
                passed += 1
                per_tool[tool] += 1
                print("PASS %s" % name)
            except Exception as e:
                failed += 1
                print("FAIL %s: %s" % (name, e))
        total_cases = passed + failed
        print("SUMMARY: %d passed, %d failed (%d cases, %d guest runs, %d "
              "known-bug XFAIL)" %
              (passed, failed, total_cases, g.checks, g.xfails))
        print("per-tool: " + ", ".join("%s %d" % (t, per_tool[t])
                                       for t in TOOLS))
        if failed:
            print("A2-3103: FAIL")
            return 1
        xnote = (" [%s]" % KNOWN_BUG_SLEEP_PARSESECS
                 if g.xfails else "")
        print("A2-3103: PASS (%d cases, %d guest runs, 0 failed, %d "
              "known-bug XFAIL%s, 0 MAME boots)" %
              (total_cases, g.checks, g.xfails, xnote))
        return 0
    finally:
        if a.keep:
            print("kept work dir: %s" % tmp)
        else:
            shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
