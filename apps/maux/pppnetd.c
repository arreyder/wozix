/* pppnetd -- standalone 1-bank PPP daemon (A2-715).
 *
 *   pppnetd [-b 9600|19200] [-d <dev>] [-n <rounds>] [-t]
 *
 * The PPP sibling of netd: same file-backed control channel
 * (os/maux/netd/netd_ipc.h) and the same /var/run state files (conf, stat,
 * req, tap), but the wire is RFC 1661/1662 PPP (ppp_core) with a native
 * TCP engine (tcp_core) instead of SLIP. apps/maux/netd.c is untouched;
 * this program links ppp_core + tcp_core + ipv4_core + vjhc only.
 *
 * Requests (netd.req, consumed): ping/udp exactly as netd, plus
 *   tcp <ipv4> <dport> <tag> [<hex tx>]
 * which runs one bounded TCP transaction (connect, send TX, read until
 * peer FIN, a 2 s idle gap after first data, or the reply cap; no
 * half-close -- the go peer truncates early-FIN echoes) and writes the
 * reply to netd.tcp.<tag> (status/errno/bytes/data). One transaction
 * at a time;
 * a second while busy gets an immediate NETD_TCP_ERR_BUSY reply.
 *
 * VJHC: RX TCP is decompressed (vjhc_decompress); TX is sent plain
 * (no vjhc_compress) -- a bank-fit trim, see the Makefile rule. The
 * IPCP VJHC option is still negotiated, so the peer may compress
 * toward us; plain-IP TX is always valid PPP.
 *
 * -b programs the 6551 ACIA control register through SYS_NET INIT
 * (0x1E = 9600 8N1, 0x1F = 19200 8N1), default 9600, only for /dev/ttya0.
 *
 * HOST_SIM (PPPNETD_HOST_SIM): the serial device is replaced by a loopback
 * TCP socket (PPPNETD_SIM_PORT, default 19077) and the clock by
 * CLOCK_MONOTONIC, so scripts/test-pppnetd-e2e.sh can run this exact
 * daemon loop against a2slipd -ppp on HOST. State dir comes from the
 * build's NETD_STATE_DIRS override.
 */

/* A2-1569: the feature-test macro must precede every system header (the
 * help header includes <string.h>). */
#ifdef PPPNETD_HOST_SIM
#define _POSIX_C_SOURCE 200809L
#endif
#include "cli_help.h"
#include <errno.h>
#include <fcntl.h>
#ifndef PPPNETD_HOST_SIM
#include <kstat.h>
#include <maux.h>
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#ifdef PPPNETD_HOST_SIM
#include <arpa/inet.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <time.h>
#endif

#include "../../os/maux/netd/ppp_core.h"
#ifdef TCP_MSS
#undef TCP_MSS
#endif
#include "../../os/maux/netd/tcp_core.h"
#include "../../os/maux/netd/ipv4_core.h"
#include "../../os/maux/netd/vjhc.h"
#include "../../os/maux/netd/netd_ipc.h"

#define PPPNETD_FRAME_MAX 584 /* MRU 576 + PPP overhead */
#define PPPNETD_TAP_KEEP  64
#define PPPNETD_TXN_TIMEOUT 1080UL /* 60 Hz ticks: ~18 s with nothing new (A2-977) */
#define PPPNETD_TXN_MAX     1680UL /* ... and ~28 s in all: nc and httpget wait 30 */
#define PPPNETD_TXN_IDLE    120UL /* finish OK after 2 s without new RX data */
#define PPPNETD_TXN_MORE    360UL /* ... after 6 s when the last data filled the window: the
                                   * peer has more, and a round trip here takes seconds */
#define PPPNETD_OPEN_RETRY  180UL  /* resend LCP/IPCP ConfReq every ~3 s */

static ppp_ctx ppp;
static tcp_ctx tcp;
static ip4_core ip;
#ifndef PPPNETD_NO_VJHC
static vjhc_decomp decomp;
#endif
static netd_stat nstat;
static netd_conf conf;
static ppp_rx prx;
/* A2-983: the serialized PPP frame is consumed by xport_write before
 * tap_write formats text. No request text survives parsing or a send.
 * In contrast, the receive chunk stays live across packet dispatch,
 * but is dead by the time send_request decodes the next request. */
static union {
    unsigned char frame[PPPNETD_FRAME_MAX];
    char text[1248];
} output;
static union {
    unsigned char chunk[255];
    netd_req request;
} input;
static unsigned long tap_lines;
static unsigned dbg_bad, dbg_reqs;
static int dev_fd = -1;
#ifndef PPPNETD_HOST_SIM
static unsigned long tick_now_cache;
#endif

/* ---- transport (serial on target, loopback socket in HOST_SIM) ---- */

#ifdef PPPNETD_HOST_SIM
static unsigned long sim_now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (unsigned long)(ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
}
#endif

/* One clock in 60 Hz ticks on both builds (no division helpers):
 * tcp_core deadlines and the transaction timeout use the same unit. */
static unsigned long tick_now(void)
{
#ifdef PPPNETD_HOST_SIM
    return sim_now_ms() * 60UL / 1000UL;
#else
    struct maux_tickinfo tick;
    if (maux_tick(&tick) == 0)
        tick_now_cache = tick.ticks;
    return tick_now_cache;
#endif
}

#ifdef PPPNETD_HOST_SIM
static int xport_poll(void)
{
    struct pollfd pfd;
    pfd.fd = dev_fd;
    pfd.events = POLLIN;
    return poll(&pfd, 1, 50) > 0 ? 1 : 0;
}
static int xport_read(unsigned char *buf, int cap)
{
    ssize_t n = recv(dev_fd, buf, (size_t)cap, 0);
    return n > 0 ? (int)n : (n == 0 ? 0 : -2);
}
static int xport_more(void)
{
    struct pollfd pfd;
    pfd.fd = dev_fd;
    pfd.events = POLLIN;
    return poll(&pfd, 1, 0) > 0 ? 1 : 0;
}
static void xport_write(const unsigned char *buf, int len)
{
    int off = 0;
    while (off < len) {
        ssize_t n = send(dev_fd, buf + off, (size_t)(len - off), 0);
        if (n <= 0) {
            if (errno == EINTR)
                continue;
            return;
        }
        off += (int)n;
    }
}
#else
static int xport_poll(void)
{
    struct maux_tickinfo tick;
    unsigned long deadline;
    if (!netd_fd_pollable(dev_fd))
        return 0;
    if (maux_tick(&tick) != 0)
        return 0;
    deadline = tick.ticks + 6;
    return maux_poll((unsigned char)(1u << dev_fd), deadline) > 0 ? 1 : 0;
}
static int xport_read(unsigned char *buf, int cap)
{
    int n = read(dev_fd, buf, (unsigned)cap);
    return n > 0 ? n : (n == 0 ? 0 : -2);
}
/* Is there more, or is the peer still sending (A2-977)? A poll that does not sleep: with the
 * ring empty the kernel looks at the line, for as long as bytes keep coming. */
static int xport_more(void)
{
    unsigned long now = tick_now();
    if (!netd_fd_pollable(dev_fd))
        return 0;
    return maux_poll((unsigned char)(1u << dev_fd), now ? now : 1UL) > 0;
}
static void xport_write(const unsigned char *buf, int len)
{
    (void)write(dev_fd, buf, (unsigned)len);
}
#endif


/* ---- local formatting: no stdio/snprintf in the target image ----
 * The netd_ipc.h formatters use snprintf, which pulls the ministdio
 * printf core (~4 KiB) into any TU that calls them. The daemon only
 * needs stat/conf/reply/tap lines and state paths, so it formats with
 * bounded appenders producing byte-identical output (netd_host_test
 * pins the header formats; the sim e2e checks these bytes live). */

static void ap_str(char **p, char *end, const char *s)
{
    while (*s && *p < end)
        *(*p)++ = *s++;
}

/* Subtraction-based decimal: avoids pulling the 32-bit division
 * helpers (__udivsi4/__udivmodsi4, ~0.8 KiB) for stat formatting. */
static void ap_ul(char **p, char *end, unsigned long v)
{
    static const unsigned long pw10[10] = {
        1000000000UL, 100000000UL, 10000000UL, 1000000UL, 100000UL,
        10000UL, 1000UL, 100UL, 10UL, 1UL
    };
    int i, started = 0;
    for (i = 0; i < 10; i++) {
        unsigned d = 0;
        while (v >= pw10[i]) {
            v -= pw10[i];
            d++;
        }
        if ((d || started || i == 9) && *p < end) {
            *(*p)++ = (char)('0' + d);
            started = 1;
        }
    }
}

static void ap_hex2(char **p, char *end, unsigned char b)
{
    static const char hexd[] = "0123456789abcdef";
    if (*p < end)
        *(*p)++ = hexd[b >> 4];
    if (*p < end)
        *(*p)++ = hexd[b & 15];
}

static void ap_dotted(char **p, char *end, uint32_t ip)
{
    int i;
    for (i = 0; i < 4; i++) {
        ap_ul(p, end, (ip >> (24 - 8 * i)) & 0xFFUL);
        if (i < 3 && *p < end)
            *(*p)++ = '.';
    }
}

static int fmt_stat_local(const netd_stat *s, char *out, int cap)
{
    char *p = out, *end = out + cap - 1;
    ap_str(&p, end, "rx_packets "); ap_ul(&p, end, s->rx_packets); ap_str(&p, end, "\n");
    ap_str(&p, end, "tx_packets "); ap_ul(&p, end, s->tx_packets); ap_str(&p, end, "\n");
    ap_str(&p, end, "rx_bytes "); ap_ul(&p, end, s->rx_bytes); ap_str(&p, end, "\n");
    ap_str(&p, end, "tx_bytes "); ap_ul(&p, end, s->tx_bytes); ap_str(&p, end, "\n");
    ap_str(&p, end, "crc_errors "); ap_ul(&p, end, s->crc_errors); ap_str(&p, end, "\n");
    ap_str(&p, end, "oversize "); ap_ul(&p, end, s->oversize); ap_str(&p, end, "\n");
    ap_str(&p, end, "vj_compressed "); ap_ul(&p, end, s->vj_compressed); ap_str(&p, end, "\n");
    ap_str(&p, end, "vj_uncompressed "); ap_ul(&p, end, s->vj_uncompressed); ap_str(&p, end, "\n");
    *p = '\0';
    return (int)(p - out);
}

static int fmt_conf_local(const netd_conf *c, char *out, int cap)
{
    char *p = out, *end = out + cap - 1;
    ap_str(&p, end, "# netd.conf -- written by ifconfig/route (A2-663)\nip ");
    ap_dotted(&p, end, (uint32_t)c->ip);
    ap_str(&p, end, "\nmask ");
    ap_dotted(&p, end, (uint32_t)c->mask);
    ap_str(&p, end, "\ngw ");
    ap_dotted(&p, end, (uint32_t)c->gw);
    ap_str(&p, end, "\ndns ");
    ap_dotted(&p, end, (uint32_t)c->dns);
    ap_str(&p, end, "\nmtu ");
    ap_ul(&p, end, c->mtu);
    ap_str(&p, end, "\n");
    *p = '\0';
    return (int)(p - out);
}

/* Chunked reply writer: header lines, then hex data in 128-byte
 * pieces straight from the caller buffer — no monolithic reply
 * scratch. Sequential writes on one fd (state-file seek ban). */
static void write_reply(const char *path, int status, int err,
                        const unsigned char *data, int dlen)
{
    char chunk[256];
    char hdr[64];
    char *p = hdr, *end = hdr + sizeof hdr - 1;
    int fd, off, i, n;

    ap_str(&p, end, "status "); ap_ul(&p, end, (unsigned long)status);
    ap_str(&p, end, "\nerrno "); ap_ul(&p, end, (unsigned long)err);
    ap_str(&p, end, "\nbytes "); ap_ul(&p, end, (unsigned long)dlen);
    ap_str(&p, end, "\ndata ");
    *p = '\0';
    fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0)
        return;
    n = (int)(p - hdr);
    if (write(fd, hdr, (unsigned)n) != n) {
        close(fd);
        return;
    }
    for (off = 0; off < dlen; off += 128) {
        int m = dlen - off < 128 ? dlen - off : 128;
        for (i = 0; i < m; i++) {
            static const char hexd[] = "0123456789abcdef";
            chunk[2 * i] = hexd[data[off + i] >> 4];
            chunk[2 * i + 1] = hexd[data[off + i] & 15];
        }
        if (write(fd, chunk, (unsigned)(2 * m)) != 2 * m) {
            close(fd);
            return;
        }
    }
    if (write(fd, "\n", 1) != 1) {
        /* truncated reply: client parse rejects on byte mismatch */
    }
    close(fd);
}

static int tap_line_local(int tx, const unsigned char *pkt, int len,
                          char *out, int cap)
{
    char *p = out, *end = out + cap - 1;
    int i;
    if (len < 0 || 2 + len * 2 + 2 > cap)
        return -1;
    ap_str(&p, end, tx ? "TX " : "RX ");
    for (i = 0; i < len; i++)
        ap_hex2(&p, end, pkt[i]);
    ap_str(&p, end, "\n");
    *p = '\0';
    return (int)(p - out);
}

static const char *state_dir_local(void)
{
    static const char *dirs[] = { NETD_STATE_DIRS };
    static int cached = -1;
    char probe[96];
    unsigned i;
    if (cached >= 0)
        return dirs[cached];
    for (i = 0; i < sizeof dirs / sizeof dirs[0]; i++) {
        char *p = probe, *end = probe + sizeof probe - 1;
        int fd;
        ap_str(&p, end, dirs[i]);
        ap_str(&p, end, "/.netd");
        if (p >= end)
            continue;
        *p = '\0';
        fd = open(probe, O_WRONLY | O_CREAT | O_APPEND, 0600);
        if (fd >= 0) {
            close(fd);
            cached = (int)i;
            break;
        }
    }
    if (cached < 0)
        cached = (int)(sizeof dirs / sizeof dirs[0]) - 1;
    return dirs[cached];
}

/* One path rebuilt per call; every daemon use is inside a single
 * statement, so the one static buffer is safe (same rule as header). */
static char path_buf[128];

static const char *path_join_local(const char *name)
{
    char *p = path_buf, *end = path_buf + sizeof path_buf - 1;
    ap_str(&p, end, state_dir_local());
    ap_str(&p, end, "/");
    ap_str(&p, end, name);
    *p = '\0';
    return path_buf;
}

static const char *reply_path_local(const char *tag)
{
    char *p = path_buf, *end = path_buf + sizeof path_buf - 1;
    ap_str(&p, end, state_dir_local());
    ap_str(&p, end, "/netd.tcp.");
    ap_str(&p, end, tag && netd_tcp_tag_ok(tag) ? tag : "bad");
    *p = '\0';
    return path_buf;
}

#undef NETD_CONF_PATH
#define NETD_CONF_PATH (path_join_local("netd.conf"))
#undef NETD_STAT_PATH
#define NETD_STAT_PATH (path_join_local("netd.stat"))
#undef NETD_REQ_PATH
#define NETD_REQ_PATH (path_join_local("netd.req"))
#undef NETD_TAP_PATH
#define NETD_TAP_PATH (path_join_local("netd.tap"))

static void err_puts(const char *s)
{
    int n = 0;
    while (s[n])
        n++;
    if (n > 0) {
        ssize_t wr = write(2, s, (unsigned)n);
        (void)wr;
    }
}

#ifndef PPPNETD_HOST_SIM
static void err_ul(unsigned long v)
{
    char buf[24];
    char *p = buf, *end = buf + sizeof buf - 1;
    ap_ul(&p, end, v);
    *p = '\0';
    err_puts(buf);
}
#endif

/* ---- state files (copied patterns from netd.c; see its seek warning) ---- */

static int read_file(const char *path, char *buf, int cap)
{
    int fd = open(path, O_RDONLY), n = 0;
    if (fd < 0)
        return -1;
    n = read(fd, buf, (unsigned)cap - 1);
    close(fd);
    if (n < 0)
        return -1;
    buf[n] = '\0';
    return n;
}

static void write_file(const char *path, const char *buf, int len)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0)
        return;
    {
        ssize_t wr = write(fd, buf, (unsigned)len);
        (void)wr;
    }
    close(fd);
}


/* The caller is done with the formatted text. Pad the record in
 * place in the 512-byte scratch instead of copying it onto the stack. */
static void stat_write(char *buf, int len)
{
    static char prev[256];
    int fd;
    if (len <= 0 || len > (int)sizeof prev)
        return;
    memset(buf + len, ' ', sizeof prev - (size_t)len);
    /* only a changed record is written (A2-960), as netd does */
    if (memcmp(buf, prev, sizeof prev) == 0)
        return;
    memcpy(prev, buf, sizeof prev);
    fd = open(NETD_STAT_PATH, O_WRONLY | O_CREAT, 0644);
    if (fd < 0)
        return;
    {
        ssize_t wr = write(fd, buf, sizeof prev);
        (void)wr;
    }
    close(fd);
}

/* Startup publishes configuration before the loop. Within each round
 * request parsing is consumed before a send can tap, and status formatting
 * follows all packet, tap and reply work. No text survives its write. */

#define PPP_TEXT_CAP 512
static void publish_conf(void)
{
    char *const text = output.text;
    int n;
    if (read_file(NETD_CONF_PATH, text, PPP_TEXT_CAP) > 0)
        return;
    n = fmt_conf_local(&conf, text, PPP_TEXT_CAP);
    if (n > 0)
        write_file(NETD_CONF_PATH, text, n);
}

static unsigned char frame_pkt[PPPNETD_FRAME_MAX];

static unsigned long tap_bytes;
static int tap_fd = -1;

static void tap_write(int tx, const unsigned char *pkt, int len)
{
    char *line = output.text;
    int n;
    if (!tap_lines)
        return;
    n = tap_line_local(tx, pkt, len, line, (int)sizeof output.text);
    if (n <= 0)
        return;
    if (tap_bytes + (unsigned long)n >
        (unsigned long)NETD_TAP_MAXLEN * (unsigned long)PPPNETD_TAP_KEEP) {
        if (tap_fd >= 0) {
            close(tap_fd);
            tap_fd = -1;
        }
        tap_fd = open(NETD_TAP_PATH, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        tap_bytes = 0;
    }
    if (tap_fd < 0)
        tap_fd = open(NETD_TAP_PATH, O_WRONLY | O_CREAT, 0644);
    if (tap_fd < 0)
        return;
    if (write(tap_fd, line, (unsigned)n) != n)
        return;
    tap_bytes += (unsigned long)n;
}

/* ---- link send path ---- */

static void send_ip_packet(unsigned proto, const unsigned char *pkt, int len)
{
    int n = ppp_send(&ppp, proto, pkt, len, output.frame, (int)sizeof(output.frame));
    if (n <= 0)
        return;
    xport_write(output.frame, n);
    nstat.tx_packets++;
    nstat.tx_bytes += (unsigned long)(len >= 0 ? len : 0);
    tap_write(1, pkt, len);
}

static void tcp_tx_cb(void *ctx, const unsigned char *pkt, int len)
{
    (void)ctx;
    send_ip_packet(PPP_PROTO_IP, pkt, len);
}

/* ---- TCP transaction state ---- */

typedef struct {
    int active;
    int conn_idx;
    unsigned short next_port;
    char tag[16];
    unsigned char tx[NETD_TCP_TX_MAX];
    int txlen, tx_sent;
    unsigned char rx[NETD_TCP_RX_MAX];
    int rxlen;
    int saw_established;
    int overflow;
    unsigned long deadline;     /* moves with progress (A2-977) */
    unsigned long last_deadline; /* and this does not */
    unsigned long last_rx_tick;
    int rx_seen, tx_seen, rx_step;  /* rx_step: how much came last */
} txn_t;

static txn_t txn;

static void txn_finish(int status, int err)
{
    write_reply(reply_path_local(txn.tag), status, err, txn.rx, txn.rxlen);
    if (txn.conn_idx >= 0 && tcp_state_of(&tcp, txn.conn_idx) != TCP_CLOSED)
        tcp_abort(&tcp, txn.conn_idx);
    txn.active = 0;
    txn.conn_idx = -1;
}

static void txn_start(const netd_req *r)
{
    memset(&txn, 0, sizeof txn);
    strcpy(txn.tag, r->tag);
    memcpy(txn.tx, r->payload, (size_t)r->plen);
    txn.txlen = r->plen;
    txn.next_port = (unsigned short)(4400 + (dbg_reqs & 0x3FF));
    txn.conn_idx = tcp_connect(&tcp, r->dst, (unsigned short)r->dport,
                                txn.next_port);
    if (txn.conn_idx < 0) {
        /* No free slot (should not happen while !active): answer busy. */
        write_reply(reply_path_local(r->tag), NETD_TCP_ERR_BUSY, 0, 0, 0);
        return;
    }
    txn.active = 1;
    txn.deadline = tick_now() + PPPNETD_TXN_TIMEOUT;
    txn.last_deadline = tick_now() + PPPNETD_TXN_MAX;
    txn.last_rx_tick = tick_now();
}

static void txn_step(void)
{
    int st, n;
    if (!txn.active)
        return;
    st = tcp_state_of(&tcp, txn.conn_idx);
    if (st == TCP_ESTABLISHED)
        txn.saw_established = 1;
    if (st == TCP_ESTABLISHED || st == TCP_CLOSE_WAIT) {
        while (txn.tx_sent < txn.txlen) {
            n = tcp_send(&tcp, txn.conn_idx, txn.tx + txn.tx_sent,
                         txn.txlen - txn.tx_sent);
            if (n <= 0)
                break;
            txn.tx_sent += n;
        }
        if (txn.tx_sent != txn.tx_seen) {   /* the peer acknowledged: room for more */
            txn.tx_seen = txn.tx_sent;
            txn.deadline = tick_now() + PPPNETD_TXN_TIMEOUT;
        }
        /* No half-close: the A2-714 interop driver proved the go echo
         * peer truncates its reply at the window boundary when the
         * client FINs early (580 B echo arrived as exactly 512 B).
         * Completion is peer FIN (CLOSE_WAIT) or the idle rule below;
         * txn_finish aborts the connection either way. */
    }
    if (st == TCP_ESTABLISHED || st == TCP_CLOSE_WAIT ||
        st == TCP_FIN_WAIT_1 || st == TCP_FIN_WAIT_2 || st == TCP_CLOSING ||
        st == TCP_LAST_ACK) {
        /* Drain fully each iteration: one recv per poll lets the
         * 512-byte conn ring fill, drops segments, and stalls the
         * peer window (580 B echo truncated at exactly 512). */
        while (txn.rxlen < NETD_TCP_RX_MAX &&
               (n = tcp_recv(&tcp, txn.conn_idx, txn.rx + txn.rxlen,
                             NETD_TCP_RX_MAX - txn.rxlen)) > 0)
            txn.rxlen += n;
        if (txn.rxlen >= NETD_TCP_RX_MAX) {
            unsigned char sink[64];
            while ((n = tcp_recv(&tcp, txn.conn_idx, sink,
                                  (int)sizeof(sink))) > 0)
                txn.overflow = 1;
        }
    }
    if (st == TCP_CLOSE_WAIT) {
        txn_finish(txn.overflow ? NETD_TCP_ERR_OVERFLOW : NETD_TCP_OK, 0);
        return;
    }
    if (st == TCP_CLOSED) {
        if (!txn.saw_established)
            txn_finish(NETD_TCP_ERR_REFUSED, 111);
        else
            txn_finish(txn.overflow ? NETD_TCP_ERR_OVERFLOW : NETD_TCP_OK, 0);
        return;
    }
    /* noted after the drain: before it, the step that brought data still saw the old time and
     * could call the answer finished at once (A2-977) */
    if (txn.rxlen != txn.rx_seen) {
        txn.rx_step = txn.rxlen - txn.rx_seen;
        txn.rx_seen = txn.rxlen;
        txn.last_rx_tick = tick_now();
        txn.deadline = tick_now() + PPPNETD_TXN_TIMEOUT;
    }
    /* Peer answered but holds the connection open (daytime-style,
     * or echo peer awaiting more input): deliver what arrived after
     * 2 s of quiet instead of waiting for the full deadline. */
    if (txn.saw_established && txn.tx_sent >= txn.txlen && txn.rxlen > 0 &&
        tick_now() - txn.last_rx_tick >=
            (txn.rx_step >= TCP_RX_RING ? PPPNETD_TXN_MORE : PPPNETD_TXN_IDLE)) {
        txn_finish(txn.overflow ? NETD_TCP_ERR_OVERFLOW : NETD_TCP_OK, 0);
        return;
    }
    /* A2-977: a transfer that is moving is not timed out for being slow */
    if ((long)(tick_now() - txn.deadline) >= 0 || (long)(tick_now() - txn.last_deadline) >= 0)
        txn_finish(NETD_TCP_ERR_TIMEOUT, ETIMEDOUT);
}

/* ---- inbound dispatch ---- */

static void dispatch_ip(const unsigned char *pkt, int len)
{
#ifdef PPPNETD_NO_VJHC
    /* No decompress output shares frame_pkt in this build, and
     * dispatch (rx drain) never nests send_request: alias obody. */
    unsigned char *obody = frame_pkt;
    const int ocap = (int)sizeof frame_pkt;
#else
    static unsigned char obody[PPPNETD_FRAME_MAX];
    const int ocap = (int)sizeof obody;
#endif
    int reply;
    nstat.rx_packets++;
    nstat.rx_bytes += (unsigned long)len;
    tap_write(0, pkt, len);
    if (len >= 20 && pkt[9] == IP4_PROTO_TCP) {
        tcp_input(&tcp, pkt, len);
        return;
    }
    /* ICMP Echo replies and UDP counting exactly as netd.c's ip4_handle. */
    reply = ip4_handle(&ip, pkt, len, obody, ocap);
    if (reply > 0)
        send_ip_packet(PPP_PROTO_IP, obody, reply);
}

static void handle_frame(unsigned proto, const unsigned char *info, int len)
{
    if (proto == PPP_PROTO_LCP || proto == PPP_PROTO_IPCP) {
        int n = ppp_input(&ppp, proto, info, len, output.frame, (int)sizeof(output.frame));
        if (n > 0)
            xport_write(output.frame, n);
        return;
    }
    if (proto == PPP_PROTO_IP) {
        dispatch_ip(info, len);
        return;
    }
#ifndef PPPNETD_NO_VJHC
    if (proto == PPP_PROTO_VJHC_TCP || proto == PPP_PROTO_VJHC_UNC) {
        unsigned char *pkt = frame_pkt;
        unsigned char typ = (proto == PPP_PROTO_VJHC_TCP)
                                 ? VJHC_TYPE_COMPRESSED_TCP
                                 : VJHC_TYPE_UNCOMPRESSED_TCP;
        int n;
        if (typ == VJHC_TYPE_COMPRESSED_TCP)
            nstat.vj_compressed++;
        else
            nstat.vj_uncompressed++;
        n = vjhc_decompress(&decomp, typ, info, len, pkt, (int)sizeof frame_pkt);
        if (n == VJHC_ERR_TOSS || n == VJHC_ERR_BAD) {
            nstat.crc_errors++;
            return;
        }
        if (n < 0)
            return;
        dispatch_ip(pkt, n);
    }
#endif
}

/* ---- request file ---- */

static void send_request(void)
{
    char *text = output.text;
    unsigned char *pkt = frame_pkt;
    netd_req *r = &input.request;
    int n = read_file(NETD_REQ_PATH, text, (int)sizeof output.text);
    int plen;

    if (n <= 0)
        return;
    if (!netd_req_parse_mut(text, n, r)) {
        dbg_bad++;
        write_file(NETD_REQ_PATH, "", 0);
        return;
    }
    write_file(NETD_REQ_PATH, "", 0);
    dbg_reqs++;
    if (r->kind == NETD_REQ_TCP) {
        if (txn.active) {
            write_reply(reply_path_local(r->tag), NETD_TCP_ERR_BUSY, 0, 0, 0);
            return;
        }
        txn_start(r);
        return;
    }
    if (r->kind == NETD_REQ_PING)
        plen = icmp_echo_request(&ip, r->dst, (unsigned short)r->id,
                                  (unsigned short)r->seq, 0, 0, pkt, sizeof frame_pkt);
    else
        plen = ip4_send_udp(&ip, r->dst, (unsigned short)r->sport,
                            (unsigned short)r->dport, r->payload, r->plen,
                            pkt, sizeof frame_pkt);
    if (plen > 0)
        send_ip_packet(PPP_PROTO_IP, pkt, plen);
}

/* ---- LCP/IPCP bring-up resends (ppp_core has no timers) ---- */

static unsigned long last_open_send;

static void open_step(void)
{
    unsigned char *frame = output.frame;
    int fl;
    if (ppp.up)
        return;
    if (tick_now() - last_open_send < PPPNETD_OPEN_RETRY)
        return;
    if (ppp.lcp_open)
        fl = ppp_ipcp_open(&ppp, frame, (int)sizeof output.frame);
    else
        fl = ppp_lcp_open(&ppp, frame, (int)sizeof output.frame);
    if (fl > 0)
        xport_write(frame, fl);
    last_open_send = tick_now();
}

#ifndef PPPNETD_HOST_SIM
#define SYS_NET_OP_INIT 0
static int net_serial_init(unsigned baud_ctl)
{
    unsigned char parm[6] = {0};
    unsigned r;
    parm[0] = SYS_NET_OP_INIT;
    parm[1] = (unsigned char)baud_ctl;
    /* A2-960: RTS high except while the kernel is reading the line (netd.c does the same) */
    parm[2] = 16;               /* the release threshold, exclusive-or 16: none */
    r = maux_syscall_a(28, parm);
    return (r & 0x100) ? -1 : (int)r;
}
#endif

#ifdef PPPNETD_HOST_SIM
static int sim_connect(void)
{
    const char *portstr = getenv("PPPNETD_SIM_PORT");
    struct sockaddr_in sa;
    int port = portstr ? atoi(portstr) : 19077;
    int one = 1;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_port = htons((uint16_t)port);
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    {
        int tries;
        for (tries = 0; tries < 25; tries++) {
            dev_fd = socket(AF_INET, SOCK_STREAM, 0);
            if (dev_fd < 0)
                return -1;
            setsockopt(dev_fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
            if (connect(dev_fd, (struct sockaddr *)&sa, sizeof(sa)) == 0)
                return 0;
            close(dev_fd);
            dev_fd = -1;
            {
                struct timespec ts;
                ts.tv_sec = 0;
                ts.tv_nsec = 200000000L;
                nanosleep(&ts, 0);
            }
        }
    }
    return -1;
}
#endif

int main(int argc, char **argv)
{
    if (cli_help(argc, argv, CLI_H_PLAIN)) {
        err_puts("usage: pppnetd [-b 9600|19200] [-d <dev>] [-n <rounds>] [-t]\n");
        return 0;
    }
    const char *dev = "/dev/ttya0";
    unsigned baud_ctl = 0x1E; /* 9600 8N1 */
    char *const text = output.text;
    int rounds = -1, round = 0, tap = 0, i, nread;
    tcp_cfg tcfg;
    ppp_cfg pcfg;

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-b") == 0 && i + 1 < argc) {
            if (strcmp(argv[++i], "9600") == 0)
                baud_ctl = 0x1E;
            else if (strcmp(argv[i], "19200") == 0)
                baud_ctl = 0x1F;
            else {
                err_puts("usage: pppnetd [-b 9600|19200] [-d <dev>] [-n <rounds>] [-t]\n");
                return 2;
            }
        } else if (strcmp(argv[i], "-d") == 0 && i + 1 < argc)
            dev = argv[++i];
        else if (strcmp(argv[i], "-n") == 0 && i + 1 < argc)
            rounds = atoi(argv[++i]);
        else if (strcmp(argv[i], "-t") == 0)
            tap = 1;
        else {
            err_puts("usage: pppnetd [-b 9600|19200] [-d <dev>] [-n <rounds>] [-t]\n");
            return 2;
        }
    }

#ifdef PPPNETD_HOST_SIM
    (void)baud_ctl;
    (void)dev;
#endif
    (void)state_dir_local(); /* resolve + cache the state directory */
    netd_conf_default(&conf);
    /* No netd.conf adoption in the slim build: addressing stays at
     * the compiled defaults (198.51.100.2/24 via IPCP assignment);
     * publish_conf still creates a default conf for clients. */
    publish_conf();
    netd_stat_zero(&nstat);
    ip4_init(&ip, conf.ip ? conf.ip : (ip4_addr)IP4_A2, conf.mask, conf.gw,
             (unsigned short)conf.mtu);
#ifndef PPPNETD_NO_VJHC
    vjhc_decomp_init(&decomp);
#endif
    ppp_rx_init(&prx);
    memset(&pcfg, 0, sizeof pcfg);
    pcfg.want_ip = conf.ip;
    pcfg.want_dns = conf.dns;
    pcfg.want_mru = 0;
    pcfg.want_accm = 0;
#ifdef PPPNETD_NO_VJHC
    pcfg.want_vjhc = 0;
#else
    pcfg.want_vjhc = 1;
#endif
    pcfg.is_server = 0;
    pcfg.assign_ip = 0;
    pcfg.assign_dns = 0;
#ifdef PPPNETD_NO_VJHC
    pcfg.assign_vjhc = 0;
#else
    pcfg.assign_vjhc = 1;
#endif
    pcfg.magic = 0xA2A27150u;
    ppp_init(&ppp, &pcfg);
    memset(&tcfg, 0, sizeof tcfg);
    tcfg.iss = 0xA7150000u;
    tcfg.rto_ticks = 60;        /* 1 s at 60 Hz ticks */
    tcfg.timewait_ticks = 120;  /* 2 s */
    tcp_init(&tcp, conf.ip ? conf.ip : (ip4_addr)IP4_A2, &tcfg, tcp_tx_cb, (void *)0);
    tap_lines = (unsigned long)tap;
    txn.conn_idx = -1;

#ifdef PPPNETD_HOST_SIM
    if (sim_connect() < 0) {
        err_puts("pppnetd(sim): cannot connect to a2slipd\n");
        return 1;
    }
#else
    if (strcmp(dev, "/dev/ttya0") == 0 && net_serial_init(baud_ctl) < 0) {
        err_puts("pppnetd: cannot initialize "); err_puts(dev); err_puts("\n");
        return 1;
    }
    dev_fd = open(dev, O_RDWR);
    if (dev_fd < 0) {
        err_puts("pppnetd: cannot open "); err_puts(dev); err_puts(": errno "); err_ul((unsigned long)errno); err_puts("\n");
        return 1;
    }
#endif
    {
        int fl = ppp_lcp_open(&ppp, output.frame, (int)sizeof(output.frame));
        if (fl > 0)
            xport_write(output.frame, fl);
    }
    last_open_send = tick_now();

    for (;;) {
        int ready = xport_poll();
        int n = 0, j, idle = 1, pass, gone = 0;
        /* A2-977: take everything there is before doing anything else, and follow a frame that
         * is still arriving. A round also reads the request file and runs the timers: at a
         * chunk a round the ring stayed full, the peer was held, and a transaction timed out
         * with its data already here. Bounded, so that a peer that never stops cannot starve
         * the timers (16 passes are under a second at 9600 baud). */
        for (pass = 0; ready && pass < 16; ++pass) {
            nread = xport_read(input.chunk, (int)sizeof input.chunk);
            if (nread < 0) {
                gone = rounds >= 0;
                /* socket EOF in sim: nothing more can arrive */
#ifdef PPPNETD_HOST_SIM
                gone = 1;
#endif
                break;
            }
            if (nread > 0) {
                idle = 0;
                n = nread;
                for (j = 0; j < nread; j++) {
                    if (ppp_rx_byte(&prx, input.chunk[j]) == 1)
                        handle_frame(prx.proto, ppp_rx_info(&prx),
                                     prx.plen);
                    else if (prx.crc_errors) {
                        nstat.crc_errors = prx.crc_errors;
                        nstat.oversize = prx.oversize;
#ifndef PPPNETD_NO_VJHC
                        vjhc_link_error(&decomp);
#endif
                        prx.crc_errors = 0;
                    }
                }
            }
            ready = xport_more();
        }
        if (gone)
            break;
        open_step();
        send_request();
        tcp_tick(&tcp, (uint32_t)tick_now());
        txn_step();
        n = fmt_stat_local(&nstat, text, PPP_TEXT_CAP);
        if (n > 0)
            stat_write(text, n);
        if (idle) {
            if (rounds >= 0 && ++round >= rounds)
                break;
        }
    }
    close(dev_fd);
    return 0;
}


