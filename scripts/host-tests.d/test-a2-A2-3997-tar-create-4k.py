#!/usr/bin/env python3
# a2-host-only: yes
"""A2-3997: tar create 4096 B data chunks (0 BSS, 0 kernel bytes).

HOST-only, 0 MAME, 0 Docker:
  * compiles the tracked apps/maux/tar.c with gcc (plain and an instrumented
    read/write trace build) and compares every created archive byte-for-byte
    and SHA-256 against an independent Python ustar model;
  * sizes 0, 1, 511, 512, 513, 3584, 3585, 4095, 4096, 4097, 8192 and 65536
    verify 4096 B create chunks, ceil512 padding, extraction round-trips and
    the exact archive SHA-256;
  * 64 KiB create reads and writes 16 x 4096 B data chunks (8x fewer than the
    old 128 x 512 B loop), plus header/trailer 512 B blocks;
  * short-read/EOF injection verifies padding stops at ceil512(got) (including
    got=1/513/3584/4095/4097, no full 4096 B write below 3585 B), and short
    write injection verifies write_full reassembles the exact archive;
  * binary `-f -` stdout and recursive directory create/list/extract round-trip;
  * when build/bin/maux-llvm/tar.bin (or --bin-dir/--bin) exists, runs the
    guest 65C02 tar under cmdsim_a2_3188 with --log-io and asserts 16 x 4096 B
    read/write syscalls, guest archive SHA-256, edge padding and guest
    extraction round-trip.  Provenance size/SHA-256 is logged, never pinned.
"""
from __future__ import annotations

import argparse
import hashlib
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
SRC = ROOT / "apps" / "maux" / "tar.c"
LOCAL_BIN = ROOT / "build" / "bin" / "maux-llvm" / "tar.bin"
HARNESS = ROOT / "os" / "maux" / "direct" / "test" / "cmdsim_a2_3188.c"
VR = ROOT / "tools" / "vendor" / "vrEmu6502" / "src"

CHUNK = 4096
PIDX_SIZES = [0, 1, 511, 512, 513, 3584, 3585, 4095, 4096, 4097, 4609, 8192, 65536]
SHORT_READ_LIMITS = [0, 1, 513, 3584, 3585, 4095, 4096, 4097]
MAX_GUEST_CYCLES = 20_000_000
# cmdsim_a2_3188 GFI has no access-byte field, so the SDK legacy stat path
# reports guest member mode 0000; host gcc tests use 0644 from host stat.
GUEST_MODE = 0

IO_RE = re.compile(
    r"^(read|write) fd=(\d+) req=(\d+) trans=(\d+)(?: err=0x([0-9A-Fa-f]+))?$"
)
TRACE_RE = re.compile(r"^[RW] (\d+) (\d+) (\d+)$")


def check(cond, msg):
    if not cond:
        raise AssertionError(msg)


def sha(data):
    return hashlib.sha256(data).hexdigest()


def pattern(n):
    return bytes((i * 37 + 11) & 0xFF for i in range(n))


def put_oct(width, value):
    """tar.c put_oct: width includes the trailing NUL."""
    out = bytearray(width)
    out[width - 1] = 0
    for i in range(width - 2, -1, -1):
        out[i] = 0x30 + (value & 7)
        value >>= 3
    return bytes(out)


def ustar_header(name, size, mode=0o644, isdir=False):
    nb = name.encode("ascii")
    check(len(nb) < 100, "oracle header name too long: %r" % name)
    h = bytearray(512)
    h[:len(nb)] = nb
    h[100:108] = put_oct(8, mode & 0o777)
    h[108:116] = put_oct(8, 0)
    h[116:124] = put_oct(8, 0)
    h[124:136] = put_oct(12, 0 if isdir else size)
    h[136:148] = put_oct(12, 0)
    h[148:156] = b" " * 8
    h[156] = ord("5") if isdir else ord("0")
    h[257:263] = b"ustar\x00"
    h[263:265] = b"00"
    h[265:270] = b"root\x00"
    h[297:302] = b"root\x00"
    total = sum(h[:148]) + 8 * 32 + sum(h[156:])
    h[148:155] = put_oct(7, total)
    h[155] = 0x20
    return bytes(h)


def ceil512(n):
    return (n + 511) & ~511


def ustar_single(name, data, mode=0o644):
    pad = len(data) + (-len(data) % 512)
    return ustar_header(name, len(data), mode) + data + b"\x00" * (pad - len(data)) + b"\x00" * 1024


def expected_chunks(size):
    """Expected data write lengths from the A2-3997 4096 B create loop."""
    chunks = []
    rem = size
    while rem > 0:
        want = min(rem, CHUNK)
        chunks.append(ceil512(want))
        rem -= want
    return chunks


def expected_reads(size):
    reads = []
    rem = size
    while rem > 0:
        want = min(rem, CHUNK)
        reads.append(want)
        rem -= want
    return reads


def expected_short_create(size, limit):
    """Model read_full + zero_tail + write_full when EOF arrives after limit bytes."""
    data_writes = []
    got_total = 0
    rem = size
    left = limit
    while rem > 0:
        want = min(rem, CHUNK)
        got = min(want, left)
        left -= got
        got_total += got
        outlen = ceil512(got)
        if outlen:
            data_writes.append(outlen)
        if got < want:
            break
        rem -= want
    return data_writes, got_total


def chunk_calls(want, cap):
    calls = 0
    rem = want
    while rem > 0:
        rem -= min(rem, cap)
        calls += 1
    return calls


def header_checksum_ok(h):
    field = h[148:155].split(b"\x00")[0].lstrip(b" ")
    try:
        want = int(field.decode("ascii") or "0", 8)
    except ValueError:
        return False
    got = sum(h[:148]) + 8 * 32 + sum(h[156:])
    return got == want


def parse_ustar(archive):
    """Parse a ustar archive and return (entries, trailer_zero_blocks)."""
    entries = []
    off = 0
    while True:
        check(off + 512 <= len(archive), "truncated archive header at %d" % off)
        h = archive[off:off + 512]
        off += 512
        if h == b"\x00" * 512:
            # First zero block consumed; tar writes a second 512 B zero block.
            return entries, (archive[off:] == b"\x00" * 512 and
                             len(archive) == off + 512)
        check(h[257:263] == b"ustar\x00", "missing ustar magic at %d" % (off - 512))
        check(header_checksum_ok(h), "bad header checksum at %d" % (off - 512))
        nlen = h[:100].find(b"\x00")
        check(nlen > 0, "bad member name at %d" % (off - 512))
        name = h[:nlen].decode("ascii")
        size = int(h[124:135].split(b"\x00")[0].decode("ascii") or "0", 8)
        typ = chr(h[156]) if h[156] else "0"
        check(off + size <= len(archive), "truncated member %s" % name)
        data = archive[off:off + size]
        padded = ceil512(size)
        off += padded
        check(off <= len(archive), "truncated member pad %s" % name)
        entries.append((name, typ, data))


# --------------------------------------------------------------- host builds

TRACE_WRAPPER = r"""
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <unistd.h>
#include <cli_help.h>

static FILE *trace_rlog;
static FILE *trace_wlog;
static long trace_rleft = -1;
static long trace_wcap;
static ssize_t trace_read(int fd, void *buf, size_t n)
{
    if (trace_rleft == 0)
        return 0;
    size_t want = n;
    if (trace_rleft > 0 && n > (size_t)trace_rleft)
        n = (size_t)trace_rleft;
    ssize_t r = syscall(SYS_read, fd, buf, n);
    if (r > 0) {
        if (trace_rleft > 0)
            trace_rleft -= r;
        if (trace_rlog)
            fprintf(trace_rlog, "R %d %zu %zd\n", fd, want, r);
    }
    return r;
}
static ssize_t trace_write(int fd, const void *buf, size_t n)
{
    size_t want = n;
    if (trace_wcap > 0 && n > (size_t)trace_wcap)
        n = (size_t)trace_wcap;
    ssize_t w = syscall(SYS_write, fd, buf, n);
    if (w > 0 && trace_wlog)
        fprintf(trace_wlog, "W %d %zu %zd\n", fd, want, w);
    return w;
}
#define main tar_trace_real_main
#define read trace_read
#define write trace_write
#include "tar.c"
#undef read
#undef write
#undef main

int main(int argc, char **argv)
{
    const char *p = getenv("TAR_TRACE_RLOG");
    if (p && *p) {
        trace_rlog = fopen(p, "w");
        if (!trace_rlog)
            return 125;
        setvbuf(trace_rlog, NULL, _IONBF, 0);
    }
    p = getenv("TAR_TRACE_WLOG");
    if (p && *p) {
        trace_wlog = fopen(p, "w");
        if (!trace_wlog)
            return 125;
        setvbuf(trace_wlog, NULL, _IONBF, 0);
    }
    p = getenv("TAR_TRACE_RLIMIT");
    if (p && *p)
        trace_rleft = strtol(p, NULL, 10);
    p = getenv("TAR_TRACE_WCAP");
    if (p && *p)
        trace_wcap = strtol(p, NULL, 10);
    int rc = tar_trace_real_main(argc, argv);
    if (trace_rlog)
        fclose(trace_rlog);
    if (trace_wlog)
        fclose(trace_wlog);
    return rc;
}
"""


def compile_host(work):
    plain = work / "tar-host"
    trace = work / "tar-trace"
    wrapper = work / "tar_trace.c"
    wrapper.write_text(TRACE_WRAPPER, encoding="utf-8")
    for out, src in ((plain, str(SRC)), (trace, str(wrapper))):
        cmd = ["gcc", "-std=gnu99", "-O1", "-Wall", "-Wextra",
               "-I", str(ROOT / "apps" / "maux"), "-o", str(out), src]
        r = subprocess.run(cmd, capture_output=True, text=True, timeout=60)
        check(r.returncode == 0, "gcc build failed for %s:\n%s" %
              (out.name, r.stderr[-2000:]))
    return plain, trace


def run_cmd(cmd, cwd, env_extra=None, timeout=30):
    env = os.environ.copy()
    for k in ("TAR_TRACE_RLOG", "TAR_TRACE_WLOG", "TAR_TRACE_RLIMIT",
              "TAR_TRACE_WCAP"):
        env.pop(k, None)
    if env_extra:
        env.update(env_extra)
    return subprocess.run([str(x) for x in cmd], cwd=str(cwd), env=env,
                          capture_output=True, timeout=timeout)


def parse_trace(path):
    recs = []
    if not path.is_file():
        return recs
    for line in path.read_text(encoding="ascii").splitlines():
        m = TRACE_RE.match(line)
        check(m is not None, "bad trace line: %r" % line)
        recs.append((int(m.group(1)), int(m.group(2)), int(m.group(3))))
    return recs


def run_trace(trace_bin, args, cwd, rlimit=None, wcap=None):
    rlog = cwd / ("rlog-%d" % next_id())
    wlog = cwd / ("wlog-%d" % next_id())
    env = {"TAR_TRACE_RLOG": str(rlog), "TAR_TRACE_WLOG": str(wlog)}
    if rlimit is not None:
        env["TAR_TRACE_RLIMIT"] = str(rlimit)
    if wcap is not None:
        env["TAR_TRACE_WCAP"] = str(wcap)
    r = run_cmd([trace_bin] + list(args), cwd, env)
    check(r.returncode == 0, "tar-trace %r failed rc=%d stderr=%r" %
          (args, r.returncode, r.stderr[:400]))
    return parse_trace(rlog), parse_trace(wlog), r


counter = 0


def next_id():
    global counter
    counter += 1
    return counter


# --------------------------------------------------------------- host tests

def test_host_create(trace_bin, plain_bin, work):
    print("== host source create: 4096 B chunks + SHA-256 oracle + round-trip ==")
    for size in PIDX_SIZES:
        d = work / ("h%d" % next_id())
        d.mkdir()
        f = d / "f"
        data = pattern(size)
        f.write_bytes(data)
        f.chmod(0o644)
        reads, writes, _ = run_trace(trace_bin, ["-cf", "out.tar", "f"], d)
        archives = (d / "out.tar").read_bytes()
        oracle = ustar_single("f", data)
        check(archives == oracle, "size %d archive bytes differ from oracle" % size)
        check(sha(archives) == sha(oracle), "size %d SHA-256 mismatch" % size)
        exp_reads = expected_reads(size)
        check([(req, trans) for _fd, req, trans in reads] ==
              [(want, want) for want in exp_reads],
              "size %d reads %r != %r" % (size, reads, exp_reads))
        check(len(writes) == len(expected_chunks(size)) + 3,
              "size %d write count %d" % (size, len(writes)))
        wfd = writes[0][0]
        check(all(fd == wfd for fd, _req, _trans in writes),
              "size %d archive writes on multiple fds" % size)
        check(writes[0][1:] == (512, 512),
              "size %d header write %r" % (size, writes[0]))
        check(writes[-1][1:] == (512, 512) and writes[-2][1:] == (512, 512),
              "size %d trailer writes %r" % (size, writes[-2:]))
        data_writes = writes[1:-2]
        chunks = expected_chunks(size)
        check([(req, trans) for _fd, req, trans in data_writes] ==
              [(c, c) for c in chunks],
              "size %d data writes %r != %r" % (size, data_writes, chunks))
        if size > 0:
            check(reads[0][0] != wfd, "size %d source and archive share fd" % size)
        if size == 65536:
            check(len(reads) == 16 and len(data_writes) == 16,
                  "64 KiB create must use 16 x 4096 B data reads/writes")
            check(len(data_writes) * 8 == 128,
                  "64 KiB create is 8x fewer data writes than 128 x 512 B")
        # Plain unwindrop host extraction round-trip.
        out = d / "out"
        out.mkdir()
        r = run_cmd([plain_bin, "-xf", "out.tar", "-C", "out"], d)
        check(r.returncode == 0, "size %d extract rc=%d stderr=%r" %
              (size, r.returncode, r.stderr[:300]))
        got = out / "f"
        check(got.is_file() and got.read_bytes() == data,
              "size %d extraction bytes differ" % size)
        print("PASS host size %-5d sha256=%s chunks=%s" %
              (size, sha(oracle)[:16], chunks))


def test_host_short_read(trace_bin, work):
    print("== host short-read / EOF injection: ceil512(got) padding only ==")
    size = 8192
    data = pattern(size)
    for limit in SHORT_READ_LIMITS:
        d = work / ("sr%d" % next_id())
        d.mkdir()
        f = d / "f"
        f.write_bytes(data)
        f.chmod(0o644)
        reads, writes, _ = run_trace(trace_bin, ["-cf", "out.tar", "f"], d,
                                     rlimit=limit)
        expected_chunks, got_total = expected_short_create(size, limit)
        check(len(writes) == len(expected_chunks) + 3,
              "limit %d write count %d" % (limit, len(writes)))
        check(writes[0][1:] == (512, 512) and
              writes[-1][1:] == (512, 512) and
              writes[-2][1:] == (512, 512),
              "limit %d header/trailer %r" % (limit, writes))
        got_writes = [trans for _fd, _req, trans in writes[1:-2]]
        check(got_writes == expected_chunks,
              "limit %d data writes %r != %r" %
              (limit, got_writes, expected_chunks))
        check(sum(trans for _fd, _req, trans in reads) == got_total,
              "limit %d read total mismatch" % limit)
        padded = sum(expected_chunks)
        body = data[:got_total] + b"\x00" * (padded - got_total)
        oracle = ustar_header("f", size) + body + b"\x00" * 1024
        archives = (d / "out.tar").read_bytes()
        check(archives == oracle,
              "limit %d archive bytes differ from short-read oracle" % limit)
        if limit < 3585:
            check(all(c < 4096 for c in expected_chunks),
                  "limit %d unexpectedly planned a 4096 write" % limit)
            check(not any(trans == 4096 for _fd, _req, trans in writes[1:-2]),
                  "limit %d wrote a full 4096 B block below 3585 B" % limit)
        print("PASS short-read limit %-4d got=%d data_writes=%r" %
              (limit, got_total, expected_chunks))


def test_host_short_write(trace_bin, work):
    print("== host short-write injection: write_full reassembles exact archive ==")
    data = pattern(65536)
    oracle = ustar_single("f", data)
    for cap in (1, 100, 513, 2047):
        d = work / ("sw%d" % next_id())
        d.mkdir()
        f = d / "f"
        f.write_bytes(data)
        f.chmod(0o644)
        reads, writes, _ = run_trace(trace_bin, ["-cf", "out.tar", "f"], d,
                                     wcap=cap)
        check(len(reads) == 16, "cap %d read calls %d" % (cap, len(reads)))
        check(all(trans <= cap for _fd, _req, trans in writes),
              "cap %d write returned more than cap" % cap)
        check(sum(trans for _fd, _req, trans in writes) == len(oracle),
              "cap %d total write bytes mismatch" % cap)
        expected_calls = chunk_calls(512, cap) * 3 + (16 * chunk_calls(4096, cap))
        check(len(writes) == expected_calls,
              "cap %d write call count %d != %d" %
              (cap, len(writes), expected_calls))
        archives = (d / "out.tar").read_bytes()
        check(archives == oracle, "cap %d archive bytes differ" % cap)
        print("PASS short-write cap %-4d write_calls=%d sha256=%s" %
              (cap, len(writes), sha(archives)[:16]))


def test_host_stdout_and_dirs(plain_bin, work):
    print("== host binary stdout + recursive directory create/list/extract ==")
    d = work / ("stdout%d" % next_id())
    d.mkdir()
    data = bytes(range(256)) + b"\x00\n\r\x8d\xff" * 50
    f = d / "f"
    f.write_bytes(data)
    f.chmod(0o644)
    r = run_cmd([plain_bin, "-cf", "-", "f"], d)
    check(r.returncode == 0 and r.stderr == b"",
          "binary stdout rc=%d stderr=%r" % (r.returncode, r.stderr[:200]))
    oracle = ustar_single("f", data)
    check(r.stdout == oracle,
          "binary -f - stdout bytes differ from oracle")
    print("PASS binary -f - stdout sha256=%s" % sha(oracle)[:16])

    t = work / ("tree%d" % next_id())
    (t / "tree" / "a" / "b").mkdir(parents=True)
    (t / "tree" / "empty").mkdir()
    files = {
        "tree/zero": b"",
        "tree/one": b"Z",
        "tree/a/t511": pattern(511),
        "tree/a/t512": pattern(512),
        "tree/a/b/t513": pattern(513),
        "tree/a/b/t4097": pattern(4097),
        "tree/a/b/big8k": pattern(8192),
    }
    for rel, content in files.items():
        p = t / rel
        p.write_bytes(content)
        p.chmod(0o644)
    r = run_cmd([plain_bin, "-cf", "tree.tar", "tree"], t)
    check(r.returncode == 0 and r.stderr == b"",
          "dir create rc=%d stderr=%r" % (r.returncode, r.stderr[:400]))
    archive = (t / "tree.tar").read_bytes()
    entries, trailer_ok = parse_ustar(archive)
    check(trailer_ok, "directory archive lacks canonical two zero trailer blocks")
    names = {name for name, _typ, _data in entries}
    want_names = set(files) | {"tree/", "tree/a/", "tree/a/b/", "tree/empty/"}
    check(names == want_names, "directory member set %r != %r" %
          (sorted(names), sorted(want_names)))
    by_name = {name: (typ, data) for name, typ, data in entries}
    for rel, content in files.items():
        typ, got = by_name[rel]
        check(typ == "0" and got == content, "member %s bytes/type mismatch" % rel)
    for dn in ("tree/", "tree/a/", "tree/a/b/", "tree/empty/"):
        check(by_name[dn][0] == "5", "directory %s not type 5" % dn)
    r = run_cmd([plain_bin, "-tf", "tree.tar"], t)
    check(r.returncode == 0, "dir list rc=%d" % r.returncode)
    check(set(r.stdout.decode("ascii").splitlines()) == want_names,
          "dir -tf names mismatch")
    out = t / "out"
    out.mkdir()
    r = run_cmd([plain_bin, "-xf", "tree.tar", "-C", "out"], t)
    check(r.returncode == 0, "dir extract rc=%d stderr=%r" %
          (r.returncode, r.stderr[:300]))
    for rel, content in files.items():
        got = out / rel
        check(got.is_file() and got.read_bytes() == content,
              "dir extract member %s mismatch" % rel)
    check((out / "tree/empty").is_dir(), "empty dir not extracted")
    print("PASS recursive directory create/list/extract (%d members)" %
          len(entries))


# -------------------------------------------------------------- guest phase

def compile_harness(work):
    exe = work / "cmdsim"
    cmd = ["gcc", "-std=gnu99", "-O2", "-Wall", "-Wextra", "-Werror",
           "-Wno-error=maybe-uninitialized", "-DVR_EMU_6502_STATIC",
           "-I", str(VR), "-o", str(exe), str(HARNESS),
           str(VR / "vrEmu6502.c")]
    r = subprocess.run(cmd, capture_output=True, text=True, timeout=60)
    check(r.returncode == 0, "cmdsim compile failed:\n%s" % r.stderr[-1500:])
    return exe


def parse_io_log(text):
    reads, writes = [], []
    for line in text.splitlines():
        m = IO_RE.match(line)
        if not m:
            continue
        rec = (int(m.group(2)), int(m.group(3)), int(m.group(4)),
               int(m.group(5), 16) if m.group(5) else None)
        (reads if m.group(1) == "read" else writes).append(rec)
    return reads, writes


def run_guest(sim, guest_bin, work, args, files=None, wfiles=None,
              read_chunk=None, write_chunk=None):
    d = work / ("guest%d" % next_id())
    d.mkdir()
    stdin = d / "stdin"
    stdin.write_bytes(b"")
    stdout = d / "stdout"
    stderr = d / "stderr"
    log = d / "io.log"
    cmd = [str(sim), str(guest_bin), str(stdin), str(stdout), str(stderr),
           str(MAX_GUEST_CYCLES), "--log", str(log), "--log-io"]
    for a in ("tar",) + tuple(args):
        cmd += ["--arg", a]
    paths = {}
    for name, data in sorted((files or {}).items()):
        p = d / ("r_" + name)
        p.write_bytes(data)
        cmd += ["--rfile", "%s=%s" % (name, p)]
    for name in sorted(wfiles or ()):
        p = d / ("w_" + name)
        p.write_bytes(b"")
        paths[name] = p
        cmd += ["--wfile", "%s=%s" % (name, p)]
    if read_chunk is not None:
        cmd += ["--read-chunk", "%d:%d" % read_chunk]
    if write_chunk is not None:
        cmd += ["--write-chunk", "%d:%d" % write_chunk]
    r = subprocess.run(cmd, capture_output=True, timeout=120)
    check(b"unimplemented syscall" not in r.stderr,
          "guest %r: unimplemented syscall: %r" % (args, r.stderr[:300]))
    check(r.returncode == 0, "guest %r rc=%d stderr=%r guest_err=%r" %
          (args, r.returncode, r.stderr[:300], stderr.read_bytes()[:300]))
    m = re.search(rb"cmdsim: cycles=(\d+) syscalls=(\d+) status=0 ", r.stderr)
    check(m is not None, "guest %r: missing cmdsim summary: %r" %
          (args, r.stderr[:300]))
    cycles = int(m.group(1))
    syscalls = int(m.group(2))
    check(cycles < MAX_GUEST_CYCLES, "guest %r hit cycle cap" % (args,))
    check(stderr.read_bytes() == b"", "guest %r wrote stderr: %r" %
          (args, stderr.read_bytes()[:300]))
    return {
        "stdout": stdout.read_bytes(),
        "stderr": stderr.read_bytes(),
        "files": {k: p.read_bytes() for k, p in paths.items()},
        "log": log.read_text(encoding="latin1") if log.is_file() else "",
        "cycles": cycles,
        "syscalls": syscalls,
    }


def test_guest(sim, guest_bin, work):
    raw = guest_bin.read_bytes()
    print("== guest cmdsim: %s size=%d sha256=%s ==" %
          (guest_bin, len(raw), sha(raw)))
    for size in PIDX_SIZES:
        data = pattern(size)
        res = run_guest(sim, guest_bin, work, ["-cf", "out.tar", "f"],
                        files={"F": data}, wfiles={"OUT.TAR": None})
        reads, writes = parse_io_log(res["log"])
        exp_reads = expected_reads(size)
        check([(req, trans) for _fd, req, trans, _err in reads] ==
              [(want, want) for want in exp_reads],
              "guest size %d reads %r != %r" % (size, reads, exp_reads))
        chunks = expected_chunks(size)
        check(len(writes) == len(chunks) + 3,
              "guest size %d write count %d %r" % (size, len(writes), writes))
        wfd = writes[0][0]
        check(all(fd == wfd and err is None for fd, _req, _trans, err in writes),
              "guest size %d write fd/error %r" % (size, writes))
        check(writes[0][1:3] == (512, 512),
              "guest size %d header %r" % (size, writes[0]))
        check(writes[-1][1:3] == (512, 512) and
              writes[-2][1:3] == (512, 512),
              "guest size %d trailer %r" % (size, writes[-2:]))
        data_writes = writes[1:-2]
        check([(req, trans) for _fd, req, trans, _err in data_writes] ==
              [(c, c) for c in chunks],
              "guest size %d data writes %r != %r" %
              (size, data_writes, chunks))
        oracle = ustar_single("f", data, mode=GUEST_MODE)
        got = res["files"]["OUT.TAR"]
        check(got == oracle, "guest size %d archive bytes differ" % size)
        check(sha(got) == sha(oracle), "guest size %d SHA mismatch" % size)
        if size == 65536:
            check(len(reads) == 16 and len(data_writes) == 16,
                  "guest 64 KiB create must use 16 x 4096 B data reads/writes")
            check(len(reads) * 8 == 128 and len(data_writes) * 8 == 128,
                  "guest 64 KiB create is 8x fewer data syscalls")
            check(res["syscalls"] < 60,
                  "guest 64 KiB create total syscalls %d" % res["syscalls"])
            print("PASS guest 64 KiB: reads=%d data_writes=%d syscalls=%d "
                  "cycles=%d sha256=%s" %
                  (len(reads), len(data_writes), res["syscalls"],
                   res["cycles"], sha(got)[:16]))
        else:
            print("PASS guest size %-5d sha256=%s data_writes=%r" %
                  (size, sha(oracle)[:16], chunks))

    # Guest binary stdout `-cf -`.
    data = pattern(513)
    oracle = ustar_single("f", data, mode=GUEST_MODE)
    res = run_guest(sim, guest_bin, work, ["-cf", "-", "f"],
                    files={"F": data})
    check(res["stdout"] == oracle, "guest -cf - stdout differs from oracle")
    print("PASS guest binary -f - stdout sha256=%s" % sha(oracle)[:16])

    # Guest extraction round-trip of the 64 KiB archive.
    big = pattern(65536)
    archive = ustar_single("f", big, mode=GUEST_MODE)
    res = run_guest(sim, guest_bin, work, ["-xf", "archive"],
                    files={"ARCHIVE": archive}, wfiles={"F": None})
    reads, writes = parse_io_log(res["log"])
    check(res["files"]["F"] == big, "guest extraction bytes differ")
    data_reads = [(fd, req, trans, err) for fd, req, trans, err in reads
                  if req == CHUNK]
    check(len(data_reads) == 16 and
          all(trans == CHUNK and err is None for _fd, _r, trans, err in data_reads),
          "guest extraction 4 KiB data reads %r" % (data_reads[:4],))
    data_writes = [(fd, req, trans, err) for fd, req, trans, err in writes
                   if req == CHUNK]
    check(len(data_writes) == 16,
          "guest extraction 4 KiB writes %d" % len(data_writes))
    print("PASS guest extraction 64 KiB round-trip sha256=%s" %
          sha(res["files"]["F"])[:16])

    # Guest short transfers (cmdsim read/write caps) preserve exact archive.
    data = pattern(65536)
    oracle = ustar_single("f", data, mode=GUEST_MODE)
    res = run_guest(sim, guest_bin, work, ["-cf", "out.tar", "f"],
                    files={"F": data}, wfiles={"OUT.TAR": None},
                    read_chunk=(4, 1000), write_chunk=(3, 100))
    reads, writes = parse_io_log(res["log"])
    check(res["files"]["OUT.TAR"] == oracle,
          "guest short-transfer archive bytes differ")
    check(all(trans <= 1000 for _fd, _req, trans, _err in reads),
          "guest read_chunk cap not enforced")
    check(all(trans <= 100 for _fd, _req, trans, _err in writes),
          "guest write_chunk cap not enforced")
    check(any(trans < req for _fd, req, trans, _err in writes),
          "guest write_chunk did not inject a short write")
    print("PASS guest short transfers: reads=%d writes=%d sha256=%s" %
          (len(reads), len(writes), sha(oracle)[:16]))


def select_guest(args):
    if args.bin:
        p = Path(args.bin)
        check(p.is_file(), "--bin not found: %s" % p)
        return p
    if args.bin_dir:
        d = Path(args.bin_dir)
        for name in ("tar", "tar.bin"):
            p = d / name
            if p.is_file():
                return p
        raise AssertionError("no tar/tar.bin in --bin-dir %s" % d)
    return LOCAL_BIN if LOCAL_BIN.is_file() else None


def main(argv=None):
    ap = argparse.ArgumentParser(description="A2-3997 tar create 4 KiB HOST suite")
    ap.add_argument("--bin", help="guest tar binary path")
    ap.add_argument("--bin-dir", help="directory containing tar or tar.bin")
    args = ap.parse_args(argv)
    with tempfile.TemporaryDirectory(prefix="a2-3997-") as tmp:
        work = Path(tmp)
        plain, trace = compile_host(work)
        test_host_create(trace, plain, work)
        test_host_short_read(trace, work)
        test_host_short_write(trace, work)
        test_host_stdout_and_dirs(plain, work)
        guest = select_guest(args)
        if guest is not None:
            sim = compile_harness(work)
            test_guest(sim, guest, work)
        else:
            print("host source assertions complete; local guest tar.bin not "
                  "built, guest cmdsim phase runs when available")
    print("A2-3997 tar-create-4k: PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
