/* tcp_host_test.c -- HOST-only test for tcp_core (A2-711).
 *
 * Two tcp_ctx instances are wired through packet queues for loopback flows,
 * and hand-built raw segments (own checksum code) drive the malformed
 * matrix. Nothing here touches a device, a socket, or the network.
 */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "tcp_core.h"
#include "slip_crc.h"
#include "vjhc.h"

static int checks, fails;
#define CHECK(cond, msg) do { \
    checks++; \
    if (!(cond)) { fails++; printf("FAIL %s:%d %s\n", __FILE__, __LINE__, msg); } \
} while (0)

#define QMAX 64
#define PKTMAX 600
typedef struct {
    tcp_ctx tcp;
    unsigned char q[QMAX][PKTMAX];
    int qlen[QMAX];
    int qn;
    ip4_addr ip;
} end_t;

static void tx_cb(void *ctx, const unsigned char *pkt, int len)
{
    end_t *e = (end_t *)ctx;
    if (e->qn >= QMAX || len > PKTMAX) {
        printf("FAIL tx queue overflow len=%d n=%d\n", len, e->qn);
        fails++;
        return;
    }
    memcpy(e->q[e->qn], pkt, (size_t)len);
    e->qlen[e->qn] = len;
    e->qn++;
}

static void end_init(end_t *e, ip4_addr ip, uint32_t iss)
{
    tcp_cfg cfg;
    memset(e, 0, sizeof(*e));
    e->ip = ip;
    cfg.iss = iss;
    cfg.rto_ticks = 100;
    cfg.timewait_ticks = 200;
    tcp_init(&e->tcp, ip, &cfg, tx_cb, e);
}

/* Pop the oldest queued packet from `from` into dst/tcp_input of `to`. */
static int deliver_one(end_t *from, end_t *to)
{
    unsigned char pkt[PKTMAX];
    int len, i;
    if (from->qn == 0)
        return 0;
    len = from->qlen[0];
    memcpy(pkt, from->q[0], (size_t)len);
    for (i = 1; i < from->qn; i++) {
        memcpy(from->q[i - 1], from->q[i], (size_t)from->qlen[i]);
        from->qlen[i - 1] = from->qlen[i];
    }
    from->qn--;
    tcp_input(&to->tcp, pkt, len);
    return 1;
}

static void deliver_all(end_t *a, end_t *b)
{
    int guard = 0;
    while ((a->qn > 0 || b->qn > 0) && guard++ < 10000) {
        while (deliver_one(a, b)) { }
        while (deliver_one(b, a)) { }
    }
    if (guard >= 10000) {
        int i2;
        printf("STUCK deliver: a.qn=%d b.qn=%d\n", a->qn, b->qn);
        for (i2 = 0; i2 < TCP_MAX_CONNS; i2++)
            printf(" a%d state=%d b%d state=%d\n", i2,
                   a->tcp.conns[i2].active ? a->tcp.conns[i2].state : -1, i2,
                   b->tcp.conns[i2].active ? b->tcp.conns[i2].state : -1);
    }
    CHECK(guard < 10000, "deliver_all quiesced");
}

static uint16_t rd16(const unsigned char *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}
static uint32_t rd32b(const unsigned char *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

/* Parse the TCP header of a queued IPv4 packet. */
static void seg_fields(const unsigned char *pkt, uint16_t *sport, uint16_t *dport,
                       uint32_t *seq, uint32_t *ack, int *flags, int *win,
                       int *dlen, int *mss)
{
    int ihl = (pkt[0] & 0x0F) * 4;
    const unsigned char *t = pkt + ihl;
    int hdrlen = (t[12] >> 4) * 4;
    int totlen = rd16(pkt + 2);
    *sport = rd16(t);
    *dport = rd16(t + 2);
    *seq = rd32b(t + 4);
    *ack = rd32b(t + 8);
    *flags = t[13];
    *win = rd16(t + 14);
    *dlen = totlen - ihl - hdrlen;
    *mss = -1;
    if (hdrlen > 20) {
        int i = 20;
        while (i < hdrlen) {
            int kind = t[i];
            if (kind == 0) break;
            if (kind == 1) { i++; continue; }
            if (t[i + 1] < 2 || i + t[i + 1] > hdrlen) break;
            if (kind == 2 && t[i + 1] == 4)
                *mss = rd16(t + i + 2);
            i += t[i + 1];
        }
    }
}

/* Independent checksum (test-side RFC 1071) for hand-built segments. */
static uint32_t tsum(uint32_t s, const unsigned char *p, int len)
{
    int i = 0;
    while (i + 1 < len) {
        s += ((uint32_t)p[i] << 8) | (uint32_t)p[i + 1];
        i += 2;
    }
    if (i < len)
        s += (uint32_t)p[i] << 8;
    return s;
}

static uint16_t tcksum(ip4_addr src, ip4_addr dst, const unsigned char *seg,
                       int seglen)
{
    unsigned char ph[12];
    uint32_t s = 0;
    ph[0] = (unsigned char)(src >> 24); ph[1] = (unsigned char)(src >> 16);
    ph[2] = (unsigned char)(src >> 8);  ph[3] = (unsigned char)src;
    ph[4] = (unsigned char)(dst >> 24); ph[5] = (unsigned char)(dst >> 16);
    ph[6] = (unsigned char)(dst >> 8);  ph[7] = (unsigned char)dst;
    ph[8] = 0; ph[9] = 6;
    ph[10] = (unsigned char)(seglen >> 8); ph[11] = (unsigned char)seglen;
    s = tsum(s, ph, 12);
    s = tsum(s, seg, seglen);
    while (s >> 16)
        s = (s & 0xFFFFu) + (s >> 16);
    return (uint16_t)~s;
}

/* Build a raw IPv4/TCP packet. mss < 0 means no MSS option. */
static int build_raw(unsigned char *out, ip4_addr src, ip4_addr dst,
                     uint16_t sport, uint16_t dport, int flags,
                     uint32_t seq, uint32_t ack, uint16_t win,
                     const unsigned char *payload, int plen, int mss)
{
    int hdrlen = (mss >= 0 || (flags & TCP_SYN)) ? 24 : 20;
    int seglen = hdrlen + plen;
    int totlen = 20 + seglen;
    unsigned char *t = out + 20;
    int i;
    memset(out, 0, (size_t)totlen);
    out[0] = 0x45;
    out[2] = (unsigned char)(totlen >> 8); out[3] = (unsigned char)totlen;
    out[4] = 0x12; out[5] = 0x34;
    out[8] = 64; out[9] = 6;
    out[12] = (unsigned char)(src >> 24); out[13] = (unsigned char)(src >> 16);
    out[14] = (unsigned char)(src >> 8);  out[15] = (unsigned char)src;
    out[16] = (unsigned char)(dst >> 24); out[17] = (unsigned char)(dst >> 16);
    out[18] = (unsigned char)(dst >> 8);  out[19] = (unsigned char)dst;
    t[0] = (unsigned char)(sport >> 8); t[1] = (unsigned char)sport;
    t[2] = (unsigned char)(dport >> 8); t[3] = (unsigned char)dport;
    t[4] = (unsigned char)(seq >> 24); t[5] = (unsigned char)(seq >> 16);
    t[6] = (unsigned char)(seq >> 8);  t[7] = (unsigned char)seq;
    t[8] = (unsigned char)(ack >> 24); t[9] = (unsigned char)(ack >> 16);
    t[10] = (unsigned char)(ack >> 8); t[11] = (unsigned char)ack;
    t[12] = (unsigned char)((hdrlen / 4) << 4);
    t[13] = (unsigned char)flags;
    t[14] = (unsigned char)(win >> 8); t[15] = (unsigned char)win;
    if (hdrlen == 24) {
        t[20] = 2; t[21] = 4;
        t[22] = (unsigned char)((mss >= 0 ? mss : 256) >> 8);
        t[23] = (unsigned char)(mss >= 0 ? mss : 256);
    }
    for (i = 0; i < plen; i++)
        t[hdrlen + i] = payload[i];
    {
        uint16_t tc = tcksum(src, dst, t, seglen);
        uint16_t ic = ip_checksum(out, 20);
        t[16] = (unsigned char)(tc >> 8); t[17] = (unsigned char)tc;
        out[10] = (unsigned char)(ic >> 8); out[11] = (unsigned char)ic;
    }
    return totlen;
}

static unsigned char pat[16384];
static unsigned char got[16384];

static void fill_pat(int n)
{
    int i;
    for (i = 0; i < n; i++)
        pat[i] = (unsigned char)((i * 31 + 7) & 0xFF);
}

/* Stream n bytes src->dst pumping every segment through tcp_input. */
static void pump_stream(end_t *src, int sidx, end_t *dst, int didx, int n,
                        uint32_t *now)
{
    int sent = 0, recvd = 0, guard = 0, stalls = 0;
    while (recvd < n && guard++ < 200000) {
        if (sent < n) {
            int chunk = n - sent < 300 ? n - sent : 300;
            int r = tcp_send(&src->tcp, sidx, pat + sent, chunk);
            if (r > 0) {
                sent += r;
                stalls = 0;
            } else if (++stalls > 2000) {
                CHECK(0, "pump send stalled");
                break;
            }
        }
        deliver_all(src, dst);
        for (;;) {
            int r = tcp_recv(&dst->tcp, didx, got + recvd, n - recvd);
            if (r <= 0)
                break;
            recvd += r;
        }
        deliver_all(src, dst);
        *now += 10;
        tcp_tick(&src->tcp, *now);
        tcp_tick(&dst->tcp, *now);
    }
    CHECK(recvd == n, "pump received all");
    CHECK(memcmp(got, pat, (size_t)n) == 0, "pump bytes intact");
}

/* Bring a fresh pair up: a connects to b:80. */
static int pair_up(end_t *a, end_t *b, int *bi_out)
{
    int ai, bi;
    bi = tcp_listen(&b->tcp, 80);
    CHECK(bi >= 0, "b listen");
    if (bi_out)
        *bi_out = bi;
    ai = tcp_connect(&a->tcp, b->ip, 80, 4000);
    CHECK(ai >= 0, "a connect");
    deliver_all(a, b);
    CHECK(tcp_state_of(&a->tcp, ai) == TCP_ESTABLISHED, "a established");
    CHECK(tcp_state_of(&b->tcp, bi) == TCP_ESTABLISHED, "b established");
    /* acks from the final handshake leg may still be queued; drain them */
    deliver_all(a, b);
    return ai;
}

static void test_handshakes(void)
{
    static end_t a, b;
    uint16_t sp, dp;
    uint32_t sq, ak;
    int fl, wn, dl, ms, ai, bi;
    end_init(&a, IP4_A2, 1000);
    end_init(&b, IP4_PEER, 9000);
    bi = tcp_listen(&b.tcp, 80);
    CHECK(bi >= 0, "listen ok");
    CHECK(tcp_accept(&b.tcp, bi) == -1, "accept before peer is -1");
    ai = tcp_connect(&a.tcp, b.ip, 80, 4000);
    CHECK(ai >= 0, "connect ok");
    CHECK(tcp_state_of(&a.tcp, ai) == TCP_SYN_SENT, "a SYN_SENT");
    CHECK(a.qn == 1, "one SYN queued");
    seg_fields(a.q[0], &sp, &dp, &sq, &ak, &fl, &wn, &dl, &ms);
    CHECK(sp == 4000 && dp == 80, "SYN ports");
    CHECK(sq == 1000u, "SYN seq is iss");
    CHECK(fl == TCP_SYN, "SYN flags only");
    CHECK(ms == 256, "SYN carries MSS 256");
    CHECK(wn == 512, "SYN advertises window 512");
    CHECK(tcp_send(&a.tcp, ai, (const unsigned char *)"x", 1) == -1,
          "send before established refused");
    deliver_all(&a, &b);
    CHECK(tcp_state_of(&a.tcp, ai) == TCP_ESTABLISHED, "a established");
    CHECK(tcp_state_of(&b.tcp, bi) == TCP_ESTABLISHED, "b established (ACK leg)");
    CHECK(tcp_accept(&b.tcp, bi) == bi, "accept returns promoted conn");
    CHECK(tcp_accept(&b.tcp, bi) == -1, "second accept refused");
    /* duplicate listen/connect on used local port */
    CHECK(tcp_listen(&b.tcp, 80) == -1, "relisten same port refused");
    CHECK(tcp_connect(&a.tcp, b.ip, 81, 4000) == -1, "local port reuse refused");
}

static void test_mss_clamp(void)
{
    static end_t a;
    unsigned char pkt[PKTMAX];
    int len, ai;
    /* Peer SYNACK advertises MSS 1000: clamp to 256. */
    end_init(&a, IP4_A2, 5000);
    ai = tcp_connect(&a.tcp, IP4_PEER, 80, 4000);
    len = build_raw(pkt, IP4_PEER, IP4_A2, 80, 4000, TCP_SYN | TCP_ACK,
                    7000, 5001, 512, (const unsigned char *)0, 0, 1000);
    CHECK(tcp_input(&a.tcp, pkt, len) == 0, "synack big-mss accepted");
    CHECK(a.tcp.conns[ai].snd_mss == 256, "peer MSS 1000 clamped to 256");
    /* Peer SYNACK advertises MSS 100: honored. */
    end_init(&a, IP4_A2, 5000);
    ai = tcp_connect(&a.tcp, IP4_PEER, 80, 4000);
    len = build_raw(pkt, IP4_PEER, IP4_A2, 80, 4000, TCP_SYN | TCP_ACK,
                    7000, 5001, 512, (const unsigned char *)0, 0, 100);
    CHECK(tcp_input(&a.tcp, pkt, len) == 0, "synack small-mss accepted");
    CHECK(a.tcp.conns[ai].snd_mss == 100, "peer MSS 100 honored");
    /* Wrong SYNACK ack number: refused, still SYN_SENT. */
    end_init(&a, IP4_A2, 5000);
    ai = tcp_connect(&a.tcp, IP4_PEER, 80, 4000);
    len = build_raw(pkt, IP4_PEER, IP4_A2, 80, 4000, TCP_SYN | TCP_ACK,
                    7000, 5002, 512, (const unsigned char *)0, 0, 256);
    CHECK(tcp_input(&a.tcp, pkt, len) == -1, "bad synack ack refused");
    CHECK(tcp_state_of(&a.tcp, ai) == TCP_SYN_SENT, "still SYN_SENT");
}

static void test_small_and_flight(void)
{
    static end_t a, b;
    int ai, bi, i, dsegs, dbytes;
    uint32_t now = 0;
    unsigned char buf[64];
    int n;
    end_init(&a, IP4_A2, 100);
    end_init(&b, IP4_PEER, 200);
    ai = pair_up(&a, &b, &bi);
    a.qn = 0; b.qn = 0;
    n = tcp_send(&a.tcp, ai, (const unsigned char *)"hello", 5);
    CHECK(n == 5, "send hello queued 5");
    CHECK(a.qn == 1, "one segment emitted");
    deliver_all(&a, &b);
    memset(buf, 0, sizeof(buf));
    CHECK(tcp_recv(&b.tcp, bi, buf, (int)sizeof(buf)) == 5, "b reads 5");
    CHECK(memcmp(buf, "hello", 5) == 0, "payload intact");
    deliver_all(&a, &b);
    /* Flight limit: with no ACKs returned, at most 2 segments / 512 bytes. */
    a.qn = 0; b.qn = 0;
    fill_pat(512);
    CHECK(tcp_send(&a.tcp, ai, pat, 512) == 512, "send 512 queued");
    dsegs = 0; dbytes = 0;
    for (i = 0; i < a.qn; i++) {
        uint16_t sp, dp; uint32_t sq, ak; int fl, wn, dl, ms;
        seg_fields(a.q[i], &sp, &dp, &sq, &ak, &fl, &wn, &dl, &ms);
        if (dl > 0) { dsegs++; dbytes += dl; }
    }
    CHECK(dsegs == 2, "exactly two segments in flight");
    CHECK(dbytes == 512, "flight bytes == 512");
    (void)now;
}

static void test_streams(void)
{
    static end_t a, b;
    int ai, bi;
    uint32_t now = 0;
    end_init(&a, IP4_A2, 100);
    end_init(&b, IP4_PEER, 200);
    ai = pair_up(&a, &b, &bi);
    fill_pat(8192);
    pump_stream(&a, ai, &b, bi, 8192, &now);
    fill_pat(5000);
    pump_stream(&b, bi, &a, ai, 5000, &now);
}

static void test_partial_ack(void)
{
    static end_t a, b;
    int ai, bi, len;
    unsigned char pkt[PKTMAX];
    uint16_t sp, dp; uint32_t sq, ak; int fl, wn, dl, ms;
    /* Craft a partial ACK covering only segment 1 (256 bytes). */
    end_init(&a, IP4_A2, 100);
    end_init(&b, IP4_PEER, 200);
    ai = pair_up(&a, &b, &bi);
    a.qn = 0; b.qn = 0;
    fill_pat(512);
    CHECK(tcp_send(&a.tcp, ai, pat, 512) == 512, "send 512 again");
    a.qn = 0;                        /* lose both segments on the wire */
    len = build_raw(pkt, IP4_PEER, IP4_A2, 80, 4000, TCP_ACK,
                    201, 100 + 1 + 256, 512, (const unsigned char *)0, 0, -1);
    CHECK(tcp_input(&a.tcp, pkt, len) == 0, "partial ack accepted");
    CHECK(a.tcp.conns[ai].snd_una == 100 + 1 + 256, "una advanced 256");
    CHECK(a.tcp.conns[ai].tx_len == 256, "acked half compacted out");
    a.qn = 0;
    tcp_tick(&a.tcp, 100);           /* RTO (armed at t=0 with rto 100) */
    CHECK(a.qn >= 1, "retransmit emitted after RTO");
    seg_fields(a.q[0], &sp, &dp, &sq, &ak, &fl, &wn, &dl, &ms);
    CHECK(sq == 100 + 1 + 256, "retransmit starts at una");
    CHECK(dl == 256, "retransmit carries remaining segment");
}

static void test_loss_backoff_abort(void)
{
    static end_t a, b;
    int ai, bi;
    uint16_t sp, dp; uint32_t sq, ak; int fl, wn, dl, ms;
    end_init(&a, IP4_A2, 100);
    end_init(&b, IP4_PEER, 200);
    ai = pair_up(&a, &b, &bi);
    a.qn = 0; b.qn = 0;
    CHECK(tcp_send(&a.tcp, ai, (const unsigned char *)"lostdata", 8) == 8,
          "send 8");
    a.qn = 0;                        /* segment lost */
    tcp_tick(&a.tcp, 100);           /* first RTO */
    CHECK(a.tcp.retransmits == 1, "one retransmit at RTO");
    CHECK(a.qn == 1, "retransmit on wire");
    seg_fields(a.q[0], &sp, &dp, &sq, &ak, &fl, &wn, &dl, &ms);
    CHECK(sq == 101u && dl == 8, "retransmit seq/len match original");
    a.qn = 0;
    tcp_tick(&a.tcp, 299);           /* backoff: next due at 100+200=300 */
    CHECK(a.tcp.retransmits == 1, "no early retransmit under backoff");
    tcp_tick(&a.tcp, 300);
    CHECK(a.tcp.retransmits == 2, "second retransmit at 300");
    a.qn = 0;
    tcp_tick(&a.tcp, 700);           /* +400 */
    tcp_tick(&a.tcp, 1500);          /* +800 */
    tcp_tick(&a.tcp, 3100);          /* +1600 */
    CHECK(a.tcp.retransmits == 5, "five retransmits total");
    CHECK(tcp_state_of(&a.tcp, ai) == TCP_ESTABLISHED, "still open pre-abort");
    a.qn = 0;
    tcp_tick(&a.tcp, 6300);          /* +3200: retry budget spent -> abort */
    CHECK(tcp_state_of(&a.tcp, ai) == TCP_CLOSED, "closed after retry budget");
    CHECK(a.qn == 1, "abort RST emitted");
    seg_fields(a.q[0], &sp, &dp, &sq, &ak, &fl, &wn, &dl, &ms);
    CHECK(fl & TCP_RST, "abort segment is RST");
}

static void test_ooo_and_dup(void)
{
    static end_t a, b;
    int ai, bi;
    unsigned char buf[1024];
    int n;
    end_init(&a, IP4_A2, 100);
    end_init(&b, IP4_PEER, 200);
    ai = pair_up(&a, &b, &bi);
    a.qn = 0; b.qn = 0;
    fill_pat(512);
    CHECK(tcp_send(&a.tcp, ai, pat, 512) == 512, "send 512 for ooo");
    CHECK(a.qn == 2, "two segments queued");
    /* Deliver segment 2 first: b must drop it and keep rcv_nxt at 201. */
    {
        unsigned char pkt[PKTMAX];
        int len = a.qlen[1];
        memcpy(pkt, a.q[1], (size_t)len);
        CHECK(tcp_input(&b.tcp, pkt, len) == 0, "ooo segment input ok");
    }
    CHECK(tcp_recv(&b.tcp, bi, buf, (int)sizeof(buf)) == 0, "nothing readable yet");
    CHECK(b.tcp.conns[bi].rcv_nxt == 101u, "rcv_nxt unmoved by ooo");
    /* Now segment 1, then segment 2 again (as a retransmit would). */
    deliver_one(&a, &b);
    deliver_one(&a, &b);
    n = tcp_recv(&b.tcp, bi, buf, (int)sizeof(buf));
    CHECK(n == 512, "stream complete after reorder fill");
    CHECK(memcmp(buf, pat, 512) == 0, "ooo stream bytes intact");
    /* Duplicate segment 1: no double delivery. */
    end_init(&a, IP4_A2, 100);
    end_init(&b, IP4_PEER, 200);
    ai = pair_up(&a, &b, &bi);
    a.qn = 0; b.qn = 0;
    fill_pat(256);
    CHECK(tcp_send(&a.tcp, ai, pat, 256) == 256, "send 256 for dup");
    deliver_one(&a, &b);
    /* resend a copy of the same segment raw */
    {
        unsigned char pkt[PKTMAX];
        int len = build_raw(pkt, IP4_A2, IP4_PEER, 4000, 80,
                            TCP_ACK | TCP_PSH, 101, 201, 512, pat, 256, -1);
        CHECK(tcp_input(&b.tcp, pkt, len) == 0, "dup segment input ok");
    }
    n = tcp_recv(&b.tcp, bi, buf, (int)sizeof(buf));
    CHECK(n == 256, "dup not delivered twice");
    CHECK(memcmp(buf, pat, 256) == 0, "dup stream intact");
}

static void test_zero_window(void)
{
    static end_t a, b;
    static unsigned char expect[612];
    static unsigned char rb[1024];
    int ai, bi, i, n, total;
    uint16_t sp, dp; uint32_t sq, ak; int fl, wn, dl, ms;
    end_init(&a, IP4_A2, 100);
    end_init(&b, IP4_PEER, 200);
    ai = pair_up(&a, &b, &bi);
    a.qn = 0; b.qn = 0;
    for (i = 0; i < 612; i++)
        expect[i] = (unsigned char)((i * 13 + 3) & 0xFF);
    CHECK(tcp_send(&a.tcp, ai, expect, 512) == 512, "send fills b window");
    deliver_all(&a, &b);             /* b ring full; its ACK advertises 0 */
    a.qn = 0; b.qn = 0;
    CHECK(a.tcp.conns[ai].snd_wnd == 0, "a sees zero window");
    CHECK(tcp_send(&a.tcp, ai, expect + 512, 100) == 100, "queue 100 more");
    CHECK(a.qn == 0, "nothing emitted into zero window");
    tcp_tick(&a.tcp, 100);           /* persist probe due (armed 0+100) */
    CHECK(a.qn == 1, "one probe emitted");
    seg_fields(a.q[0], &sp, &dp, &sq, &ak, &fl, &wn, &dl, &ms);
    CHECK(dl == 1, "probe is one byte");
    total = 0;
    deliver_all(&a, &b);             /* b drops probe (full), re-advertises 0 */
    n = tcp_recv(&b.tcp, bi, rb, 512);
    CHECK(n == 512, "b drains its ring");
    total += n;
    deliver_all(&a, &b);             /* window update reaches a; a sends rest */
    /* a may need one RTO round because the probe byte was dropped by b */
    tcp_tick(&a.tcp, 500);
    deliver_all(&a, &b);
    tcp_tick(&a.tcp, 1500);
    deliver_all(&a, &b);
    n = tcp_recv(&b.tcp, bi, rb + total, 200);
    total += n;
    CHECK(total == 612, "all 612 bytes eventually delivered");
    CHECK(memcmp(rb, expect, 612) == 0, "zero-window stream intact");
}

static void test_wrap(void)
{
    static end_t a, b;
    int ai, bi;
    uint32_t now = 0;
    /* a's ISS sits just below the wrap; 600 bytes cross 0xFFFFFFFF. */
    end_init(&a, IP4_A2, 0xFFFFFF00u);
    end_init(&b, IP4_PEER, 200);
    ai = pair_up(&a, &b, &bi);
    fill_pat(600);
    pump_stream(&a, ai, &b, bi, 600, &now);
    CHECK((uint32_t)(a.tcp.conns[ai].snd_nxt - a.tcp.conns[ai].iss) == 601u,
          "snd_nxt wrapped past zero");
    /* b's ISS wraps in the passive direction. */
    end_init(&a, IP4_A2, 100);
    end_init(&b, IP4_PEER, 0xFFFFFF80u);
    ai = pair_up(&a, &b, &bi);
    fill_pat(400);
    pump_stream(&b, bi, &a, ai, 400, &now);
}

static void test_closes(void)
{
    static end_t a, b;
    int ai, bi;
    /* Graceful: a initiates, b answers, time-wait expires. */
    end_init(&a, IP4_A2, 100);
    end_init(&b, IP4_PEER, 200);
    ai = pair_up(&a, &b, &bi);
    a.qn = 0; b.qn = 0;
    CHECK(tcp_close(&a.tcp, ai) == 0, "a close");
    CHECK(tcp_state_of(&a.tcp, ai) == TCP_FIN_WAIT_1, "a FIN_WAIT_1");
    deliver_all(&a, &b);
    CHECK(tcp_state_of(&a.tcp, ai) == TCP_FIN_WAIT_2, "a FIN_WAIT_2");
    CHECK(tcp_state_of(&b.tcp, bi) == TCP_CLOSE_WAIT, "b CLOSE_WAIT");
    CHECK(tcp_close(&b.tcp, bi) == 0, "b close");
    CHECK(tcp_state_of(&b.tcp, bi) == TCP_LAST_ACK, "b LAST_ACK");
    deliver_all(&a, &b);
    CHECK(tcp_state_of(&b.tcp, bi) == TCP_CLOSED, "b CLOSED after FIN ack");
    CHECK(tcp_state_of(&a.tcp, ai) == TCP_TIME_WAIT, "a TIME_WAIT");
    tcp_tick(&a.tcp, 199);
    CHECK(tcp_state_of(&a.tcp, ai) == TCP_TIME_WAIT, "a still TIME_WAIT at 199");
    tcp_tick(&a.tcp, 200);
    CHECK(tcp_state_of(&a.tcp, ai) == TCP_CLOSED, "a CLOSED at timewait expiry");
    /* Simultaneous close: both FINs cross, then CLOSING -> TIME_WAIT. */
    end_init(&a, IP4_A2, 100);
    end_init(&b, IP4_PEER, 200);
    ai = pair_up(&a, &b, &bi);
    a.qn = 0; b.qn = 0;
    CHECK(tcp_close(&a.tcp, ai) == 0, "simul a close");
    CHECK(tcp_close(&b.tcp, bi) == 0, "simul b close");
    CHECK(tcp_state_of(&a.tcp, ai) == TCP_FIN_WAIT_1, "simul a FIN_WAIT_1");
    deliver_one(&a, &b);             /* a FIN into b (FIN_WAIT_1) */
    CHECK(tcp_state_of(&b.tcp, bi) == TCP_CLOSING, "b CLOSING");
    deliver_one(&b, &a);             /* b FIN into a (FIN_WAIT_1) */
    CHECK(tcp_state_of(&a.tcp, ai) == TCP_CLOSING, "a CLOSING");
    deliver_all(&a, &b);
    CHECK(tcp_state_of(&a.tcp, ai) == TCP_TIME_WAIT, "simul a TIME_WAIT");
    CHECK(tcp_state_of(&b.tcp, bi) == TCP_TIME_WAIT, "simul b TIME_WAIT");
    /* RST received tears a connection down silently. */
    end_init(&a, IP4_A2, 100);
    end_init(&b, IP4_PEER, 200);
    ai = pair_up(&a, &b, &bi);
    a.qn = 0; b.qn = 0;
    tcp_abort(&b.tcp, bi);
    CHECK(b.qn == 1, "abort emits RST");
    deliver_all(&b, &a);
    CHECK(tcp_state_of(&a.tcp, ai) == TCP_CLOSED, "rst closes a");
    CHECK(a.qn == 0, "no reply to RST");
}

static void test_malformed(void)
{
    static end_t a;
    unsigned char pkt[PKTMAX];
    int len;
    uint16_t sp, dp; uint32_t sq, ak; int fl, wn, dl, ms;
    end_init(&a, IP4_A2, 100);
    CHECK(tcp_listen(&a.tcp, 80) >= 0, "listen for malformed");
    a.qn = 0;
    /* (a) truncated datagram */
    len = build_raw(pkt, IP4_PEER, IP4_A2, 5000, 80, TCP_SYN, 100, 0, 512,
                    (const unsigned char *)0, 0, 256);
    CHECK(tcp_input(&a.tcp, pkt, 10) == -1, "short packet dropped");
    CHECK(a.qn == 0, "short packet silent");
    /* (b) bad IP version */
    pkt[0] = 0x65;
    CHECK(tcp_input(&a.tcp, pkt, len) == -1, "v6 nibble dropped");
    CHECK(a.qn == 0, "v6 silent");
    /* (c) totlen beyond supplied length */
    len = build_raw(pkt, IP4_PEER, IP4_A2, 5000, 80, TCP_SYN, 100, 0, 512,
                    (const unsigned char *)0, 0, 256);
    CHECK(tcp_input(&a.tcp, pkt, len - 5) == -1, "truncated totlen dropped");
    CHECK(a.qn == 0, "truncated silent");
    /* (d) data offset below 20 */
    pkt[20 + 12] = 0x40;
    {
        unsigned char *t = pkt + 20;
        uint16_t tc;
        t[16] = 0; t[17] = 0;
        tc = tcksum(IP4_PEER, IP4_A2, t, rd16(pkt + 2) - 20);
        t[16] = (unsigned char)(tc >> 8); t[17] = (unsigned char)tc;
    }
    CHECK(tcp_input(&a.tcp, pkt, len) == -1, "dataofs 16 dropped");
    CHECK(a.qn == 0, "dataofs16 silent");
    /* (e) data offset beyond segment */
    pkt[20 + 12] = 0xF0;
    {
        unsigned char *t = pkt + 20;
        uint16_t tc;
        t[16] = 0; t[17] = 0;
        tc = tcksum(IP4_PEER, IP4_A2, t, rd16(pkt + 2) - 20);
        t[16] = (unsigned char)(tc >> 8); t[17] = (unsigned char)tc;
    }
    CHECK(tcp_input(&a.tcp, pkt, len) == -1, "dataofs 60>seglen dropped");
    CHECK(a.qn == 0, "dataofs60 silent");
    /* (f) bad TCP checksum */
    len = build_raw(pkt, IP4_PEER, IP4_A2, 5000, 80, TCP_SYN, 100, 0, 512,
                    (const unsigned char *)"abc", 3, 256);
    pkt[len - 1] ^= 0xFF;
    CHECK(tcp_input(&a.tcp, pkt, len) == -1, "bad checksum dropped");
    CHECK(a.qn == 0, "bad checksum silent (no RST)");
    CHECK(a.tcp.dropped >= 1, "bad checksum counted");
    /* (g) zero source port */
    len = build_raw(pkt, IP4_PEER, IP4_A2, 0, 80, TCP_SYN, 100, 0, 512,
                    (const unsigned char *)0, 0, 256);
    CHECK(tcp_input(&a.tcp, pkt, len) == -1, "zero sport dropped");
    CHECK(a.qn == 0, "zero sport silent");
    /* (h) addressed to another host */
    len = build_raw(pkt, IP4_PEER, 0xC6336499u, 5000, 80, TCP_SYN, 100, 0, 512,
                    (const unsigned char *)0, 0, 256);
    CHECK(tcp_input(&a.tcp, pkt, len) == -1, "wrong dst dropped");
    CHECK(a.qn == 0, "wrong dst silent");
    /* (i) non-TCP protocol */
    len = build_raw(pkt, IP4_PEER, IP4_A2, 5000, 80, TCP_SYN, 100, 0, 512,
                    (const unsigned char *)0, 0, 256);
    pkt[9] = 17;
    pkt[10] = 0; pkt[11] = 0;
    {
        uint16_t ic = ip_checksum(pkt, 20);
        pkt[10] = (unsigned char)(ic >> 8); pkt[11] = (unsigned char)ic;
    }
    CHECK(tcp_input(&a.tcp, pkt, len) == -1, "udp proto dropped");
    CHECK(a.qn == 0, "udp silent");
    /* (o) fragmented datagram */
    len = build_raw(pkt, IP4_PEER, IP4_A2, 5000, 80, TCP_SYN, 100, 0, 512,
                    (const unsigned char *)0, 0, 256);
    pkt[6] |= 0x20;                /* MF */
    pkt[10] = 0; pkt[11] = 0;
    {
        uint16_t ic = ip_checksum(pkt, 20);
        pkt[10] = (unsigned char)(ic >> 8); pkt[11] = (unsigned char)ic;
    }
    CHECK(tcp_input(&a.tcp, pkt, len) == -1, "fragment dropped");
    CHECK(a.qn == 0, "fragment silent");
    /* (j) SYN to a closed port: RST+ACK with ack past the SYN. */
    len = build_raw(pkt, IP4_PEER, IP4_A2, 5000, 9999, TCP_SYN, 100, 0, 512,
                    (const unsigned char *)0, 0, 256);
    CHECK(tcp_input(&a.tcp, pkt, len) == -1, "closed-port SYN unmatched");
    CHECK(a.qn == 1, "closed-port SYN draws RST");
    seg_fields(a.q[0], &sp, &dp, &sq, &ak, &fl, &wn, &dl, &ms);
    CHECK((fl & (TCP_RST | TCP_ACK)) == (TCP_RST | TCP_ACK), "RST+ACK flags");
    CHECK(ak == 101u, "RST ack = seq + SYN");
    CHECK(sp == 9999 && dp == 5000, "RST ports swapped");
    a.qn = 0;
    /* (k) data to a closed port: RST+ACK ack past the data. */
    len = build_raw(pkt, IP4_PEER, IP4_A2, 5000, 9999, TCP_ACK | TCP_PSH,
                    100, 55, 512, (const unsigned char *)"0123456789", 10, -1);
    CHECK(tcp_input(&a.tcp, pkt, len) == -1, "closed-port data unmatched");
    seg_fields(a.q[0], &sp, &dp, &sq, &ak, &fl, &wn, &dl, &ms);
    CHECK(sq == 55u && !(fl & TCP_ACK), "ACK-bearing seg draws bare RST seq=ack");
    a.qn = 0;
    /* (l) bare RST to a closed port draws nothing. */
    len = build_raw(pkt, IP4_PEER, IP4_A2, 5000, 9999, TCP_RST, 100, 0, 0,
                    (const unsigned char *)0, 0, -1);
    CHECK(tcp_input(&a.tcp, pkt, len) == -1, "rst-to-closed dropped");
    CHECK(a.qn == 0, "no RST in reply to RST");
    /* (n) non-SYN to a listen port draws RST+ACK. */
    len = build_raw(pkt, IP4_PEER, IP4_A2, 5000, 80, TCP_ACK | TCP_PSH,
                    100, 0, 512, (const unsigned char *)"zz", 2, -1);
    CHECK(tcp_input(&a.tcp, pkt, len) == -1, "data to LISTEN refused");
    CHECK(a.qn == 1, "data to LISTEN draws RST");
    seg_fields(a.q[0], &sp, &dp, &sq, &ak, &fl, &wn, &dl, &ms);
    CHECK(fl & TCP_RST, "listen-data RST flag");
    a.qn = 0;
    /* bad IP header checksum (tcp cksum intact) */
    len = build_raw(pkt, IP4_PEER, IP4_A2, 5000, 80, TCP_SYN, 100, 0, 512,
                    (const unsigned char *)0, 0, 256);
    pkt[5] ^= 0x01;                /* id byte: breaks IP checksum only */
    CHECK(tcp_input(&a.tcp, pkt, len) == -1, "bad ip checksum dropped");
    CHECK(a.qn == 0, "bad ip checksum silent");
}

static void test_limits_and_two_conns(void)
{
    static end_t a, b;
    int ai, bi, li;
    unsigned char buf[16];
    end_init(&a, IP4_A2, 100);
    end_init(&b, IP4_PEER, 200);
    /* a holds a listener and an outbound conn at the same time (2 slots). */
    li = tcp_listen(&a.tcp, 81);
    CHECK(li >= 0, "a listen 81");
    bi = tcp_listen(&b.tcp, 80);
    CHECK(bi >= 0, "b listen 80");
    ai = tcp_connect(&a.tcp, b.ip, 80, 4000);
    CHECK(ai >= 0, "a outbound second slot");
    CHECK(tcp_listen(&a.tcp, 82) == -1, "third slot refused (listen)");
    CHECK(tcp_connect(&a.tcp, b.ip, 22, 4001) == -1, "third slot refused (connect)");
    deliver_all(&a, &b);
    CHECK(tcp_state_of(&a.tcp, ai) == TCP_ESTABLISHED, "outbound established");
    /* inbound to a:81 from b as a second, independent connection */
    CHECK(tcp_connect(&b.tcp, a.ip, 81, 5000) >= 0, "b outbound to a:81");
    CHECK(tcp_listen(&b.tcp, 443) == -1, "b third slot refused");
    deliver_all(&a, &b);
    CHECK(tcp_state_of(&a.tcp, li) == TCP_ESTABLISHED, "a inbound established");
    CHECK(tcp_accept(&a.tcp, li) == li, "a accepts inbound");
    CHECK(tcp_send(&a.tcp, li, (const unsigned char *)"pong", 4) == 4,
          "send on inbound conn");
    deliver_all(&a, &b);
    CHECK(tcp_recv(&b.tcp, 1, buf, (int)sizeof(buf)) == 4, "b reads pong");
    CHECK(memcmp(buf, "pong", 4) == 0, "pong intact");
    /* NULL / garbage guards */
    CHECK(tcp_input(&a.tcp, (const unsigned char *)0, 0) == -1, "null input");
    CHECK(tcp_send(&a.tcp, 9, (const unsigned char *)"x", 1) == -1, "bad idx send");
    CHECK(tcp_recv(&a.tcp, -1, buf, 4) == -1, "bad idx recv");
    CHECK(tcp_close(&a.tcp, 9) == -1, "bad idx close");
    CHECK(tcp_state_of(&a.tcp, 9) == -1, "bad idx state");
}

static void test_vjhc_slip(void)
{
    static end_t a, b;
    int ai, bi, plen, clen, flen, i, r, last;
    unsigned char orig[PKTMAX];
    unsigned char comp[PKTMAX], frame[PKTMAX + 16], rebuilt[PKTMAX];
    unsigned char ctype = 0;
    vjhc_comp comp_ctx;
    vjhc_decomp decomp_ctx;
    slip_rx rx;
    end_init(&a, IP4_A2, 100);
    end_init(&b, IP4_PEER, 200);
    ai = pair_up(&a, &b, &bi);
    a.qn = 0; b.qn = 0;
    CHECK(tcp_send(&a.tcp, ai, (const unsigned char *)"interop-payload-0123456789", 26) == 26,
          "send for interop");
    CHECK(a.qn == 1, "one segment for interop");
    plen = a.qlen[0];
    memcpy(orig, a.q[0], (size_t)plen);
    /* Wire-format precondition for VJHC: 20-byte header, DF clear. */
    CHECK((orig[0] & 0x0F) == 5, "ipv4 ihl 5");
    CHECK((orig[6] & 0x40) == 0, "DF clear");
    vjhc_comp_init(&comp_ctx);
    vjhc_decomp_init(&decomp_ctx);
    clen = vjhc_compress(&comp_ctx, orig, plen, &ctype, comp, (int)sizeof(comp));
    CHECK(clen >= 0, "vjhc compress ok");
    flen = slip_encode(ctype, comp, clen, frame, (int)sizeof(frame));
    CHECK(flen > 0, "slip encode ok");
    slip_rx_init(&rx);
    last = 0;
    for (i = 0; i < flen; i++) {
        r = slip_rx_byte(&rx, frame[i]);
        if (r != 0)
            last = r;
    }
    CHECK(last == 1, "slip frame completed");
    CHECK(rx.type == ctype, "slip type preserved");
    r = vjhc_decompress(&decomp_ctx, rx.type, slip_rx_payload(&rx),
                        slip_rx_payload_len(&rx), rebuilt, (int)sizeof(rebuilt));
    CHECK(r == plen, "vjhc decompress length matches");
    CHECK(r == plen && memcmp(rebuilt, orig, (size_t)plen) == 0,
          "vjhc+slip round-trip byte-exact");
    /* Corrupted frame: flip one safe body byte; CRC must reject it. */
    flen = slip_encode(ctype, comp, clen, frame, (int)sizeof(frame));
    for (i = 3; i < flen - 1; i++) {
        unsigned char c = frame[i];
        if (c != 0x7E && c != 0x7D && c != 0x11 && c != 0x13) {
            frame[i] = (unsigned char)(c ^ 0x01);
            if (frame[i] == 0x7E || frame[i] == 0x7D)
                frame[i] = c;    /* keep framing intact; try next byte */
            else
                break;
        }
    }
    slip_rx_init(&rx);
    last = 0;
    for (i = 0; i < flen; i++) {
        r = slip_rx_byte(&rx, frame[i]);
        if (r != 0)
            last = r;
    }
    CHECK(last == -1, "corrupt slip frame rejected");
    CHECK(rx.crc_errors >= 1, "crc error counted");
}

int main(void)
{
    fill_pat(16384);
    test_handshakes();
    test_mss_clamp();
    test_small_and_flight();
    test_streams();
    test_partial_ack();
    test_loss_backoff_abort();
    test_ooo_and_dup();
    test_zero_window();
    test_wrap();
    test_closes();
    test_malformed();
    test_limits_and_two_conns();
    test_vjhc_slip();
    printf("tcp_host_test: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}





