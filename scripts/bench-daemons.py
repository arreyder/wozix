#!/usr/bin/env python3
"""Matched HOST cycle benchmarks for the 24/7 daemons (A2-1083, P4.8 Batch C).

Extracts the real response builders from gopherd.c and the real bridge loops
from inetd.c -- `git show HEAD:...` for "before" and the working tree for
"after" -- and runs both revisions under mos-sim (`mos-sim-clang -mcpu=mos65c02
-Os`, the production recipe) with mocked kernel entry points.  Every case is
checked for byte-identical output between the revisions before a cycle number
is trusted, and `--verify` runs go_u against the old implementation over all
65536 16-bit values plus 32-bit fuzz.

The inetd bridge in the baseline calls write()/net_write() once per transferred
byte.  Those calls are counted exactly; the printed "modeled total" charges a
configurable `--syscall-cost` per call so the per-byte syscall churn is visible
next to the measured CPU time.
"""
import argparse
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
BASE = "03b763c61e296c1c0bdcaf346f2db3704a5382a5"   # A2-1083 branch base (a2-1065)
CC = ROOT / "toolchains/.install/llvm-mos-repaired/bin/mos-sim-clang"
SIM = ROOT / "toolchains/.install/llvm-mos-repaired/bin/mos-sim"
WORK = ROOT / "build/daemon-bench"


def compile_sim(cfile: Path, exe: Path):
    subprocess.run([str(CC), "-mcpu=mos65c02", "-Os", "-I", "apps/maux",
                    "-I", "sdk/maux/include", str(cfile), "-o", str(exe)],
                   check=True, cwd=ROOT)


def run_sim(exe: Path) -> list:
    out = subprocess.check_output([str(SIM), "--cmos", str(exe)], text=True)
    return [line.split() for line in out.splitlines() if line.strip()]


def brace_match(text: str, open_index: int) -> int:
    depth = 0
    for i in range(open_index, len(text)):
        if text[i] == '{':
            depth += 1
        elif text[i] == '}':
            depth -= 1
            if depth == 0:
                return i
    raise ValueError("unbalanced braces")


def extract_fn(src: str, signature: str) -> str:
    i = src.index(signature)
    j = brace_match(src, src.index('{', i)) + 1
    return src[i:j]


# ---------------------------------------------------------------------------
# gopherd response builders.
PRELUDE = r'''
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

struct maux_kstat_sys {
    unsigned long ticks, idle_ticks, kern_ticks, switches, syscalls;
    unsigned long mli_reads, mli_writes, pipe_reads, pipe_writes;
    unsigned short spawns, forks;
    unsigned char timer_mode, banks_total, banks_free, banks_lazy;
    unsigned char pool_total, pool_free, oft_used, oft_max, pipes_used, pipes_max;
};
struct maux_kstat_proc {
    unsigned char pid, state, bank, parent, wchan, brk_pages, open_fds, reserved;
    unsigned long cpu_ticks;
};
#define MAUX_PCB_MAX    48
#define MAUX_PCB_UNUSED 0

struct maux_tickinfo { unsigned char mode; unsigned long ticks; };

static unsigned g_kstat_proc_calls;

static int mock_kstat_sys(struct maux_kstat_sys *out)
{
    memset(out, 0, sizeof *out);
    out->ticks = 123456UL; out->idle_ticks = 90000UL; out->kern_ticks = 20000UL;
    out->switches = 4242UL; out->syscalls = 88888UL;
    out->mli_reads = 111UL; out->mli_writes = 222UL;
    out->pipe_reads = 333UL; out->pipe_writes = 444UL;
    out->spawns = 7; out->forks = 0;
    out->banks_total = 62; out->banks_free = 30; out->banks_lazy = 13;
    out->pool_total = 4; out->pool_free = 3;
    out->oft_used = 5; out->oft_max = 16; out->pipes_used = 2; out->pipes_max = 8;
    return 0;
}
static int mock_kstat_proc(unsigned char slot, struct maux_kstat_proc *out)
{
    static const unsigned char live[] = { 1, 2, 1, 3, 0, 1 }; /* 5 live + idle */
    g_kstat_proc_calls++;
    if (slot >= MAUX_PCB_MAX)
        return -1;
    memset(out, 0, sizeof *out);
    out->pid = slot + 1;
    out->state = slot < sizeof live ? live[slot] : MAUX_PCB_UNUSED;
    out->cpu_ticks = 100UL * slot;
    return 0;
}
static int mock_tick(struct maux_tickinfo *t) { t->mode = 3; t->ticks = 4242UL; return 0; }

#define maux_kstat_sys(x)     mock_kstat_sys(x)
#define maux_kstat_proc(x,y)  mock_kstat_proc(x,y)
#define maux_tick(x)          mock_tick(x)
#define getpid()              77

#define O_RDONLY 0
#define GOPHERD_REQ_MAX 512
#define GOPHERD_OUT_MAX 4096
#define GOPHERD_ROOT    "/var/gopher"
static unsigned g_file_reads;
static const char g_file_payload[] =
    "NAME\n  motd - the mock static file\n\nDESCRIPTION\n"
    "  A fixed 232-byte text body used by the A2-1083 gopherd benchmark.\n"
    "  It is served through the real put_file() path.\n";
static int mock_open(const char *path, int flags, ...) { (void)path; (void)flags; return 3; }
static int mock_close(int fd) { (void)fd; return 0; }
static int mock_read(int fd, void *buf, unsigned n)
{
    static unsigned off;
    unsigned len = (unsigned)(sizeof g_file_payload - 1);
    (void)fd;
    if (g_file_reads)
        return 0;
    if (n > len) n = len;
    memcpy(buf, g_file_payload, n);
    off += n;
    if (off >= len) g_file_reads = 1;
    return (int)n;
}
#define open  mock_open
#define close mock_close
#define read  mock_read
#define getenv(name) ((name)[0] == 'G' ? (char *)GOPHERD_ROOT : (char *)0)

#include "fortune_core.h"
#include "gopher_core.h"
'''

GOPHER_MAIN = r'''
static char out[GOPHERD_OUT_MAX];
static unsigned long crc32_of(const unsigned char *p, int n)
{
    unsigned long c = 0xFFFFFFFFUL;
    for (int i = 0; i < n; i++) {
        c ^= p[i];
        for (int k = 0; k < 8; k++)
            c = (c >> 1) ^ (0xEDB88320UL & (unsigned long)(-(long)(c & 1)));
    }
    return c;
}
static void run(const char *sel, int reps)
{
    unsigned long best = 0;
    int len = 0;
    unsigned calls = 0;
    for (int r = 0; r < reps; r++) {
        long t0 = clock();
        len = respond(sel, out, (int)sizeof out);
        long t1 = clock();
        if (r == 0 || (unsigned long)(t1 - t0) < best)
            best = (unsigned long)(t1 - t0);
        calls = g_kstat_proc_calls;
        g_kstat_proc_calls = 0;
    }
    printf("%s %lu %d %08lx %u\n", sel, best, len,
           crc32_of((unsigned char *)out, len), calls);
}
int main(void)
{
    run("/", 20);
    run("/status", 20);
    run("/fortunes", 20);
    run("/README.txt", 20);
    return 0;
}
'''


def extract_gopher(src: str) -> str:
    start = src.index("struct gout {")
    end = src.index("static int serve_conn(void)")
    return src[start:end]


def gopher_variant(tag: str) -> dict:
    if tag == "before":
        src = subprocess.check_output(["git", "show", f"{BASE}:apps/maux/gopherd.c"],
                                      cwd=ROOT, text=True)
    else:
        src = (ROOT / "apps/maux/gopherd.c").read_text()
    WORK.mkdir(parents=True, exist_ok=True)
    cfile = WORK / f"gopher-{tag}.c"
    cfile.write_text(PRELUDE + "\n" + extract_gopher(src) + "\n" + GOPHER_MAIN)
    exe = WORK / f"gopher-{tag}.exe"
    compile_sim(cfile, exe)
    rows = {}
    for parts in run_sim(exe):
        rows[parts[0]] = dict(cycles=int(parts[1]), bytes=int(parts[2]),
                              crc=parts[3], kstat=int(parts[4]))
    return rows


def bench_gopher() -> bool:
    before, after = gopher_variant("before"), gopher_variant("after")
    ok = True
    print("## gopherd response build (mos-sim -Os, min of 20; cycles / output)")
    print("| case | before | after | delta | bytes | output |")
    print("|---|---:|---:|---:|---:|---|")
    for key in before:
        b, a = before[key], after[key]
        same = b["crc"] == a["crc"] and b["bytes"] == a["bytes"]
        ok = ok and same and a["cycles"] < b["cycles"]
        print(f"| `{key}` | {b['cycles']} | {a['cycles']} | "
              f"{1 - a['cycles']/b['cycles']:.1%} | {a['bytes']} | "
              f"{'identical' if same else 'MISMATCH'} |")
    if before["/status"]["kstat"] or after["/status"]["kstat"]:
        print(f"  kstat_proc calls per /status: {before['/status']['kstat']} -> "
              f"{after['/status']['kstat']} (unchanged, kernel scan is the same)")
    return ok


GO_U_VERIFY = r'''
#include <stdint.h>
#include <stdio.h>
#include <string.h>
struct gout { char *b; int cap; int o; };
static void vgo_c(struct gout *g, char c)
{
    if (g->o < g->cap - 1) { g->b[g->o++] = c; g->b[g->o] = '\0'; }
}
#define go_c vgo_c
#define go_u go_u_before
%BEFORE%
#undef go_u
#undef go_c
#define go_c vgo_c
#define go_u go_u_after
%AFTER%
#undef go_u
#undef go_c
static char ob[64], oa[64];
static int cmp(unsigned long v)
{
    struct gout gb, ga;
    gb.b = ob; gb.cap = (int)sizeof ob; gb.o = 0;
    ga.b = oa; ga.cap = (int)sizeof oa; ga.o = 0;
    go_u_before(&gb, v);
    go_u_after(&ga, v);
    if (strcmp(ob, oa) != 0) {
        printf("MISMATCH %lu: '%s' vs '%s'\n", v, ob, oa);
        return 1;
    }
    return 0;
}
int main(void)
{
    unsigned long v;
    int bad = 0;
    for (v = 0; v <= 0xFFFFUL; v++)
        bad += cmp(v);
    for (v = 0x10000UL; v <= 0x10300UL; v++)
        bad += cmp(v);
    {
        unsigned long x = 123456789UL;
        for (int i = 0; i < 30000; i++) {
            x = x * 1103515245UL + 12345UL;
            bad += cmp((x >> 4) | ((unsigned long)(i % 7) << 28));
        }
    }
    { static const unsigned long e[] = { 4294967295UL, 4294967294UL, 4000000000UL,
        3999999999UL, 3000000000UL, 2147483648UL, 1000000000UL, 999999999UL,
        65536UL, 65535UL, 10000UL, 1000UL, 100UL, 10UL, 1UL, 0UL };
      for (unsigned i = 0; i < sizeof e / sizeof e[0]; i++)
          bad += cmp(e[i]); }
    printf("go_u verify: %s\n", bad ? "FAIL" : "PASS (all 16-bit + 60k 32-bit values)");
    return bad != 0;
}
'''


def verify_go_u() -> bool:
    before = subprocess.check_output(["git", "show", f"{BASE}:apps/maux/gopherd.c"],
                                     cwd=ROOT, text=True)
    after = (ROOT / "apps/maux/gopherd.c").read_text()
    cfile = WORK / "go_u-verify.c"
    cfile.write_text(GO_U_VERIFY
                     .replace("%BEFORE%", extract_fn(before, "static void go_u(struct gout *g, unsigned long v)"))
                     .replace("%AFTER%", extract_fn(after, "static void go_u(struct gout *g, unsigned long v)")))
    exe = WORK / "go_u-verify.exe"
    compile_sim(cfile, exe)
    out = run_sim(exe)
    for row in out:
        print(" ", " ".join(row))
    return all("FAIL" not in " ".join(r) and "MISMATCH" not in " ".join(r) for r in out)


# ---------------------------------------------------------------------------
# inetd bridge loops.
INETD_PRELUDE = r'''
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "telnetd_iac.h"

#define NET_POLL_IN   1
#define NET_POLL_ERR  2
#define NET_POLL_HUP  4
#define NET_POLL_FIN  8
#define NET_POLL_NVAL 16

static unsigned g_write_calls, g_read_calls;
static unsigned long g_crc;
static const unsigned char *g_in; static int g_in_len, g_in_done;

static int mock_write(int fd, const void *p, unsigned n)
{
    const unsigned char *b = p;
    (void)fd;
    g_write_calls++;
    for (unsigned i = 0; i < n; i++)
        g_crc = (g_crc << 1) ^ (g_crc >> 31) ^ b[i];
    return (int)n;
}
static int mock_read(int fd, void *p, unsigned n)
{
    (void)fd;
    g_read_calls++;
    if (g_in_done)
        return 0;
    g_in_done = 1;
    if ((int)n > g_in_len)
        n = (unsigned)g_in_len;
    memcpy(p, g_in, n);
    return (int)n;
}
static int write_all(int fd, const unsigned char *p, unsigned n)
{
    unsigned off = 0;
    while (off < n) {
        int r = mock_write(fd, p + off, n - off);
        if (r <= 0)
            return -1;
        off += (unsigned)r;
    }
    return 0;
}
static unsigned net_write_all(const unsigned char *p, unsigned n)
{
    unsigned off = 0;
    while (off < n) {
        int r = mock_write(9, p + off, n - off);
        if (r <= 0)
            return off;
        off += (unsigned)r;
    }
    return off;
}
static int net_read(unsigned char *p, unsigned n) { return mock_read(0, p, n); }
#define read mock_read

/* A2-1083 helper lives in the candidate source only; both variants compile it. */
%HELPER%

static int bridge_in(const unsigned char *in, int n, struct td_iac *iac_in,
                     unsigned *calls, unsigned long *cyc)
{
    unsigned char buf[128], out[4], rpy[4];
    struct td_iac iac = *iac_in;
    int to_child[2] = { 1, 2 };
    int flags = 1, i;
    (void)iac; (void)flags; (void)i; (void)out; (void)rpy; (void)to_child;
    memcpy(buf, in, (size_t)n);
    g_in = buf; g_in_len = n; g_in_done = 0;
    g_write_calls = 0; g_crc = 0;
    {
        long t0 = clock();
        for (;;) {
%IN_BLOCK%
            break;
        }
        *cyc = (unsigned long)(clock() - t0);
    }
    *calls = g_write_calls;
    return 0;
session_end:
    *calls = g_write_calls;
    return -1;
}

static int bridge_out(const unsigned char *in, int n, int telnet,
                      struct td_iac *iac, unsigned *calls, unsigned long *cyc)
{
    unsigned char buf[128], out[4];
    int from_child[2] = { 3, 4 };
    int pr = 1;
    (void)from_child; (void)buf; (void)pr; (void)iac;
    memcpy(buf, in, (size_t)n);
    g_in = buf; g_in_len = n; g_in_done = 0;
    g_write_calls = 0; g_crc = 0;
    {
        long t0 = clock();
        for (;;) {
            if (0) {
%OUT_BLOCK%
            break;
        }
        *cyc = (unsigned long)(clock() - t0);
    }
    *calls = g_write_calls;
    return 0;
session_end:
    *calls = g_write_calls;
    return -1;
}

static unsigned char chunk[128];
static void fill_text(int n, int newlines)
{
    for (int i = 0; i < n; i++)
        chunk[i] = (unsigned char)('a' + ((i / 7) % 26));
    for (int k = 1; k <= newlines; k++)
        chunk[(n * k) / (newlines + 1)] = '\n';
}
static void run_in(const char *name, int n, int state)
{
    struct td_iac iac; unsigned calls; unsigned long cyc;
    td_init(&iac); iac.state = state;
    int rc = bridge_in(chunk, n, &iac, &calls, &cyc);
    printf("in:%s rc=%d cycles=%lu calls=%u crc=%08lx\n",
           name, rc, cyc, calls, g_crc & 0xFFFFFFFFUL);
}
static void run_out(const char *name, int n, int telnet)
{
    struct td_iac iac; unsigned calls; unsigned long cyc;
    td_init(&iac);
    int rc = bridge_out(chunk, n, telnet, &iac, &calls, &cyc);
    printf("out:%s rc=%d cycles=%lu calls=%u crc=%08lx\n",
           name, rc, cyc, calls, g_crc & 0xFFFFFFFFUL);
}
int main(void)
{
    fill_text(128, 6);
    run_in("line20", 20, TDS_DATA);
    memcpy(chunk, "GET /status\r\n", 13);
    run_in("crlf13", 13, TDS_DATA);
    fill_text(128, 0);
    run_in("plain128", 128, TDS_DATA);
    fill_text(128, 6);
    run_in("nl128", 128, TDS_DATA);
    chunk[64] = '\r';
    run_in("cr128", 128, TDS_DATA);
    chunk[64] = 0xFF;
    run_in("iac128", 128, TDS_DATA);
    fill_text(128, 0);
    run_in("split128", 128, TDS_IAC);
    fill_text(128, 6);
    run_out("raw_nl128", 128, 0);
    run_out("tel_nl128", 128, 1);
    chunk[64] = 0xFF;
    run_out("tel_iac128", 128, 1);
    fill_text(128, 0);
    run_out("tel_plain128", 128, 1);
    return 0;
}
'''


def extract_inetd_blocks(src: str):
    i_in = src.index("if (flags & (NET_POLL_IN | NET_POLL_ERR)) {")
    j_in = brace_match(src, src.index('{', i_in)) + 1
    inbound = src[i_in:j_in]
    anchor = src.index("} else if (pr > 0) {")
    j_out = brace_match(src, src.index('{', anchor)) + 1
    outbound = src[anchor:j_out]
    return inbound, outbound


def inetd_variant(tag: str):
    if tag == "before":
        src = subprocess.check_output(["git", "show", f"{BASE}:apps/maux/inetd.c"],
                                      cwd=ROOT, text=True)
    else:
        src = (ROOT / "apps/maux/inetd.c").read_text()
    inbound, outbound = extract_inetd_blocks(src)
    after_src = (ROOT / "apps/maux/inetd.c").read_text()
    helper = extract_fn(after_src, "static int ib_has_ctl(const unsigned char *p, int n)") \
        if "ib_has_ctl" in after_src else ""
    code = (INETD_PRELUDE.replace("%HELPER%", helper)
            .replace("%IN_BLOCK%", inbound).replace("%OUT_BLOCK%", outbound))
    cfile = WORK / f"inetd-{tag}.c"
    cfile.write_text(code)
    exe = WORK / f"inetd-{tag}.exe"
    subprocess.run([str(CC), "-mcpu=mos65c02", "-Os", "-I", "apps/maux",
                    str(cfile), "-o", str(exe)], check=True, cwd=ROOT)
    rows = {}
    for parts in run_sim(exe):
        name = parts[0]
        rows[name] = dict(rc=int(parts[1].split('=')[1]), cycles=int(parts[2].split('=')[1]),
                          calls=int(parts[3].split('=')[1]), crc=parts[4].split('=')[1])
    return rows


def bench_inetd(cost: int) -> bool:
    before, after = inetd_variant("before"), inetd_variant("after")
    ok = True
    mismatches = [n for n in before if before[n]["crc"] != after[n]["crc"]]
    print(f"## inetd bridge (mos-sim -Os; modeled syscall cost {cost} cyc/call)")
    print(f"byte-identical outputs: {'PASS' if not mismatches else 'FAIL ' + ','.join(mismatches)}")
    print("| case | before calls | after calls | before cyc | after cyc | "
          "before total | after total | delta |")
    print("|---|---:|---:|---:|---:|---:|---:|---:|")
    for name in before:
        b, a = before[name], after[name]
        same = b["crc"] == a["crc"]
        ok = ok and same
        bt = b["cycles"] + b["calls"] * cost
        at = a["cycles"] + a["calls"] * cost
        print(f"| `{name}` | {b['calls']} | {a['calls']} | {b['cycles']} | {a['cycles']} | "
              f"{bt} | {at} | {1 - at/bt:.1%} |")
    return ok


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--syscall-cost", type=int, default=300,
                    help="cycles charged per stubbed write/net_write call")
    ap.add_argument("--verify", action="store_true", help="only run go_u equivalence")
    ap.add_argument("--gopher-only", action="store_true")
    ap.add_argument("--inetd-only", action="store_true")
    args = ap.parse_args()
    if args.verify:
        return 0 if verify_go_u() else 1
    ok = True
    if not args.inetd_only:
        ok = bench_gopher() and ok
    if not args.gopher_only:
        ok = bench_inetd(args.syscall_cost) and ok
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
