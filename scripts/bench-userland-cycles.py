#!/usr/bin/env python3
"""A2-1696: matched a2emu65 cycle benchmarks for the seq and base64 tools.

Same shape as scripts/bench-core-cycles.py (A2-1080): each tool's source is
compiled twice -- the base commit's version and the working tree's -- with the
same workload appended, so the tool's own functions are callable and
production codegen is preserved.  The workload drives the tool's real code
path (seq through its argument parser and output loop, base64 through its
encode/decode loops) over deterministic fixtures.

The tool's I/O entry points are replaced with -D in the tool's own translation
unit, so no maux syscall is ever executed: every byte the tool emits lands in
a fixed .bss output buffer that is dumped and compared byte for byte between
the two builds, and the emitted byte count must match too.  The cycle delta is
the proof; the call counters (one per stub invocation) show how many guest
write/putchar calls each build makes.

  python3 -I -B scripts/bench-userland-cycles.py [--tools seq,base64]
      [--base 2ebd6c96] [--rounds N] [--keep]

The stubs are deliberately trivial (bounds check + store) so the measured
cycles are the tool's own code; a real maux write() costs several hundred
cycles more than the stub call, so the guest-side win is larger than the
stub-based delta (reported as the call-count drop).
"""
import os
import pathlib
import re
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
EMU = Path('~/wozix/tools/a2emu65')
NM = ROOT / 'toolchains/.install/llvm-mos-repaired/bin/llvm-nm'
CLANG = 'sdk/maux/bin/mos-maux-clang'
BASE = '2ebd6c96'
ROUNDS = 16
OUT = 32768

WORKLOADS = {}

# ------------------------------------------------------------------ seq -----
# A2-1857: flags that apply to the new (worktree) build only -- the
# workload TU is appended to both sides, so an ABI change needs a switch.
NEW_FLAGS = {'lsx': ['-DA2_LSX_SLICES=1']}

WORKLOADS['seq'] = ("""
#include <unistd.h>

static unsigned char s_out[%(out)d];
static volatile unsigned char *s_sink;
static unsigned long s_len, s_writes, s_ret;

/* capture the byte stream at the maux write() boundary; the tool's stdout
 * path stays real (ministdio putchar/fputs for the base build), so the
 * measured cycles include the actual stdio cost and s_writes counts the
 * guest write() calls each build makes */
ssize_t write(int fd, const void *p, size_t n)
{
    const unsigned char *q = (const unsigned char *)p;
    size_t i;
    (void)fd;
    ++s_writes;
    if (s_len < sizeof s_out) {
        size_t room = sizeof s_out - (size_t)s_len;
        memcpy(s_out + (size_t)s_len, q, n < room ? n : room);
    }
    s_len += n;
    return (ssize_t)n;
}

static char s_a0[] = "seq", s_a1[] = "1", s_a2[] = "100";
static char s_aw[] = "-w", s_am[] = "-s", s_ac[] = ",";
static char *s_v1[] = { s_a0, s_a1, s_a2, 0 };              /* seq 1 100 */
static char *s_v2[] = { s_a0, s_aw, s_a1, s_a2, 0 };        /* seq -w 1 100 */
static char *s_v3[] = { s_a0, s_am, s_ac, s_a1, s_a2, 0 };  /* seq -s , 1 100 */
/* A2-1779: unit-step downward + general-step shapes */
static char s_b1[] = "50", s_b2[] = "-1", s_b3[] = "0";
static char *s_v4[] = { s_a0, s_b1, s_b2, s_b3, 0 };        /* seq 50 -1 0 */
static char *s_v5[] = { s_a0, s_aw, s_b1, s_b2, s_b3, 0 };  /* seq -w 50 -1 0 */
static char s_c1[] = "5", s_c2[] = "-2", s_c3[] = "-25";
static char *s_v6[] = { s_a0, s_c1, s_c2, s_c3, 0 };        /* seq 5 -2 -25 */
static char s_d1[] = "-5", s_d3[] = "-50";
static char *s_v7[] = { s_a0, s_d1, s_b2, s_d3, 0 };        /* seq -5 -1 -50 */

static void s_workload(unsigned rounds)
{
    unsigned r;
    for (r = 0; r < rounds; ++r) {
        s_ret += (unsigned long)seq_prod_main(3, s_v1);
        s_ret += (unsigned long)seq_prod_main(4, s_v2);
        s_ret += (unsigned long)seq_prod_main(5, s_v3);
        s_ret += (unsigned long)seq_prod_main(4, s_v4);
        s_ret += (unsigned long)seq_prod_main(5, s_v5);
        s_ret += (unsigned long)seq_prod_main(4, s_v6);
        s_ret += (unsigned long)seq_prod_main(4, s_v7);
    }
    s_sink = s_out;
    __asm__ volatile("" ::: "memory");
    if (s_len) s_ret += (unsigned long)s_sink[(s_len < sizeof s_out ? s_len : sizeof s_out) - 1];
}
""" % {'out': OUT}, [])

# ------------------------------------------------------------- hexdump -----
WORKLOADS['hexdump'] = ("""
#include <unistd.h>

static unsigned char h_out[%(out)d];
static volatile unsigned char *h_sink;
static unsigned char h_row[16];
static unsigned long h_len, h_writes, h_ret;

ssize_t write(int fd, const void *p, size_t n)
{
    const unsigned char *q = (const unsigned char *)p;
    size_t i;
    (void)fd;
    ++h_writes;
    if (h_len < sizeof h_out) {
        size_t room = sizeof h_out - (size_t)h_len;
        memcpy(h_out + (size_t)h_len, q, n < room ? n : room);
    }
    h_len += n;
    return (ssize_t)n;
}

static const int h_modes[7] = { MODE_DEF, MODE_X, MODE_C, MODE_B,
                                MODE_CH, MODE_D, MODE_O };

static void h_workload(unsigned rounds)
{
    unsigned r, m, i;
    for (i = 0; i < sizeof h_row; ++i)
        h_row[i] = (unsigned char)(i * 19 + 3);
    h_row[0] = 0;
    h_row[1] = (unsigned char)'A';
    h_row[2] = 0x7F;
    h_row[3] = (unsigned char)'\\n';
    for (r = 0; r < rounds; ++r) {
        for (m = 0; m < 7; ++m) {
            mode = h_modes[m];
            print_row(0x1234UL + r, h_row, 16);
            print_row(0x2000UL + r, h_row, 5);   /* short row + padding */
        }
    }
    h_ret += (unsigned long)mode;
    rb_flush();   /* A2-1763: rows accumulate; base flushes per row, extra flush is a no-op there */
    h_sink = h_out;
    __asm__ volatile("" ::: "memory");
    if (h_len) h_ret += (unsigned long)h_sink[(h_len < sizeof h_out ? h_len : sizeof h_out) - 1];
}
""" % {'out': OUT}, [])

# ------------------------------------------------------------------ tac -----
WORKLOADS['tac'] = ("""
#include <unistd.h>
#include <stdio.h>

static unsigned char t_out[8192];
static volatile unsigned char *t_sink;
static unsigned char t_fix[2048];
static unsigned long t_len, t_fixlen, t_pos, t_writes, t_reads, t_ret;

static void t_capture(const unsigned char *q, size_t n)
{
    size_t i;
    ++t_writes;
    if (t_len < sizeof t_out) {
        size_t room = sizeof t_out - (size_t)t_len;
        memcpy(t_out + (size_t)t_len, q, n < room ? n : room);
    }
    t_len += n;
}

ssize_t write(int fd, const void *p, size_t n)
{
    (void)fd;
    t_capture((const unsigned char *)p, n);
    return (ssize_t)n;
}

size_t fwrite(const void *p, size_t sz, size_t nm, FILE *f)
{
    (void)f;
    t_capture((const unsigned char *)p, sz * nm);
    return nm;
}

ssize_t read(int fd, void *p, size_t n)
{
    unsigned char *q = (unsigned char *)p;
    size_t i, avail;
    (void)fd;
    ++t_reads;
    if (t_pos >= t_fixlen)
        return 0;
    avail = (size_t)(t_fixlen - t_pos);
    if (n > avail)
        n = avail;
    for (i = 0; i < n; ++i)
        q[i] = t_fix[t_pos + i];
    t_pos += n;
    return (ssize_t)n;
}

static char t_a0[] = "tac";
static char *t_v1[] = { t_a0, 0 };

static void t_workload(unsigned rounds)
{
    unsigned r;
    unsigned long p;
    if (t_fixlen == 0) {
        unsigned int st = 22222u;
        unsigned room = 0;
        p = 0;
        while (p < sizeof t_fix - 2) {
            unsigned char c;
            st = st * 1103515245u + 12345u;
            c = (unsigned char)('a' + (unsigned char)(st >> 16) % 26u);
            if (room == 0) {
                room = 4u + (unsigned char)(st >> 8) % 17u;
                t_fix[p++] = '\\n';
                continue;
            }
            --room;
            if ((st & 0x3FFu) == 0x2A1u)
                c = '\\r';
            if ((st & 0x7FFu) == 0x155u)
                c = 0xE1;
            t_fix[p++] = c;
        }
        t_fixlen = p;   /* last line lacks a trailing newline */
    }
    for (r = 0; r < rounds; ++r) {
        t_pos = 0;
        t_ret += (unsigned long)tac_prod_main(1, t_v1);
    }
    t_sink = t_out;
    __asm__ volatile("" ::: "memory");
    if (t_len) t_ret += (unsigned long)t_sink[(t_len < sizeof t_out ? t_len : sizeof t_out) - 1];
}
""", [])

# -------------------------------------------------------------- base64 -----
WORKLOADS['base64'] = ("""
#include <unistd.h>

static unsigned char b_out[8192];
static volatile unsigned char *b_sink;
static unsigned char b_raw[2048];
static unsigned char b_enc[2736];
static unsigned long b_len, b_writes, b_reads, b_ret, b_pos, b_srclen;
static unsigned char *b_src;

static void b_capture(const unsigned char *q, size_t n)
{
    size_t i;
    ++b_writes;
    if (b_len < sizeof b_out) {
        size_t room = sizeof b_out - (size_t)b_len;
        memcpy(b_out + (size_t)b_len, q, n < room ? n : room);
    }
    b_len += n;
}

ssize_t write(int fd, const void *p, size_t n)
{
    (void)fd;
    b_capture((const unsigned char *)p, n);
    return (ssize_t)n;
}

ssize_t read(int fd, void *p, size_t n)
{
    unsigned char *q = (unsigned char *)p;
    size_t i, avail;
    (void)fd;
    ++b_reads;
    if (b_pos >= b_srclen)
        return 0;
    avail = (size_t)(b_srclen - b_pos);
    if (n > avail)
        n = avail;
    memcpy(q, b_src + (size_t)b_pos, n);
    b_pos += n;
    return (ssize_t)n;
}

static char b_a0[] = "base64", b_ad[] = "-d";
static char *b_venc[] = { b_a0, 0 };
static char *b_vdec[] = { b_a0, b_ad, 0 };

static void b_workload(unsigned rounds)
{
    unsigned r, i;
    unsigned long st = 99991UL;
    if (b_raw[0] == 0 && b_raw[1] == 0) {
        for (i = 0; i < sizeof b_raw; ++i) {
            st = st * 1103515245u + 12345u;
            b_raw[i] = (unsigned char)(st >> 16);
        }
        b_raw[0] = 1;
        for (i = 0; i < sizeof b_enc; ++i) {
            st = st * 1103515245u + 12345u;
            b_enc[i] = (unsigned char)("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/"[(st >> 16) & 63]);
        }
        b_enc[sizeof b_enc - 1] = '=';
        b_enc[sizeof b_enc - 2] = '=';
    }
    for (r = 0; r < rounds; ++r) {
        b_src = b_raw; b_srclen = sizeof b_raw; b_pos = 0;
        b_ret += (unsigned long)base64_prod_main(1, b_venc);
        b_src = b_enc; b_srclen = sizeof b_enc; b_pos = 0;
        b_ret += (unsigned long)base64_prod_main(2, b_vdec);
    }
    b_sink = b_out;
    __asm__ volatile("" ::: "memory");
    if (b_len) b_ret += (unsigned long)b_sink[(b_len < sizeof b_out ? b_len : sizeof b_out) - 1];
}
""", [])

# --------------------------------------------------------------- rgrep -----
WORKLOADS['rgrep'] = ("""
#include <unistd.h>

static unsigned char g_out[6144];
static volatile unsigned char *g_sink;
static unsigned char g_fix[4096];
static unsigned long g_len, g_fixlen, g_pos, g_writes, g_reads, g_ret;

static void g_capture(const unsigned char *q, size_t n)
{
    size_t i;
    ++g_writes;
    if (g_len < sizeof g_out) {
        size_t room = sizeof g_out - (size_t)g_len;
        memcpy(g_out + (size_t)g_len, q, n < room ? n : room);
    }
    g_len += n;
}

ssize_t write(int fd, const void *p, size_t n)
{
    (void)fd;
    g_capture((const unsigned char *)p, n);
    return (ssize_t)n;
}

ssize_t read(int fd, void *p, size_t n)
{
    unsigned char *q = (unsigned char *)p;
    size_t i, avail;
    (void)fd;
    ++g_reads;
    if (g_pos >= g_fixlen)
        return 0;
    avail = (size_t)(g_fixlen - g_pos);
    if (n > avail)
        n = avail;
    memcpy(q, g_fix + (size_t)g_pos, n);
    g_pos += n;
    return (ssize_t)n;
}

static char g_a0[] = "rgrep", g_dF[] = "-F", g_di[] = "-i", g_dn[] = "-n", g_dc[] = "-c";
static char g_p1[] = "needle", g_p2[] = "NEEDLE", g_p3[] = "nee.le", g_p4[] = "zz";
static char *g_vre[] = { g_a0, g_p3, 0 };
static char *g_vfx[] = { g_a0, g_dF, g_p1, 0 };
static char *g_vfi[] = { g_a0, g_dF, g_di, g_dn, g_p2, 0 };
static char *g_vct[] = { g_a0, g_dc, g_dF, g_p4, 0 };

static void r_reset(void)
{
    int ri;
    for (ri = 0; ri < npats; ++ri) {
        if (fixed)
            free(fixed_pats[ri]);
        else
            regfree(&res[ri]);
        fixed_pats[ri] = 0;
    }
    npats = 0; matches = 0; fixed = 0; icase = 0; inv = 0;
    count = 0; num = 0; quiet = 0; list_files = 0;
    force_h = 0; force_H = 0; multi = 0; color_on = 0;
    g_pos = 0;
}

static void r_workload(unsigned rounds)
{
    unsigned r;
    unsigned long p;
    if (g_fixlen == 0) {
        unsigned long st = 424243UL;
        int line = 0;
        p = 0;
        while (p < sizeof g_fix - 32) {
            unsigned j, ll = 18u + (unsigned char)(st >> 8) % 40u;
            st = st * 1103515245u + 12345UL;
            if (line % 11 == 5) {
                const char *w = "the NEEDLE here ";
                for (j = 0; w[j]; ++j)
                    g_fix[p++] = (unsigned char)w[j];
            }
            if (line % 7 == 3) {
                const char *w = "a needle in hay ";
                for (j = 0; w[j]; ++j)
                    g_fix[p++] = (unsigned char)w[j];
            }
            if (line % 13 == 9) {
                const char *w = "nothing zz here ";
                for (j = 0; w[j]; ++j)
                    g_fix[p++] = (unsigned char)w[j];
            }
            for (j = 0; j < ll; ++j) {
                st = st * 1103515245u + 12345UL;
                g_fix[p++] = (unsigned char)('a' + (unsigned char)(st >> 16) % 26u);
            }
            g_fix[p++] = '\\n';
            ++line;
        }
        g_fixlen = p;
    }
    for (r = 0; r < rounds; ++r) {
        /* Drive scan() directly (main() is once-per-process: the SDK
         * getopt state is sticky across calls). */
        r_reset();
        add_pattern(g_p3, REG_NOSUB);
        g_ret += (unsigned long)(scan(0, "-") == 0);
        r_reset(); fixed = 1;
        add_pattern(g_p1, REG_NOSUB);
        g_ret += (unsigned long)(scan(0, "-") == 0);
        r_reset(); fixed = 1; icase = 1; num = 1;
        add_pattern(g_p2, REG_NOSUB);
        g_ret += (unsigned long)(scan(0, "-") == 0);
        r_reset(); fixed = 1; count = 1;
        add_pattern(g_p4, REG_NOSUB);
        g_ret += (unsigned long)(scan(0, "-") == 0);
    }
    g_sink = g_out;
    __asm__ volatile("" ::: "memory");
    if (g_len) g_ret += (unsigned long)g_sink[(g_len < sizeof g_out ? g_len : sizeof g_out) - 1];
}
""", [])

# ------------------------------------------------------------------ du -----
WORKLOADS['du'] = ("""
#include <unistd.h>

static unsigned char d_out[8192];
static volatile unsigned char *d_sink;
static unsigned long d_len, d_writes, d_ret;

ssize_t write(int fd, const void *p, size_t n)
{
    const unsigned char *q = (const unsigned char *)p;
    size_t i;
    (void)fd;
    ++d_writes;
    if (d_len < sizeof d_out) {
        size_t room = sizeof d_out - (size_t)d_len;
        memcpy(d_out + (size_t)d_len, q, n < room ? n : room);
    }
    d_len += n;
    return (ssize_t)n;
}

static const unsigned long d_vals[6] = { 0UL, 1UL, 42UL, 1024UL, 123456UL, 4000000000UL };
static const char *d_paths[6] = { ".", "a", "usr/lib", "var/tmp/deep/dir",
                                  "some/reasonably/long/path/name", "x" };

static void d_workload(unsigned rounds)
{
    unsigned r, i;
    for (r = 0; r < rounds; ++r)
        for (i = 0; i < 6; ++i)
            print_total(d_vals[i], d_paths[i]);
    d_ret += (unsigned long)d_len;
    d_sink = d_out;
    __asm__ volatile("" ::: "memory");
    if (d_len) d_ret += (unsigned long)d_sink[(d_len < sizeof d_out ? d_len : sizeof d_out) - 1];
}
""", [])

# --------------------------------------------------------------- bsort -----
WORKLOADS['bsort'] = ("""
#include <unistd.h>

static unsigned char o_out[2048];
static volatile unsigned char *o_sink;
static unsigned char o_fix[4096];
static unsigned char o_buf[4096];
static unsigned long o_len, o_fixlen, o_pos, o_writes, o_reads, o_ret;

static void o_capture(const unsigned char *q, size_t n)
{
    ++o_writes;
    if (o_len < sizeof o_out) {
        size_t room = sizeof o_out - (size_t)o_len;
        memcpy(o_out + (size_t)o_len, q, n < room ? n : room);
    }
    o_len += n;
}

ssize_t write(int fd, const void *p, size_t n)
{
    (void)fd;
    o_capture((const unsigned char *)p, n);
    return (ssize_t)n;
}

ssize_t read(int fd, void *p, size_t n)
{
    unsigned char *q = (unsigned char *)p;
    size_t avail;
    (void)fd;
    ++o_reads;
    if (o_pos >= o_fixlen)
        return 0;
    avail = (size_t)(o_fixlen - o_pos);
    if (n > avail)
        n = avail;
    memcpy(q, o_fix + (size_t)o_pos, n);
    o_pos += n;
    return (ssize_t)n;
}

static void b_workload(unsigned rounds)
{
    unsigned r;
    unsigned long p;
    if (o_fixlen == 0) {
        unsigned long st = 777001UL;
        unsigned i;
        p = 0;
        for (i = 0; i < 210 && p < sizeof o_fix - 32; ++i) {
            unsigned j, ll = 6u + (unsigned char)(st >> 8) % 22u;
            st = st * 1103515245u + 12345UL;
            for (j = 0; j < ll; ++j) {
                st = st * 1103515245u + 12345UL;
                o_fix[p++] = (unsigned char)('a' + (unsigned char)(st >> 16) % 26u);
            }
            o_fix[p++] = '\\n';
        }
        o_fixlen = p;
    }
    bufbytes = sizeof o_buf;
    buf = o_buf;
    for (r = 0; r < rounds; ++r) {
        nlines = 0; blen = 0; nruns = 0; stored = 0;
        nin = 0; nout = 0; disk = 0; verbose = 0; olen = 0;
        rev = (char)(r & 1u);
        o_pos = 0;
        readfd(0);
        qsort(lines, nlines, sizeof lines[0], cmp);
        {
            unsigned i;
            for (i = 0; i < nlines; ++i)
                emit(lines[i]);
        }
        oflush();
    }
    buf = 0;
    o_ret += (unsigned long)o_len;
    o_sink = o_out;
    __asm__ volatile("" ::: "memory");
    if (o_len) o_ret += (unsigned long)o_sink[(o_len < sizeof o_out ? o_len : sizeof o_out) - 1];
}
""", [])

# -------------------------------------------------------------- vmstat -----
WORKLOADS['vmstat'] = ("""
#include <unistd.h>
#include <kstat.h>

static unsigned char v_out[4096];
static volatile unsigned char *v_sink;
static unsigned long v_len, v_writes, v_reads, v_ret, v_tick;

static void v_capture(const unsigned char *q, size_t n)
{
    ++v_writes;
    if (v_len < sizeof v_out) {
        size_t room = sizeof v_out - (size_t)v_len;
        memcpy(v_out + (size_t)v_len, q, n < room ? n : room);
    }
    v_len += n;
}

ssize_t write(int fd, const void *p, size_t n)
{
    (void)fd;
    v_capture((const unsigned char *)p, n);
    return (ssize_t)n;
}

unsigned sleep(unsigned seconds)
{
    (void)seconds;
    return 0;
}

int maux_pstat(unsigned char slot, struct maux_pstat *out)
{
    out->pid = slot;
    out->state = (slot < 3) ? MAUX_PCB_RUNNING
               : (slot < 7) ? MAUX_PCB_RUNNABLE
               : (slot < 9) ? MAUX_PCB_BLOCKED : MAUX_PCB_UNUSED;
    return 0;
}

/* A2-1851: fixed snapshots instead of arithmetic in the stub.  The old
 * v_tick * 30 / v_tick / 3 generator was most of the profile's __mulsi3/
 * __udivsi3 sample (the workload's own math, not vmstat's). */
static const unsigned long v_l[3][9] = {
    { 6000UL, 4500UL, 750UL, 12000UL, 180000UL, 2000UL, 1200UL, 545UL, 461UL },
    { 12000UL, 9000UL, 1500UL, 24000UL, 360000UL, 4000UL, 2400UL, 1090UL, 923UL },
    { 18000UL, 13500UL, 2250UL, 36000UL, 540000UL, 6000UL, 3600UL, 1636UL, 1384UL },
};
static const unsigned short v_s[3][2] = { { 12, 34 }, { 12, 34 }, { 12, 34 } };
static const unsigned char v_c[3][10] = {
    { 1, 128, 40, 9, 16, 5, 20, 48, 2, 8 },
    { 1, 128, 40, 9, 16, 5, 20, 48, 2, 8 },
    { 1, 128, 40, 9, 16, 5, 20, 48, 2, 8 },
};
static unsigned v_ix;

int maux_kstat_sys(struct maux_kstat_sys *out)
{
    unsigned i = v_ix;
    if (i >= 3)
        return -1;
    ++v_ix;
    out->ticks = v_l[i][0];
    out->idle_ticks = v_l[i][1];
    out->kern_ticks = v_l[i][2];
    out->switches = v_l[i][3];
    out->syscalls = v_l[i][4];
    out->mli_reads = v_l[i][5];
    out->mli_writes = v_l[i][6];
    out->pipe_reads = v_l[i][7];
    out->pipe_writes = v_l[i][8];
    out->spawns = v_s[i][0];
    out->forks = v_s[i][1];
    out->timer_mode = v_c[i][0];
    out->banks_total = v_c[i][1];
    out->banks_free = v_c[i][2];
    out->banks_lazy = v_c[i][3];
    out->pool_total = v_c[i][4];
    out->pool_free = v_c[i][5];
    out->oft_used = v_c[i][6];
    out->oft_max = v_c[i][7];
    out->pipes_used = v_c[i][8];
    out->pipes_max = v_c[i][9];
    return 0;
}

static char v_a0[] = "vmstat", v_a1[] = "1", v_a2[] = "3";
static char *v_args[] = { v_a0, v_a1, v_a2, 0 };

static void v_workload(unsigned rounds)
{
    unsigned r;
    for (r = 0; r < rounds; ++r) {
        v_ix = 0;
        v_ret += (unsigned long)vmstat_prod_main(3, v_args);
    }
    v_sink = v_out;
    __asm__ volatile("" ::: "memory");
    if (v_len) v_ret += (unsigned long)v_sink[(v_len < sizeof v_out ? v_len : sizeof v_out) - 1];
}
""", [])

# ------------------------------------------------------------------ jq -----
WORKLOADS['jq'] = ("""
#include <unistd.h>

static unsigned char j_out[4096];
static volatile unsigned char *j_sink;
static unsigned char j_fix[1024];
static unsigned char j_scratch[1024];   /* parser compacts in place: fresh copy per call */
static unsigned long j_len, j_fixlen, j_pos, j_writes, j_reads, j_ret;

static void j_capture(const unsigned char *q, size_t n)
{
    ++j_writes;
    if (j_len < sizeof j_out) {
        size_t room = sizeof j_out - (size_t)j_len;
        memcpy(j_out + (size_t)j_len, q, n < room ? n : room);
    }
    j_len += n;
}

ssize_t write(int fd, const void *p, size_t n)
{
    (void)fd;
    j_capture((const unsigned char *)p, n);
    return (ssize_t)n;
}

ssize_t read(int fd, void *p, size_t n)
{
    unsigned char *q = (unsigned char *)p;
    size_t avail;
    (void)fd;
    ++j_reads;
    if (j_pos >= j_fixlen)
        return 0;
    avail = (size_t)(j_fixlen - j_pos);
    if (n > avail)
        n = avail;
    memcpy(q, j_fix + (size_t)j_pos, n);
    j_pos += n;
    return (ssize_t)n;
}

static const char j_json[] =
    "{\\"name\\": \\"needle\\", \\"n\\": 42, \\"ok\\": true, \\"arr\\": [1, 2.5, \\"three\\", "
    "null, false], \\"obj\\": {\\"a\\": [10, 20], \\"b\\": {\\"deep\\": \\"x\\\\ny\\"}}, \\"s\\": \\"esc\\"}";
static char j_a0[] = "jq", j_ad[] = ".", j_an[] = ".name", j_aa[] = ".arr[2]",
            j_ao[] = ".obj", j_ar[] = "-r", j_ac[] = "-c";
static char *j_v0[] = { j_a0, j_ad, 0 };
static char *j_v1[] = { j_a0, j_an, 0 };
static char *j_v2[] = { j_a0, j_aa, 0 };
static char *j_v3[] = { j_a0, j_ac, j_ao, 0 };
static char *j_v4[] = { j_a0, j_ar, j_an, 0 };

static void j_workload(unsigned rounds)
{
    unsigned r, i;
    if (j_fixlen == 0) {
        unsigned long p = 0;
        while (j_json[p]) {
            j_fix[p] = (unsigned char)j_json[p];
            ++p;
        }
        j_fixlen = p;
    }
    /* Drive run_one() directly: ministdio stdin state (buffer/EOF) is
     * sticky across repeated main() calls in one bench process, which
     * made every call after the first read empty input. */
    for (r = 0; r < rounds; ++r) {
        memcpy(j_scratch, j_fix, (size_t)j_fixlen);
        j_ret += (unsigned long)run_one(j_scratch, (unsigned)j_fixlen, j_ad, 0, 1);
        memcpy(j_scratch, j_fix, (size_t)j_fixlen);
        j_ret += (unsigned long)run_one(j_scratch, (unsigned)j_fixlen, j_an, 0, 1);
        memcpy(j_scratch, j_fix, (size_t)j_fixlen);
        j_ret += (unsigned long)run_one(j_scratch, (unsigned)j_fixlen, j_aa, 0, 1);
        memcpy(j_scratch, j_fix, (size_t)j_fixlen);
        j_ret += (unsigned long)run_one(j_scratch, (unsigned)j_fixlen, j_ao, 0, 0);
        memcpy(j_scratch, j_fix, (size_t)j_fixlen);
        j_ret += (unsigned long)run_one(j_scratch, (unsigned)j_fixlen, j_an, 1, 1);
        /* A2-1819: one read_all()-driven round so the raw-read decode pass
         * (fixed at A2-1819) is inside the measured window. */
        j_pos = 0;
        {
            unsigned jlen = 0;
            if (read_all(7, &jlen) == 0)
                j_ret += (unsigned long)run_one(g_in, jlen, j_ad, 0, 1);
        }
        (void)i;
    }
    j_sink = j_out;
    __asm__ volatile("" ::: "memory");
    if (j_len) j_ret += (unsigned long)j_sink[(j_len < sizeof j_out ? j_len : sizeof j_out) - 1];
}
""", [])


# ------------------------------------------------------------------ df -----
WORKLOADS['df'] = ("""
#include <unistd.h>

static unsigned char f_out[4096];
static volatile unsigned char *f_sink;
static unsigned long f_len, f_writes, f_ret;

ssize_t write(int fd, const void *p, size_t n)
{
    (void)fd;
    ++f_writes;
    if (f_len < sizeof f_out) {
        size_t room = sizeof f_out - (size_t)f_len;
        memcpy(f_out + (size_t)f_len, p, n < room ? n : room);
    }
    f_len += n;
    return (ssize_t)n;
}

static void d_workload(unsigned rounds)
{
    unsigned r;
    struct df_usage z, ino;
    struct df_opts o;
    df_make_usage(144064UL, 90112UL, &z);
    df_make_usage(65536UL, 1234UL, &ino);
    {
        static unsigned char f_map[8192];
        unsigned long i, st = 424242UL;
        if (!f_map[0]) {
            for (i = 0; i < sizeof f_map; ++i) {
                st = st * 1103515245u + 12345UL;
                f_map[i] = (unsigned char)(st >> 16);
            }
        }
        f_ret += df_count_free(f_map, 60000UL);
        f_ret += df_count_free(f_map, 65535UL);
    }
    for (r = 0; r < rounds; ++r) {
        o.human = 0; o.inodes_only = 0;
        print_rows("/mnt/MINIX", &z, &ino, &o);
        o.human = 1;
        print_rows("/", &z, &ino, &o);
        o.human = 0; o.inodes_only = 1;
        print_rows("/mnt/MINIX", &z, &ino, &o);
    }
    f_ret += (unsigned long)f_len;
    f_sink = f_out;
    __asm__ volatile("" ::: "memory");
    if (f_len) f_ret += (unsigned long)f_sink[(f_len < sizeof f_out ? f_len : sizeof f_out) - 1];
}
""", [])

# ---------------------------------------------------------------- stat -----
WORKLOADS['stat'] = ("""
#include <unistd.h>
#include <sys/stat.h>

static unsigned char q_out[4096];
static volatile unsigned char *q_sink;
static unsigned long q_len, q_writes, q_ret;

ssize_t write(int fd, const void *p, size_t n)
{
    (void)fd;
    ++q_writes;
    if (q_len < sizeof q_out) {
        size_t room = sizeof q_out - (size_t)q_len;
        memcpy(q_out + (size_t)q_len, p, n < room ? n : room);
    }
    q_len += n;
    return (ssize_t)n;
}

static void s_workload(unsigned rounds)
{
    unsigned r;
    struct stat st;
    memset(&st, 0, sizeof st);
    for (r = 0; r < rounds; ++r) {
        st.st_mode = 0040755u; st.st_size = 12345; st.st_uid = 1000; st.st_gid = 100;
        print_default("some/directory", &st);
        print_fmt("%n|%s|%b|%F|%a|%u|%g|%f|%%|%z", "some/directory", &st);
        st.st_mode = 0100644u; st.st_size = 999999; st.st_uid = 0; st.st_gid = 0;
        print_default("a/file.bin", &st);
        print_fmt("%n %s %b %F %a %f", "a/file.bin", &st);
        st.st_mode = 0020660u; st.st_size = 0;
        print_default("/dev/console", &st);
    }
    q_ret += (unsigned long)q_len;
    q_sink = q_out;
    __asm__ volatile("" ::: "memory");
    if (q_len) q_ret += (unsigned long)q_sink[(q_len < sizeof q_out ? q_len : sizeof q_out) - 1];
}
""", [])

# ----------------------------------------------------------------- lsx -----
WORKLOADS['lsx'] = ("""
#include <unistd.h>
#include <sys/stat.h>

static unsigned char x_out[8192];
static volatile unsigned char *x_sink;
static unsigned long x_len, x_writes, x_ret;

ssize_t write(int fd, const void *p, size_t n)
{
    (void)fd;
    ++x_writes;
    if (x_len < sizeof x_out) {
        size_t room = sizeof x_out - (size_t)x_len;
        memcpy(x_out + (size_t)x_len, p, n < room ? n : room);
    }
    x_len += n;
    return (ssize_t)n;
}

int readlink(const char *path, char *buf, unsigned n)
{
    const char *t = "../target";
    unsigned i;
    (void)path;
    for (i = 0; i + 1 < n && t[i]; ++i)
        buf[i] = t[i];
    buf[i] = 0;
    return (int)i;
}

/* A2-1841: a fake /bin-sized directory (dot entries + 168 names) driven
 * through list_dir, so the fast-stat path is measured, not just
 * print_entry.  lstat is stubbed and counted (excluded from the byte
 * comparison: base stats every entry, head derives the kind from the
 * dirent).  The stream stays one-per-line here because the bench never
 * runs main() to resolve the tty layout. */
static unsigned long x_lstats;
static char f_names[168][10];
static struct dirent f_de;
static unsigned f_idx;
static int f_open;
static int f_inited;

int lstat(const char *path, struct stat *st)
{
    (void)path;
    ++x_lstats;
    memset(st, 0, sizeof *st);
    st->st_mode = 0100644;
    st->st_nlink = 1;
    st->st_ino = 7;
    return 0;
}

static void f_init(void)
{
    unsigned i;
    if (f_inited)
        return;
    f_inited = 1;
    for (i = 0; i < 168; i++) {
        char *p = f_names[i];
        p[0] = 'b'; p[1] = 'i'; p[2] = 'n';
        p[3] = (char)('0' + (i / 100) % 10);
        p[4] = (char)('0' + (i / 10) % 10);
        p[5] = (char)('0' + i % 10);
        p[6] = 0;
    }
}

DIR *opendir(const char *path)
{
    (void)path;
    f_init();
    f_idx = 0;
    f_open = 1;
    return (DIR *)&f_de;
}

struct dirent *readdir(DIR *d)
{
    unsigned i;
    (void)d;
    if (!f_open)
        return 0;
    i = f_idx++;
    if (i == 0 || i == 1) {
        f_de.d_name[0] = '.'; f_de.d_name[1] = i ? '.' : 0;
        f_de.d_name[i ? 2 : 1] = 0;
        f_de.d_type = DT_DIR;
        return &f_de;
    }
    if (i - 2 >= 168)
        return 0;
    {
        unsigned j;
        for (j = 0; f_names[i - 2][j]; j++)
            f_de.d_name[j] = f_names[i - 2][j];
        f_de.d_name[j] = 0;
    }
    f_de.d_type = DT_REG;
    f_de.d_ptype = ((i - 2) % 4 == 0) ? 0x06 : 0x04;
    return &f_de;
}

int closedir(DIR *d)
{
    (void)d;
    f_open = 0;
    return 0;
}

static void l_workload(unsigned rounds)
{
    unsigned r;
    struct stat st;
    memset(&st, 0, sizeof st);
    memset(&opts, 0, sizeof opts);
    opts.numeric = 1;
    for (r = 0; r < rounds; ++r) {
        unsigned i;
        opts.long_fmt = 1; opts.inode = 0; color_on = 0;
        for (i = 0; i < 6; ++i) {
            st.st_mode = (i & 1) ? 0040755u : 0100644u;
            st.st_nlink = 1 + i;
            st.st_uid = 1000 + i; st.st_gid = 100;
            st.st_size = 12345UL * (i + 1);
            st.st_mtime = 1700000000UL + (i / 2) * 30UL + (i & 1) * 7UL;
            st.st_ino = 500 + i;
            print_entry("some-entry-name", &st, "some-entry-name");
        }
        opts.inode = 1;
        st.st_mode = 0100600u; st.st_ino = 0;
        print_entry("inode-less", &st, "inode-less");
        st.st_ino = 424242UL;
        print_entry("with-inode", &st, "with-inode");
        opts.long_fmt = 0; opts.inode = 0; color_on = 1;
        st.st_mode = 0040755u;
        print_entry("colored-dir", &st, "colored-dir");
        st.st_mode = 0120777u;
        opts.long_fmt = 1;
        print_entry("a-link", &st, "a-link");
        /* A2-1841: a plain /bin-sized listing per round.  A2-1857 added
         * the recursion-slice base argument to list_dir(); the harness
         * defines A2_LSX_SLICES for the new build only, so the base
         * source still compiles with its 2-argument call. */
        opts.long_fmt = 0; opts.inode = 0; color_on = 0;
#ifdef A2_LSX_SLICES
        list_dir("/bin", 0, 0);
#else
        list_dir("/bin", 0);
#endif
    }
    x_ret += (unsigned long)x_len;
    x_sink = x_out;
    __asm__ volatile("" ::: "memory");
    if (x_len) x_ret += (unsigned long)x_sink[(x_len < sizeof x_out ? x_len : sizeof x_out) - 1];
}
""", [])

# ---------------------------------------------------------------- tree -----
WORKLOADS['tree'] = ("""
#include <unistd.h>
#include <dirent.h>
#include <string.h>

static unsigned char r_out[4096];
static volatile unsigned char *r_sink;
static unsigned long r_len, r_writes, r_ret;

ssize_t write(int fd, const void *p, size_t n)
{
    (void)fd;
    ++r_writes;
    if (r_len < sizeof r_out) {
        size_t room = sizeof r_out - (size_t)r_len;
        memcpy(r_out + (size_t)r_len, p, n < room ? n : room);
    }
    r_len += n;
    return (ssize_t)n;
}

struct fake_dir {
    int which;
    unsigned idx;
};
static struct fake_dir fake_pool[8];
static int fake_npub;
static struct dirent fake_de;

static const char *const fake_root[] = { ".", "..", "file1", "beta", "file2", "sub", "file3", 0 };
static const unsigned char fake_root_t[] = { DT_DIR, DT_DIR, DT_REG, DT_DIR, DT_REG, DT_DIR, DT_REG };
static const char *const fake_beta[] = { ".", "..", "bfile", "deep", 0 };
static const unsigned char fake_beta_t[] = { DT_DIR, DT_DIR, DT_REG, DT_DIR };
static const char *const fake_deep[] = { ".", "..", "dfile", 0 };
static const unsigned char fake_deep_t[] = { DT_DIR, DT_DIR, DT_REG };
static const char *const fake_sub[] = { ".", "..", "sfile", "sfile2", 0 };
static const unsigned char fake_sub_t[] = { DT_DIR, DT_DIR, DT_REG, DT_REG };

DIR *opendir(const char *path)
{
    struct fake_dir *f;
    if (fake_npub >= 8)
        return 0;
    f = &fake_pool[fake_npub++];
    f->idx = 0;
    if (!strcmp(path, "."))
        f->which = 0;
    else if (!strcmp(path, "./beta"))
        f->which = 1;
    else if (!strcmp(path, "./beta/deep"))
        f->which = 2;
    else if (!strcmp(path, "./sub"))
        f->which = 3;
    else
        return 0;
    return (DIR *)f;
}

struct dirent *readdir(DIR *dir)
{
    struct fake_dir *f = (struct fake_dir *)dir;
    const char *const *names;
    const unsigned char *types;
    unsigned i;
    switch (f->which) {
    case 1: names = fake_beta; types = fake_beta_t; break;
    case 2: names = fake_deep; types = fake_deep_t; break;
    case 3: names = fake_sub; types = fake_sub_t; break;
    default: names = fake_root; types = fake_root_t; break;
    }
    i = f->idx;
    if (!names[i])
        return 0;
    memset(&fake_de, 0, sizeof fake_de);
    fake_de.d_type = types[i];
    strcpy(fake_de.d_name, names[i]);
    f->idx++;
    return &fake_de;
}

int closedir(DIR *dir)
{
    (void)dir;
    return 0;
}

static char t_a0[] = "tree";
static char *t_args[] = { t_a0, 0 };

static void t_workload(unsigned rounds)
{
    unsigned r;
    for (r = 0; r < rounds; ++r) {
        tr_dirs = 0; tr_files = 0; tr_errors = 0; tr_maxdepth = TR_MAX_DEPTH;
        fake_npub = 0;
        r_ret += (unsigned long)tree_prod_main(1, t_args);
    }
    r_sink = r_out;
    __asm__ volatile("" ::: "memory");
    if (r_len) r_ret += (unsigned long)r_sink[(r_len < sizeof r_out ? r_len : sizeof r_out) - 1];
}
""", [])

# ---------------------------------------------------------------- free -----
WORKLOADS['free'] = ("""
#include <unistd.h>
#include <kstat.h>

static unsigned char f_out[4096];
static volatile unsigned char *f_sink;
static unsigned long f_len, f_writes, f_ret;

ssize_t write(int fd, const void *p, size_t n)
{
    (void)fd;
    ++f_writes;
    if (f_len < sizeof f_out) {
        size_t room = sizeof f_out - (size_t)f_len;
        memcpy(f_out + (size_t)f_len, p, n < room ? n : room);
    }
    f_len += n;
    return (ssize_t)n;
}

int maux_kstat_sys(struct maux_kstat_sys *out)
{
    memset(out, 0, sizeof *out);
    out->banks_total = 128;
    out->banks_free = 40;
    out->banks_lazy = 9;
    out->pool_total = 16;
    out->pool_free = 5;
    out->oft_used = 20;
    out->oft_max = 48;
    out->pipes_used = 2;
    out->pipes_max = 8;
    return 0;
}

static char f_a0[] = "free", f_ab[] = "-b", f_ak[] = "-k", f_am[] = "-m";
static char *f_vb[] = { f_a0, f_ab, 0 };
static char *f_vk[] = { f_a0, f_ak, 0 };
static char *f_vm[] = { f_a0, f_am, 0 };

static void f_workload(unsigned rounds)
{
    unsigned r;
    for (r = 0; r < rounds; ++r) {
        optind = 1; f_ret += (unsigned long)free_prod_main(2, f_vb);
        optind = 1; f_ret += (unsigned long)free_prod_main(2, f_vk);
        optind = 1; f_ret += (unsigned long)free_prod_main(2, f_vm);
    }
    f_sink = f_out;
    __asm__ volatile("" ::: "memory");
    if (f_len) f_ret += (unsigned long)f_sink[(f_len < sizeof f_out ? f_len : sizeof f_out) - 1];
}
""", [])

# ------------------------------------------------------------------ bc -----
WORKLOADS['bc'] = ("""
#include <unistd.h>

static unsigned char c_out[8192];
static volatile unsigned char *c_sink;
static unsigned long c_len, c_writes, c_ret;

ssize_t write(int fd, const void *p, size_t n)
{
    (void)fd;
    ++c_writes;
    if (c_len < sizeof c_out) {
        size_t room = sizeof c_out - (size_t)c_len;
        memcpy(c_out + (size_t)c_len, p, n < room ? n : room);
    }
    c_len += n;
    return (ssize_t)n;
}

static void b_workload(unsigned rounds)
{
    unsigned r;
    static const char *lines[] = {
        "a = 1 + 2 * 3; a ^ 2; a / 4; a * 100 - 7",
        "scale = 4; 10 / 3; 22 / 7; -5 % 3; 1 / 8",
        "b = 2.5 * 4; b + 1.25; (a + b) * 2; b ^ 3",
        "obase = 16; 255; 4096; obase = 10; 255",
        "c = 100; c / 7; c % 7; -c / 7; 2 ^ 10",
        "d = 1.2345 * 2; d + d; d - 0.5; d / 3",
        0
    };
    for (r = 0; r < rounds; ++r) {
        unsigned i;
        bc_init(&g_c);
        for (i = 0; lines[i]; ++i)
            run_line(lines[i]);
    }
    c_ret += (unsigned long)c_len;
    c_sink = c_out;
    __asm__ volatile("" ::: "memory");
    if (c_len) c_ret += (unsigned long)c_sink[(c_len < sizeof c_out ? c_len : sizeof c_out) - 1];
}
""", [])

# --------------------------------------------------------------- lsblk -----
WORKLOADS['lsblk'] = ("""
#include <unistd.h>
#include <errno.h>

static unsigned char k_out[4096];
static volatile unsigned char *k_sink;
static unsigned long k_len, k_writes, k_ret;

ssize_t write(int fd, const void *p, size_t n)
{
    (void)fd;
    ++k_writes;
    if (k_len < sizeof k_out) {
        size_t room = sizeof k_out - (size_t)k_len;
        memcpy(k_out + (size_t)k_len, p, n < room ? n : room);
    }
    k_len += n;
    return (ssize_t)n;
}

static void l_workload(unsigned rounds)
{
    unsigned r;
    static unsigned char minixb[2048];
    static unsigned char prodosb[2048];
    static unsigned char zerob[2048];
    if (minixb[1024] == 0 && minixb[1025] == 0) {
        minixb[1024 + 16] = 0x78;
        minixb[1024 + 17] = 0x24;
        minixb[1024 + 20] = 0x80;   /* zones LE = 72040 */
        minixb[1024 + 21] = 0x19;
        minixb[1024 + 22] = 0x01;
        prodosb[1028] = 0xF0 | 5;
        prodosb[1028 + 0x1F] = 0x27;
        prodosb[1028 + 0x25] = 0x00;  /* blocks LE = 2560 */
        prodosb[1028 + 0x26] = 0x0A;
        memcpy(prodosb + 1029, "MYVOL", 5);
        minixb[1024] = 1;
    }
    for (r = 0; r < rounds; ++r) {
        report("/dev/s1d1", minixb, 1536);
        report("/dev/s1d2", prodosb, 1536);
        report("/dev/s2d1", zerob, 1536);
        report("/dev/s2d2", zerob, 100);
        errno = 5;
        report("/dev/s3d1", zerob, -1);
    }
    k_ret += (unsigned long)k_len;
    k_sink = k_out;
    __asm__ volatile("" ::: "memory");
    if (k_len) k_ret += (unsigned long)k_sink[(k_len < sizeof k_out ? k_len : sizeof k_out) - 1];
}
""", [])

# ---------------------------------------------------------------- dmesg -----
WORKLOADS['dmesg'] = ("""
#include <unistd.h>
#include <stdio.h>

static unsigned char m_out[8192];
static volatile unsigned char *m_sink;
static unsigned char m_fix[6144];
static unsigned long m_len, m_fixlen, m_writes, m_reads, m_ret;

ssize_t write(int fd, const void *p, size_t n)
{
    (void)fd;
    ++m_writes;
    if (m_len < sizeof m_out) {
        size_t room = sizeof m_out - (size_t)m_len;
        memcpy(m_out + (size_t)m_len, p, n < room ? n : room);
    }
    m_len += n;
    return (ssize_t)n;
}

struct mfile {
    unsigned long pos;
};
static struct mfile m_f;

FILE *fopen(const char *path, const char *mode)
{
    (void)mode;
    if (path[0] == 'X')
        return 0;
    m_f.pos = 0;
    return (FILE *)&m_f;
}

int fclose(FILE *f)
{
    (void)f;
    return 0;
}

int fseek(FILE *f, long off, int whence)
{
    struct mfile *m = (struct mfile *)f;
    if (whence == SEEK_END)
        m->pos = (unsigned long)((long)m_fixlen + off);
    else if (whence == SEEK_CUR)
        m->pos = (unsigned long)((long)m->pos + off);
    else
        m->pos = (unsigned long)off;
    return 0;
}

long ftell(FILE *f)
{
    return (long)((struct mfile *)f)->pos;
}

size_t fread(void *ptr, size_t sz, size_t nm, FILE *f)
{
    struct mfile *m = (struct mfile *)f;
    size_t want = sz * nm, avail, take, i;
    unsigned char *q = (unsigned char *)ptr;
    ++m_reads;
    if (m->pos >= m_fixlen)
        return 0;
    avail = (size_t)(m_fixlen - m->pos);
    take = want < avail ? want : avail;
    for (i = 0; i < take; ++i)
        q[i] = m_fix[m->pos + i];
    m->pos += take;
    return take / (sz ? sz : 1);
}

int truncate(const char *path, off_t len)
{
    (void)path; (void)len;
    return 0;
}

static void d_workload(unsigned rounds)
{
    unsigned r;
    unsigned long p;
    if (m_fixlen == 0) {
        unsigned i;
        p = 0;
        for (i = 0; i < 160 && p < sizeof m_fix - 48; ++i) {
            const char *pre = "boot: message number ";
            unsigned j;
            for (j = 0; pre[j]; ++j)
                m_fix[p++] = (unsigned char)pre[j];
            m_fix[p++] = (unsigned char)('0' + (i / 100) % 10);
            m_fix[p++] = (unsigned char)('0' + (i / 10) % 10);
            m_fix[p++] = (unsigned char)('0' + i % 10);
            m_fix[p++] = ' ';
            for (j = 0; j < 12; ++j)
                m_fix[p++] = (unsigned char)('a' + (i + j) % 26);
            m_fix[p++] = '\\n';
        }
        m_fixlen = p;
    }
    for (r = 0; r < rounds; ++r) {
        m_ret += (unsigned long)(lf_tail("fixture", 0, 0, stdout) == 0);
        m_ret += (unsigned long)(lf_tail("fixture", 10, 0, stdout) == 0);
        m_ret += (unsigned long)(lf_tail("fixture", 1, 0, stdout) == 0);
        m_ret += (unsigned long)(lf_tail("Xmissing", 0, 0, stdout) == 0);
    }
    m_sink = m_out;
    __asm__ volatile("" ::: "memory");
    if (m_len) m_ret += (unsigned long)m_sink[(m_len < sizeof m_out ? m_len : sizeof m_out) - 1];
}
""", [])

# ---------------------------------------------------- ed (A2-1792) -----
WORKLOADS['ed'] = ("""
#include <unistd.h>

static unsigned char e_out[8192];
static volatile unsigned char *e_sink;
static unsigned char e_fix[4096];
static unsigned long e_len, e_fixlen, e_writes, e_reads, e_ret;

static void e_capture(const unsigned char *q, size_t n)
{
    ++e_writes;
    if (e_len < sizeof e_out) {
        size_t room = sizeof e_out - (size_t)e_len;
        memcpy(e_out + (size_t)e_len, q, n < room ? n : room);
    }
    e_len += n;
}

ssize_t write(int fd, const void *p, size_t n)
{
    (void)fd;
    e_capture((const unsigned char *)p, n);
    return (ssize_t)n;
}

ssize_t read(int fd, void *p, size_t n)
{
    (void)fd; (void)p; (void)n;
    ++e_reads;
    return 0;
}

static void e_workload(unsigned rounds)
{
    unsigned r;
    unsigned long p = 0, st = 246353UL;
    if (!nlines) {
        while (p < sizeof e_fix - 48) {
            unsigned j, ll = 16u + (unsigned char)(st >> 8) % 24u;
            int has;
            st = st * 1103515245u + 12345UL;
            has = (p % 5 < 2);
            if (has) {
                const char *w = "the needle here ";
                for (j = 0; w[j]; ++j)
                    e_fix[p++] = (unsigned char)w[j];
            }
            for (j = 0; j < ll; ++j) {
                st = st * 1103515245u + 12345UL;
                e_fix[p++] = (unsigned char)('a' + (unsigned char)(st >> 16) % 26u);
            }
            if (has && (p % 3 == 0)) {
                const char *w = " needle again";
                for (j = 0; w[j]; ++j)
                    e_fix[p++] = (unsigned char)w[j];
            }
            e_fix[p++] = '\\n';
        }
        e_fixlen = p;
        (void)insert_file_lines_norm((const char *)e_fix, (int)e_fixlen, 0);
    }
    for (r = 0; r < rounds; ++r) {
        int i;
        const char *old = (r & 1) ? "NEEDLE" : "needle";
        const char *nw = (r & 1) ? "needle" : "NEEDLE";
        for (i = 1; i <= nlines; ++i) {
            e_ret += (unsigned long)(substitute_line(i, old, 6, nw, 1) > 0);
            print_line(i, 0);
        }
    }
    e_sink = e_out;
    __asm__ volatile("" ::: "memory");
    if (e_len)
        e_ret += (unsigned long)e_sink[(e_len < sizeof e_out ? e_len : sizeof e_out) - 1];
}
""", [])

# ------------------------------------------------- pgrep (A2-1792) -----
WORKLOADS['pgrep'] = ("""
#include <unistd.h>
#include <kstat.h>

static unsigned char p_out[8192];
static volatile unsigned char *p_sink;
static unsigned long p_len, p_writes, p_ret;
static char p_a0[] = "pgrep", p_al[] = "-l", p_af[] = "-f", p_ax[] = "-x";
static char p_pat[] = "needle";
static char *p_vl[] = { p_a0, p_al, p_pat, 0 };
static char *p_vf[] = { p_a0, p_af, p_pat, 0 };
static char *p_vx[] = { p_a0, p_ax, p_pat, 0 };
static const char *p_cmds[MAUX_PCB_MAX];

static void p_capture(const unsigned char *q, size_t n)
{
    ++p_writes;
    if (p_len < sizeof p_out) {
        size_t room = sizeof p_out - (size_t)p_len;
        memcpy(p_out + (size_t)p_len, q, n < room ? n : room);
    }
    p_len += n;
}

ssize_t write(int fd, const void *p, size_t n)
{
    (void)fd;
    p_capture((const unsigned char *)p, n);
    return (ssize_t)n;
}

ssize_t read(int fd, void *p, size_t n)
{
    (void)fd; (void)p; (void)n;
    return 0;
}

int getpid(void) { return 200; }

int maux_pstat(unsigned char slot, struct maux_pstat *out)
{
    if (slot >= MAUX_PCB_MAX)
        return -1;
    memset(out, 0, sizeof *out);
    if (!p_cmds[slot]) {
        out->state = MAUX_PCB_UNUSED;
        return 0;
    }
    out->state = 1;
    out->pid = (unsigned char)(40 + slot);
    return 0;
}

int maux_pstat_cmd(unsigned char slot, char *buf, unsigned cap)
{
    const char *s;
    unsigned i = 0;
    if (slot >= MAUX_PCB_MAX || !p_cmds[slot])
        return -1;
    s = p_cmds[slot];
    while (s[i] && i + 1 < cap) {
        buf[i] = s[i];
        ++i;
    }
    buf[i] = 0;
    return 0;
}

static void p_workload(unsigned rounds)
{
    unsigned r;
    int i;
    if (!p_cmds[1]) {
        p_cmds[1] = "/usr/bin/needle-svc -f";
        p_cmds[2] = "needle";
        p_cmds[3] = "/bin/sh needle";
        p_cmds[4] = "othertool";
        p_cmds[5] = "NEEDLE";
        p_cmds[6] = "/usr/sbin/haystack";
        p_cmds[7] = "needleworker --fast";
        p_cmds[8] = "sleep 100";
        p_cmds[9] = "/opt/needle/bin/run";
        for (i = 10; i < 40; ++i)
            p_cmds[i] = (i % 3 == 0) ? "/usr/bin/needle-d"
                        : (i % 3 == 1) ? "daemon" : "myneedleapp";
        p_cmds[40] = "init";
        p_cmds[41] = "pgrep needle";
    }
    for (r = 0; r < rounds; ++r) {
        char **v = (r % 3 == 0) ? p_vl : ((r % 3 == 1) ? p_vf : p_vx);
        p_ret += (unsigned long)(pgrep_prod_main(3, v) == 0);
    }
    p_sink = p_out;
    __asm__ volatile("" ::: "memory");
    if (p_len)
        p_ret += (unsigned long)p_sink[(p_len < sizeof p_out ? p_len : sizeof p_out) - 1];
}
""", [])

# -------------------------------------------------- wall (A2-1792) -----
WORKLOADS['wall'] = ("""
#include <unistd.h>
#include <pwd.h>
#include <kstat.h>

static unsigned char w_out[8192];
static volatile unsigned char *w_sink;
static unsigned char w_fix[512];
static unsigned char w_utmp[64];
static unsigned long w_len, w_fixlen, w_pos, w_upos, w_writes, w_reads, w_ret;
static char w_a0[] = "wall";
static char *w_v[] = { w_a0, 0 };
static struct passwd w_pw;

static void w_capture(const unsigned char *q, size_t n)
{
    ++w_writes;
    if (w_len < sizeof w_out) {
        size_t room = sizeof w_out - (size_t)w_len;
        memcpy(w_out + (size_t)w_len, q, n < room ? n : room);
    }
    w_len += n;
}

ssize_t write(int fd, const void *p, size_t n)
{
    (void)fd;
    w_capture((const unsigned char *)p, n);
    return (ssize_t)n;
}

ssize_t read(int fd, void *p, size_t n)
{
    unsigned char *q = (unsigned char *)p;
    ++w_reads;
    if (fd == 42) {
        size_t avail = sizeof w_utmp - (size_t)w_upos;
        if (n > avail)
            n = avail;
        memcpy(q, w_utmp + w_upos, n);
        w_upos += n;
        return (ssize_t)n;
    }
    if (w_pos >= w_fixlen)
        return 0;
    {
        size_t avail = (size_t)(w_fixlen - w_pos);
        if (n > avail)
            n = avail;
        memcpy(q, w_fix + w_pos, n);
        w_pos += n;
        return (ssize_t)n;
    }
}

int open(const char *path, int flags, ...)
{
    (void)path; (void)flags;
    w_upos = 0;
    return 42;
}

int close(int fd) { (void)fd; return 0; }

uid_t getuid(void) { return 0; }

struct passwd *getpwuid(uid_t uid)
{
    (void)uid;
    memset(&w_pw, 0, sizeof w_pw);
    w_pw.pw_name = "root";
    return &w_pw;
}

int maux_fdstat(int fd) { (void)fd; return 0x80; }

int maux_pstat(unsigned char slot, struct maux_pstat *out)
{
    (void)slot;
    memset(out, 0, sizeof *out);
    out->state = 1;
    out->pid = 50;
    return 0;
}

static void w_workload(unsigned rounds)
{
    unsigned r;
    unsigned long p = 0, st = 987654321UL;
    if (!w_fixlen) {
        struct utmp_ent e;
        while (p < 300) {
            unsigned j, ll = 10u + (unsigned char)(st >> 8) % 30u;
            st = st * 1103515245u + 12345UL;
            for (j = 0; j < ll && p < 300; ++j) {
                st = st * 1103515245u + 12345UL;
                w_fix[p++] = (unsigned char)('a' + (unsigned char)(st >> 16) % 26u);
            }
            if (p < 300)
                w_fix[p++] = '\\n';
        }
        w_fixlen = p;
        memset(&e, 0, sizeof e);
        e.type = 1; e.pid = 50;
        strcpy(e.line, "tty2");
        strcpy(e.user, "alice");
        ut_encode(&e, w_utmp);
        memset(&e, 0, sizeof e);
        e.type = 1; e.pid = 51;
        strcpy(e.line, "tty3");
        strcpy(e.user, "bob");
        e.nomsg = 1;
        ut_encode(&e, w_utmp + 32);
    }
    for (r = 0; r < rounds; ++r) {
        w_pos = 0;
        w_ret += (unsigned long)(wall_prod_main(1, w_v) == 0);
    }
    w_sink = w_out;
    __asm__ volatile("" ::: "memory");
    if (w_len)
        w_ret += (unsigned long)w_sink[(w_len < sizeof w_out ? w_len : sizeof w_out) - 1];
}
""", [])


# ------------------------------------------------ unzx02 (A2-1795) -----
WORKLOADS['unzx02'] = ("""
#include <unistd.h>

static unsigned char z_out[8192];
static volatile unsigned char *z_sink;
static const unsigned char z_fix[] = {
187,75,116,104,101,32,113,117,105,99,107,32,98,114,111,119,
110,32,110,101,101,100,108,36,212,106,117,109,112,115,32,111,
118,101,114,32,67,189,108,97,122,121,32,104,97,121,115,116,
97,21,82,46,84,107,186,14,100,236,59,102,176,104,238,195,
106,187,14,108,236,59,110,176,112,238,195,114,187,14,116,236,
59,118,176,120,238,199,122,159,123,255,121,123,255,247,159,123,
255,121,123,255,247,159,123,255,121,123,255,247,159,123,255,121,
123,255,247,159,123,255,121,123,255,247,159,123,255,121,123,255,
247,158,123,241,120,123,1,231,155,39,181,105,186,154,170,160,
};
static unsigned long z_len, z_pos, z_puts, z_ret;

static int z_get(void *ctx)
{
    (void)ctx;
    return z_pos < sizeof z_fix ? z_fix[z_pos++] : -1;
}

static int z_put(void *ctx, unsigned char c)
{
    (void)ctx;
    ++z_puts;
    if (z_len < sizeof z_out)
        z_out[z_len] = c;
    ++z_len;
    return 0;
}

static void u_workload(unsigned rounds)
{
    unsigned r;
    static struct uz z;
    z.get = z_get;
    z.put = z_put;
    z.ctx = 0;
    for (r = 0; r < rounds; ++r) {
        long n;
        z_pos = 0;
        n = uz_decode(&z);
        z_ret += (unsigned long)(n < 0 ? 999999UL : n);
    }
    z_sink = z_out;
    __asm__ volatile("" ::: "memory");
    if (z_len)
        z_ret += (unsigned long)z_sink[(z_len < sizeof z_out ? z_len : sizeof z_out) - 1];
}
""", [])


# ------------------------------------------------- fatcp (A2-1797) -----
WORKLOADS['fatcp'] = ("""
#include <unistd.h>

static unsigned char a_out[16384];
static volatile unsigned char *a_sink;
static unsigned long a_len, a_pos, a_writes, a_reads, a_ret;
static unsigned char a_tmp[512];
static char a_a0[] = "fatcp", a_ls[] = "ls", a_cat[] = "cat", a_img[] = "img";
static char a_big[] = "BIGFILE.BIN", a_sub[] = "SUB", a_inner[] = "SUB/INNER.BIN";
static char *a_vls[] = { a_a0, a_ls, a_img, 0 };
static char *a_vsub[] = { a_a0, a_ls, a_img, a_sub, 0 };
static char *a_vcat[] = { a_a0, a_cat, a_img, a_big, 0 };
static char *a_vinner[] = { a_a0, a_cat, a_img, a_inner, 0 };

static void a_capture(const unsigned char *q, size_t n)
{
    ++a_writes;
    if (a_len < sizeof a_out) {
        size_t room = sizeof a_out - (size_t)a_len;
        memcpy(a_out + (size_t)a_len, q, n < room ? n : room);
    }
    a_len += n;
}

ssize_t write(int fd, const void *p, size_t n)
{
    (void)fd;
    a_capture((const unsigned char *)p, n);
    return (ssize_t)n;
}

static void a_ent(unsigned char *o, unsigned slot, const char *nm, const char *ex,
                  unsigned attr, unsigned clus, unsigned long size)
{
    unsigned char *e = o + slot * 32;
    unsigned i;
    for (i = 0; i < 8; ++i)
        e[i] = (unsigned char)(nm[i] ? nm[i] : ' ');
    for (i = 0; i < 3; ++i)
        e[8 + i] = (unsigned char)(ex[i] ? ex[i] : ' ');
    e[11] = (unsigned char)attr;
    e[26] = (unsigned char)clus;
    e[27] = (unsigned char)(clus >> 8);
    e[28] = (unsigned char)size;
    e[29] = (unsigned char)(size >> 8);
    e[30] = (unsigned char)(size >> 16);
    e[31] = (unsigned char)(size >> 24);
}

/* Procedural FAT16 image: BPB sector 0 (spc=1, reserved=1, 1 FAT of 32
 * sectors, 512 root entries = 32 sectors, 4100 clusters, dsk=4165).
 * data_lba=65. HELLO chain 2..11, BIGFILE chain 100..299, SUB dir at
 * cluster 20, INNER chain 30..31, README cluster 40. */
static void a_sector(unsigned long lba, unsigned char *o)
{
    unsigned i;
    for (i = 0; i < 512; ++i)
        o[i] = 0;
    if (lba == 0) {
        o[11] = 0; o[12] = 2;         /* 512 bps */
        o[13] = 1;                    /* spc */
        o[14] = 1;                    /* reserved */
        o[16] = 1;                    /* nfats */
        o[17] = 0; o[18] = 2;         /* 512 root ents */
        o[19] = 0x45; o[20] = 0x10;   /* 4165 sectors */
        o[22] = 32;                   /* fatsz16 */
        return;
    }
    if (lba >= 1 && lba <= 32) {
        unsigned base = (unsigned)(lba - 1) * 256u;
        for (i = 0; i < 256; ++i) {
            unsigned c = base + i, v = 0;
            if (c >= 2 && c < 11) v = c + 1;
            else if (c == 11) v = 0xFFFF;
            else if (c >= 100 && c < 299) v = c + 1;
            else if (c == 299) v = 0xFFFF;
            else if (c == 30) v = 31;
            else if (c == 31 || c == 40 || c == 20) v = 0xFFFF;
            o[i * 2] = (unsigned char)v;
            o[i * 2 + 1] = (unsigned char)(v >> 8);
        }
        return;
    }
    if (lba == 33) {
        a_ent(o, 0, "LONGFI~1", "", 0x0F, 0, 0);
        a_ent(o, 1, "ELETED", "TXT", 0x20, 5, 100);
        o[32] = 0xE5;
        a_ent(o, 2, "HELLO", "TXT", 0x20, 2, 5000);
        a_ent(o, 3, "BIGFILE", "BIN", 0x20, 100, 100000);
        a_ent(o, 4, "SUB", "", 0x10, 20, 0);
        a_ent(o, 5, "README", "TXT", 0x20, 40, 300);
        return;
    }
    if (lba == 83) {                  /* SUB directory sector (cluster 20) */
        a_ent(o, 0, ".", "", 0x10, 20, 0);
        a_ent(o, 1, "..", "", 0x10, 0, 0);
        a_ent(o, 2, "INNER", "BIN", 0x20, 30, 700);
        return;
    }
    if (lba >= 65) {                  /* data */
        for (i = 0; i < 512; ++i)
            o[i] = (unsigned char)((lba * 3u + i) & 0xFFu);
    }
}

ssize_t read(int fd, void *p, size_t n)
{
    unsigned char *q = (unsigned char *)p;
    (void)fd;
    ++a_reads;
    while (n) {
        unsigned long lba = a_pos / 512u;
        unsigned off = (unsigned)(a_pos % 512u);
        unsigned take = 512u - off;
        if (take > n)
            take = (unsigned)n;
        a_sector(lba, a_tmp);
        memcpy(q, a_tmp + off, take);
        q += take;
        a_pos += take;
        n -= take;
    }
    return (ssize_t)(q - (unsigned char *)p);
}

long lseek(int fd, long off, int whence)
{
    (void)fd;
    if (whence == 0)
        a_pos = (unsigned long)off;
    return (long)a_pos;
}

int open(const char *path, int flags, ...)
{
    (void)path; (void)flags;
    a_pos = 0;
    return 42;
}

int close(int fd) { (void)fd; return 0; }

static void f_workload(unsigned rounds)
{
    unsigned r;
    for (r = 0; r < rounds; ++r) {
        int rc;
        switch (r & 3) {
        case 0: rc = fatcp_prod_main(3, a_vls); break;
        case 1: rc = fatcp_prod_main(4, a_vsub); break;
        case 2: rc = fatcp_prod_main(4, a_vcat); break;
        default: rc = fatcp_prod_main(4, a_vinner); break;
        }
        a_ret += (unsigned long)(rc == 0);
    }
    a_sink = a_out;
    __asm__ volatile("" ::: "memory");
    if (a_len)
        a_ret += (unsigned long)a_sink[(a_len < sizeof a_out ? a_len : sizeof a_out) - 1];
}
""", [])

# ----------------------------------------------- dos33cp (A2-1797) -----
WORKLOADS['dos33cp'] = ("""
#include <unistd.h>

static unsigned char o_out[16384];
static volatile unsigned char *o_sink;
static unsigned long o_len, o_pos, o_writes, o_reads, o_ret;
static unsigned char o_tmp[256];
static char o_a0[] = "dos33cp", o_l[] = "-l", o_x[] = "-x", o_img[] = "img";
static char o_big[] = "BIGONE", o_dst[] = "out";
static char *o_vl[] = { o_a0, o_l, o_img, 0 };
static char *o_vx[] = { o_a0, o_x, o_img, o_big, o_dst, 0 };

static void o_capture(const unsigned char *q, size_t n)
{
    ++o_writes;
    if (o_len < sizeof o_out) {
        size_t room = sizeof o_out - (size_t)o_len;
        memcpy(o_out + (size_t)o_len, q, n < room ? n : room);
    }
    o_len += n;
}

ssize_t write(int fd, const void *p, size_t n)
{
    (void)fd;
    o_capture((const unsigned char *)p, n);
    return (ssize_t)n;
}

static void o_ent(unsigned char *o, unsigned slot, unsigned ts_t, unsigned ts_s,
                  unsigned type, const char *nm, unsigned len_secs)
{
    unsigned char *e = o + 11 + slot * 35;
    unsigned i, n = 0;
    e[0] = (unsigned char)ts_t;
    e[1] = (unsigned char)ts_s;
    e[2] = (unsigned char)type;
    while (nm[n] && n < 30) { e[3 + n] = (unsigned char)nm[n]; ++n; }
    for (i = n; i < 30; ++i)
        e[3 + i] = ' ';
    e[33] = (unsigned char)(len_secs * 256u);
    e[34] = (unsigned char)((len_secs * 256u) >> 8);
}

/* Procedural DOS 3.3 image: VTOC (17,0); catalog chain (17,14)..(17,5)
 * with 7 entries per sector (70 files; entry 0 = BIGONE at TS (10,0));
 * BIGONE T/S lists at (10,0)->(9,0) spanning 200 data sectors. */
static void o_sector(unsigned t, unsigned s, unsigned char *o)
{
    unsigned i;
    for (i = 0; i < 256; ++i)
        o[i] = 0;
    if (t == 17 && s == 0) {
        o[1] = 17; o[2] = 14;
        o[0x34] = 35; o[0x35] = 16; o[0x36] = 0; o[0x37] = 1;
        return;
    }
    if (t == 10 && s == 0) {
        for (i = 0; i < 122; ++i) {
            unsigned L = 100 + i;
            o[12 + i * 2] = (unsigned char)(L / 16);
            o[13 + i * 2] = (unsigned char)(L % 16);
        }
        o[1] = 9; o[2] = 0; o[5] = 0; o[6] = 0;
        return;
    }
    if (t == 9 && s == 0) {
        for (i = 0; i < 78; ++i) {
            unsigned L = 222 + i;
            o[12 + i * 2] = (unsigned char)(L / 16);
            o[13 + i * 2] = (unsigned char)(L % 16);
        }
        o[1] = 0; o[2] = 0; o[5] = 122; o[6] = 0;
        return;
    }
    if (t == 17 && s >= 5 && s <= 14) {
        unsigned k = 14 - s;
        if (k < 9) { o[1] = 17; o[2] = (unsigned char)(s - 1); }
        for (i = 0; i < 7; ++i) {
            unsigned idx = k * 7 + i;
            char nm[16];
            unsigned j, v = idx;
            nm[0] = 'F'; nm[1] = 'I'; nm[2] = 'L'; nm[3] = 'E';
            nm[4] = (char)('0' + (v / 100) % 10);
            nm[5] = (char)('0' + (v / 10) % 10);
            nm[6] = (char)('0' + v % 10);
            nm[7] = 0;
            for (j = 0; nm[j]; ++j) {}
            if (idx == 0)
                o_ent(o, i, 10, 0, 0, "BIGONE", 200);
            else
                o_ent(o, i, 8, (unsigned)(idx % 16), idx % 6, nm, 1 + idx % 9);
        }
        return;
    }
    for (i = 0; i < 256; ++i)
        o[i] = (unsigned char)((t * 16u + s) * 5u + i);
}

ssize_t read(int fd, void *p, size_t n)
{
    unsigned char *q = (unsigned char *)p;
    (void)fd;
    ++o_reads;
    while (n) {
        unsigned long sec = o_pos / 256u;
        unsigned off = (unsigned)(o_pos % 256u);
        unsigned take = 256u - off;
        if (take > n)
            take = (unsigned)n;
        o_sector((unsigned)(sec / 16), (unsigned)(sec % 16), o_tmp);
        memcpy(q, o_tmp + off, take);
        q += take;
        o_pos += take;
        n -= take;
    }
    return (ssize_t)(q - (unsigned char *)p);
}

long lseek(int fd, long off, int whence)
{
    (void)fd;
    if (whence == 0)
        o_pos = (unsigned long)off;
    return (long)o_pos;
}

int open(const char *path, int flags, ...)
{
    (void)path; (void)flags;
    o_pos = 0;
    return 42;
}

int close(int fd) { (void)fd; return 0; }

static void d_workload(unsigned rounds)
{
    unsigned r;
    for (r = 0; r < rounds; ++r) {
        int rc = (r & 1) ? dos33cp_prod_main(5, o_vx) : dos33cp_prod_main(3, o_vl);
        o_ret += (unsigned long)(rc == 0);
    }
    o_sink = o_out;
    __asm__ volatile("" ::: "memory");
    if (o_len)
        o_ret += (unsigned long)o_sink[(o_len < sizeof o_out ? o_len : sizeof o_out) - 1];
}
""", [])

# ------------------------------------------------- pdcp (A2-1797) -------
WORKLOADS['pdcp'] = ("""
#include <unistd.h>
#include <string.h>

static unsigned char y_out[16384];
static volatile unsigned char *y_sink;
static unsigned long y_len, y_writes, y_reads, y_ret;
static unsigned char y_file[8192];
static pd_entry_t y_tab[40];
static unsigned y_ntab;
static char y_a0[] = "pdcp", y_ls[] = "ls", y_cat[] = "cat", y_img[] = "img";
static char y_big[] = "BIG.BIN", y_root[] = "/";
static char *y_vls[] = { y_a0, y_ls, y_img, y_root, 0 };
static char *y_vcat[] = { y_a0, y_cat, y_img, y_big, 0 };

static void y_capture(const unsigned char *q, size_t n)
{
    ++y_writes;
    if (y_len < sizeof y_out) {
        size_t room = sizeof y_out - (size_t)y_len;
        memcpy(y_out + (size_t)y_len, q, n < room ? n : room);
    }
    y_len += n;
}

ssize_t write(int fd, const void *p, size_t n)
{
    (void)fd;
    y_capture((const unsigned char *)p, n);
    return (ssize_t)n;
}

ssize_t read(int fd, void *p, size_t n)
{
    (void)fd; (void)p; (void)n;
    ++y_reads;
    return 0;
}

int open(const char *path, int flags, ...)
{
    (void)path; (void)flags;
    return 42;
}

int close(int fd) { (void)fd; return 0; }

static void y_filltab(void)
{
    unsigned i;
    if (y_ntab)
        return;
    for (i = 0; i < 40; ++i) {
        pd_entry_t *e = &y_tab[i];
        memset(e, 0, sizeof *e);
        if (i % 9 == 8) {
            e->storage_type = PD_ST_SUB;
            e->file_type = PD_FT_DIR;
            e->name[0] = 'D'; e->name[1] = 'I'; e->name[2] = 'R';
            e->name[3] = (char)('0' + i % 10); e->name[4] = 0;
            e->eof = 0;
        } else {
            char *nm = e->name;
            nm[0] = 'F'; nm[1] = 'I'; nm[2] = 'L'; nm[3] = 'E';
            nm[4] = (char)('0' + (i / 10) % 10);
            nm[5] = (char)('0' + i % 10);
            nm[6] = 0;
            e->storage_type = PD_ST_SEED;
            e->file_type = (i % 3 == 0) ? PD_FT_TXT : (i % 3 == 1) ? PD_FT_BIN : PD_FT_SYS;
            e->eof = (uint32_t)(i * 37 % 5000) + i;
            e->aux_type = (uint16_t)(0x0800 + i * 0x111);
        }
        e->key_block = (uint16_t)(100 + i);
        e->blocks_used = (uint16_t)(e->eof / 512 + 1);
    }
    strcpy(y_tab[39].name, "BIG.BIN");
    y_tab[39].storage_type = PD_ST_SAP;
    y_tab[39].file_type = PD_FT_BIN;
    y_tab[39].eof = 5000;
    y_tab[39].aux_type = 0x2000;
    y_ntab = 40;
}

int pd_mount(pd_fs_t *fs, pd_read_blk512_fn rfn, void *ctx, uint32_t dev_blocks)
{
    (void)rfn; (void)ctx; (void)dev_blocks;
    memset(fs, 0, sizeof *fs);
    strcpy(fs->volume, "TESTVOL");
    fs->volume_len = 7;
    y_filltab();
    return PD_OK;
}

int pd_root(pd_fs_t *fs, pd_entry_t *out)
{
    (void)fs;
    memset(out, 0, sizeof *out);
    out->storage_type = PD_ST_VOLHDR;
    strcpy(out->name, "TESTVOL");
    return PD_OK;
}

int pd_lookup(pd_fs_t *fs, const char *path, pd_entry_t *out)
{
    unsigned i;
    (void)fs;
    y_filltab();
    if (!strcmp(path, "/"))
        return pd_root(fs, out);
    for (i = 0; i < y_ntab; ++i) {
        if (!strcmp(y_tab[i].name, path)) {
            *out = y_tab[i];
            return PD_OK;
        }
    }
    return PD_ENOENT;
}

int pd_readdir(pd_fs_t *fs, const pd_entry_t *dir, uint32_t *pos, pd_entry_t *out)
{
    (void)fs; (void)dir;
    y_filltab();
    if (*pos >= y_ntab)
        return 0;
    *out = y_tab[(*pos)++];
    return 1;
}

int32_t pd_read(pd_fs_t *fs, const pd_entry_t *e, uint32_t offset, void *buf, uint32_t len)
{
    uint32_t i;
    (void)fs;
    if (offset >= e->eof)
        return 0;
    if (len > e->eof - offset)
        len = e->eof - offset;
    for (i = 0; i < len; ++i)
        ((unsigned char *)buf)[i] = (unsigned char)((offset + i) & 0xFFu);
    return (int32_t)len;
}

static void p_workload(unsigned rounds)
{
    unsigned r;
    for (r = 0; r < rounds; ++r) {
        int rc = (r & 1) ? pdcp_prod_main(4, y_vcat) : pdcp_prod_main(4, y_vls);
        y_ret += (unsigned long)(rc == 0);
    }
    y_sink = y_out;
    __asm__ volatile("" ::: "memory");
    if (y_len)
        y_ret += (unsigned long)y_sink[(y_len < sizeof y_out ? y_len : sizeof y_out) - 1];
}
""", ["-I", "os/maux/vfs"])


# --------------------------------------------------- who (A2-1800) -----
WORKLOADS['who'] = ("""
#include <unistd.h>
#include <kstat.h>

static unsigned char u_out[8192];
static volatile unsigned char *u_sink;
static unsigned char u_utmp[256];
static unsigned long u_len, u_upos, u_writes, u_reads, u_ret;

static void u_capture(const unsigned char *q, size_t n)
{
    ++u_writes;
    if (u_len < sizeof u_out) {
        size_t room = sizeof u_out - (size_t)u_len;
        memcpy(u_out + (size_t)u_len, q, n < room ? n : room);
    }
    u_len += n;
}

ssize_t write(int fd, const void *p, size_t n)
{
    (void)fd;
    u_capture((const unsigned char *)p, n);
    return (ssize_t)n;
}

ssize_t read(int fd, void *p, size_t n)
{
    unsigned char *q = (unsigned char *)p;
    (void)fd;
    ++u_reads;
    if (u_upos >= sizeof u_utmp)
        return 0;
    {
        size_t avail = sizeof u_utmp - (size_t)u_upos;
        if (n > avail)
            n = avail;
        memcpy(q, u_utmp + u_upos, n);
        u_upos += n;
        return (ssize_t)n;
    }
}

int open(const char *path, int flags, ...)
{
    (void)path; (void)flags;
    u_upos = 0;
    return 42;
}

int close(int fd) { (void)fd; return 0; }

int maux_pstat(unsigned char slot, struct maux_pstat *out)
{
    memset(out, 0, sizeof *out);
    if (slot == 3) { out->state = 1; out->pid = 50; out->parent = 1; }
    else if (slot == 7) { out->state = 1; out->pid = 52; out->parent = 1; }
    else if (slot == 9) { out->state = 1; out->pid = 55; out->parent = 1; }
    else if (slot == 11) { out->state = 1; out->pid = 99; out->parent = 1; }
    else out->state = 0;
    return 0;
}

int maux_kstat_proc(unsigned char slot, struct maux_kstat_proc *out)
{
    (void)slot; (void)out;
    return -1;
}

static void w_workload(unsigned rounds)
{
    unsigned r, i;
    static const char *users[8] = { "alice", "bob", "carol", "dave",
                                    "erin", "frank", "grace", "heidi" };
    if (!u_utmp[32]) {
        for (i = 0; i < 8; ++i) {
            struct utmp_ent e;
            memset(&e, 0, sizeof e);
            e.type = 1;
            e.pid = (unsigned char)(50 + i);
            e.line[0] = 't'; e.line[1] = 't'; e.line[2] = 'y';
            e.line[3] = (char)('1' + i);
            strcpy(e.user, users[i]);
            e.login = 1700000000UL + i * 3737UL;
            ut_encode(&e, u_utmp + i * 32);
        }
    }
    for (r = 0; r < rounds; ++r)
        u_ret += (unsigned long)(who_prod_main() == 0);
    u_sink = u_out;
    __asm__ volatile("" ::: "memory");
    if (u_len)
        u_ret += (unsigned long)u_sink[(u_len < sizeof u_out ? u_len : sizeof u_out) - 1];
}
""", [])

# ------------------------------------------------ lsslot (A2-1800) -----
WORKLOADS['lsslot'] = ("""
#include <unistd.h>
#include <kstat.h>

static unsigned char l_out[8192];
static volatile unsigned char *l_sink;
static unsigned long l_len, l_writes, l_reads, l_ret;
static char l_a0[] = "lsslot", l_av[] = "-v";
static char *l_vv[] = { l_a0, l_av, 0 };
static char *l_vp[] = { l_a0, 0 };

unsigned char lss_page[256];

void lss_read_page(unsigned char page)
{
    unsigned i;
    for (i = 0; i < 256; ++i)
        lss_page[i] = (unsigned char)(page ^ (i * 7u) ^ (i >> 3));
}

static void l_capture(const unsigned char *q, size_t n)
{
    ++l_writes;
    if (l_len < sizeof l_out) {
        size_t room = sizeof l_out - (size_t)l_len;
        memcpy(l_out + (size_t)l_len, q, n < room ? n : room);
    }
    l_len += n;
}

ssize_t write(int fd, const void *p, size_t n)
{
    (void)fd;
    l_capture((const unsigned char *)p, n);
    return (ssize_t)n;
}

ssize_t read(int fd, void *p, size_t n)
{
    (void)fd; (void)p; (void)n;
    ++l_reads;
    return 0;
}

int maux_kstat_sys(struct maux_kstat_sys *out)
{
    memset(out, 0, sizeof *out);
    out->banks_total = 128;
    out->banks_free = 96;
    return 0;
}

static void l_workload(unsigned rounds)
{
    unsigned r;
    for (r = 0; r < rounds; ++r) {
        int rc = (r & 1) ? lsslot_prod_main(2, l_vv) : lsslot_prod_main(1, l_vp);
        l_ret += (unsigned long)(rc == 0);
    }
    l_sink = l_out;
    __asm__ volatile("" ::: "memory");
    if (l_len)
        l_ret += (unsigned long)l_sink[(l_len < sizeof l_out ? l_len : sizeof l_out) - 1];
}
""", [])



# -------------------------------------------------- tr, cut, paste (A2-1816)
# The native text-pipeline trio (A2-1757/A2-1771) ported onto the A2-1809
# cycle-opt line.  Fixtures are ASCII so the decode fix is idempotent and the
# import and the audited build must emit identical streams.

def _arr(b):
    return ','.join(str(x) for x in b)

TR_IN = (b"the resilient 65C02 pipeline translates every byte! "
         b"0123456789 ABCDEFGHIJKLMNOPQRSTUVWXYZ\n" * 24)[:2048]
CUT_IN = b''.join((b"user%04d:%d:alpha:%s\n"
                   % (i, (i * 7) % 1000, b'x' * (i % 17 + 1)))
                  for i in range(96))[:2048]
PASTE_IN = b''.join(b"field %03d\n" % i for i in range(0, 2048 // 12))[:2048]
if PASTE_IN.count(b'\n') % 2:
    PASTE_IN = PASTE_IN[:PASTE_IN.rfind(b'\n')] + b'\n'

WORKLOADS['tr'] = ("""
#include <unistd.h>

static volatile unsigned char t_out[%d];
static const unsigned char t_in[] = {%s};
static unsigned long t_len, t_writes, t_reads, t_inpos, t_ret;

ssize_t read(int fd, void *p, size_t n)
{
    unsigned char *q = p;
    size_t i = 0;
    (void)fd;
    ++t_reads;
    while (i < n && t_inpos < sizeof t_in)
        q[i++] = t_in[t_inpos++];
    return (ssize_t)i;
}

ssize_t write(int fd, const void *p, size_t n)
{
    const unsigned char *q = p;
    size_t i;
    (void)fd;
    ++t_writes;
    for (i = 0; i < n; ++i) {
        if (t_len < sizeof t_out)
            t_out[t_len] = q[i];
        ++t_len;
    }
    return (ssize_t)n;
}

static char t_a0[] = "tr", t_a1[] = "a-z", t_a2[] = "A-Z";
static char *t_v1[] = { t_a0, t_a1, t_a2, 0 };

static void t_workload(unsigned rounds)
{
    (void)rounds;
    t_inpos = 0;
    t_ret += (unsigned long)tr_prod_main(3, t_v1);
}
""" % (8192, _arr(TR_IN)), [])

WORKLOADS['cut'] = ("""
#include <unistd.h>

static volatile unsigned char c_out[%d];
static const unsigned char c_in[] = {%s};
static unsigned long c_len, c_writes, c_reads, c_inpos, c_ret;

ssize_t read(int fd, void *p, size_t n)
{
    unsigned char *q = p;
    size_t i = 0;
    (void)fd;
    ++c_reads;
    while (i < n && c_inpos < sizeof c_in)
        q[i++] = c_in[c_inpos++];
    return (ssize_t)i;
}

ssize_t write(int fd, const void *p, size_t n)
{
    const unsigned char *q = p;
    size_t i;
    (void)fd;
    ++c_writes;
    for (i = 0; i < n; ++i) {
        if (c_len < sizeof c_out)
            c_out[c_len] = q[i];
        ++c_len;
    }
    return (ssize_t)n;
}

static char c_a0[] = "cut", c_ad[] = "-d:", c_af[] = "-f2";
static char *c_v1[] = { c_a0, c_ad, c_af, 0 };

static void c_workload(unsigned rounds)
{
    (void)rounds;
    c_inpos = 0;
    c_ret += (unsigned long)cut_prod_main(3, c_v1);
}
""" % (8192, _arr(CUT_IN)), [])

WORKLOADS['paste'] = ("""
#include <unistd.h>

static volatile unsigned char pa_out[%d];
static const unsigned char pa_in[] = {%s};
static unsigned long pa_len, pa_writes, pa_reads, pa_inpos, pa_ret;

ssize_t read(int fd, void *p, size_t n)
{
    unsigned char *q = p;
    size_t i = 0;
    (void)fd;
    ++pa_reads;
    while (i < n && pa_inpos < sizeof pa_in)
        q[i++] = pa_in[pa_inpos++];
    return (ssize_t)i;
}

ssize_t write(int fd, const void *p, size_t n)
{
    const unsigned char *q = p;
    size_t i;
    (void)fd;
    ++pa_writes;
    for (i = 0; i < n; ++i) {
        if (pa_len < sizeof pa_out)
            pa_out[pa_len] = q[i];
        ++pa_len;
    }
    return (ssize_t)n;
}

static char p_a0[] = "paste", p_ad[] = "-";
static char *p_v1[] = { p_a0, p_ad, p_ad, 0 };

static void p_workload(unsigned rounds)
{
    (void)rounds;
    pa_inpos = 0;
    pa_ret += (unsigned long)paste_prod_main(3, p_v1);
}
""" % (4096, _arr(PASTE_IN)), [])

# ------------------------------------------------------------- wc (A2-1831)
# The native wc port has no apps/maux twin at the base commit, so the
# baseline is the sbase port source built with the same workload
# (sbase_objects), exactly like A2-1771's original measurement.
WC_IN = (b"alpha bravo charlie delta echo foxtrot golf hotel india juliet\n"
         * 32)[:2048]

WORKLOADS['wc'] = ("""
#include <unistd.h>

static volatile unsigned char wc_out[%(out)d];
static const unsigned char wc_in[] = {%(in)s};
static unsigned long wc_len, wc_writes, wc_reads, wc_inpos, wc_ret;

ssize_t read(int fd, void *p, size_t n)
{
    unsigned char *q = p;
    size_t i = 0;
    (void)fd;
    ++wc_reads;
    while (i < n && wc_inpos < sizeof wc_in)
        q[i++] = wc_in[wc_inpos++];
    return (ssize_t)i;
}

ssize_t write(int fd, const void *p, size_t n)
{
    const unsigned char *q = p;
    size_t i;
    (void)fd;
    ++wc_writes;
    for (i = 0; i < n; ++i) {
        if (wc_len < sizeof wc_out)
            wc_out[wc_len] = q[i];
        ++wc_len;
    }
    return (ssize_t)n;
}

static char wc_a0[] = "wc", wc_al[] = "-l";
static char *wc_v1[] = { wc_a0, wc_al, 0 };

static void w_workload(unsigned rounds)
{
    (void)rounds;
    wc_inpos = 0;
    wc_ret += (unsigned long)wc_prod_main(2, wc_v1);
}
""" % {'out': 2048, 'in': _arr(WC_IN)}, [])

# --------------------------------------------------------- iostat (A2-1831)
# iostat reads SYS_KSTAT/SYS_DEVLIST and formats four rows per iteration;
# the workload stubs both calls with a deterministic counter ramp (the
# established lsblk/who pattern) and captures the stdout stream.
WORKLOADS['iostat'] = ("""
#include <unistd.h>
#include <kstat.h>

static volatile unsigned char io_out[%(out)d];
static volatile unsigned char *io_sink;
static unsigned long io_len, io_writes, io_ret;
static unsigned io_call;

ssize_t write(int fd, const void *p, size_t n)
{
    const unsigned char *q = p;
    size_t i;
    (void)fd;
    ++io_writes;
    for (i = 0; i < n; ++i) {
        if (io_len < sizeof io_out)
            io_out[io_len] = q[i];
        ++io_len;
    }
    return (ssize_t)n;
}

int maux_devlist(unsigned char *buf, unsigned maxn)
{
    if (maxn < 2) return 0;
    buf[0] = 0x61;  /* slot 6 drive 1 */
    buf[1] = 0x62;  /* slot 6 drive 2 */
    return 2;
}

int maux_kstat_sys(struct maux_kstat_sys *s)
{
    unsigned k = ++io_call;
    s->ticks = 3600UL * k;
    s->idle_ticks = 1800UL * k;
    s->kern_ticks = 600UL * k;
    s->switches = 10UL * k;
    s->syscalls = 100UL * k;
    s->mli_reads = 40UL * k;
    s->mli_writes = 20UL * k;
    s->pipe_reads = 7UL * k;
    s->pipe_writes = 5UL * k;
    s->spawns = 2; s->forks = 1;
    s->timer_mode = 1;
    s->banks_total = 32; s->banks_free = 24; s->banks_lazy = 3;
    s->pool_total = 8; s->pool_free = 5;
    s->oft_used = 6; s->oft_max = 16;
    s->pipes_used = 3; s->pipes_max = 12;
    return 0;
}

unsigned sleep(unsigned secs) { (void)secs; return 0; }

static char io_a0[] = "iostat", io_a1[] = "1", io_a2[] = "3";
static char *io_v1[] = { io_a0, io_a1, io_a2, 0 };

static void i_workload(unsigned rounds)
{
    unsigned r;
    for (r = 0; r < rounds; ++r) {
        io_call = 0;
        io_len = 0;
        io_ret += (unsigned long)iostat_prod_main(3, io_v1);
    }
    io_sink = io_out;
    __asm__ volatile("" ::: "memory");
    if (io_len) io_ret += (unsigned long)io_sink[(io_len < sizeof io_out ? io_len : sizeof io_out) - 1];
}
""" % {'out': 4096}, [])

DUMP = {'seq': ['s_len', 's_writes', 's_ret', 's_out'],
        'hexdump': ['h_len', 'h_writes', 'h_ret', 'h_out'],
        'cmp': ['c_len1', 'c_len2', 'c_reads', 'c_writes', 'c_ret', 'c_out1', 'c_out2'],
        'comm': ['m_len1', 'm_len2', 'm_reads', 'm_writes', 'm_ret', 'm_out1', 'm_out2'],
        'tr': ['t_len', 't_writes', 't_reads', 't_ret', 't_out'],
        'cut': ['c_len', 'c_writes', 'c_reads', 'c_ret', 'c_out'],
        'paste': ['pa_len', 'pa_writes', 'pa_reads', 'pa_ret', 'pa_out'],
        'tac': ['t_len', 't_writes', 't_ret', 't_out'],
        'base64': ['b_len', 'b_writes', 'b_ret', 'b_out'],
        'rgrep': ['g_len', 'g_writes', 'g_ret', 'g_out'],
        'du': ['d_len', 'd_writes', 'd_ret', 'd_out'],
        'bsort': ['o_len', 'o_writes', 'o_reads', 'o_ret', 'o_out'],
        'vmstat': ['v_len', 'v_writes', 'v_ret', 'v_out'],
        'jq': ['j_len', 'j_writes', 'j_ret', 'j_out'],
        'df': ['f_len', 'f_writes', 'f_ret', 'f_out'],
        'stat': ['q_len', 'q_writes', 'q_ret', 'q_out'],
        'lsx': ['x_len', 'x_writes', 'x_ret', 'x_out', 'x_lstats'],
        'tree': ['r_len', 'r_writes', 'r_ret', 'r_out'],
        'free': ['f_len', 'f_writes', 'f_ret', 'f_out'],
        'bc': ['c_len', 'c_writes', 'c_ret', 'c_out'],
        'lsblk': ['k_len', 'k_writes', 'k_ret', 'k_out'],
        'dmesg': ['m_len', 'm_writes', 'm_reads', 'm_ret', 'm_out'],
        'ed': ['e_len', 'e_writes', 'e_ret', 'e_out'],
        'pgrep': ['p_len', 'p_writes', 'p_ret', 'p_out'],
        'wall': ['w_len', 'w_writes', 'w_reads', 'w_ret', 'w_out'],
        'unzx02': ['z_len', 'z_puts', 'z_ret', 'z_out'],
        'fatcp': ['a_len', 'a_writes', 'a_reads', 'a_ret', 'a_out'],
        'dos33cp': ['o_len', 'o_writes', 'o_reads', 'o_ret', 'o_out'],
        'pdcp': ['y_len', 'y_writes', 'y_ret', 'y_out'],
        'who': ['u_len', 'u_writes', 'u_reads', 'u_ret', 'u_out'],
        'lsslot': ['l_len', 'l_writes', 'l_ret', 'l_out'],
        'tar': ['tt_len', 'tt_reads', 'tt_writes', 'tt_ret', 'tt_out'],
        'fsck': ['fk_ret', 'fk_zreads'],
        'pkill': ['p_len', 'p_writes', 'p_ret', 'p_kills', 'p_out'],
        'wc': ['wc_len', 'wc_writes', 'wc_reads', 'wc_ret', 'wc_out'],
        'iostat': ['io_len', 'io_writes', 'io_ret', 'io_out']}
# ------------------------------------------------- tar (A2-1809) -------
WORKLOADS['tar'] = ("""
#include <unistd.h>
#include <fcntl.h>
#include <sys/stat.h>

static unsigned char tt_out[8192];
static volatile unsigned char *tt_sink;
static unsigned long tt_len, tt_reads, tt_writes, tt_ret;
static unsigned long tt_pos;
static unsigned tt_sizes[42];
static unsigned tt_start[43];
static unsigned char tt_blk[512];
static char tt_a0[] = "tar", tt_at[] = "-t", tt_ax[] = "-x", tt_af[] = "-f", tt_arc[] = "arc", tt_f03[] = "F03";
static char *tt_vt[] = { tt_a0, tt_at, tt_af, tt_arc, 0 };
static char *tt_vx[] = { tt_a0, tt_ax, tt_af, tt_arc, 0 };
static char *tt_vxf[] = { tt_a0, tt_ax, tt_af, tt_arc, tt_f03, 0 };

static void tt_capture(const unsigned char *q, size_t n)
{
    ++tt_writes;
    if (tt_len < sizeof tt_out) {
        size_t room = sizeof tt_out - (size_t)tt_len;
        memcpy(tt_out + (size_t)tt_len, q, n < room ? n : room);
    }
    tt_len += n;
}

ssize_t write(int fd, const void *p, size_t n)
{
    (void)fd;
    tt_capture((const unsigned char *)p, n);
    return (ssize_t)n;
}

static void tt_oct(unsigned char *dst, unsigned width, unsigned long v)
{
    unsigned i = width;
    dst[--i] = 0;
    while (i > 0) {
        dst[--i] = (unsigned char)('0' + (v & 7UL));
        v >>= 3;
    }
}

static void tt_fill(unsigned blkno, unsigned char *b)
{
    unsigned m, rel, j;
    memset(b, 0, 512);
    if (blkno >= tt_start[42])
        return;
    m = 0;
    while (m < 41 && blkno >= tt_start[m + 1])
        ++m;
    rel = blkno - tt_start[m];
    if (rel == 0) {
        unsigned long sum = 0;
        if (m < 40) {
            b[0] = 'F';
            b[1] = (unsigned char)('0' + (m / 10));
            b[2] = (unsigned char)('0' + (m % 10));
        } else if (m == 40) {
            b[0] = 'D';
            b[1] = '1';
        } else {
            b[0] = 'F';
            b[1] = '4';
            b[2] = '1';
            b[345] = 'L';
            b[346] = 'O';
            b[347] = 'N';
            b[348] = 'G';
            b[349] = 'D';
            b[350] = 'I';
            b[351] = 'R';
        }
        tt_oct(b + 100, 8, m == 40 ? 0755UL : 0644UL);
        tt_oct(b + 124, 12, (unsigned long)tt_sizes[m]);
        b[156] = (unsigned char)(m == 40 ? '5' : '0');
        b[257] = 'u';
        b[258] = 's';
        b[259] = 't';
        b[260] = 'a';
        b[261] = 'r';
        for (j = 148; j < 156; ++j)
            b[j] = ' ';
        for (j = 0; j < 512; ++j)
            sum += b[j];
        tt_oct(b + 148, 8, sum);
    } else {
        for (j = 0; j < 512; ++j)
            b[j] = (unsigned char)(blkno * 31U + j * 7U + m);
    }
}

ssize_t read(int fd, void *p, size_t n)
{
    unsigned char *q = (unsigned char *)p;
    unsigned char *start = q;
    unsigned long total = (unsigned long)tt_start[42] * 512UL + 1024UL;
    ++tt_reads;
    if (fd != 42 || tt_pos >= total)
        return 0;
    if (n > total - tt_pos)
        n = (size_t)(total - tt_pos);
    while (n > 0) {
        unsigned blk = (unsigned)(tt_pos / 512UL);
        unsigned off = (unsigned)(tt_pos % 512UL);
        unsigned take = 512U - off;
        if (take > n)
            take = (unsigned)n;
        tt_fill(blk, tt_blk);
        memcpy(q, tt_blk + off, take);
        q += take;
        tt_pos += take;
        n -= take;
    }
    return (ssize_t)(q - start);
}

int open(const char *path, int flags, ...)
{
    (void)flags;
    if (path[0] == 'a' && path[1] == 'r' && path[2] == 'c') {
        tt_pos = 0;
        return 42;
    }
    return 43;
}

int close(int fd)
{
    (void)fd;
    return 0;
}

int mkdir(const char *p, ...)
{
    (void)p;
    return 0;
}

static void t_workload(unsigned rounds)
{
    unsigned r, m;
    unsigned long acc = 0;
    if (!tt_start[1]) {
        for (m = 0; m < 42; ++m) {
            tt_sizes[m] = (m < 40) ? (100U + (m * 137U) % 4900U)
                        : (m == 40 ? 0U : 317U);
            tt_start[m + 1] = tt_start[m] + 1U
                            + (tt_sizes[m] + 511U) / 512U;
        }
    }
    for (r = 0; r < rounds; ++r) {
        char **v = (r % 3 == 0) ? tt_vt : ((r % 3 == 1) ? tt_vx : tt_vxf);
        int argc = (r % 3 == 2) ? 5 : 4;
        acc += (unsigned long)(tar_prod_main(argc, v) == 0);
    }
    tt_ret += acc;
    tt_sink = tt_out;
    __asm__ volatile("" ::: "memory");
    if (tt_len)
        tt_ret += (unsigned long)tt_sink[(tt_len < sizeof tt_out ? tt_len : sizeof tt_out) - 1];
}
""", [])
# ------------------------------------------------ fsck (A2-1809) -------
WORKLOADS['fsck'] = ("""
#include <string.h>

static unsigned char fk_imap[1024];
static unsigned char fk_zmap[2048];
static unsigned char fk_sb[1024];
static unsigned long fk_ret, fk_zreads;
static int fk_ready;

static void fk_mark(unsigned char *m, unsigned bit)
{
    m[bit >> 3] |= (unsigned char)(1u << (bit & 7u));
}

static void fk_wr16(unsigned char *b, unsigned off, unsigned v)
{
    b[off] = (unsigned char)v;
    b[off + 1] = (unsigned char)(v >> 8);
}

static void fk_wr32(unsigned char *b, unsigned off, unsigned long v)
{
    b[off] = (unsigned char)v;
    b[off + 1] = (unsigned char)(v >> 8);
    b[off + 2] = (unsigned char)(v >> 16);
    b[off + 3] = (unsigned char)(v >> 24);
}

static void fk_markzone(unsigned z)
{
    fk_mark(fk_zmap, z - 261U + 1U);
}

static void fk_init(void)
{
    unsigned ino, z;
    memset(fk_imap, 0, sizeof fk_imap);
    memset(fk_zmap, 0, sizeof fk_zmap);
    memset(fk_sb, 0, sizeof fk_sb);
    fk_mark(fk_imap, 0);
    fk_mark(fk_imap, 1);
    fk_mark(fk_imap, 2);
    for (ino = 3; ino <= 23; ++ino)
        fk_mark(fk_imap, ino);
    for (ino = 30; ino <= 39; ++ino)
        fk_mark(fk_imap, ino);
    fk_mark(fk_zmap, 0);
    fk_markzone(261);
    fk_markzone(262);
    for (ino = 3; ino <= 22; ++ino) {
        unsigned base = 300U + (ino - 3U) * 10U;
        for (z = 0; z < 5; ++z)
            fk_markzone(base + z);
    }
    for (ino = 30; ino <= 39; ++ino) {
        unsigned base = 600U + (ino - 30U) * 10U;
        for (z = 0; z < 3; ++z)
            fk_markzone(base + z);
    }
    for (z = 1000; z <= 1006; ++z)
        fk_markzone(z);
    fk_markzone(2000);
    for (z = 2001; z <= 2256; ++z)
        fk_markzone(z);
    fk_markzone(2999);
    fk_markzone(3000);
    for (z = 3001; z <= 3040; ++z)
        fk_markzone(z);
    fk_wr16(fk_sb, 0, 4096);
    fk_wr16(fk_sb, 4, 1);
    fk_wr16(fk_sb, 6, 2);
    fk_wr16(fk_sb, 8, 261);
    fk_wr16(fk_sb, 16, 0x2478);
    fk_wr16(fk_sb, 18, 1);
    fk_wr32(fk_sb, 20, 8192UL);
    fk_ready = 1;
}

static void fk_inode(unsigned ino, unsigned char *b)
{
    unsigned i;
    memset(b, 0, 64);
    if (ino == 1) {
        fk_wr16(b, 0, 0040755);
        fk_wr16(b, 2, 3);
        fk_wr32(b, 8, 4096UL);
        fk_wr32(b, 24, 261UL);
    } else if (ino == 2) {
        fk_wr16(b, 0, 0040755);
        fk_wr16(b, 2, 2);
        fk_wr32(b, 8, 1024UL);
        fk_wr32(b, 24, 262UL);
    } else if (ino >= 3 && ino <= 22) {
        unsigned base = 300U + (ino - 3U) * 10U;
        fk_wr16(b, 0, 0100644);
        fk_wr16(b, 2, 1);
        fk_wr32(b, 8, 5000UL);
        for (i = 0; i < 5; ++i)
            fk_wr32(b, 24 + 4 * i, (unsigned long)(base + i));
    } else if (ino == 23) {
        fk_wr16(b, 0, 0100644);
        fk_wr16(b, 2, 1);
        fk_wr32(b, 8, 309760UL);
        for (i = 0; i < 7; ++i)
            fk_wr32(b, 24 + 4 * i, (unsigned long)(1000U + i));
        fk_wr32(b, 24 + 28, 2000UL);
        fk_wr32(b, 24 + 32, 2999UL);
    } else if (ino >= 30 && ino <= 39) {
        unsigned base = 600U + (ino - 30U) * 10U;
        fk_wr16(b, 0, 0100644);
        fk_wr16(b, 2, 1);
        fk_wr32(b, 8, 2500UL);
        for (i = 0; i < 3; ++i)
            fk_wr32(b, 24 + 4 * i, (unsigned long)(base + i));
    }
}

static void fk_entry(unsigned char *b, unsigned idx, unsigned ino, const char *nm)
{
    unsigned i = 0;
    unsigned char *e = b + idx * 32U;
    memset(e, 0, 32);
    fk_wr16(e, 0, ino);
    while (nm[i]) {
        e[2 + i] = (unsigned char)nm[i];
        ++i;
    }
}

static int fk_rz(void *io, unsigned long zone, unsigned char *buf)
{
    unsigned slot, k;
    (void)io;
    ++fk_zreads;
    if (zone == 1) {
        memcpy(buf, fk_sb, 1024);
    } else if (zone == 2) {
        memcpy(buf, fk_imap, 1024);
    } else if (zone == 3) {
        memcpy(buf, fk_zmap, 1024);
    } else if (zone == 4) {
        memcpy(buf, fk_zmap + 1024, 1024);
    } else if (zone >= 5 && zone <= 260) {
        for (slot = 0; slot < 16; ++slot)
            fk_inode((unsigned)(zone - 5UL) * 16U + slot + 1U, buf + slot * 64U);
    } else if (zone == 261) {
        memset(buf, 0, 1024);
        fk_entry(buf, 0, 1, ".");
        fk_entry(buf, 1, 1, "..");
        fk_entry(buf, 2, 2, "SUB");
        for (k = 0; k < 20; ++k) {
            char nm[4];
            nm[0] = 'F';
            nm[1] = (unsigned char)('0' + (k + 1U) / 10U);
            nm[2] = (unsigned char)('0' + (k + 1U) % 10U);
            nm[3] = 0;
            fk_entry(buf, 3 + k, 3 + k, nm);
        }
        fk_entry(buf, 23, 23, "BIG");
    } else if (zone == 262) {
        memset(buf, 0, 1024);
        fk_entry(buf, 0, 2, ".");
        fk_entry(buf, 1, 1, "..");
        for (k = 0; k < 10; ++k) {
            char nm[4];
            nm[0] = 'S';
            nm[1] = (unsigned char)('0' + (k + 1U) / 10U);
            nm[2] = (unsigned char)('0' + (k + 1U) % 10U);
            nm[3] = 0;
            fk_entry(buf, 2 + k, 30 + k, nm);
        }
    } else if (zone == 2000) {
        for (k = 0; k < 256; ++k)
            fk_wr32(buf, k * 4U, (unsigned long)(2001U + k));
    } else if (zone == 2999) {
        memset(buf, 0, 1024);
        fk_wr32(buf, 0, 3000UL);
    } else if (zone == 3000) {
        memset(buf, 0, 1024);
        for (k = 0; k < 40; ++k)
            fk_wr32(buf, k * 4U, (unsigned long)(3001U + k));
    } else {
        memset(buf, 0xA5, 1024);
    }
    return 0;
}

static void f_workload(unsigned rounds)
{
    unsigned r;
    struct fsck_result out;
    if (!fk_ready)
        fk_init();
    for (r = 0; r < rounds; ++r) {
        fsck_run(&ctx, fk_rz, 0, fk_sb, &out);
        fk_ret += out.inodes_seen * 3UL + out.zones_used
                + (unsigned long)out.faults * 1000UL
                + (unsigned long)(out.mask ^ (out.mask >> 16));
    }
}
""", [])
# ----------------------------------------------- pkill (A2-1809) -------
WORKLOADS['pkill'] = ("""
#include <unistd.h>
#include <kstat.h>
#include <errno.h>

static unsigned char p_out[8192];
static volatile unsigned char *p_sink;
static unsigned long p_len, p_writes, p_ret, p_kills;
static char p_a0[] = "pkill", p_af[] = "-f", p_ax[] = "-x", p_a9[] = "-9";
static char p_pat[] = "svc1", p_patx[] = "svc12";
static char *p_v1[] = { p_a0, p_pat, 0 };
static char *p_vf[] = { p_a0, p_af, p_pat, 0 };
static char *p_vx[] = { p_a0, p_ax, p_patx, 0 };
static char *p_v9[] = { p_a0, p_a9, p_pat, 0 };
static const char *p_cmds[MAUX_PCB_MAX];
static char p_cmdbuf[28][16];

static void p_capture(const unsigned char *q, size_t n)
{
    ++p_writes;
    if (p_len < sizeof p_out) {
        size_t room = sizeof p_out - (size_t)p_len;
        memcpy(p_out + (size_t)p_len, q, n < room ? n : room);
    }
    p_len += n;
}

ssize_t write(int fd, const void *p, size_t n)
{
    (void)fd;
    p_capture((const unsigned char *)p, n);
    return (ssize_t)n;
}

ssize_t read(int fd, void *p, size_t n)
{
    (void)fd; (void)p; (void)n;
    return 0;
}

int getpid(void) { return 200; }

int kill(int pid, int sig)
{
    (void)sig;
    ++p_kills;
    if (pid == 52) {
        errno = 1;
        return -1;
    }
    return 0;
}

int maux_pstat(unsigned char slot, struct maux_pstat *out)
{
    if (slot >= MAUX_PCB_MAX)
        return -1;
    memset(out, 0, sizeof *out);
    if (!p_cmds[slot]) {
        out->state = MAUX_PCB_UNUSED;
        return 0;
    }
    out->state = 1;
    out->pid = (unsigned char)(40 + slot);
    return 0;
}

int maux_pstat_cmd(unsigned char slot, char *buf, unsigned cap)
{
    const char *s;
    unsigned i = 0;
    if (slot >= MAUX_PCB_MAX || !p_cmds[slot])
        return -1;
    s = p_cmds[slot];
    while (s[i] && i + 1 < cap) {
        buf[i] = s[i];
        ++i;
    }
    buf[i] = 0;
    return 0;
}

static void p_workload(unsigned rounds)
{
    unsigned r;
    int i;
    if (!p_cmds[1]) {
        for (i = 1; i <= 28; ++i) {
            char *b = p_cmdbuf[i - 1];
            b[0] = 's';
            b[1] = 'v';
            b[2] = 'c';
            b[3] = (unsigned char)('0' + i / 10);
            b[4] = (unsigned char)('0' + i % 10);
            b[5] = ' ';
            b[6] = '-';
            b[7] = '-';
            b[8] = 'o';
            b[9] = 'p';
            b[10] = 't';
            b[11] = 0;
            p_cmds[i] = b;
        }
        p_cmds[29] = "other --svc1";
        p_cmds[30] = "other --svc1";
        p_cmds[31] = "other --svc1";
        p_cmds[32] = "other --svc1";
    }
    for (r = 0; r < rounds; ++r) {
        char **v;
        int argc;
        switch (r % 4) {
        case 0: v = p_v1; argc = 2; break;
        case 1: v = p_vf; argc = 3; break;
        case 2: v = p_vx; argc = 3; break;
        default: v = p_v9; argc = 3; break;
        }
        p_ret += (unsigned long)(pkill_prod_main(argc, v) == 0);
    }
    p_kills += (unsigned long)(p_len & 1UL);
    p_sink = p_out;
    __asm__ volatile("" ::: "memory");
    if (p_len)
        p_ret += (unsigned long)p_sink[(p_len < sizeof p_out ? p_len : sizeof p_out) - 1];
}
""", [])

WORKLOADS['cmp'] = ("""
#include <unistd.h>

#define C_N 4096
static unsigned char c_fa[C_N], c_fb[C_N];
static unsigned char c_out1[4096];
static unsigned char c_out2[256];
static unsigned long c_len1, c_len2, c_reads, c_writes;
static volatile unsigned long c_ret;
static unsigned long c_oa, c_ob;

ssize_t read(int fd, void *p, size_t n)
{
    unsigned char *q = (unsigned char *)p;
    unsigned char *src;
    unsigned long *off;
    unsigned long i;

    ++c_reads;
    if (fd == 3) { src = c_fa; off = &c_oa; }
    else { src = c_fb; off = &c_ob; }
    if (*off >= C_N)
        return 0;
    if (n > C_N - *off)
        n = C_N - *off;
    for (i = 0; i < n; ++i)
        q[i] = src[*off + i];
    *off += n;
    return (ssize_t)n;
}

ssize_t write(int fd, const void *p, size_t n)
{
    const unsigned char *q = (const unsigned char *)p;
    unsigned char *dst = (fd == 1) ? c_out1 : c_out2;
    unsigned long *len = (fd == 1) ? &c_len1 : &c_len2;
    size_t i;

    ++c_writes;
    for (i = 0; i < n; ++i) {
        if (*len < ((fd == 1) ? sizeof c_out1 : sizeof c_out2))
            dst[*len] = q[i];
        ++*len;
    }
    return (ssize_t)n;
}

int open(const char *path, int flags, ...)
{
    (void)flags;
    if (path[0] == 'f' && path[1] == '1')
        return 3;
    if (path[0] == 'f' && path[1] == '2')
        return 4;
    return -1;
}

int close(int fd) { (void)fd; return 0; }

static void c_setup(void)
{
    unsigned i;
    unsigned long s = 0x1234;

    for (i = 0; i < C_N; ++i) {
        unsigned char v;

        s = s * 1103515245UL + 12345UL;
        /* decode-neutral bytes (A2-1839): the base revision predates the
         * A2-1782 maux text decode, so keep every byte < 0x80 with no CR;
         * otherwise the two revisions correctly disagree on line counts
         * and the A/B would measure semantics, not block I/O. */
        v = (unsigned char)((s >> 16) & 0x7F);
        c_fa[i] = (v == 0x0D) ? 0x2E : v;
    }
    for (i = 0; i < C_N; ++i)
        c_fb[i] = c_fa[i];
    c_fb[C_N - 1] ^= 0x01;      /* differ only at the last byte, so both
                                 * builds must read all 4096 bytes first */
}

static char *c_v[] = { "cmp", "f1", "f2", 0 };

static void c_workload(unsigned rounds)
{
    unsigned r;

    c_setup();
    for (r = 0; r < rounds; ++r) {
        c_oa = c_ob = 0;
        c_len1 = c_len2 = 0;
        c_ret += (unsigned long)cmp_prod_main(3, c_v);
    }
}
""" % {'out': OUT}, [])

WORKLOADS['comm'] = ("""
#include <unistd.h>

#define M_LINES 128
#define M_W 32
#define M_N (M_LINES * M_W)
static unsigned char m_fa[M_N], m_fb[M_N];
static unsigned long m_na, m_nb;
static unsigned char m_out1[8192];
static unsigned char m_out2[256];
static unsigned long m_len1, m_len2, m_reads, m_writes;
static volatile unsigned long m_ret;
static unsigned long m_oa, m_ob;

static unsigned m_line(unsigned char *dst, unsigned k, char col)
{
    unsigned i;

    if (k %% 3 == 1 && col == 'b')
        return 0;
    if (k %% 3 == 2 && col == 'a')
        return 0;
    dst[0] = (unsigned char)(k %% 3 == 0 ? 'c' : col);
    dst[1] = (unsigned char)('0' + (k / 100) %% 10);
    dst[2] = (unsigned char)('0' + (k / 10) %% 10);
    dst[3] = (unsigned char)('0' + k %% 10);
    for (i = 4; i < M_W - 1; ++i)
        dst[i] = (unsigned char)(' ' + ((k + i) %% 40));
    dst[M_W - 1] = 10;
    return M_W;
}

ssize_t read(int fd, void *p, size_t n)
{
    unsigned char *q = (unsigned char *)p;
    unsigned char *src;
    unsigned long *off, *len;
    unsigned long i;

    ++m_reads;
    if (fd == 3) { src = m_fa; off = &m_oa; len = &m_na; }
    else { src = m_fb; off = &m_ob; len = &m_nb; }
    if (*off >= *len)
        return 0;
    if (n > *len - *off)
        n = *len - *off;
    for (i = 0; i < n; ++i)
        q[i] = src[*off + i];
    *off += n;
    return (ssize_t)n;
}

ssize_t write(int fd, const void *p, size_t n)
{
    const unsigned char *q = (const unsigned char *)p;
    unsigned char *dst = (fd == 1) ? m_out1 : m_out2;
    unsigned long *len = (fd == 1) ? &m_len1 : &m_len2;
    size_t i;

    ++m_writes;
    for (i = 0; i < n; ++i) {
        if (*len < ((fd == 1) ? sizeof m_out1 : sizeof m_out2))
            dst[*len] = q[i];
        ++*len;
    }
    return (ssize_t)n;
}

int open(const char *path, int flags, ...)
{
    (void)flags;
    if (path[0] == 'f' && path[1] == '1')
        return 3;
    if (path[0] == 'f' && path[1] == '2')
        return 4;
    return -1;
}

int close(int fd) { (void)fd; return 0; }

static void m_setup(void)
{
    unsigned k;

    m_na = m_nb = 0;
    for (k = 0; k < M_LINES; ++k) {
        m_na += m_line(m_fa + m_na, k, 'a');
        m_nb += m_line(m_fb + m_nb, k, 'b');
    }
}

static char *m_v[] = { "comm", "f1", "f2", 0 };

static void c_workload(unsigned rounds)
{
    unsigned r;

    m_setup();
    for (r = 0; r < rounds; ++r) {
        m_oa = m_ob = 0;
        m_len1 = m_len2 = 0;
        m_ret += (unsigned long)comm_prod_main(3, m_v);
    }
}
""" % {'out': OUT}, [])

DUMP_SIZE = {'s_out': OUT, 'h_out': OUT, 'c_out1': 4096, 'c_out2': 256, 'm_out1': 8192, 'm_out2': 256, 't_out': 8192,
             'c_out': 8192, 'pa_out': 4096,
             'b_out': 8192, 'g_out': 6144, 'd_out': 8192,
             'o_out': 2048, 'v_out': 4096, 'j_out': 4096, 'f_out': 4096,
             'q_out': 4096, 'x_out': 8192, 'r_out': 4096, 'c_out': 8192,
             'k_out': 4096, 'm_out': 8192, 'e_out': 8192, 'p_out': 8192,
             'w_out': 8192, 'z_out': 8192, 'a_out': 16384,
             'o_out': 16384, 'y_out': 16384, 'u_out': 8192,
             'l_out': 8192, 'tt_out': 8192,
             'wc_out': 2048, 'io_out': 4096}


def symbols(elf):
    text = subprocess.check_output([NM, str(elf)], text=True)
    return {k: int(v, 16) for v, k in re.findall(r'^(\w+) \w (\w+)$', text, re.M)}


def snapshot_base_headers(base, tmp):
    """A2-1783: snapshot apps/maux/*.h from the base sha into tmp/base-headers
    and return the -iquote flag list for base builds.  Quote-includes in the
    base tool source (and its headers) then resolve to the BASE headers
    ahead of the working-tree -I apps/maux, so header-touching changes
    measure the true base-vs-new delta in one pass.  Angle includes are
    unaffected by -iquote, as intended."""
    dest = tmp / 'base-headers'
    dest.mkdir(parents=True, exist_ok=True)
    listing = subprocess.check_output(
        ['git', 'ls-tree', '--name-only', base, 'apps/maux/'],
        cwd=ROOT, text=True).splitlines()
    for path in listing:
        if path.endswith('.h'):
            text = subprocess.check_output(
                ['git', 'show', f'{base}:{path}'],
                cwd=ROOT, text=True)
            (dest / pathlib.Path(path).name).write_text(text)
    return ['-iquote', str(dest)]


SBASE_TOOLS = ('wc',)
SBASE_SHIM = '''/* A2-1771 baseline shim: libutf lowerrune.c/upperrune.c are generated with
 * `int` return types and do not build against the int32 Rune port patch, and
 * the libutf is*rune.c tables are not part of the port libutil.a.  The ASCII
 * predicates below are the C-locale ones; the bench fixtures are ASCII, so
 * the baseline keeps sbase's control flow and differs only in the class
 * table depth. */
#include <stdio.h>
#include "utf.h"
/* the emulator has no maux kernel, so the sbase mains' trailing
 * fshut()/fclose() would issue a real close() syscall and trap; the
 * output already left through the write() stub. */
int fclose(FILE *fp) { (void)fp; return 0; }
Rune tolowerrune(Rune r) { return (r >= 'A' && r <= 'Z') ? r + 32 : r; }
Rune toupperrune(Rune r) { return (r >= 'a' && r <= 'z') ? r - 32 : r; }
int islowerrune(Rune r) { return r >= 'a' && r <= 'z'; }
int isupperrune(Rune r) { return r >= 'A' && r <= 'Z'; }
int isalpharune(Rune r) { return islowerrune(r) || isupperrune(r); }
int isdigitrune(Rune r) { return r >= '0' && r <= '9'; }
int isalnumrune(Rune r) { return isalpharune(r) || isdigitrune(r); }
int isblankrune(Rune r) { return r == ' ' || r == '\\t'; }
int iscntrlrune(Rune r) { return r < 0x20 || r == 0x7F; }
int isgraphrune(Rune r) { return r > 0x20 && r < 0x7F; }
int isprintrune(Rune r) { return r >= 0x20 && r < 0x7F; }
int ispunctrune(Rune r) { return isgraphrune(r) && !isalnumrune(r); }
int isspacerune(Rune r) { return r == ' ' || (r >= '\\t' && r <= '\\r'); }
int isxdigitrune(Rune r) { return isdigitrune(r) || (tolowerrune(r) >= 'a' && tolowerrune(r) <= 'f'); }
'''


def sbase_objects(tool, tmp):
    """port-tree objects the sbase baseline needs on top of libutil.a"""
    lib = ROOT / 'build/ports/sbase/libutil.a'
    if not lib.exists():
        r = subprocess.run(['make', str(lib)], cwd=ROOT,
                           capture_output=True, text=True)
        if r.returncode != 0:
            sys.exit(f'sbase baseline: {lib} missing and make failed\n'
                     f'{r.stdout[-2000:]}\n{r.stderr[-2000:]}')
    src = ROOT / 'build/ports/sbase/src'
    shim = tmp / 'sbase_rune_shim.c'
    shim.write_text(SBASE_SHIM)
    return ['-I', 'build/ports/sbase/src', '-I', 'build/ports/sbase/src/libutf',
            str(shim), str(lib)]


def make_bench(tool, source_text, tmp, tag, extra=(), sbase=False):
    workload, flags = WORKLOADS[tool]
    body = (f'/* generated A2-1696 bench for {tool} */\n'
            f'#define main {tool}_prod_main\n'
            f'{source_text}\n'
            f'#undef main\n'
            f'{workload}\n'
            f'int main(void)\n{{\n'
            f'    {tool[0]}_workload({ROUNDS});\n'
            f'    __asm__ volatile("jmp $0780");\n'
            f'    return 0;\n}}\n')
    src = tmp / f'{tag}.c'
    src.write_text(body)
    out = tmp / f'{tag}.bin'
    args = ([CLANG] + list(flags) + list(extra))
    if sbase:
        args += sbase_objects(tool, tmp)
    args += ['-I', 'apps/maux', '-Wl,--allow-multiple-definition',
             '-Oz', '-o', str(out), str(src)]
    r = subprocess.run(args, cwd=ROOT, capture_output=True, text=True)
    if r.returncode != 0:
        sys.exit(f'{tool}: build failed\n{r.stdout}\n{r.stderr}')
    return out


def run(binary, tool, tmp):
    sym = symbols(str(binary) + '.elf')
    args = []
    for name in DUMP[tool]:
        args += ['--dump', f'main:0x{sym[name]:04X}:{DUMP_SIZE.get(name, 4)}']
    out = subprocess.check_output([
        str(EMU), '--load', f'main:0x800:{binary}', '--pc', '0x800',
        '--halt-pc', '0x780', '--max-cycles', '2000000000'] + args, text=True)
    m = re.search(r'HALT=HALT_PC cycles=(\d+)', out)
    if not m:
        sys.exit(f'{tool}: did not halt\n{out}')
    vals = []
    for name in DUMP[tool]:
        raw = re.search(rf'main:\$%04X: ([0-9a-fA-F ]+)' % sym[name], out)
        if raw is None:
            sys.exit(f'{tool}: no dump for {name}\n{out}')
        vals.append(bytes.fromhex(raw.group(1).replace(' ', '')))
    return int(m.group(1)), vals


def main():
    tools = ['seq', 'hexdump', 'tac', 'base64', 'rgrep', 'du',
             'tr', 'cut', 'paste', 'cmp', 'comm', 'wc', 'iostat',
             'bsort', 'vmstat', 'jq', 'df', 'stat', 'lsx', 'tree',
             'free', 'bc', 'lsblk', 'dmesg', 'ed', 'pgrep', 'wall', 'unzx02',
             'fatcp', 'dos33cp', 'pdcp', 'who', 'lsslot', 'tar', 'fsck',
             'pkill']
    if '--tools' in sys.argv:
        tools = sys.argv[sys.argv.index('--tools') + 1].split(',')
    base = sys.argv[sys.argv.index('--base') + 1] if '--base' in sys.argv else BASE
    global ROUNDS
    if '--rounds' in sys.argv:
        ROUNDS = int(sys.argv[sys.argv.index('--rounds') + 1])
    keep = '--keep' in sys.argv
    tmp = ROOT / 'build/a21696-bench'
    if tmp.exists():
        shutil.rmtree(tmp)
    tmp.mkdir(parents=True)
    rc = 0
    base_iquote = snapshot_base_headers(base, tmp)
    for tool in tools:
        src = f'apps/maux/{tool}.c'
        if tool in SBASE_TOOLS:
            # no apps/maux source at the base: the baseline is the sbase
            # port source built with the same workload (A2-1771 pattern).
            p = ROOT / 'build/ports/sbase/src' / f'{tool}.c'
            if not p.exists():
                sbase_objects(tool, tmp)   # triggers the make above
            base_src = p.read_text()
            b_bin = make_bench(tool, base_src, tmp, f'{tool}-base',
                               extra=base_iquote, sbase=True)
        else:
            base_src = subprocess.check_output(['git', 'show', f'{base}:{src}'],
                                               cwd=ROOT, text=True)
            b_bin = make_bench(tool, base_src, tmp, f'{tool}-base',
                               extra=base_iquote)
        new_src = (ROOT / src).read_text()
        n_bin = make_bench(tool, new_src, tmp, f'{tool}-new',
                           extra=NEW_FLAGS.get(tool, ()))
        b_cyc, b_v = run(b_bin, tool, tmp)
        n_cyc, n_v = run(n_bin, tool, tmp)
        names = DUMP[tool]
        # the emitted bytes (last dump) and the counters that describe the
        # stream (length, return values) must match; the call counter may
        # differ (that is the point of the exercise)
        br = dict(zip(names, b_v))
        nr = dict(zip(names, n_v))
        same = all(br[k] == nr[k] for k in names
                   if k not in ('s_writes', 'h_writes', 't_writes',
                                'b_writes', 'g_writes', 'd_writes',
                                'o_writes', 'v_writes', 'j_writes', 'f_writes', 'o_reads',
                                'q_writes', 'x_writes', 'x_lstats', 'r_writes', 'f_writes', 'c_writes',
                                'k_writes', 'm_writes', 'm_reads', 'e_writes',
                                'p_writes', 'w_writes', 'w_reads', 'z_puts', 'a_writes',
                                'a_reads', 'o_writes', 'o_reads', 'y_writes',
                                't_reads', 'c_writes', 'c_reads',
                                'pa_writes', 'pa_reads',
                                'y_reads', 'u_writes', 'u_reads', 'l_writes',
                                'l_reads', 'tt_reads', 'tt_writes',
                                'fk_zreads', 'p_kills', 'io_writes',
                                'wc_writes', 'wc_reads'))
        pct = 100.0 * (b_cyc - n_cyc) / b_cyc if b_cyc else 0.0
        print(f'{tool:7s} base={b_cyc:>12d} new={n_cyc:>12d} '
              f'delta={n_cyc - b_cyc:>+12d} ({pct:+6.1f}%) '
              f'output={"same" if same else "DIFFER"}')
        for k in names:
            if DUMP_SIZE.get(k):
                print(f'        {k:8s} {len(br[k])} B, '
                      f'{"same" if br[k] == nr[k] else "DIFFER"}')
            else:
                print(f'        {k:8s} base={int.from_bytes(br[k], "little"):>12d} '
                      f'new={int.from_bytes(nr[k], "little"):>12d}')
        if not same:
            rc = 1
    if not keep:
        shutil.rmtree(tmp, ignore_errors=True)
    return rc


if __name__ == '__main__':
    sys.exit(main())
