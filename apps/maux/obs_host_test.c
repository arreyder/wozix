/* Host unit tests for the utime/iotop core (A2-631).
 *
 *   gcc -std=c99 -Wall -Wextra -Werror -O2 apps/maux/obs_host_test.c -o obs_host_test
 *
 * Pure C, no maux SDK: it links the same obs_core.h the two tools compile for
 * the 6502, so the arithmetic and the exact output text are covered here.
 */
#include <stdio.h>
#include <string.h>

#include "obs_core.h"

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

static int eqs(const char *got, const char *want, const char *what)
{
    if (strcmp(got, want) == 0) {
        check(1, what);
        return 1;
    }
    printf("FAIL: %s\n  got  [%s]\n  want [%s]\n", what, got, want);
    ++checks;
    ++fails;
    return 0;
}

static void test_delta_wrap(void)
{
    check(obs_delta(100, 40) == 60, "delta: plain");
    check(obs_delta(5, 0xFFFFFFFFu) == 6, "delta: across the 32-bit wrap");
    check(obs_delta(0xFFFFFFFEu, 1) == 0xFFFFFFFDu, "delta: near-full window");
    check(obs_delta(7, 7) == 0, "delta: same sample");
}

static void test_cpu_split(void)
{
    obs_cpu c;

    obs_cpu_split(60, 20, 10, &c);              /* one second */
    check(c.real_cs == 100, "cpu: real 1.00 s for 60 ticks");
    check(c.user_cs == 50, "cpu: user = busy - kern");
    check(c.sys_cs == 16, "cpu: sys = kern (16 cs)");
    check(c.idle_cs == 33, "cpu: idle (33 cs)");

    obs_cpu_split(0, 0, 0, &c);                 /* degenerate window */
    check(c.real_cs == 0 && c.user_cs == 0 && c.sys_cs == 0 && c.idle_cs == 0,
          "cpu: zero window is all zero");

    obs_cpu_split(10, 99, 99, &c);              /* corrupt sample: clamps */
    check(c.user_cs == 0 && c.idle_cs == 16, "cpu: corrupt sample clamps inside the window");
    check(c.sys_cs == 16, "cpu: corrupt kern clamps to the window (A2-640)");
}

static void test_fmt(void)
{
    char b[OBS_TIME_CAP];

    obs_fmt_u32(b, sizeof b, 0);
    check(strcmp(b, "0") == 0, "fmt u32: 0");
    obs_fmt_u32(b, sizeof b, 4294967295u);
    check(strcmp(b, "4294967295") == 0, "fmt u32: 2^32-1");
    obs_fmt_u32(b, 3, 12345);
    check(strlen(b) == 2 && b[2] == '\0', "fmt u32: truncates at cap");

    obs_fmt_cs(b, sizeof b, 0);
    check(strcmp(b, "0.00") == 0, "fmt cs: 0.00");
    obs_fmt_cs(b, sizeof b, 150);
    check(strcmp(b, "1.50") == 0, "fmt cs: 1.50");
    obs_fmt_cs(b, sizeof b, 9);
    check(strcmp(b, "0.09") == 0, "fmt cs: 0.09");
    obs_fmt_cs(b, sizeof b, 4294967295u);
    check(strcmp(b, "42949672.95") == 0, "fmt cs: full 32-bit range");
}

static void test_muldiv(void)
{
    check(obs_muldiv32(30, 6000, 60) == 3000, "muldiv: 30/60s -> 3000 cs");
    check(obs_muldiv32(5, 100, 0) == 0, "muldiv: zero divisor is 0");
    check(obs_muldiv32(0xFFFFFFFFu, 6000, 1) == 0xFFFFFFFFu, "muldiv: saturates");
}

static void test_rates(void)
{
    char b[OBS_TIME_CAP];

    obs_fmt_per_sec(b, sizeof b, 60, 60);        /* 60 ops in 60 ticks = 1 s */
    check(strcmp(b, "60.00") == 0, "rate: 60/one second");
    obs_fmt_per_sec(b, sizeof b, 60, 120);       /* same count over 2 s */
    check(strcmp(b, "30.00") == 0, "rate: 60 over 2 seconds");
    obs_fmt_per_sec(b, sizeof b, 123, 0);
    check(strcmp(b, "0.00") == 0, "rate: no ticks -> 0.00");

    obs_fmt_pct(b, sizeof b, 30, 60);
    check(strcmp(b, "50") == 0, "pct: 30/60");
    obs_fmt_pct(b, sizeof b, 300, 60);
    check(strcmp(b, "100") == 0, "pct: clamps at 100");
    obs_fmt_pct(b, sizeof b, 1, 0);
    check(strcmp(b, "0") == 0, "pct: no ticks -> 0");
}

static void test_parse(void)
{
    uint32_t v = 99;

    check(obs_parse_u32("0", &v) == 0 && v == 0, "parse: 0");
    check(obs_parse_u32("42", &v) == 0 && v == 42, "parse: 42");
    check(obs_parse_u32("4294967295", &v) == 0 && v == 4294967295u, "parse: 2^32-1");
    check(obs_parse_u32("", &v) != 0, "parse: empty rejected");
    check(obs_parse_u32("-1", &v) != 0, "parse: negative rejected");
    check(obs_parse_u32("1x", &v) != 0, "parse: trailing junk rejected");
    check(obs_parse_u32("4294967296", &v) != 0, "parse: overflow rejected");
    check(obs_parse_pos("0", &v) != 0, "parse: zero interval rejected");
    check(obs_parse_pos("2", &v) == 0 && v == 2, "parse: 2");
}

static void test_exit_code(void)
{
    check(obs_child_exit(0) == 0, "exit: 0");
    check(obs_child_exit(3) == 3, "exit: 3");
    check(obs_child_exit(0x82) == 130, "exit: SIGINT -> 130");
    check(obs_child_exit(0x89) == 137, "exit: SIGKILL -> 137");
}

static void test_utime_report(void)
{
    obs_snap a, b;
    char buf[512], expect[512];

    memset(&a, 0, sizeof a);
    memset(&b, 0, sizeof b);
    a.ticks = 1000; b.ticks = 1120;              /* 2.00 s */
    a.idle = 400;   b.idle = 440;                /* 0.67 s idle */
    a.kern = 100;   b.kern = 110;                /* 0.17 s sys */
    b.syscalls = 7; b.switches = 5;
    b.mli_reads = 3; b.mli_writes = 2;
    b.pipe_reads = 1; b.pipe_writes = 4;

    obs_utime_report(buf, sizeof buf, &a, &b, 120, 0);
    snprintf(expect, sizeof expect,
             "real 2.00  user 1.16  sys 0.16  idle 0.66  (120 ticks)\n"
             "syscalls 7  switches 5\n"
             "disk r/w 3/2  pipe r/w 1/4\n"
             "child 120 ticks  status 0\n");
    eqs(buf, expect, "utime report: exact text");

    /* A zero-length window must not divide by zero or print garbage. */
    obs_utime_report(buf, sizeof buf, &a, &a, 0, 3);
    check(strstr(buf, "real 0.00") != NULL, "utime report: zero window");
    check(strstr(buf, "status 3") != NULL, "utime report: carries the status");

    /* The window wraps: 120 ticks before the counter rolled over. */
    a.ticks = 0xFFFFFFF0u; b.ticks = 0x00000070u;   /* +128 ticks */
    a.idle = 0; b.idle = 0; a.kern = 0; b.kern = 0;
    obs_utime_report(buf, sizeof buf, &a, &b, 128, 0);
    check(strstr(buf, "(128 ticks)") != NULL, "utime report: delta across a wrap");
}

static void test_iotop_row(void)
{
    obs_snap a, b;
    char buf[640];

    memset(&a, 0, sizeof a);
    memset(&b, 0, sizeof b);
    a.ticks = 60; b.ticks = 120;                 /* one second */
    a.mli_reads = 10; b.mli_reads = 40;          /* 30/s */
    a.mli_writes = 0; b.mli_writes = 30;         /* 30/s */
    a.pipe_reads = 1; b.pipe_reads = 2;
    a.pipe_writes = 0; b.pipe_writes = 6;
    a.syscalls = 100; b.syscalls = 400;          /* 300/s */
    a.switches = 10; b.switches = 40;            /* 30/s */
    a.idle = 30; b.idle = 60;                    /* fully idle */
    b.banks_total = 64; b.banks_free = 8; b.banks_lazy = 2;
    b.pool_total = 16; b.pool_free = 4;
    b.oft_used = 3; b.oft_max = 16;
    b.pipes_used = 1; b.pipes_max = 8;

    obs_iotop_row(buf, sizeof buf, &a, &b, 0);
    check(strstr(buf, "t=1.00s") != NULL, "iotop row: one-second window");
    check(strstr(buf, "disk r/w 30.00/30.00") != NULL, "iotop row: disk rate");
    check(strstr(buf, "pipe r/w 1.00/6.00") != NULL, "iotop row: pipe rate");
    check(strstr(buf, "syscalls/s 300.00") != NULL, "iotop row: syscall rate");
    check(strstr(buf, "switches/s 30.00") != NULL, "iotop row: switch rate");
    check(strstr(buf, "banks 8/64 free (lazy 2, pool 4/16)") != NULL, "iotop row: banks");
    check(strstr(buf, "oft 3/16  pipes 1/8") != NULL, "iotop row: oft/pipes");
    check(buf[strlen(buf) - 1] == '\n', "iotop row: newline-terminated");

    /* The first sample uses the since-boot totals (iostat's convention). */
    obs_iotop_row(buf, sizeof buf, &a, &b, 1);
    check(strstr(buf, "disk r/w 20.00/15.00") != NULL, "iotop row: first sample uses totals");

    /* Wrap: counters grew across the rollover. */
    a.ticks = 0xFFFFFFFFu; b.ticks = 59;
    a.mli_reads = 0xFFFFFFF0u; b.mli_reads = 0x20;
    obs_iotop_row(buf, sizeof buf, &a, &b, 0);
    check(strstr(buf, "disk r/w 48.00/") != NULL, "iotop row: rate across a wrap");
}


static void test_proc_table(void)
{
    obs_proc cur[8], tab[8];
    unsigned n, i;
    char buf[2048];

    memset(cur, 0, sizeof cur);
    cur[0].pid = 5; cur[0].state = OBS_PROC_RUNNING; cur[0].bank = 3;
    cur[0].cpu_ticks = 1000; cur[0].open_fds = 2; cur[0].brk_pages = 4; cur[0].wchan = 9;
    cur[1].pid = 2; cur[1].state = OBS_PROC_BLOCKED; cur[1].bank = 4; cur[1].cpu_ticks = 500;
    n = obs_proc_diff(tab, 0, cur, 2);
    check(n == 2, "proc: first sample lists both");
    check(tab[0].is_new == 1 && tab[1].is_new == 1, "proc: both are new on the first sample");
    check((tab[0].d_cpu + tab[1].d_cpu) == 1500, "proc: first sample takes the whole cpu_ticks");

    memset(cur, 0, sizeof cur);
    cur[0].pid = 5; cur[0].state = OBS_PROC_RUNNING; cur[0].cpu_ticks = 1010;
    cur[1].pid = 7; cur[1].state = OBS_PROC_RUNNABLE; cur[1].cpu_ticks = 3; cur[1].bank = 6;
    n = obs_proc_diff(tab, 2, cur, 2);
    check(n == 2, "proc: pid 2 exited and pid 7 appeared -> still two live");
    for (i = 0; i < n; ++i)
        check(tab[i].pid != 2, "proc: an exited pid is dropped");
    i = (tab[0].pid == 5) ? 0u : 1u;
    check(tab[i].d_cpu == 10 && tab[i].is_new == 0, "proc: existing pid gets the delta");
    check(tab[1u - i].d_cpu == 3 && tab[1u - i].is_new == 1, "proc: new pid gets its whole cpu_ticks");

    obs_proc_sort(tab, n);
    check(tab[0].pid == 5, "proc: sorted by CPU delta descending");

    memset(tab, 0, sizeof tab);
    memset(cur, 0, sizeof cur);
    tab[0].pid = 5; tab[0].cpu_ticks = 0xFFFFFFF0u;
    cur[0].pid = 5; cur[0].cpu_ticks = 0x20;
    n = obs_proc_diff(tab, 1, cur, 1);
    check(n == 1 && tab[0].d_cpu == 0x30, "proc: delta across the 32-bit wrap");

    memset(cur, 0, sizeof cur);
    cur[0].pid = 12; cur[0].state = OBS_PROC_RUNNING; cur[0].bank = 3;
    cur[0].cpu_ticks = 740; cur[0].d_cpu = 12; cur[0].open_fds = 3;
    cur[0].brk_pages = 2; cur[0].wchan = 7;
    obs_proc_row(buf, sizeof buf, &cur[0], 60);
    check(strstr(buf, "  12  run bk3") != NULL, "proc row: pid/state/bank");
    check(strstr(buf, "%  cpu 12.33s d 0.20s") != NULL, "proc row: cpu and interval delta");
    check(strstr(buf, "fds 3  brk 2  w 7") != NULL, "proc row: fds/brk/wchan");
    check(strlen(buf) < 80, "proc row: fits 80 columns");

    /* A2-640: a raw ticks*100u wraps past ~42.9M (8.3 CPU-days); the
     * saturated muldiv caps at 42949672.95s instead (~1.36 CPU-years). */
    cur[0].cpu_ticks = 3000000000u;
    cur[0].d_cpu = 12;
    obs_proc_row(buf, sizeof buf, &cur[0], 60);
    check(strstr(buf, "cpu 42949672.95s") != NULL, "proc row: huge cpu saturates");

    check(strcmp(obs_proc_state(OBS_PROC_ZOMBIE), "zmb") == 0, "proc: zombie state name");
    check(strcmp(obs_proc_state(OBS_PROC_STOPPED), "stp") == 0, "proc: stopped state name");
    check(obs_proc_pct(&cur[0], 60) == 20, "proc: %CPU over one second");
    check(obs_proc_pct(&cur[0], 1) == 100, "proc: %CPU clamps at 100");

    memset(cur + 1, 0, sizeof cur - sizeof cur[0]);
    cur[1].pid = 13; cur[2].pid = 14; cur[3].pid = 15; cur[4].pid = 16;
    obs_proc_table(buf, sizeof buf, cur, 5, 60, 0);
    check(strstr(buf, "  pid st bk  %cpu") != NULL, "proc table: header");
    check(strstr(buf, "  5 process(es)") != NULL, "proc table: count line");
    check(strstr(buf, "no per-process syscall counter") != NULL, "proc table: says what op 1 lacks");
    obs_proc_table(buf, sizeof buf, cur, 5, 60, 2);
    check(strstr(buf, "... 3 more") != NULL, "proc table: hides rows past the cap");
}

int main(void)
{
    test_delta_wrap();
    test_cpu_split();
    test_fmt();
    test_muldiv();
    test_rates();
    test_parse();
    test_exit_code();
    test_utime_report();
    test_iotop_row();
    test_proc_table();
    printf("obs_host_test: %d checks, %d failures\n", checks, fails);
    return fails != 0;
}
