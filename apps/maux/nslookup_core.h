/* nslookup_core.h -- pure C99 matcher core for nslookup's tap walk.
 *
 * A2-709: extracted from nslookup.c so the exact RX wire record can be driven
 * through netd_tap_next + this matcher in the host suite (netd_host_test.c),
 * instead of only being exercised inside the guest binary.
 */
#ifndef MAUX_NSLOOKUP_CORE_H
#define MAUX_NSLOOKUP_CORE_H

#include "../../os/maux/netd/dns_core.h"

/* 1 when pkt/plen is a DNS reply datagram for my_ip from server (source port
 * 53) and *rep holds the parsed message; 0 for anything else. */
static int nslookup_udp_reply(const unsigned char *pkt, int plen,
                              ip4_addr my_ip, ip4_addr server, dns_reply *rep)
{
    ip4_addr sa, da;
    int hl;

    if (plen < 28 || pkt[9] != IP4_PROTO_UDP)
        return 0;
    hl = (int)(pkt[0] & 0x0F) * 4;
    /* A2-667: validate the header length before indexing into the packet
     * (a lying IHL reads past the datagram). */
    if (hl < 20 || hl > plen - 8)
        return 0;
    da = ((ip4_addr)pkt[16] << 24) | ((ip4_addr)pkt[17] << 16) |
         ((ip4_addr)pkt[18] << 8) | pkt[19];
    sa = ((ip4_addr)pkt[12] << 24) | ((ip4_addr)pkt[13] << 16) |
         ((ip4_addr)pkt[14] << 8) | pkt[15];
    if (da != my_ip || sa != server)
        return 0;
    if ((((unsigned)pkt[hl] << 8) | pkt[hl + 1]) != 53)
        return 0;
    return dns_parse_reply(pkt + hl + 8, plen - hl - 8, rep) == 0;
}

#endif /* MAUX_NSLOOKUP_CORE_H */
