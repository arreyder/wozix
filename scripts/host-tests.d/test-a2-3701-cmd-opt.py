#!/usr/bin/env python3
"""A2-3701: shipped 65C02 /bin/rand option/edge-case host suite.

The shipped /bin/rand on maux-direct-workstation.hdv had no dedicated
option/edge host suite (only a MAME rc-0 smoke line, a timing-transcript
fake in test-bench-cogs-offload-ab.py, and source-wiring checks in
test-cogs-callers.py). This drop-in closes that gap against the actual
shipped 65C02 binary:

  * CLI/help parser: -h/--help rc 0 usage on stderr, cli_help's scan of
    leading dash tokens (including a -h/--help consumed as a would-be -n
    value), scan stops at an operand or --, unknown/lone-dash/--/operand
    rc 2 usage, repeated -x/-s accepted, -x/-s precedence (-s wins),
    repeated -n last-wins, missing -n value, attached -n4/-n=4 rejected,
    and -n value errors: empty, sign, whitespace, non-digit, 0, 00, 65537,
    while leading-zero decimal and the 65536 boundary are accepted (the
    boundary is checked via -s so no 64 KiB fixture is emitted).
  * Output modes and chunk boundaries: default 16 raw bytes, -n 1/4/15/16/
    17/255/256/257/512/513, -x hex (2n+1 bytes including newline) at the
    same buffer boundaries, -s 32-bit decimal seed, and -x/-s precedence.
  * Deterministic software PRNG model: maux_random_seed/maux_random_bytes
    splitmix32 seeded from SYS_TICK, pid ($FF2E BANK_ID) and call counter,
    across tick_step 0/1/7/1000/1000000 (the cmdsim cap) and bank_id
    0/1/42/255. The s==0 -> 0x9E3779B9 fallback is implemented in the
    model but unreachable under cmdsim's 0..1000000 --tick-step cap.
  * Offload gate: default no-card KSTAT op3 probe (error 0x45 and explicit
    0x44, plus a successful zero-cap KSTAT map); WOZIX_NO_OFFLOAD=1 and
    WOZIX_OFFLOAD=0 skip the probe (including chunked -n 257), while exact
    values (0, 01, empty, OFFLOAD=1/00/empty) do not disable it; probe count
    is once per 256-byte main chunk and output bytes are unchanged.
  * Output text-mode transform: rand never calls maux_set_binary(1, 1), so
    rw.c write() maps LF->$8D and ORs every byte with $80. Raw mode bytes
    (including LF at offset 179 for tick=1/bank=1 n=255), hex digits, and
    seed digits are pinned to that transform, not raw pass-through.
  * Write paths: --write-chunk partial SYS_WRITE loops for raw, hex, seed
    and multi-chunk 257/256 runs (sum of transferred bytes == output);
    --write-error-fd 1:0x45 returns rc 1 with no fd1 output for raw/hex/
    seed/default while help still writes fd2 (rc 0); --write-error-fd
    2:0x45 suppresses usage output but preserves rc 0 for -h (ignored
    usage return) and rc 2 for a normal usage error; fd2 error does not
    affect successful generation.

The suite extracts the actual shipped 65C02 /bin/rand from the staged
maux-direct-workstation.hdv with build/tools/a2minix, pins size + SHA-256
provenance, compiles the tracked $FF00 cmdsim harness
(os/maux/direct/test/cmdsim_a2_3188.c -- implements SYS_TICK, SYS_KSTAT
op3, SYS_WRITE, --tick-step, --bank-id, --env, --write-chunk,
--write-error-fd, --log and --log-io) with vendored vrEmu6502 under
-Werror, and runs every fixture under vrEmu6502. Exit status, stdout bytes
and stderr bytes are compared against independent source-derived Python
models of apps/maux/rand.c, sdk/maux/common/random.c,
sdk/maux/common/offload.c, sdk/maux/common/kstat.c,
sdk/maux/llvm-mos/rw.c and sdk/maux/include/cli_help.h. No host GNU
utility is used as an oracle. HOST simulation only (0 MAME boots, 0 Docker,
0 physical-host access).

The cardless structural stage (--cardless) validates tracked wiring,
compiles the cmdsim harness and self-checks the models; without a staged
card this mode reports SKIP (never PASS) and runs 0 guest binaries. A normal
run without a staged card fails closed (exit 2).

Usage: test-a2-3701-cmd-opt.py [--card HDV] [--bin-dir DIR]
                               [--cardless] [--keep]
"""
import argparse
import hashlib
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
CARD_DEFAULT = ROOT / "build" / "disks" / "maux-direct-workstation.hdv"
HARNESS = ROOT / "os" / "maux" / "direct" / "test" / "cmdsim_a2_3188.c"
TOOL = "rand"

# Shipped binary on the staged workstation card (size, sha256). This is
# a provenance pin, not the behavioral oracle.
PINNED = {
    TOOL: (
        # A2-3753: libmaux with both A2-3705 (PR #66) and A2-3525 (PR #71).
        15511,
        "fcbce09a2e5e0760110c05baf36ff99b5aae654bec179098633a667a00f20678",
    ),
}

MAX_CYCLES = 20_000_000
COUNT_MAX = 65536
BUF_SIZE = 256
TICK_STEP_MAX = 1_000_000
USAGE = "usage: rand [-n count] [-x] | rand -s\n"


class Failure(AssertionError):
    pass


class SetupError(RuntimeError):
    pass


class Result:
    def __init__(self, rc, out, err, cycles, log, kstat, writes):
        self.rc = rc
        self.out = out
        self.err = err
        self.cycles = cycles
        self.log = log
        self.kstat = kstat
        self.writes = writes


def check(cond, msg):
    if not cond:
        raise Failure(msg)


def eq(what, got, want):
    if got != want:
        raise Failure("%s mismatch:\n  got  %r\n  want %r" %
                      (what, got, want))


# ---------------------------------------------------------- source models

def text_out(data):
    """rw.c write() on fd 0-2: LF -> $8D, every byte OR $80."""
    if isinstance(data, str):
        data = data.encode("latin1")
    return bytes(((0x0D if b == 0x0A else b) | 0x80) & 0xFF for b in data)


def offload_enabled(envs):
    """offload.c is_exact(): only exact "1" / "0" disable the card path."""
    for spec in envs or ():
        name, sep, value = spec.partition("=")
        if not sep:
            continue
        if name == "WOZIX_NO_OFFLOAD" and value == "1":
            return False
        if name == "WOZIX_OFFLOAD" and value == "0":
            return False
    return True


def parse_args(args):
    """cli_help + rand.c main option parser: (kind, payload)."""
    # cli_help(CLI_H_PLAIN): scan leading '-'-prefixed args until an operand
    # or "--"; -h/--help anywhere in that leading run returns help.
    for a in args:
        if not a.startswith("-"):
            break
        if a == "--":
            break
        if a == "--help" or a == "-h":
            return ("help", None)
    count = 16
    hexflag = False
    seed = False
    i = 0
    while i < len(args):
        a = args[i]
        if a == "-x":
            hexflag = True
        elif a == "-s":
            seed = True
        elif a == "-n" and i + 1 < len(args):
            i += 1
            p = args[i]
            if not p:
                return ("usage", None)
            count = 0
            for ch in p:
                if ch < "0" or ch > "9":
                    return ("usage", None)
                count = (count * 10 + (ord(ch) - 48)) & 0xFFFFFFFF
                if count > COUNT_MAX:
                    return ("usage", None)
        else:
            return ("usage", None)
        i += 1
    if seed:
        return ("seed", None)
    if count == 0:
        return ("usage", None)
    return ("gen", (count, hexflag))


def splitmix_bytes(tick, bank_id, count):
    """random.c sw_next() stream after seeding from tick/pid/counter=0.

    sw_state==0 on first use: s = FNV ^ ticks; s = s*M + pid; s = s*M + 0;
    state = s ? s : 0x9E3779B9.  Each byte is sw_next() >> 24 with the
    splitmix32 add/xor-shift multipliers from random.c.
    """
    s = (0x811C9DC5 ^ (tick & 0xFFFFFFFF)) & 0xFFFFFFFF
    s = (s * 16777619 + (bank_id & 0xFF)) & 0xFFFFFFFF
    s = (s * 16777619 + 0) & 0xFFFFFFFF
    state = s if s else 0x9E3779B9
    out = bytearray()
    for _ in range(count):
        state = (state + 0x9E3779B9) & 0xFFFFFFFF
        z = state
        z = ((z ^ (z >> 16)) * 0x85EBCA6B) & 0xFFFFFFFF
        z = ((z ^ (z >> 13)) * 0xC2B2AE35) & 0xFFFFFFFF
        z = (z ^ (z >> 16)) & 0xFFFFFFFF
        out.append((z >> 24) & 0xFF)
    return bytes(out)


def model(args, tick=0, bank_id=1, envs=(), write_error_fd=None):
    """Return (rc, stdout, stderr, expected KSTAT op3 call count)."""
    kind, payload = parse_args(args)
    usage_bytes = text_out(USAGE.encode("ascii"))
    fd1_fail = write_error_fd is not None and write_error_fd[0] == 1
    fd2_fail = write_error_fd is not None and write_error_fd[0] == 2
    offload = offload_enabled(envs)

    if kind == "help":
        return (0, b"", b"" if fd2_fail else usage_bytes, 0)
    if kind == "usage":
        return (2, b"", b"" if fd2_fail else usage_bytes, 0)
    if kind == "seed":
        if fd1_fail:
            # One maux_random_bytes(b,4) call probes KSTAT before the write.
            return (1, b"", b"", 1 if offload else 0)
        b = splitmix_bytes(tick, bank_id, 4)
        s = (b[0] << 24) | (b[1] << 16) | (b[2] << 8) | b[3]
        out = text_out((str(s) + "\n").encode("ascii"))
        return (0, out, b"", 1 if offload else 0)

    count, hexflag = payload
    if fd1_fail:
        # First main chunk probes KSTAT, then the first write(1, ...) fails.
        return (1, b"", b"", 1 if offload else 0)
    kstat_calls = 0
    if offload:
        kstat_calls = (count + BUF_SIZE - 1) // BUF_SIZE
    raw = splitmix_bytes(tick, bank_id, count)
    if hexflag:
        hexd = "0123456789abcdef"
        out = bytearray()
        for pos in range(0, count, BUF_SIZE):
            chunk = raw[pos:pos + BUF_SIZE]
            line = "".join(hexd[b >> 4] + hexd[b & 15] for b in chunk) + "\n"
            out += text_out(line.encode("ascii"))
        return (0, bytes(out), b"", kstat_calls)
    return (0, text_out(raw), b"", kstat_calls)


def self_check_models():
    eq("text_out transform",
       text_out(b"\x00\x0a\x0dA\x7f\x80\xff"),
       bytes([0x80, 0x8d, 0x8d, 0xc1, 0xff, 0x80, 0xff]))
    eq("cli_help -h", parse_args(["-h"]), ("help", None))
    eq("cli_help --help", parse_args(["--help"]), ("help", None))
    eq("cli_help scans leading options", parse_args(["-x", "-h"]),
       ("help", None))
    eq("cli_help scans would-be -n value", parse_args(["-n", "-h"]),
       ("help", None))
    eq("cli_help stops at operand", parse_args(["foo", "-h"]),
       ("usage", None))
    eq("cli_help stops at --", parse_args(["--", "-h"]),
       ("usage", None))
    eq("unknown attached help", parse_args(["-hx"]), ("usage", None))
    eq("-x repeated", parse_args(["-x", "-x"]), ("gen", (16, True)))
    eq("-s repeated", parse_args(["-s", "-s"]), ("seed", None))
    eq("-x -s precedence", parse_args(["-x", "-s"]), ("seed", None))
    eq("-s -x precedence", parse_args(["-s", "-x"]), ("seed", None))
    eq("-n repeated last wins", parse_args(["-n", "4", "-n", "3"]),
       ("gen", (3, False)))
    eq("-n leading zeros", parse_args(["-n", "0004"]),
       ("gen", (4, False)))
    eq("-n zero is usage", parse_args(["-n", "0"]), ("usage", None))
    eq("-n 00 is usage", parse_args(["-n", "00"]), ("usage", None))
    eq("-n empty is usage", parse_args(["-n", ""]), ("usage", None))
    eq("-n missing value", parse_args(["-n"]), ("usage", None))
    eq("-n attached rejected", parse_args(["-n4"]), ("usage", None))
    eq("-n max boundary accepted", parse_args(["-s", "-n", "65536"]),
       ("seed", None))
    eq("-n over max rejected", parse_args(["-s", "-n", "65537"]),
       ("usage", None))
    eq("-n non-digit rejected", parse_args(["-n", "+1"]),
       ("usage", None))
    eq("-s ignores zero count", parse_args(["-s", "-n", "0"]),
       ("seed", None))

    raw = splitmix_bytes(0, 1, 16)
    eq("splitmix tick0 bid1 first4", raw[:4],
       bytes([0x82, 0x04, 0xA5, 0x77]))
    eq("splitmix default output", text_out(raw),
       bytes.fromhex("8284a5f7ea959ea7f1e6fff1b2d9f6c0"))
    eq("seed tick0 bid1", model(["-s"])[:2],
       (0, bytes.fromhex("b2b1b8b1b3b4b2b5b8b38d")))
    eq("model raw n4", model(["-n", "4"])[:2],
       (0, bytes.fromhex("8284a5f7")))
    eq("model hex n4", model(["-x", "-n", "4"])[:2],
       (0, text_out(b"8204a577\n")))
    eq("model seed write error",
       model(["-s"], write_error_fd=(1, 0x45))[:3], (1, b"", b""))
    eq("model help fd1 error unaffected",
       model(["-h"], write_error_fd=(1, 0x45))[:3],
       (0, b"", text_out(USAGE.encode("ascii"))))
    eq("model help fd2 error suppressed",
       model(["-h"], write_error_fd=(2, 0x45))[:3], (0, b"", b""))
    eq("model usage fd2 error suppressed",
       model(["--"], write_error_fd=(2, 0x45))[:3], (2, b"", b""))
    eq("offload default", offload_enabled(()), True)
    eq("offload NO=1", offload_enabled(["WOZIX_NO_OFFLOAD=1"]), False)
    eq("offload OFFLOAD=0", offload_enabled(["WOZIX_OFFLOAD=0"]), False)
    eq("offload NO=01 exact", offload_enabled(["WOZIX_NO_OFFLOAD=01"]), True)
    # Under cmdsim's --tick-step cap [0, 1000000], no bank id 0..255 makes
    # the initial mixed state zero; the fallback branch remains modeled.
    check(all(((0x811C9DC5 ^ t) * 16777619 + b) * 16777619 & 0xFFFFFFFF
              for t in (0, 1, 1000000) for b in (0, 1, 42, 255)),
          "mixed seed state unexpectedly zero for modeled fixtures")


# ------------------------------------------------------------- cardless

def compile_harness(work):
    if not HARNESS.is_file():
        raise SetupError("missing harness %s" % HARNESS)
    vr = ROOT / "tools" / "vendor" / "vrEmu6502" / "src"
    exe = work / "cmdsim_3188"
    cmd = [
        "gcc", "-std=gnu99", "-O2", "-Wall", "-Wextra", "-Werror",
        "-Wno-error=maybe-uninitialized", "-DVR_EMU_6502_STATIC",
        "-I", str(vr), "-o", str(exe), str(HARNESS),
        str(vr / "vrEmu6502.c"),
    ]
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode != 0:
        raise SetupError("cmdsim_a2_3188 compile failed:\n%s" %
                         r.stderr[-1500:])
    return exe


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
            r"['\"](?:rand|xxd|hexdump|od)['\"]")),
    ]
    for label, rx in bad_patterns:
        ck(not rx.search(body), "no host-tool oracle marker: %s" % label)
    head10 = "\n".join(src.splitlines()[:10])
    ck("a2-host-only:" not in head10,
       "card-dependent suite does not opt into --host-only")
    ck("--cardless" in src and "A2_ALLOW_SKIP" in src,
       "cardless structural mode and explicit SKIP guard present")
    ck("def model(" in src and "def parse_args(" in src and
       "def splitmix_bytes(" in src,
       "independent source-derived models present")
    ck("TOOL = \"rand\"" in src and
       PINNED[TOOL][0] == 15511 and
       PINNED[TOOL][1] ==
       "fcbce09a2e5e0760110c05baf36ff99b5aae654bec179098633a667a00f20678",
       "shipped /bin/rand provenance pin present")
    ck("count = 16" in src, "default count 16 modeled")
    ck(str(TICK_STEP_MAX) in src and str(COUNT_MAX) in src,
       "harness tick-step and -n boundaries documented")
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
    markers = (
        "SYSCALL_PC 0xFF00", "SYS_TICK", "case 10:", "SYS_KSTAT",
        "case 29:", "case 0xCB:", "--tick-step", "--bank-id", "--env",
        "--write-chunk", "--write-error-fd", "--kstat-hw",
        "--kstat-hw-error", "--log-io", "--log", "vrEmu6502",
    )
    ck(HARNESS.is_file(), "tracked cmdsim harness present: %s" % HARNESS.name)
    htext = HARNESS.read_text(encoding="utf-8", errors="replace") \
        if HARNESS.is_file() else ""
    for marker in markers:
        ck(marker in htext, "cmdsim_a2_3188 marker: %s" % marker)
    work_root = ROOT / "build" / "tmp"
    work_root.mkdir(parents=True, exist_ok=True)
    work = Path(tempfile.mkdtemp(prefix="a2-3701-cardless-",
                                 dir=str(work_root)))
    try:
        try:
            compile_harness(work)
            ck(True, "cmdsim_a2_3188 compiles (-Werror, vrEmu6502)")
        except SetupError as exc:
            ck(False, "cmdsim_a2_3188 compiles (-Werror, vrEmu6502)",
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
        print("A2-3701: FAIL (%d cardless structural failures)" % failed)
        return 1
    print("SUMMARY: %d cardless structural checks passed; shipped-binary "
          "behavioral suite SKIPPED (no staged card; 0 guest runs, "
          "0 MAME boots)" % len(checks))
    print("A2-3701: SKIP (cardless structural stage passed; shipped-binary "
          "behavioral suite skipped without a staged card)")
    # A2_ALLOW_SKIP: explicit --cardless structural-stage contract; never PASS.
    return 0


# ------------------------------------------------------------- card stage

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
    for t in (TOOL,):
        if t not in names:
            raise SetupError("/bin/%s is not present on %s" % (t, card))
        dst = bindir / t
        with open(dst, "wb") as fh:
            r = subprocess.run([str(a2minix), "cat", str(card), "/bin/" + t],
                               stdout=fh, stderr=subprocess.PIPE)
        if r.returncode != 0:
            raise SetupError("a2minix cat /bin/%s failed: %s" %
                             (t, r.stderr.decode("latin1")[:200]))
        bins[t] = dst
    return bins


def verify_binaries(bins, source):
    for t in (TOOL,):
        raw = bins[t].read_bytes()
        sha = hashlib.sha256(raw).hexdigest()
        n, h = PINNED[t]
        check(len(raw) == n and sha == h,
              "%s /bin/%s provenance mismatch: size=%d sha256=%s" %
              (source, t, len(raw), sha))


class Guest:
    def __init__(self, bins, sim, work):
        self.bins = bins
        self.sim = sim
        self.work = work
        self.runs = 0
        self.seq = 0

    def run(self, args=(), tick=0, bank_id=1, envs=(), extra=(),
            write_chunk=None, write_error_fd=None, log_io=False):
        self.seq += 1
        self.runs += 1
        d = self.work / ("r%05d" % self.seq)
        d.mkdir()
        inp = d / "stdin"
        inp.write_bytes(b"")
        outp = d / "out"
        errp = d / "err"
        logp = d / "log"
        cmd = [str(self.sim), str(self.bins[TOOL]), str(inp), str(outp),
               str(errp), str(MAX_CYCLES),
               "--tick-step", str(tick), "--bank-id", str(bank_id),
               "--log", str(logp)]
        if log_io:
            cmd.append("--log-io")
        for e in envs:
            cmd += ["--env", e]
        if write_chunk is not None:
            cmd += ["--write-chunk", "%d:%d" % write_chunk]
        if write_error_fd is not None:
            cmd += ["--write-error-fd", "%d:0x%02X" % write_error_fd]
        cmd += list(extra)
        for a in (TOOL,) + tuple(args):
            cmd += ["--arg", a]
        try:
            r = subprocess.run(cmd, capture_output=True, timeout=60)
        except subprocess.TimeoutExpired:
            raise Failure("%s harness timeout for args=%r tick=%s bank=%s" %
                          (TOOL, list(args), tick, bank_id))
        hs = r.stderr.decode("latin1", "replace").splitlines()
        rx = re.compile(r"^cmdsim: cycles=(\d+) syscalls=(\d+) "
                        r"status=(-?\d+) pc=[0-9A-F]{4}$")
        if len(hs) != 1 or not rx.match(hs[0]):
            raise Failure("%s harness stderr unexpected: %r" % (TOOL, hs))
        m = rx.match(hs[0])
        cycles = int(m.group(1))
        status = int(m.group(3))
        if r.returncode != status or status < 0 or cycles >= MAX_CYCLES:
            raise Failure("%s harness status=%d rc=%d cycles=%d" %
                          (TOOL, status, r.returncode, cycles))
        log = logp.read_text(encoding="latin1", errors="replace") \
            if logp.is_file() else ""
        kstat = sum(1 for line in log.splitlines()
                    if line.startswith("kstat op=3 "))
        writes = []
        wrx = re.compile(r"^write fd=(\d+) req=(\d+) trans=(\d+)"
                         r"(?: err=0x[0-9A-Fa-f]{2})?$")
        for line in log.splitlines():
            wm = wrx.match(line)
            if wm:
                writes.append((int(wm.group(1)), int(wm.group(2)),
                               int(wm.group(3))))
        return Result(r.returncode, outp.read_bytes(), errp.read_bytes(),
                      cycles, log, kstat, writes)

    def expect(self, args, tick=0, bank_id=1, envs=(), extra=(),
               write_chunk=None, write_error_fd=None, log_io=False):
        exp_rc, exp_out, exp_err, exp_kstat = model(
            args, tick, bank_id, envs, write_error_fd)
        res = self.run(args, tick=tick, bank_id=bank_id, envs=envs,
                       extra=extra, write_chunk=write_chunk,
                       write_error_fd=write_error_fd, log_io=log_io)
        what = ("rand args=%r tick=%s bank=%s env=%r extra=%r chunk=%r "
                "werr=%r" % (list(args), tick, bank_id, list(envs),
                             list(extra), write_chunk, write_error_fd))
        eq(what + " rc", res.rc, exp_rc)
        eq(what + " stdout", res.out, exp_out)
        eq(what + " stderr", res.err, exp_err)
        eq(what + " kstat op3 calls", res.kstat, exp_kstat)
        return res


# ------------------------------------------------------------------ cases

def case_option_parser(g):
    """cli_help + main parser, option quirks, -n value/count errors."""
    args_cases = [
        ["-h"], ["--help"], ["-h", "foo"], ["--help", "-n", "4"],
        ["-x", "-h"], ["-n", "-h"], ["-n", "--help"], ["--help", "--"],
        ["-hx"], ["--help=1"], ["-x", "--help=1"],
        ["foo", "-h"], ["--", "-h"], ["foo"], ["-"], ["--"], [""],
        ["-x", "foo"], ["-x", "--"],
        ["-x", "-x"], ["-s", "-s"], ["-x", "-s"], ["-s", "-x"],
        ["-n", "4", "-n", "3"], ["-n", "4", "-x"], ["-n", "4", "-s"],
        ["-s", "-n", "4"], ["-n"], ["-x", "-n"], ["-n", "-x"],
        ["-n", "--"], ["-n", "0"], ["-n", "00"], ["-n", "0000"],
        ["-n", "0004"], ["-n", "65537"], ["-n", "99999"],
        ["-n", "-1"], ["-n", "+1"], ["-n", " 1"], ["-n", "1 "],
        ["-n", "1x"], ["-n", "x1"], ["-n", ""],
        ["-s", "-n", "0"], ["-s", "-n", "65536"],
        ["-n", "65537", "-s"], ["-n", "65536", "-x", "-s"],
        ["-x", "-n4"], ["-n=4"], ["-xn"], ["-s", "-n"], ["-n", "-s"],
        ["-s", "-x", "-n", "1"],
    ]
    for args in args_cases:
        g.expect(args, tick=0, bank_id=1)


def case_output_modes(g):
    """Raw/hex/seed output and 256-byte main-buffer boundaries."""
    runs = [
        ([], 0, 1), (["-n", "1"], 0, 1), (["-n", "4"], 0, 1),
        (["-n", "15"], 1, 1), (["-n", "16"], 1, 1),
        (["-n", "17"], 1, 1), (["-n", "255"], 1, 1),
        (["-n", "256"], 1, 1), (["-n", "257"], 1, 1),
        (["-n", "512"], 0, 1), (["-n", "513"], 0, 1),
        (["-n", "255"], 0, 7),
        (["-x"], 0, 1), (["-x", "-n", "1"], 0, 1),
        (["-x", "-n", "4"], 0, 1), (["-x", "-n", "15"], 1, 1),
        (["-x", "-n", "255"], 1, 1), (["-x", "-n", "256"], 1, 1),
        (["-x", "-n", "257"], 1, 1),
        (["-s"], 0, 1), (["-s"], 1, 1), (["-s"], 0, 7),
    ]
    results = {}
    for args, tick, bank in runs:
        res = g.expect(args, tick=tick, bank_id=bank)
        results[(tuple(args), tick, bank)] = res
      # rw.c fd1 text transform: every emitted byte has bit 7 set.
    for key, res in results.items():
        check(all(b & 0x80 for b in res.out),
              "fd1 output high-bit transform for %r" % (key,))
    # Pin LF -> $8D on raw binary mode output at known offsets.
    lf = results[(("-n", "255"), 1, 1)]
    check(0x8D == lf.out[179], "raw LF at offset 179 maps to $8D")
    cr = results[(("-n", "255"), 0, 7)]
    check(0x8D == cr.out[242], "raw CR at offset 242 maps to $8D")
    check(len(lf.out) == 255 and len(cr.out) == 255,
          "raw -n 255 output length is 255")
    check(len(results[(("-x", "-n", "256"), 1, 1)].out) == 513,
          "hex -n 256 line length is 513")
    check(len(results[(("-x", "-n", "257"), 1, 1)].out) == 516,
          "hex -n 257 total length is 516")
    check(len(results[(("-s",), 0, 1)].out) == 11,
          "seed output length is 11")


def case_seed_matrix(g):
    """Tick/pid/counter seed matrix across harness boundaries."""
    pairs = [
        (0, 0), (0, 1), (0, 42), (0, 255),
        (1, 0), (1, 1), (1, 42), (7, 255),
        (1000, 7), (1000000, 0), (1000000, 255),
    ]
    for tick, bank in pairs:
        g.expect(["-n", "4"], tick=tick, bank_id=bank)
    for tick, bank in [(0, 1), (1, 42), (7, 255), (1000000, 0)]:
        g.expect(["-s"], tick=tick, bank_id=bank)
    g.expect(["-x", "-n", "4"], tick=1, bank_id=42)


def case_offload_env(g):
    """Offload env exactness, KSTAT probe count/fallback and outputs."""
    base_args = ["-n", "4"]
    tick, bank = 1, 42
    baseline = g.expect(base_args, tick=tick, bank_id=bank)
    env_cases = [
        ([], 1),
        (["WOZIX_NO_OFFLOAD=1"], 0),
        (["WOZIX_OFFLOAD=0"], 0),
        (["WOZIX_NO_OFFLOAD=1", "WOZIX_OFFLOAD=1"], 0),
        (["WOZIX_NO_OFFLOAD=0", "WOZIX_OFFLOAD=0"], 0),
        (["WOZIX_NO_OFFLOAD=0"], 1),
        (["WOZIX_NO_OFFLOAD=01"], 1),
        (["WOZIX_NO_OFFLOAD="], 1),
        (["WOZIX_OFFLOAD=1"], 1),
        (["WOZIX_OFFLOAD=00"], 1),
        (["WOZIX_OFFLOAD="], 1),
        (["WOZIX_NO_OFFLOAD=0", "WOZIX_OFFLOAD=1"], 1),
    ]
    for envs, expect_kstat in env_cases:
        res = g.expect(base_args, tick=tick, bank_id=bank, envs=envs)
        eq("env %r output equals baseline" % (envs,), res.out, baseline.out)
        if expect_kstat:
            check(res.kstat == 1 and "kstat op=3 result=err=0x45" in res.log,
                  "env %r should probe KSTAT op3 once" % (envs,))
        else:
            check(res.kstat == 0 and "kstat op=3" not in res.log,
                  "env %r should skip KSTAT op3" % (envs,))
    # Explicit KSTAT error code and no-CoGS success both fall back.
    err44 = g.expect(base_args, tick=tick, bank_id=bank,
                     extra=("--kstat-hw-error", "0x44"))
    eq("kstat error 0x44 output equals baseline", err44.out, baseline.out)
    check("kstat op=3 result=err=0x44" in err44.log,
          "explicit KSTAT error code logged")
    hwzero = g.expect(base_args, tick=tick, bank_id=bank,
                      extra=("--kstat-hw", "00" * 16))
    eq("zero-cap KSTAT success output equals baseline",
       hwzero.out, baseline.out)
    check("kstat op=3 result=ok" in hwzero.log,
          "zero-cap KSTAT success logged")
    # Probe is per main-buffer chunk; offload off skips every chunk.
    chunked = g.expect(["-n", "257"], tick=tick, bank_id=bank)
    check(chunked.kstat == 2, "-n 257 probes KSTAT once per chunk")
    chunked_off = g.expect(["-n", "257"], tick=tick, bank_id=bank,
                           envs=["WOZIX_NO_OFFLOAD=1"])
    eq("offload-off chunked output equals default",
       chunked_off.out, chunked.out)
    check(chunked_off.kstat == 0, "offload-off skips all chunk probes")


def case_write_modes(g):
    """Partial write loops and fd1/fd2 write failure handling."""
    chunk_cases = [
        (["-n", "4"], (1, 1), 4),
        (["-x", "-n", "4"], (1, 3), 3),
        (["-s"], (1, 2), 6),
        (["-n", "257"], (1, 7), 39),
        (["-x", "-n", "256"], (1, 127), 7),
    ]
    tick, bank = 1, 42
    for args, chunk, expect_lines in chunk_cases:
        res = g.expect(args, tick=tick, bank_id=bank, write_chunk=chunk,
                       log_io=True)
        w = [x for x in res.writes if x[0] == 1]
        eq("chunk %r write syscall count for %r" % (chunk, args),
           len(w), expect_lines)
        check(all(trans <= chunk[1] for _fd, _req, trans in w),
              "chunk %r respects cap for %r" % (chunk, args))
        eq("chunk %r transferred bytes for %r" % (chunk, args),
           sum(trans for _fd, _req, trans in w), len(res.out))

    # fd1 write failure: raw, hex, seed and default all rc 1 with no output.
    for args in (["-n", "4"], ["-x", "-n", "4"], ["-s"], [], ["-x"]):
        res = g.expect(args, tick=tick, bank_id=bank,
                       write_error_fd=(1, 0x45), log_io=True)
        eq("fd1 write failure stdout for %r" % (args,), res.out, b"")
        check(any(fd == 1 and trans == 0 for fd, _req, trans in res.writes),
              "fd1 failed write logged for %r" % (args,))
        check("err=0x45" in res.log,
              "fd1 failure code logged for %r" % (args,))
    # Help writes fd2, so an fd1 error does not change its output/rc.
    res = g.expect(["-h"], tick=tick, bank_id=bank,
                   write_error_fd=(1, 0x45), log_io=True)
    check(not any(fd == 1 for fd, _req, _trans in res.writes),
          "help does not write fd1")
    # fd2 write failure: help ignores usage()'s return (rc 0), a normal
    # usage error still returns 2, and generation is unaffected.
    for args, expect_rc in ((["-h"], 0), (["--"], 2)):
        res = g.expect(args, tick=tick, bank_id=bank,
                       write_error_fd=(2, 0x45), log_io=True)
        eq("fd2 failure rc for %r" % (args,), res.rc, expect_rc)
        eq("fd2 failure output for %r" % (args,), (res.out, res.err),
           (b"", b""))
        check(any(fd == 2 and trans == 0
                  for fd, _req, trans in res.writes),
              "fd2 failed write logged for %r" % (args,))
    gen = g.expect(["-n", "4"], tick=tick, bank_id=bank,
                   write_error_fd=(2, 0x45), log_io=True)
    check(all(fd != 2 for fd, _req, _trans in gen.writes),
          "successful generation does not write fd2")
    eq("fd2 failure does not perturb stdout", gen.out,
       model(["-n", "4"], tick=tick, bank_id=bank)[1])


CASES = [
    ("option parser help/usage/-n matrix", case_option_parser),
    ("raw/hex/seed output and chunk boundaries", case_output_modes),
    ("seed tick/pid/counter matrix", case_seed_matrix),
    ("offload env exactness and KSTAT fallback", case_offload_env),
    ("write chunk loops and fd1/fd2 failures", case_write_modes),
]


# ------------------------------------------------------------------- main

def main(argv=None):
    ap = argparse.ArgumentParser(
        description="A2-3701 shipped 65C02 rand option and edge suite")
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
            bins = {TOOL: bd / TOOL}
            for t, p in bins.items():
                if not p.is_file():
                    raise SetupError("missing %s in --bin-dir" % p)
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
            print("A2-3701 card: %s size=%d sha256=%s" %
                  (card, card.stat().st_size, card_sha))
        self_check_models()
        print("A2-3701 oracle: independent source-model self-check PASS")
        work_root = ROOT / "build" / "tmp"
        work_root.mkdir(parents=True, exist_ok=True)
        work = Path(tempfile.mkdtemp(prefix="a2-3701-", dir=str(work_root)))
        try:
            if bins is None:
                bins = extract_bins(card, work)
                verify_binaries(bins, "card %s" % card)
            sim = compile_harness(work)
            g = Guest(bins, sim, work)
            failures = []
            for name, fn in CASES:
                before = g.runs
                try:
                    fn(g)
                    print("PASS %-66s %2d runs" %
                          (name, g.runs - before))
                except Exception as e:
                    failures.append((name, str(e)))
                    print("FAIL %-66s %2d runs" %
                          (name, g.runs - before))
                    print("     %s" % str(e).replace("\n", "\n     "))
                if g.runs <= before:
                    failures.append((name, "case executed zero guest runs"))
            if card is not None and card_sha is not None:
                after = hashlib.sha256(card.read_bytes()).hexdigest()
                check(after == card_sha, "source card was modified")
            if failures:
                print("SUMMARY: %d cases, %d guest runs, %d failed, "
                      "0 MAME boots" % (len(CASES), g.runs, len(failures)))
                print("A2-3701: FAIL (%d failed cases)" % len(failures))
                return 1
            print("SUMMARY: %d cases, %d shipped-binary guest runs, "
                  "0 failed, 0 MAME boots" % (len(CASES), g.runs))
            print("A2-3701: PASS (%d cases, %d guest runs, 0 MAME boots; "
                  "shipped /bin/rand)" % (len(CASES), g.runs))
            return 0
        finally:
            if args.keep:
                print("work dir kept: %s" % work)
            else:
                shutil.rmtree(work, ignore_errors=True)
    except SetupError as e:
        print("A2-3701: SETUP ERROR: %s" % e, file=sys.stderr)
        return 2
    except Failure as e:
        print("A2-3701: FAIL: %s" % e, file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
