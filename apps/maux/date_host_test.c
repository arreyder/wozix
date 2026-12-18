/* date_host_test.c -- HOST unit test for apps/maux/date_core.h (A2-1637).
 *
 *   gcc -std=c99 -Wall -Wextra -Werror -I sdk/maux/include -I apps/maux \
 *       apps/maux/date_host_test.c sdk/maux/common/tz.c -o date_host_test
 *
 * The formatter is driven through the real tz helper, so the zone/DST
 * interaction (CST -> CDT across the 2024 spring forward) is covered too.
 */
#include <stdio.h>
#include <string.h>

#include "tz.h"
#include "date_core.h"

static int checks, failed;

static void check(int ok, const char *what)
{
    checks++;
    if (!ok) {
        failed++;
        printf("FAIL: %s\n", what);
    }
}

static void fill(struct date_fields *f, const struct maux_tz *tz, long t)
{
    const char *abbr = maux_tz_abbr(tz, t);
    unsigned k;

    maux_tz_localtime(tz, t, &f->year, &f->mon, &f->day, &f->hour, &f->min,
                      &f->sec, &f->wday, &f->yday);
    f->epoch = t;
    f->off = maux_tz_offset(tz, t);
    for (k = 0; abbr[k] && k + 1 < sizeof f->abbr; k++)
        f->abbr[k] = abbr[k];
    f->abbr[k] = '\0';
}

int main(void)
{
    struct maux_tz tz;
    struct date_fields f;
    char buf[160];
    int n;

    check(maux_tz_parse(&tz, "CST6CDT") == 0, "CST6CDT parses");

    /* 2024-03-10 08:00 UTC = 03:00 CDT (US spring forward). */
    fill(&f, &tz, 1710057600L);
    check(f.year == 2024 && f.mon == 3 && f.day == 10 && f.hour == 3 &&
          f.min == 0 && f.sec == 0, "local fields after spring forward");
    n = date_fmt(buf, sizeof buf, "%F %R %Z", &f);
    check(n > 0 && strcmp(buf, "2024-03-10 03:00 CDT") == 0,
          "%F %R %Z -> 2024-03-10 03:00 CDT");
    n = date_fmt(buf, sizeof buf, "%Y-%m-%dT%H:%M:%S%z", &f);
    check(n > 0 && strcmp(buf, "2024-03-10T03:00:00-0500") == 0,
          "ISO style with %z");
    n = date_fmt(buf, sizeof buf, "%s", &f);
    check(n > 0 && strcmp(buf, "1710057600") == 0, "%s is the epoch");
    n = date_fmt(buf, sizeof buf, "%D %T", &f);
    check(n > 0 && strcmp(buf, "03/10/24 03:00:00") == 0, "%D %T");
    n = date_fmt(buf, sizeof buf, "%a %b %j", &f);
    check(n > 0 && strcmp(buf, "Sun Mar 070") == 0, "%a %b %j");
    n = date_fmt(buf, sizeof buf, "%y %n %t %%", &f);
    check(n > 0 && strcmp(buf, "24 \n \t %") == 0, "%y %n %t %%");

    /* One second before: 01:59 CST, standard time. */
    fill(&f, &tz, 1710057599L);
    date_fmt(buf, sizeof buf, "%R %Z", &f);
    check(strcmp(buf, "01:59 CST") == 0, "one second before is CST");

    /* UTC via the helper. */
    maux_tz_utc(&tz);
    fill(&f, &tz, 1700000000L);
    date_fmt(buf, sizeof buf, "%F %T %Z %z", &f);
    check(strcmp(buf, "2023-11-14 22:13:20 UTC +0000") == 0, "UTC fields");

    /* Bad conversions are errors, not silent garbage. */
    check(date_fmt(buf, sizeof buf, "%Q", &f) < 0, "unknown conversion");
    check(date_fmt(buf, sizeof buf, "abc%", &f) < 0, "trailing lone %");
    /* Truncation still NUL-terminates and reports the full length. */
    n = date_fmt(buf, 8, "%F", &f);
    check(n == 10 && buf[7] == '\0' && strncmp(buf, "2023-11", 7) == 0,
          "truncation is bounded and NUL-terminated");

    printf("date_host_test: %d checks, %d failed\n", checks, failed);
    return failed != 0;
}
