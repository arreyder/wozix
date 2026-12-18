/* ping_fmt.h -- pure C99 CLI/stats core for the maux ping utility.
 *
 * Zero maux-only headers: compiles under host gcc -std=c99 -Wall -Wextra
 * -Werror and llvm-mos, so it is unit-tested on Linux (ping_host_test.c) and
 * shipped unchanged on the 6502. The probe-path choice, the serial-gateway
 * guard and the refusal text are pure too: the caller passes in what the
 * machine has (a netd config, a socket chip at boot, a polled serial line)
 * and the decisions run in the host suite with no 6502 at hand.
 */
#ifndef MAUX_PING_FMT_H
#define MAUX_PING_FMT_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PING_HOST_MAX   64
#define PING_TARGET_MAX 80

#define PING_MODE_GATEWAY 0 /* the serial a2netgw line: host:port -> TCP, bare host -> ICMP */
#define PING_MODE_ICMP    1 /* real ICMP echo via netd (bare IPs only) */
#define PING_MODE_CHIP    2 /* TCP connect probe on the network chip (ksock) */
#define PING_MODE_CHIP_ICMP 3 /* real ICMP echo on the chip itself (W5100 IPRAW) */

/* Refusals: no probe runs, ping exits 2. */
#define PING_MODE_ERR_USAGE     (-1) /* -I with -T, -I with -S */
#define PING_MODE_ERR_CHIP_ICMP (-2) /* bare IP, no netd, chip present: no ICMP path */

/* ping_serial_block() reasons. */
#define PING_SERIAL_OK   0
#define PING_SERIAL_HELD 1 /* a polled serial terminal (getty) holds the SSC */
#define PING_SERIAL_CHIP 2 /* a network chip is present */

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
    if (pkt[hl] != 0 || pkt[hl + 1] != 0)   /* echo reply, code 0 only */
        return 0;
    if ((((unsigned)pkt[hl + 4] << 8) | pkt[hl + 5]) != (id & 0xFFFFu))
        return 0;
    return (((unsigned)pkt[hl + 6] << 8) | pkt[hl + 7]) == (seq & 0xFFFFu);
}

/* RFC 1071 16-bit one's-complement checksum over buf[0:len]: sum of the
 * big-endian 16-bit words (a trailing odd byte is the high byte of the
 * last word), carries folded back in, result complemented. A buffer
 * carrying a correct checksum field sums to 0. Pure; 32-bit accumulator
 * so host and 16-bit-int targets agree. */
static unsigned ping_icmp_checksum(const unsigned char *buf, int len)
{
    unsigned long sum = 0;
    int i;

    if (!buf || len < 0)
        return 0;
    for (i = 0; i + 1 < len; i += 2)
        sum += ((unsigned long)buf[i] << 8) | buf[i + 1];
    if (i < len)
        sum += (unsigned long)buf[i] << 8;
    while (sum & 0xFFFF0000UL)
        sum = (sum & 0xFFFFUL) + (sum >> 16);
    sum &= 0xFFFFUL;
    return (unsigned)((~sum) & 0xFFFFUL);
}

/* Build an ICMP Echo Request (type 8, code 0) in buf: identifier and
 * sequence in network order, payload bytes at offset 8, checksum filled
 * in. Returns the message length (8 + plen), or -1 when the buffer is
 * too small or the arguments are unusable. */
static int ping_icmp_build(unsigned char *buf, unsigned cap, unsigned id,
                           unsigned seq, const unsigned char *payload,
                           unsigned plen)
{
    unsigned total = 8u + plen;
    unsigned cksum;
    unsigned i;

    if (!buf || total > cap || (plen && !payload))
        return -1;
    buf[0] = 8;
    buf[1] = 0;
    buf[2] = 0;
    buf[3] = 0;
    buf[4] = (unsigned char)((id >> 8) & 0xFFu);
    buf[5] = (unsigned char)(id & 0xFFu);
    buf[6] = (unsigned char)((seq >> 8) & 0xFFu);
    buf[7] = (unsigned char)(seq & 0xFFu);
    for (i = 0; i < plen; i++)
        buf[8 + i] = payload[i];
    cksum = ping_icmp_checksum(buf, (int)total);
    buf[2] = (unsigned char)((cksum >> 8) & 0xFFu);
    buf[3] = (unsigned char)(cksum & 0xFFu);
    return (int)total;
}

/* 1 when msg[0:len] is a bare ICMP Echo Reply (type 0, code 0) with a
 * valid checksum and the expected identifier/sequence. */
static int ping_icmp_match_msg(const unsigned char *msg, int len,
                               unsigned id, unsigned seq)
{
    if (!msg || len < 8)
        return 0;
    if (msg[0] != 0 || msg[1] != 0)         /* reply, code 0 only */
        return 0;
    if (ping_icmp_checksum(msg, len) != 0)
        return 0;
    if ((((unsigned)msg[4] << 8) | msg[5]) != (id & 0xFFFFu))
        return 0;
    return (((unsigned)msg[6] << 8) | msg[7]) == (seq & 0xFFFFu);
}

/* 1 when pkt[0:len] is a full IPv4 datagram (IP header included) carrying such a reply for id/seq:
 * protocol 1, sane IHL, valid ICMP checksum, matching id/seq. */
static int ping_icmp_reply_valid(const unsigned char *pkt, int len,
                                 unsigned id, unsigned seq)
{
    int hl;

    if (!pkt || len < 28 || pkt[9] != 1)
        return 0;
    hl = (int)(pkt[0] & 0x0F) * 4;
    if (hl < 20 || hl + 8 > len)
        return 0;
    return ping_icmp_match_msg(pkt + hl, len - hl, id, seq);
}

/* A2-1636: what a KSOCK_IPRAW read returns. A real W5100 Sn_MR_IPRAW socket
 * frames each packet as [peer IP(4)][length(2)][IP payload] (datasheet
 * 5.2.3); the driver strips that 6-byte header, so a read carries the bare
 * ICMP message. A datagram that still has its IPv4 header (version 4 in the
 * high nibble; an echo reply starts with type 0) is accepted as well. */
static int ping_icmp_rx_valid(const unsigned char *pkt, int len,
                              unsigned id, unsigned seq)
{
    if (!pkt || len < 8)
        return 0;
    if ((pkt[0] & 0xF0) == 0x40)
        return ping_icmp_reply_valid(pkt, len, id, seq);
    return ping_icmp_match_msg(pkt, len, id, seq);
}

/* 1 when arg asks for help (-h or --help): help exits 0. */
static int ping_is_help(const char *arg)
{
    return arg && (strcmp(arg, "-h") == 0 || strcmp(arg, "--help") == 0);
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

/* Pick the probe path.
 *
 *   -I forces ICMP via netd; -T forces a TCP-connect probe (both together,
 *      or -I with -S, is a usage error, reported as PING_MODE_ERR_USAGE).
 *   is_ip is the host's own IPv4 test (a separate -p port never hides it),
 *      netd_present is netd's config being readable, chip_present is a
 *      socket chip the kernel driver found at boot, and serial_requested
 *      is -S (or MAUX_NET_BACKEND=netd): the serial a2netgw line, wanted.
 *
 * An explicit port probes the chip on a literal IPv4 when one is present
 * and otherwise goes to the gateway. A bare host (no port, not -T, not -S)
 * is a real ICMP echo: on the chip itself (W5100 IPRAW, PING_MODE_CHIP_ICMP)
 * when a chip is present -- the caller resolves names over the chip's own
 * DNS (maux_resolve_chip) so no serial gateway is touched -- else via netd
 * when it is there, else the gateway, guarded like every serial fallback.
 * No ":80" is ever appended implicitly. -I keeps its netd meaning. */
static int ping_pick_mode(int force_icmp, int force_tcp, int explicit_port,
                          int is_ip, int netd_present, int chip_present,
                          int serial_requested)
{
    if (force_icmp && (force_tcp || serial_requested))
        return PING_MODE_ERR_USAGE;
    if (force_icmp)
        return PING_MODE_ICMP;
    if (serial_requested)
        return PING_MODE_GATEWAY;
    if (explicit_port || force_tcp)
        return (is_ip && chip_present) ? PING_MODE_CHIP : PING_MODE_GATEWAY;
    if (chip_present)
        return PING_MODE_CHIP_ICMP;
    if (netd_present && is_ip)
        return PING_MODE_ICMP;
    return PING_MODE_GATEWAY;
}

/* ping_is_ipv4() on the host part of "host[:port]" (a separate -p port is
 * never part of `host`). */
static int ping_host_is_ipv4(const char *host, const char *port_opt)
{
    const char *colon;
    char hbuf[PING_HOST_MAX];
    unsigned n;

    if (port_opt)
        return ping_is_ipv4(host);
    colon = host ? strrchr(host, ':') : 0;
    if (!colon)
        return ping_is_ipv4(host);
    n = (unsigned)(colon - host);
    if (n == 0 || n >= sizeof hbuf)
        return 0;
    memcpy(hbuf, host, n);
    hbuf[n] = '\0';
    return ping_is_ipv4(hbuf);
}

/* Parse the built target "a.b.c.d:port" for the chip probe path (the port
 * is always explicit there). Fills ip[4] and *port; 0, or -1 on malformed
 * input. */
static int ping_parse_chip_target(const char *spec, unsigned char ip[4],
                                  unsigned *port)
{
    unsigned i, v;

    if (!spec)
        return -1;
    for (i = 0; i < 4; ++i) {
        unsigned digits = 0;
        v = 0;
        while (*spec >= '0' && *spec <= '9') {
            v = v * 10 + (unsigned)(*spec++ - '0');
            if (++digits > 3 || v > 255)
                return -1;
        }
        if (!digits)
            return -1;
        ip[i] = (unsigned char)v;
        if (i < 3 && *spec++ != '.')
            return -1;
    }
    if (*spec++ != ':')
        return -1;
    if (*spec < '1' || *spec > '9') /* the port is decimal, never 0 */
        return -1;
    v = 0;
    while (*spec >= '0' && *spec <= '9') {
        v = v * 10 + (unsigned)(*spec++ - '0');
        if (v > 65535)
            return -1;
    }
    if (*spec)
        return -1;
    *port = v;
    return 0;
}

/* May the serial a2netgw gateway be used? 0 = run, else a reason for
 * ping_format_refusal(). A serial console in polled use (getty holds the
 * SSC in SSC_CMD_POLLED) is never stomped by default, and neither is a
 * machine with a network chip: both need the explicit request (-S). */
static int ping_serial_block(int chip_present, int line_held,
                             int serial_requested)
{
    if (serial_requested)
        return PING_SERIAL_OK;
    if (line_held)
        return PING_SERIAL_HELD;
    if (chip_present)
        return PING_SERIAL_CHIP;
    return PING_SERIAL_OK;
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

/* Per-probe line: "64 bytes: seq=N time=T ms" or a timeout line. The
 * address lives in the once-printed header ("PING name (a.b.c.d)"), so the
 * probe does not repeat it: msh captures a command substitution through a
 * pipe that stops near 124 bytes (A2-713), and repeating the address pushed
 * the summary's "2 received" past the cutoff on every two-reply run. */
static int ping_format_probe(char *buf, unsigned cap, const char *from,
                             unsigned seq, int ok, unsigned ms)
{
    (void)from;
    if (ok)
        return snprintf(buf, cap, "64 bytes: seq=%u time=%u ms", seq, ms);
    return snprintf(buf, cap, "Request timeout for seq=%u", seq);
}

/* A2-709: the guest LLVM-MOS printer truncated the six-specifier summary
 * after "2 packets transmitted, " (an snprintf/call with vsnprintf appends
 * stopped at the same place), so assemble the summary with plain byte
 * appends -- no printf machinery at all. */
static int ping_append(char *buf, unsigned cap, int n, const char *s)
{
    while (*s && (unsigned)n + 1 < cap)
        buf[n++] = *s++;
    if ((unsigned)n < cap)
        buf[n] = '\0';
    return n;
}

static int ping_append_u(char *buf, unsigned cap, int n, unsigned v)
{
    char tmp[5];
    int k = 0;

    do {
        tmp[k++] = (char)('0' + (v % 10u));
        v /= 10u;
    } while (v && k < (int)sizeof tmp);
    while (k > 0 && (unsigned)n + 1 < cap)
        buf[n++] = tmp[--k];
    if ((unsigned)n < cap)
        buf[n] = '\0';
    return n;
}

/* Summary: "<tx> packets transmitted, <rx> received, <loss>% packet loss"
 * then "rtt min/avg/max = a/b/c ms". */
static int ping_format_summary(char *buf, unsigned cap, const struct ping_stats *s)
{
    int n = 0;

    n = ping_append_u(buf, cap, n, s->tx);
    n = ping_append(buf, cap, n, " packets transmitted, ");
    n = ping_append_u(buf, cap, n, s->rx);
    n = ping_append(buf, cap, n, " received, ");
    n = ping_append_u(buf, cap, n, (unsigned)ping_loss_pct(s));
    n = ping_append(buf, cap, n, "% packet loss\n");
    n = ping_append(buf, cap, n, "rtt min/avg/max = ");
    n = ping_append_u(buf, cap, n, ping_min_ms(s));
    n = ping_append(buf, cap, n, "/");
    n = ping_append_u(buf, cap, n, ping_avg_ms(s));
    n = ping_append(buf, cap, n, "/");
    n = ping_append_u(buf, cap, n, s->max_ms);
    n = ping_append(buf, cap, n, " ms");
    return n;
}

/* One clear stderr line for a refused transport (a ping_serial_block()
 * reason or PING_MODE_ERR_CHIP_ICMP). Byte appends like the summary: the
 * guest LLVM-MOS printer truncated multi-specifier snprintf output (A2-709).
 * Returns the length (no trailing NUL counted). */
static int ping_format_refusal(char *buf, unsigned cap, int reason,
                               const char *host)
{
    int n = 0;

    n = ping_append(buf, cap, n, "ping: ");
    n = ping_append(buf, cap, n, host && *host ? host : "target");
    n = ping_append(buf, cap, n, ": ");
    switch (reason) {
    case PING_SERIAL_HELD:
        n = ping_append(buf, cap, n,
            "getty is holding the serial console (ttya0 in polled mode); ");
        n = ping_append(buf, cap, n,
            "use a host:port chip probe, or -S to ask for the serial gateway");
        break;
    case PING_SERIAL_CHIP:
        n = ping_append(buf, cap, n,
            "a network chip is present; the serial gateway needs -S ");
        n = ping_append(buf, cap, n, "(chip targets are host:port)");
        break;
    case PING_MODE_ERR_CHIP_ICMP:
        n = ping_append(buf, cap, n,
            "ICMP needs netd (not running) and the chip does TCP only; ");
        n = ping_append(buf, cap, n,
            "use -T or host:port for a chip probe, or -S for the serial gateway");
        break;
    default:
        n = ping_append(buf, cap, n, "probe transport refused");
        break;
    }
    n = ping_append(buf, cap, n, "\n");
    return n;
}

#endif /* MAUX_PING_FMT_H */
