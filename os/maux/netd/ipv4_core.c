/* ipv4_core.c -- IPv4 + ICMP + UDP core (A2-661). Freestanding; no allocation. */
#include "ipv4_core.h"

static uint16_t be16(const unsigned char *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}
static void put16(unsigned char *p, uint16_t v)
{
    p[0] = (unsigned char)(v >> 8);
    p[1] = (unsigned char)v;
}
static uint32_t be32(const unsigned char *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}
static void put32(unsigned char *p, uint32_t v)
{
    p[0] = (unsigned char)(v >> 24);
    p[1] = (unsigned char)(v >> 16);
    p[2] = (unsigned char)(v >> 8);
    p[3] = (unsigned char)v;
}

void ip4_init(ip4_core *c, ip4_addr ip, ip4_addr netmask, ip4_addr gateway, uint16_t mtu)
{
    c->ip = ip;
    c->netmask = netmask;
    c->gateway = gateway;
    c->mtu = (mtu < IP4_MTU_MIN) ? IP4_MTU_MIN : (mtu > IP4_MTU_MAX ? IP4_MTU_MAX : mtu);
    c->id = 1;
    c->tap = 0;
    c->tap_ctx = 0;
    c->rx = c->tx = c->bad = c->fragments = c->dropped = c->no_reply = 0;
    c->icmp_rx = c->icmp_tx = c->udp_rx = c->udp_tx = 0;
}

void ip4_set_tap(ip4_core *c, ip4_tap_fn fn, void *ctx)
{
    c->tap = fn;
    c->tap_ctx = ctx;
}

ip4_addr ip4_route(const ip4_core *c, ip4_addr dst)
{
    if (dst == c->ip)
        return dst;
    if ((dst & c->netmask) == (c->ip & c->netmask))
        return dst;
    return c->gateway;
}

int ip4_parse(const unsigned char *p, int len, int *ihl, int *proto, int *totlen)
{
    int hl, tl;

    if (len < IP4_HDR_MIN || (p[0] >> 4) != 4)
        return IP4_DROP_BAD;
    hl = (int)(p[0] & 0x0F) * 4;
    if (hl < IP4_HDR_MIN || hl > len)
        return IP4_DROP_BAD;
    tl = be16(p + 2);
    if (tl < hl || tl > len)
        return IP4_DROP_BAD;
    if (ip_checksum(p, hl) != 0)      /* the header, checksum field included */
        return IP4_DROP_CKSUM;
    if ((be16(p + 6) & 0x3FFF) != 0)  /* MF set or a non-zero fragment offset */
        return IP4_DROP_FRAG;
    if (ihl) *ihl = hl;
    if (proto) *proto = p[9];
    if (totlen) *totlen = tl;
    return IP4_OK;
}

int ip4_build(ip4_core *c, ip4_addr src, ip4_addr dst, unsigned char proto,
              int payloadlen, unsigned char tos, unsigned char ttl,
              unsigned char *out, int cap)
{
    int total = IP4_HDR_MIN + payloadlen;

    if (payloadlen < 0 || total > (int)c->mtu || total > cap)
        return -1;
    out[0] = 0x45;
    out[1] = tos;
    put16(out + 2, (uint16_t)total);
    put16(out + 4, c->id++);
    put16(out + 6, 0);                /* no fragmentation on this link */
    out[8] = ttl;
    out[9] = proto;
    put16(out + 10, 0);
    put32(out + 12, src);
    put32(out + 16, dst);
    put16(out + 10, ip_checksum(out, IP4_HDR_MIN));
    return IP4_HDR_MIN;
}

static uint16_t udp_cksum(ip4_addr src, ip4_addr dst, const unsigned char *udp, int udplen)
{
    uint32_t s = 0;
    int i;

    s += (src >> 16) & 0xFFFFu;
    s += src & 0xFFFFu;
    s += (dst >> 16) & 0xFFFFu;
    s += dst & 0xFFFFu;
    s += IP4_PROTO_UDP;
    s += (uint32_t)udplen;
    for (i = 0; i + 1 < udplen; i += 2)
        s += ((uint32_t)udp[i] << 8) | (uint32_t)udp[i + 1];
    if (i < udplen)
        s += (uint32_t)udp[i] << 8;
    while (s >> 16)
        s = (s & 0xFFFFu) + (s >> 16);
    return (uint16_t)~s;
}

int ip4_send_udp(ip4_core *c, ip4_addr dst, uint16_t sport, uint16_t dport,
                 const unsigned char *payload, int plen, unsigned char *out, int cap)
{
    int udplen = 8 + plen;
    uint16_t ck;

    if (plen < 0)
        return -1;
    if (ip4_build(c, c->ip, dst, IP4_PROTO_UDP, udplen, 0, 64, out, cap) < 0)
        return -1;
    put16(out + 20, sport);
    put16(out + 22, dport);
    put16(out + 24, (uint16_t)udplen);
    put16(out + 26, 0);
    for (int i = 0; i < plen; i++)
        out[28 + i] = payload[i];
    ck = udp_cksum(c->ip, dst, out + 20, udplen);
    put16(out + 26, ck ? ck : 0xFFFFu);
    c->udp_tx++;
    c->tx++;
    if (c->tap)
        c->tap(c->tap_ctx, out, IP4_HDR_MIN + udplen, IP4_TAP_TX);
    return IP4_HDR_MIN + udplen;
}

int udp_check(const unsigned char *pkt, int len)
{
    int hl = (int)(pkt[0] & 0x0F) * 4;
    int ulen;

    if (len < hl + 8)
        return 0;
    ulen = be16(pkt + hl + 4);
    if (ulen < 8 || hl + ulen > len)
        return 0;
    return udp_cksum(be32(pkt + 12), be32(pkt + 16), pkt + hl, ulen) == 0;
}

int icmp_echo_reply(const unsigned char *req, int len, unsigned char *out, int cap)
{
    int i;

    if (len < 8 || req[0] != IP4_ICMP_ECHO || len > cap)
        return -1;
    for (i = 0; i < len; i++)
        out[i] = req[i];
    out[0] = IP4_ICMP_ECHO_REPLY;
    put16(out + 2, 0);
    put16(out + 2, ip_checksum(out, len));
    return len;
}

int icmp_echo_request(ip4_core *c, ip4_addr dst, uint16_t id, uint16_t seq,
                      const unsigned char *payload, int plen, unsigned char *out, int cap)
{
    int msglen = 8 + plen;

    if (plen < 0 || ip4_build(c, c->ip, dst, IP4_PROTO_ICMP, msglen, 0, 64, out, cap) < 0)
        return -1;
    out[20] = IP4_ICMP_ECHO;
    out[21] = 0;
    put16(out + 22, 0);
    put16(out + 24, id);
    put16(out + 26, seq);
    for (int i = 0; i < plen; i++)
        out[28 + i] = payload[i];
    put16(out + 22, ip_checksum(out + 20, msglen));
    c->icmp_tx++;
    c->tx++;
    if (c->tap)
        c->tap(c->tap_ctx, out, IP4_HDR_MIN + msglen, IP4_TAP_TX);
    return IP4_HDR_MIN + msglen;
}

int ip4_handle(ip4_core *c, const unsigned char *pkt, int len,
               unsigned char *out, int cap)
{
    int hl, proto, tl, rc, reply;

    c->rx++;
    if (c->tap)
        c->tap(c->tap_ctx, pkt, len, IP4_TAP_RX);
    rc = ip4_parse(pkt, len, &hl, &proto, &tl);
    if (rc == IP4_DROP_CKSUM) {
        c->bad++;
        c->dropped++;
        return 0;
    }
    if (rc == IP4_DROP_FRAG) {
        c->fragments++;
        c->dropped++;
        return 0;
    }
    if (rc != IP4_OK) {
        c->bad++;
        c->dropped++;
        return 0;
    }
    if (proto == IP4_PROTO_ICMP) {
        const unsigned char *icmp = pkt + hl;
        int icmplen = tl - hl;
        if (icmplen < 8 || icmp[0] != IP4_ICMP_ECHO)
            return 0;
        c->icmp_rx++;
        reply = icmp_echo_reply(icmp, icmplen, out + IP4_HDR_MIN, cap - IP4_HDR_MIN);
        if (reply < 0)
            return 0;
        if (ip4_build(c, c->ip, be32(pkt + 12), IP4_PROTO_ICMP, reply, 0, 64,
                      out, cap) < 0)
            return 0;
        c->icmp_tx++;
        c->tx++;
        if (c->tap)
            c->tap(c->tap_ctx, out, IP4_HDR_MIN + reply, IP4_TAP_TX);
        return IP4_HDR_MIN + reply;
    }
    if (proto == IP4_PROTO_UDP) {
        int ulen = tl - hl;
        uint16_t sport, dport;
        if (ulen < 8)
            return 0;
        if (!udp_check(pkt, len)) {
            c->bad++;
            c->dropped++;
            return 0;
        }
        c->udp_rx++;
        sport = be16(pkt + hl);
        dport = be16(pkt + hl + 2);
        if (dport != IP4_UDP_ECHO) {
            c->no_reply++;         /* e.g. a DNS query for the resolver */
            return 0;
        }
        /* UDP echo (port 7): swap ports and addresses, keep the payload */
        {
            int plen = ulen - 8;
            int n = ip4_send_udp(c, be32(pkt + 12), dport, sport,
                                 pkt + hl + 8, plen, out, cap);
            return n < 0 ? 0 : n;
        }
    }
    c->dropped++;
    return 0;
}
