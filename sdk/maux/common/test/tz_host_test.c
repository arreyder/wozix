/* tz_host_test.c -- HOST unit test for sdk/maux/common/tz.c (A2-1637).
 *
 * Builds with plain gcc and only libc, exactly like the other *_host_test.c
 * files:  gcc -std=c99 -Wall -Wextra -Werror -I sdk/maux/include \
 *              sdk/maux/common/tz.c sdk/maux/common/test/tz_host_test.c
 *
 * The strongest oracle is the host's own C library: for every POSIX spec the
 * test also runs setenv(TZ)/tzset()/localtime_r() and compares the offset,
 * the DST flag and the abbreviation (tm_gmtoff/tm_isdst/tm_zone, glibc).
 */
#define _GNU_SOURCE 1

#include "tz.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "../../../../apps/maux/host_tmpdir.h"   /* A2-1720: $TMPDIR */

static int checks, failed;

static void check(int ok, const char *what)
{
    checks++;
    if (!ok) {
        failed++;
        printf("FAIL: %s\n", what);
    }
}

/* --- fixed instants (UTC epoch seconds, from the host date tool) ------- */
#define T2024_0310_0800 1710057600L      /* US DST starts: 2:00 CST = 08:00 UTC */
#define T2024_1103_0700 1730617200L      /* US DST ends:   2:00 CDT = 07:00 UTC */
#define T2024_0331_0100 1711846800L      /* EU DST starts: 1:00 UTC  */
#define T2024_1027_0100 1729990800L      /* EU DST ends:   1:00 UTC  */
#define T2024_0406_1600 1712419200L      /* AU DST ends:   3:00 AEDT */
#define T2024_1005_1600 1728144000L      /* AU DST starts: 2:00 AEST */
#define T2024_0229_1200 1709208000L      /* leap day 2024 */
#define T2023_0301_1200 1677672000L

static void test_parse(void)
{
    struct maux_tz tz;

    check(maux_tz_parse(&tz, "UTC") == 0 && tz.std_off == 0 &&
          !tz.has_dst && strcmp(tz.std, "UTC") == 0, "UTC parses");
    check(maux_tz_parse(&tz, "GMT") == 0 && tz.std_off == 0, "GMT parses");
    check(maux_tz_parse(&tz, "EST5EDT") == 0 && tz.std_off == -5 * 3600L &&
          tz.dst_off == -4 * 3600L && tz.has_dst, "EST5EDT parses");
    check(maux_tz_parse(&tz, "CST6CDT") == 0 && tz.std_off == -6 * 3600L &&
          tz.dst_off == -5 * 3600L, "CST6CDT parses");
    check(maux_tz_parse(&tz, "PST8PDT,M3.2.0,M11.1.0") == 0 &&
          tz.std_off == -8 * 3600L, "PST8PDT explicit rules");
    check(maux_tz_parse(&tz, "CET-1CEST,M3.5.0/2,M10.5.0/3") == 0 &&
          tz.std_off == 3600 && tz.dst_off == 7200 &&
          tz.start.at == 7200 && tz.end.at == 10800, "EU rules parse");
    check(maux_tz_parse(&tz, "AEST-10AEDT,M10.1.0,M4.1.0/3") == 0 &&
          tz.std_off == 36000 && tz.dst_off == 39600, "AU rules parse");
    check(maux_tz_parse(&tz, "EST5EDT,J60,J300") == 0 &&
          tz.start.kind == 1 && tz.start.day == 60, "Jn rule parses");
    check(maux_tz_parse(&tz, "EST5EDT,59,300") == 0 &&
          tz.start.kind == 0 && tz.start.day == 59, "n rule parses");
    check(maux_tz_parse(&tz, "UTC-6") == 0 && tz.std_off == 6 * 3600L,
          "UTC-6 is POSIX (UTC+6)");
    check(maux_tz_parse(&tz, "XYZ0:30:15") == 0 && tz.std_off == -1815,
          "hh:mm:ss offset parses");
    check(maux_tz_parse(&tz, "UTC+2") == 0 && tz.std_off == -7200,
          "UTC+2 is POSIX (UTC-2)");
    check(maux_tz_parse_bare("+02:00", &tz) == 0 && tz.std_off == 7200 &&
          strcmp(tz.std, "UTC") == 0, "bare +02:00 is east");
    check(maux_tz_parse_bare("-05:00", &tz) == 0 && tz.std_off == -5 * 3600L,
          "bare -05:00 is east");

    /* malformed */
    check(maux_tz_parse(&tz, "") < 0, "empty is invalid");
    check(maux_tz_parse(&tz, NULL) < 0, "NULL is invalid");
    check(maux_tz_parse(&tz, "ES") < 0, "2-letter name is invalid");
    check(maux_tz_parse(&tz, "EST") < 0, "name without offset is invalid");
    check(maux_tz_parse(&tz, "EST25") < 0, "offset 25 is invalid");
    check(maux_tz_parse(&tz, "EST5:60") < 0, "minute 60 is invalid");
    check(maux_tz_parse(&tz, "EST5EDT,M13.1.0,M11.1.0") < 0, "month 13 invalid");
    check(maux_tz_parse(&tz, "EST5EDT,M3.0.0,M11.1.0") < 0, "week 0 invalid");
    check(maux_tz_parse(&tz, "EST5EDT,M3.6.0,M11.1.0") < 0, "week 6 invalid");
    check(maux_tz_parse(&tz, "EST5EDT,M3.2.7,M11.1.0") < 0, "dow 7 invalid");
    check(maux_tz_parse(&tz, "EST5EDT,M3.2.0") < 0, "one rule is invalid");
    check(maux_tz_parse(&tz, "EST5EDT,J0,J300") < 0, "J0 invalid");
    check(maux_tz_parse(&tz, "EST5EDT,366,10") < 0, "n 366 invalid");
    check(maux_tz_parse(&tz, "EST5EDT,M3.2.0/x,M11.1.0") < 0, "bad rule time");
    check(maux_tz_parse(&tz, "EST5 EDT") < 0, "embedded space is invalid");
    check(maux_tz_parse(&tz, "EST5EDT,") < 0, "trailing comma is invalid");
    check(maux_tz_parse(&tz, "EST5EDT,,") < 0, "empty rules are invalid");
    check(maux_tz_parse(&tz, "12345") < 0, "digits-only is invalid");
    check(maux_tz_parse(&tz, "EST5EDT,M3.2.0,M11.1.0x") < 0, "trailing junk");
}

static void test_us_transitions(void)
{
    struct maux_tz tz;

    maux_tz_parse(&tz, "CST6CDT");
    check(maux_tz_offset(&tz, T2024_0310_0800 - 1) == -6 * 3600L,
          "US: one second before spring forward is CST");
    check(maux_tz_offset(&tz, T2024_0310_0800) == -5 * 3600L,
          "US: spring forward instant is CDT");
    check(maux_tz_offset(&tz, T2024_1103_0700 - 1) == -5 * 3600L,
          "US: one second before fall back is CDT");
    check(maux_tz_offset(&tz, T2024_1103_0700) == -6 * 3600L,
          "US: fall back instant is CST");
    check(maux_tz_isdst(&tz, T2024_0310_0800) == 1 &&
          maux_tz_isdst(&tz, T2024_1103_0700) == 0, "US DST flag");
    check(strcmp(maux_tz_abbr(&tz, T2024_0310_0800), "CDT") == 0 &&
          strcmp(maux_tz_abbr(&tz, T2024_1103_0700), "CST") == 0,
          "US abbreviations");

    maux_tz_parse(&tz, "EST5EDT");
    check(maux_tz_offset(&tz, 1704067200L) == -5 * 3600L, "US default rules EST");
    check(maux_tz_offset(&tz, 1710054000L) == -4 * 3600L, "US default rules EDT");
}

static void test_eu_transitions(void)
{
    struct maux_tz tz;

    maux_tz_parse(&tz, "CET-1CEST,M3.5.0,M10.5.0/3");
    check(maux_tz_offset(&tz, T2024_0331_0100 - 1) == 3600, "EU: before spring");
    check(maux_tz_offset(&tz, T2024_0331_0100) == 7200, "EU: spring instant");
    check(maux_tz_offset(&tz, T2024_1027_0100 - 1) == 7200, "EU: before fall");
    check(maux_tz_offset(&tz, T2024_1027_0100) == 3600, "EU: fall instant");
    check(strcmp(maux_tz_abbr(&tz, T2024_0331_0100), "CEST") == 0 &&
          strcmp(maux_tz_abbr(&tz, T2024_1027_0100), "CET") == 0, "EU abbrs");
}

static void test_southern(void)
{
    struct maux_tz tz;

    maux_tz_parse(&tz, "AEST-10AEDT,M10.1.0,M4.1.0/3");
    check(maux_tz_offset(&tz, T2024_0406_1600 - 1) == 39600, "AU: before fall");
    check(maux_tz_offset(&tz, T2024_0406_1600) == 36000, "AU: fall instant");
    check(maux_tz_offset(&tz, T2024_1005_1600 - 1) == 36000, "AU: before spring");
    check(maux_tz_offset(&tz, T2024_1005_1600) == 39600, "AU: spring instant");
    check(maux_tz_isdst(&tz, 1704067200L) == 1, "AU: January is DST");
    check(maux_tz_isdst(&tz, 1717200000L) == 0, "AU: June is standard");
}

static void test_civil(void)
{
    int y, m, d, hh, mm, ss, wd, yd;

    maux_tz_civil(T2024_0229_1200, &y, &m, &d, &hh, &mm, &ss, &wd, &yd);
    check(y == 2024 && m == 2 && d == 29 && hh == 12 && yd == 59,
          "leap day 2024-02-29");
    maux_tz_civil(T2023_0301_1200, &y, &m, &d, &hh, &mm, &ss, &wd, &yd);
    check(y == 2023 && m == 3 && d == 1 && yd == 59, "2023-03-01 non-leap");
    maux_tz_civil(0, &y, &m, &d, &hh, &mm, &ss, &wd, &yd);
    check(y == 1970 && m == 1 && d == 1 && hh == 0 && wd == 4 && yd == 0,
          "epoch 0 is Thursday");
    maux_tz_civil(-1, &y, &m, &d, &hh, &mm, &ss, 0, 0);
    check(y == 1969 && m == 12 && d == 31 && hh == 23 && mm == 59 && ss == 59,
          "epoch -1 is 1969-12-31 23:59:59");
    maux_tz_civil(951782400L, &y, &m, &d, 0, 0, 0, &wd, &yd);
    check(y == 2000 && m == 2 && d == 29 && wd == 2, "2000-02-29 is Tuesday");
}

static void test_localtime(void)
{
    struct maux_tz tz;
    int y, m, d, hh, mm, ss;

    maux_tz_parse(&tz, "CST6CDT");
    maux_tz_localtime(&tz, T2024_0310_0800, &y, &m, &d, &hh, &mm, &ss, 0, 0);
    check(y == 2024 && m == 3 && d == 10 && hh == 3 && mm == 0 && ss == 0,
          "CST spring forward local 03:00");
    maux_tz_localtime(&tz, T2024_1103_0700, &y, &m, &d, &hh, &mm, &ss, 0, 0);
    check(hh == 1 && mm == 0, "CDT fall back local 01:00");
    maux_tz_parse(&tz, "UTC");
    maux_tz_localtime(&tz, 1700000000L, &y, &m, &d, &hh, &mm, &ss, 0, 0);
    check(y == 2023 && m == 11 && d == 14 && hh == 22 && mm == 13 && ss == 20,
          "UTC 2023-11-14 22:13:20");
}

/* --- file/env precedence ------------------------------------------------ */

static void write_file(const char *path, const char *text)
{
    FILE *f = fopen(path, "w");
    if (f) {
        fputs(text, f);
        fclose(f);
    }
}

static void test_load(void)
{
    char path[512], spec[MAUX_TZ_SPEC_MAX];
    struct maux_tz tz;
    int src;

    snprintf(path, sizeof path, "%s/maux-tz-test-%d", host_tmpdir(), (int)getpid());
    write_file(path, "CST6CDT\n");
    unsetenv("TZ");
    src = maux_tz_load_path(&tz, path, spec, sizeof spec);
    check(src == MAUX_TZ_FROM_FILE && tz.std_off == -6 * 3600L &&
          strcmp(spec, "CST6CDT") == 0, "file fallback loads CST6CDT");
    setenv("TZ", "UTC", 1);
    src = maux_tz_load_path(&tz, path, spec, sizeof spec);
    check(src == MAUX_TZ_FROM_ENV && tz.std_off == 0 && strcmp(spec, "UTC") == 0,
          "$TZ wins over the file");
    setenv("TZ", "  ", 1);
    src = maux_tz_load_path(&tz, path, spec, sizeof spec);
    check(src == MAUX_TZ_FROM_FILE && tz.std_off == -6 * 3600L,
          "blank $TZ falls back to the file");
    setenv("TZ", "NOPE", 1);
    src = maux_tz_load_path(&tz, path, spec, sizeof spec);
    check(src == MAUX_TZ_FROM_FILE && tz.std_off == -6 * 3600L,
          "invalid $TZ falls back to the file");
    unsetenv("TZ");
    write_file(path, "garbage\n");
    src = maux_tz_load_path(&tz, path, spec, sizeof spec);
    check(src == MAUX_TZ_FROM_BAD && tz.std_off == 0 && !tz.has_dst,
          "invalid file defaults to UTC (BAD)");
    write_file(path, "\n");
    src = maux_tz_load_path(&tz, path, spec, sizeof spec);
    check(src == MAUX_TZ_FROM_UTC && tz.std_off == 0, "empty file defaults to UTC");
    src = maux_tz_load_path(&tz, "/nonexistent/maux-tz", spec, sizeof spec);
    check(src == MAUX_TZ_FROM_UTC && tz.std_off == 0, "missing file defaults to UTC");
    remove(path);
}

/* --- differential against the host C library ---------------------------- */

static void differential(const char *spec, long from, long to, long step)
{
    struct maux_tz tz;
    long t;

    if (maux_tz_parse(&tz, spec) < 0) {
        check(0, spec);
        return;
    }
    setenv("TZ", spec, 1);
    tzset();
    for (t = from; t <= to; t += step) {
        struct tm tm;
        time_t tt = (time_t)t;
        if (!localtime_r(&tt, &tm))
            continue;
        if (tm.tm_gmtoff != maux_tz_offset(&tz, t) ||
            (tm.tm_isdst > 0) != maux_tz_isdst(&tz, t) ||
            strcmp(tm.tm_zone, maux_tz_abbr(&tz, t)) != 0) {
            char msg[128];
            snprintf(msg, sizeof msg,
                     "differential %s at %ld: host %ld/%d/%s, maux %ld/%d/%s",
                     spec, t, (long)tm.tm_gmtoff, tm.tm_isdst > 0, tm.tm_zone,
                     maux_tz_offset(&tz, t), maux_tz_isdst(&tz, t),
                     maux_tz_abbr(&tz, t));
            check(0, msg);
            return;
        }
    }
    check(1, spec);
}

static void test_differential(void)
{
    static const char *specs[] = {
        "UTC", "GMT", "EST5EDT", "CST6CDT", "MST7MDT", "PST8PDT",
        "CET-1CEST,M3.5.0,M10.5.0/3", "AEST-10AEDT,M10.1.0,M4.1.0/3",
        "UTC-6", "UTC+2", "EST5EDT,J60,J300", "EST5EDT,59,300",
        "NZST-12NZDT,M9.5.0,M4.1.0/3", "WET0WEST,M3.5.0/1,M10.5.0",
    };
    unsigned i;

    for (i = 0; i < sizeof specs / sizeof specs[0]; i++)
        differential(specs[i], 1672531200L, 1798761600L, 21600L);  /* 2023-2027, 6 h */
}

int main(void)
{
    test_parse();
    test_us_transitions();
    test_eu_transitions();
    test_southern();
    test_civil();
    test_localtime();
    test_load();
    test_differential();
    printf("tz: %d checks, %d failed\n", checks, failed);
    return failed ? 1 : 0;
}
