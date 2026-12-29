/* A2-4160/A2-4172: flat tiny formatter for httpget (and its netd_ipc.h
 * snprintf sites). Literal text plus %s, %c, %d, %u, %x/%X with optional
 * '0' flag and decimal width. There is no 'l' modifier or '.N' precision:
 * unsupported %-forms emit their literal text without consuming an argument.
 * Verified no reachable httpget/netd_ipc call site builds a %l or %.N
 * format (netd_stat_format's %lu is an unused static inline in netd_ipc.h
 * and is dropped by -Oz). Standard snprintf truncation/NUL and
 * return-would-be-length semantics. Decimal avoids /10 and 32-bit
 * division helpers via a 16-bit subtraction table. Shared with
 * apps/maux/test/httpget_sha_host_test.c so host tests cover the exact
 * formatter compiled into httpget.bin. */
#ifndef A2_HTTPGET_FMT_H
#define A2_HTTPGET_FMT_H

#include <stdarg.h>
#include <stddef.h>

struct hg_out {
    char *d;
    unsigned cap;
    unsigned n;
};

static inline void hgo_c(struct hg_out *o, char c)
{
    if (o->cap && o->n < o->cap - 1)
        o->d[o->n] = c;
    o->n++;
}

static inline unsigned hgo_u16(char *d, unsigned v)
{
    static const unsigned p10[4] = { 10000, 1000, 100, 10 };
    unsigned i, n = 0, started = 0;

    for (i = 0; i < 4; i++) {
        unsigned c = 0;
        while (v >= p10[i]) {
            v -= p10[i];
            c++;
        }
        if (c || started) {
            d[n++] = (char)('0' + c);
            started = 1;
        }
    }
    d[n++] = (char)('0' + v);
    return n;
}

static inline void hgo_field(struct hg_out *o, unsigned width, char pad,
                             unsigned n, const char *t, int reverse)
{
    unsigned d;

    if (width > n) {
        d = n;
        while (d < width) {
            hgo_c(o, pad);
            d++;
        }
    }
    if (reverse) {
        while (n)
            hgo_c(o, t[--n]);
    } else {
        for (d = 0; d < n; d++)
            hgo_c(o, t[d]);
    }
}

static inline void hgo_num(struct hg_out *o, unsigned v, unsigned width,
                           char pad, int base, int upper)
{
    char t[16];
    unsigned i = 0, n;

    if (base == 10) {
        n = hgo_u16(t, v);
        hgo_field(o, width, pad, n, t, 0);
        return;
    }
    if (v == 0)
        t[i++] = '0';
    while (v) {
        unsigned x = v & 15u;
        t[i++] = (char)(x < 10 ? '0' + x : (upper ? 'A' : 'a') + x - 10);
        v >>= 4;
    }
    hgo_field(o, width, pad, i, t, 1);
}

static inline int hg_vsnprintf(char *dst, size_t cap, const char *fmt,
                               va_list ap)
{
    struct hg_out o;

    o.d = dst;
    o.cap = (unsigned)cap;
    o.n = 0;
    while (*fmt) {
        char c, pad = ' ';
        unsigned width = 0;

        if (*fmt != '%') {
            hgo_c(&o, *fmt++);
            continue;
        }
        fmt++;
        if (*fmt == '0') {
            pad = '0';
            fmt++;
        }
        while (*fmt >= '0' && *fmt <= '9') {
            width = width * 10u + (unsigned)(*fmt - '0');
            fmt++;
        }
        c = *fmt ? *fmt++ : 0;
        if (c == 's') {
            const char *s = va_arg(ap, const char *);
            if (!s)
                s = "(null)";
            while (*s)
                hgo_c(&o, *s++);
        } else if (c == 'c') {
            hgo_c(&o, (char)va_arg(ap, int));
        } else if (c == 'u') {
            hgo_num(&o, va_arg(ap, unsigned), width, pad, 10, 0);
        } else if (c == 'd') {
            int v = va_arg(ap, int);
            unsigned u = v < 0
                ? (unsigned)(-(v + 1)) + 1u : (unsigned)v;
            if (v < 0)
                hgo_c(&o, '-');
            hgo_num(&o, u, width, pad, 10, 0);
        } else if (c == 'x' || c == 'X') {
            hgo_num(&o, va_arg(ap, unsigned), width, pad, 16, c == 'X');
        } else if (c == '%') {
            hgo_c(&o, '%');
        } else if (c) {
            hgo_c(&o, '%');
            hgo_c(&o, c);
        }
    }
    if (cap)
        dst[o.n < cap ? o.n : cap - 1] = '\0';
    return (int)o.n;
}

static inline int hg_snprintf(char *dst, size_t cap, const char *fmt, ...)
{
    va_list ap;
    int r;

    va_start(ap, fmt);
    r = hg_vsnprintf(dst, cap, fmt, ap);
    va_end(ap);
    return r;
}

#endif /* A2_HTTPGET_FMT_H */
