/* Host unit tests for the A2-665 cron core (pure C; no maux SDK):
 * field shapes, line parsing, @reboot, Vixie matching, file validation
 * and the civil calendar. The target builds this exact header.
 *
 *   gcc -std=c99 -Wall -Wextra -Werror -O2 -I apps/maux cron_host_test.c
 */
#include <stdio.h>
#include <string.h>

#include "cron_core.h"

static int checks, fails;

static void check(int cond, const char *what)
{
    ++checks;
    if (cond) {
        printf("ok: %s\n", what);
    } else {
        printf("FAIL: %s\n", what);
        ++fails;
    }
}

/* Parse one field of a line shaped "M H D m W /bin/x" and check one bit. */
static int field_bit(const char *line, int f, int v)
{
    struct cron_entry e;
    if (cron_parse_line(line, &e) < 0)
        return -1;
    return e.bit[cron_off(f) + v] != 0;
}

/* Fresh buffer per call: bits persist, so stale bits would mask a miss. */
static int field_has(const char *s, int lo, int hi, int v, int *wild)
{
    unsigned char bit[64];
    unsigned i;
    for (i = 0; i < sizeof bit; i++)
        bit[i] = 0;
    if (!cron_field(s, bit, lo, hi, wild))
        return -1;
    return bit[v - lo] != 0;
}

static void test_fields(void)
{
    int wild = 0;

    check(field_has("*", 0, 59, 0, &wild) == 1 && field_has("*", 0, 59, 59, &wild) == 1 &&
              wild == 1,
          "cron: '*' sets the whole range and is unrestricted");
    check(field_has("*/15", 0, 59, 0, &wild) == 1 && field_has("*/15", 0, 59, 15, &wild) == 1 &&
              field_has("*/15", 0, 59, 30, &wild) == 1 && field_has("*/15", 0, 59, 45, &wild) == 1 &&
              field_has("*/15", 0, 59, 1, &wild) == 0 && field_has("*/15", 0, 59, 16, &wild) == 0 &&
              wild == 0,
          "cron: '*/N' steps through the range");
    check(field_has("5", 0, 59, 5, &wild) == 1 && field_has("5", 0, 59, 4, &wild) == 0 &&
              field_has("5", 0, 59, 6, &wild) == 0,
          "cron: a single value");
    check(field_has("2-4", 0, 59, 1, &wild) == 0 && field_has("2-4", 0, 59, 2, &wild) == 1 &&
              field_has("2-4", 0, 59, 4, &wild) == 1 && field_has("2-4", 0, 59, 5, &wild) == 0,
          "cron: a-b range");
    check(field_has("1,2,3", 0, 59, 3, &wild) == 1 && field_has("1,2,3", 0, 59, 4, &wild) == 0,
          "cron: a,b,c list");
    check(field_has("0-59/20", 0, 59, 40, &wild) == 1 && field_has("0-59/20", 0, 59, 19, &wild) == 0 &&
              field_has("0-59/20", 0, 59, 21, &wild) == 0,
          "cron: a-b/N stepped range");
    {
        unsigned char bit[64];
        unsigned i;
        for (i = 0; i < sizeof bit; i++)
            bit[i] = 0;
        check(cron_field("5-3", bit, 0, 59, &wild) == 0, "cron: reversed range rejected");
        check(cron_field("*/0", bit, 0, 59, &wild) == 0, "cron: zero step rejected");
        check(cron_field("60", bit, 0, 59, &wild) == 0, "cron: out-of-range value rejected");
        check(cron_field("24", bit, 0, 23, &wild) == 0, "cron: hour 24 rejected");
        check(cron_field("32", bit, 1, 31, &wild) == 0, "cron: dom 32 rejected");
        check(cron_field("13", bit, 1, 12, &wild) == 0, "cron: month 13 rejected");
        check(cron_field("8", bit, 0, 7, &wild) == 0, "cron: dow 8 rejected");
        check(cron_field("1,", bit, 0, 59, &wild) == 0, "cron: trailing comma rejected");
        check(cron_field(",1", bit, 0, 59, &wild) == 0, "cron: leading comma rejected");
        check(cron_field("", bit, 0, 59, &wild) == 0, "cron: empty field rejected");
        check(cron_field("a", bit, 0, 59, &wild) == 0, "cron: non-digit rejected");
        check(cron_field("1-", bit, 0, 59, &wild) == 0, "cron: dangling dash rejected");
        check(cron_field("*-5", bit, 0, 59, &wild) == 0, "cron: star-dash rejected");
        check(cron_field("0", bit, 1, 31, &wild) == 0, "cron: below-minimum rejected");
    }
}

static void test_lines(void)
{
    struct cron_entry e;

    check(cron_parse_line("*/15 9-17 1,15 * 1-5 /bin/echo hi", &e) == 0 &&
              strcmp(e.cmd, "/bin/echo hi") == 0 && !e.reboot,
          "cron: full line parses, command kept verbatim");
    check(cron_parse_line("@reboot /bin/fix", &e) == 0 && e.reboot &&
              strcmp(e.cmd, "/bin/fix") == 0,
          "cron: @reboot parses with a trimmed command");
    check(cron_parse_line("@reboot", &e) < 0, "cron: @reboot without command rejected");
    check(cron_parse_line("@rebootx /bin/fix", &e) < 0, "cron: @rebootx rejected");
    check(cron_parse_line("* * * * *", &e) < 0, "cron: schedule without command rejected");
    check(cron_parse_line("* * * * *   ", &e) < 0, "cron: blank command rejected");
    check(cron_parse_line("61 * * * * /bin/x", &e) < 0, "cron: bad minute rejected");
    check(cron_parse_line("* 24 * * * /bin/x", &e) < 0, "cron: bad hour rejected");
    check(cron_parse_line("* * * * 1-2,99 /bin/x", &e) < 0, "cron: bad dow rejected");
    {
        static char big[CRON_CMD_MAX + 40];
        unsigned i;
        for (i = 0; i + 1 < sizeof big; i++)
            big[i] = 'x';
        big[sizeof big - 1] = '\0';
        memcpy(big, "* * * * * /", 10);
        check(cron_parse_line(big, &e) < 0, "cron: over-long command rejected");
    }
    check(field_bit("* * * * 7 /bin/x", 4, 0) == 1, "cron: dow 7 folds into Sunday");
    check(cron_parse_line("  *   *  *  *  *  /bin/sp  ", &e) == 0 &&
              strcmp(e.cmd, "/bin/sp") == 0,
          "cron: extra blanks and trailing space trimmed");
}

static void test_match(void)
{
    struct cron_entry e;

    cron_parse_line("* * * * * /bin/x", &e);
    check(cron_due(&e, 3, 4, 5, 6, 2) == 1, "cron: all-star matches anything");
    cron_parse_line("30 9 * 3 * /bin/x", &e);
    check(cron_due(&e, 30, 9, 1, 3, 0) == 1, "cron: exact minute matches");
    check(cron_due(&e, 31, 9, 1, 3, 0) == 0, "cron: wrong minute does not");
    check(cron_due(&e, 30, 10, 1, 3, 0) == 0, "cron: wrong hour does not");
    check(cron_due(&e, 30, 9, 1, 2, 0) == 0, "cron: wrong month does not");
    /* dom-only restricted: the 15th matches whatever weekday it is. */
    cron_parse_line("0 0 15 * * /bin/x", &e);
    check(cron_due(&e, 0, 0, 15, 6, 3) == 1, "cron: dom-only fires on the 15th (Wed)");
    check(cron_due(&e, 0, 0, 15, 6, 0) == 1, "cron: dom-only fires on the 15th (Sun)");
    check(cron_due(&e, 0, 0, 14, 6, 3) == 0, "cron: dom-only skips the 14th");
    /* dow-only restricted. */
    cron_parse_line("0 0 * * 1 /bin/x", &e);
    check(cron_due(&e, 0, 0, 20, 6, 1) == 1, "cron: dow-only fires on Monday");
    check(cron_due(&e, 0, 0, 21, 6, 2) == 0, "cron: dow-only skips Tuesday");
    /* both restricted: either may trigger. */
    cron_parse_line("0 0 13 * 5 /bin/x", &e);
    check(cron_due(&e, 0, 0, 13, 6, 3) == 1, "cron: both restricted fires on the 13th");
    check(cron_due(&e, 0, 0, 20, 6, 5) == 1, "cron: both restricted fires on Friday");
    check(cron_due(&e, 0, 0, 14, 6, 3) == 0, "cron: both restricted skips neither-nor");
    check(cron_due(&e, 99, 9, 1, 1, 0) == 0, "cron: out-of-range minute never matches");
    cron_parse_line("@reboot /bin/x", &e);
    check(cron_due(&e, 0, 0, 1, 1, 1) == 0, "cron: @reboot never matches a minute");
}

static void test_validate(void)
{
    check(cron_validate_text("") == 0, "cron: empty file is clean");
    check(cron_validate_text("# just a comment\n\n   \n") == 0,
          "cron: comments and blanks skipped");
    check(cron_validate_text("*/10 * * * * /bin/a\n@reboot /bin/b\n") == 0,
          "cron: two good lines validate");
    check(cron_validate_text("*/10 * * * * /bin/a\n61 * * * * /bin/b\n* * * * * /bin/c\n") == 2,
          "cron: the first bad line number is reported");
    check(cron_validate_text("ok line is not cron\n") == 1,
          "cron: a bad first line reports 1");
}

static void test_wall(void)
{
    int minute, hour, dom, mon, dow;

    cron_wall(0L, &minute, &hour, &dom, &mon, &dow);
    check(minute == 0 && hour == 0 && dom == 1 && mon == 1 && dow == 4,
          "cron: epoch is Thu 1970-01-01 00:00");
    cron_wall(1704067200L, &minute, &hour, &dom, &mon, &dow);
    check(minute == 0 && hour == 0 && dom == 1 && mon == 1 && dow == 1,
          "cron: 2024-01-01 is a Monday");
    cron_wall(1709164800L, &minute, &hour, &dom, &mon, &dow);
    check(dom == 29 && mon == 2 && dow == 4,
          "cron: 2024-02-29 leap day is a Thursday");
    cron_wall(-60L, &minute, &hour, &dom, &mon, &dow);
    check(minute == 59 && hour == 23 && dom == 31 && mon == 12 && dow == 3,
          "cron: pre-epoch 1969-12-31 23:59 is a Wednesday");
    {
        /* round trips through cron_days for leap/non-leap edges */
        long t;
        t = cron_days(1980, 1, 1) * 86400L;
        cron_wall(t, &minute, &hour, &dom, &mon, &dow);
        check(dom == 1 && mon == 1 && dow == 2, "cron: 1980-01-01 round-trips (Tue)");
        t = cron_days(2000, 2, 29) * 86400L;
        cron_wall(t, &minute, &hour, &dom, &mon, &dow);
        check(dom == 29 && mon == 2 && dow == 2, "cron: 2000-02-29 round-trips (Tue)");
        t = (cron_days(2037, 12, 31) * 86400L) + 86399L;
        cron_wall(t, &minute, &hour, &dom, &mon, &dow);
        check(minute == 59 && hour == 23 && dom == 31 && mon == 12 && dow == 4,
              "cron: 2037-12-31 23:59 round-trips (Thu)");
    }
}

int main(void)
{
    test_fields();
    test_lines();
    test_match();
    test_validate();
    test_wall();
    if (fails)
        printf("cron_host_test: %d checks, %d FAILURES\n", checks, fails);
    else
        printf("cron_host_test: %d checks, 0 failures\n", checks);
    return fails != 0;
}
