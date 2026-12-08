/* a2dump_core.h -- pure-C 80-column tcpdump-lite decoder for a2dump (A2-663).
 *
 * Formats one raw IPv4 datagram into a single diagnostic line:
 *   IP 198.51.100.1 > 198.51.100.2 icmp echo request id=4660 seq=3 len=16
 *   IP 198.51.100.1 > 198.51.100.2 udp 53 > 40000 len=29
 *   IP 198.51.100.2 > 198.51.100.1 tcp 40000 > 23 [PSH,ACK] seq=... ack=... len=...
 * A packet that is not IPv4 (or is too short) still produces a line, so a
 * damaged capture is visible rather than silently dropped. No SDK calls.
 */
#ifndef MAUX_NETD_A2DUMP_CORE_H
#define MAUX_NETD_A2DUMP_CORE_H

#include <stdio.h>
#include <string.h>

#include "ipv4_core.h"

static inline void a2dump_addr(ip4_addr a, char *out, int cap)
{
    snprintf(out, (size_t)cap, "%u.%u.%u.%u",
             (unsigned)((a >> 24) & 0xFF), (unsigned)((a >> 16) & 0xFF),
             (unsigned)((a >> 8) & 0xFF), (unsigned)(a & 0xFF));
}

static inline int a2dump_flags(unsigned char f, char *out, int cap)
{
    static const struct { unsigned char bit; const char *name; } names[] = {
        { 0x02, "SYN" }, { 0x10, "ACK" }, { 0x01, "FIN" }, { 0x04, "RST" },
        { 0x08, "PSH" }, { 0x20, "URG" }
    };
    int used = 0;
    unsigned i;

    if (cap < 2)
        return 0;
    out[0] = '\0';
    for (i = 0; i < sizeof names / sizeof names[0]; i++) {
        int n;
        if (!(f & names[i].bit))
            continue;
        n = snprintf(out + used, (size_t)(cap - used), "%s%s", used ? "," : "", names[i].name);
        if (n < 0 || n >= cap - used)
            break;
        used += n;
    }
    if (!used)
        snprintf(out, (size_t)cap, "none");
    return (int)strlen(out);
}

/* Returns the line length (>= 0), or -1 when cap is too small. */
static inline int a2dump_format(const unsigned char *pkt, int len, char *out, int cap)
{
    char s[16], d[16];
    int hl, ihl_len, proto, n;

    if (!out || cap < 24)
        return -1;
    if (len < IP4_HDR_MIN || (pkt[0] >> 4) != 4) {
        n = snprintf(out, (size_t)cap, "IP ? malformed (v%d len=%d)",
                     len > 0 ? (pkt[0] >> 4) : 0, len);
        return n > 0 ? n : -1;
    }
    hl = (int)(pkt[0] & 0x0F) * 4;
    if (hl < IP4_HDR_MIN || hl > len) {
        n = snprintf(out, (size_t)cap, "IP ? malformed (ihl=%d len=%d)", hl, len);
        return n > 0 ? n : -1;
    }
    proto = pkt[9];
    a2dump_addr(((ip4_addr)pkt[12] << 24) | ((ip4_addr)pkt[13] << 16) | ((ip4_addr)pkt[14] << 8) | pkt[15], s, sizeof s);
    a2dump_addr(((ip4_addr)pkt[16] << 24) | ((ip4_addr)pkt[17] << 16) | ((ip4_addr)pkt[18] << 8) | pkt[19], d, sizeof d);
    ihl_len = len - hl;

    if (proto == IP4_PROTO_ICMP) {
        const unsigned char *ic = pkt + hl;
        const char *kind = "icmp";
        if (ihl_len >= 2) {
            if (ic[0] == IP4_ICMP_ECHO) kind = "icmp echo request";
            else if (ic[0] == IP4_ICMP_ECHO_REPLY) kind = "icmp echo reply";
            else if (ic[0] == 3) kind = "icmp unreachable";
            else if (ic[0] == 11) kind = "icmp time exceeded";
        }
        if (ihl_len >= 8 && (ic[0] == IP4_ICMP_ECHO || ic[0] == IP4_ICMP_ECHO_REPLY)) {
            unsigned id = ((unsigned)ic[4] << 8) | ic[5];
            unsigned seq = ((unsigned)ic[6] << 8) | ic[7];
            n = snprintf(out, (size_t)cap, "IP %s > %s %s id=%u seq=%u len=%d",
                         s, d, kind, id, seq, ihl_len);
        } else {
            n = snprintf(out, (size_t)cap, "IP %s > %s %s type=%u code=%u len=%d",
                         s, d, kind, ihl_len > 0 ? ic[0] : 0, ihl_len > 1 ? ic[1] : 0, ihl_len);
        }
        return n > 0 ? n : -1;
    }
    if (proto == IP4_PROTO_UDP) {
        const unsigned char *u = pkt + hl;
        if (ihl_len >= 8) {
            unsigned sp = ((unsigned)u[0] << 8) | u[1];
            unsigned dp = ((unsigned)u[2] << 8) | u[3];
            n = snprintf(out, (size_t)cap, "IP %s > %s udp %u > %u len=%d", s, d, sp, dp, ihl_len);
        } else {
            n = snprintf(out, (size_t)cap, "IP %s > %s udp (short) len=%d", s, d, ihl_len);
        }
        return n > 0 ? n : -1;
    }
    if (proto == IP4_PROTO_TCP) {
        const unsigned char *t = pkt + hl;
        if (ihl_len >= 20) {
            char fl[24];
            unsigned sp = ((unsigned)t[0] << 8) | t[1];
            unsigned dp = ((unsigned)t[2] << 8) | t[3];
            unsigned long seq = ((unsigned long)t[4] << 24) | ((unsigned long)t[5] << 16) |
                                ((unsigned long)t[6] << 8) | t[7];
            unsigned long ack = ((unsigned long)t[8] << 24) | ((unsigned long)t[9] << 16) |
                                ((unsigned long)t[10] << 8) | t[11];
            a2dump_flags(t[13], fl, sizeof fl);
            n = snprintf(out, (size_t)cap, "IP %s > %s tcp %u > %u [%s] seq=%lu ack=%lu len=%d",
                         s, d, sp, dp, fl, seq, ack, ihl_len - (int)(t[12] >> 4) * 4);
        } else {
            n = snprintf(out, (size_t)cap, "IP %s > %s tcp (short) len=%d", s, d, ihl_len);
        }
        return n > 0 ? n : -1;
    }
    n = snprintf(out, (size_t)cap, "IP %s > %s proto %d len=%d", s, d, proto, ihl_len);
    return n > 0 ? n : -1;
}

#endif /* MAUX_NETD_A2DUMP_CORE_H */
