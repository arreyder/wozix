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
                                int *port, char *path, unsigned pathcap)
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
        *port = (int)v;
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

/* Scan one received chunk into the bounded header accumulator hdr[0..*hlen)
 * (cap bytes). Returns 1 when the CRLFCRLF terminator is found (*hlen is then
 * the header length including it, *j advanced past it), 0 when more bytes are
 * needed, or -1 when the header would exceed cap -- fail closed, never
 * indexing past hdr[cap-1] (A2-515: the old inline loop read OOB on >512 B). */
static inline int lan_head_scan(const char *chunk, unsigned n, unsigned *j,
                                char *hdr, unsigned *hlen, unsigned cap)
{
    unsigned i = *j;
    while (i < n) {
        if (*hlen >= cap)
            return -1;
        hdr[*hlen] = chunk[i];
        ++*hlen;
        ++i;
        if (*hlen >= 4 && hdr[*hlen - 4] == '\r' && hdr[*hlen - 3] == '\n' &&
            hdr[*hlen - 2] == '\r' && hdr[*hlen - 1] == '\n') {
            *j = i;
            return 1;
        }
    }
    *j = i;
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
