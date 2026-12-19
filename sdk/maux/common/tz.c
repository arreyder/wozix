/* tz.c -- lightweight POSIX TZ parser and local-time helpers (A2-1637).
 *
 * Pure C99 + a little libc (getenv/open/read), no maux syscalls, so the exact
 * parser and transition rules run under the host unit test
 * (sdk/maux/common/test/tz_host_test.c) and ship unchanged on the 6502.
 *
 * The calendar math is deliberately 16-bit: a maux tool owns $0800-$BEFF and
 * the LTO link folds every referenced helper into that window, so the
 * day/year helpers use small ints and short loops (valid 1901..2059, which
 * covers every ProDOS-mappable date) instead of 32-bit era arithmetic.
 * Only the epoch<->day split stays 32-bit.
 */
#include "tz.h"

#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define SECS_PER_DAY 86400L
/* LLVM-MOS honours noinline and it keeps the LTO link from copying the
 * zone math into every caller; cc65 does not know the attribute. */
#if defined(__clang__)
#define NOINLINE __attribute__((noinline))
#else
#define NOINLINE
#endif

/* --- calendar ---------------------------------------------------------- */

static int leap_year(int y)
{
    return y % 4 == 0 && (y % 100 != 0 || y % 400 == 0);
}

static int days_in_month(int y, int m)
{
    static const unsigned char dim[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    if (m == 2 && leap_year(y))
        return 29;
    return dim[m - 1];
}

/* Days since 1970-01-01 of y-m-d; valid 1901..2059 (int range). */
static int days_1970(int y, int m, int d)
{
    int days = 0, i;

    if (y >= 1970) {
        for (i = 1970; i < y; i++)
            days += 365 + leap_year(i);
    } else {
        for (i = y; i < 1970; i++)
            days -= 365 + leap_year(i);
    }
    for (i = 1; i < m; i++)
        days += days_in_month(y, i);
    return days + d - 1;
}

/* Inverse of days_1970: civil fields of a day count (loop, no division). */
static void civil_from_days(int days, int *year, int *mon, int *day)
{
    int y = 1970, m = 1;

    while (days >= 365 + leap_year(y)) {
        days -= 365 + leap_year(y);
        y++;
    }
    while (days < 0) {
        y--;
        days += 365 + leap_year(y);
    }
    for (m = 1; m < 12; m++) {
        int dim = days_in_month(y, m);
        if (days < dim)
            break;
        days -= dim;
    }
    if (year)
        *year = y;
    if (mon)
        *mon = m;
    if (day)
        *day = days + 1;
}

static int floor_div(long a, long b)
{
    long q = a / b;
    if (a % b && (a < 0) != (b < 0))
        q--;
    return (int)q;
}

/* --- the parser -------------------------------------------------------- */

static int is_alpha(char c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}

static int is_digit(char c)
{
    return c >= '0' && c <= '9';
}

static int is_space(char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

/* Copy a 3..7 letter name; advance *pp. */
static int parse_name(const char **pp, char *out)
{
    const char *p = *pp;
    unsigned n = 0;

    while (is_alpha(*p)) {
        if (n >= MAUX_TZ_ABBR_MAX - 1)
            return -1;
        out[n++] = *p++;
    }
    if (n < 3)
        return -1;
    out[n] = '\0';
    *pp = p;
    return 0;
}

static int two_digits(const char **pp, int *out)
{
    if (!is_digit((*pp)[0]) || !is_digit((*pp)[1]))
        return -1;
    *out = ((*pp)[0] - '0') * 10 + ((*pp)[1] - '0');
    *pp += 2;
    return 0;
}

/* [+-]hh[:mm[:ss]] into seconds (the POSIX "seconds west" value as written);
 * hours 0..24, minutes/seconds 0..59.  A leading sign is accepted only when
 * allow_sign is set (the std/dst offset); rule times take no sign (POSIX). */
static int parse_hms(const char **pp, long *out, int allow_sign)
{
    const char *p = *pp;
    int sign = 1, hh = 0, mm = 0, ss = 0, v;

    if (*p == '+' || *p == '-') {
        if (!allow_sign)
            return -1;
        if (*p++ == '-')
            sign = -1;
    }
    if (!is_digit(*p))
        return -1;
    hh = *p++ - '0';
    if (is_digit(*p))
        hh = hh * 10 + (*p++ - '0');
    if (hh > 24)
        return -1;
    if (*p == ':') {
        p++;
        if (two_digits(&p, &mm) < 0 || mm > 59)
            return -1;
        if (*p == ':') {
            p++;
            if (two_digits(&p, &ss) < 0 || ss > 59)
                return -1;
        }
    }
    v = hh * 3600 + mm * 60 + ss;
    *out = sign * (long)v;
    *pp = p;
    return 0;
}

/* One transition rule: Jn | n | Mm.w.d[/time].  The caller consumed ','. */
static int parse_rule(const char **pp, struct maux_tz_rule *r)
{
    const char *p = *pp;
    int n, v;

    r->at = 2 * 3600;
    if (*p == 'M') {
        p++;
        if (!is_digit(*p))
            return -1;
        n = *p++ - '0';
        if (is_digit(*p))
            n = n * 10 + (*p++ - '0');
        if (n < 1 || n > 12)
            return -1;
        r->mon = (unsigned char)n;
        if (*p++ != '.')
            return -1;
        if (!is_digit(*p))
            return -1;
        v = *p++ - '0';
        if (v < 1 || v > 5)
            return -1;
        r->week = (unsigned char)v;
        if (*p++ != '.')
            return -1;
        if (!is_digit(*p))
            return -1;
        v = *p++ - '0';
        if (v > 6)
            return -1;
        r->dow = (unsigned char)v;
        r->kind = 2;
    } else {
        int j = 0;
        if (*p == 'J') {
            j = 1;
            p++;
        }
        if (!is_digit(*p))
            return -1;
        n = *p++ - '0';
        if (is_digit(*p))
            n = n * 10 + (*p++ - '0');
        if (is_digit(*p))
            n = n * 10 + (*p++ - '0');
        if (n > 365 || (j && n < 1))
            return -1;
        r->kind = (unsigned char)j;
        r->day = n;
    }
    if (*p == '/') {
        long at;
        p++;
        if (parse_hms(&p, &at, 0) < 0)
            return -1;
        r->at = at;
    }
    *pp = p;
    return 0;
}

NOINLINE int maux_tz_parse(struct maux_tz *tz, const char *spec)
{
    const char *p;
    long off;
    unsigned n, i;

    if (!tz)
        return -1;
    maux_tz_utc(tz);
    if (!spec)
        return -1;
    while (is_space(*spec))
        spec++;
    p = spec;
    if (!*p)
        return -1;
    n = (unsigned)strlen(p);
    while (n > 0 && is_space(p[n - 1]))
        n--;
    if (n >= MAUX_TZ_SPEC_MAX)
        return -1;
    for (i = 0; i < n; i++)
        if (is_space(p[i]))
            return -1;                  /* embedded blanks are rejected */

    if (parse_name(&p, tz->std) < 0)
        return -1;
    if (*p == '\0') {
        /* A bare zone name is UTC only for the three UTC aliases. */
        if (strcmp(tz->std, "UTC") == 0 || strcmp(tz->std, "GMT") == 0 ||
            strcmp(tz->std, "UT") == 0)
            return 0;
        return -1;
    }
    if (parse_hms(&p, &off, 1) < 0)
        return -1;
    tz->std_off = -off;                 /* POSIX writes seconds west */

    if (*p == '\0')
        return 0;
    if (!is_alpha(*p))
        return -1;
    if (parse_name(&p, tz->dst) < 0)
        return -1;
    tz->has_dst = 1;
    tz->dst_off = tz->std_off + 3600;
    if (*p != '\0' && *p != ',') {
        if (parse_hms(&p, &off, 1) < 0)
            return -1;
        tz->dst_off = -off;
    }
    if (*p == ',') {
        p++;
        if (parse_rule(&p, &tz->start) < 0 || *p++ != ',')
            return -1;
        if (parse_rule(&p, &tz->end) < 0)
            return -1;
    } else {
        /* POSIX default rules: US second Sunday March / first Sunday Nov. */
        tz->start.kind = 2; tz->start.mon = 3; tz->start.week = 2; tz->start.dow = 0;
        tz->start.at = 2 * 3600;
        tz->end.kind = 2; tz->end.mon = 11; tz->end.week = 1; tz->end.dow = 0;
        tz->end.at = 2 * 3600;
    }
    return *p == '\0' ? 0 : -1;
}

/* A bare "+02:00" / "-05:00" (no name) is not POSIX; accept it as an
 * extension with the intuitive sign (east of UTC). */
int maux_tz_parse_bare(const char *spec, struct maux_tz *tz)
{
    char buf[MAUX_TZ_SPEC_MAX + 8];
    unsigned n;

    if (!spec || (spec[0] != '+' && spec[0] != '-'))
        return -1;
    n = (unsigned)strlen(spec);
    if (n + 4 >= sizeof buf)
        return -1;
    memcpy(buf, "UTC", 3);
    buf[3] = spec[0] == '+' ? '-' : '+';    /* flip to the POSIX sign */
    memcpy(buf + 4, spec + 1, n);           /* n includes the NUL */
    return maux_tz_parse(tz, buf);
}

void maux_tz_utc(struct maux_tz *tz)
{
    memset(tz, 0, sizeof *tz);
    tz->std[0] = 'U'; tz->std[1] = 'T'; tz->std[2] = 'C'; tz->std[3] = '\0';
}

/* --- transitions ------------------------------------------------------- */

/* Days since 1970 of one M/J/n rule in the given year, or -1. */
static int rule_days(const struct maux_tz_rule *r, int year)
{
    if (r->kind == 2) {
        int dim = days_in_month(year, r->mon);
        int wd = days_1970(year, r->mon, 1) + 4;    /* 0 = Sunday */
        int day;
        wd %= 7;
        if (wd < 0)
            wd += 7;
        day = 1 + ((int)r->dow - wd + 7) % 7 + ((int)r->week - 1) * 7;
        while (day > dim)
            day -= 7;                   /* week 5 = the last one */
        return days_1970(year, r->mon, day);
    }
    {
        int n = r->day;
        if (r->kind == 1) {             /* Jn: no leap day counted */
            if (n > 365)
                return -1;
            if (leap_year(year) && n >= 60)
                n++;
            n--;                        /* 1-based -> 0-based */
        } else if (n > (leap_year(year) ? 365 : 364)) {
            return -1;
        }
        return days_1970(year, 1, 1) + n;
    }
}

/* UTC instant of a rule transition in the given local year.  The wall-clock
 * time is local, so subtract the offset in force just before the change:
 * std for the start, dst for the end.  -1 when the rule has no date. */
NOINLINE static long rule_utc(const struct maux_tz *tz,
                              const struct maux_tz_rule *r, int year, int end)
{
    int days = rule_days(r, year);
    if (days == -1)
        return -1;
    return (long)days * SECS_PER_DAY + r->at - (end ? tz->dst_off : tz->std_off);
}

NOINLINE int maux_tz_isdst(const struct maux_tz *tz, long t)
{
    int y, m, d;
    long start, end;

    if (!tz || !tz->has_dst)
        return 0;
    civil_from_days(floor_div(t + tz->std_off, SECS_PER_DAY), &y, &m, &d);
    (void)m; (void)d;
    start = rule_utc(tz, &tz->start, y, 0);
    end = rule_utc(tz, &tz->end, y, 1);
    if (start < 0 || end < 0)
        return 0;
    if (start <= end)
        return t >= start && t < end;
    return t >= start || t < end;       /* southern hemisphere */
}

NOINLINE long maux_tz_offset(const struct maux_tz *tz, long t)
{
    if (!tz)
        return 0;
    return tz->std_off + (maux_tz_isdst(tz, t) ? tz->dst_off - tz->std_off : 0);
}

NOINLINE const char *maux_tz_abbr(const struct maux_tz *tz, long t)
{
    if (!tz)
        return "UTC";
    if (tz->has_dst && maux_tz_isdst(tz, t))
        return tz->dst;
    return tz->std;
}

/* --- loading ----------------------------------------------------------- */

int maux_tz_read_env(char *out, unsigned cap)
{
    const char *e = getenv("TZ");
    unsigned n;

    if (!e)
        return -1;
    while (is_space(*e))
        e++;
    n = (unsigned)strlen(e);
    while (n > 0 && is_space(e[n - 1]))
        n--;
    if (n == 0 || n >= cap)
        return -1;
    memcpy(out, e, n);
    out[n] = '\0';
    return 0;
}

/* Plain open/read/close, not stdio: every tool that links the zone helper
 * (lsx, w, crond, ...) would otherwise pay the mini-stdio's static buffers
 * and overflow the $BE00 window.  The zone file is a few bytes. */
int maux_tz_read_file(const char *path, char *out, unsigned cap)
{
    int fd, r, i;
    unsigned n;

    if (!path || !*path || cap < 2)
        return -1;
    fd = open(path, O_RDONLY);
    if (fd < 0)
        return -1;
    r = (int)read(fd, out, cap - 1);
    close(fd);
    if (r <= 0)
        return -1;
    out[r] = '\0';
    for (i = 0; i < r; i++)
        if (out[i] == '\n' || out[i] == '\r') {
            out[i] = '\0';
            break;
        }
    n = (unsigned)strlen(out);
    while (n > 0 && is_space(out[n - 1]))
        out[--n] = '\0';
    {
        char *s = out;
        while (is_space(*s))
            s++;
        if (s != out)
            memmove(out, s, strlen(s) + 1);
    }
    return out[0] ? 0 : -1;
}

NOINLINE int maux_tz_load_path(struct maux_tz *tz, const char *path, char *spec,
                               unsigned cap)
{
    char raw[MAUX_TZ_SPEC_MAX];

    if (spec && cap)
        spec[0] = '\0';
    if (maux_tz_read_env(raw, sizeof raw) == 0) {
        if (spec && cap) {
            strncpy(spec, raw, cap - 1);
            spec[cap - 1] = '\0';
        }
        if (maux_tz_parse(tz, raw) == 0 || maux_tz_parse_bare(raw, tz) == 0)
            return MAUX_TZ_FROM_ENV;
        /* invalid $TZ: fall through to the file, then UTC */
    }
    if (maux_tz_read_file(path, raw, sizeof raw) == 0) {
        if (spec && cap) {
            strncpy(spec, raw, cap - 1);
            spec[cap - 1] = '\0';
        }
        if (maux_tz_parse(tz, raw) == 0 || maux_tz_parse_bare(raw, tz) == 0)
            return MAUX_TZ_FROM_FILE;
        maux_tz_utc(tz);
        return MAUX_TZ_FROM_BAD;
    }
    maux_tz_utc(tz);
    return MAUX_TZ_FROM_UTC;
}

int maux_tz_load(struct maux_tz *tz, char *spec, unsigned cap)
{
    return maux_tz_load_path(tz, MAUX_TZ_FILE, spec, cap);
}

/* --- civil fields ------------------------------------------------------ */

NOINLINE void maux_tz_civil(long t, int *year, int *mon, int *day, int *hour,
                            int *min, int *sec, int *wday, int *yday)
{
    long days = floor_div(t, SECS_PER_DAY);
    long sod = t - days * SECS_PER_DAY;
    int y, m, d;

    civil_from_days((int)days, &y, &m, &d);
    if (year)
        *year = y;
    if (mon)
        *mon = m;
    if (day)
        *day = d;
    if (hour)
        *hour = (int)(sod / 3600);
    if (min)
        *min = (int)((sod / 60) % 60);
    if (sec)
        *sec = (int)(sod % 60);
    if (wday) {
        long w = (days + 4) % 7;
        if (w < 0)
            w += 7;
        *wday = (int)w;
    }
    if (yday)
        *yday = days_1970(y, m, d) - days_1970(y, 1, 1);
}

void maux_tz_localtime(const struct maux_tz *tz, long t, int *year, int *mon,
                       int *day, int *hour, int *min, int *sec, int *wday,
                       int *yday)
{
    maux_tz_civil(t + maux_tz_offset(tz, t), year, mon, day, hour, min, sec,
                  wday, yday);
}
