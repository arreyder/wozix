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

static void s_workload(unsigned rounds)
{
    unsigned r;
    for (r = 0; r < rounds; ++r) {
        s_ret += (unsigned long)seq_prod_main(3, s_v1);
        s_ret += (unsigned long)seq_prod_main(4, s_v2);
        s_ret += (unsigned long)seq_prod_main(5, s_v3);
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

int maux_kstat_sys(struct maux_kstat_sys *out)
{
    v_tick += 600UL;
    out->ticks = v_tick;
    out->idle_ticks = v_tick * 3UL / 4UL;
    out->kern_ticks = v_tick / 8UL;
    out->switches = v_tick * 2UL;
    out->syscalls = v_tick * 30UL;
    out->mli_reads = v_tick / 3UL;
    out->mli_writes = v_tick / 5UL;
    out->pipe_reads = v_tick / 11UL;
    out->pipe_writes = v_tick / 13UL;
    out->spawns = 12;
    out->forks = 34;
    out->timer_mode = 1;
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

static char v_a0[] = "vmstat", v_a1[] = "1", v_a2[] = "3";
static char *v_args[] = { v_a0, v_a1, v_a2, 0 };

static void v_workload(unsigned rounds)
{
    unsigned r;
    for (r = 0; r < rounds; ++r) {
        v_tick = 6000UL * (unsigned long)(r + 1);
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

DUMP = {'seq': ['s_len', 's_writes', 's_ret', 's_out'],
        'hexdump': ['h_len', 'h_writes', 'h_ret', 'h_out'],
        'tac': ['t_len', 't_writes', 't_ret', 't_out'],
        'base64': ['b_len', 'b_writes', 'b_ret', 'b_out'],
        'rgrep': ['g_len', 'g_writes', 'g_ret', 'g_out'],
        'du': ['d_len', 'd_writes', 'd_ret', 'd_out'],
        'bsort': ['o_len', 'o_writes', 'o_reads', 'o_ret', 'o_out'],
        'vmstat': ['v_len', 'v_writes', 'v_ret', 'v_out'],
        'jq': ['j_len', 'j_writes', 'j_ret', 'j_out'],
        'df': ['f_len', 'f_writes', 'f_ret', 'f_out']}
DUMP_SIZE = {'s_out': OUT, 'h_out': OUT, 't_out': 8192,
             'b_out': 8192, 'g_out': 6144, 'd_out': 8192,
             'o_out': 2048, 'v_out': 4096, 'j_out': 4096, 'f_out': 4096}


def symbols(elf):
    text = subprocess.check_output([NM, str(elf)], text=True)
    return {k: int(v, 16) for v, k in re.findall(r'^(\w+) \w (\w+)$', text, re.M)}


def make_bench(tool, source_text, tmp, tag, extra=()):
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
    args = ([CLANG] + list(flags) + list(extra) +
            ['-I', 'apps/maux', '-Wl,--allow-multiple-definition',
             '-Oz', '-o', str(out), str(src)])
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
             'bsort', 'vmstat', 'jq', 'df']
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
    for tool in tools:
        src = f'apps/maux/{tool}.c'
        base_src = subprocess.check_output(['git', 'show', f'{base}:{src}'],
                                           cwd=ROOT, text=True)
        new_src = (ROOT / src).read_text()
        b_bin = make_bench(tool, base_src, tmp, f'{tool}-base')
        n_bin = make_bench(tool, new_src, tmp, f'{tool}-new')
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
                                'o_writes', 'v_writes', 'j_writes', 'f_writes', 'o_reads'))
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
