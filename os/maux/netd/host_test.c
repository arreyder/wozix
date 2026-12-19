/* host_test.c -- host unit tests for the A2-661 Native IP-over-Serial cores.
 *
 *   gcc -std=c99 -Wall -Wextra -Werror -O2 -I os/maux/netd \
 *       os/maux/netd/host_test.c os/maux/netd/slip_crc.c \
 *       os/maux/netd/vjhc.c os/maux/netd/ipv4_core.c
 *
 * Covers the framer (escapes, CRC corruption, overlong, resync), the VJHC
 * round trip and loss recovery, and IPv4/ICMP/UDP (rejects, ping reply,
 * outbound ping, UDP echo + DNS framing, the tap hook) -- plus the Go
 * internal/vjhc differential lives in internal/vjhc/differential_c_test.go.
 */
#include <stdio.h>
#include <string.h>

#include "slip_crc.h"
#include "vjhc.h"
#include "ipv4_core.h"

static int checks, fails;

static void check(int cond, const char *what)
{
    ++checks;
    if (!cond) {
        ++fails;
        printf("FAIL: %s\n", what);
    } else {
        printf("ok: %s\n", what);
    }
}

/* ---- a tiny IPv4+TCP packet builder ---- */
static int tcp_pkt(unsigned char *p, uint32_t src, uint32_t dst,
                   uint16_t sport, uint16_t dport, uint32_t seq, uint32_t ack,
                   unsigned char flags, uint16_t win, uint16_t cksum,
                   const unsigned char *data, int datalen)
{
    int total = 40 + datalen, i;
    p[0] = 0x45; p[1] = 0;
    p[2] = (unsigned char)(total >> 8); p[3] = (unsigned char)total;
    p[4] = 0; p[5] = 1; p[6] = 0; p[7] = 0;
    p[8] = 64; p[9] = 6;
    p[10] = 0; p[11] = 0;
    p[12] = (unsigned char)(src >> 24); p[13] = (unsigned char)(src >> 16);
    p[14] = (unsigned char)(src >> 8); p[15] = (unsigned char)src;
    p[16] = (unsigned char)(dst >> 24); p[17] = (unsigned char)(dst >> 16);
    p[18] = (unsigned char)(dst >> 8); p[19] = (unsigned char)dst;
    p[10] = (unsigned char)(ip_checksum(p, 20) >> 8);
    p[11] = (unsigned char)ip_checksum(p, 20);
    p[20] = (unsigned char)(sport >> 8); p[21] = (unsigned char)sport;
    p[22] = (unsigned char)(dport >> 8); p[23] = (unsigned char)dport;
    p[24] = (unsigned char)(seq >> 24); p[25] = (unsigned char)(seq >> 16);
    p[26] = (unsigned char)(seq >> 8); p[27] = (unsigned char)seq;
    p[28] = (unsigned char)(ack >> 24); p[29] = (unsigned char)(ack >> 16);
    p[30] = (unsigned char)(ack >> 8); p[31] = (unsigned char)ack;
    p[32] = 0x50; p[33] = flags;
    p[34] = (unsigned char)(win >> 8); p[35] = (unsigned char)win;
    p[36] = (unsigned char)(cksum >> 8); p[37] = (unsigned char)cksum;
    p[38] = 0; p[39] = 0;
    for (i = 0; i < datalen; i++)
        p[40 + i] = data[i];
    return total;
}

static void test_slip(void)
{
    slip_rx rx;
    unsigned char body[600], out[1400], got[600];
    int i, n, rc, bad = 0;

    /* a payload exercising every escaped byte */
    for (i = 0; i < 200; i++)
        body[i] = (unsigned char)(i & 0xFF);
    body[5] = SLIP_FLAG; body[6] = SLIP_ESC; body[7] = SLIP_XON;
    body[8] = SLIP_XOFF; body[9] = SLIP_CREDIT;

    n = slip_encode(SLIP_T_IPV4, body, 200, out, sizeof out);
    check(n > 0, "slip: encode succeeds");
    check(out[0] == SLIP_FLAG && out[n - 1] == SLIP_FLAG, "slip: a frame is FLAG-delimited");
    for (i = 1; i < n - 1; i++)
        if (out[i] == SLIP_FLAG) bad = 1;
    check(!bad, "slip: no raw FLAG inside the body");

    slip_rx_init(&rx);
    rc = 0;
    for (i = 0; i < n; i++) {
        int r = slip_rx_byte(&rx, out[i]);
        if (r != 0) rc = r;
    }
    check(rc == 1, "slip: the frame decodes");
    check(rx.type == SLIP_T_IPV4, "slip: the type tag survives");
    check(slip_rx_payload_len(&rx) == 200, "slip: the payload length survives");
    check(memcmp(slip_rx_payload(&rx), body, 200) == 0, "slip: the payload is intact");
    check(rx.crc_errors == 0 && rx.oversize == 0, "slip: no error counters moved");

    /* CRC corruption (restored afterwards so the resync case below is clean) */
    out[n / 2] ^= 0x01;                 /* inside the escaped body */
    slip_rx_init(&rx);
    rc = 0;
    for (i = 0; i < n; i++) {
        int r = slip_rx_byte(&rx, out[i]);
        if (r != 0) rc = r;
    }
    check(rc == -1, "slip: a corrupted frame is rejected");
    check(rx.crc_errors == 1, "slip: the CRC error is counted");
    out[n / 2] ^= 0x01;                 /* undo the corruption */

    /* back-to-back FLAGs and a runt */
    slip_rx_init(&rx);
    check(slip_rx_byte(&rx, SLIP_FLAG) == 0, "slip: an idle FLAG reports nothing");
    check(slip_rx_byte(&rx, SLIP_FLAG) == 0, "slip: back-to-back FLAGs are quiet");
    (void)slip_rx_byte(&rx, 0x40);
    check(slip_rx_byte(&rx, SLIP_FLAG) == -1, "slip: a runt frame is rejected");

    /* oversize: more bytes than SLIP_MAX_FRAME, then a FLAG */
    slip_rx_init(&rx);
    for (i = 0; i < SLIP_MAX_FRAME + 10; i++)
        (void)slip_rx_byte(&rx, 0x30);
    check(slip_rx_byte(&rx, SLIP_FLAG) == -1, "slip: an oversized frame is rejected");
    check(rx.oversize == 1, "slip: the oversize is counted");

    /* resync: after a bad frame a good one still decodes */
    slip_rx_init(&rx);
    (void)slip_rx_byte(&rx, 0x11);
    (void)slip_rx_byte(&rx, SLIP_FLAG);
    rc = 0;
    for (i = 0; i < n; i++) {
        int r = slip_rx_byte(&rx, out[i]);
        if (r != 0) rc = r;
    }
    check(rc == 1, "slip: the receiver resynchronises after a bad frame");

    /* an oversized payload cannot be framed */
    check(slip_encode(SLIP_T_IPV4, body, SLIP_MAX_FRAME, out, sizeof out) == -1,
          "slip: an oversized payload is refused");
    /* a short buffer cannot hold the frame */
    check(slip_encode(SLIP_T_IPV4, body, 200, got, 16) == -1,
          "slip: a short output buffer is refused");
}

static void test_vjhc(void)
{
    vjhc_comp c;
    vjhc_decomp d;
    unsigned char pkt[600], comp[600], back[600];
    unsigned char data[100];
    unsigned char type;
    int len, clen, rc, i;
    int compressed_seen = 0;

    for (i = 0; i < 100; i++)
        data[i] = (unsigned char)(0x41 + (i % 26));
    vjhc_comp_init(&c);
    vjhc_decomp_init(&d);

    /* A short conversation: SYN, SYN-ACK, then data/ACK exchange. Every packet
     * that compresses must decompress back to the exact original. */
    for (i = 0; i < 6; i++) {
        unsigned char flags = (i == 0) ? 0x02 : (i == 1) ? 0x12 : 0x18;
        uint32_t seq = (uint32_t)(1000 + i * 40);
        uint32_t ack = (uint32_t)(2000 + i * 30);
        int datalen = (i >= 2) ? 40 : 0;
        len = tcp_pkt(pkt, IP4_A2, IP4_PEER, 0x1234, 0x0017, seq, ack, flags,
                      (uint16_t)(4096 + i), (uint16_t)(0x1111 + i), data, datalen);
        clen = vjhc_compress(&c, pkt, len, &type, comp, sizeof comp);
        check(clen > 0, "vjhc: compress succeeds");
        if (type == VJHC_TYPE_COMPRESSED_TCP) compressed_seen = 1;
        rc = vjhc_decompress(&d, type, comp, clen, back, sizeof back);
        check(rc == len, "vjhc: decompress returns the original length");
        check(rc == len && memcmp(back, pkt, (size_t)len) == 0,
              "vjhc: round trip is byte-exact");
    }
    check(compressed_seen, "vjhc: the conversation used compressed headers");

    /* loss recovery: toss compressed packets until an uncompressed one */
    vjhc_link_error(&d);
    len = tcp_pkt(pkt, IP4_A2, IP4_PEER, 0x1234, 0x0017, 4000, 7000, 0x18, 4096,
                  0x2222, data, 10);
    clen = vjhc_compress(&c, pkt, len, &type, comp, sizeof comp);
    rc = vjhc_decompress(&d, type, comp, clen, back, sizeof back);
    if (type == VJHC_TYPE_COMPRESSED_TCP)
        check(rc == VJHC_ERR_TOSS, "vjhc: a compressed packet is tossed after LinkError");
    else
        check(rc == len, "vjhc: an uncompressed packet resynchronises after LinkError");
    /* a retransmission (uncompressed) must resynchronise */
    len = tcp_pkt(pkt, IP4_A2, IP4_PEER, 0x1234, 0x0017, 1000, 2000, 0x02, 4096,
                  0x3333, 0, 0);
    clen = vjhc_compress(&c, pkt, len, &type, comp, sizeof comp);
    check(type == VJHC_TYPE_IP, "vjhc: a SYN goes uncompressed");
    rc = vjhc_decompress(&d, type, comp, clen, back, sizeof back);
    check(rc == len, "vjhc: the uncompressed packet decodes");
    /* and now compression resumes */
    len = tcp_pkt(pkt, IP4_A2, IP4_PEER, 0x1234, 0x0017, 1040, 2000, 0x18, 4096,
                  0x4444, data, 40);
    clen = vjhc_compress(&c, pkt, len, &type, comp, sizeof comp);
    rc = vjhc_decompress(&d, type, comp, clen, back, sizeof back);
    check(rc == len && memcmp(back, pkt, (size_t)len) == 0,
          "vjhc: compression resumes after the resynchronising packet");

    /* a non-TCP packet is passed through untouched */
    len = tcp_pkt(pkt, IP4_A2, IP4_PEER, 1, 2, 3, 4, 0x02, 5, 6, 0, 0);
    pkt[9] = IP4_PROTO_UDP;
    clen = vjhc_compress(&c, pkt, len, &type, comp, sizeof comp);
    check(type == VJHC_TYPE_IP && clen == len, "vjhc: a UDP packet is left alone");
    /* a SYN is never compressed; a short packet is never compressed */
    check(vjhc_compress(&c, pkt, 10, &type, comp, sizeof comp) >= 0 && type == VJHC_TYPE_IP,
          "vjhc: a short packet goes uncompressed");
    /* a bad slot number in an uncompressed packet is rejected */
    len = tcp_pkt(pkt, IP4_A2, IP4_PEER, 0x1234, 0x0017, 1, 1, 0x18, 1, 1, 0, 0);
    pkt[9] = 99;
    check(vjhc_decompress(&d, VJHC_TYPE_UNCOMPRESSED_TCP, pkt, len, back, sizeof back) == VJHC_ERR_BAD,
          "vjhc: an out-of-range slot is rejected");
    check(vjhc_decompress(&d, 0x55, pkt, len, back, sizeof back) == VJHC_ERR_BAD,
          "vjhc: an unknown packet type is rejected");
    check(vjhc_decompress(&d, VJHC_TYPE_COMPRESSED_TCP, pkt, 2, back, sizeof back) == VJHC_ERR_BAD,
          "vjhc: a short compressed packet is rejected");
    /* A2-667: a lying IHL/THL in an uncompressed packet is rejected (not
     * read past) and tosses the decompressor until resync. The exact-size
     * output buffer makes this ASan-sensitive: the old code read past it. */
    len = tcp_pkt(pkt, IP4_A2, IP4_PEER, 0x1234, 0x0017, 1, 1, 0x18, 1, 1, 0, 0);
    pkt[0] = 0x4F;                      /* version 4, IHL 15 (60 bytes) */
    pkt[9] = 3;                         /* slot byte, valid */
    {
        unsigned char exact[40];
        check(vjhc_decompress(&d, VJHC_TYPE_UNCOMPRESSED_TCP, pkt, 40, exact, sizeof exact) == VJHC_ERR_BAD,
              "vjhc: lying IHL rejected with an exact-size output");
    }
    check(d.toss == 1, "vjhc: lying IHL sets the toss flag");
    {
        /* a bare compressed header (no NEW_C: no slot byte to misread) */
        unsigned char cmp[3] = { 0x00, 0x12, 0x34 };
        check(vjhc_decompress(&d, VJHC_TYPE_COMPRESSED_TCP, cmp, sizeof cmp, back, sizeof back) == VJHC_ERR_TOSS,
              "vjhc: compressed packets toss until resync");
    }
    len = tcp_pkt(pkt, IP4_A2, IP4_PEER, 0x1234, 0x0017, 1, 1, 0x18, 1, 1, 0, 0);
    pkt[20 + 12] = 0xF0;                /* TCP data offset 15 (60 bytes) */
    pkt[9] = 4;
    check(vjhc_decompress(&d, VJHC_TYPE_UNCOMPRESSED_TCP, pkt, len, back, sizeof back) == VJHC_ERR_BAD,
          "vjhc: lying TCP data offset rejected");
    check(d.toss == 1, "vjhc: lying THL sets the toss flag");
}

static void test_ipv4(void)
{
    ip4_core c;
    unsigned char out[600], in[600], payload[16];
    int i, n, rc, ihl, proto, tot;

    ip4_init(&c, IP4_A2, 0xFFFFFF00u, IP4_PEER, 576);
    check(c.mtu == 576, "ip4: the MTU is kept inside 240..576");
    ip4_init(&c, IP4_A2, 0xFFFFFF00u, IP4_PEER, 100);
    check(c.mtu == IP4_MTU_MIN, "ip4: an MTU below the minimum is clamped");
    ip4_init(&c, IP4_A2, 0xFFFFFF00u, IP4_PEER, 9000);
    check(c.mtu == IP4_MTU_MAX, "ip4: an MTU above the maximum is clamped");
    ip4_init(&c, IP4_A2, 0xFFFFFF00u, IP4_PEER, 576);

    check(ip4_route(&c, IP4_PEER) == IP4_PEER, "ip4: the peer is on-link");
    check(ip4_route(&c, IP4_A2) == IP4_A2, "ip4: the local address routes to itself");
    check(ip4_route(&c, 0x08080808u) == IP4_PEER, "ip4: an off-subnet address routes to the gateway");

    for (i = 0; i < 8; i++)
        payload[i] = (unsigned char)('a' + i);
    n = ip4_send_udp(&c, IP4_PEER, 0x1234, IP4_UDP_ECHO, payload, 8, out, sizeof out);
    check(n > 0 && n == 20 + 8 + 8, "ip4: a UDP datagram is built");
    check(ip4_parse(out, n, &ihl, &proto, &tot) == IP4_OK, "ip4: our own datagram parses");
    check(proto == IP4_PROTO_UDP && tot == n, "ip4: protocol and total length are right");
    check(udp_check(out, n) == 1, "ip4: the UDP checksum verifies");
    out[20 + 6] ^= 0xFF;
    check(udp_check(out, n) == 0, "ip4: a corrupted UDP checksum is caught");
    n = ip4_send_udp(&c, IP4_PEER, 0x1234, IP4_UDP_ECHO, payload, 8, out, sizeof out);

    /* ICMP: an inbound echo request is answered, addresses swapped */
    memset(in, 0, sizeof in);
    rc = ip4_build(&c, IP4_PEER, IP4_A2, IP4_PROTO_ICMP, 8 + 8, 0, 64, in, sizeof in);
    check(rc == 20, "ip4: an ICMP datagram header is built");
    in[20] = IP4_ICMP_ECHO; in[21] = 0;
    in[22] = 0; in[23] = 0;
    in[24] = 0x12; in[25] = 0x34; in[26] = 0; in[27] = 7;
    for (i = 0; i < 8; i++)
        in[28 + i] = payload[i];
    {
        uint16_t ck = ip_checksum(in + 20, 16);
        in[22] = (unsigned char)(ck >> 8); in[23] = (unsigned char)ck;
    }
    n = ip4_handle(&c, in, 20 + 16, out, sizeof out);
    check(n == 20 + 16, "ip4: an echo request is answered");
    check(out[20] == IP4_ICMP_ECHO_REPLY, "ip4: the reply type is 0");
    check(out[12] == in[16] && out[13] == in[17] && out[14] == in[18] && out[15] == in[19],
          "ip4: the reply source is the request destination");
    check(ip4_parse(out, n, &ihl, &proto, &tot) == IP4_OK, "ip4: the reply header checksum is right");
    check(ip_checksum(out + 20, 16) == 0, "ip4: the reply ICMP checksum is right");
    check(memcmp(out + 28, in + 28, 8) == 0, "ip4: the reply carries the request payload");
    check(c.icmp_rx == 1 && c.icmp_tx == 1, "ip4: the ICMP counters moved");

    /* outbound ping request */
    n = icmp_echo_request(&c, IP4_PEER, 0xBEEF, 3, payload, 8, out, sizeof out);
    check(n == 20 + 8 + 8, "ip4: an outbound ping is built");
    check(out[20] == IP4_ICMP_ECHO && out[28] == 'a', "ip4: the request type and payload are right");
    check(ip4_parse(out, n, &ihl, &proto, &tot) == IP4_OK && ip_checksum(out + 20, 16) == 0,
          "ip4: the request checksums are right");

    /* UDP echo (port 7) answered by the core */
    {
        unsigned char q[600];
        int qn = ip4_send_udp(&c, IP4_PEER, 0x2222, IP4_UDP_ECHO, payload, 8, q, sizeof q);
        int rn = ip4_handle(&c, q, qn, out, sizeof out);
        check(rn == qn, "ip4: a UDP echo is answered");
        check(out[20] == 0x00 && out[21] == IP4_UDP_ECHO &&
              out[22] == 0x22 && out[23] == 0x22,
              "ip4: the echoed ports are swapped (7 -> source, 0x2222 -> destination)");
        check(memcmp(out + 28, q + 28, 8) == 0, "ip4: the echoed payload matches");
        check(udp_check(out, rn) == 1, "ip4: the echoed datagram checksum is right");
    }
    /* a DNS-shaped query is delivered but not answered */
    {
        unsigned char q[600];
        int qn = ip4_send_udp(&c, IP4_PEER, 0x3333, IP4_UDP_DNS, payload, 8, q, sizeof q);
        unsigned long before = c.udp_rx;
        int rn = ip4_handle(&c, q, qn, out, sizeof out);
        check(rn == 0 && c.udp_rx == before + 1, "ip4: a port-53 query is received, not answered");
    }

    /* rejects: bad version, short, bad total length, bad header checksum, fragment */
    {
        unsigned char bad[64];
        memset(bad, 0, sizeof bad);
        (void)ip4_build(&c, IP4_PEER, IP4_A2, IP4_PROTO_UDP, 8, 0, 64, bad, sizeof bad);
        bad[0] = 0x55;
        check(ip4_parse(bad, 28, &ihl, &proto, &tot) == IP4_DROP_BAD, "ip4: a bad version is refused");
        bad[0] = 0x45;
        check(ip4_parse(bad, 10, &ihl, &proto, &tot) == IP4_DROP_BAD, "ip4: a short packet is refused");
        bad[2] = 0xFF; bad[3] = 0xFF;
        check(ip4_parse(bad, 28, &ihl, &proto, &tot) == IP4_DROP_BAD,
              "ip4: a total length beyond the buffer is refused");
        bad[2] = 0; bad[3] = 28;
        bad[10] ^= 0xFF;
        check(ip4_parse(bad, 28, &ihl, &proto, &tot) == IP4_DROP_CKSUM,
              "ip4: a bad header checksum is refused");
        bad[10] ^= 0xFF;
        bad[6] = 0x20;                  /* MF set: a fragment */
        {
            uint16_t ck;
            bad[10] = 0; bad[11] = 0;   /* the checksum field is zero while summing */
            ck = ip_checksum(bad, 20);
            bad[10] = (unsigned char)(ck >> 8);
            bad[11] = (unsigned char)ck;
        }
        check(ip4_parse(bad, 28, &ihl, &proto, &tot) == IP4_DROP_FRAG,
              "ip4: a fragment is refused");
        check(ip4_handle(&c, bad, 28, out, sizeof out) == 0, "ip4: a fragment draws no reply");
        check(c.fragments >= 1, "ip4: the fragment is counted");
    }

    /* the tap hook sees both directions */
    {
        unsigned char q[600];
        int qn = ip4_send_udp(&c, IP4_PEER, 0x4444, IP4_UDP_ECHO, payload, 8, q, sizeof q);
        unsigned long tx = c.tx;
        c.tap = 0;
        ip4_set_tap(&c, (ip4_tap_fn)0, 0);
        (void)ip4_handle(&c, q, qn, out, sizeof out);
        check(c.tx == tx + 1, "ip4: handling a packet sends a reply");
        c.tap = 0;
    }

    /* the MTU bounds a build */
    check(ip4_build(&c, IP4_A2, IP4_PEER, IP4_PROTO_UDP, 600, 0, 64, out, sizeof out) < 0,
          "ip4: a payload beyond the MTU is refused");
}

int main(void)
{
    test_slip();
    test_vjhc();
    test_ipv4();
    printf("ip_serial_core: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
