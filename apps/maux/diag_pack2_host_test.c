/* Host unit tests for the A2-653 diagnostic cores (pure C; no maux SDK):
 * the 6551 ACIA decoder, the RAM pattern engine, the blkbench rate maths,
 * and the blkbench temp-file exclusive create (POSIX open, same call).
 *
 *   gcc -std=c99 -Wall -Wextra -Werror -O2 -I apps/maux diag_pack2_host_test.c
 *
 * Needs symlink(2), so the POSIX level is pinned here rather than on every
 * compile line that builds this file.
 */
#define _POSIX_C_SOURCE 200809L
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "sscstat_core.h"
#include "ramtest_core.h"
#include "blkbench_core.h"
#include "host_tmpdir.h"           /* A2-1698 */

static int checks, fails;

static void check(int cond, const char *what)
{
    ++checks;
    if (!cond) {
        ++fails;
        printf("FAIL: %s\n", what);
    } else {
        printf("ok: %s\n", what);
    }
}

static void test_sscstat(void)
{
    char line[80];
    int n;

    check(ssc_baud(0x0E) == 9600, "ssc: control baud 14 is 9600");
    check(ssc_baud(0x0F) == 19200, "ssc: control baud 15 is 19200");
    check(ssc_baud(0x01) == 50, "ssc: control baud 1 is 50");
    check(ssc_baud(0x0E) == ssc_baud(0x1E), "ssc: baud ignores the upper control bits");
    check(ssc_baud(0x00) == 0, "ssc: baud index 0 is the external 16x clock");

    check(ssc_word_bits(0x00) == 8, "ssc: word length 00 is 8 bits");
    check(ssc_word_bits(0x20) == 7, "ssc: word length 01 is 7 bits");
    check(ssc_word_bits(0x40) == 6, "ssc: word length 10 is 6 bits");
    check(ssc_word_bits(0x60) == 5, "ssc: word length 11 is 5 bits");
    check(ssc_stop_bits(0x00) == 1, "ssc: one stop bit by default");
    check(ssc_stop_bits(0x80) == 2, "ssc: bit 7 selects two stop bits");
    check(strcmp(ssc_clock_src(0x10), "internal") == 0, "ssc: bit 4 selects the internal clock");
    check(strcmp(ssc_clock_src(0x00), "external") == 0, "ssc: bit 4 clear is the external clock");

    check(strcmp(ssc_parity(0x00), "disabled") == 0, "ssc: parity 000 is disabled");
    check(strcmp(ssc_parity(0x20), "disabled") == 0, "ssc: parity 001 is disabled");
    check(strcmp(ssc_parity(0x40), "odd") == 0, "ssc: parity 010 is odd");
    check(strcmp(ssc_parity(0x60), "even") == 0, "ssc: parity 011 is even");
    check(strcmp(ssc_parity(0x80), "reserved") == 0, "ssc: parity 100 is reserved");
    check(strcmp(ssc_parity(0xE0), "even") == 0, "ssc: parity 111 is even");

    n = ssc_fmt_control(0x1E, line, sizeof line);
    check(n > 0 && strcmp(line, "9600 baud, 8 data bits, 1 stop bit, internal clock") == 0,
          "ssc: control decode reads back exactly");
    n = ssc_fmt_control(0x0F, line, sizeof line);
    check(n > 0 && strcmp(line, "19200 baud, 8 data bits, 1 stop bit, external clock") == 0,
          "ssc: external clock control decode");
    n = ssc_fmt_control(0x80, line, sizeof line);
    check(n > 0 && strstr(line, "2 stop bits") != 0, "ssc: two stop bits appear in the decode");
    n = ssc_fmt_control(0x00, line, sizeof line);
    check(n > 0 && strstr(line, "external 16x clock") != 0,
          "ssc: baud index 0 decodes as the external 16x clock");

    n = ssc_fmt_command(0x01, line, sizeof line);
    check(n > 0 && strcmp(line, "DTR asserted, RxIRQ off, TxIRQ off, echo off, parity disabled") == 0,
          "ssc: command decode reads back exactly");
    n = ssc_fmt_command(0x6E, line, sizeof line);
    check(n > 0 && strcmp(line, "DTR not asserted, RxIRQ on, TxIRQ on, echo on, parity even") == 0,
          "ssc: all command bits set decode correctly");

    n = ssc_fmt_status(0x00, line, sizeof line);
    check(n > 0 && strcmp(line, "none") == 0, "ssc: a clear status register prints none");
    n = ssc_fmt_status(0x08, line, sizeof line);
    check(n > 0 && strcmp(line, "RDRF") == 0, "ssc: RDRF alone");
    n = ssc_fmt_status(0x10, line, sizeof line);
    check(n > 0 && strcmp(line, "TDRE") == 0, "ssc: TDRE alone");
    n = ssc_fmt_status(0x83, line, sizeof line);
    check(n > 0 && strcmp(line, "IRQ FRAM PERR") == 0, "ssc: error bits in datasheet order");
    n = ssc_fmt_status(0x7F, line, sizeof line);
    check(n > 0 && strcmp(line, "DSR DCD TDRE RDRF OVRN FRAM PERR") == 0,
          "ssc: every bit except IRQ, in datasheet order");
    n = ssc_fmt_status(0xFF, line, sizeof line);
    check(n > 0 && strcmp(line, "IRQ DSR DCD TDRE RDRF OVRN FRAM PERR") == 0,
          "ssc: all eight status bits decode");
}

/* --- A2-654 live-link safety: an accessor recorder proves which ACIA offsets
 *     the probe touches, without any I/O. --- */
struct rec {
    int reads[4];      /* per offset */
    int order[8];      /* offsets in call order */
    int n;
    unsigned char val[4];
};

static unsigned char rec_rd(void *ctx, int off)
{
    struct rec *r = (struct rec *)ctx;
    r->reads[off]++;
    r->order[r->n++] = off;
    return r->val[off];
}

static int rec_stats_ok(void *ctx, unsigned *a, unsigned *b, unsigned *c)
{
    (void)ctx;
    *a = 1; *b = 2; *c = 3;
    return 0;
}

static int rec_stats_fail(void *ctx, unsigned *a, unsigned *b, unsigned *c)
{
    (void)ctx; (void)a; (void)b; (void)c;
    return -1;
}

static void test_live_safe(void)
{
    struct rec r;
    struct ssc_probe p;
    int slot, want, force, used;

    memset(&r, 0, sizeof r);
    r.val[SSC_OFF_STATUS] = 0x88;
    r.val[SSC_OFF_COMMAND] = 0x0B;
    r.val[SSC_OFF_CONTROL] = 0x1E;

    ssc_probe_run(rec_rd, &r, 0, rec_stats_ok, NULL, &p);
    check(r.reads[SSC_OFF_DATA] == 0, "live: default mode never reads the receive register");
    check(r.reads[SSC_OFF_STATUS] == 0, "live: default mode never reads the status register");
    check(r.reads[SSC_OFF_COMMAND] == 1 && r.reads[SSC_OFF_CONTROL] == 1,
          "live: default mode reads exactly the two passive registers");
    check(r.n == 2 && r.order[0] == SSC_OFF_CONTROL && r.order[1] == SSC_OFF_COMMAND,
          "live: default mode reads control then command");
    check(p.have_status == 0, "live: default mode reports no status sample");
    check(p.command == 0x0B && p.control == 0x1E, "live: passive registers decoded");
    check(p.have_stats == 1 && p.irqs == 1 && p.overruns == 2 && p.drops == 3,
          "live: counters come from net_serial_stats");

    memset(&r, 0, sizeof r);
    r.val[SSC_OFF_STATUS] = 0x88;
    ssc_probe_run(rec_rd, &r, 1, rec_stats_ok, NULL, &p);
    check(r.reads[SSC_OFF_DATA] == 0, "live: even --raw-status never reads the receive register");
    check(r.reads[SSC_OFF_STATUS] == 1, "live: --raw-status reads status once");
    check(p.have_status == 1 && p.status == 0x88, "live: --raw-status records the sample");

    memset(&r, 0, sizeof r);
    ssc_probe_run(rec_rd, &r, 1, rec_stats_fail, NULL, &p);
    check(p.have_stats == 0, "live: a failing stats call leaves have_stats clear");

    check(ssc_status_allowed(0, 0) == 1, "live: passive default needs no confirmation");
    check(ssc_status_allowed(1, 0) == 0, "live: --raw-status alone is refused");
    check(ssc_status_allowed(1, 1) == 1, "live: --raw-status with --force is allowed");

    slot = 9; want = 0; force = 0;
    used = ssc_parse_arg("-s", "3", &slot, &want, &force);
    check(used == 2 && slot == 3, "arg: -s 3 selects slot 3");
    slot = 9;
    check(ssc_parse_arg("-s", "0", &slot, &want, &force) == -1 && slot == 9, "arg: -s 0 rejected");
    check(ssc_parse_arg("-s", "8", &slot, &want, &force) == -1, "arg: -s 8 rejected");
    check(ssc_parse_arg("-s", "12", &slot, &want, &force) == -1, "arg: -s 12 rejected");
    check(ssc_parse_arg("-s", NULL, &slot, &want, &force) == -1, "arg: -s without a value rejected");
    check(ssc_parse_arg("-s", "2x", &slot, &want, &force) == -1, "arg: -s 2x rejected");
    slot = 9; want = 0; force = 0;
    check(ssc_parse_arg("--raw-status", NULL, &slot, &want, &force) == 1 && want == 1,
          "arg: --raw-status sets the flag");
    check(ssc_parse_arg("--force", NULL, &slot, &want, &force) == 1 && force == 1,
          "arg: --force sets the flag");
    check(ssc_parse_arg("--bogus", NULL, &slot, &want, &force) == -1, "arg: unknown option rejected");
    check(ssc_parse_arg("path", NULL, &slot, &want, &force) == 0, "arg: a positional is not an option");
}

static void test_ramtest(void)
{
    unsigned char buf[1024];
    struct rt_fail r;
    char line[80];
    int i;

    memset(buf, 0xAA, sizeof buf);
    check(rt_verify(buf, sizeof buf, 0xAA, &r) == 1 && r.ok, "ram: verify accepts a uniform buffer");

    buf[3] = 0x55;
    check(rt_verify(buf, sizeof buf, 0xAA, &r) == 0 && !r.ok, "ram: verify reports the fault");
    check(r.ok == 0 && r.offset == 3, "ram: the failing offset is exact");
    check(r.expected == 0xAA && r.actual == 0x55, "ram: expected and actual bytes are exact");

    memset(buf, 0, sizeof buf);
    rt_walk(buf, sizeof buf, 0xAA, &r);
    check(r.ok, "ram: march AA on a clean buffer");
    rt_walk(buf, sizeof buf, 0x55, &r);
    check(r.ok, "ram: march 55 on a clean buffer");
    rt_checkerboard(buf, sizeof buf, &r);
    check(r.ok, "ram: checkerboard on a clean buffer");
    rt_addr_unique(buf, sizeof buf, &r);
    check(r.ok, "ram: address uniqueness on a clean buffer");

    for (i = 0; i < (int)sizeof buf; i++)
        buf[i] = 0;
    rt_addr_unique(buf, 257, &r);
    check(r.ok, "ram: address uniqueness across a non-aligned length");

    r.ok = 1; r.offset = 0x42; r.expected = 0xAA; r.actual = 0x55;
    rt_fmt("march", &r, line, sizeof line);
    check(strcmp(line, "march: OK") == 0, "ram: an OK result formats as OK");
    r.ok = 0;
    rt_fmt("address", &r, line, sizeof line);
    check(strcmp(line, "address: FAIL at 0x0042: expected AA, actual 55") == 0,
          "ram: a failure names the offset and both bytes");
}

static void test_blkbench(void)
{
    unsigned long v;
    char line[80];
    int n;

    check(bb_parse_u32("16", &v) == 1 && v == 16, "bb: parses a plain number");
    check(bb_parse_u32("007", &v) == 1 && v == 7, "bb: leading zeros are fine");
    check(bb_parse_u32("4096", &v) == 1 && v == 4096, "bb: parses the block-size cap");
    check(bb_parse_u32("", &v) == 0, "bb: rejects an empty value");
    check(bb_parse_u32("1x", &v) == 0, "bb: rejects a trailing letter");
    check(bb_parse_u32("x1", &v) == 0, "bb: rejects a leading letter");
    check(bb_parse_u32("-5", &v) == 0, "bb: rejects a negative value");
    check(bb_parse_u32("999999999", &v) == 0, "bb: rejects an oversized value");

    check(bb_bps(1024, 60) == 1024, "bb: 1 KiB in 60 ticks is 1024 B/s");
    check(bb_bps(1024, 30) == 2048, "bb: half the time doubles the rate");
    check(bb_bps(1024, 0) == 0, "bb: a zero tick delta reports 0 (no divide by zero)");
    check(bb_kibs(1024, 60) == 1, "bb: 1 KiB in 60 ticks is 1 KiB/s");
    check(bb_kibs(1024UL * 1024UL, 60) == 1024, "bb: 1 MiB in 60 ticks is 1024 KiB/s");
    check(bb_kibs(512, 60) == 0, "bb: a sub-KiB rate floors to 0 KiB/s");
    check(bb_kibs(1024, 0) == 0, "bb: a zero tick delta floors the KiB rate too");

    n = bb_fmt_secs(60, line, sizeof line);
    check(n > 0 && strcmp(line, "1.000 s") == 0, "bb: 60 ticks prints as 1.000 s");
    n = bb_fmt_secs(15, line, sizeof line);
    check(n > 0 && strcmp(line, "0.250 s") == 0, "bb: 15 ticks prints as 0.250 s");
    n = bb_fmt_secs(0, line, sizeof line);
    check(n > 0 && strcmp(line, "0.000 s") == 0, "bb: zero ticks prints as 0.000 s");

    n = bb_fmt_rate(1024, 60, line, sizeof line);
    check(n > 0 && strcmp(line, "1 KiB/s (1024 B/s)") == 0, "bb: rate string format");
    n = bb_fmt_rate(1024, 0, line, sizeof line);
    check(n > 0 && strcmp(line, "unmeasurable (0 ticks)") == 0,
          "bb: a zero tick delta is reported, not divided");

    {
        /* The refusal path: bb_open_tmp must never truncate. A pre-existing
         * file (and a symlink to one) fails with EEXIST, byte-identical
         * afterwards; a fresh path opens. Uses the pid so parallel runs do
         * not share names. */
        char victim[600], fresh[600], link[600], probe[16];
        int fd, rfd;
        ssize_t rn;

        snprintf(victim, sizeof victim, "%s/bb-refuse-%d.tmp", host_tmpdir(), (int)getpid());
        snprintf(fresh, sizeof fresh, "%s/bb-fresh-%d.tmp", host_tmpdir(), (int)getpid());
        snprintf(link, sizeof link, "%s/bb-link-%d.tmp", host_tmpdir(), (int)getpid());
        unlink(victim);
        unlink(fresh);
        unlink(link);

        fd = open(victim, O_WRONLY | O_CREAT | O_TRUNC, 0600);
        check(fd >= 0, "bb: refusal fixture created");
        if (fd >= 0) {
            const char keep[4] = { 'k', 'e', 'p', 't' };
            if (write(fd, keep, sizeof keep) == (ssize_t)sizeof keep)
                close(fd);
            else {
                close(fd);
                fd = -1;
            }
        }
        if (symlink(victim, link) != 0 && errno != EEXIST)
            fd = -1;
        check(fd >= 0, "bb: refusal fixtures ready");

        errno = 0;
        check(bb_open_tmp(victim) < 0 && errno == EEXIST,
              "bb: an existing temp file is refused with EEXIST");
        errno = 0;
        check(bb_open_tmp(link) < 0 && errno == EEXIST,
              "bb: a symlink to an existing file is refused with EEXIST");
        rfd = open(victim, O_RDONLY);
        rn = rfd >= 0 ? read(rfd, probe, sizeof probe) : -1;
        if (rfd >= 0)
            close(rfd);
        check(rn == 4 && memcmp(probe, "kept", 4) == 0,
              "bb: the refused file keeps its exact bytes");
        fd = bb_open_tmp(fresh);
        check(fd >= 0, "bb: a fresh temp path opens");
        if (fd >= 0)
            close(fd);
        unlink(victim);
        unlink(fresh);
        unlink(link);
    }
}

int main(void)
{
    test_sscstat();
    test_live_safe();
    test_ramtest();
    test_blkbench();
    printf("diag_pack2: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
