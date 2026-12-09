/* tcp_core.c -- pure-C minimal RFC 793 TCP engine for the MAUX netd (A2-711).
 *
 * See tcp_core.h for the contract. No heap, no stdio, no syscalls: outbound
 * IPv4 datagrams leave through the tx callback, inbound datagrams arrive
 * through tcp_input(), and time moves only through tcp_tick(). The receive
 * ring holds in-order bytes only; early segments are dropped for the peer
 * to retransmit.
 */
#include "tcp_core.h"
#include <string.h>

#define TCP_TTL        64
#define TCP_MTU        576
#define TCP_MAX_RETRY  5
#define TCP_ISS_STEP   4096u

/* Selective noinline: only helpers whose clones were measured to inflate
 * callers (conn_clear, compact_tx). Broad noinline regressed (A2-712). */
#if defined(__clang__)
#define TCP_NOINLINE __attribute__((noinline))
#else
#define TCP_NOINLINE
#endif

static uint16_t get16(const unsigned char *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static uint32_t get32(const unsigned char *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static void put16(unsigned char *p, uint16_t v)
{
    p[0] = (unsigned char)(v >> 8);
    p[1] = (unsigned char)v;
}

static void put32(unsigned char *p, uint32_t v)
{
    p[0] = (unsigned char)(v >> 24);
    p[1] = (unsigned char)(v >> 16);
    p[2] = (unsigned char)(v >> 8);
    p[3] = (unsigned char)v;
}

static int seq_before(uint32_t a, uint32_t b)
{
    return (int32_t)(a - b) < 0;
}

static int seq_leq(uint32_t a, uint32_t b)
{
    return (int32_t)(a - b) <= 0;
}

/* RFC 1071 accumulation over two parts, odd trailing byte padded. */
static uint32_t cksum_add(uint32_t sum, const unsigned char *p, int len)
{
    int i = 0;
    while (i + 1 < len) {
        sum += ((uint32_t)p[i] << 8) | (uint32_t)p[i + 1];
        i += 2;
    }
    if (i < len)
        sum += (uint32_t)p[i] << 8;
    return sum;
}

static uint32_t cksum_fold(uint32_t sum)
{
    while (sum >> 16)
        sum = (sum & 0xFFFFu) + (sum >> 16);
    return sum;
}

static uint16_t tcp_checksum(ip4_addr src, ip4_addr dst,
                             const unsigned char *seg, int seglen)
{
    unsigned char pseudo[12];
    uint32_t sum = 0;
    put32(pseudo, src);
    put32(pseudo + 4, dst);
    pseudo[8] = 0;
    pseudo[9] = IP4_PROTO_TCP;
    put16(pseudo + 10, (uint16_t)seglen);
    sum = cksum_add(sum, pseudo, 12);
    sum = cksum_add(sum, seg, seglen);
    return (uint16_t)~cksum_fold(sum);
}

static int rx_free(const tcp_conn *c)
{
    return TCP_RX_RING - c->rx_len;
}

TCP_NOINLINE static void conn_clear(tcp_conn *c)
{
    memset(c, 0, sizeof(*c));
    c->state = TCP_CLOSED;
    c->snd_mss = TCP_MSS;
}

/* Build and emit one segment. Payload (<= TCP_MSS bytes) is copied from the
 * caller's buffer; the datagram is assembled in the ctx TX scratch. */
static void emit_segment(tcp_ctx *t, ip4_addr src, ip4_addr dst,
                         uint16_t sport, uint16_t dport, int flags,
                         uint32_t seq, uint32_t ack, uint16_t window,
                         const unsigned char *payload, int plen)
{
    unsigned char *pkt = t->tx_pkt;
    unsigned char *tcp = pkt + IP4_HDR_MIN;
    int hdrlen = (flags & TCP_SYN) ? TCP_HDR_MIN + 4 : TCP_HDR_MIN;
    int seglen = hdrlen + plen;
    int i;

    if (plen < 0 || plen > TCP_MSS)
        return;
    if (ip4_build(&t->ip4, src, dst, IP4_PROTO_TCP, seglen, 0, TCP_TTL,
                  pkt, IP4_HDR_MIN + TCP_HDR_MAX + TCP_MSS) < 0)
        return;
    put16(tcp, sport);
    put16(tcp + 2, dport);
    put32(tcp + 4, seq);
    put32(tcp + 8, (flags & TCP_ACK) ? ack : 0);
    tcp[12] = (unsigned char)((hdrlen / 4) << 4);
    tcp[13] = (unsigned char)flags;
    put16(tcp + 14, window);
    put16(tcp + 16, 0);
    put16(tcp + 18, 0);
    if (flags & TCP_SYN) {
        tcp[20] = 2;                    /* kind: MSS */
        tcp[21] = 4;                    /* length */
        put16(tcp + 22, TCP_MSS);
    }
    for (i = 0; i < plen; i++)
        tcp[hdrlen + i] = payload[i];
    put16(tcp + 16, tcp_checksum(src, dst, tcp, seglen));
    if (t->tx)
        t->tx(t->tx_ctx, pkt, IP4_HDR_MIN + seglen);
}

static void emit_c(tcp_ctx *t, tcp_conn *c, int flags, uint32_t seq);

static void emit_ack(tcp_ctx *t, tcp_conn *c)
{
    emit_c(t, c, TCP_ACK, c->snd_nxt);
}

/* Payload-less segment built from connection fields (A2-712 factoring). */
static void emit_c(tcp_ctx *t, tcp_conn *c, int flags, uint32_t seq)
{
    emit_segment(t, c->local_ip, c->remote_ip, c->local_port, c->remote_port,
                 flags, seq, c->rcv_nxt, (uint16_t)rx_free(c),
                 (const unsigned char *)0, 0);
}

/* One data segment from the flight buffer at an absolute sequence. */
static void send_data_seg(tcp_ctx *t, tcp_conn *c, uint32_t seq, int n)
{
    emit_segment(t, c->local_ip, c->remote_ip, c->local_port, c->remote_port,
                 TCP_ACK | TCP_PSH, seq, c->rcv_nxt, (uint16_t)rx_free(c),
                 c->tx_buf + (seq - c->tx_head_seq), n);
}

#ifndef TCP_CLIENT_ONLY
static void emit_rst_for(tcp_ctx *t, ip4_addr src_in, ip4_addr dst_in,
                         uint16_t sport_in, uint16_t dport_in, int in_flags,
                         uint32_t in_seq, uint32_t in_ack, int in_dlen)
{
    uint32_t seq;
    uint16_t window = 0;
    int flags = TCP_RST;
    uint32_t ack = 0;

    if (in_flags & TCP_ACK) {
        seq = in_ack;
    } else {
        seq = 0;
        flags |= TCP_ACK;
        ack = in_seq + (uint32_t)in_dlen +
              ((in_flags & TCP_SYN) ? 1u : 0u) + ((in_flags & TCP_FIN) ? 1u : 0u);
    }
    emit_segment(t, dst_in, src_in, dport_in, sport_in, flags, seq, ack,
                 window, (const unsigned char *)0, 0);
    t->rsts_sent++;
}
#endif

static void arm_rtx(tcp_ctx *t, tcp_conn *c)
{
    c->rtx_deadline = t->now + c->rto_cur;
}

/* Transmit queued data while the peer window and the two-segment flight
 * allowance permit, then a queued FIN once every data byte is sent. */
static void maybe_send(tcp_ctx *t, tcp_conn *c)
{
    if (c->state != TCP_ESTABLISHED && c->state != TCP_CLOSE_WAIT &&
        c->state != TCP_FIN_WAIT_1 && c->state != TCP_FIN_WAIT_2 &&
        c->state != TCP_CLOSING && c->state != TCP_LAST_ACK)
        return;
    /* In-flight and remaining deltas are bounded by the 512 B flight
     * buffer, so 16-bit counters suffice inside the loop (A2-712). */
    while ((int16_t)(c->snd_nxt - c->tx_sent_seq) > 0) {
        unsigned flight = (unsigned)(uint16_t)(c->tx_sent_seq - c->snd_una);
        unsigned room = (unsigned)c->snd_wnd - flight;
        unsigned room2 = (unsigned)(2u * c->snd_mss) - flight;
        int n = (int)c->snd_mss;
        if (c->snd_wnd == 0 || flight >= (unsigned)c->snd_wnd)
            break;
        if (flight >= 2u * c->snd_mss)
            break;
        if ((unsigned)n > (unsigned)(uint16_t)(c->snd_nxt - c->tx_sent_seq))
            n = (int)(uint16_t)(c->snd_nxt - c->tx_sent_seq);
        if ((unsigned)n > room)
            n = (int)room;
        if ((unsigned)n > room2)
            n = (int)room2;
        if (n <= 0)
            break;
        send_data_seg(t, c, c->tx_sent_seq, n);
        c->tx_sent_seq += (uint32_t)n;
        arm_rtx(t, c);
    }
    if (c->fin_queued && !c->fin_sent &&
        c->tx_sent_seq == c->snd_nxt) {
        if (c->snd_wnd > 0 || c->state == TCP_LAST_ACK ||
            c->state == TCP_CLOSE_WAIT) {
            emit_c(t, c, TCP_ACK | TCP_FIN, c->fin_seq);
            c->fin_sent = 1;
            arm_rtx(t, c);
        }
    }
#ifndef TCP_CLIENT_ONLY
    /* Zero-window persist probe: one byte of unsent data, due on tick
     * (tcp_tick calls maybe_send every tick). Slim clients skip it:
     * the gated peer never advertises a zero window to this daemon,
     * and the transaction deadline bounds any stall. */
    if (c->snd_wnd == 0 && seq_before(c->tx_sent_seq, c->snd_nxt) &&
        c->probe_deadline != 0 &&
        (int32_t)(t->now - c->probe_deadline) >= 0) {
        send_data_seg(t, c, c->tx_sent_seq, 1);
        c->tx_sent_seq++;
        c->probe_deadline = t->now + c->rto_cur;
        arm_rtx(t, c);
    }
    if (seq_before(c->tx_sent_seq, c->snd_nxt) && c->snd_wnd == 0 &&
        c->probe_deadline == 0)
        c->probe_deadline = t->now + c->rto_cur;
#endif
}

static void enter_time_wait(tcp_ctx *t, tcp_conn *c)
{
#ifdef TCP_CLIENT_ONLY
    (void)t;
    conn_clear(c); /* slim client: daemon aborts at finish; no TW dwell */
#else
    c->state = TCP_TIME_WAIT;
    c->tw_deadline = t->now + t->cfg.timewait_ticks;
#endif
}

/* Resend the oldest unacknowledged item: SYN, oldest data segment, or FIN. */
TCP_NOINLINE static void retransmit_oldest(tcp_ctx *t, tcp_conn *c)
{
    int n;
#ifdef TCP_CLIENT_ONLY
    if (c->state == TCP_SYN_SENT &&
        c->syn_sent && seq_before(c->snd_una, c->iss + 1u)) {
        emit_c(t, c, TCP_SYN, c->iss);
        return;
    }
#else
    if ((c->state == TCP_SYN_SENT || c->state == TCP_SYN_RCVD) &&
        c->syn_sent && seq_before(c->snd_una, c->iss + 1u)) {
        emit_c(t, c, (c->state == TCP_SYN_RCVD) ? (TCP_SYN | TCP_ACK) : TCP_SYN,
               c->iss);
        return;
    }
#endif
    if (seq_before(c->snd_una, c->tx_sent_seq)) {
        n = (int)c->snd_mss;
        if ((uint32_t)n > c->tx_sent_seq - c->snd_una)
            n = (int)(c->tx_sent_seq - c->snd_una);
        send_data_seg(t, c, c->snd_una, n);
        return;
    }
    if (c->fin_sent && seq_before(c->snd_una, c->fin_seq + 1u)) {
        emit_c(t, c, TCP_ACK | TCP_FIN, c->fin_seq);
    }
}

TCP_NOINLINE static int has_unacked(const tcp_conn *c)
{
#ifdef TCP_CLIENT_ONLY
    if (c->state == TCP_SYN_SENT &&
        c->syn_sent && seq_before(c->snd_una, c->iss + 1u))
        return 1;
#else
    if ((c->state == TCP_SYN_SENT || c->state == TCP_SYN_RCVD) &&
        c->syn_sent && seq_before(c->snd_una, c->iss + 1u))
        return 1;
#endif
    if (seq_before(c->snd_una, c->tx_sent_seq))
        return 1;
    if (c->fin_sent && seq_before(c->snd_una, c->fin_seq + 1u))
        return 1;
    return 0;
}

void tcp_init(tcp_ctx *t, ip4_addr local_ip, const tcp_cfg *cfg,
              tcp_tx_fn tx, void *tx_ctx)
{
    int i;
    t->cfg.iss = cfg ? cfg->iss : 0;
    t->cfg.rto_ticks = (cfg && cfg->rto_ticks) ? cfg->rto_ticks : 100;
    t->cfg.timewait_ticks = (cfg && cfg->timewait_ticks)
                                ? cfg->timewait_ticks : 200;
    t->tx = tx;
    t->tx_ctx = tx_ctx;
    t->now = 0;
    t->iss_next = t->cfg.iss;
    t->started = 1;
    t->dropped = 0;
    t->rsts_sent = 0;
    t->retransmits = 0;
    ip4_init(&t->ip4, local_ip, 0xFFFFFF00u, IP4_PEER, TCP_MTU);
    for (i = 0; i < TCP_MAX_CONNS; i++)
        conn_clear(&t->conns[i]);
}

static tcp_conn *free_slot(tcp_ctx *t)
{
    int i;
    for (i = 0; i < TCP_MAX_CONNS; i++)
        if (!t->conns[i].active)
            return &t->conns[i];
    return (tcp_conn *)0;
}

static int slot_index(tcp_ctx *t, tcp_conn *c)
{
    int i;
    for (i = 0; i < TCP_MAX_CONNS; i++)
        if (&t->conns[i] == c)
            return i;
    return -1;
}

static void conn_begin(tcp_ctx *t, tcp_conn *c)
{
    c->iss = t->iss_next;
    t->iss_next += TCP_ISS_STEP;
    c->snd_una = c->iss;
    c->tx_head_seq = c->iss + 1u;
    c->tx_sent_seq = c->iss + 1u;
    c->snd_nxt = c->iss + 1u;
    c->rto_cur = t->cfg.rto_ticks;
    c->retries = 0;
}

#ifdef TCP_CLIENT_ONLY
int tcp_listen(tcp_ctx *t, uint16_t port)
{
    (void)t;
    (void)port;
    return -1;
}
#else
int tcp_listen(tcp_ctx *t, uint16_t port)
{
    tcp_conn *c;
    int i;
    if (!t->started || port == 0)
        return -1;
    for (i = 0; i < TCP_MAX_CONNS; i++)
        if (t->conns[i].active && t->conns[i].local_port == port)
            return -1;
    c = free_slot(t);
    if (!c)
        return -1;
    conn_clear(c);
    c->active = 1;
    c->passive = 1;
    c->state = TCP_LISTEN;
    c->local_ip = t->ip4.ip;
    c->local_port = port;
    return slot_index(t, c);
}
#endif

TCP_NOINLINE static tcp_conn *conn_at(tcp_ctx *t, int idx)
{
    return &t->conns[idx];
}

#ifdef TCP_CLIENT_ONLY
int tcp_accept(tcp_ctx *t, int listen_idx)
{
    (void)t;
    (void)listen_idx;
    return -1;
}
#else
int tcp_accept(tcp_ctx *t, int listen_idx)
{
    tcp_conn *c;
    if (!t->started || listen_idx < 0 || listen_idx >= TCP_MAX_CONNS)
        return -1;
    c = conn_at(t, listen_idx);
    if (!c->active || !c->passive || c->state != TCP_ESTABLISHED)
        return -1;
    c->passive = 0;
    return listen_idx;
}
#endif

int tcp_connect(tcp_ctx *t, ip4_addr remote_ip, uint16_t remote_port,
                uint16_t local_port)
{
    tcp_conn *c;
    int i;
    if (!t->started || remote_port == 0 || local_port == 0)
        return -1;
    for (i = 0; i < TCP_MAX_CONNS; i++)
        if (t->conns[i].active && t->conns[i].local_port == local_port)
            return -1;
    c = free_slot(t);
    if (!c)
        return -1;
    conn_clear(c);
    c->active = 1;
    c->state = TCP_SYN_SENT;
    c->local_ip = t->ip4.ip;
    c->remote_ip = remote_ip;
    c->local_port = local_port;
    c->remote_port = remote_port;
    conn_begin(t, c);
    c->rcv_nxt = 0;
    emit_c(t, c, TCP_SYN, c->iss);
    c->syn_sent = 1;
    arm_rtx(t, c);
    return slot_index(t, c);
}

int tcp_send(tcp_ctx *t, int idx, const unsigned char *data, int len)
{
    tcp_conn *c;
    int space, n, i;
    if (!t->started || idx < 0 || idx >= TCP_MAX_CONNS || !data || len < 0)
        return -1;
    c = conn_at(t, idx);
    if (!c->active || c->fin_queued)
        return -1;
    if (c->state != TCP_ESTABLISHED && c->state != TCP_CLOSE_WAIT)
        return -1;
    /* Acknowledged bytes were compacted out on the ACK path; the remaining
     * tx_len is unacked plus unsent flight data. */
    space = TCP_TX_FLIGHT - c->tx_len;
    n = len < space ? len : space;
    if (n <= 0)
        return 0;
    for (i = 0; i < n; i++)
        c->tx_buf[c->tx_len + i] = data[i];
    c->tx_len += n;
    c->snd_nxt = c->tx_head_seq + (uint32_t)c->tx_len;
    maybe_send(t, c);
    return n;
}

int tcp_recv(tcp_ctx *t, int idx, unsigned char *buf, int cap)
{
    tcp_conn *c;
    int n, i;
    if (!t->started || idx < 0 || idx >= TCP_MAX_CONNS || !buf || cap <= 0)
        return -1;
    c = conn_at(t, idx);
    if (!c->active)
        return -1;
    n = c->rx_len < cap ? c->rx_len : cap;
    for (i = 0; i < n; i++) {
        buf[i] = c->rx_buf[c->rx_tail];
        c->rx_tail = (c->rx_tail + 1) & (TCP_RX_RING - 1);
    }
    c->rx_len -= n;
    if (n > 0 && (c->state == TCP_ESTABLISHED || c->state == TCP_CLOSE_WAIT ||
                  c->state == TCP_FIN_WAIT_1 || c->state == TCP_FIN_WAIT_2 ||
                  c->state == TCP_CLOSING))
        emit_ack(t, c);   /* window update */
    return n;
}

int tcp_close(tcp_ctx *t, int idx)
{
    tcp_conn *c;
    if (!t->started || idx < 0 || idx >= TCP_MAX_CONNS)
        return -1;
    c = conn_at(t, idx);
    if (!c->active)
        return -1;
    switch (c->state) {
#ifndef TCP_CLIENT_ONLY
    case TCP_LISTEN:
        conn_clear(c);
        return 0;
#endif
    case TCP_SYN_SENT:
        tcp_abort(t, idx);
        return 0;
#ifndef TCP_CLIENT_ONLY
    case TCP_SYN_RCVD:
        c->state = TCP_LISTEN;
        c->syn_sent = 0;
        c->remote_ip = 0;
        c->remote_port = 0;
        c->snd_mss = TCP_MSS;
        return 0;
#endif
    case TCP_ESTABLISHED:
        c->state = TCP_FIN_WAIT_1;
        break;
    case TCP_CLOSE_WAIT:
        c->state = TCP_LAST_ACK;
        break;
    case TCP_FIN_WAIT_2:
        enter_time_wait(t, c);
        return 0;
    default:
        return -1;
    }
    if (!c->fin_queued) {
        c->fin_queued = 1;
        c->fin_seq = c->tx_head_seq + (uint32_t)c->tx_len;
    }
    maybe_send(t, c);
    return 0;
}

void tcp_abort(tcp_ctx *t, int idx)
{
    tcp_conn *c;
    if (!t->started || idx < 0 || idx >= TCP_MAX_CONNS)
        return;
    c = conn_at(t, idx);
    if (!c->active)
        return;
#ifdef TCP_CLIENT_ONLY
    if (c->state != TCP_CLOSED && c->remote_port) {
#else
    if (c->state != TCP_LISTEN && c->state != TCP_CLOSED && c->remote_port) {
#endif
        emit_c(t, c, TCP_RST, c->snd_nxt);
        t->rsts_sent++;
    }
    conn_clear(c);
}

int tcp_state_of(const tcp_ctx *t, int idx)
{
    tcp_conn *c;
    if (!t->started || idx < 0 || idx >= TCP_MAX_CONNS)
        return -1;
    c = conn_at((tcp_ctx *)t, idx);
    if (!c->active)
        return TCP_CLOSED;
    return c->state;
}

void tcp_tick(tcp_ctx *t, uint32_t now)
{
    int i;
    if (!t->started)
        return;
    t->now = now;
    for (i = 0; i < TCP_MAX_CONNS; i++) {
        tcp_conn *c = &t->conns[i];
        if (!c->active)
            continue;
#ifndef TCP_CLIENT_ONLY
        if (c->state == TCP_TIME_WAIT &&
            (int32_t)(now - c->tw_deadline) >= 0) {
            conn_clear(c);
            continue;
        }
#endif
        if (has_unacked(c) && (int32_t)(now - c->rtx_deadline) >= 0) {
            if (c->retries >= TCP_MAX_RETRY) {
                tcp_abort(t, i);
                continue;
            }
            retransmit_oldest(t, c);
            t->retransmits++;
            c->retries++;
            if (c->rto_cur < 0x80000000u)
                c->rto_cur *= 2u;
            c->rtx_deadline = now + c->rto_cur;
        }
        maybe_send(t, c);
    }
}

/* Walk TCP options for an MSS value; returns clamped MSS or -1 if absent. */
static int parse_mss(const unsigned char *seg, int seglen, int hdrlen)
{
    int i = TCP_HDR_MIN;
    while (i < hdrlen) {
        int kind = seg[i];
        int olen;
        if (kind == 0)
            break;
        if (kind == 1) {
            i++;
            continue;
        }
        if (i + 1 >= hdrlen)
            break;
        olen = seg[i + 1];
        if (olen < 2 || i + olen > hdrlen || i + olen > seglen)
            break;
        if (kind == 2 && olen == 4) {
            uint32_t mss = get16(seg + i + 2);
            if (mss > TCP_MSS)
                mss = TCP_MSS;
            if (mss < 32u)
                mss = 32u;
            return (int)mss;
        }
        i += olen;
    }
    return -1;
}

TCP_NOINLINE static void compact_tx(tcp_conn *c)
{
    uint32_t drop;
    int i;
    if (seq_leq(c->snd_una, c->tx_head_seq))
        return;
    drop = c->snd_una - c->tx_head_seq;
    if (drop > (uint32_t)c->tx_len)
        drop = (uint32_t)c->tx_len;
    for (i = 0; i + (int)drop < c->tx_len; i++)
        c->tx_buf[i] = c->tx_buf[i + (int)drop];
    c->tx_len -= (int)drop;
    c->tx_head_seq += drop;
}

/* Handshake-stage handling inside tcp_input. Returns 1 when the segment is
 * fully handled, -1 when dropped, 0 to fall through to ACK/data processing
 * (a just-completed SYN_RCVD may carry data). */
static int handle_open(tcp_ctx *t, tcp_conn *c, ip4_addr src_ip, ip4_addr dst_ip,
                       uint16_t sport, uint16_t dport, int flags,
                       uint32_t seq, uint32_t ack, uint16_t win, int mss,
                       int dlen)
{
#ifdef TCP_CLIENT_ONLY
    (void)src_ip;
    (void)dst_ip;
    (void)sport;
    (void)dport;
    (void)dlen;
#endif
#ifndef TCP_CLIENT_ONLY
/* Passive open: a SYN on a listen slot promotes it. */
if (c->state == TCP_LISTEN) {
    if (!(flags & TCP_SYN) || (flags & TCP_ACK) || (flags & TCP_RST)) {
        if (!(flags & TCP_RST))
            emit_rst_for(t, src_ip, dst_ip, sport,
                         dport, flags, seq, ack, dlen);
        t->dropped++;
        return -1;
    }
    c->state = TCP_SYN_RCVD;
    c->remote_ip = src_ip;
    c->remote_port = sport;
    if (mss > 0)
        c->snd_mss = (uint32_t)mss;
    conn_begin(t, c);
    c->rcv_nxt = seq + 1u;
    c->snd_wnd = win;
    emit_c(t, c, TCP_SYN | TCP_ACK, c->iss);
    c->syn_sent = 1;
    arm_rtx(t, c);
    return 1;
}
#endif

/* Reset: accepted when its sequence is exactly rcv_nxt (or any sequence
 * while nothing is established yet); closes the connection silently. */
if (flags & TCP_RST) {
    if (c->state == TCP_SYN_SENT || seq == c->rcv_nxt ||
        (uint16_t)(seq - c->rcv_nxt) <= (uint16_t)rx_free(c)) {
        conn_clear(c);
        return 1;
    }
    t->dropped++;
    return -1;
}

/* Active open completes on SYN+ACK acknowledging our SYN. */
if (c->state == TCP_SYN_SENT) {
    if (!(flags & TCP_SYN) || !(flags & TCP_ACK) ||
        ack != c->iss + 1u) {
        emit_ack(t, c);
        t->dropped++;
        return -1;
    }
    c->state = TCP_ESTABLISHED;
    c->snd_una = c->iss + 1u;
    c->rcv_nxt = seq + 1u;
    c->snd_wnd = win;
    if (mss > 0)
        c->snd_mss = (uint32_t)mss;
    c->retries = 0;
    c->rto_cur = t->cfg.rto_ticks;
    emit_ack(t, c);
    return 1;
}

#ifndef TCP_CLIENT_ONLY
if (c->state == TCP_SYN_RCVD) {
    if (!(flags & TCP_ACK) || ack != c->iss + 1u) {
        emit_ack(t, c);
        t->dropped++;
        return -1;
    }
    c->state = TCP_ESTABLISHED;
    c->snd_una = c->iss + 1u;
    c->snd_wnd = win;
    c->retries = 0;
    c->rto_cur = t->cfg.rto_ticks;
    /* fall through: the completing ACK may carry data */
}
#endif

/* A SYN inside an established connection is answered with a bare ACK. */
if ((flags & TCP_SYN) && c->state == TCP_ESTABLISHED) {
    emit_ack(t, c);
    return 1;
}

    return 0;
}

/* ACK processing for tcp_input. Returns 1 when the connection closed
 * (LAST_ACK acknowledged), 0 to continue to the data path. */
TCP_NOINLINE static int process_ack(tcp_ctx *t, tcp_conn *c, int flags,
                                    uint32_t ack, uint16_t win)
{
/* Acknowledgement processing: window update always recorded; advancing
 * the una only for an ack inside [una, snd_nxt (+FIN)]. */
{
    uint32_t eff_nxt = c->snd_nxt;
    int fin_now = 0;
    if (c->fin_sent)
        eff_nxt = c->fin_seq + 1u;
    if (flags & TCP_ACK) {
        uint16_t adv = (uint16_t)(ack - c->snd_una);
        if (adv <= (uint16_t)(eff_nxt - c->snd_una)) {
            if (adv > 0) {
                fin_now = (c->fin_sent && ack == c->fin_seq + 1u);
                c->snd_una = ack;
                c->retries = 0;
                c->rto_cur = t->cfg.rto_ticks;
                compact_tx(c);
                if (fin_now) {
                    if (c->state == TCP_FIN_WAIT_1)
                        c->state = TCP_FIN_WAIT_2;
                    else if (c->state == TCP_CLOSING)
                        enter_time_wait(t, c);
                    else if (c->state == TCP_LAST_ACK) {
                        conn_clear(c);
                        return 1;
                    }
                }
            }
            c->snd_wnd = win;
            c->probe_deadline = 0;
        }
    }
}

    return 0;
}

/* Data/FIN receive for tcp_input; includes the maybe_send tail. Always
 * returns 0 (segment consumed with or without an ACK). */
TCP_NOINLINE static int recv_data(tcp_ctx *t, tcp_conn *c,
                                  const unsigned char *seg, int hdrlen,
                                  uint32_t seq, int dlen, int flags)
{
/* Data and FIN receive, in-order only. */
{
    uint32_t dseq = seq;
    int ddlen = dlen;
    int in_order_fin = 0;
#ifndef TCP_CLIENT_ONLY
    if (c->state == TCP_TIME_WAIT) {
        /* Re-ACK a retransmitted FIN/data; a pure ACK gets no reply,
         * or two TIME_WAIT peers would ACK each other forever. */
        if (dlen > 0 || (flags & TCP_FIN))
            emit_ack(t, c);
        return 0;
    }
#endif
    if (seq_before(dseq, c->rcv_nxt)) {
        uint32_t trim = c->rcv_nxt - dseq;
        if (trim >= (uint32_t)ddlen && !(flags & TCP_FIN)) {
            emit_ack(t, c);   /* duplicate of consumed bytes */
            goto out;
        }
        if (trim < (uint32_t)ddlen) {
            dseq += trim;
            ddlen -= (int)trim;
        }
    }
    if (dseq == c->rcv_nxt && ddlen > 0) {
        int n = ddlen < rx_free(c) ? ddlen : rx_free(c);
        int data_off = (int)(dseq - seq);   /* bytes trimmed as dup */
        int off = c->rx_head;
        int k;
        for (k = 0; k < n; k++) {
            c->rx_buf[off] = seg[hdrlen + data_off + k];
            off = (off + 1) & (TCP_RX_RING - 1);
        }
        c->rx_head = off;
        c->rx_len += n;
        c->rcv_nxt += (uint32_t)n;
        ddlen -= n;
    }
    /* The FIN consumes the sequence right after this segment's data;
     * it is in order once rcv_nxt has reached exactly that point. */
    if ((flags & TCP_FIN) &&
        (uint16_t)(c->rcv_nxt - seq) == (uint16_t)dlen)
        in_order_fin = 1;
    if (in_order_fin) {
        c->rcv_nxt++;
        if (c->state == TCP_ESTABLISHED)
            c->state = TCP_CLOSE_WAIT;
        else if (c->state == TCP_FIN_WAIT_1)
            c->state = TCP_CLOSING;
        else if (c->state == TCP_FIN_WAIT_2)
            enter_time_wait(t, c);
        emit_ack(t, c);
        goto out;
    }
    if (dlen > 0 || (flags & TCP_FIN))
        emit_ack(t, c);
out:
    maybe_send(t, c);
    return 0;
}
}

TCP_NOINLINE static tcp_conn *find_conn(tcp_ctx *t, ip4_addr src_ip,
                                        uint16_t sport, uint16_t dport)
{
    int i;
    for (i = 0; i < TCP_MAX_CONNS; i++) {
        tcp_conn *x = &t->conns[i];
        if (x->active && x->state != TCP_LISTEN &&
            x->local_port == dport && x->remote_port == sport &&
            x->remote_ip == src_ip)
            return x;
    }
#ifndef TCP_CLIENT_ONLY
    for (i = 0; i < TCP_MAX_CONNS; i++) {
        tcp_conn *x = &t->conns[i];
        if (x->active && x->state == TCP_LISTEN && x->local_port == dport)
            return x;
    }
#endif
    return (tcp_conn *)0;
}

int tcp_input(tcp_ctx *t, const unsigned char *pkt, int len)
{
    ip4_core *h;
    int ihl, proto, totlen, seglen, hdrlen, dlen;
    const unsigned char *seg;
    uint16_t sport, dport, win;
    uint32_t seq, ack, src_ip, dst_ip;
    int flags, mss;
    tcp_conn *c = (tcp_conn *)0;

    if (!t->started || !pkt || len < IP4_HDR_MIN + TCP_HDR_MIN)
        return -1;
    if (ip4_parse(pkt, len, &ihl, &proto, &totlen) < 0)
        return -1;
    if (proto != IP4_PROTO_TCP || totlen > len ||
        totlen < ihl + TCP_HDR_MIN)
        return -1;
    seg = pkt + ihl;
    seglen = totlen - ihl;
    hdrlen = (seg[12] >> 4) * 4;
    if (hdrlen < TCP_HDR_MIN || hdrlen > TCP_HDR_MAX || hdrlen > seglen)
        return -1;
    sport = get16(seg);
    dport = get16(seg + 2);
    if (sport == 0 || dport == 0)
        return -1;
    h = &t->ip4;
    src_ip = get32(pkt + 12);
    dst_ip = get32(pkt + 16);
    if (h->ip != dst_ip)
        return -1;              /* not addressed to us */
    if (tcp_checksum(src_ip, dst_ip, seg, seglen) != 0) {
        t->dropped++;
        return -1;              /* bad checksum: silent drop */
    }
    seq = get32(seg + 4);
    ack = get32(seg + 8);
    win = get16(seg + 14);
    flags = seg[13];
    dlen = seglen - hdrlen;
    mss = parse_mss(seg, seglen, hdrlen);

    c = find_conn(t, src_ip, sport, dport);
    if (!c) {
#ifndef TCP_CLIENT_ONLY
        if (!(flags & TCP_RST))
            emit_rst_for(t, src_ip, dst_ip, sport, dport,
                         flags, seq, ack, dlen);
#endif
        t->dropped++;
        return -1;
    }

    {
        int hr = handle_open(t, c, src_ip, dst_ip, sport, dport, flags,
                             seq, ack, win, mss, dlen);
        if (hr > 0)
            return 0;
        if (hr < 0)
            return -1;
    }

    if (process_ack(t, c, flags, ack, win))
        return 0;

    return recv_data(t, c, seg, hdrlen, seq, dlen, flags);
}
