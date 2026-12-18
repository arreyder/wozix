/* date_core.h -- the strftime subset `date +FORMAT` understands (A2-1637).
 *
 * Header-only and libc-only so the exact expansion is unit-tested on the
 * host (apps/maux/date_host_test.c) and shipped unchanged on the 6502.
 * The native maux date shipped %Y %m %d %H %M %y %S %n %t %% %D %T %R %F;
 * this core keeps every one of those and adds %Z (abbr), %z (offset),
 * %s (epoch), %a, %b and %j.  An unknown conversion is a usage error, the
 * same loud-not-silent posture the native tool took.
 */
#ifndef MAUX_DATE_CORE_H
#define MAUX_DATE_CORE_H

#include "tz.h"

struct date_fields {
    int year, mon, day, hour, min, sec, wday, yday;
    long epoch;                     /* seconds since 1970 */
    long off;                       /* seconds east of UTC */
    char abbr[MAUX_TZ_ABBR_MAX];    /* "CST" / "UTC" ... */
};

static const char *date_month_name(int m)
{
    static const char *n[12] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                 "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };
    return (m >= 1 && m <= 12) ? n[m - 1] : "???";
}

static const char *date_day_name(int w)
{
    static const char *n[7] = { "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat" };
    return (w >= 0 && w <= 6) ? n[w] : "???";
}

struct date_buf {
    char *out;
    unsigned cap;
    unsigned n;
};

static void df_put(struct date_buf *b, char c)
{
    if (b->n + 1 < b->cap)
        b->out[b->n] = c;
    b->n++;
}

static void df_str(struct date_buf *b, const char *s)
{
    while (*s)
        df_put(b, *s++);
}

/* Decimal with a minimum digit count, zero padded. */
static void df_num(struct date_buf *b, long v, int width)
{
    char tmp[12];
    int i = 0;

    if (v < 0)
        v = 0;
    do {
        tmp[i++] = (char)('0' + (int)(v % 10));
        v /= 10;
    } while (v > 0 && i < (int)sizeof tmp);
    while (i < width)
        tmp[i++] = '0';
    while (i > 0)
        df_put(b, tmp[--i]);
}

/* Expand fmt.  Returns the byte length (may exceed cap: the output was
 * truncated), or -1 on an unknown conversion or a trailing lone '%'. */
static int date_fmt(char *out, unsigned cap, const char *fmt,
                    const struct date_fields *f)
{
    struct date_buf b;

    b.out = out;
    b.cap = cap;
    b.n = 0;
    while (*fmt) {
        if (*fmt != '%') {
            df_put(&b, *fmt++);
            continue;
        }
        switch (*++fmt) {
        case 'Y': df_num(&b, f->year, 4); break;
        case 'y': df_num(&b, f->year % 100, 2); break;
        case 'm': df_num(&b, f->mon, 2); break;
        case 'd': df_num(&b, f->day, 2); break;
        case 'H': df_num(&b, f->hour, 2); break;
        case 'M': df_num(&b, f->min, 2); break;
        case 'S': df_num(&b, f->sec, 2); break;
        case 'j': df_num(&b, f->yday + 1, 3); break;
        case 's': df_num(&b, f->epoch, 1); break;
        case 'a': df_str(&b, date_day_name(f->wday)); break;
        case 'b': df_str(&b, date_month_name(f->mon)); break;
        case 'Z': df_str(&b, f->abbr); break;
        case 'z': {
            long a = f->off < 0 ? -f->off : f->off;
            df_put(&b, f->off < 0 ? '-' : '+');
            df_num(&b, a / 3600, 2);
            df_num(&b, (a % 3600) / 60, 2);
            break;
        }
        case 'D':
            df_num(&b, f->mon, 2); df_put(&b, '/');
            df_num(&b, f->day, 2); df_put(&b, '/');
            df_num(&b, f->year % 100, 2);
            break;
        case 'T':
            df_num(&b, f->hour, 2); df_put(&b, ':');
            df_num(&b, f->min, 2); df_put(&b, ':');
            df_num(&b, f->sec, 2);
            break;
        case 'R':
            df_num(&b, f->hour, 2); df_put(&b, ':');
            df_num(&b, f->min, 2);
            break;
        case 'F':
            df_num(&b, f->year, 4); df_put(&b, '-');
            df_num(&b, f->mon, 2); df_put(&b, '-');
            df_num(&b, f->day, 2);
            break;
        case 'n': df_put(&b, '\n'); break;
        case 't': df_put(&b, '\t'); break;
        case '%': df_put(&b, '%'); break;
        case '\0': return -1;       /* trailing lone '%' */
        default: return -1;
        }
        fmt++;
    }
    if (b.n < b.cap)
        b.out[b.n] = '\0';
    else if (b.cap)
        b.out[b.cap - 1] = '\0';
    return (int)b.n;
}

#endif /* MAUX_DATE_CORE_H */
