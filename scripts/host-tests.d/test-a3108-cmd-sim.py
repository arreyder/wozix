#!/usr/bin/env python3
"""A2-3108: shipped-65C02 /bin/{ps,kill,uptime,free} option/edge suite.

Runs the ACTUAL 65C02 binaries extracted from the shipped workstation card
(build/disks/maux-direct-workstation.hdv, /bin) in the real direct-boot
os/maux/a2boot/test/sim.c (vrEmu6502 + sp.S) kernel simulator.  The guest msh
matrix exercises the four tools through the real kernel VFS, pipes and
redirections over a disposable copy of the same card:

  * ps: header/columns incl. NI, process-tree relations, PID/monitor bank
    identity, ignored extra flags/operands, argument joining and the 63-column
    non-console truncation, pipes/redirection, live background process row;
  * kill: -l signal table, -s NAME/name/number, -<signo>, no-such-process and
    root-tier/cannot-kill diagnostics, malformed/out-of-range/bad pids,
    usage status 2, mixed operands, exit 1 when any pid fails with no usage,
    and live liveness (signal 0) / TERM / -s KILL delivery + wait status;
  * uptime: default measured-CPU report, -p pretty form, repeated -p,
    ignored operands, pipes/redirection, help rc 0 and illegal-option rc 1;
  * free: -b/-k/-m units, combined/repeated flags last-wins, exact column
    layout, ProcBanks/DataPool bank-pair arithmetic and unit scaling,
    MainRAM/Kernel format, pipes/redirection, help rc 0 and illegal-option 1.

Expected static bytes/status come from independent Python models of the
shipped kill.s/ps.s classic-asm contracts and the LLVM-MOS free.c/uptime.c
contracts.  Dynamic fields (PIDs, banks, ticks, CPU percentages, OFT/pipes,
bank counts) are checked with strict structural/arithmetic models rather
than golden snapshots.  No host GNU tool is executed or mocked; 0 MAME boots.
Missing card/a2minix/sim compiler/binaries or provenance drift FAIL (never
SKIP).  Local build provenance targets are always compared byte-for-byte
when present; their presence is required for a card stamped at this exact
checkout HEAD (or when A2_3108_REQUIRE_LOCAL_TARGETS=1), while staged/reused
base cards (e.g. pr-qualify cmd-opt-fast archive reuse) may lack unbuilt
intermediate host targets -- the shipped card binaries are still exercised
and any local target that does exist must match exactly.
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

ROOT = Path(__file__).resolve().parents[2]
TOOLS = ("ps", "kill", "uptime", "free")
CARD = Path(os.environ.get(
    "A2_3108_HDV", str(ROOT / "build" / "disks" / "maux-direct-workstation.hdv")))
A2MINIX = Path(os.environ.get(
    "A2_3108_A2MINIX", str(ROOT / "build" / "tools" / "a2minix")))
RUNROOT = "/root/a3108"

KILL_USAGE = b"usage: kill [-s name | -signo] pid ... | kill -l\n"
KILL_SIGS = b"HUP INT QUIT KILL TERM\n"
UPTIME_USAGE = b"usage: uptime [-p]\n"
FREE_USAGE = b"usage: free [-b|-k|-m]\n"
FREE_HEADER = b"                   total       used       free     cached  available\n"
FREE_MAINRAM = b"MainRAM:  64 KiB fixed (kernel flat + VFS/drivers + video/io)\n"
PS_HEADER = " PID S BANK PPID  NI COMMAND"
PS_INIT_ROW = "   1 S   01    0   0 [init]"
PS_IDLE_ROW = "   2 R   02    0   0 [idle]"


def fail(msg):
    raise RuntimeError(msg)


def guest_norm(raw):
    """Guest maux text -> plain ASCII LF lines for model comparison."""
    out = bytearray()
    for b in raw:
        c = b & 0x7F
        out.append(0x0A if c == 0x0D else c)
    return bytes(out)


def guest_encode(norm):
    """Plain ASCII LF lines -> expected maux text wire bytes."""
    return bytes((0x0D if b == 0x0A else b) | 0x80 for b in norm)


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


# --------------------------------------------------------------- models ----
def sh_quote(s):
    if s == "":
        return "''"
    if re.fullmatch(r"[A-Za-z0-9_./:=+,-]+", s):
        return s
    return "'" + s.replace("'", "'\\''") + "'"


def cmd_join(prog, args):
    return prog + ((" " + " ".join(sh_quote(a) for a in args)) if args else "")


def parse_pid_byte(s):
    """kill.s PARSEPID: nonempty decimal digits, no wrap past 255."""
    if not s or any(c < "0" or c > "9" for c in s):
        return None
    v = 0
    for c in s:
        v = v * 10 + (ord(c) - 48)
        if v > 255:
            return None
    return v


KILL_SIGNAMES = {
    "HUP": 1, "INT": 2, "QUIT": 3, "KILL": 9, "TERM": 15,
}


def kill_matchsig(s):
    if not s:
        return None
    if s[0] >= "0" and s[0] <= "9":
        return parse_pid_byte(s)
    up = s.upper()
    return KILL_SIGNAMES.get(up)


def kill_model(args):
    """Independent model of shipped src/bin/kill.s (classic asm)."""
    if not args:
        return 2, b"", KILL_USAGE
    pids = []
    a0 = args[0]
    if a0 == "-l":
        return 0, KILL_SIGS, b""
    if a0 == "-s":
        if len(args) < 2:
            return 2, b"", KILL_USAGE
        sig = kill_matchsig(args[1])
        if sig is None:
            return 2, b"", KILL_USAGE
        pids = args[2:]
    elif a0.startswith("-") and len(a0) > 1:
        sig = parse_pid_byte(a0[1:])
        if sig is None:
            return 2, b"", KILL_USAGE
        pids = args[1:]
    elif a0 == "-":
        return 2, b"", KILL_USAGE
    else:
        pids = args

    err = bytearray()
    npids = 0
    errflag = 0
    for p in pids:
        v = parse_pid_byte(p)
        if v is None:
            err.extend(b"kill: " + p.encode("ascii") + b": bad pid\n")
            continue
        npids += 1
        if v in (1, 2):
            err.extend(b"kill: " + p.encode("ascii") + b": cannot kill\n")
            errflag = 1
        elif v == 0 or v >= 48:
            err.extend(b"kill: " + p.encode("ascii") + b": no such process\n")
            errflag = 1
        else:
            # Static model never targets a live pid in 3..47; fail closed.
            fail("kill_model: use a live-sequence case for pid %d" % v)
    if npids == 0:
        err.extend(KILL_USAGE)
        return 2, b"", bytes(err)
    return (1 if errflag else 0), b"", bytes(err)


UPT_DEF_RE = re.compile(
    r"^ up (?:(\d+) days?, )?(\d+):(\d{2}):(\d{2}),  (\d+) procs "
    r"\((\d+) runnable\),  timer: (none|mouse-vbl|mb-via|coop),  "
    r"cpu\(meas\): (\d+)% us, (\d+)% sy, (\d+)% id\n$")
UPT_PRETTY_RE = re.compile(
    r"^up (?:(\d+) days?, )?(?:(\d+) hours?, )?(\d+) min, (\d+) sec\n$")


def validate_uptime_default(text):
    fails = []
    m = UPT_DEF_RE.fullmatch(text.decode("latin-1"))
    if not m:
        return ["default uptime format mismatch: %r" % text[:200]]
    days, hrs, mins, secs, procs, run, timer, us, sy, idl = m.groups()
    if int(hrs) >= 24:
        fails.append("hours %s out of range" % hrs)
    if int(mins) >= 60:
        fails.append("minutes %s out of range" % mins)
    if int(secs) >= 60:
        fails.append("seconds %s out of range" % secs)
    if not (4 <= int(procs) <= 48):
        fails.append("procs %s outside 4..48" % procs)
    if not (1 <= int(run) <= int(procs)):
        fails.append("runnable %s outside 1..procs" % run)
    if timer not in ("none", "mouse-vbl", "mb-via", "coop"):
        fails.append("bad timer name %r" % timer)
    vals = [int(us), int(sy), int(idl)]
    if any(v > 100 for v in vals):
        fails.append("cpu percentage >100: %r" % vals)
    if not (97 <= sum(vals) <= 100):
        fails.append("cpu percentages do not partition ticks: %r sum=%d" %
                     (vals, sum(vals)))
    return fails


def validate_uptime_pretty(text):
    fails = []
    m = UPT_PRETTY_RE.fullmatch(text.decode("latin-1"))
    if not m:
        return ["pretty uptime format mismatch: %r" % text[:200]]
    days, hours, mins, secs = m.groups()
    if days is not None and int(days) < 1:
        fails.append("pretty days present but zero")
    if hours is not None:
        hv = int(hours)
        if hv < 1 or hv >= 24:
            fails.append("pretty hours %s outside 1..23" % hours)
    if int(mins) >= 60:
        fails.append("pretty mins %s out of range" % mins)
    if int(secs) >= 60:
        fails.append("pretty secs %s out of range" % secs)
    return fails


def validate_free(text, unit):
    fails = []
    if not text.endswith(b"\n"):
        return ["free output missing final newline: %r" % text[-80:]]
    lines = text[:-1].split(b"\n")
    if len(lines) != 5:
        return ["free output must be 5 lines, got %d: %r" % (len(lines), lines[:6])]
    if lines[0] + b"\n" != FREE_HEADER:
        fails.append("free header mismatch: %r" % lines[0])
    if lines[3] + b"\n" != FREE_MAINRAM:
        fails.append("free MainRAM line mismatch: %r" % lines[3])

    def fmt10(v):
        return "%10d" % v

    # ProcBanks line
    s = lines[1].decode("latin-1")
    m = re.fullmatch(
        r"ProcBanks: +(\d+) +(\d+) +(\d+) +(\d+) +(\d+)  \((\d+)/(\d+) banks\)", s)
    if not m:
        fails.append("ProcBanks line format mismatch: %r" % s)
    else:
        total, used, free, lazy, avail, pnum, pden = [int(x) for x in m.groups()]
        rebuilt = ("ProcBanks:" + fmt10(total) + " " + fmt10(used) + " " +
                   fmt10(free) + " " + fmt10(lazy) + " " + fmt10(avail) +
                   "  (%d/%d banks)" % (pnum, pden))
        if rebuilt != s:
            fails.append("ProcBanks column widths mismatch: %r != %r" % (s, rebuilt))
        mult = {"k": 1, "b": 1024, "m": 1024}[unit]
        if unit in ("k", "b"):
            step = 64 * mult
            if total != pden * step:
                fails.append("ProcBanks total %d != %d*%d" % (total, pden, step))
            if used != pnum * step:
                fails.append("ProcBanks used %d != %d*%d" % (used, pnum, step))
            if free % step or lazy % step:
                fails.append("ProcBanks free/lazy not bank multiples: %d/%d" %
                             (free, lazy))
            if used + free + lazy != total:
                fails.append("ProcBanks used+free+lazy != total")
            if avail != free + lazy:
                fails.append("ProcBanks available != free+cached")
            fb, lb = free // step, lazy // step
            if pnum + fb + lb != pden:
                fails.append("ProcBanks banks %d+%d+%d != %d" %
                             (pnum, fb, lb, pden))
        else:  # -m floors KiB->MiB per field
            if total != (pden * 64) // 1024:
                fails.append("ProcBanks -m total %d != floor(%d*64/1024)" %
                             (total, pden))
            if used != (pnum * 64) // 1024:
                fails.append("ProcBanks -m used %d != floor(%d*64/1024)" %
                             (used, pnum))
            if not (0 <= avail - (free + lazy) <= 1):
                fails.append("ProcBanks -m available/free+lazy floor mismatch")
            if not (0 <= total - (used + avail) <= 1):
                fails.append("ProcBanks -m total/used+avail floor mismatch")
            if not (0 <= total - (used + free + lazy) <= 2):
                fails.append("ProcBanks -m total partition floor mismatch")

    # DataPool line
    s = lines[2].decode("latin-1")
    m = re.fullmatch(
        r"DataPool: +(\d+) +(\d+) +(\d+) +(\d+) +(\d+)  \((\d+)/(\d+) banks\)", s)
    if not m:
        fails.append("DataPool line format mismatch: %r" % s)
    else:
        total, used, free, cached, avail, pnum, pden = [int(x) for x in m.groups()]
        rebuilt = ("DataPool: " + fmt10(total) + " " + fmt10(used) + " " +
                   fmt10(free) + " " + fmt10(cached) + " " + fmt10(avail) +
                   "  (%d/%d banks)" % (pnum, pden))
        if rebuilt != s:
            fails.append("DataPool column widths mismatch: %r != %r" % (s, rebuilt))
        mult = {"k": 1, "b": 1024, "m": 1024}[unit]
        if unit in ("k", "b"):
            step = 64 * mult
            if pnum > pden:
                fails.append("DataPool used banks > total")
            if total != pden * step:
                fails.append("DataPool total %d != %d*%d" % (total, pden, step))
            if used != pnum * step:
                fails.append("DataPool used %d != %d*%d" % (used, pnum, step))
            if free != (pden - pnum) * step:
                fails.append("DataPool free %d != (%d-%d)*%d" %
                             (free, pden, pnum, step))
            if cached != 0:
                fails.append("DataPool cached must be 0")
            if avail != free:
                fails.append("DataPool available != free")
            if used + free != total:
                fails.append("DataPool used+free != total")
        else:
            if pnum > pden:
                fails.append("DataPool used banks > total")
            if total != (pden * 64) // 1024:
                fails.append("DataPool -m total floor mismatch")
            if used != (pnum * 64) // 1024:
                fails.append("DataPool -m used floor mismatch")
            if free != ((pden - pnum) * 64) // 1024:
                fails.append("DataPool -m free floor mismatch")
            if cached != 0 or avail != free:
                fails.append("DataPool -m cached/available mismatch")

    # Kernel line
    s = lines[4].decode("latin-1")
    m = re.fullmatch(
        r"Kernel:   OFT (\d+)/(\d+) open, Pipes (\d+)/(\d+) active", s)
    if not m:
        fails.append("Kernel line format mismatch: %r" % s)
    else:
        ou, om, pu, pm = [int(x) for x in m.groups()]
        if om != 16 or pm != 8:
            fails.append("Kernel maxima changed: OFT %d Pipes %d" % (om, pm))
        if not (0 <= ou <= om and 0 <= pu <= pm):
            fails.append("Kernel used exceeds max: OFT %d/%d Pipes %d/%d" %
                         (ou, om, pu, pm))
    return fails


PS_ROW_RE = re.compile(r"^(.{4}) ([RSTZ]) {3}([0-9A-F]{2}) (.{4}) (.{3}) (.+)$")


def validate_ps(text, expected_self="ps", self_last=True, expected_rows=None):
    fails = []
    s = text.decode("latin-1")
    if not s.endswith("\n"):
        return ["ps output missing final newline: %r" % s[-120:]]
    lines = s[:-1].split("\n")
    if not lines or lines[0] != PS_HEADER:
        fails.append("ps header mismatch: %r" % (lines[0] if lines else ""))
        return fails
    if len(lines) < 7:
        fails.append("ps output too short: %d lines" % len(lines))
        return fails
    if expected_rows is not None and len(lines) - 1 != expected_rows:
        fails.append("ps expected %d process rows, got %d" %
                     (expected_rows, len(lines) - 1))
    if lines[1] != PS_INIT_ROW:
        fails.append("ps init row mismatch: %r" % lines[1])
    if lines[2] != PS_IDLE_ROW:
        fails.append("ps idle row mismatch: %r" % lines[2])
    rows = []
    pids = []
    banks = []
    by_pid = {}
    for i, line in enumerate(lines[1:], 1):
        m = PS_ROW_RE.fullmatch(line)
        if not m:
            fails.append("ps row %d format mismatch: %r" % (i, line))
            continue
        pid_s, state, bank, ppid_s, ni_s, cmd = m.groups()
        try:
            pid = int(pid_s)
            ppid = int(ppid_s)
        except ValueError:
            fails.append("ps row %d non-numeric pid/ppid: %r" % (i, line))
            continue
        if pid_s != "%4d" % pid:
            fails.append("ps row %d PID width mismatch: %r" % (i, line))
        if ppid_s != "%4d" % ppid:
            fails.append("ps row %d PPID width mismatch: %r" % (i, line))
        if ni_s == "  -":
            fails.append("ps row %d NI '-' (kernel CRED op refused)" % i)
        else:
            if not re.fullmatch(r" {0,2}-?\d{1,2}", ni_s):
                fails.append("ps row %d NI width/value mismatch: %r" % (i, line))
            else:
                ni = int(ni_s)
                if not (-20 <= ni <= 19):
                    fails.append("ps row %d NI %d out of range" % (i, ni))
                if ni_s != "%3d" % ni:
                    fails.append("ps row %d NI width mismatch: %r" % (i, ni_s))
                if ni != 0:
                    fails.append("ps row %d unexpected NI %d" % (i, ni))
        if not (1 <= len(cmd) <= 63):
            fails.append("ps row %d command length %d outside 1..63" %
                         (i, len(cmd)))
        if any(ord(c) < 0x20 or ord(c) > 0x7E for c in cmd):
            fails.append("ps row %d command not printable ASCII" % i)
        if cmd != cmd.strip():
            fails.append("ps row %d command has edge whitespace" % i)
        pids.append(pid)
        banks.append(bank)
        by_pid[pid] = (state, ppid, cmd)
        rows.append((pid, state, bank, ppid, ni_s, cmd))
    if len(pids) != len(set(pids)):
        fails.append("ps duplicate PIDs: %r" % pids)
    if pids != sorted(pids):
        fails.append("ps rows not in ascending PID order: %r" % pids)
    if len(banks) != len(set(banks)):
        fails.append("ps duplicate process banks: %r" % banks)
    for pid, state, bank, ppid, ni_s, cmd in rows:
        if pid in (1, 2):
            if ppid != 0:
                fails.append("ps kernel-made pid %d PPID != 0" % pid)
        else:
            if ppid == 0 or ppid not in by_pid:
                fails.append("ps pid %d references absent PPID %d" % (pid, ppid))
            elif ppid >= pid:
                fails.append("ps pid %d PPID %d not older" % (pid, ppid))
    self_rows = [r for r in rows if r[5] == expected_self]
    if len(self_rows) != 1:
        fails.append("ps expected exactly one self row %r, got %d" %
                     (expected_self, len(self_rows)))
    else:
        sp = self_rows[0]
        if sp[1] != "R":
            fails.append("ps self row state %s != R" % sp[1])
        if self_last and sp[0] != rows[-1][0]:
            fails.append("ps self row pid %d is not last (max %d)" %
                         (sp[0], rows[-1][0]))
        parent = by_pid.get(sp[3])
        if not parent or ("msh" not in parent[2]):
            fails.append("ps self row PPID %d parent not a shell: %r" %
                         (sp[3], parent))
    return fails


def validate_ps_wc(text):
    m = re.fullmatch(r"(\d+)\n", text.decode("latin-1"))
    if not m:
        return ["ps | wc -l output not a line count: %r" % text[:120]]
    n = int(m.group(1))
    if not (6 <= n <= 24):
        return ["ps | wc -l count %d outside 6..24" % n]
    return []


def self_check_models():
    # kill: pinned independent vectors from the shipped kill.s contract.
    if kill_model(["-l"]) != (0, KILL_SIGS, b""):
        fail("kill -l model vector")
    if kill_model(["-s", "term", "200"]) != (
            1, b"", b"kill: 200: no such process\n"):
        fail("kill -s name dead model vector")
    if kill_model(["3x"]) != (
            2, b"", b"kill: 3x: bad pid\n" + KILL_USAGE):
        fail("kill bad pid model vector")
    if kill_model(["-0", "1", "200"]) != (
            1, b"", b"kill: 1: cannot kill\nkill: 200: no such process\n"):
        fail("kill mixed failure model vector")
    if kill_model(["-"]) != (2, b"", KILL_USAGE):
        fail("kill lone-dash model vector")
    if kill_model(["200", "-9"]) != (
            1, b"", b"kill: 200: no such process\nkill: -9: bad pid\n"):
        fail("kill trailing bad pid model vector")

    # uptime validators against a captured probe line and a negative control.
    up_def = (b" up 00:03:57,  9 procs (3 runnable),  timer: mb-via,  "
              b"cpu(meas): 49% us, 49% sy, 1% id\n")
    if validate_uptime_default(up_def):
        fail("uptime default validator rejected probe vector: %r" %
             validate_uptime_default(up_def))
    if not validate_uptime_default(b" up bad\n"):
        fail("uptime default validator accepted bad input")
    up_p = b"up 4 min, 5 sec\n"
    if validate_uptime_pretty(up_p):
        fail("uptime pretty validator rejected probe vector")
    if validate_uptime_pretty(b"up 99 min, 0 sec\n") == []:
        fail("uptime pretty validator accepted mins out of range")

    # free validators against captured probe -k/-b/-m outputs.
    fk = (b"                   total       used       free     cached  available\n"
          b"ProcBanks:      3072        640       1856        576       2432  (10/48 banks)\n"
          b"DataPool:        896          0        896          0        896  (0/14 banks)\n"
          b"MainRAM:  64 KiB fixed (kernel flat + VFS/drivers + video/io)\n"
          b"Kernel:   OFT 4/16 open, Pipes 2/8 active\n")
    fb = (b"                   total       used       free     cached  available\n"
          b"ProcBanks:   3145728     655360    1900544     589824    2490368  (10/48 banks)\n"
          b"DataPool:     917504          0     917504          0     917504  (0/14 banks)\n"
          b"MainRAM:  64 KiB fixed (kernel flat + VFS/drivers + video/io)\n"
          b"Kernel:   OFT 4/16 open, Pipes 2/8 active\n")
    fm = (b"                   total       used       free     cached  available\n"
          b"ProcBanks:         3          0          1          0          2  (10/48 banks)\n"
          b"DataPool:          0          0          0          0          0  (0/14 banks)\n"
          b"MainRAM:  64 KiB fixed (kernel flat + VFS/drivers + video/io)\n"
          b"Kernel:   OFT 4/16 open, Pipes 2/8 active\n")
    for unit, data in (("k", fk), ("b", fb), ("m", fm)):
        bad = validate_free(data, unit)
        if bad:
            fail("free -%s validator rejected probe vector: %r" % (unit, bad))
    if validate_free(fk, "b") == []:
        fail("free validator accepted k output as b")
    corrupt = fk.replace(b"640", b"641")
    if validate_free(corrupt, "k") == []:
        fail("free validator accepted non-bank-multiple corruption")

    # ps validator against captured probe snapshot and negative controls.
    ps_probe = (
        " PID S BANK PPID  NI COMMAND\n"
        "   1 S   01    0   0 [init]\n"
        "   2 R   02    0   0 [idle]\n"
        "   3 R   03    1   0 msh\n"
        "   4 S   04    3   0 /bin/msh.real\n"
        "  14 S   0E    4   0 msh /root/a3108/master.msh\n"
        "  15 S   0F   14   0 /bin/msh.real /root/a3108/master.msh\n"
        "  16 S   10   15   0 msh /root/a3108/c0.msh\n"
        "  17 S   11   16   0 /bin/msh.real /root/a3108/c0.msh\n"
        "  18 R   12   17   0 ps\n").encode("ascii")
    bad = validate_ps(ps_probe)
    if bad:
        fail("ps validator rejected probe vector: %r" % bad)
    if validate_ps(ps_probe.replace(PS_HEADER.encode(), b"PID S BANK")) == []:
        fail("ps validator accepted malformed header")
    if validate_ps(ps_probe.replace(b"  18 R   12", b"  18 R   10")) == []:
        fail("ps validator accepted duplicate bank")


# --------------------------------------------------------------- cases -----
@dataclass
class Case:
    cid: str
    tool: str
    cmd: str
    rc: int
    out: Optional[bytes]
    err: bytes
    validator: object
    note: str
    group: str


CASES = []
_SEEN = set()


def register(cid, tool, cmd, rc, out, err, note, validator=None, group=""):
    if cid in _SEEN:
        fail("duplicate case id %s" % cid)
    _SEEN.add(cid)
    CASES.append(Case(cid, tool, cmd, rc, out, err, validator, note, group))


def reg_static(cid, tool, args, note, res=None, cmd=None, group=""):
    if cmd is None:
        cmd = cmd_join(tool, args)
    if res is None:
        if tool == "kill":
            res = kill_model(args)
        else:
            fail("reg_static needs explicit res for %s" % tool)
    rc, out, err = res
    register(cid, tool, cmd, rc, out, err, note, group=group)


def reg_kill(cid, args, note, group=""):
    reg_static(cid, "kill", args, note, res=kill_model(args), group=group)


def reg_dynamic(cid, tool, cmd, validator, note, group="", rc=0, err=b"",
                out=None):
    register(cid, tool, cmd, rc, out, err, note, validator=validator,
             group=group)


def reg_uptime(cid, args, note, kind="default"):
    cmd = cmd_join("uptime", args)
    v = validate_uptime_default if kind == "default" else validate_uptime_pretty
    reg_dynamic(cid, "uptime", cmd, v, note)


def reg_free(cid, args, note, unit="k"):
    cmd = cmd_join("free", args)
    reg_dynamic(cid, "free", cmd, lambda b: validate_free(b, unit), note)


def reg_ps(cid, args, note, expected_self=None, self_last=True, cmd=None):
    if cmd is None:
        cmd = cmd_join("ps", args)
    if expected_self is None:
        expected_self = ("ps" + (" " + " ".join(args) if args else ""))[:63]
    reg_dynamic(cid, "ps", cmd,
                lambda b: validate_ps(b, expected_self, self_last), note)


def build_cases():
    # ------------------------------------------------------------- kill ----
    reg_kill("kx01", ["-l"], "-l lists the five maux signal names")
    reg_kill("kx02", ["-l", "200"], "-l ignores extra operands and exits 0")
    reg_kill("kx03", [], "no operands -> usage rc2")
    reg_kill("kx04", ["-s"], "-s without name -> usage rc2")
    reg_kill("kx05", ["-s", "TERM"], "-s NAME without pid -> usage rc2")
    reg_kill("kx06", ["-s", "BOGUS", "200"], "unknown signal name -> usage rc2")
    reg_kill("kx07", ["-s", "", "200"], "empty signal name -> usage rc2")
    reg_kill("kx08", ["-s", "256", "200"], "signal number >255 -> usage rc2")
    reg_kill("kx09", ["-s", "term", "200"],
             "-s lowercase term accepted, dead pid diagnostic rc1")
    reg_kill("kx10", ["-s", "TERM", "200"], "-s TERM dead pid rc1")
    reg_kill("kx11", ["-s", "TeRm", "200"], "-s mixed-case term dead pid rc1")
    reg_kill("kx12", ["-s", "KILL", "200"], "-s KILL dead pid rc1")
    reg_kill("kx13", ["-s", "HUP", "200"], "-s HUP dead pid rc1")
    reg_kill("kx14", ["-s", "9", "200"], "-s numeric 9 dead pid rc1")
    reg_kill("kx15", ["-s", "0", "200"], "-s numeric 0 dead pid rc1")
    reg_kill("kx16", ["-s", "15", "200"], "-s numeric 15 dead pid rc1")
    reg_kill("kx17", ["-9"], "signo without pid -> usage rc2")
    reg_kill("kx18", ["-9", "200"], "-9 dead pid -> no such process rc1")
    reg_kill("kx19", ["-0", "200"], "-0 dead pid -> no such process rc1")
    reg_kill("kx20", ["-0", "1"], "-0 init -> cannot kill rc1")
    reg_kill("kx21", ["-0", "2"], "-0 idle -> cannot kill rc1")
    reg_kill("kx22", ["-0", "0"], "-0 pid 0 -> no such process rc1")
    reg_kill("kx23", ["200"], "default TERM dead pid -> rc1, no usage")
    reg_kill("kx24", ["201"], "dead pid 201 -> rc1, no usage")
    reg_kill("kx25", ["200", "200"], "repeated dead pid diagnosed twice rc1")
    reg_kill("kx26", ["-9", "200", "201"],
             "two dead pids -> two diagnostics, rc1")
    reg_kill("kx27", ["-0", "1", "200"],
             "mixed cannot-kill + no-such-process, rc1")
    reg_kill("kx28", ["1"], "pid 1 root-tier cannot kill rc1")
    reg_kill("kx29", ["-s", "TERM", "1"], "TERM pid 1 cannot kill rc1")
    reg_kill("kx30", ["999"], "pid >255 -> bad pid + usage rc2")
    reg_kill("kx31", ["256"], "pid 256 -> bad pid + usage rc2")
    reg_kill("kx32", ["3x"], "non-numeric pid -> bad pid + usage rc2")
    reg_kill("kx33", [""], "empty pid -> bad pid + usage rc2")
    reg_kill("kx34", ["+1"], "leading plus pid -> bad pid + usage rc2")
    reg_kill("kx35", ["1 "], "trailing-space pid -> bad pid + usage rc2")
    reg_kill("kx36", ["-9", "-15"],
             "bad negative operand after signo -> bad pid + usage rc2")
    reg_kill("kx37", ["-x"], "unknown -option -> usage rc2")
    reg_kill("kx38", ["-"], "lone '-' -> usage rc2, no bad-pid line")
    reg_kill("kx39", ["--"], "bare '--' -> usage rc2")
    reg_kill("kx40", ["--", "200"], "'--' is not a kill option -> usage rc2")
    reg_kill("kx41", ["200", "-9"],
             "well-formed pid then bad option-looking pid -> rc1")
    reg_kill("kx42", ["-s", "kill", "200", "201"],
             "-s lowercase kill, two dead pids rc1")
    reg_kill("kx43", ["-0", "1", "-1"],
             "cannot kill + bad pid -1, rc1 no usage")

    # live kill sequence (all cases in one chunk/group)
    g = "kill_live1"
    reg_static("kl01", "kill", [], "background busy builtin shell starts",
               res=(0, b"", b""), cmd="while :; do :; done &", group=g)
    reg_static("kl02", "kill", [], "capture background shell pid in p",
               res=(0, b"", b""), cmd="p=$!", group=g)
    reg_static("kl03", "kill", [], "kill -0 live background shell -> rc0",
               res=(0, b"", b""), cmd="kill -0 $p", group=g)
    reg_dynamic("kl04", "ps", "ps",
                lambda b: validate_ps(b, "ps", expected_rows=10),
                "ps shows exactly one extra live background shell row", group=g)
    reg_static("kl05", "kill", [], "default TERM kills live background shell",
               res=(0, b"", b""), cmd="kill $p", group=g)
    reg_static("kl06", "kill", [], "wait reports signal-killed status 128",
               res=(128, b"", b""), cmd="wait $p", group=g)
    reg_dynamic("kl07", "ps", "ps",
                lambda b: validate_ps(b, "ps", expected_rows=9),
                "ps after live TERM has no leftover shell", group=g)

    g = "kill_live2"
    reg_static("kl08", "kill", [], "second background busy shell starts",
               res=(0, b"", b""), cmd="while :; do :; done &", group=g)
    reg_static("kl09", "kill", [], "capture second background pid",
               res=(0, b"", b""), cmd="p=$!", group=g)
    reg_static("kl10", "kill", [], "kill -s KILL live background shell rc0",
               res=(0, b"", b""), cmd="kill -s KILL $p", group=g)
    reg_static("kl11", "kill", [], "wait after -s KILL -> status 128",
               res=(128, b"", b""), cmd="wait $p", group=g)
    reg_dynamic("kl12", "ps", "ps",
                lambda b: validate_ps(b, "ps", expected_rows=9),
                "ps clean after -s KILL sequence", group=g)

    g = "kill_live3"
    reg_static("kl13", "kill", [], "third background busy shell starts",
               res=(0, b"", b""), cmd="while :; do :; done &", group=g)
    reg_static("kl14", "kill", [], "capture third background pid",
               res=(0, b"", b""), cmd="p=$!", group=g)
    reg_static("kl15", "kill", [], "kill -9 live background shell rc0",
               res=(0, b"", b""), cmd="kill -9 $p", group=g)
    reg_static("kl16", "kill", [], "wait after -9 -> status 128",
               res=(128, b"", b""), cmd="wait $p", group=g)
    reg_dynamic("kl17", "ps", "ps",
                lambda b: validate_ps(b, "ps", expected_rows=9),
                "ps clean after -9 sequence", group=g)

    # --------------------------------------------------------------- ps ----
    reg_ps("ps01", [], "plain ps structural/process-tree validation")
    reg_ps("ps02", ["-h"], "ps ignores -h (no option parser), self row reflects")
    reg_ps("ps03", ["--help"], "ps ignores --help, self row reflects")
    reg_ps("ps04", ["foo"], "ps ignores extra operand, self row reflects")
    reg_ps("ps05", ["-x"], "ps ignores unknown short option")
    reg_ps("ps06", ["-"], "ps ignores lone dash")
    reg_ps("ps07", ["--"], "ps ignores bare double dash")
    reg_ps("ps08", ["a b", "c"], "ps joins argv with spaces (quotes gone)",
           expected_self="ps a b c")
    long_arg = "A" * 80
    reg_ps("ps09", [long_arg], "ps truncates non-console COMMAND to 63 chars",
           expected_self=("ps " + long_arg)[:63])
    reg_ps("ps10", [], "ps | cat pipeline preserves full row format",
           cmd="ps | cat", expected_self="ps", self_last=False)
    reg_dynamic("ps11", "ps", "ps | wc -l", validate_ps_wc,
                "ps | wc -l yields a plausible row count rc0")
    reg_static("ps12", "ps", None, "ps | rgrep init row exact",
               res=(0, b"   1 S   01    0   0 [init]\n", b""),
               cmd="ps | rgrep '\\[init\\]'")
    reg_static("ps13", "ps", None, "ps | rgrep -q idle exits 0",
               res=(0, b"G=0\n", b""),
               cmd="ps | rgrep -q '\\[idle\\]'; echo G=$?")
    reg_dynamic("ps14", "ps", "ps > /root/a3108/ps.txt; cat /root/a3108/ps.txt",
                lambda b: validate_ps(b, "ps"),
                "ps redirection to file then cat output")

    # ----------------------------------------------------------- uptime ----
    reg_uptime("up01", [], "default uptime measured-CPU report")
    reg_uptime("up02", ["-p"], "pretty -p form", kind="pretty")
    reg_uptime("up03", ["-p", "-p"], "repeated -p accepted", kind="pretty")
    reg_uptime("up04", ["-pp"], "combined -pp accepted", kind="pretty")
    reg_uptime("up05", ["extra"], "extra operand ignored (default output)")
    reg_uptime("up06", ["-p", "extra"], "extra operand after -p ignored",
               kind="pretty")
    reg_uptime("up07", ["-"], "lone dash treated as operand (default output)")
    reg_uptime("up08", ["--", "-p"], "-- stops options, -p is an operand",
               kind="default")
    reg_dynamic("up09", "uptime", "uptime | wc -l",
                lambda b: [] if b == b"1\n" else ["wc -l %r != 1" % b],
                "uptime default pipe emits exactly one line")
    reg_dynamic("up10", "uptime", "uptime -p | wc -l",
                lambda b: [] if b == b"1\n" else ["wc -l %r != 1" % b],
                "uptime -p pipe emits exactly one line")
    reg_static("up11", "uptime", None, "uptime -p | rgrep ^up exits 0",
               res=(0, b"G=0\n", b""),
               cmd="uptime -p | rgrep -q '^up '; echo G=$?")
    reg_dynamic("up12", "uptime",
                "uptime -p > /root/a3108/up.txt; cat /root/a3108/up.txt",
                validate_uptime_pretty,
                "uptime -p redirection then cat")
    reg_static("up13", "uptime", None, "-h prints usage rc0 stderr",
               res=(0, b"", UPTIME_USAGE), cmd="uptime -h")
    reg_static("up14", "uptime", None, "--help prints usage rc0 stderr",
               res=(0, b"", UPTIME_USAGE), cmd="uptime --help")
    reg_static("up15", "uptime", None, "unknown -x -> illegal option + usage rc1",
               res=(1, b"", b"uptime: illegal option -- x\n" + UPTIME_USAGE),
               cmd="uptime -x")
    reg_static("up16", "uptime", None, "-x -p still illegal option rc1",
               res=(1, b"", b"uptime: illegal option -- x\n" + UPTIME_USAGE),
               cmd="uptime -x -p")
    reg_static("up17", "uptime", None, "-p -x illegal option rc1, no stdout",
               res=(1, b"", b"uptime: illegal option -- x\n" + UPTIME_USAGE),
               cmd="uptime -p -x")

    # ------------------------------------------------------------- free ----
    reg_free("fr01", [], "default free -k report")
    reg_free("fr02", ["-k"], "-k explicit KiB report", unit="k")
    reg_free("fr03", ["-b"], "-b byte scaling report", unit="b")
    reg_free("fr04", ["-m"], "-m MiB floor scaling report", unit="m")
    reg_free("fr05", ["-bk"], "combined -bk: last flag k wins", unit="k")
    reg_free("fr06", ["-kb"], "combined -kb: last flag b wins", unit="b")
    reg_free("fr07", ["-bm"], "combined -bm: last flag m wins", unit="m")
    reg_free("fr08", ["-mb"], "combined -mb: last flag b wins", unit="b")
    reg_free("fr09", ["-mk"], "combined -mk: last flag k wins", unit="k")
    reg_free("fr10", ["-km"], "combined -km: last flag m wins", unit="m")
    reg_free("fr11", ["-b", "-k"], "separate -b -k: k wins", unit="k")
    reg_free("fr12", ["-k", "-b"], "separate -k -b: b wins", unit="b")
    reg_free("fr13", ["-m", "-k"], "separate -m -k: k wins", unit="k")
    reg_free("fr14", ["extra"], "extra operand ignored (default k)")
    reg_free("fr15", ["-b", "extra"], "extra operand after -b ignored", unit="b")
    reg_free("fr16", ["--", "extra"], "-- stops options, extra ignored")
    reg_free("fr17", ["-"], "lone dash treated as operand (default k)")
    reg_dynamic("fr18", "free", "free | wc -l",
                lambda b: [] if b == b"5\n" else ["wc -l %r != 5" % b],
                "free pipe emits exactly five lines")
    reg_dynamic("fr19", "free",
                "free -k > /root/a3108/free.txt; cat /root/a3108/free.txt",
                lambda b: validate_free(b, "k"),
                "free -k redirection then cat")
    reg_static("fr20", "free", None, "-h prints usage rc0 stderr",
               res=(0, b"", FREE_USAGE), cmd="free -h")
    reg_static("fr21", "free", None, "--help prints usage rc0 stderr",
               res=(0, b"", FREE_USAGE), cmd="free --help")
    reg_static("fr22", "free", None, "unknown -x -> illegal option + usage rc1",
               res=(1, b"", b"free: illegal option -- x\n" + FREE_USAGE),
               cmd="free -x")
    reg_static("fr23", "free", None, "-xb illegal option rc1",
               res=(1, b"", b"free: illegal option -- x\n" + FREE_USAGE),
               cmd="free -xb")
    reg_static("fr24", "free", None, "-bx illegal option rc1",
               res=(1, b"", b"free: illegal option -- x\n" + FREE_USAGE),
               cmd="free -bx")
    reg_static("fr25", "free", None, "-b -x illegal option rc1, no report",
               res=(1, b"", b"free: illegal option -- x\n" + FREE_USAGE),
               cmd="free -b -x")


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
        lines.append("echo A3108X:%s >> $O" % c.cid)
        lines.append("echo A3108X:%s >> $L" % c.cid)
        lines.append("%s >> $O 2>> $L" % c.cmd)
        lines.append("echo A3108R:%s=$? >> $L" % c.cid)
        lines.append("echo A3108Y:%s >> $O" % c.cid)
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


def head_commit():
    try:
        r = subprocess.run(["git", "-C", str(ROOT), "rev-parse", "--verify", "HEAD"],
                           capture_output=True, text=True, timeout=10)
    except (OSError, subprocess.SubprocessError):
        return None
    sha = r.stdout.strip()
    if r.returncode == 0 and re.fullmatch(r"[0-9a-f]{40}", sha):
        return sha
    return None


def card_release_sha(a2m, card):
    r = run_cmd([a2m, "cat", card, "/etc/wozix-release"], allow_fail=True)
    if r.returncode != 0:
        return None
    parts = r.stdout.decode("latin-1").strip().split()
    if parts and re.fullmatch(r"[0-9a-f]{40}", parts[0]):
        return parts[0]
    return None


def check_card_tools(a2m, card):
    listing = run_cmd([a2m, "ls", card, "/bin"]).stdout.decode("latin-1").split()
    for t in TOOLS:
        if t not in listing:
            fail("/bin/%s missing from card /bin" % t)
    bins = {}
    expected = {
        "ps": ROOT / "third_party" / "src" / "maux-patched" / "build" / "ps.bin",
        "kill": ROOT / "third_party" / "src" / "maux-patched" / "build" / "kill.bin",
        "uptime": ROOT / "build" / "bin" / "maux-llvm" / "uptime.bin",
        "free": ROOT / "build" / "bin" / "maux-llvm" / "free.bin",
    }
    stamp = card_release_sha(a2m, card)
    head = head_commit()
    strict = (os.environ.get("A2_3108_REQUIRE_LOCAL_TARGETS", "") == "1"
              or (stamp is not None and head is not None and stamp == head))
    print("A2-3108 provenance: %s (card stamp %s, HEAD %s)" % (
        "strict local targets" if strict else "staged/reused card",
        (stamp or "none")[:12], (head or "none")[:12]))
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
        if exp.exists():
            if exp.read_bytes() != data:
                fail("provenance drift: card %s differs from %s" % (p, exp))
            provenance = "matches local target"
        elif strict:
            fail("local provenance target missing for %s: %s" % (t, exp))
            provenance = ""
        else:
            provenance = "local target absent (staged/reused card)"
        bins[t] = data
        print("  card /bin/%-7s %5d B sha256=%s (%s)" % (
            t, len(data), hashlib.sha256(data).hexdigest()[:16], provenance))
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
    mos = ROOT / "toolchains" / ".install" / "llvm-mos-repaired" / "bin" / "mos-common-clang"
    if not os.access(str(mos), os.X_OK):
        fail("missing pinned llvm-mos compiler: %s" % mos)
    sp = tmp / "sp.bin"
    run_cmd([mos, "-mcpu=mos65c02", "-nostdlib", "-T",
             ROOT / "os" / "maux" / "direct" / "test" / "sp.ld",
             "-o", sp, ROOT / "os" / "maux" / "direct" / "test" / "sp.S"],
            timeout=120)
    return sim, sp


def run_guest(a2m, card, sim, sp, tmp, chunks):
    root_entries = run_cmd([a2m, "ls", card, "/root"]).stdout.decode("latin-1").split()
    if Path(RUNROOT).name in root_entries:
        fail("card already contains %s; use a fresh card" % RUNROOT)
    run_card = tmp / "run.hdv"
    shutil.copyfile(str(card), str(run_card))
    run_cmd([a2m, "mkdir", run_card, RUNROOT, "--mode", "0755"])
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
        "--settle", "12000000", "--max", "2500000000",
        "--save", saved,
        "--on", "a2e0$", 'msh %s/master.msh; echo A""3108DONE\\r' % RUNROOT,
        "--until", "A3108DONE",
    ], timeout=300)
    if b"A3108DONE" not in r.stdout:
        fail("sim did not reach A3108DONE; tail=%r" % r.stdout[-400:])
    os.replace(str(saved), str(run_card))
    return run_card


def verify_chunks(a2m, run_card, chunks):
    fails = 0
    ran = 0
    for ci, chunk in enumerate(chunks):
        raw_out = run_cmd([a2m, "cat", run_card, "%s/o%d" % (RUNROOT, ci)]).stdout
        raw_log = run_cmd([a2m, "cat", run_card, "%s/l%d" % (RUNROOT, ci)]).stdout
        # ps.s JOIN copies argv bytes in either polarity (documented
        # contract), so only reject raw CR/LF line endings here.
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
            hdr_o = ("A3108X:%s\n" % c.cid).encode()
            hdr_l = ("A3108X:%s\n" % c.cid).encode()
            if not out.startswith(hdr_o, pos_o):
                fails += 1
                print("FAIL [sim] %s missing stdout header at %d: %r" % (
                    c.cid, pos_o, out[pos_o:pos_o + 120]))
                break
            pos_o += len(hdr_o)
            tail_o = ("A3108Y:%s\n" % c.cid).encode()
            end_o = out.find(tail_o, pos_o)
            if end_o < 0:
                fails += 1
                print("FAIL [sim] %s missing stdout trailer" % c.cid)
                break
            got_out = out[pos_o:end_o]
            pos_o = end_o + len(tail_o)
            if not log.startswith(hdr_l, pos_l):
                fails += 1
                print("FAIL [sim] %s missing log header at %d: %r" % (
                    c.cid, pos_l, log[pos_l:pos_l + 120]))
                break
            pos_l += len(hdr_l)
            rmk = ("A3108R:%s=" % c.cid).encode()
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
            if got_err != c.err:
                ok = False
                fails += 1
                print("FAIL [sim] %s stderr mismatch (%d B != %d B) (%s)" % (
                    c.cid, len(got_err), len(c.err), c.note))
                print("  got  %r" % (got_err[:300],))
                print("  want %r" % (c.err[:300],))
            if c.validator is not None:
                vf = c.validator(got_out)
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
                shown = ("%d B" % len(got_out) if c.validator is not None
                         else "%r" % (got_out[:70],))
                print("ok   [sim] %-5s rc=%d out=%-8s err=%3dB  %s" % (
                    c.cid, c.rc, shown, len(got_err), c.note))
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


def main():
    if not CARD.is_file() or CARD.stat().st_size == 0:
        fail("workstation card missing/empty: %s (build scripts/build-direct-workstation-image.sh)" % CARD)
    card_sha = hashlib.sha256(CARD.read_bytes()).hexdigest()
    a2m = ensure_a2minix()
    print("A2-3108 card: %s sha256=%s" % (CARD, card_sha))
    print("A2-3108 binaries:")
    bins = check_card_tools(a2m, CARD)
    if len(bins) != len(TOOLS):
        fail("not all shipped tools extracted")
    self_check_models()
    print("A2-3108 oracle: independent model vectors self-check PASS")
    build_cases()
    chunks = chunk_cases(CASES)
    counts = {}
    for c in CASES:
        counts[c.tool] = counts.get(c.tool, 0) + 1
    print("A2-3108 matrix: %d cases in %d msh chunks (direct-boot sim): %s" % (
        len(CASES), len(chunks),
        " ".join("%s=%d" % (t, counts.get(t, 0)) for t in TOOLS)))
    tmp_base = ROOT / "build" / "tmp"
    tmp_base.mkdir(parents=True, exist_ok=True)
    tmp = Path(tempfile.mkdtemp(prefix="a2-3108-", dir=str(tmp_base)))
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
            print("A2-3108: FAIL (%d checks, %d cases on card)" % (fails, ran))
            return 1
        print("A2-3108: PASS (%d cases, %d chunks; shipped "
              "/bin/{ps,kill,uptime,free} on %s) (%s)" % (
                  ran, len(chunks), CARD,
                  " ".join("%s=%d" % (t, counts.get(t, 0)) for t in TOOLS)))
        return 0
    finally:
        shutil.rmtree(str(tmp), ignore_errors=True)


if __name__ == "__main__":
    try:
        sys.exit(main())
    except Exception as exc:
        print("A2-3108: FAIL: %s" % exc)
        if os.environ.get("A2_3108_DEBUG"):
            raise
        sys.exit(1)
