/* ppp_host_test.c -- host unit tests for the A2-677 PPP core.
 *
 *   gcc -std=c99 -Wall -Wextra -Werror -O2 -I os/maux/netd \
 *       os/maux/netd/ppp_host_test.c os/maux/netd/ppp_core.c
 *
 * Covers RFC 1662 framing (the exact ConfReq vector, FCS-16, escaping), the
 * streaming receiver (CRC corruption, overlong frames, resync), hostile LCP
 * packets, and a full client <-> mock-pppd loopback: LCP open -> IPCP IP+DNS
 * assignment -> IPv4 + VJHC exchange -> Echo -> Terminate.
 */
#include <stdio.h>
#include <string.h>

#include "ppp_core.h"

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

/* Decode one framed response: proto + first info byte (the code). */
static int frame_code(const unsigned char *frame, int flen,
                      unsigned *proto, unsigned char *code)
{
    ppp_rx rx;
    int i, rc = 0;

    ppp_rx_init(&rx);
    for (i = 0; i < flen; i++)
        rc = ppp_rx_byte(&rx, frame[i]);
    if (rc != 1)
        return -1;
    *proto = rx.proto;
    *code = rx.plen > 0 ? rx.buf[rx.info_off] : 0;
    return 0;
}

/* Move one framed packet into dst and return dst's framed response (or 0). */
static int deliver(const unsigned char *frame, int flen, ppp_ctx *dst,
                   unsigned char *resp, int cap)
{
    ppp_rx rx;
    int i, rc = 0;

    ppp_rx_init(&rx);
    for (i = 0; i < flen; i++)
        rc = ppp_rx_byte(&rx, frame[i]);
    if (rc != 1)
        return -1;
    return ppp_input(dst, rx.proto, ppp_rx_info(&rx), rx.plen, resp, cap);
}

/* ---- RFC 1662 framing ---- */

static void test_fcs(void)
{
    /* FF 03 C0 21 01 01 00 0E 01 04 01 28 02 06 00 00 00 00 */
    static const unsigned char body[] = {
        0xFF, 0x03, 0xC0, 0x21, 0x01, 0x01, 0x00, 0x0E, 0x01,
        0x04, 0x01, 0x28, 0x02, 0x06, 0x00, 0x00, 0x00, 0x00
    };
    static const unsigned char with_fcs[] = {
        0xFF, 0x03, 0xC0, 0x21, 0x01, 0x01, 0x00, 0x0E, 0x01,
        0x04, 0x01, 0x28, 0x02, 0x06, 0x00, 0x00, 0x00, 0x00, 0xB6, 0xDB
    };
    uint16_t fcs = (uint16_t)(ppp_fcs16(PPP_INIT_FCS, body, (int)sizeof body) ^ 0xFFFFu);

    check(fcs == 0xDBB6u, "fcs: the LCP ConfReq FCS is 0xDBB6");
    check(ppp_fcs_good(with_fcs, (int)sizeof with_fcs) == 1,
          "fcs: the good residual is 0xF0B8");
    check(ppp_fcs_good(body, (int)sizeof body) == 0,
          "fcs: a body without its FCS is not good");
}

static void test_framing(void)
{
    static const unsigned char info[] = {
        0x01, 0x01, 0x00, 0x0E, 0x01, 0x04, 0x01, 0x28, 0x02,
        0x06, 0x00, 0x00, 0x00, 0x00
    };
    static const unsigned char want[] = {
        0x7E, 0xFF, 0x03, 0xC0, 0x21, 0x01, 0x01, 0x00, 0x0E, 0x01, 0x04,
        0x01, 0x28, 0x02, 0x06, 0x00, 0x00, 0x00, 0x00, 0xB6, 0xDB, 0x7E
    };
    unsigned char frame[64];
    int n = ppp_frame_encode(PPP_PROTO_LCP, info, (int)sizeof info,
                             frame, (int)sizeof frame);

    check(n == (int)sizeof want && memcmp(frame, want, sizeof want) == 0,
          "frame: the LCP Configure-Request matches the RFC 1662 vector");

    /* the unescaped body (the vector has no escapes) decodes directly */
    {
        unsigned char body[64];
        unsigned proto = 0;
        const unsigned char *din = 0;
        int dn = 0, i;

        for (i = 1; i < n - 1; i++)
            body[i - 1] = frame[i];
        check(ppp_frame_decode(body, n - 2, &proto, &din, &dn) == 0 &&
              proto == PPP_PROTO_LCP && dn == (int)sizeof info &&
              memcmp(din, info, sizeof info) == 0,
              "frame: ppp_frame_decode reads the LCP body");
    }

    /* escaping: every $7E/$7D in the payload must come back unchanged */
    {
        static const unsigned char tricky[] = {0x7E, 0x7D, 0x11, 0x13, 0x16, 0x00, 0xFF};
        unsigned char enc[64];
        int i, elen;
        ppp_rx rx;
        int rc = 0;

        elen = ppp_frame_encode(PPP_PROTO_IP, tricky, (int)sizeof tricky,
                                enc, (int)sizeof enc);
        ppp_rx_init(&rx);
        for (i = 0; i < elen; i++)
            rc = ppp_rx_byte(&rx, enc[i]);
        check(rc == 1 && rx.proto == PPP_PROTO_IP && rx.plen == (int)sizeof tricky &&
              memcmp(ppp_rx_info(&rx), tricky, sizeof tricky) == 0,
              "frame: $7E/$7D escapes round-trip through the receiver");
        check(rx.escapes == 2, "frame: exactly the two special bytes were escaped");
    }
}

static void test_rx(void)
{
    /* a corrupted byte before the FCS is a CRC error */
    {
        unsigned char info[4] = {PPP_CONFREQ, 1, 0, 4};
        unsigned char frame[32];
        ppp_rx rx;
        int i, n, rc = 0;

        n = ppp_frame_encode(PPP_PROTO_LCP, info, 4, frame, (int)sizeof frame);
        frame[n - 2] ^= 0x55;
        ppp_rx_init(&rx);
        for (i = 0; i < n; i++)
            rc = ppp_rx_byte(&rx, frame[i]);
        check(rc == -1 && rx.crc_errors == 1, "rx: a corrupted frame is a CRC error");
    }
    /* an overlong frame is dropped at the next FLAG */
    {
        ppp_rx rx;
        int i, rc = 0;

        ppp_rx_init(&rx);
        for (i = 0; i < PPP_MAX_FRAME + 50; i++)
            rc = ppp_rx_byte(&rx, 0x41);
        check(rc == 0 && rx.overflow == 1, "rx: an overlong frame sets overflow");
        rc = ppp_rx_byte(&rx, PPP_FLAG);
        check(rc == -1 && rx.oversize == 1 && rx.resyncs == 1,
              "rx: the FLAG ends the overlong frame and resyncs");
    }
    /* back-to-back frames separated by a single FLAG */
    {
        unsigned char info[4] = {PPP_CONFREQ, 2, 0, 4};
        unsigned char frame[32];
        ppp_rx rx;
        int i, n, good = 0;

        n = ppp_frame_encode(PPP_PROTO_LCP, info, 4, frame, (int)sizeof frame);
        ppp_rx_init(&rx);
        for (i = 0; i < n; i++)
            good += (ppp_rx_byte(&rx, frame[i]) == 1);
        for (i = 0; i < n; i++)
            good += (ppp_rx_byte(&rx, frame[i]) == 1);
        check(good == 2 && rx.frames == 2, "rx: two frames on one stream both complete");
    }
}

/* ---- hostile LCP packets ---- */

static void test_hostile(void)
{
    ppp_ctx c;
    ppp_cfg cfg;
    unsigned char out[64];

    memset(&cfg, 0, sizeof cfg);
    cfg.want_mru = 296;
    ppp_init(&c, &cfg);

    {
        unsigned char info[3] = {PPP_CONFREQ, 1, 0};
        check(ppp_input(&c, PPP_PROTO_LCP, info, 3, out, (int)sizeof out) == 0,
              "hostile: a 3-byte LCP packet is dropped");
        check(c.bad_packets == 1, "hostile: the short packet is counted");
    }
    {
        unsigned char info[8] = {PPP_CONFREQ, 1, 0x00, 0xFF, 1, 4, 1, 0x28};
        check(ppp_input(&c, PPP_PROTO_LCP, info, 8, out, (int)sizeof out) == 0,
              "hostile: a length word past the packet is dropped");
    }
    {
        unsigned char info[6] = {PPP_CONFREQ, 7, 0x00, 0x06, 99, 2};
        unsigned proto = 0;
        unsigned char code = 0;
        int n = ppp_input(&c, PPP_PROTO_LCP, info, 6, out, (int)sizeof out);
        frame_code(out, n, &proto, &code);
        check(n > 0 && proto == PPP_PROTO_LCP && code == PPP_CONFREJ,
              "hostile: an unknown LCP option is rejected");
    }
    {
        unsigned char info[6] = {PPP_CONFREQ, 8, 0x00, 0x06, 1, 0};
        check(ppp_input(&c, PPP_PROTO_LCP, info, 6, out, (int)sizeof out) == 0,
              "hostile: a zero-length option is dropped");
    }
    {
        unsigned char info[4] = {99, 1, 0, 4};
        check(ppp_input(&c, PPP_PROTO_LCP, info, 4, out, (int)sizeof out) == 0,
              "hostile: an unknown LCP code is dropped");
    }
    {
        unsigned char info[4] = {PPP_CONFREQ, 1, 0, 4};
        check(ppp_input(&c, 0x1234, info, 4, out, (int)sizeof out) == 0,
              "hostile: an unknown protocol id is dropped");
    }
}

/* ---- the full client <-> mock-pppd loopback ---- */

static void test_loopback(void)
{
    ppp_ctx cl, sv;
    ppp_cfg cc, sc;
    unsigned char f1[PPP_MAX_FRAME], f2[PPP_MAX_FRAME];
    unsigned char r1[PPP_MAX_FRAME], r2[PPP_MAX_FRAME];
    unsigned proto = 0;
    unsigned char code = 0;
    int n1, n2, m1, m2;

    memset(&cc, 0, sizeof cc);
    memset(&sc, 0, sizeof sc);
    cc.want_mru = 296; cc.want_vjhc = 1; cc.assign_vjhc = 1; cc.magic = 0x4D415558u;
    sc.want_mru = 296; sc.want_vjhc = 1; sc.assign_vjhc = 1; sc.magic = 0x50505050u;
    sc.is_server = 1;
    sc.want_ip = 0x0A4D0001u;      /* the server asks for 10.77.0.1 */
    sc.want_dns = 0x0A4D0001u;
    sc.assign_ip = 0x0A4D0002u;    /* and hands the client 10.77.0.2 */
    sc.assign_dns = 0x0A4D0001u;
    ppp_init(&cl, &cc);
    ppp_init(&sv, &sc);

    /* ---- LCP ---- */
    n1 = ppp_lcp_open(&cl, f1, (int)sizeof f1);
    n2 = ppp_lcp_open(&sv, f2, (int)sizeof f2);
    check(n1 > 0 && n2 > 0, "loop: both LCP Configure-Requests are framed");

    m1 = deliver(f2, n2, &cl, r1, (int)sizeof r1);
    m2 = deliver(f1, n1, &sv, r2, (int)sizeof r2);
    frame_code(r1, m1, &proto, &code);
    check(m1 > 0 && proto == PPP_PROTO_LCP && code == PPP_CONFACK,
          "loop: the client answers Configure-Request with Configure-Ack");
    frame_code(r2, m2, &proto, &code);
    check(m2 > 0 && proto == PPP_PROTO_LCP && code == PPP_CONFACK,
          "loop: the server answers Configure-Request with Configure-Ack");

    check(deliver(r2, m2, &cl, f1, (int)sizeof f1) == 0 &&
          deliver(r1, m1, &sv, f2, (int)sizeof f2) == 0,
          "loop: Configure-Ack produces no further packet");
    check(cl.lcp_open && sv.lcp_open, "loop: LCP reaches OPENED on both sides");
    check(cl.mtu == 296 && sv.mtu == 296, "loop: LCP negotiates the 296-byte MRU");
    check(cl.lcp.state == PPP_ST_OPENED, "loop: the client's LCP state is OPENED");

    /* ---- IPCP ---- */
    n1 = ppp_ipcp_open(&cl, f1, (int)sizeof f1);
    n2 = ppp_ipcp_open(&sv, f2, (int)sizeof f2);
    check(n1 > 0 && n2 > 0, "loop: both IPCP Configure-Requests are framed");

    m2 = deliver(f1, n1, &sv, r2, (int)sizeof r2);
    frame_code(r2, m2, &proto, &code);
    check(m2 > 0 && proto == PPP_PROTO_IPCP && code == PPP_CONFNAK,
          "loop: the server Naks the 0.0.0.0 address request");

    m1 = deliver(f2, n2, &cl, r1, (int)sizeof r1);
    frame_code(r1, m1, &proto, &code);
    check(m1 > 0 && proto == PPP_PROTO_IPCP && code == PPP_CONFACK,
          "loop: the client acks the server's own address request");

    n1 = deliver(r2, m2, &cl, f1, (int)sizeof f1);   /* apply the Nak, resend */
    frame_code(f1, n1, &proto, &code);
    check(n1 > 0 && proto == PPP_PROTO_IPCP && code == PPP_CONFREQ,
          "loop: the client resends Configure-Request with the assigned IP");

    m2 = deliver(f1, n1, &sv, r2, (int)sizeof r2);
    frame_code(r2, m2, &proto, &code);
    check(m2 > 0 && proto == PPP_PROTO_IPCP && code == PPP_CONFACK,
          "loop: the server acks the assigned address");

    check(deliver(r2, m2, &cl, f1, (int)sizeof f1) == 0 &&
          deliver(r1, m1, &sv, f2, (int)sizeof f2) == 0,
          "loop: IPCP Configure-Ack produces no further packet");
    check(cl.ipcp_open && sv.ipcp_open, "loop: IPCP reaches OPENED on both sides");
    check(cl.local_ip == 0x0A4D0002u, "loop: the client learns its assigned IP 10.77.0.2");
    check(cl.peer_ip == 0x0A4D0001u, "loop: the client learns the peer IP 10.77.0.1");
    check(cl.local_dns == 0x0A4D0001u, "loop: the client learns its DNS 10.77.0.1");
    check(sv.local_ip == 0x0A4D0001u && sv.peer_ip == 0x0A4D0002u,
          "loop: the server sees the mirror image of the addresses");
    check(cl.vjhc_on && sv.vjhc_on, "loop: RFC 1144 VJHC is negotiated both ways");
    check(cl.up && sv.up, "loop: the link is up after IPCP");

    /* ---- IPv4 + VJHC data ---- */
    {
        unsigned char pkt[40];
        int i, f;
        for (i = 0; i < (int)sizeof pkt; i++)
            pkt[i] = (unsigned char)i;
        f = ppp_send(&cl, PPP_PROTO_IP, pkt, (int)sizeof pkt, f1, (int)sizeof f1);
        deliver(f1, f, &sv, r1, (int)sizeof r1);
        check(sv.ip_rx == 1, "loop: the server receives an IPv4 datagram");
    }
    {
        unsigned char vj[12];
        int f;
        memset(vj, 0xAB, sizeof vj);
        f = ppp_send(&cl, PPP_PROTO_VJHC_TCP, vj, (int)sizeof vj, f1, (int)sizeof f1);
        deliver(f1, f, &sv, r1, (int)sizeof r1);
        check(sv.vjhc_rx == 1, "loop: the server receives a VJHC-compressed TCP packet");
    }

    /* ---- Echo ---- */
    {
        int e = ppp_lcp_echo(&cl, (const unsigned char *)"hi", 2, f1, (int)sizeof f1);
        int rep = deliver(f1, e, &sv, f2, (int)sizeof f2);
        frame_code(f2, rep, &proto, &code);
        check(rep > 0 && proto == PPP_PROTO_LCP && code == PPP_ECHOREP,
              "loop: the server answers Echo-Request with Echo-Reply");
        deliver(f2, rep, &cl, r1, (int)sizeof r1);
        check(cl.lcp.echorep == 1, "loop: the client counts the Echo-Reply");
        check(sv.lcp.echoreq == 1, "loop: the server counts the Echo-Request");
    }

    /* ---- Terminate ---- */
    {
        int t = ppp_lcp_terminate(&cl, f1, (int)sizeof f1);
        int ack = deliver(f1, t, &sv, f2, (int)sizeof f2);
        frame_code(f2, ack, &proto, &code);
        check(ack > 0 && proto == PPP_PROTO_LCP && code == PPP_TERMACK,
              "loop: the server answers Terminate-Request with Terminate-Ack");
        deliver(f2, ack, &cl, r1, (int)sizeof r1);
        check(cl.lcp.state == PPP_ST_STOPPED && sv.lcp.state == PPP_ST_STOPPED,
              "loop: both sides stop");
        check(!cl.up && !sv.up, "loop: the link is down after Terminate");
    }
}

int main(void)
{
    test_fcs();
    test_framing();
    test_rx();
    test_hostile();
    test_loopback();
    printf("ppp_host_test: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
