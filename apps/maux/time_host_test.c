/* time host unit test (A2-1645).
 *
 * Drives the exact core the guest builds (time_core.h):
 *
 *   gcc -std=c99 -Wall -Wextra -Werror -I apps/maux \
 *       apps/maux/time_host_test.c -o build/time_host_test
 *
 * Covers the 60 Hz tick -> centisecond conversion (including the 16-bit
 * lane overflow and the 32-bit counter wrap), the "S.CC" formatter, both
 * render forms and the short-buffer rejection.  Exit 0 iff every check
 * passes.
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

    printf("%d checks, %d failures\n", checks, fails);
    return fails != 0;
}
