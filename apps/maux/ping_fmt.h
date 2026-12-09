/* ping_fmt.h -- pure C99 CLI/stats core for the maux ping utility.
 *
 * Zero maux-only headers: compiles under host gcc -std=c99 -Wall -Wextra
 * -Werror and llvm-mos, so it is unit-tested on Linux (ping_host_test.c) and
 * shipped unchanged on the 6502.
 */
#ifndef MAUX_PING_FMT_H
#define MAUX_PING_FMT_H

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PING_HOST_MAX   64
#define PING_TARGET_MAX 80

#define PING_MODE_GATEWAY 0 /* netd CmdPing: host:port -> TCP, bare host -> ICMP */
#define PING_MODE_ICMP    1 /* real ICMP echo via netd (bare IPs only) */

/* True when pkt[0:len] is an ICMP echo reply carrying id/seq. Pure: the
 * tap-scan loop calls this per datagram. Validates the IHL before
 * indexing, like the nslookup tap walk. */
static int ping_icmp_match(const unsigned char *pkt, int len, unsigned id, unsigned seq)
{
    int hl;

    if (len < 28 || pkt[9] != 1)   /* IP protocol 1 = ICMP */
        return 0;
    hl = (int)(pkt[0] & 0x0F) * 4;
    if (hl < 20 || hl + 8 > len)
        return 0;
    if (pkt[hl] != 0)                       /* echo reply only */
        return 0;
    if ((((unsigned)pkt[hl + 4] << 8) | pkt[hl + 5]) != (id & 0xFFFFu))
        return 0;
    return (((unsigned)pkt[hl + 6] << 8) | pkt[hl + 7]) == (seq & 0xFFFFu);
}

/* 1 when s is a dotted-decimal IPv4 address (four 0-255 groups). */
static int ping_is_ipv4(const char *s)
{
    int g, v, digits;

    if (!s || !*s)
        return 0;
    for (g = 0; g < 4; g++) {
        if (*s < '0' || *s > '9')
            return 0;
        v = 0;
        digits = 0;
        while (*s >= '0' && *s <= '9') {
            v = v * 10 + (*s - '0');
            if (v > 255)
                return 0;
            digits++;
            s++;
        }
        if (!digits || digits > 3)
            return 0;
        if (g < 3) {
            if (*s != '.')
                return 0;
            s++;
        }
    }
    return *s == '\0';
}

/* Pick the probe mode. -I forces ICMP via netd, -T forces the gateway TCP
 * probe (both is a usage error, reported as -1). An explicit port or a
 * non-IP name always uses the gateway, which is the only path that resolves
 * names; a bare IPv4 with netd present uses real ICMP echo, and every other
 * bare host goes to the gateway, which does real ICMP itself. No ":80" is
 * ever appended implicitly. */
static int ping_pick_mode(int force_icmp, int force_tcp, int explicit_port,
                          int is_ip, int netd_present)
{
    if (force_icmp && force_tcp)
        return -1;
    if (force_icmp)
        return PING_MODE_ICMP;
    if (force_tcp)
        return PING_MODE_GATEWAY;
    if (explicit_port)
        return PING_MODE_GATEWAY;
    if (!is_ip)
        return PING_MODE_GATEWAY;
    return netd_present ? PING_MODE_ICMP : PING_MODE_GATEWAY;
}

/* Build the gateway target from host [+ optional -p port]. An explicit port
 * (via ":port" or -p) yields "host:port"; a bare host is sent as-is so the
 * gateway resolves it and does real ICMP. -T asks for the TCP probe, so it
 * appends the default :80 (not silently: the user requested TCP). Rejects
 * empty host, whitespace/control in the host, a missing/non-numeric/0/>65535
 * port, "host:port" combined with a separate port, and overflow.
 * Returns 0, or -1. */
static int ping_build_target(const char *host, const char *port_opt, int force_tcp,
                             char *out, unsigned cap)
{
    char hbuf[PING_HOST_MAX], pbuf[8];
    const char *colon;
    unsigned hlen, i;
    long port = 0;
    int have_port = 0;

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
        have_port = 1;
    } else {
        hlen = (unsigned)strlen(host);
        if (port_opt) {
            char *end;
            port = strtol(port_opt, &end, 10);
            if (*end != '\0' || port < 1 || port > 65535)
                return -1;
            have_port = 1;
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
    if (!have_port) {
        if (!force_tcp) {
            if (hlen + 1 > cap)
                return -1;
            memcpy(out, hbuf, hlen + 1);
            return 0;
        }
        port = 80;
        have_port = 1;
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

/* Header: "PING <host>" or, once the resolved address is known and differs,
 * "PING <host> (<ip>)" (classic Linux shape). */
static int ping_format_header(char *buf, unsigned cap, const char *host,
                              const char *ip)
{
    if (ip && *ip && strcmp(ip, host) != 0)
        return snprintf(buf, cap, "PING %s (%s)", host, ip);
    return snprintf(buf, cap, "PING %s", host);
}

/* Per-probe line: "64 bytes from <from>: seq=N time=T ms" or a timeout line.
 * <from> is the resolved IPv4 when known, else the target the user named. */
static int ping_format_probe(char *buf, unsigned cap, const char *from,
                             unsigned seq, int ok, unsigned ms)
{
    if (ok)
        return snprintf(buf, cap, "64 bytes from %s: seq=%u time=%u ms", from, seq, ms);
    return snprintf(buf, cap, "Request timeout for seq=%u", seq);
}

/* A2-709: LLVM-MOS's printf is only reliably safe with one conversion per
 * call -- the guest printed the old six-specifier summary as far as
 * "2 packets transmitted, " and then stopped. Append one conversion at a
 * time; %% is avoided too (the percent goes through %s). */
static int ping_addf(char *buf, unsigned cap, int n, const char *fmt, ...)
{
    va_list ap;
    int m;

    if (n < 0 || (unsigned)n >= cap)
        return n < 0 ? 0 : (int)cap - 1;
    va_start(ap, fmt);
    m = vsnprintf(buf + n, cap - (unsigned)n, fmt, ap);
    va_end(ap);
    if (m < 0)
        return n;
    if ((unsigned)m >= cap - (unsigned)n)
        return (int)cap - 1;
    return n + m;
}

/* Summary: "<tx> packets transmitted, <rx> received, <loss>%% packet loss"
 * then "rtt min/avg/max = a/b/c ms". */
static int ping_format_summary(char *buf, unsigned cap, const struct ping_stats *s)
{
    int n = 0;

    n = ping_addf(buf, cap, n, "%u", s->tx);
    n = ping_addf(buf, cap, n, "%s", " packets transmitted, ");
    n = ping_addf(buf, cap, n, "%u", s->rx);
    n = ping_addf(buf, cap, n, "%s", " received, ");
    n = ping_addf(buf, cap, n, "%d", ping_loss_pct(s));
    n = ping_addf(buf, cap, n, "%s", "% packet loss\n");
    n = ping_addf(buf, cap, n, "%s", "rtt min/avg/max = ");
    n = ping_addf(buf, cap, n, "%u", ping_min_ms(s));
    n = ping_addf(buf, cap, n, "%s", "/");
    n = ping_addf(buf, cap, n, "%u", ping_avg_ms(s));
    n = ping_addf(buf, cap, n, "%s", "/");
    n = ping_addf(buf, cap, n, "%u", s->max_ms);
    n = ping_addf(buf, cap, n, "%s", " ms");
    return n;
}

#endif /* MAUX_PING_FMT_H */
