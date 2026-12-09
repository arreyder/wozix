/* cron_core.h -- pure-C crontab parser and matcher for crond/crontab (A2-665).
 *
 * No SDK calls: the host tests drive exactly what the target builds. One
 * entry is a line "min hour dom mon dow command" where each time field is
 * `*`, `*\/N`, `a-b`, `a,b` (or `a-b/N`), plus `@reboot command` for
 * run-once-at-startup. Matching uses Vixie semantics: minute, hour and
 * month must match, and of day-of-month / day-of-week the restricted one
 * wins (either when both are restricted); a bare `*` is unrestricted.
 *
 * Dow: 0-6 with 0 = Sunday (7 is accepted as Sunday too).
 */
#ifndef CRON_CORE_H
#define CRON_CORE_H

#include <string.h>

#define CRON_MAX_ENTRIES 32
#define CRON_LINE_MAX   256
#define CRON_CMD_MAX    160
#define CRON_REBOOT     (-1)       /* entry->minute when this is @reboot */

/* Field limits: {lo, hi} for min, hour, dom, mon, dow. */
static const int cron_lo[5] = { 0, 0, 1, 1, 0 };
static const int cron_hi[5] = { 59, 23, 31, 12, 7 };
static const int cron_n[5] = { 60, 24, 32, 13, 8 };

struct cron_entry {
    unsigned char bit[60 + 24 + 32 + 13 + 8]; /* per-field bitmaps, concatenated */
    unsigned char wild[5];                    /* 1 when the field was a bare '*' */
    int reboot;                               /* 1 for @reboot */
    char cmd[CRON_CMD_MAX];
};

/* Bit offsets of each field inside bit[]. */
static inline int cron_off(int f)
{
    return f == 0 ? 0 : f == 1 ? 60 : f == 2 ? 84 : f == 3 ? 116 : 129;
}

/* Parse one field (digits, '*', '/', '-', ',') into the bitmap at bit[]+off.
 * Returns 1 and sets *wild when the whole field was a bare '*', else 0.
 * Any malformed token, out-of-range value, or empty step fails. */
static inline int cron_field(const char *s, unsigned char *bit, int lo, int hi, int *wild)
{
    int any = 0;

    *wild = 0;
    if (!s || !*s)
        return 0;
    if (strcmp(s, "*") == 0) {
        int v;
        for (v = lo; v <= hi; v++)
            bit[v - lo] = 1;
        *wild = 1;
        return 1;
    }
    for (;;) {
        /* one comma-separated token: [a[-b]][/N], or a star for the
         * whole range (a bare star is handled above, star-slash-N lands
         * here as full-range-with-step) */
        int a = -1, b = -1, step = 1, v;

        if (*s == '*') {
            a = lo;
            b = hi;
            s++;
            if (*s == '-')
                return 0;               /* "*-x" is malformed */
        } else {
            if (*s < '0' || *s > '9')
                return 0;
            a = 0;
            while (*s >= '0' && *s <= '9') {
                a = a * 10 + (*s - '0');
                if (a > hi)
                    return 0;
                s++;
            }
            if (*s == '-') {
                s++;
                if (*s < '0' || *s > '9')
                    return 0;
                b = 0;
                while (*s >= '0' && *s <= '9') {
                    b = b * 10 + (*s - '0');
                    if (b > hi)
                        return 0;
                    s++;
                }
                if (b < a)
                    return 0;
            } else {
                b = a;
            }
        }
        if (*s == '/') {
            s++;
            if (*s < '1' || *s > '9')
                return 0;
            step = 0;
            while (*s >= '0' && *s <= '9') {
                step = step * 10 + (*s - '0');
                if (step > hi - lo + 1)
                    return 0;
                s++;
            }
        }
        if (a < lo)
            return 0;
        for (v = a; v <= b; v += step)
            bit[v - lo] = 1, any = 1;
        if (*s == ',') {
            s++;
            if (!*s)
                return 0;
            continue;
        }
        if (*s != '\0')
            return 0;
        return any;
    }
}

/* Split "min hour dom mon dow command..." into an entry. Returns 0 on
 * success, -1 on any syntax error (bad field, missing command, over-long
 * line handled by the caller). Lines the caller already knows are blank or
 * '#' comments must not reach here. */
static inline int cron_parse_line(const char *line, struct cron_entry *e)
{
    char fbuf[5][128];
    int f, i, used = 0;
    const char *p = line;
    unsigned j;

    for (j = 0; j < sizeof e->bit; j++)
        e->bit[j] = 0;
    for (f = 0; f < 5; f++)
        e->wild[f] = 0;
    e->reboot = 0;
    e->cmd[0] = '\0';

    while (*p == ' ' || *p == '\t')
        p++;
    if (p[0] == '@') {
        /* @reboot only (the one-shot the brief asks for). */
        static const char rb[] = "@reboot";
        unsigned k;
        for (k = 0; k < sizeof rb - 1; k++)
            if (p[k] != rb[k])
                return -1;
        p += sizeof rb - 1;
        if (*p != ' ' && *p != '\t')
            return -1;
        while (*p == ' ' || *p == '\t')
            p++;
        e->reboot = 1;
        goto cmd;
    }
    for (f = 0; f < 5; f++) {
        int n = 0;
        while (*p && *p != ' ' && *p != '\t') {
            if (n + 1 >= (int)sizeof fbuf[0])
                return -1;
            fbuf[f][n++] = *p++;
        }
        fbuf[f][n] = '\0';
        if (n == 0)
            return -1;
        while (*p == ' ' || *p == '\t')
            p++;
        if (!cron_field(fbuf[f], e->bit + cron_off(f), cron_lo[f], cron_hi[f], &used))
            return -1;
        e->wild[f] = (unsigned char)used;
    }
cmd:
    if (!*p)
        return -1;                       /* a schedule with no command */
    {
        unsigned n = 0;
        while (*p && n + 1 < sizeof e->cmd)
            e->cmd[n++] = *p++;
        if (*p)
            return -1;                   /* command does not fit */
        e->cmd[n] = '\0';
    }
    /* A dow of 7 is Sunday (fold into 0) so matchers see one convention. */
    if (!e->reboot && e->bit[cron_off(4) + 7]) {
        e->bit[cron_off(4) + 0] = 1;
        e->bit[cron_off(4) + 7] = 0;
    }
    /* Trailing whitespace is not part of the command. */
    i = 0;
    while (e->cmd[i])
        i++;
    while (i > 0 && (e->cmd[i - 1] == ' ' || e->cmd[i - 1] == '\t' || e->cmd[i - 1] == '\r'))
        e->cmd[--i] = '\0';
    if (!e->cmd[0])
        return -1;
    return 0;
}

/* Validate a whole crontab file body: every non-blank, non-'#' line must
 * parse (over-long lines fail). Returns 0 when clean, else the 1-based
 * number of the first bad line. */
static inline int cron_validate_text(const char *text)
{
    int lineno = 0;
    const char *p = text;

    if (!text)
        return 1;
    while (*p) {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        char line[CRON_LINE_MAX + 1];
        const char *s;
        struct cron_entry e;

        lineno++;
        if (len > CRON_LINE_MAX)
            return lineno;
        memcpy(line, p, len);
        line[len] = '\0';
        p = nl ? nl + 1 : p + len;
        s = line;
        while (*s == ' ' || *s == '\t')
            s++;
        if (!*s || *s == '#')
            continue;
        if (cron_parse_line(line, &e) < 0)
            return lineno;
    }
    return 0;
}

/* True when entry e fires in the given wall-clock minute (Vixie rules). */
static inline int cron_due(const struct cron_entry *e, int minute, int hour,
                           int dom, int mon, int dow)
{
    int day;

    if (e->reboot)
        return 0;
    if (minute < 0 || minute > 59 || hour < 0 || hour > 23 ||
        dom < 1 || dom > 31 || mon < 1 || mon > 12 || dow < 0 || dow > 6)
        return 0;
    /* Bits are stored at value-minus-lo, so 1-based dom/mon index with -1. */
    if (!e->bit[cron_off(0) + minute])
        return 0;
    if (!e->bit[cron_off(1) + hour])
        return 0;
    if (!e->bit[cron_off(3) + mon - 1])
        return 0;
    if (e->wild[2] && e->wild[4])
        day = 1;
    else if (e->wild[2])
        day = e->bit[cron_off(4) + dow] != 0;
    else if (e->wild[4])
        day = e->bit[cron_off(2) + dom - 1] != 0;
    else
        day = e->bit[cron_off(2) + dom - 1] != 0 || e->bit[cron_off(4) + dow] != 0;
    return day;
}

/* Days since 1970-01-01 (which was a Thursday) from civil y/m/d; Howard
 * Hinnant's algorithm, valid for the whole ProDOS-mappable range. */
static inline long cron_days(long y, int m, int d)
{
    y -= m <= 2;
    {
        long era = (y >= 0 ? y : y - 399) / 400;
        unsigned yoe = (unsigned)(y - era * 400);
        unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + (unsigned)(d - 1);
        unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
        return era * 146097 + (long)doe - 719468;
    }
}

/* Split epoch seconds (ProDOS local time, no zone) into minute/hour/dom/mon/
 * dow (0 = Sunday). All outputs are int*. Howard Hinnant's civil_from_days,
 * valid for the whole ProDOS-mappable range and well outside it. */
static inline void cron_wall(long t, int *minute, int *hour, int *dom, int *mon, int *dow)
{
    long days = t / 86400L, sod = t % 86400L;
    long z, era, doe, yoe, y, doy, mp, wd;
    int d, m;

    if (sod < 0) {
        sod += 86400L;
        days--;
    }
    *minute = (int)((sod / 60L) % 60L);
    *hour = (int)(sod / 3600L);
    z = days + 719468L;
    era = (z >= 0 ? z : z - 146096L) / 146097L;
    doe = z - era * 146097L;
    yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    y = yoe + era * 400;
    doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    mp = (5 * doy + 2) / 153;
    d = (int)(doy - (153 * mp + 2) / 5 + 1);
    m = (int)(mp + (mp < 10 ? 3 : -9));
    y += (m <= 2);
    *dom = d;
    *mon = m;
    (void)y;
    wd = (days + 4) % 7;            /* 1970-01-01 was a Thursday */
    if (wd < 0)
        wd += 7;
    *dow = (int)wd;
}

#endif /* CRON_CORE_H */
