/* lanfmt.h -- shared, portable parsing/format core for the maux LAN utilities
 * (httpget = curl-lite HTTP/1.0 GET; timesync = RFC 868 / SNTP clock set).
 *
 * Pure C99: compiles unchanged under mos-maux-clang (maux SDK) and a host gcc,
 * so the URL/HTTP/time logic is unit-tested on Linux (lan_utils_host_test.c)
 * and shipped on the 6502 with no 64-bit or float dependency.
 */
#ifndef MAUX_LANFMT_H
#define MAUX_LANFMT_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define LAN_HOST_MAX 64
#define LAN_PATH_MAX 96
#define LAN_URL_MAX  160
#define LAN_HDR_MAX  512

/* Parse "http://host[:port][/path]" into host (NUL-terminated), *port (default
 * 80) and path (default "/"). Returns 0 on success, -1 on a non-http scheme,
 * empty host, bad port, or overflow. */
static inline int lan_parse_url(const char *url, char *host, unsigned hostcap,
                                unsigned *port, char *path, unsigned pathcap)
{
    const char *p, *slash, *colon;
    unsigned n;

    if (!url || strncmp(url, "http://", 7) != 0)
        return -1;
    p = url + 7;
    slash = strchr(p, '/');
    colon = strchr(p, ':');
    if (colon && slash && colon > slash)
        colon = 0;                         /* ':' belongs to the path */
    n = (unsigned)((colon ? colon : (slash ? slash : p + strlen(p))) - p);
    if (n == 0 || n >= hostcap)
        return -1;
    memcpy(host, p, n);
    host[n] = '\0';

    *port = 80;
    if (colon) {
        long v = 0;
        const char *q = colon + 1;
        if (*q == '\0')
            return -1;
        while (*q && *q != '/') {
            if (*q < '0' || *q > '9')
                return -1;
            v = v * 10 + (*q - '0');
            if (v > 65535)
                return -1;
            ++q;
        }
        *port = (unsigned)v;     /* to 65535: int is 16 bits on the target (A2-992) */
    }
    if (slash) {
        if (strlen(slash) >= pathcap)
            return -1;
        strcpy(path, slash);
    } else {
        if (pathcap < 2)
            return -1;
        strcpy(path, "/");
    }
    return 0;
}

/* Offset just past the first CRLFCRLF in buf[0..len), or -1. Works on partial
 * buffers, so a caller can scan the header terminator across chunked reads. */
static inline long lan_head_end(const char *buf, unsigned len)
{
    unsigned i;
    for (i = 0; i + 3 < len; ++i)
        if (buf[i] == '\r' && buf[i + 1] == '\n' &&
            buf[i + 2] == '\r' && buf[i + 3] == '\n')
            return (long)i + 4;
    return -1;
}

/* Streaming header scanner (A2-728): feed received chunks one at a
 * time. The first cap bytes are captured verbatim (status line + early
 * headers exactly as before); any further header bytes are consumed
 * and discarded until the CRLFCRLF (or LFLF) terminator completes, so
 * arbitrarily large real-world headers (multi-KiB cookie/auth blocks)
 * stream through instead of failing. The terminator is tracked in a
 * 4-byte shift register, so it is found even when it straddles chunk
 * boundaries at any split point. */
typedef struct {
    char *head;          /* capture buffer (first cap bytes) */
    unsigned cap;        /* capture capacity in bytes */
    unsigned hlen;       /* captured byte count (<= cap) */
    unsigned total;      /* total header bytes seen, incl. terminator */
    unsigned char m;     /* CRLFCRLF automaton: matched prefix length 0..3 */
    unsigned char prev_lf; /* previous byte was '\n' (LFLF detection) */
    int done;            /* terminator consumed */
} lan_hdrscan_t;

static inline void lan_hdrscan_init(lan_hdrscan_t *s, char *head, unsigned cap)
{
    s->head = head;
    s->cap = cap;
    s->hlen = 0;
    s->total = 0;
    s->m = 0;
    s->prev_lf = 0;
    s->done = 0;
}

/* Feed chunk[0..n). Returns 1 when the terminator completed in this
 * chunk (*used = bytes of this chunk consumed incl. the terminator;
 * chunk[*used..n) is body), 0 when the whole chunk was header (all
 * consumed; *used == n). Once done, further feeds return 1 with
 * *used == 0. Never fails on size; capture never exceeds cap. */
static __attribute__((noinline)) int lan_hdrscan_feed(lan_hdrscan_t *s, const unsigned char *chunk,
                                   unsigned n, unsigned *used)
{
    unsigned i;
    *used = 0;
    if (s->done)
        return 1;
    for (i = 0; i < n; ++i) {
        unsigned char c = chunk[i];
        if (s->hlen < s->cap)
            s->head[s->hlen++] = (char)c;
        ++s->total;
        /* Terminators: LFLF (prev byte + this one) or CRLFCRLF (the
         * m automaton tracks the matched prefix of "\r\n\r\n"). */
        if ((c == '\n' && s->prev_lf) ||
            (s->m == 3 && c == '\n')) {
            s->done = 1;
            *used = i + 1;
            return 1;
        }
        s->prev_lf = (unsigned char)(c == '\n');
        switch (s->m) {
        case 0:  s->m = (unsigned char)(c == '\r' ? 1 : 0); break;
        case 1:  s->m = (unsigned char)(c == '\n' ? 2 : (c == '\r' ? 1 : 0)); break;
        case 2:  s->m = (unsigned char)(c == '\r' ? 3 : 0); break;
        default: s->m = (unsigned char)(c == '\r' ? 1 : 0); break; /* m==3, c != '\n' */
        }
    }
    *used = n;
    return 0;
}

/* HTTP status code from a leading "HTTP/1.x NNN ..." status line, or -1. */
static inline int lan_http_status(const char *headers)
{
    const char *p;
    int code = 0, i = 0;

    if (strncmp(headers, "HTTP/", 5) != 0)
        return -1;
    p = strchr(headers, ' ');
    if (!p)
        return -1;
    ++p;
    while (i < 3 && p[i] >= '0' && p[i] <= '9') {
        code = code * 10 + (p[i] - '0');
        ++i;
    }
    return i == 3 ? code : -1;
}

static inline char lan_fold(char c)
{
    return (c >= 'A' && c <= 'Z') ? (char)(c + ('a' - 'A')) : c;
}

/* Value of the first "Location:" header in hdr[0..hlen) (header name
 * matched case-insensitively at a line start; value trimmed of
 * leading SP/TAB and trailing CR/LF/SP/TAB), copied NUL-terminated to
 * out[cap]. Returns 0 found, -1 absent or no room in out. */
static inline int lan_hdr_location(const char *hdr, unsigned hlen, char *out, unsigned cap)
{
    unsigned i, k;
    static const char name[] = "location:";
    for (i = 0; i + 9 <= hlen; ++i) {
        if (i != 0 && hdr[i - 1] != '\n')
            continue;
        for (k = 0; k < 9; ++k)
            if (lan_fold(hdr[i + k]) != name[k])
                break;
        if (k != 9)
            continue;
        i += 9;
        while (i < hlen && (hdr[i] == ' ' || hdr[i] == '\t'))
            ++i;
        k = i;
        while (k < hlen && hdr[k] != '\r' && hdr[k] != '\n')
            ++k;
        while (k > i && (hdr[k - 1] == ' ' || hdr[k - 1] == '\t'))
            --k;
        if (k - i + 1 > cap)
            return -1;
        memcpy(out, hdr + i, k - i);
        out[k - i] = '\0';
        return 0;
    }
    return -1;
}

/* True when hdr is a 301/302/303/307/308 response plus a Location
 * whose scheme is https:// (case-insensitive) -- i.e. a redirect this
 * client cannot follow (no TLS stack on 65C02). On a match the target
 * is copied to loc[cap] for the user-facing diagnostic. */
static inline int lan_http_redirect_https(const char *hdr, unsigned hlen,
                                          char *loc, unsigned cap)
{
    static const char scheme[] = "https://";
    int st = lan_http_status(hdr);
    unsigned i;
    if (!(st == 301 || st == 302 || st == 303 || st == 307 || st == 308))
        return 0;
    if (lan_hdr_location(hdr, hlen, loc, cap) != 0)
        return 0;
    if (strlen(loc) < 8)
        return 0;
    for (i = 0; i < 8; ++i)
        if (lan_fold(loc[i]) != scheme[i])
            return 0;
    return 1;
}


/* Days -> civil date (Howard Hinnant, days since 1970-01-01). */
static inline void lan_civil_from_days(long z, long *yy, unsigned *mm, unsigned *dd)
{
    long era, y, doy;
    unsigned doe, yoe, mp, d, m;

    z += 719468;
    era = (z >= 0 ? z : z - 146096) / 146097;
    doe = (unsigned)(z - era * 146097);
    yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    y = (long)yoe + era * 400;
    doy = (long)doe - (365 * (long)yoe + yoe / 4 - yoe / 100);
    mp = (5u * (unsigned)doy + 2u) / 153u;
    d = (unsigned)doy - (153u * mp + 2u) / 5u + 1u;
    m = mp < 10u ? mp + 3u : mp - 9u;
    *yy = y + (m <= 2u);
    *mm = m;
    *dd = d;
}

/* Format seconds (since 1900 when from1900, else since 1970) as
 * "YYYY-MM-DD HH:MM:SS UTC". Returns 0, or -1 for a pre-1970 1900-epoch input. */
static inline int lan_format_unix(unsigned long secs, int from1900, char *out, unsigned cap)
{
    unsigned long u = secs;
    long days, rem, y;
    unsigned mo, d, hh, mi, ss;

    if (from1900) {
        if (u < 2208988800UL)              /* 1970-01-01 in RFC 868 seconds */
            return -1;
        u -= 2208988800UL;
    }
    days = (long)(u / 86400UL);
    rem = (long)(u % 86400UL);
    hh = (unsigned)(rem / 3600);
    rem %= 3600;
    mi = (unsigned)(rem / 60);
    ss = (unsigned)(rem % 60);
    lan_civil_from_days(days, &y, &mo, &d);
    snprintf(out, cap, "%04ld-%02u-%02u %02u:%02u:%02u UTC", y, mo, d, hh, mi, ss);
    return 0;
}

/* Days since 1970-01-01 of a civil date (the inverse of lan_civil_from_days). */
static inline long lan_days_from_civil(long y, unsigned m, unsigned d)
{
    long era, yoe, doy, doe;

    y -= m <= 2;
    era = (y >= 0 ? y : y - 399) / 400;
    yoe = y - era * 400;
    doy = (153 * (long)(m > 2 ? m - 3 : m + 9) + 2) / 5 + (long)d - 1;
    doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097L + doe - 719468L;
}

/* A time for settime: Unix seconds as digits, or "YYYY-MM-DD HH:MM:SS" (UTC,
 * the T of ISO 8601 for the space, the time optional). 0 and *out, or -1. */
static inline int lan_parse_unix(const char *s, unsigned long *out)
{
    long v[6] = {0, 0, 0, 0, 0, 0};
    int n = 0, k;
    const char *p = s;
    unsigned long u = 0;

    if (!*p)
        return -1;
    for (k = 0; p[k] >= '0' && p[k] <= '9'; ++k)
        u = u * 10 + (unsigned long)(p[k] - '0');
    if (!p[k]) {                              /* all digits */
        *out = u;
        return k ? 0 : -1;
    }
    while (n < 6) {
        int digits = 0;
        v[n] = 0;
        while (*p >= '0' && *p <= '9') {
            v[n] = v[n] * 10 + (*p++ - '0');
            ++digits;
        }
        if (!digits)
            return -1;
        ++n;
        if (!*p)
            break;
        if (!((n < 3 && *p == '-') || (n == 3 && (*p == ' ' || *p == 'T')) ||
              (n > 3 && *p == ':')))
            return -1;
        ++p;
    }
    if (*p || (n != 3 && n != 6) || v[1] < 1 || v[1] > 12 || v[2] < 1 || v[2] > 31 ||
        v[3] > 23 || v[4] > 59 || v[5] > 60 || v[0] < 1970)
        return -1;
    *out = (unsigned long)lan_days_from_civil(v[0], (unsigned)v[1], (unsigned)v[2]) * 86400UL +
           (unsigned long)(v[3] * 3600 + v[4] * 60 + v[5]);
    return 0;
}

/* SNTP/NTP 48-byte request builder + transmit-timestamp parser (RFC 5905).
 * Ready for the future Uthernet II UDP/123 path; timesync uses RFC 868 (TCP/37)
 * today because the maux gateway is TCP-only. */
static inline void lan_sntp_build(unsigned char pkt[48], unsigned long secs1900)
{
    int i;
    for (i = 0; i < 48; ++i)
        pkt[i] = 0;
    pkt[0] = 0x1B;                         /* LI=0, VN=3, Mode=3 (client) */
    pkt[40] = (unsigned char)(secs1900 >> 24);
    pkt[41] = (unsigned char)(secs1900 >> 16);
    pkt[42] = (unsigned char)(secs1900 >> 8);
    pkt[43] = (unsigned char)(secs1900);
}

static inline unsigned long lan_sntp_parse(const unsigned char pkt[48])
{
    return ((unsigned long)pkt[40] << 24) | ((unsigned long)pkt[41] << 16) |
           ((unsigned long)pkt[42] << 8) | (unsigned long)pkt[43];
}

/* Build a ProDOS-legal same-directory temp path for an atomic -o write:
 * "<dir>/httpget.tmp" (or "httpget.tmp" when outfile has no '/'). The basename
 * is fixed at 11 chars, so even a 15-char target fits ProDOS's 15-char limit.
 * Returns 0, or -1 when it would not fit cap. */
static inline int lan_temp_path(const char *outfile, char *tmp, unsigned cap)
{
    const char *slash = strrchr(outfile, '/');
    unsigned dirlen = slash ? (unsigned)(slash - outfile) + 1u : 0u;

    if (dirlen + 11u + 1u > cap)
        return -1;
    if (slash)
        memcpy(tmp, outfile, dirlen);
    strcpy(tmp + dirlen, "httpget.tmp");
    return 0;
}

#endif /* MAUX_LANFMT_H */
