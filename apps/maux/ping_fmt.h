/* ping_fmt.h -- pure C99 CLI/stats core for the maux ping utility.
 *
 * Zero maux-only headers: compiles under host gcc -std=c99 -Wall -Wextra
 * -Werror and llvm-mos, so it is unit-tested on Linux (ping_host_test.c) and
 * shipped unchanged on the 6502.
 */
#ifndef MAUX_PING_FMT_H
#define MAUX_PING_FMT_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PING_HOST_MAX   64
#define PING_TARGET_MAX 80

/* Normalize host [+ optional -p port] to "host:port" (default port 80).
 * Rejects empty host, whitespace/control in the host, a missing/non-numeric/
 * 0/>65535 port, "host:port" combined with a separate port, and overflow.
 * Returns 0, or -1. */
static int ping_normalize_target(const char *host, const char *port_opt,
                                 char *out, unsigned cap)
{
    char hbuf[PING_HOST_MAX], pbuf[8];
    const char *colon;
    unsigned hlen, i;
    long port = 80;

    if (!host || !*host)
        return -1;
    colon = strrchr(host, ':');
    if (colon) {
        char *end;
        hlen = (unsigned)(colon - host);
        if (colon[1] == '\0' || port_opt)
            return -1;
        port = strtol(colon + 1, &end, 10);
        if (*end != '\0' || port < 1 || port > 65535)
            return -1;
    } else {
        hlen = (unsigned)strlen(host);
        if (port_opt) {
            char *end;
            port = strtol(port_opt, &end, 10);
            if (*end != '\0' || port < 1 || port > 65535)
                return -1;
        }
    }
    if (hlen == 0 || hlen >= sizeof hbuf)
        return -1;
    memcpy(hbuf, host, hlen);
    hbuf[hlen] = '\0';
    for (i = 0; i < hlen; ++i) {
        unsigned char c = (unsigned char)hbuf[i];
        if (c <= ' ' || c == 0x7F)
            return -1;
    }
    snprintf(pbuf, sizeof pbuf, "%ld", port);
    if (hlen + 1 + (unsigned)strlen(pbuf) + 1 > cap)
        return -1;
    memcpy(out, hbuf, hlen);
    out[hlen] = ':';
    strcpy(out + hlen + 1, pbuf);
    return 0;
}

struct ping_stats {
    unsigned tx, rx;
    unsigned min_ms, max_ms;
    unsigned long sum_ms;
};

static void ping_stats_init(struct ping_stats *s)
{
    s->tx = s->rx = 0;
    s->min_ms = 0xFFFFu;   /* 16-bit sentinel (llvm-mos int is 16-bit) */
    s->max_ms = 0;
    s->sum_ms = 0;
}

static void ping_stats_record_ok(struct ping_stats *s, unsigned ms)
{
    s->tx++;
    s->rx++;
    s->sum_ms += ms;
    if (ms < s->min_ms)
        s->min_ms = ms;
    if (ms > s->max_ms)
        s->max_ms = ms;
}

static void ping_stats_record_fail(struct ping_stats *s)
{
    s->tx++;
}

/* 0-rx safe: no divide-by-zero. */
static int ping_loss_pct(const struct ping_stats *s)
{
    if (s->tx == 0)
        return 0;
    return (int)((100UL * (s->tx - s->rx)) / s->tx);
}

static unsigned ping_avg_ms(const struct ping_stats *s)
{
    return s->rx ? (unsigned)(s->sum_ms / s->rx) : 0;
}

static unsigned ping_min_ms(const struct ping_stats *s)
{
    return s->rx ? s->min_ms : 0;
}

/* Per-probe line: "64 bytes from <host>: seq=N time=T ms" or a timeout line. */
static int ping_format_probe(char *buf, unsigned cap, const char *host,
                             unsigned seq, int ok, unsigned ms)
{
    if (ok)
        return snprintf(buf, cap, "64 bytes from %s: seq=%u time=%u ms", host, seq, ms);
    return snprintf(buf, cap, "Request timeout for seq=%u", seq);
}

/* Summary: "<tx> packets transmitted, <rx> received, <loss>%% packet loss"
 * then "rtt min/avg/max = a/b/c ms". */
static int ping_format_summary(char *buf, unsigned cap, const struct ping_stats *s)
{
    return snprintf(buf, cap,
        "%u packets transmitted, %u received, %d%% packet loss\n"
        "rtt min/avg/max = %u/%u/%u ms",
        s->tx, s->rx, ping_loss_pct(s), ping_min_ms(s), ping_avg_ms(s), s->max_ms);
}

#endif /* MAUX_PING_FMT_H */
