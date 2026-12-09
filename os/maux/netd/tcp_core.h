/* tcp_core.h -- pure-C minimal RFC 793 TCP engine for the MAUX netd (A2-711).
 *
 * Link-internal core, sibling of ipv4_core/vjhc/ppp_core: no stdio, no heap,
 * no syscalls. All state lives in one caller-owned tcp_ctx with two fixed
 * connection slots, a 512-byte flight buffer and a 512-byte receive ring per
 * connection, and calls out through an IP-datagram transmit callback.
 *
 * Bounds (acceptance literals): our MSS is 256, the peer MSS is clamped to
 * 256, at most two segments are in flight per connection, and the receive
 * window advertised is the ring capacity. Segments arriving ahead of
 * rcv_nxt inside the window are dropped and later retransmitted by the peer;
 * the engine keeps no out-of-order queue. Malformed segments and bad
 * checksums are dropped silently; a well-formed segment matching no
 * connection and no listen port draws an RST.
 */
#ifndef TCP_CORE_H
#define TCP_CORE_H

#include <stdint.h>
#include "ipv4_core.h"

#define TCP_MSS        256
#ifndef TCP_MAX_CONNS
#define TCP_MAX_CONNS  2
#endif
#ifndef TCP_TX_FLIGHT
#define TCP_TX_FLIGHT  512   /* unacked+queued bytes retained per connection */
#endif
#ifndef TCP_RX_RING
#define TCP_RX_RING    512   /* receive ring per connection == advertised window */
#endif
#define TCP_HDR_MIN    20
#define TCP_HDR_MAX    60

/* RFC 793 states, in RFC order. */
enum tcp_state {
    TCP_CLOSED = 0,
    TCP_LISTEN,
    TCP_SYN_SENT,
    TCP_SYN_RCVD,
    TCP_ESTABLISHED,
    TCP_FIN_WAIT_1,
    TCP_FIN_WAIT_2,
    TCP_CLOSE_WAIT,
    TCP_CLOSING,
    TCP_LAST_ACK,
    TCP_TIME_WAIT
};

/* TCP flag bits (header byte 13). */
#define TCP_FIN 0x01
#define TCP_SYN 0x02
#define TCP_RST 0x04
#define TCP_PSH 0x08
#define TCP_ACK 0x10

typedef void (*tcp_tx_fn)(void *ctx, const unsigned char *ip_pkt, int len);

typedef struct {
    uint32_t iss;            /* initial send sequence of the first connection */
    uint32_t rto_ticks;      /* retransmit timeout base, caller tick units */
    uint32_t timewait_ticks; /* TIME_WAIT dwell before CLOSED */
} tcp_cfg;

typedef struct {
    unsigned char active;
    unsigned char passive;   /* slot came from tcp_listen until tcp_accept */
    unsigned char state;     /* enum tcp_state; LISTEN slots are passive */
    uint32_t local_ip;
    uint32_t remote_ip;
    uint16_t local_port;
    uint16_t remote_port;
    uint32_t iss;
    uint32_t snd_una;
    uint32_t snd_nxt;        /* tx_head_seq + tx_len */
    uint32_t snd_wnd;        /* peer advertised window */
    uint32_t snd_mss;        /* peer MSS clamped to TCP_MSS */
    uint32_t rcv_nxt;
    uint32_t tx_head_seq;    /* sequence of tx_buf[0] */
    uint32_t tx_sent_seq;    /* next sequence not yet transmitted */
    int      tx_len;         /* bytes retained in tx_buf */
    unsigned char fin_queued; /* FIN occupies the sequence after buffered data */
    unsigned char fin_sent;  /* FIN sequence number has been transmitted */
    uint32_t fin_seq;
    unsigned char syn_sent;  /* SYN at iss has been transmitted */
    uint32_t rto_cur;
    int      retries;
    uint32_t rtx_deadline;   /* tick by which unacked data must be acked */
    uint32_t tw_deadline;    /* TIME_WAIT expiry tick */
    uint32_t probe_deadline; /* zero-window persist probe due tick */
    unsigned char tx_buf[TCP_TX_FLIGHT];
    unsigned char rx_buf[TCP_RX_RING];
    int      rx_head;        /* write index */
    int      rx_tail;        /* read index */
    int      rx_len;         /* readable bytes */
} tcp_conn;

typedef struct {
    tcp_cfg   cfg;
    ip4_core  ip4;
    tcp_tx_fn tx;
    void     *tx_ctx;
    uint32_t  now;           /* last tick seen; arms deadlines in send paths */
    uint32_t  iss_next;
    int       started;
    unsigned long dropped;   /* malformed/wrong-connection segments dropped */
    unsigned long rsts_sent;
    unsigned long retransmits;
    tcp_conn  conns[TCP_MAX_CONNS];
    /* Shared TX assembly scratch (A2-712: hoisted off the 65C02 stack). */
    unsigned char tx_pkt[IP4_HDR_MIN + TCP_HDR_MAX + TCP_MSS];
} tcp_ctx;

void tcp_init(tcp_ctx *t, ip4_addr local_ip, const tcp_cfg *cfg,
              tcp_tx_fn tx, void *tx_ctx);
int  tcp_listen(tcp_ctx *t, uint16_t port);            /* conn idx or -1 */
int  tcp_accept(tcp_ctx *t, int listen_idx);           /* promoted conn or -1 */
int  tcp_connect(tcp_ctx *t, ip4_addr remote_ip, uint16_t remote_port,
                 uint16_t local_port);                 /* conn idx or -1 */
int  tcp_send(tcp_ctx *t, int idx, const unsigned char *data, int len);
int  tcp_recv(tcp_ctx *t, int idx, unsigned char *buf, int cap);
int  tcp_close(tcp_ctx *t, int idx);                   /* graceful FIN */
void tcp_abort(tcp_ctx *t, int idx);                   /* RST + CLOSED */
int  tcp_input(tcp_ctx *t, const unsigned char *ip_pkt, int len);
void tcp_tick(tcp_ctx *t, uint32_t now);
int  tcp_state_of(const tcp_ctx *t, int idx);

#endif /* TCP_CORE_H */
