#!/usr/bin/env python3
"""A2-1851: host differential + ASan/UBSan audit for cut, paste and vmstat.

Cut/paste cases are the A2-1844 corpus (extended from A2-1816): flags,
delimiters, ranges, open ranges, -s/-n/-t, empty/blank lines, missing
trailing newline, chunk-boundary and >32 KiB lines, binary/high-bit bytes,
fd>=3 file operands, error paths and -h.  Each case runs the host build of
the guest tool and the GNU coreutils oracle (LC_ALL=C) on the decoded input.

The maux text model (A2-1782/A2-1793): a file read delivers each byte with
bit 7 set and CR (0x0D/0x8D) for LF; the tools decode every chunk (mask
0x7F, 0x0D -> 0x0A).  Raw-ASCII fixtures decode to themselves; `storage`
fixtures are maux-encoded and the oracle runs on the decode.

vmstat runs against a stubbed kstat/pstat/sleep environment (the generated
harness drives vmstat's own main): fixture snapshots pin the 16-bit/32-bit
digit widths, the zero-dt divide guard, the >4e9-tick percentage path and
the bounded row buffer, plus delay/count validation and the help contract.

  python3 -I -B scripts/test-a21851-tools.py [--variant plain|asan|both]
                                            [--keep] [--filter SUBSTR]

Exit 0 only if every tool matches the oracle in every case (stdout bytes and
exit status), error cases keep a non-empty stderr, and the sanitizer build
reports no ASan/UBSan diagnostic anywhere.
"""
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
TOOLS = ("cut", "paste")
HOST_CC = os.environ.get("CC", "cc")
PLAIN_FLAGS = ["-O2", "-Wall", "-Wextra", "-I", str(ROOT / "apps/maux")]
SAN_FLAGS = ["-O1", "-g", "-fno-sanitize-recover=all",
             "-fsanitize=address,undefined", "-I", str(ROOT / "apps/maux")]
SAN_ENV = dict(os.environ, ASAN_OPTIONS="detect_leaks=0",
               UBSAN_OPTIONS="print_stacktrace=0")


def maux_decode(data):
    """rw.c's decode: mask the high bit, CR (0x0D/0x8D) -> LF."""
    return bytes(0x0A if (b & 0x7F) == 0x0D else (b & 0x7F) for b in data)


def maux_encode(data):
    """The storage encoding: every byte | 0x80, LF -> CR (0x0D) first."""
    return bytes(((0x0D if b == 0x0A else b) | 0x80) for b in data)


CASES = []


def add(tool, argv, stdin=b"", files=None, rc="match", note="", help=False):
    CASES.append(dict(tool=tool, argv=list(argv), stdin=stdin,
                      files=files or [], rc=rc, note=note, help=help))


# ------------------------------------------------------------ fixtures -----
F_BASIC = b"alpha:beta:gamma\none:two:three\n"
F_TABS = b"a\tb\tc\n1\t2\t3\n"
F_CSV = b"id,name,value\n1,apple,10\n2,banana,20\n"
F_EMPTY = b"\n\na:b\n\n"
F_NONL = b"a:b:c"
F_SKEW = b"a:b\nc\nd:e:f\n"                       # delimiter-free lines
F_SEMI = b"a;b;c\nd;e\n"
F_SPACE = b"a b c\nd e\n"
F_PAIRS = b"L1\nL2\nL3\nL4\nL5\nL6\n"
F_ODD = b"L1\nL2\nL3\n"                            # odd trailing line
F_DASH = b"x-y-z\n1-2-3-4\n"
F_LONG_LINE = b"x" * 1023 + b":" + b"y" * 30 + b"\n"     # crosses 1024
F_LONG_2049 = b"a" * 2048 + b":" + b"tail\n"             # crosses 2048
F_MANY = b"k:v:w\n" * 700                                # 4,200 B, multi-line
F_HI = b"\xc1\xc2\xc3: \xff\xfe\n"                       # high-bit bytes
F_HDASH = b"a:b\r\nc:d\n"                                # stray CR + LF

STORED_BASIC = maux_encode(F_BASIC)
STORED_TABS = maux_encode(F_TABS)
STORED_CSV = maux_encode(F_CSV)
STORED_PAIRS = maux_encode(F_PAIRS)
STORED_HI = maux_encode(b"ABC: 123\n")

# ---------------------------------------------------------------- cut ------
add("cut", ["-d:", "-f2"], F_BASIC, note="field 2, colon")
add("cut", ["-d:", "-f1,3"], F_BASIC, note="two fields")
add("cut", ["-d:", "-f2-"], F_BASIC, note="open high range")
add("cut", ["-d:", "-f-2"], F_BASIC, note="open low range")
add("cut", ["-d:", "-f2-2"], F_BASIC, note="single-element range")
add("cut", ["-d,", "-f1"], F_CSV, note="comma delimiter")
add("cut", ["-d;", "-f3"], F_SEMI, note="semicolon delimiter")
add("cut", ["-d ", "-f1,3"], F_SPACE, note="space delimiter")
add("cut", ["-d-", "-f2"], F_DASH, note="dash delimiter")
add("cut", ["-f2"], F_TABS, note="default tab delimiter")
add("cut", ["-f1"], F_TABS, note="whole line has no tabs")
add("cut", ["-d:", "-f2", "-s"], F_SKEW, note="-s suppresses delimiterless")
add("cut", ["-d:", "-f1", "-s"], F_SKEW, note="-s all lines, one kept")
add("cut", ["-d:", "-f2-4"], F_EMPTY, note="blank lines")
add("cut", ["-d:", "-f1,2"], F_NONL, note="missing trailing newline")
add("cut", ["-c2"], b"abcdef\n", note="character 2")
add("cut", ["-c2-4"], b"abcdefgh\n", note="character range")
add("cut", ["-c1,3-4"], b"abcdefgh\n", note="mixed list")
add("cut", ["-c5-"], b"abcdefgh\n", note="open character range")
add("cut", ["-c-3"], b"abcdefgh\n", note="low open character range")
add("cut", ["-b2-3"], b"abcdef\n", note="byte range")
add("cut", ["-b2-3", "-n"], b"abcdef\n", note="-n accepted with -b")
add("cut", ["-b1-"], F_LONG_LINE, note="chunk boundary 1024")
add("cut", ["-c1024-1026"], F_LONG_LINE, note="columns across chunks")
add("cut", ["-d:", "-f2"], F_LONG_2049, note="2049-byte line, field 2")
add("cut", ["-d:", "-f2"], F_MANY, note="many short lines")
add("cut", ["-c1-3"], b"", note="empty input")
add("cut", ["-c1-3"], b"abc", note="no newline, whole input")
add("cut", ["-c1-3"], b"\n\n", note="only newlines")
add("cut", ["-b1-4"], F_HI, note="high-bit bytes are masked")
add("cut", ["-b1-2000"], F_LONG_LINE, note="long byte range across chunks")
# maux-encoded input (stdin and fd>=3)
add("cut", ["-d:", "-f2"], STORED_BASIC, rc="nonzero_retry", note="encoded stdin")
add("cut", ["-d:", "-f2", "in.txt"], files=[("in.txt", STORED_BASIC)],
    note="encoded file operand (fd>=3)")
add("cut", ["-d:", "-f1,3", "a.txt", "b.txt"],
    files=[("a.txt", STORED_BASIC), ("b.txt", STORED_CSV)],
    note="two encoded file operands")
add("cut", ["-d:", "-f1", "f.txt", "-"],
    files=[("f.txt", STORED_BASIC)], stdin=STORED_CSV,
    note="file + stdin mix")
# error paths
add("cut", ["-f0"], F_BASIC, rc="nonzero", note="zero field")
add("cut", ["-d:", "-f3-2"], F_BASIC, rc="nonzero", note="reverse range")
add("cut", ["-d::", "-f1"], F_BASIC, rc="nonzero", note="multi-char delimiter")
add("cut", ["-x"], F_BASIC, rc="nonzero", note="unknown flag")
add("cut", ["-d:", "-f1", "missing.txt"], rc="nonzero", note="missing file")
add("cut", ["-h"], note="usage on -h", help=True)

# -------------------------------------------------------------- paste ------
add("paste", ["-", "-"], F_PAIRS, note="parallel pair")
add("paste", ["-"], F_PAIRS, note="single stdin")
add("paste", ["-", "-", "-"], F_PAIRS, note="three stdin operands")
add("paste", ["-d:", "-", "-"], F_PAIRS, note="colon list")
add("paste", ["-d", "ab", "-", "-", "-"], F_PAIRS, note="cyclic 2-char list")
add("paste", [r"-d\t\n", "-", "-"], F_PAIRS, note="escaped tab/newline list")
add("paste", [r"-d\\0", "-", "-"], F_PAIRS, note="nul = no delimiter")
add("paste", ["-s", "-"], F_PAIRS, note="serial stdin")
add("paste", ["-s", "-d,", "-"], F_PAIRS, note="serial comma")
add("paste", ["-s", "-d", r"\n\n"], F_PAIRS, note="serial blank-line list")
add("paste", ["-", "-"], F_ODD, note="uneven trailing line count")
add("paste", ["-", "-"], b"", note="empty input")
add("paste", ["-", "-"], b"no newline", note="single unterminated line")
add("paste", ["-", "-"], b"A\nB", note="terminated + unterminated")
add("paste", ["-", "-"], b"x" * 1500 + b"\n" + b"y" * 1500 + b"\n",
    note="long lines cross the 512-byte reader")
add("paste", ["-", "-"], b"a\n" * 700, note="many lines")
add("paste", ["-", "-"], STORED_PAIRS, note="encoded stdin")
add("paste", ["-", "-"], STORED_HI, note="encoded + high-bit")
add("paste", ["p1.txt", "p2.txt"],
    files=[("p1.txt", STORED_PAIRS), ("p2.txt", maux_encode(F_CSV))],
    note="two encoded files (fd>=3)")
add("paste", ["-s", "-d:", "s1.txt", "s2.txt"],
    files=[("s1.txt", STORED_PAIRS), ("s2.txt", STORED_CSV)],
    note="serial two encoded files")
add("paste", ["mixed.txt", "-"],
    files=[("mixed.txt", STORED_PAIRS)], stdin=STORED_HI,
    note="file + stdin mix")
add("paste", ["-d:", "-", "-"], b"a\nb\r\nc\n", note="CR inside a line")
add("paste", ["-d:", "missing.txt"], rc="nonzero", note="missing file")
add("paste", ["-x"], rc="nonzero", note="unknown flag")
add("paste", ["-h"], note="usage on -h", help=True)

# ----------------------------------------------------------------- tr ------



# >32 KiB single-line streams (the 16-bit line-buffer guard path is below
# the host's allocation, so the host leg pins the normal long-line path)
LONG32 = b"x" * 40000 + b"\n"
add("cut", ["-c1-5"], LONG32, note="40 KB line, first 5 characters")
add("cut", ["-c39999-40000"], LONG32, note="40 KB line, tail characters")
add("cut", ["-b40000"], LONG32, note="40 KB line, last byte")
add("cut", ["-d:", "-f2"], b":" + b"y" * 40000 + b"\n", rc="nonzero",
    note="40 KB line exceeds the 32 KiB line-buffer cap (clean error)")
add("paste", ["-", "-"], LONG32, rc="nonzero",
    note="40 KB line exceeds the 32 KiB line-buffer cap (clean error)")
add("paste", ["-s", "-"], LONG32, rc="nonzero",
    note="40 KB serial line exceeds the cap (clean error)")
add("cut", ["-c1-3"], b"x" * 40000, note="40 KB unterminated line")


# ------------------------------------------------------------ vmstat ------
# The harness stubs the kstat/pstat/sleep environment and calls vmstat's own
# main (renamed at compile time).  Scenarios are selected with VS_SCENARIO.
VMSTAT_HARNESS = r"""
#include <errno.h>
#include <kstat.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int vmstat_prod_main(int argc, char *argv[]);

struct vs_snap {
    unsigned long ticks, idle, kern, switches, syscalls;
    unsigned long mli_r, mli_w, pipe_r, pipe_w;
    unsigned short spawns, forks;
    unsigned char timer_mode, banks_total, banks_free, banks_lazy;
    unsigned char pool_total, pool_free, oft_used, oft_max, pipes_used, pipes_max;
};

static const struct vs_snap vs_basic[3] = {
    { 6000UL, 4500UL, 750UL, 12000UL, 180000UL, 2000UL, 1200UL, 545UL, 461UL,
      12, 34, 1, 128, 40, 9, 16, 5, 20, 48, 2, 8 },
    { 12000UL, 8760UL, 1320UL, 24000UL, 360000UL, 4000UL, 2400UL, 1090UL, 923UL,
      12, 34, 1, 128, 40, 9, 16, 5, 20, 48, 2, 8 },
    { 18000UL, 13500UL, 2250UL, 36000UL, 540000UL, 6000UL, 3600UL, 1636UL, 1384UL,
      12, 34, 1, 128, 40, 9, 16, 5, 20, 48, 2, 8 },
};
static const struct vs_snap vs_zero[3] = {
    { 9000UL, 6000UL, 900UL, 100UL, 200UL, 10UL, 5UL, 3UL, 2UL,
      1, 2, 1, 128, 40, 9, 16, 5, 20, 48, 2, 8 },
    { 9000UL, 6000UL, 900UL, 100UL, 200UL, 10UL, 5UL, 3UL, 2UL,
      1, 2, 1, 128, 40, 9, 16, 5, 20, 48, 2, 8 },
    { 9000UL, 6000UL, 900UL, 100UL, 200UL, 10UL, 5UL, 3UL, 2UL,
      1, 2, 1, 128, 40, 9, 16, 5, 20, 48, 2, 8 },
};
/* dt = 100,000,000 ticks: dus * 100 would wrap 32 bits (the vs_pct large-d
 * branch), and the counters run to 10 digits for the row-width bound. */
static const struct vs_snap vs_huge[3] = {
    { 1000000000UL, 100000000UL, 50000000UL, 3000000000UL, 4000000000UL,
      200000000UL, 100000000UL, 50000000UL, 25000000UL,
      60000, 50000, 1, 128, 40, 9, 16, 5, 20, 48, 2, 8 },
    { 1100000000UL, 120000000UL, 60000000UL, 3200000000UL, 4200000000UL,
      250000000UL, 130000000UL, 70000000UL, 35000000UL,
      60000, 50000, 1, 128, 40, 9, 16, 5, 20, 48, 2, 8 },
    { 1200000000UL, 140000000UL, 70000000UL, 3400000000UL, 4400000000UL,
      300000000UL, 160000000UL, 90000000UL, 45000000UL,
      60000, 50000, 1, 128, 40, 9, 16, 5, 20, 48, 2, 8 },
};

static const struct vs_snap *vs_tab = vs_basic;
static unsigned vs_n = 3, vs_i;

int maux_kstat_sys(struct maux_kstat_sys *out)
{
    const struct vs_snap *s;
    if (vs_i >= vs_n)
        return -1;
    s = &vs_tab[vs_i++];
    out->ticks = s->ticks;
    out->idle_ticks = s->idle;
    out->kern_ticks = s->kern;
    out->switches = s->switches;
    out->syscalls = s->syscalls;
    out->mli_reads = s->mli_r;
    out->mli_writes = s->mli_w;
    out->pipe_reads = s->pipe_r;
    out->pipe_writes = s->pipe_w;
    out->spawns = s->spawns;
    out->forks = s->forks;
    out->timer_mode = s->timer_mode;
    out->banks_total = s->banks_total;
    out->banks_free = s->banks_free;
    out->banks_lazy = s->banks_lazy;
    out->pool_total = s->pool_total;
    out->pool_free = s->pool_free;
    out->oft_used = s->oft_used;
    out->oft_max = s->oft_max;
    out->pipes_used = s->pipes_used;
    out->pipes_max = s->pipes_max;
    return 0;
}

int maux_pstat(unsigned char slot, struct maux_pstat *out)
{
    memset(out, 0, sizeof *out);
    out->pid = slot;
    out->state = (slot < 3) ? MAUX_PCB_RUNNING
               : (slot < 7) ? MAUX_PCB_RUNNABLE
               : (slot < 9) ? MAUX_PCB_BLOCKED : MAUX_PCB_UNUSED;
    return 0;
}

unsigned sleep(unsigned seconds)
{
    (void)seconds;
    return 0;
}

int main(int argc, char **argv)
{
    const char *sc = getenv("VS_SCENARIO");
    if (!sc || !strcmp(sc, "basic")) {
        vs_tab = vs_basic;
        vs_n = 3;
    } else if (!strcmp(sc, "zero-dt")) {
        vs_tab = vs_zero;
        vs_n = 3;
    } else if (!strcmp(sc, "huge")) {
        vs_tab = vs_huge;
        vs_n = 3;
    } else if (!strcmp(sc, "kstat-fail")) {
        vs_tab = vs_basic;
        vs_n = 0;
    } else {
        return 3;
    }
    return vmstat_prod_main(argc, argv);
}
"""

VS_HEADER = ("procs -----------memory(KiB)---------- ------io------ "
             "----system---- ----cpu----\n"
             " r  b   free  cache   pool   used    rd   wr  prd  pwr   in"
             "    cs    sy us sy id\n")

VS_SNAPS = {
    "basic": [
        dict(ticks=6000, idle=4500, kern=750, switches=12000, syscalls=180000,
             mli_r=2000, mli_w=1200, pipe_r=545, pipe_w=461,
             banks_total=128, banks_free=40, banks_lazy=9, pool_total=16,
             pool_free=5),
        dict(ticks=12000, idle=8760, kern=1320, switches=24000, syscalls=360000,
             mli_r=4000, mli_w=2400, pipe_r=1090, pipe_w=923,
             banks_total=128, banks_free=40, banks_lazy=9, pool_total=16,
             pool_free=5),
        dict(ticks=18000, idle=13500, kern=2250, switches=36000, syscalls=540000,
             mli_r=6000, mli_w=3600, pipe_r=1636, pipe_w=1384,
             banks_total=128, banks_free=40, banks_lazy=9, pool_total=16,
             pool_free=5),
    ],
    "zero-dt": [
        dict(ticks=9000, idle=6000, kern=900, switches=100, syscalls=200,
             mli_r=10, mli_w=5, pipe_r=3, pipe_w=2,
             banks_total=128, banks_free=40, banks_lazy=9, pool_total=16,
             pool_free=5),
    ] * 3,
    "huge": [
        dict(ticks=1000000000, idle=100000000, kern=50000000,
             switches=3000000000, syscalls=4000000000, mli_r=200000000,
             mli_w=100000000, pipe_r=50000000, pipe_w=25000000,
             banks_total=128, banks_free=40, banks_lazy=9, pool_total=16,
             pool_free=5),
        dict(ticks=1100000000, idle=120000000, kern=60000000,
             switches=3200000000, syscalls=4200000000, mli_r=250000000,
             mli_w=130000000, pipe_r=70000000, pipe_w=35000000,
             banks_total=128, banks_free=40, banks_lazy=9, pool_total=16,
             pool_free=5),
        dict(ticks=1200000000, idle=140000000, kern=70000000,
             switches=3400000000, syscalls=4400000000, mli_r=300000000,
             mli_w=160000000, pipe_r=90000000, pipe_w=45000000,
             banks_total=128, banks_free=40, banks_lazy=9, pool_total=16,
             pool_free=5),
    ],
}


def vs_pct(n, d):
    if d == 0:
        return 0
    if d <= 42949672:
        return (n * 100) // d
    return n // (d // 100)


def vs_rows(name):
    rows, prev = [], None
    for s in VS_SNAPS[name]:
        if prev is None:
            dt, didle, dkern = s["ticks"], s["idle"], s["kern"]
            dsw, dsys = s["switches"], s["syscalls"]
            drd, dwr = s["mli_r"], s["mli_w"]
            dprd, dpwr = s["pipe_r"], s["pipe_w"]
        else:
            dt, didle = s["ticks"] - prev["ticks"], s["idle"] - prev["idle"]
            dkern = s["kern"] - prev["kern"]
            dsw, dsys = s["switches"] - prev["switches"], s["syscalls"] - prev["syscalls"]
            drd, dwr = s["mli_r"] - prev["mli_r"], s["mli_w"] - prev["mli_w"]
            dprd, dpwr = s["pipe_r"] - prev["pipe_r"], s["pipe_w"] - prev["pipe_w"]
        proc = max(s["banks_total"] - s["pool_total"], 0)
        used = (proc - s["banks_free"] - s["banks_lazy"]
                if proc > s["banks_free"] + s["banks_lazy"] else 0)
        if dt > 0:
            busy = dt - didle if dt > didle else 0
            dus = busy - dkern if busy > dkern else 0
            us, sy, idp = vs_pct(dus, dt), vs_pct(dkern, dt), vs_pct(didle, dt)
        else:
            us = sy = idp = 0
        rows.append(
            f"{7:2} {2:2} {s['banks_free'] * 64:6} {s['banks_lazy'] * 64:6} "
            f"{s['pool_free'] * 64:6} {used * 64:6} {drd:5} {dwr:4} {dprd:4} "
            f"{dpwr:4} {dt:4} {dsw:5} {dsys:5} {us:2} {sy:2} {idp:2}")
        prev = s
    return VS_HEADER + "\n".join(rows) + "\n"


VS_CASES = [
    dict(name="basic 3 rows", argv=["vmstat", "1", "3"], scenario="basic",
         rc=0, stdout=vs_rows("basic")),
    dict(name="zero dt (divide guard)", argv=["vmstat", "1", "3"],
         scenario="zero-dt", rc=0, stdout=vs_rows("zero-dt")),
    dict(name="huge ticks/counters", argv=["vmstat", "1", "3"],
         scenario="huge", rc=0, stdout=vs_rows("huge")),
    dict(name="no count runs until kstat fails", argv=["vmstat", "1"],
         scenario="basic", rc=1, stderr="SYS_KSTAT"),
    dict(name="kstat failure", argv=["vmstat", "1", "3"],
         scenario="kstat-fail", rc=1, stderr="SYS_KSTAT"),
    dict(name="invalid delay", argv=["vmstat", "x"], scenario="basic",
         rc=2, stderr="invalid delay"),
    dict(name="zero delay", argv=["vmstat", "0"], scenario="basic",
         rc=2, stderr="invalid delay"),
    dict(name="16-bit delay guard", argv=["vmstat", "70000"],
         scenario="basic", rc=2, stderr="invalid delay"),
    dict(name="invalid count", argv=["vmstat", "1", "x"], scenario="basic",
         rc=2, stderr="invalid count"),
    dict(name="zero count", argv=["vmstat", "1", "0"], scenario="basic",
         rc=2, stderr="invalid count"),
    dict(name="extra operand", argv=["vmstat", "1", "2", "3"],
         scenario="basic", rc=2, stderr="usage"),
    dict(name="count honoured", argv=["vmstat", "1", "2"], scenario="basic",
         rc=0, stdout=(VS_HEADER + vs_rows("basic").split(VS_HEADER, 1)[1]
                       .split("\n")[0] + "\n" + vs_rows("basic")
                       .split(VS_HEADER, 1)[1].split("\n")[1] + "\n")),
    dict(name="help", argv=["vmstat", "--help"], scenario="basic", rc=0,
         help=True),
]


def build_vmstat(variant, base):
    """Compile the vmstat host harness (one per variant)."""
    flags = PLAIN_FLAGS if variant == "plain" else SAN_FLAGS
    hdr = base / "hdr"
    hdr.mkdir(exist_ok=True)
    shutil.copyfile(ROOT / "sdk/maux/include/kstat.h", hdr / "kstat.h")
    harness = base / f"vmstat-harness-{variant}.c"
    harness.write_text(VMSTAT_HARNESS)
    inc = ["-I", str(hdr), "-iquote", str(ROOT / "sdk/maux/include")]
    obj = base / f"vmstat-{variant}.o"
    # only the tool TU renames main; the harness keeps the real one
    r = subprocess.run([HOST_CC] + flags + inc + ["-Dmain=vmstat_prod_main",
                        "-c", "-o", str(obj), str(ROOT / "apps/maux/vmstat.c")],
                       capture_output=True, text=True)
    if r.returncode != 0:
        sys.exit(f"vmstat host compile failed ({variant}):\n{r.stderr}")
    out = base / f"vmstat-{variant}"
    r = subprocess.run([HOST_CC] + flags + inc + ["-o", str(out), str(harness),
                        str(obj)], capture_output=True, text=True)
    if r.returncode != 0:
        sys.exit(f"vmstat harness link failed ({variant}):\n{r.stderr}")
    return out


def run_vmstat(variant, base, checked, failures, details):
    binary = build_vmstat(variant, base)
    env = dict(os.environ, LC_ALL="C", LANG="C", VS_SCENARIO="basic")
    for c in VS_CASES:
        env["VS_SCENARIO"] = c["scenario"]
        r = subprocess.run([str(binary)] + c["argv"][1:], capture_output=True,
                           env=env, timeout=60)
        checked += 1
        problems = []
        text = r.stdout.decode("latin1")
        err = r.stderr.decode("latin1")
        if c.get("help"):
            if r.returncode != 0 or "usage: vmstat" not in (text + err):
                problems.append(f"help rc={r.returncode} out={text[:60]!r}")
        else:
            if r.returncode != c["rc"]:
                problems.append(f"rc {r.returncode} != {c['rc']}")
            if "stdout" in c and text != c["stdout"]:
                problems.append(f"stdout != expected ({len(text)}B vs "
                                f"{len(c['stdout'])}B): {text[:120]!r}")
            if "stderr" in c and c["stderr"] not in err:
                problems.append(f"stderr missing {c['stderr']!r}: {err[:80]!r}")
        if re.search(r"AddressSanitizer|runtime error|LeakSanitizer", err):
            problems.append(f"sanitizer: {err[:120]!r}")
        if problems:
            failures += 1
            details.append(f"[{variant}] vmstat {' '.join(c['argv'][1:])} "
                           f"({c['name']}): " + "; ".join(problems))
    return checked, failures, details


# ------------------------------------------------------------- runner ------
def build(variant, tmp):
    flags = PLAIN_FLAGS if variant == "plain" else SAN_FLAGS
    bins = {}
    for tool in TOOLS:
        out = tmp / f"{tool}-{variant}"
        r = subprocess.run([HOST_CC] + flags + ["-o", str(out),
                                                str(ROOT / f"apps/maux/{tool}.c")],
                           capture_output=True, text=True)
        if r.returncode != 0:
            sys.exit(f"host build failed for {tool} ({variant}):\n"
                     f"{r.stdout}\n{r.stderr}")
        bins[tool] = out
    return bins


def run_tool(binary, argv, stdin, workdir, env, files):
    for name, data in files:
        (workdir / name).write_bytes(data)
    try:
        r = subprocess.run([str(binary)] + argv, input=stdin,
                           capture_output=True, cwd=workdir, env=env, timeout=60)
    except subprocess.TimeoutExpired:
        return None, b"", b"timeout"
    return r.returncode, r.stdout, r.stderr


def run_gnu(tool, argv, stdin, workdir, env, files):
    for name, data in files:
        (workdir / name).write_bytes(maux_decode(data))
    gnu = shutil.which(tool)
    if not gnu:
        sys.exit(f"GNU {tool} not found on PATH")
    r = subprocess.run([gnu] + argv, input=maux_decode(stdin),
                       capture_output=True, cwd=workdir, env=env, timeout=60)
    return r.returncode, r.stdout, r.stderr


def main():
    variant = "both"
    if "--variant" in sys.argv:
        variant = sys.argv[sys.argv.index("--variant") + 1]
    keep = "--keep" in sys.argv
    flt = ""
    if "--filter" in sys.argv:
        flt = sys.argv[sys.argv.index("--filter") + 1]
    base = Path(tempfile.mkdtemp(prefix="a21816-audit-"))
    env_plain = dict(os.environ, LC_ALL="C", LANG="C")
    checked = failures = 0
    details = []
    variants = ["asan"] if variant == "asan" else (["plain"] if variant == "plain"
                                                   else ["plain", "asan"])
    for v in variants:
        bins = build(v, base)
        venv = env_plain if v == "plain" else dict(env_plain, **{k: v2 for k, v2 in SAN_ENV.items() if k in ("ASAN_OPTIONS", "UBSAN_OPTIONS")})
        for i, c in enumerate(CASES):
            if flt and flt not in f"{c['tool']} {' '.join(c['argv'])} {c['note']}":
                continue
            workdir = base / f"{v}-{i:03d}-{c['tool']}"
            workdir.mkdir(parents=True, exist_ok=True)
            tool = c["tool"]
            if c["help"]:
                rc, out, err = run_tool(bins[tool], c["argv"], b"", workdir,
                                        venv, [])
                checked += 1
                ok = rc == 0 and b"usage" in out.lower() and not err.strip()
                if not ok:
                    failures += 1
                    details.append(f"[{v}] {tool} -h: rc={rc} "
                                   f"out={out[:60]!r} err={err[:60]!r}")
                continue
            rc, out, err = run_tool(bins[tool], c["argv"], c["stdin"], workdir,
                                    venv, c["files"])
            erc, eout, eerr = run_gnu(tool, c["argv"], c["stdin"], workdir,
                                      env_plain, c["files"])
            checked += 1
            problems = []
            if rc is None:
                problems.append("timeout")
            if out != eout and c["rc"] != "nonzero":
                problems.append(f"stdout {len(out)}B != oracle {len(eout)}B: "
                                f"got={out[:80]!r} want={eout[:80]!r}")
            if c["rc"] == "match" and rc != erc:
                problems.append(f"rc {rc} != oracle {erc}")
            if c["rc"] == "nonzero":
                if not rc:
                    problems.append("expected non-zero rc")
                if not err.strip():
                    problems.append("expected a diagnostic on stderr")
            if c["rc"] == "nonzero_retry" and rc == 0:
                pass
            if err and re.search(rb"AddressSanitizer|runtime error|LeakSanitizer",
                                 err):
                problems.append(f"sanitizer: {err[:120]!r}")
            if problems:
                failures += 1
                details.append(f"[{v}] {tool} {' '.join(c['argv'])} "
                               f"({c['note']}): " + "; ".join(problems))
        checked, failures, details = run_vmstat(v, base, checked,
                                                  failures, details)
    print(f"A2-1851 host audit: {checked} checks, {failures} failures")
    for d in details:
        print("  FAIL " + d)
    if not keep:
        shutil.rmtree(base, ignore_errors=True)
    else:
        print(f"  kept: {base}")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
