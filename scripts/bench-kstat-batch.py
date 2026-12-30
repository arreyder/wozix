#!/usr/bin/env python3
"""A2-1103: matched host benchmarks for the batched SYS_KSTAT op-2 scan.

Extracts the real process-scan code from the base commit (9a0f3f3) and the
working tree -- gopherd's put_status(), httpd's snapshot(), and top's scan
block verbatim -- and runs both revisions under mos-sim
(`mos-sim-clang -mcpu=mos65c02 -Os`, the production recipe) with the same
mock kernel entry points over a six-live-slot fixture.  Every case checks
byte-identical output before a cycle number is trusted.

The kernel-side syscall bodies are measured separately in a2emu65 by
scripts/check-direct-kstat-mask.py; --from-gate reruns that gate and parses
`op 1 per call` / `op 2: N cyc`.  The modeled end-to-end total charges the
measured body plus --trap-cost (kernel entry/dispatch/exit, part of neither
body) per syscall:

  before: 48 * (trap + op1)
  after:  1 * (trap + op2) + live * (trap + op1)

usage: bench-kstat-batch.py [--from-gate] [--trap-cost N] [--reps N]
"""
import argparse
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
BASE = "9a0f3f3ab04a3a6f32b8891df1fdfefb25ecc985"     # A2-1103 branch base
CC = ROOT / "toolchains/.install/llvm-mos-repaired/bin/mos-sim-clang"
SIM = ROOT / "toolchains/.install/llvm-mos-repaired/bin/mos-sim"
WORK = ROOT / "build/kstat-bench"
EMU_GATE = ROOT / "scripts/check-direct-kstat-mask.py"
KERNEL = ROOT / "build/direct/maux/build/MAUXPLAY.SYSTEM"
LISTING = ROOT / "build/direct/maux/build/MAUXPLAY.SYSTEM_Output.txt"
TC = ROOT / "toolchains/.install/cc65/bin"

LIVE = 6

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
#define MAUX_PCB_MAX      48
#define MAUX_PCB_UNUSED   0
#define MAUX_PCB_RUNNABLE 1
#define MAUX_PCB_RUNNING  2
#define MAUX_PCB_BLOCKED  3
#define MAUX_PCB_ZOMBIE   4
#define MAUX_PCB_STOPPED  5
#define MAUX_KSTAT_MASK_BYTES 6
struct maux_kstat_mask {
    unsigned char bits[MAUX_KSTAT_MASK_BYTES];
    unsigned char count;
    unsigned char reserved;
};

/* The fixture: six live slots (idle 0, init 1, four processes). */
static struct maux_kstat_proc g_proc[MAUX_PCB_MAX];
static struct maux_kstat_mask g_mask;
static unsigned g_proc_calls, g_mask_calls, g_live;
static void fixture_plant(void)
{
    static const unsigned char slots[]  = { 0, 1, 3, 7, 17, 31 };
    static const unsigned char states[] = { 2, 1, 1, 3, 4, 1 };
    static const unsigned long ticks[]  = { 900, 400, 250, 90, 10, 30 };
    unsigned i;

    memset(g_proc, 0, sizeof g_proc);
    memset(&g_mask, 0, sizeof g_mask);
    g_proc_calls = g_mask_calls = g_live = 0;
    for (i = 0; i < sizeof slots / sizeof slots[0]; i++) {
        g_proc[slots[i]].pid = slots[i];
        g_proc[slots[i]].state = states[i];
        g_proc[slots[i]].cpu_ticks = ticks[i];
        if (states[i] != MAUX_PCB_UNUSED) {
            g_mask.bits[slots[i] >> 3] |= (unsigned char)(1u << (slots[i] & 7));
            g_mask.count++;
            g_live++;
        }
    }
}
static int bench_kstat_sys(struct maux_kstat_sys *out)
{
    memset(out, 0, sizeof *out);
    out->ticks = 123456UL; out->idle_ticks = 90000UL; out->kern_ticks = 20000UL;
    out->switches = 4242UL; out->syscalls = 88888UL;
    out->mli_reads = 111UL; out->mli_writes = 222UL;
    out->pipe_reads = 333UL; out->pipe_writes = 444UL;
    out->banks_total = 62; out->banks_free = 30; out->banks_lazy = 13;
    out->pool_total = 4; out->pool_free = 3;
    out->oft_used = 5; out->oft_max = 16; out->pipes_used = 2; out->pipes_max = 8;
    return 0;
}
static int bench_kstat_proc(unsigned char slot, struct maux_kstat_proc *out)
{
    g_proc_calls++;
    if (slot >= MAUX_PCB_MAX)
        return -1;
    *out = g_proc[slot];
    return 0;
}
static int bench_kstat_mask(struct maux_kstat_mask *out)
{
    g_mask_calls++;
    *out = g_mask;              /* O(1): the kernel body is measured
                                 * separately in a2emu65, so the mock
                                 * must not pollute the tool cycles */
    return 0;
}
static void bench_pstat_cmd(unsigned char slot, char *buf, unsigned buflen)
{
    (void)slot;
    if (buflen > 1) { buf[0] = 'x'; buf[1] = '\0'; }
}

#define maux_kstat_sys(x)     bench_kstat_sys(x)
#define maux_kstat_proc(x,y)  bench_kstat_proc(x,y)
#define maux_kstat_mask(x)    bench_kstat_mask(x)
#define maux_kstat_live(m,s)  ((s) < MAUX_PCB_MAX && \
                               ((((m)->bits[(s) >> 3] >> ((s) & 7)) & 1) != 0))
#define maux_pstat_cmd(a,b,c) bench_pstat_cmd(a,b,c)

static char *u32s(char *p, unsigned long v)
{
    char t[12];
    int n = 0;

    if (v == 0)
        *p++ = '0';
    while (v != 0) {
        t[n++] = (char)('0' + (char)(v % 10UL));
        v /= 10UL;
    }
    while (n > 0)
        *p++ = t[--n];
    return p;
}

/* mos-sim's printf dislikes mixed-width varargs: format by hand and
 * print one string. */
static void emit(const char *name, unsigned long a, unsigned long b,
                 unsigned long c, unsigned long d, unsigned long e)
{
    char line[96];
    char *p = line;

    while (*name)
        *p++ = *name++;
    *p++ = ' ';
    p = u32s(p, a); *p++ = ' ';
    p = u32s(p, b); *p++ = ' ';
    p = u32s(p, c); *p++ = ' ';
    p = u32s(p, d); *p++ = ' ';
    p = u32s(p, e); *p++ = '\n';
    *p = '\0';
    printf("%s", line);
}

static unsigned long crc32_of(const unsigned char *p, int n)
{
    unsigned long c = 0xFFFFFFFFUL;
    int i, k;

    for (i = 0; i < n; i++) {
        c ^= p[i];
        for (k = 0; k < 8; k++)
            c = (c >> 1) ^ (0xEDB88320UL & (unsigned long)(-(long)(c & 1)));
    }
    return c;
}
'''

GOPHER_MAIN = r'''
static char g_out[4096];
int main(void)
{
    struct gout g;
    unsigned long best = 0;
    int len = 0, r;
    unsigned calls = 0, mcalls = 0;

    fixture_plant();
    for (r = 0; r < REPS; r++) {
        long t0, t1;
        g.b = g_out; g.cap = (int)sizeof g_out; g.o = 0;
        g_proc_calls = g_mask_calls = 0;
        t0 = clock();
        put_status(&g);
        t1 = clock();
        if (r == 0 || (unsigned long)(t1 - t0) < best)
            best = (unsigned long)(t1 - t0);
        len = g.o;
        calls = g_proc_calls;
        mcalls = g_mask_calls;
    }
    emit("gopherd-status", best, (unsigned long)len,
         crc32_of((unsigned char *)g_out, len), calls, mcalls);
    return 0;
}
'''

HTTPD_MAIN = r'''
static struct httpd_snap s_snap;
int main(void)
{
    unsigned long best = 0;
    int r;
    unsigned calls = 0, mcalls = 0;

    fixture_plant();
    for (r = 0; r < REPS; r++) {
        long t0, t1;
        g_proc_calls = g_mask_calls = 0;
        t0 = clock();
        snapshot(&s_snap);
        t1 = clock();
        if (r == 0 || (unsigned long)(t1 - t0) < best)
            best = (unsigned long)(t1 - t0);
        calls = g_proc_calls;
        mcalls = g_mask_calls;
    }
    s_snap.hostname = 0;        /* a literal address differs per build */
    emit("httpd-status", best, s_snap.procs,
         crc32_of((unsigned char *)&s_snap, (int)sizeof s_snap),
         calls, mcalls);
    return 0;
}
'''

TOP_MAIN = r'''
struct prow {
    unsigned char slot, pid, ppid, state, bank, brk, fds;
    unsigned long cpu_ticks;
    unsigned long delta_ticks;
    char cmd[36];
};
static unsigned long top_scan(void)
{
    static unsigned long prev_pticks[MAUX_PCB_MAX];
    struct prow list[MAUX_PCB_MAX];
    int nlist = 0;
    unsigned nrun = 0, nslp = 0, nstp = 0, nzmb = 0;
    int have_prev = 1;
    unsigned char slot;
%(MASK_DECL)s
%(BLOCK)s
    return (unsigned long)nrun * 1000000UL + (unsigned long)nslp * 1000UL +
           (unsigned long)nstp * 100UL + (unsigned long)nzmb * 10UL +
           (unsigned long)nlist;
}
int main(void)
{
    unsigned long best = 0, acc = 0;
    int r;
    unsigned calls = 0, mcalls = 0;

    fixture_plant();
    for (r = 0; r < REPS; r++) {
        long t0, t1;
        g_proc_calls = g_mask_calls = 0;
        t0 = clock();
        acc = top_scan();
        t1 = clock();
        if (r == 0 || (unsigned long)(t1 - t0) < best)
            best = (unsigned long)(t1 - t0);
        calls = g_proc_calls;
        mcalls = g_mask_calls;
    }
    emit("top-scan", best, acc,
         crc32_of((unsigned char *)&acc, (int)sizeof acc), calls, mcalls);
    return 0;
}
'''

MASK_DECL_NEW = '''    struct maux_kstat_mask mask;
    int have_mask = (maux_kstat_mask(&mask) == 0);'''


def matching_brace(text, open_index):
    depth = 0
    for i in range(open_index, len(text)):
        if text[i] == '{':
            depth += 1
        elif text[i] == '}':
            depth -= 1
            if depth == 0:
                return i
    raise ValueError('unbalanced braces')


def extract_fn(src, signature):
    i = src.index(signature)
    j = matching_brace(src, src.index('{', i))
    return src[i:j + 1]


def git_show(path):
    return subprocess.check_output(['git', 'show', f'{BASE}:{path}'],
                                   cwd=ROOT, text=True)


def gopher_source(tag):
    src = git_show('apps/maux/gopherd.c') if tag == 'before' else \
        (ROOT / 'apps/maux/gopherd.c').read_text()
    start = src.index('struct gout {')
    end = matching_brace(src, src.index('{', src.index('static void put_status')))
    return src[start:end + 1]


def httpd_source(tag):
    src = git_show('apps/maux/httpd.c') if tag == 'before' else \
        (ROOT / 'apps/maux/httpd.c').read_text()
    snap_struct = '''
struct httpd_snap {
    const char *hostname;
    unsigned long ticks;
    unsigned long banks_total, banks_free;
    unsigned long syscalls, switches;
    unsigned long mli_reads, mli_writes, pipe_reads, pipe_writes;
    unsigned long procs;
    unsigned long serial_overruns;
};
static const char *host_name(void) { return "apple2e"; }
static int net_serial_stats(unsigned *a, unsigned *b, unsigned *c)
{
    *a = *b = *c = 0;
    return 0;
}
'''
    return snap_struct + extract_fn(src, 'static void snapshot(struct httpd_snap *s)')


def top_block(tag):
    src = git_show('apps/maux/top.c') if tag == 'before' else \
        (ROOT / 'apps/maux/top.c').read_text()
    key = 'for (slot = 0; slot < MAUX_PCB_MAX; ++slot) {'
    i = src.index(key)
    j = matching_brace(src, src.index('{', i))
    return src[i:j + 1]


def compile_sim(cfile, exe):
    subprocess.run([str(CC), '-mcpu=mos65c02', '-Os', '-DREPS=%d' % REPS,
                    str(cfile), '-o', str(exe)], check=True, cwd=ROOT)


def run_sim(exe):
    out = subprocess.check_output([str(SIM), '--cmos', str(exe)], text=True)
    return [line.split() for line in out.splitlines() if line.strip()]


REPS = 20


def variant(tool, tag):
    WORK.mkdir(parents=True, exist_ok=True)
    if tool == 'gopherd':
        body = GOPHER_MAIN
        src = gopher_source(tag)
    elif tool == 'httpd':
        body = HTTPD_MAIN
        src = httpd_source(tag)
    else:
        decl = MASK_DECL_NEW if tag == 'after' else ''
        body = TOP_MAIN.replace('%(MASK_DECL)s', decl).replace(
            '%(BLOCK)s', top_block(tag))
        src = ''
    f = WORK / f'{tool}-{tag}.c'
    f.write_text(PRELUDE + '\n' + src + '\n' + body)
    exe = WORK / f'{tool}-{tag}.exe'
    compile_sim(f, exe)
    rows = run_sim(exe)
    if not rows:
        sys.exit(f'{tool}/{tag}: mos-sim produced no output')
    p = rows[0]
    return dict(name=p[0], cycles=int(p[1]), out=p[2], crc=p[3],
                calls=int(p[4]), mcalls=int(p[5]))


def gate_cycles():
    if not (KERNEL.exists() and LISTING.exists()):
        sys.exit('--from-gate needs the direct kernel build '
                 '(scripts/build-direct-minix-image.sh)')
    out = subprocess.check_output(
        ['python3', '-I', '-B', str(EMU_GATE), str(KERNEL), str(LISTING),
         str(TC)], text=True)
    import re
    m = re.search(r'op 1 per call: ([\d.]+) cyc .*?op 2: (\d+) cyc', out)
    if not m:
        sys.exit('--from-gate: could not parse the a2emu65 gate output')
    return float(m.group(1)), int(m.group(2))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--from-gate', action='store_true',
                    help='re-measure op 1/op 2 bodies with a2emu65')
    ap.add_argument('--trap-cost', type=int, default=250,
                    help='modeled kernel entry/dispatch/exit cycles per '
                         'syscall (default 250)')
    ap.add_argument('--reps', type=int, default=20)
    args = ap.parse_args()
    global REPS
    REPS = args.reps

    if args.from_gate:
        op1, op2 = gate_cycles()
        print(f'## kernel syscall bodies (a2emu65, scripts/check-direct-kstat-mask.py)')
    else:
        op1, op2 = 2037.2, 3055
        print(f'## kernel syscall bodies (last recorded a2emu65 gate run)')
    print(f'   op 1: {op1:.1f} cyc/call   op 2: {op2} cyc   '
          f'trap model: {args.trap_cost} cyc/syscall')
    before_model = 48 * (args.trap_cost + op1)
    after_model = (args.trap_cost + op2) + LIVE * (args.trap_cost + op1)
    print(f'   modeled 48-call scan: {before_model:.0f} -> {after_model:.0f} '
          f'cyc ({1 - after_model / before_model:.1%} less)')

    ok = True
    print()
    print('## consumer scan code (mos-sim -Os, min of %d) + measured syscall bodies' % REPS)
    print('| consumer | tool cyc before/after | syscalls (op1+op2) | modeled total before/after | total delta | output |')
    print('|---|---:|---:|---:|---:|---|')

    def model(r):
        return (r['cycles'] + r['calls'] * (args.trap_cost + op1) +
                r['mcalls'] * (args.trap_cost + op2))

    for tool in ('gopherd', 'httpd', 'top'):
        b = variant(tool, 'before')
        a = variant(tool, 'after')
        same = b['crc'] == a['crc'] and b['out'] == a['out']
        ok = ok and same
        mb, ma = model(b), model(a)
        print(f'| {tool} | {b["cycles"]} / {a["cycles"]} | '
              f'{b["calls"]}+{b["mcalls"]} -> {a["calls"]}+{a["mcalls"]} | '
              f'{mb:.0f} / {ma:.0f} | {1 - ma / mb:.1%} | '
              f'{"identical" if same else "MISMATCH"} |')
    print()

    return 0 if ok else 1


if __name__ == '__main__':
    sys.exit(main())
