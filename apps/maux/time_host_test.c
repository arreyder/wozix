/* time host unit test (A2-1645).
 *
 * Drives the exact core the guest builds (time_core.h):
 *
 *   gcc -std=c99 -Wall -Wextra -Werror -I apps/maux \
 *       apps/maux/time_host_test.c -o build/time_host_test
 *
 * Covers the 60 Hz tick -> centisecond conversion (including the 16-bit
 * lane overflow and the 32-bit counter wrap), the "S.CC" formatter, both
 * render forms and the short-buffer rejection.  A2-2000 adds the
 * child-wait loop: the fdaction encoding and the loop over scripted
 * syscalls (a child that exits after N ticks is waited with ~N/30 polls,
 * not N; EINTR and a late reap do not lose the exit; a lost tick source
 * falls back to the blocking wait).  Exit 0 iff every check passes.
 */
#include <stdio.h>
#include <string.h>
#include "time_core.h"

static int checks, fails;

static void check(int cond, const char *what)
{
    ++checks;
    if (cond) {
        printf("ok: %s\n", what);
    } else {
        ++fails;
        printf("FAIL: %s\n", what);
    }
}

/* ---- A2-2000: scripted child for tc_wait_child() ---------------------
 * One global keeps the mock callbacks context-free (the loop's ABI has
 * no user pointer).  The clock advances only when a poll deadline or
 * the child's exit is reached, so mock.polls counts real wakes. */
struct mock_child {
    int pid;
    int now;              /* scripted 60 Hz clock */
    int exit_tick;        /* child exits here */
    int tick_lost;        /* make mock_tick() fail */
    int eintr_left;       /* poll returns -1 this many times first */
    int reap_delay;       /* extra wait_nohang misses after exit_tick */
    int polls;
};

static struct mock_child mock;

static void mock_reset(int pid, int exit_tick)
{
    memset(&mock, 0, sizeof mock);
    mock.pid = pid;
    mock.exit_tick = exit_tick;
}

static int mock_wait_nohang(int pid, int *st)
{
    (void)pid;
    if (mock.now >= mock.exit_tick) {
        if (mock.reap_delay > 0) {
            --mock.reap_delay;
            return 0;
        }
        *st = 7;
        return mock.pid;
    }
    return 0;
}

static int mock_kstat(int pid, uint32_t *ticks)
{
    (void)pid;
    if (mock.now < 5)
        return -1;
    *ticks = (uint32_t)(mock.now - 5);
    return 0;
}

static int mock_tick(uint32_t *now)
{
    if (mock.tick_lost)
        return -1;
    *now = (uint32_t)mock.now;
    return 0;
}

static int mock_poll(int fd, uint32_t deadline)
{
    (void)fd;
    ++mock.polls;
    if (mock.eintr_left > 0) {
        --mock.eintr_left;
        return -1;
    }
    if (mock.now >= mock.exit_tick)
        return 1;                   /* HUP: no writer left */
    if ((int)deadline > mock.exit_tick)
        mock.now = mock.exit_tick;
    else
        mock.now = (int)deadline;
    return mock.now >= mock.exit_tick ? 1 : 0;
}

static int mock_wait_block(int pid, int *st)
{
    (void)pid;
    mock.now = mock.exit_tick;
    *st = 9;
    return mock.pid;
}

static void check_fmt(unsigned long cs, const char *want)
{
    char buf[12];

    tc_fmt((uint32_t)cs, buf);
    check(strcmp(buf, want) == 0, want);
    if (strcmp(buf, want) != 0)
        printf("  got '%s' for %lu cs\n", buf, cs);
}

int main(void)
{
    char buf[64];
    unsigned n;

    /* tick -> centiseconds */
    check(tc_cs(0, 0) == 0, "0 ticks = 0.00");
    check(tc_cs(1, 0) == 1, "1 tick rounds down to 0.01");
    check(tc_cs(6, 0) == 10, "6 ticks = 0.10");
    check(tc_cs(59, 0) == 98, "59 ticks = 0.98");
    check(tc_cs(60, 0) == 100, "60 ticks = 1.00");
    check(tc_cs(3600, 0) == 6000, "3600 ticks = 60.00");
    /* 16-bit lane: (65535/60)*100 = 109,200 would overflow an unsigned int
     * on the 65C02; the core must use 32-bit lanes. */
    check(tc_cs(65535u, 0) == 109225u, "65535 ticks = 1092.25 (32-bit lane)");
    /* 32-bit counter wrap: end < start is one unsigned subtraction. */
    check(tc_cs(5u, 0xFFFFFFFFu) == 10, "wrap 0xFFFFFFFF -> 5 = 0.10");
    check(tc_cs(0x00000100u, 0xFFFFFF00u) == 853u,
          "wrap 0xFFFFFF00 -> 0x100 = 8.53");
    check(tc_cs(0x80000000u, 0x7FFFFFFFu) == 1,
          "wrap half-space = 1 tick");

    /* formatter */
    check_fmt(0, "0.00");
    check_fmt(1, "0.01");
    check_fmt(10, "0.10");
    check_fmt(99, "0.99");
    check_fmt(100, "1.00");
    check_fmt(123, "1.23");
    check_fmt(6000, "60.00");
    check_fmt(109225u, "1092.25");
    check_fmt(4294967295u, "42949672.95");

    /* render */
    n = tc_render(123, 10, 0, 1, buf, sizeof buf);
    check(n == strlen("real 1.23\nuser 0.10\nsys 0.00") &&
          strcmp(buf, "real 1.23\nuser 0.10\nsys 0.00") == 0,
          "-p renders real/user/sys lines");
    n = tc_render(123, 10, 0, 0, buf, sizeof buf);
    check(n == strlen("real 1.23  user 0.10  sys 0.00") &&
          strcmp(buf, "real 1.23  user 0.10  sys 0.00") == 0,
          "default renders one concise line");
    n = tc_render(0, 0, 0, 1, buf, sizeof buf);
    check(strcmp(buf, "real 0.00\nuser 0.00\nsys 0.00") == 0,
          "-p renders zeros");
    n = tc_render(4294967295u, 4294967295u, 4294967295u, 1, buf, sizeof buf);
    check(n == 49 && strcmp(buf,
          "real 42949672.95\nuser 42949672.95\nsys 42949672.95") == 0,
          "-p renders the 32-bit maximum");
    n = tc_render(123, 10, 0, 1, buf, 10);
    check(n == 0 && buf[0] == '\0', "short buffer is rejected cleanly");
    n = tc_render(123, 10, 0, 1, buf,
                  (unsigned)strlen("real 1.23\nuser 0.10\nsys 0.00") + 1);
    check(n == strlen("real 1.23\nuser 0.10\nsys 0.00"),
          "exactly sized buffer is accepted");

    /* ---- A2-2000: the blocking child-wait loop ------------------------
     * tc_wait_child() is the exact control flow time.c runs, with the
     * maux syscalls replaced by a scripted child.  The scripted clock
     * advances only at poll deadlines (or at exit), so the poll count
     * IS the wake count a 65C02 would suffer. */
    {
        unsigned char fa[4];

        check(tc_fdact_dup3(5, fa) == 4 && fa[0] == TC_FDACT_DUP &&
              fa[1] == TC_PIPE_CHILD_FD && fa[2] == 5 && fa[3] == TC_FDACT_END,
              "fdact: DUP(fd3, 5), END");
        check(tc_fdact_dup3(8, fa) == 0, "fdact: source 8 refused (kernel < 8)");
        check(TC_SAMPLE_TICKS == 30 && tc_cs(TC_SAMPLE_TICKS, 0) == 50,
              "sample deadline is 30 ticks = 0.50 s");
    }
    {
        struct tc_wait_ops ops;
        struct tc_wait_result w;

        ops.wait_nohang = mock_wait_nohang;
        ops.kstat_ticks = mock_kstat;
        ops.tick = mock_tick;
        ops.poll_pipe = mock_poll;
        ops.wait_block = mock_wait_block;

        /* A 100-tick child: deadline wakes at 30/60/90 plus the EOF
         * wake that reaches 100, then waitpid sees the reap.  The old
         * per-tick loop made ~100 poll syscalls for the same child. */
        mock_reset(42, 100);
        tc_wait_child(&ops, 42, 3, 0, &w);
        check(w.reaped == 1 && w.st == 7 && w.have_tick == 1,
              "wait: 100-tick child reaped with its status");
        check(w.polls == 4 && mock.polls == 4,
              "wait: 4 polls for a 100-tick child, not 100");
        check(w.user_ticks == 85 && w.end_tick == 90,
              "wait: user resampled at the deadline, exit at the EOF wake");

        /* Two held-signal EINTRs must not stop the timing. */
        mock_reset(42, 100);
        mock.eintr_left = 2;
        tc_wait_child(&ops, 42, 3, 0, &w);
        check(w.reaped == 1 && w.have_tick == 1 && mock.polls == 6,
              "wait: EINTR retries then still reaps (6 polls)");

        /* EOF can beat the reaper: extra HUP reads until waitpid sees it. */
        mock_reset(42, 100);
        mock.reap_delay = 2;
        tc_wait_child(&ops, 42, 3, 0, &w);
        check(w.reaped == 1 && w.st == 7 && mock.polls == 6,
              "wait: HUP before reap terminates (2 extra polls)");

        /* A tick source that vanishes mid-run falls back to waitpid(). */
        mock_reset(42, 100);
        mock.tick_lost = 1;
        tc_wait_child(&ops, 42, 3, 0, &w);
        check(w.reaped == 1 && w.st == 9 && w.have_tick == 0 && mock.polls == 0,
              "wait: lost tick source blocks in waitpid, no spin");
    }

    printf("%d checks, %d failures\n", checks, fails);
    return fails != 0;
}
