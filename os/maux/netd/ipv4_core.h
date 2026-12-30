/* ipv4_core.h -- IPv4 + ICMP + UDP core for Native IP-over-Serial (A2-661).
 *
 * Freestanding (<stdint.h> only), no allocation, 65C02-clean: the same file is
 * host-tested with gcc and cross-compiled with llvm-mos -Oz. It is the packet
 * layer that sits between the SLIP/CRC framer and Batch B's netd.
 *
 * Rules come from docs/hardware/native-ipv4.md: the Apple and peer use
 * configured link addresses, the link MTU is 240..576 bytes, and the core
 * answers the peer's pings and UDP echo while also building outbound pings and
 * UDP (so DNS over port 53 and UDP echo port 7 work). Every rejected packet is
 * counted and
 * dropped, never guessed at: bad version, short/over-long lengths, a bad header
 * checksum and fragments are all refused.
 *
 * The tap hook is called with the datagram in place (no copy) for both
 * directions, so a2dump can print raw frames.
 */
#ifndef MAUX_NETD_IPV4_CORE_H
#define MAUX_NETD_IPV4_CORE_H

#include <stdint.h>
#include "vjhc.h"

#define IP4_HDR_MIN    20
#define IP4_MTU_MIN    240
#define IP4_MTU_MAX    576

#define IP4_PROTO_ICMP 1
#define IP4_PROTO_TCP  6
#define IP4_PROTO_UDP  17

#define IP4_ICMP_ECHO_REPLY 0
#define IP4_ICMP_ECHO       8

#define IP4_UDP_ECHO 7
#define IP4_UDP_DNS  53

#define IP4_PORT_DNS 53

typedef uint32_t ip4_addr;

#define IP4_A2   0x0A4D0002u   /* IPv4 address -- the Apple end */
#define IP4_PEER 0x0A4D0001u   /* IPv4 address -- the host end */

#define IP4_TAP_RX 0
#define IP4_TAP_TX 1
typedef void (*ip4_tap_fn)(void *ctx, const unsigned char *pkt, int len, int dir);

/* Reasons ip4_handle() dropped a packet (also counted). */
#define IP4_OK        0
#define IP4_DROP_BAD   1
#define IP4_DROP_FRAG  2
#define IP4_DROP_PROTO 3
#define IP4_DROP_CKSUM 4

typedef struct {
    ip4_addr ip, netmask, gateway;
    uint16_t mtu;
    uint16_t id;
    ip4_tap_fn tap;
    void *tap_ctx;
    unsigned long rx, tx, bad, fragments, dropped, no_reply;
    unsigned long icmp_rx, icmp_tx, udp_rx, udp_tx;
} ip4_core;

void ip4_init(ip4_core *c, ip4_addr ip, ip4_addr netmask, ip4_addr gateway, uint16_t mtu);
void ip4_set_tap(ip4_core *c, ip4_tap_fn fn, void *ctx);

/* Next hop for dst: dst itself on-link, otherwise the gateway. */
ip4_addr ip4_route(const ip4_core *c, ip4_addr dst);

/* Validate an IPv4 header. Returns 0 and fills ihl/proto/totlen, or a
 * IP4_DROP_* reason. Fragments are reported as IP4_DROP_FRAG. */
int ip4_parse(const unsigned char *p, int len, int *ihl, int *proto, int *totlen);

/* Write an IPv4 header for a payloadlen-byte payload. Returns the header length
 * (ip4_parse-able) or -1 when it will not fit the MTU or cap. */
int ip4_build(ip4_core *c, ip4_addr src, ip4_addr dst, unsigned char proto,
              int payloadlen, unsigned char tos, unsigned char ttl,
              unsigned char *out, int cap);

/* Build an ICMP Echo Reply for the Echo Request in req (ICMP message only).
 * Returns the ICMP message length, or -1. */
int icmp_echo_reply(const unsigned char *req, int len, unsigned char *out, int cap);

/* Build an outbound ICMP Echo Request datagram for dst. Returns the datagram
 * length, or -1. */
int icmp_echo_request(ip4_core *c, ip4_addr dst, uint16_t id, uint16_t seq,
                      const unsigned char *payload, int plen,
                      unsigned char *out, int cap);

/* Build a UDP datagram (pseudo-header checksum, RFC 768). Returns the datagram
 * length, or -1. A checksum of 0 is transmitted as 0xFFFF. */
int udp_build(ip4_core *c, ip4_addr src, ip4_addr dst, uint16_t sport,
              uint16_t dport, const unsigned char *payload, int plen,
              unsigned char *out, int cap);

/* Verify a received UDP datagram's pseudo-header checksum. Returns 1 good,
 * 0 bad/malformed. */
int udp_check(const unsigned char *pkt, int len);

/* Handle one received datagram. A reply (if any) is written to out and its
 * length returned; 0 means "nothing to send back" (the reason is counted).
 * The tap hook sees RX for pkt and TX for out, in both cases without a copy. */
int ip4_handle(ip4_core *c, const unsigned char *pkt, int len,
               unsigned char *out, int cap);

/* Build an outbound UDP datagram and offer it to the tap as TX. */
int ip4_send_udp(ip4_core *c, ip4_addr dst, uint16_t sport, uint16_t dport,
                 const unsigned char *payload, int plen,
                 unsigned char *out, int cap);

#endif /* MAUX_NETD_IPV4_CORE_H */
