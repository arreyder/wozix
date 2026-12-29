#!/usr/bin/env python3
"""A2-3706: shipped 65C02 Slot-1 WPU streaming evidence (EVID-01).

Runs the card-extracted /bin/sha256sum and /bin/crc32 65C02 binaries under
the deterministic vrEmu6502 $FF00 shim wired to the real Slot-1 fast-plane
firmware model (firmware/wpu-rp2350/src/wpu_a2pico2_slot1_fast.c at
$C090-$C09F, modeled physical poll latency, the shared WPU-STREAM.LCK
lease backed by real host files and SYS_KSTAT op-2 / SYS_KILL liveness).
A2-3774 extends the same card-extracted suite to /bin/pkg: its streaming
SHA-256 verification path (hardware, SW/no-card, NO_OFFLOAD, mid-stream
fault restart) is exercised with a mismatch digest before SETINFO/RENAME,
with the successful-install bytes covered by apps/maux/pkg_slot1_host_test.c.

Covered for both shipped binaries:
  * file input, empty file, multiple files: exact digests, exit status,
    backend=slot1-wpu-stream trace, op 3..5 / 6..8 register traffic and
    lease create/unlink.
  * stdin (A2-3761, gh#48): all three input modes (file argument,
    file-backed stdin `<` redirect represented by fdstat=3, and pipe
    fdstat=1) hash raw bytes with maux_set_binary(0,1); tty (default
    fdstat) and pipe stay software with no lease/no hardware writes
    (guest lseek fails on non-files, IO-01); file-backed stdin takes the
    hardware route.  Both offload-enabled and WOZIX_NO_OFFLOAD=1 paths
    are covered with all 256 byte values, embedded NULs, CR/LF/CRLF and
    high-bit data ($8A/$8D/$FF), scored against hashlib.sha256/zlib.crc32.
  * live contention: SYS_KSTAT op-2 authoritative live mask, kill fallback
    ERR_INVAL (0xE1) and ERR_PERM (0xF1) live; lease preserved, software
    fallback, exact digest.  Real two-process contention via a shared host
    lease directory and --wpu-hold-init-ms.
  * stale reclaim: dead pid via kill ERR_SRCH (0xE7), authoritative dead
    kstat mask even when kill would say live, empty lease recovery;
    CTRL.RESET before the first START and exact digests.
  * serialized reclaim: a busy <lease>.rlk lock falls back to software
    without touching the stale lease.
  * timeout/ERR/ERR_NO_STREAM hardware fault restart: RESET + lease
    release + exact software digest.
  * read error mid-stream: sha256sum aborts/releases the lease before
    returning and a following file still streams on hardware (LEASE-02).
  * Slot-1 streaming UPDATE chunks are 512-byte aligned (A2-3896): the
    full chunks for sha256sum, crc32 and pkg are the 2048 B cap, never
    a misaligned 2046 B SHA_CAP probe size that would defeat the
    Minix2 direct 512 B read path.
  * large input (Bar 2, EVID-02): both shipped binaries get a >64 KiB
    (70,016 B, 2,188 lines) file on the Slot-1 route, the software route
    (no card), and a mid-stream ERR_NO_STREAM fault restart, with exact
    SHA-256 digest, exact CRC-32 digest and 32-bit byte count, and lease
    release.

The cardless structural stage is explicit (--cardless); a normal run with
no staged workstation card fails closed (exit 2).  HOST only: 0 MAME boots,
0 Docker containers, no USB/network devices.
"""
import argparse
import hashlib
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time
import zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
CARD_DEFAULT = ROOT / "build" / "disks" / "maux-direct-workstation.hdv"
HARNESS = ROOT / "os" / "maux" / "direct" / "test" / "cmdsim_a2_3706_slot1.c"
FW_MODEL = ROOT / "firmware" / "wpu-rp2350" / "src" / "wpu_a2pico2_slot1_fast.c"
VR_CPU = ROOT / "tools" / "vendor" / "vrEmu6502" / "src" / "vrEmu6502.c"
HOST_SCRIPT = ROOT / "scripts" / "test-wpu-slot1-stream-host.sh"

TOOLS = ("sha256sum", "crc32")
ALL_BINS = TOOLS + ("pkg",)
# Shipped card binaries (size, sha256) at base 2d309d07 + A2-3761
# (patch 0015 raw fd 0; crc32 includes A2-3755 512 B chunks/fork guard)
# + A2-3796 (s1_exec FIFO page/counted rewrite; +96 B text each, 0 B BSS/data)
# + A2-3896 (sha256sum Slot-1 2048 B aligned stream chunk; +2 B BSS)
# + A2-4030/A2-3984 shared WPU plane gate via offload.c (size unchanged).
# pkg carries the A2-3774 Slot-1 streaming SHA-256 verification integration
# (2048 B chunks, A2-3869) on the same base.
PINNED = {
    "sha256sum": (
        41081,
        "3d1d00b341cf753568e962bc95e8a6776ec99e0eb744eb7dd125a6ab3bbfedfb",  # pin-ok: A2-4030/A2-3984 shipped /bin/sha256sum provenance refresh
    ),
    "crc32": (
        # A2-4030/A2-3984: shared WPU plane gate via offload.c (size unchanged).
        18274,
        "23e4e5036a496f01143ea69d4fc49a95bc41e758801c9ae5a11f341c236586bf",  # pin-ok: A2-4030/A2-3984 shipped /bin/crc32 provenance refresh
    ),
    "pkg": (
        # A2-4030/A2-3984: shared WPU plane gate (+3 B text).
        46049,
        "423c9c7e338af2283f8219b841c1615a6deaf124bf4fe826d4a30e92626f9163",  # pin-ok: A2-4030/A2-3984 shipped /bin/pkg provenance refresh
    ),
}

# Toolchain-independent provenance for the LC /bin/pkg binary (same pattern
# as scripts/test-a2-3189-cmd-opt.py's awk invariant): lc-build-id.py hashes
# the compiler binary and libmaux.a into __maux_lc_build_id, stamped twice in
# an LC binary (the "MLC1" + 4-byte id words).  Exact SHA-256 therefore varies
# between the local repaired HOST toolchain and the bench-b CI
# /opt/apple2-toolchains compiler even for identical 65C02 code (observed in
# ci #1224: same size, different exact sha256).  Accept the
# exact PINNED hash above or the pinned size plus SHA-256 with both 4-byte build-id
# words after MLC1 zeroed; every other byte stays pinned.
MASKED_LC_PIN = {
    "pkg": (46049, "d53e08bf56ca286b9539f17971412b309c4b5b0055dc01cc488b8519383f15b6"),  # pin-ok: masks only the two 4-byte toolchain/libmaux-derived LC build-id words
}

MAX_CYCLES = 40_000_000
BIG_LEN = 70_016
MAX_CYCLES_BIG_SW = 400_000_000
DATA_4K = bytes((i * 37 + 11) & 0xFF for i in range(4096))
# >64 KiB and >2,000 lines: exercises 32-bit byte counts and the Bar 2
# large-input no-OOM path on the shipped 65C02 binaries.
DATA_BIG = bytes((0x0A if i % 32 == 31 else (i * 29 + 7) & 0xFF)
                 for i in range(BIG_LEN))
STDIN_BYTES = b"Ab\x8d\x0d\xff\x80hello\n"
# A2-3761 regression corpus: all 256 byte values, embedded NULs, CR, LF,
# CRLF, and high-bit data including $8A/$8D/$FF; >512 B to span crc32/sha
# streaming chunks and >2045 B to exercise the sha256 software route.
BIN_STDIN = (bytes(range(256)) * 9 +
             b"\x00\x00nul\r\n\x0d\x0a\x8a\x8d\xff\x80")


class Failure(AssertionError):
    pass


class SetupError(RuntimeError):
    pass


class Result:
    def __init__(self, rc, out, err, log, cycles, syscalls):
        self.rc = rc
        self.out = out
        self.err = err
        self.log = log
        self.cycles = cycles
        self.syscalls = syscalls


def check(cond, msg):
    if not cond:
        raise Failure(msg)


def eq(what, got, want):
    if got != want:
        raise Failure("%s mismatch:\n  got  %r\n  want %r" %
                      (what, got, want))


def decode_fd0_text(data):
    """Guest fd0-2 text layer: mask bit 7 and map CR ($0D) to LF."""
    return bytes((0x0A if (b & 0x7F) == 0x0D else (b & 0x7F))
                 for b in data)


def sha_out(name, data):
    return ("%s  %s\n" % (hashlib.sha256(data).hexdigest(), name)).encode()


def crc_out(name, data):
    return ("%08x %d %s\n" % (zlib.crc32(data) & 0xFFFFFFFF,
                              len(data), name)).encode()


def sw_trace(tool, name, data_len, offload_disabled=False):
    if tool == "crc32":
        return ("crc32: %s: backend=sw\n" % name).encode()
    if offload_disabled:
        reason = "offload_disabled"
    else:
        reason = "too_large" if data_len > 2045 else "no_card"
    return ("sha256sum: %s: backend=sw reason=%s\n" %
            (name, reason)).encode()


def hw_trace(tool, name):
    return ("%s: %s: backend=slot1-wpu-stream\n" % (tool, name)).encode()


def compile_sim(work):
    cc = os.environ.get("CC", "cc")
    sim = work / "cmdsim_a2_3706_slot1"
    cmd = [
        cc, "-std=gnu99", "-O2", "-Wall", "-Wextra", "-Werror",
        "-Wno-error=maybe-uninitialized",
        "-I", str(ROOT / "tools" / "vendor" / "vrEmu6502" / "src"),
        "-I", str(ROOT / "firmware" / "wpu-rp2350" / "include"),
        str(HARNESS), str(FW_MODEL), str(VR_CPU),
        "-o", str(sim),
    ]
    r = subprocess.run(cmd, capture_output=True, text=True, timeout=120)
    if r.returncode != 0:
        raise SetupError("harness compile failed:\n%s\n%s" %
                         (r.stdout, r.stderr))
    return sim


class Guest:
    def __init__(self, sim, bins, work):
        self.sim = sim
        self.bins = bins
        self.work = work
        self.seq = 0

    def prepare(self, tool, args=(), stdin=b"", files=None, extra=(),
                envs=("WOZIX_OFFLOAD_TRACE=1",), wpu=1, max_cycles=MAX_CYCLES,
                bin_path=None):
        self.seq += 1
        d = self.work / ("r%05d" % self.seq)
        d.mkdir(parents=True)
        stdin_path = d / "stdin"
        stdin_path.write_bytes(stdin)
        out_path = d / "out"
        err_path = d / "err"
        log_path = d / "log"
        binp = Path(bin_path) if bin_path else self.bins[tool]
        cmd = [
            str(self.sim), str(binp), str(stdin_path), str(out_path),
            str(err_path), str(max_cycles), "--wpu", str(wpu),
            "--log", str(log_path),
        ]
        for e in envs:
            cmd += ["--env", e]
        cmd += list(extra)
        for name, data in (files or {}).items():
            p = d / ("f_" + name)
            p.write_bytes(data)
            cmd += ["--rfile", "%s=%s" % (name, p)]
        cmd += ["--arg", tool]
        for a in args:
            cmd += ["--arg", a]
        return {
            "cmd": cmd, "dir": d, "out": out_path, "err": err_path,
            "log": log_path, "max_cycles": max_cycles,
        }

    def finish(self, prep, proc, timeout=120):
        try:
            r = proc.communicate(timeout=timeout)
        except subprocess.TimeoutExpired:
            proc.kill()
            r = proc.communicate()
            raise Failure("harness timeout for %r" % (prep["cmd"][1:],))
        r = subprocess.CompletedProcess(proc.args, proc.returncode,
                                        r[0], r[1])
        stderr = r.stderr.decode("latin1", "replace")
        if "unimplemented syscall" in stderr:
            raise Failure("unimplemented syscall: %s" % stderr[-500:])
        rx = re.compile(r"^cmdsim: cycles=(\d+) syscalls=(\d+) "
                        r"status=(-?\d+) pc=[0-9A-F]{4}$")
        lines = stderr.strip().splitlines()
        check(len(lines) == 1 and rx.match(lines[0]),
              "unexpected harness stderr: %r" % (stderr,))
        m = rx.match(lines[0])
        cycles = int(m.group(1))
        syscalls = int(m.group(2))
        status = int(m.group(3))
        check(r.returncode == status and status >= 0 and
              cycles < prep["max_cycles"],
              "harness failed rc=%d status=%d cycles=%d" %
              (r.returncode, status, cycles))
        out = decode_fd0_text(prep["out"].read_bytes())
        err = decode_fd0_text(prep["err"].read_bytes())
        log = (prep["log"].read_text("latin1")
               if prep["log"].exists() else "")
        return Result(r.returncode, out, err, log, cycles, syscalls)

    def run(self, tool, args=(), stdin=b"", files=None, extra=(),
            envs=("WOZIX_OFFLOAD_TRACE=1",), wpu=1, max_cycles=MAX_CYCLES,
            bin_path=None, timeout=120):
        prep = self.prepare(tool, args, stdin, files, extra, envs, wpu,
                            max_cycles, bin_path)
        proc = subprocess.Popen(prep["cmd"], stdout=subprocess.PIPE,
                                stderr=subprocess.PIPE)
        return self.finish(prep, proc, timeout=timeout)


def make_lease_dir(work, name, content=None, rlk=None):
    d = work / name
    d.mkdir(parents=True)
    if content is not None:
        (d / "WPU-STREAM.LCK").write_bytes(content)
    if rlk is not None:
        (d / "WPU-STREAM.LCK.RLK").write_bytes(rlk)
    return d


def assert_hw_log(res, tool, name, updates=True, fresh=True):
    log = res.log
    if fresh:
        check("wpu reset" not in log,
              "%s %s: unexpected CTRL.RESET on fresh lease" %
              (tool, name))
    if tool == "sha256sum":
        check("wpu start op=3 len=0" in log, "sha init start missing")
        check("wpu start op=5 len=0" in log, "sha final start missing")
        check("wpu finish status=0x80 out=32" in log,
              "sha final digest not published")
        if updates:
            check("wpu start op=4 len=" in log, "sha update start missing")
    else:
        check("wpu start op=6 len=0" in log, "crc init start missing")
        check("wpu start op=8 len=0" in log, "crc final start missing")
        check("wpu finish status=0x80 out=4" in log,
              "crc final digest not published")
        if updates:
            check("wpu start op=7 len=" in log, "crc update start missing")
    check("unlink name=WPU-STREAM.LCK result=ok" in log,
          "%s %s: lease not released" % (tool, name))


def assert_sw_log(res, tool, name, data_len, offload_disabled=False):
    log = res.log
    check("wpu start" not in log,
          "%s %s: hardware started on software fallback" % (tool, name))
    check("creat name=WPU-STREAM.LCK result=ok" not in log,
          "%s %s: fresh lease created on software fallback" % (tool, name))
    check("unlink name=WPU-STREAM.LCK result=ok" not in log,
          "%s %s: lease unlinked on software fallback" % (tool, name))
    eq("software trace", res.err,
       sw_trace(tool, name, data_len, offload_disabled))


def slot1_update_lens(log, op):
    return [int(m.group(1)) for m in
            re.finditer(r"^wpu start op=%d len=(\d+)\b" % op, log,
                        re.M)]


def assert_slot1_chunk_alignment(what, log, op, total, cap=2048):
    """A2-3896: every full Slot-1 streaming UPDATE chunk is 512-byte aligned.

    Full chunks (all but the EOF tail, plus a final full chunk when total
    is an exact multiple of cap) must be the 512-multiple cap; a
    misaligned buffer cap (e.g. 2046 B) shifts every later read off the
    512-byte Minix2 block boundary and defeats the VFS direct fast path.
    """
    check(cap % 512 == 0,
          "%s: Slot-1 UPDATE cap %d not 512-byte aligned" % (what, cap))
    lens = slot1_update_lens(log, op)
    check(bool(lens), "%s: no Slot-1 UPDATE ops" % what)
    eq("%s: UPDATE total bytes" % what, sum(lens), total)
    check(all(0 < n <= cap for n in lens),
          "%s: UPDATE chunk outside 1..%d: %r" % (what, cap, lens))
    full = lens[:-1] + ([lens[-1]] if total and total % cap == 0 else [])
    eq("%s: full Slot-1 UPDATE chunk count" % what,
       len(full), total // cap)
    for i, n in enumerate(full):
        check(n % 512 == 0,
              "%s: full Slot-1 UPDATE chunk %d len=%d not 512-byte "
              "aligned (chunk_len %% 512 = %d)" % (what, i, n, n % 512))
        eq("%s: full Slot-1 UPDATE chunk %d" % (what, i), n, cap)
    return lens


def test_file_hardware(g):
    for tool in TOOLS:
        res = g.run(tool, ("F",), files={"F": DATA_4K})
        eq("%s rc" % tool, res.rc, 0)
        want_out = (sha_out("F", DATA_4K) if tool == "sha256sum"
                    else crc_out("F", DATA_4K))
        eq("%s stdout" % tool, res.out, want_out)
        eq("%s trace" % tool, res.err, hw_trace(tool, "F"))
        assert_hw_log(res, tool, "F")
        op = 4 if tool == "sha256sum" else 7
        eq("%s 4 KiB Slot-1 UPDATE chunks" % tool,
           assert_slot1_chunk_alignment("%s 4 KiB" % tool, res.log,
                                        op, len(DATA_4K)),
           [2048, 2048])
    print("ok   shipped file route (sha256sum + crc32 4 KiB hardware digests)")


def test_empty_and_multi(g):
    for tool in TOOLS:
        res = g.run(tool, ("E",), files={"E": b""})
        eq("%s empty rc" % tool, res.rc, 0)
        want = (sha_out("E", b"") if tool == "sha256sum"
                else crc_out("E", b""))
        eq("%s empty out" % tool, res.out, want)
        eq("%s empty trace" % tool, res.err, hw_trace(tool, "E"))
        assert_hw_log(res, tool, "E", updates=False)
        check("wpu start op=4" not in res.log and
              "wpu start op=7" not in res.log,
              "empty file must not issue UPDATE")
    a = bytes((i * 7 + 1) & 0xFF for i in range(700))
    b = bytes((i * 13 + 5) & 0xFF for i in range(5000))
    for tool in TOOLS:
        res = g.run(tool, ("F1", "F2"), files={"F1": a, "F2": b})
        eq("%s multi rc" % tool, res.rc, 0)
        want = ((sha_out("F1", a) + sha_out("F2", b))
                if tool == "sha256sum"
                else (crc_out("F1", a) + crc_out("F2", b)))
        eq("%s multi out" % tool, res.out, want)
        eq("%s multi trace" % tool, res.err,
           hw_trace(tool, "F1") + hw_trace(tool, "F2"))
        check(res.log.count("creat name=WPU-STREAM.LCK result=ok") == 2,
              "%s multi: expected 2 lease creates" % tool)
        check(res.log.count("unlink name=WPU-STREAM.LCK result=ok") == 2,
              "%s multi: expected 2 lease releases" % tool)
        init = 3 if tool == "sha256sum" else 6
        fin = 5 if tool == "sha256sum" else 8
        check(res.log.count("wpu start op=%d len=0" % init) == 2,
              "%s multi init count" % tool)
        check(res.log.count("wpu start op=%d len=0" % fin) == 2,
              "%s multi final count" % tool)
        if tool == "crc32":
            # 2048 B chunks (A2-3859): f1 700 B => 1 update;
            # f2 5000 B => 3 updates (2048+2048+904); total 4.
            check(res.log.count("wpu start op=7 len=") == 4,
                  "crc32 multi update count")
    print("ok   empty file + multiple files (both shipped binaries)")


def test_stdin_io(g):
    noff_env = ("WOZIX_NO_OFFLOAD=1", "WOZIX_OFFLOAD_TRACE=1")
    for tool in TOOLS:
        name = "<stdin>" if tool == "sha256sum" else "-"
        for label, payload in (("raw-mixed", STDIN_BYTES),
                               ("all-256", BIN_STDIN)):
            want = (sha_out(name, payload) if tool == "sha256sum"
                    else crc_out(name, payload))
            # tty fdstat (default 0x80): explicit kind gate -> software, no
            # hardware; stdin bytes are raw (A2-3761).
            res = g.run(tool, (), stdin=payload)
            eq("%s stdin %s tty rc" % (tool, label), res.rc, 0)
            eq("%s stdin %s tty out" % (tool, label), res.out, want)
            assert_sw_log(res, tool, name, len(payload))
            # pipe fdstat=1: explicit kind gate -> software, no hardware,
            # both offload-enabled and WOZIX_NO_OFFLOAD=1 paths.
            res = g.run(tool, (), stdin=payload, extra=("--fdstat", "0:1"))
            eq("%s stdin %s pipe rc" % (tool, label), res.rc, 0)
            eq("%s stdin %s pipe out" % (tool, label), res.out, want)
            assert_sw_log(res, tool, name, len(payload))
            res = g.run(tool, (), stdin=payload, extra=("--fdstat", "0:1"),
                        envs=noff_env)
            eq("%s stdin %s pipe noff rc" % (tool, label), res.rc, 0)
            eq("%s stdin %s pipe noff out" % (tool, label), res.out, want)
            assert_sw_log(res, tool, name, len(payload),
                          offload_disabled=True)
            # file-backed stdin fdstat=3 (`<` redirect): regular-file gate ->
            # hardware route when offload enabled, software under NO_OFFLOAD.
            res = g.run(tool, (), stdin=payload,
                        extra=("--fdstat", "0:3"))
            eq("%s stdin %s file rc" % (tool, label), res.rc, 0)
            eq("%s stdin %s file out" % (tool, label), res.out, want)
            eq("%s stdin %s file trace" % (tool, label), res.err,
               hw_trace(tool, name))
            assert_hw_log(res, tool, name)
            res = g.run(tool, (), stdin=payload,
                        extra=("--fdstat", "0:3"), envs=noff_env)
            eq("%s stdin %s file noff rc" % (tool, label), res.rc, 0)
            eq("%s stdin %s file noff out" % (tool, label), res.out, want)
            assert_sw_log(res, tool, name, len(payload),
                          offload_disabled=True)
            # File argument: both offload-enabled and WOZIX_NO_OFFLOAD=1.
            res = g.run(tool, ("BIN",), files={"BIN": payload})
            eq("%s file %s rc" % (tool, label), res.rc, 0)
            eq("%s file %s out" % (tool, label), res.out,
               (sha_out("BIN", payload) if tool == "sha256sum"
                else crc_out("BIN", payload)))
            eq("%s file %s trace" % (tool, label), res.err,
               hw_trace(tool, "BIN"))
            assert_hw_log(res, tool, "BIN")
            res = g.run(tool, ("BIN",), files={"BIN": payload},
                        envs=noff_env)
            eq("%s file %s noff rc" % (tool, label), res.rc, 0)
            eq("%s file %s noff out" % (tool, label), res.out,
               (sha_out("BIN", payload) if tool == "sha256sum"
                else crc_out("BIN", payload)))
            assert_sw_log(res, tool, "BIN", len(payload),
                          offload_disabled=True)
    print("ok   stdin raw all modes (file/< /pipe) x offload/no-offload "
          "+ all-256/NUL/CR/LF/CRLF/high-bit")


def test_live_contention(g):
    live42 = "0000000000040100"   # bits[5] bit 2 = pid 42, count=1
    for tool in TOOLS:
        ld = make_lease_dir(g.work, "live_kstat_%s" % tool, b"42\n")
        res = g.run(tool, ("F",), files={"F": DATA_4K},
                    extra=("--host-lease-dir", str(ld),
                           "--kstat-mask", live42))
        eq("%s live kstat rc" % tool, res.rc, 0)
        want = (sha_out("F", DATA_4K) if tool == "sha256sum"
                else crc_out("F", DATA_4K))
        eq("%s live kstat out" % tool, res.out, want)
        eq("%s live kstat trace" % tool, res.err,
           sw_trace(tool, "F", len(DATA_4K)))
        check("kstat op=2 result=ok" in res.log,
              "%s live kstat: kstat op2 not called" % tool)
        check("wpu start" not in res.log,
              "%s live kstat: hardware started" % tool)
        eq("%s live kstat lease intact" % tool,
           (ld / "WPU-STREAM.LCK").read_bytes(), b"42\n")
    # Guest kill fallback: ERR_INVAL root refusal and ERR_PERM are live.
    for tool, code in (("sha256sum", "0xE1"), ("crc32", "0xF1")):
        ld = make_lease_dir(g.work, "live_kill_%s" % tool, b"42\n")
        res = g.run(tool, ("F",), files={"F": DATA_4K},
                    extra=("--host-lease-dir", str(ld),
                           "--kill-rule", "42:%s" % code))
        eq("%s live kill rc" % tool, res.rc, 0)
        want = (sha_out("F", DATA_4K) if tool == "sha256sum"
                else crc_out("F", DATA_4K))
        eq("%s live kill out" % tool, res.out, want)
        eq("%s live kill trace" % tool, res.err,
           sw_trace(tool, "F", len(DATA_4K)))
        check("kstat op=2 result=err=0x45" in res.log,
              "%s live kill: expected kstat fallback" % tool)
        check("kill pid=42 signo=0 result=err=%s" % code
              in res.log,
              "%s live kill: kill rule not observed" % tool)
        check("wpu start" not in res.log,
              "%s live kill: hardware started" % tool)
        eq("%s live kill lease intact" % tool,
           (ld / "WPU-STREAM.LCK").read_bytes(), b"42\n")
    print("ok   live contention (kstat live; kill 0xE1/0xF1 EPERM live)")


def test_reclaim_and_locks(g):
    for tool in TOOLS:
        # Dead pid via kill fallback (kstat op2 unavailable).
        ld = make_lease_dir(g.work, "dead_kill_%s" % tool, b"42\n")
        res = g.run(tool, ("F",), files={"F": DATA_4K},
                    extra=("--host-lease-dir", str(ld),
                           "--kill-rule", "42:0xE7"))
        eq("%s dead reclaim rc" % tool, res.rc, 0)
        want = (sha_out("F", DATA_4K) if tool == "sha256sum"
                else crc_out("F", DATA_4K))
        eq("%s dead reclaim out" % tool, res.out, want)
        eq("%s dead reclaim trace" % tool, res.err, hw_trace(tool, "F"))
        check("kstat op=2 result=err=0x45" in res.log,
              "%s dead reclaim: kstat fallback missing" % tool)
        check("kill pid=42 signo=0 result=err=0xE7" in res.log,
              "%s dead reclaim: kill dead rule missing" % tool)
        first_start = ("wpu start op=3" if tool == "sha256sum"
                       else "wpu start op=6")
        check("wpu reset" in res.log and
              res.log.index("wpu reset") < res.log.index(first_start),
              "%s dead reclaim: CTRL.RESET not before first START" % tool)
        assert_hw_log(res, tool, "F", fresh=False)
        check(not (ld / "WPU-STREAM.LCK").exists(),
              "%s dead reclaim: lease not removed" % tool)
        check(not (ld / "WPU-STREAM.LCK.RLK").exists(),
              "%s dead reclaim: reclaim lock left behind" % tool)
    # kstat mask is authoritative: dead mask wins even if kill says live.
    ld = make_lease_dir(g.work, "kstat_dead", b"42\n")
    res = g.run("sha256sum", ("F",), files={"F": DATA_4K},
                extra=("--host-lease-dir", str(ld),
                       "--kstat-mask", "0000000000000000",
                       "--kill-rule", "42:0"))
    eq("kstat authoritative out", res.out, sha_out("F", DATA_4K))
    eq("kstat authoritative trace", res.err, hw_trace("sha256sum", "F"))
    check("kstat op=2 result=ok" in res.log,
          "kstat authoritative: op2 not observed")
    check("kill pid=42" not in res.log,
          "kstat authoritative: kill fallback should not run")
    check("wpu reset" in res.log and
          res.log.index("wpu reset") < res.log.index("wpu start op=3"),
          "kstat authoritative: CTRL.RESET missing before START")
    check(not (ld / "WPU-STREAM.LCK").exists(),
          "kstat authoritative: stale lease not removed")
    # Empty lease (owner killed between O_EXCL create and pid write).
    ld = make_lease_dir(g.work, "empty_lease", b"")
    res = g.run("sha256sum", ("F",), files={"F": DATA_4K},
                extra=("--host-lease-dir", str(ld)))
    eq("empty lease out", res.out, sha_out("F", DATA_4K))
    eq("empty lease trace", res.err, hw_trace("sha256sum", "F"))
    check("wpu reset" in res.log and
          res.log.index("wpu reset") < res.log.index("wpu start op=3"),
          "empty lease: CTRL.RESET missing before START")
    check(not (ld / "WPU-STREAM.LCK").exists(),
          "empty lease: not removed")
    # Reclaim lock busy: leave stale lease untouched, software fallback.
    ld = make_lease_dir(g.work, "rlk_busy", b"42\n", rlk=b"x")
    res = g.run("sha256sum", ("F",), files={"F": DATA_4K},
                extra=("--host-lease-dir", str(ld),
                       "--kill-rule", "42:0xE7"))
    eq("rlk busy rc", res.rc, 0)
    eq("rlk busy out", res.out, sha_out("F", DATA_4K))
    eq("rlk busy trace", res.err,
       sw_trace("sha256sum", "F", len(DATA_4K)))
    check("wpu start" not in res.log, "rlk busy: hardware started")
    eq("rlk busy lease preserved",
       (ld / "WPU-STREAM.LCK").read_bytes(), b"42\n")
    eq("rlk busy lock preserved",
       (ld / "WPU-STREAM.LCK.RLK").read_bytes(), b"x")
    print("ok   stale reclaim, kstat authority, empty lease, rlk serialization")


def test_faults_and_read_error(g):
    for tool in TOOLS:
        want = (sha_out("F", DATA_4K) if tool == "sha256sum"
                else crc_out("F", DATA_4K))
        for fault, marker in (("busy", "fault=busy"),
                              ("no-stream", "fault=no-stream")):
            res = g.run(tool, ("F",), files={"F": DATA_4K},
                        extra=("--wpu-fault", fault))
            eq("%s %s rc" % (tool, fault), res.rc, 0)
            eq("%s %s out" % (tool, fault), res.out, want)
            eq("%s %s trace" % (tool, fault), res.err,
               sw_trace(tool, "F", len(DATA_4K)))
            check(marker in res.log,
                  "%s %s: fault marker missing" % (tool, fault))
            check("wpu reset" in res.log,
                  "%s %s: CTRL.RESET missing" % (tool, fault))
            check("unlink name=WPU-STREAM.LCK result=ok" in res.log,
                  "%s %s: lease not released" % (tool, fault))
    res = g.run("sha256sum", ("F",), files={"F": DATA_4K},
                extra=("--wpu-fault", "err"))
    eq("sha err fault out", res.out, sha_out("F", DATA_4K))
    eq("sha err fault trace", res.err,
       sw_trace("sha256sum", "F", len(DATA_4K)))
    check("fault=err" in res.log and "wpu reset" in res.log and
          "unlink name=WPU-STREAM.LCK result=ok" in res.log,
          "sha err fault: reset/release missing")
    # LEASE-02: read error on F must abort/release the lease so G can stream.
    gdata = bytes((i * 13 + 7) & 0xFF for i in range(1500))
    res = g.run("sha256sum", ("F", "G"),
                files={"F": DATA_4K, "G": gdata},
                extra=("--read-error", "F:0x27"))
    eq("read-error rc", res.rc, 1)
    eq("read-error out", res.out, sha_out("G", gdata))
    eq("read-error err", res.err,
       b"sha256sum: F: read error: Input/output error\n" +
       hw_trace("sha256sum", "G"))
    check(res.log.count("creat name=WPU-STREAM.LCK result=ok") == 2,
          "read-error: expected two lease acquisitions")
    check(res.log.count("unlink name=WPU-STREAM.LCK result=ok") == 2,
          "read-error: expected two lease releases")
    check("wpu reset" in res.log and
          res.log.index("wpu reset") < res.log.index("wpu start op=3",
                                                      res.log.index("wpu reset")),
          "read-error: abort did not reset first lease")
    # crc32 read error also aborts/releases; G still streams on hardware.
    res = g.run("crc32", ("F", "G"),
                files={"F": DATA_4K, "G": gdata},
                extra=("--read-error", "F:0x27"))
    eq("crc read-error rc", res.rc, 1)
    eq("crc read-error out", res.out, crc_out("G", gdata))
    eq("crc read-error err", res.err,
       b"crc32: F: read error\n" + hw_trace("crc32", "G"))
    check(res.log.count("unlink name=WPU-STREAM.LCK result=ok") == 2,
          "crc read-error: lease not released for both files")
    print("ok   timeout/ERR/ERR_NO_STREAM restart + read-error lease release")


def test_large_input(g):
    assert len(DATA_BIG) == BIG_LEN and BIG_LEN > 65535
    assert DATA_BIG.count(b"\n") >= 2000
    for tool in TOOLS:
        want = (sha_out("BIG", DATA_BIG) if tool == "sha256sum"
                else crc_out("BIG", DATA_BIG))
        # 1) Slot-1 route, >64 KiB, exact digest and CRC-32 byte count.
        res = g.run(tool, ("BIG",), files={"BIG": DATA_BIG})
        eq("%s big slot1 rc" % tool, res.rc, 0)
        eq("%s big slot1 out" % tool, res.out, want)
        eq("%s big slot1 trace" % tool, res.err, hw_trace(tool, "BIG"))
        assert_hw_log(res, tool, "BIG")
        # 2048 B Slot-1 chunks (A2-3896): 34 full + 384 B tail, every
        # full chunk 512-byte aligned (sha256sum and crc32).
        op = 4 if tool == "sha256sum" else 7
        eq("%s big full Slot-1 UPDATE chunk count" % tool,
           assert_slot1_chunk_alignment("%s big" % tool, res.log,
                                        op, BIG_LEN),
           [2048] * (BIG_LEN // 2048) + [BIG_LEN % 2048])
        check("wpu start op=%d len=%d" % (op, BIG_LEN % 2048) in res.log,
              "%s big tail update missing" % tool)
        check("unlink name=WPU-STREAM.LCK result=ok" in res.log,
              "%s big slot1 lease not released" % tool)
        # 2) Software route (no card), same >64 KiB file, exact output.
        res = g.run(tool, ("BIG",), files={"BIG": DATA_BIG}, wpu=0,
                    max_cycles=MAX_CYCLES_BIG_SW)
        eq("%s big sw rc" % tool, res.rc, 0)
        eq("%s big sw out" % tool, res.out, want)
        assert_sw_log(res, tool, "BIG", BIG_LEN)
        # 3) Mid-stream fault (first UPDATE gets ERR_NO_STREAM): RESET,
        # lease release, rewind and exact software restart on the large file.
        res = g.run(tool, ("BIG",), files={"BIG": DATA_BIG},
                    extra=("--wpu-fault", "no-stream"),
                    max_cycles=MAX_CYCLES_BIG_SW)
        eq("%s big fault rc" % tool, res.rc, 0)
        eq("%s big fault out" % tool, res.out, want)
        eq("%s big fault trace" % tool, res.err,
           sw_trace(tool, "BIG", BIG_LEN))
        check("wpu fault=no-stream" in res.log,
              "%s big fault marker missing" % tool)
        check("wpu reset" in res.log,
              "%s big fault CTRL.RESET missing" % tool)
        check("unlink name=WPU-STREAM.LCK result=ok" in res.log,
              "%s big fault lease not released" % tool)
        check(res.log.count("creat name=WPU-STREAM.LCK result=ok") == 1,
              "%s big fault should acquire one lease" % tool)
    print("ok   >64 KiB large-input shipped-binary stress "
          "(Slot-1, software, mid-stream fault restart)")


def test_no_offload(g):
    for tool in TOOLS:
        res = g.run(tool, ("F",), files={"F": DATA_4K},
                    envs=("WOZIX_NO_OFFLOAD=1",))
        eq("%s no-offload rc" % tool, res.rc, 0)
        want = (sha_out("F", DATA_4K) if tool == "sha256sum"
                else crc_out("F", DATA_4K))
        eq("%s no-offload out" % tool, res.out, want)
        check("wpu start" not in res.log,
              "%s no-offload: hardware started" % tool)
        check("creat name=WPU-STREAM.LCK result=ok" not in res.log,
              "%s no-offload: lease created" % tool)
        check(b"backend=slot1-wpu-stream" not in res.err,
              "%s no-offload: hardware trace emitted" % tool)
    print("ok   WOZIX_NO_OFFLOAD=1 forces software, no lease/hardware")


def test_slot1_chunk_alignment(g):
    """A2-3896 regression: full Slot-1 streaming UPDATE chunks are
    512-byte aligned for sha256sum, crc32 and pkg."""
    for total in (2048, 2049, 4096, 4097, 40960 + 7):
        payload = bytes((i * 41 + 17) & 0xFF for i in range(total))
        want_chunks = [2048] * (total // 2048)
        if total % 2048:
            want_chunks.append(total % 2048)
        for tool in TOOLS:
            res = g.run(tool, ("F",), files={"F": payload})
            eq("%s align %d rc" % (tool, total), res.rc, 0)
            want = (sha_out("F", payload) if tool == "sha256sum"
                    else crc_out("F", payload))
            eq("%s align %d out" % (tool, total), res.out, want)
            eq("%s align %d trace" % (tool, total), res.err,
               hw_trace(tool, "F"))
            op = 4 if tool == "sha256sum" else 7
            eq("%s align %d UPDATE chunks" % (tool, total),
               assert_slot1_chunk_alignment("%s %d B" % (tool, total),
                                            res.log, op, total),
               want_chunks)
    data = bytes((i * 37 + 11) & 0xFF for i in range(4096))
    index = (b"hello|1.0|4096|" + b"0" * 64 +
             b"|hello.bin|align check\n")
    res = g.run("pkg", ("-d", "/repo", "install", "hello"),
                files={"INDEX.TXT": index, "HELLO.BIN": data})
    eq("pkg align rc", res.rc, 1)
    eq("pkg align 4096 B Slot-1 UPDATE chunks",
       assert_slot1_chunk_alignment("pkg 4096 B", res.log, 4, len(data)),
       [2048, 2048])
    print("ok   Slot-1 streaming UPDATE chunks 512-byte aligned "
          "(sha256sum + crc32 + pkg)")


def test_pkg_slot1_verify(g):
    """Shipped /bin/pkg verification on the existing cmdsim harness.

    A mismatched trusted digest stops install before ProDOS SETINFO/RENAME,
    so the full streaming SHA-256 verify path runs in the shipped 65C02 pkg:
    Slot-1 hardware route (2048 B UPDATEs, lease release, trace), software
    fallback with no card, WOZIX_NO_OFFLOAD=1, and mid-stream
    ERR_NO_STREAM restart in SW.  The card/dest file bytes are checked by
    the host unit test apps/maux/pkg_slot1_host_test.c (same pkg.c + SDK)."""
    data = bytes((i * 37 + 11) & 0xFF for i in range(4096))
    bad_sha = b"0" * 64
    index = (b"hello|1.0|4096|" + bad_sha +
             b"|hello.bin|slot1 verify\n")
    files = {"INDEX.TXT": index, "HELLO.BIN": data}
    args = ("-d", "/repo", "install", "hello")
    mismatch = b"pkg: checksum mismatch for hello\n"
    hw = b"pkg: hello: backend=slot1-wpu-stream\n"
    sw = b"pkg: hello: backend=sw\n"

    # 1) Slot-1 route: hash during the single read pass, fail closed on digest.
    res = g.run("pkg", args, files=files, extra=("--log-io",))
    eq("pkg slot1 rc", res.rc, 1)
    eq("pkg slot1 stdout", res.out, b"")
    eq("pkg slot1 stderr", res.err, hw + mismatch)
    check("wpu start op=3 len=0" in res.log, "pkg slot1 INIT missing")
    check("wpu start op=5 len=0" in res.log, "pkg slot1 FINAL missing")
    check("wpu finish status=0x80 out=32" in res.log,
          "pkg slot1 digest not published")
    eq("pkg slot1 2048-B update count",
       res.log.count("wpu start op=4 len=2048"), 2)
    eq("pkg slot1 512-byte-aligned UPDATE chunks",
       assert_slot1_chunk_alignment("pkg slot1", res.log, 4, len(data)),
       [2048, 2048])
    check("unlink name=WPU-STREAM.LCK result=ok" in res.log,
          "pkg slot1 lease not released")
    eq("pkg slot1 source opens",
       res.log.count("open name=HELLO.BIN fd="), 1)
    eq("pkg slot1 single-pass 2048-B reads",
       res.log.count("read fd=3 req=2048 trans="), 3)

    # 2) No card: same verification through the SW SHA-256, no lease/no WPU.
    res = g.run("pkg", args, files=files, wpu=0, extra=("--log-io",))
    eq("pkg no-card rc", res.rc, 1)
    eq("pkg no-card stdout", res.out, b"")
    eq("pkg no-card stderr", res.err, sw + mismatch)
    check("wpu start" not in res.log, "pkg no-card: hardware started")
    check("creat name=WPU-STREAM.LCK result=ok" not in res.log,
          "pkg no-card: lease created")
    eq("pkg no-card source opens",
       res.log.count("open name=HELLO.BIN fd="), 1)

    # 3) WOZIX_NO_OFFLOAD=1 forces SW even with the modeled card present.
    res = g.run("pkg", args, files=files, wpu=1,
                envs=("WOZIX_OFFLOAD_TRACE=1", "WOZIX_NO_OFFLOAD=1"),
                extra=("--log-io",))
    eq("pkg no-offload rc", res.rc, 1)
    eq("pkg no-offload stderr", res.err, sw + mismatch)
    check("wpu start" not in res.log,
          "pkg no-offload: hardware started")
    check("creat name=WPU-STREAM.LCK result=ok" not in res.log,
          "pkg no-offload: lease created")

    # 4) Mid-stream ERR_NO_STREAM: RESET + release + SW restart (second read).
    res = g.run("pkg", args, files=files,
                extra=("--log-io", "--wpu-fault", "no-stream"))
    eq("pkg fault rc", res.rc, 1)
    eq("pkg fault stderr", res.err, sw + mismatch)
    check("wpu fault=no-stream" in res.log,
          "pkg fault marker missing")
    check("wpu reset" in res.log, "pkg fault CTRL.RESET missing")
    check("unlink name=WPU-STREAM.LCK result=ok" in res.log,
          "pkg fault lease not released")
    eq("pkg fault fresh lease count",
       res.log.count("creat name=WPU-STREAM.LCK result=ok"), 1)
    eq("pkg fault restart source opens",
       res.log.count("open name=HELLO.BIN fd="), 2)
    print("ok   shipped /bin/pkg Slot-1 verify route (hw, SW, NO_OFFLOAD, "
          "fault restart)")


def test_concurrent_contention(g):
    # Two real cmdsim processes share a host lease directory.  Parent has
    # bank-id 2 and holds the lease while sleeping in START; rival has
    # bank-id 1 and a kstat mask marking pid 2 live.
    ld = make_lease_dir(g.work, "concurrent_lease")
    live2 = "0400000000000100"   # bits[0] bit 2 = pid 2, count=1
    pprep = g.prepare("sha256sum", ("F",), files={"F": DATA_4K},
                      extra=("--host-lease-dir", str(ld),
                             "--bank-id", "2",
                             "--wpu-hold-init-ms", "1500"))
    pproc = subprocess.Popen(pprep["cmd"], stdout=subprocess.PIPE,
                             stderr=subprocess.PIPE)
    lease = ld / "WPU-STREAM.LCK"
    deadline = time.time() + 10.0
    while time.time() < deadline:
        if lease.exists() and lease.read_bytes() == b"2\n":
            break
        if pproc.poll() is not None:
            break
        time.sleep(0.02)
    check(lease.exists() and lease.read_bytes() == b"2\n",
          "concurrent: parent did not publish lease before timeout")
    rres = g.run("sha256sum", ("F",), files={"F": DATA_4K},
                 extra=("--host-lease-dir", str(ld),
                        "--bank-id", "1",
                        "--kstat-mask", live2))
    pres = g.finish(pprep, pproc, timeout=60)
    eq("concurrent parent rc", pres.rc, 0)
    eq("concurrent parent out", pres.out, sha_out("F", DATA_4K))
    eq("concurrent parent trace", pres.err, hw_trace("sha256sum", "F"))
    assert_hw_log(pres, "sha256sum", "F")
    eq("concurrent rival rc", rres.rc, 0)
    eq("concurrent rival out", rres.out, sha_out("F", DATA_4K))
    eq("concurrent rival trace", rres.err,
       sw_trace("sha256sum", "F", len(DATA_4K)))
    check("kstat op=2 result=ok" in rres.log,
          "concurrent rival: live kstat probe missing")
    check("wpu start" not in rres.log,
          "concurrent rival: hardware started despite live lease")
    check(not lease.exists(), "concurrent: lease left behind")
    print("ok   two-process contention over a shared real lease file")


def find_card(path):
    if path:
        p = Path(path)
        return p if p.is_file() else None
    if CARD_DEFAULT.is_file():
        return CARD_DEFAULT
    return None


def extract_bins(card, work):
    a2minix = ROOT / "build" / "tools" / "a2minix"
    if not a2minix.is_file():
        raise SetupError("missing build/tools/a2minix; build card tools")
    listing = subprocess.run([str(a2minix), "ls", str(card), "/bin"],
                             capture_output=True, text=True)
    if listing.returncode != 0:
        raise SetupError("a2minix ls failed: %s" % listing.stderr.strip())
    names = set(listing.stdout.split())
    bindir = work / "bin"
    bindir.mkdir()
    bins = {}
    for tool in ALL_BINS:
        if tool not in names:
            raise SetupError("/bin/%s is not present on %s" % (tool, card))
        dst = bindir / tool
        with open(dst, "wb") as fh:
            r = subprocess.run([str(a2minix), "cat", str(card),
                                "/bin/" + tool],
                               stdout=fh, stderr=subprocess.PIPE)
        if r.returncode != 0:
            raise SetupError("a2minix cat /bin/%s failed: %s" %
                             (tool, r.stderr.decode("latin1")[:200]))
        bins[tool] = dst
    return bins


def masked_lc_sha256(raw):
    """SHA-256 with both 4-byte __maux_lc_build_id words after MLC1 zeroed."""
    data = bytearray(raw)
    sites = 0
    pos = 0
    while True:
        i = data.find(b"MLC1", pos)
        if i < 0:
            break
        if i + 8 > len(data):
            return None
        data[i + 4:i + 8] = b"\0\0\0\0"
        sites += 1
        pos = i + 4
    if sites != 2:
        return None
    return hashlib.sha256(bytes(data)).hexdigest()


def verify_bins(bins, source):
    for tool in ALL_BINS:
        raw = bins[tool].read_bytes()
        sha = hashlib.sha256(raw).hexdigest()
        n, h = PINNED[tool]
        if len(raw) == n and sha == h:
            continue
        masked = MASKED_LC_PIN.get(tool)
        if masked is not None:
            want_len, want_msha = masked
            msha = masked_lc_sha256(raw)
            check(len(raw) == want_len and msha == want_msha,
                  "%s /bin/%s provenance mismatch: size=%d sha256=%s "
                  "lc-masked-sha256=%s (want size=%d lc-masked-sha256=%s)" %
                  (source, tool, len(raw), sha, msha, want_len, want_msha))
            continue
        check(False, "%s /bin/%s provenance mismatch: size=%d sha256=%s" %
              (source, tool, len(raw), sha))


def perf_mode(sim, bins, work, base_bin_dir):
    base = None
    if base_bin_dir:
        bd = Path(base_bin_dir)
        base = {t: bd / t for t in TOOLS}
        for t, p in base.items():
            if not p.is_file():
                raise SetupError("missing base %s in %s" % (p, bd))
    guest = Guest(sim, bins, work)
    print("A2-3706 PERF (4096-byte file, same vrEmu6502 cmdsim harness, "
          "modeled Slot-1 fast-plane card)")
    print("tool      bin     card   cycles")
    head = {}
    base_cyc = {}
    for tool in TOOLS:
        for label, wpu in (("no-card", 0), ("modeled-card", 1)):
            res = guest.run(tool, ("F",), files={"F": DATA_4K},
                            envs=(), wpu=wpu)
            eq("%s %s rc" % (tool, label), res.rc, 0)
            want = (sha_out("F", DATA_4K) if tool == "sha256sum"
                    else crc_out("F", DATA_4K))
            eq("%s %s out" % (tool, label), res.out, want)
            head[(tool, wpu)] = res.cycles
            print("%-9s head    %-4s   %d" %
                  (tool, "yes" if wpu else "no", res.cycles))
        if base:
            for label, wpu in (("no-card", 0), ("modeled-card", 1)):
                res = guest.run(tool, ("F",), files={"F": DATA_4K},
                                envs=(), wpu=wpu, bin_path=base[tool])
                eq("%s base %s rc" % (tool, label), res.rc, 0)
                want = (sha_out("F", DATA_4K) if tool == "sha256sum"
                        else crc_out("F", DATA_4K))
                eq("%s base %s out" % (tool, label), res.out, want)
                base_cyc[(tool, wpu)] = res.cycles
                print("%-9s base    %-4s   %d" %
                      (tool, "yes" if wpu else "no", res.cycles))
            # Bar 3: no-card within +10% of base; card much cheaper.
            check(head[(tool, 0)] <= base_cyc[(tool, 0)] * 1.10,
                  "%s no-card regression >10%%: base=%d head=%d" %
                  (tool, base_cyc[(tool, 0)], head[(tool, 0)]))
        check(head[(tool, 1)] < head[(tool, 0)] // 2,
              "%s modeled-card cycles not >=2x faster: sw=%d hw=%d" %
              (tool, head[(tool, 0)], head[(tool, 1)]))
    print("A2-3706 PERF: PASS")
    return 0


def cardless_check():
    for p in (HARNESS, FW_MODEL, VR_CPU, HOST_SCRIPT):
        if not p.is_file():
            raise SetupError("missing tracked file: %s" % p)
    with tempfile.TemporaryDirectory(prefix="a2-3706-cardless.") as td:
        work = Path(td)
        compile_sim(work)
    print("A2-3706: cardless structural self-check PASS; shipped-binary "
          "stage SKIPPED (no staged card)")
    return 0


def main(argv=None):
    ap = argparse.ArgumentParser(
        description="A2-3706 shipped Slot-1 WPU streaming evidence suite")
    ap.add_argument("--card", help="workstation card HDV")
    ap.add_argument("--bin-dir", help="pre-extracted /bin directory")
    ap.add_argument("--base-bin-dir", help="base binaries for --perf")
    ap.add_argument("--cardless", action="store_true",
                    help="structural/compile check only (no card)")
    ap.add_argument("--perf", action="store_true",
                    help="measure base/head cycles on the same harness")
    ap.add_argument("--keep", action="store_true", help="keep work dir")
    args = ap.parse_args(argv)
    try:
        if args.cardless:
            return cardless_check()
        tmp = None
        if args.keep:
            tmp = tempfile.mkdtemp(prefix="a2-3706-suite.")
            work = Path(tmp)
            print("A2-3706 work: %s" % work)
        else:
            tmp = tempfile.TemporaryDirectory(prefix="a2-3706-suite.")
            work = Path(tmp.name)
        try:
            bins = None
            if args.bin_dir:
                bd = Path(args.bin_dir)
                if not bd.is_dir():
                    raise SetupError("--bin-dir is not a directory: %s" % bd)
                bins = {t: bd / t for t in ALL_BINS}
                for t, p in bins.items():
                    if not p.is_file():
                        raise SetupError("missing %s in --bin-dir" % p)
                verify_bins(bins, "bin-dir %s" % bd)
            else:
                card = find_card(args.card)
                if card is None:
                    if args.card:
                        raise SetupError("--card not found: %s" % args.card)
                    raise SetupError(
                        "workstation card missing: %s (build it with "
                        "scripts/test-direct-workstation.sh --stage image "
                        "or scripts/build-direct-workstation-image.sh)" %
                        CARD_DEFAULT)
                card_sha = hashlib.sha256(card.read_bytes()).hexdigest()
                print("A2-3706 card: %s size=%d sha256=%s" %
                      (card, card.stat().st_size, card_sha))
                bins = extract_bins(card, work)
                verify_bins(bins, "card %s" % card)
            for tool in ALL_BINS:
                p = bins[tool]
                print("A2-3706 pinned /bin/%s: size=%d sha256=%s" %
                      (tool, p.stat().st_size,
                       hashlib.sha256(p.read_bytes()).hexdigest()))
            sim = compile_sim(work)
            if args.perf:
                return perf_mode(sim, bins, work, args.base_bin_dir)
            guest = Guest(sim, bins, work)
            tests = [
                ("file hardware", test_file_hardware),
                ("empty + multi", test_empty_and_multi),
                ("stdin IO-01", test_stdin_io),
                ("live contention", test_live_contention),
                ("reclaim + locks", test_reclaim_and_locks),
                ("faults + read error", test_faults_and_read_error),
                ("large input", test_large_input),
                ("no-offload", test_no_offload),
                ("two-process contention", test_concurrent_contention),
                ("Slot-1 chunk alignment", test_slot1_chunk_alignment),
                ("pkg Slot-1 verify", test_pkg_slot1_verify),
            ]
            for label, fn in tests:
                try:
                    fn(guest)
                except Failure as e:
                    print("FAIL %s: %s" % (label, e))
                    return 1
            print("A2-3706: PASS (%d shipped-binary groups, %d guest runs)"
                  % (len(tests), guest.seq))
            return 0
        finally:
            if tmp is not None and not args.keep:
                tmp.cleanup()
    except SetupError as e:
        print("A2-3706 setup failure: %s" % e, file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
