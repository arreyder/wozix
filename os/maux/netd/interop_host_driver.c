/* interop_host_driver.c -- HOST-only live C<->Go interop driver (A2-714).
 *
 * Links the real C cores (ppp_core, tcp_core, ipv4_core, slip_crc, vjhc) and
 * speaks their wire bytes over a TCP socket to a2slipd (SLIP mode or -ppp
 * mode), proving the Go peer and the C cores interoperate byte-for-byte.
 * Not linked into netd; host stdio/sockets are used freely.
 *
 *   interop_host_driver <port> <case>
 *   cases: slip-echo slip-http slip-rst slip-drop ppp-icmp-udp ppp-tcp-echo
 *
 * Exit 0 + "PASS <case>" on success, 1 + "FAIL <case>: ..." otherwise.
 * The socket transport is the same byte stream a serial device would
 * carry; a2slipd's serial pacing/copies are bypassed by ServePPP and by
 * the driver's identical-frame dedupe on the SLIP path (serveBridge
 * duplicates every reply frame copies=2 times for the 6551, and a
 * duplicated compressed frame would desync VJHC state).
 */
#define _POSIX_C_SOURCE 200809L
#include <arpa/inet.h>
#include <errno.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <netinet/tcp.h>
#include <time.h>
#include <unistd.h>
#include "tcp_core.h"
#include "ppp_core.h"
#include "ipv4_core.h"
#include "vjhc.h"
#include "slip_crc.h"

#define PKTMAX 600
#define DRV_PORT_ECHO 7
#define DRV_PORT_HTTP 80
#define CASE_TIMEOUT_MS 30000

static int sockfd = -1;
static const char *casename = "?";

static uint32_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)(ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
}

static void fail(const char *msg)
{
    fprintf(stderr, "FAIL %s: %s\n", casename, msg);
    exit(1);
}

static void write_all(const unsigned char *b, int len)
{
    int off = 0;
    while (off < len) {
        ssize_t n = send(sockfd, b + off, (size_t)(len - off), 0);
        if (n <= 0) {
            if (errno == EINTR)
                continue;
            fail("socket write failed");
        }
        off += (int)n;
    }
}

typedef struct {
    int mode_ppp;
    tcp_ctx tcp;
    ppp_ctx ppp;
    ip4_core ip4;
    vjhc_comp comp;
    vjhc_decomp decomp;
    slip_rx slip;
    ppp_rx prx;
    int conn_idx;
    unsigned char icmp_reply[128];
    int icmp_len;
    unsigned char dns_reply[576];
    int dns_len;
    unsigned char prev[PKTMAX + 16];
    int prev_len;
    int prev_valid;
    int drop_synack_armed;
    int dropped;
    uint32_t start_ms;
    /* ppp bring-up progress */
    int ppp_stage; /* 0 lcp, 1 ipcp, 2 up */
    uint32_t ppp_last_send;
} drv_t;

static drv_t D;
static int drv_trace(void);

/* ---- transport TX callbacks ---- */

static void slip_tx_cb(void *ctx, const unsigned char *pkt, int len)
{
    unsigned char body[PKTMAX];
    unsigned char frame[PKTMAX + 32];
    unsigned char typ = 0;
    int clen, flen;
    (void)ctx;
    clen = vjhc_compress(&D.comp, pkt, len, &typ, body, (int)sizeof(body));
    if (clen < 0)
        fail("vjhc compress send");
    if (drv_trace())
        fprintf(stderr, "tx typ=%02x len=%d->%d flags=%02x\n", typ, len, clen,
                len >= 34 ? pkt[33] : 0);
    flen = slip_encode(typ, body, clen, frame, (int)sizeof(frame));
    if (flen < 0)
        fail("slip encode send");
    write_all(frame, flen);
}

static void ppp_tx_cb(void *ctx, const unsigned char *pkt, int len)
{
    unsigned char frame[PKTMAX + 32];
    int n;
    (void)ctx;
    if (len >= 20 && pkt[9] == IP4_PROTO_TCP && D.ppp.vjhc_on) {
        unsigned char body[PKTMAX];
        unsigned char typ = 0;
        int clen = vjhc_compress(&D.comp, pkt, len, &typ, body, (int)sizeof(body));
        if (clen < 0)
            fail("vjhc compress send (ppp)");
        if (typ == VJHC_TYPE_COMPRESSED_TCP)
            n = ppp_send(&D.ppp, PPP_PROTO_VJHC_TCP, body, clen, frame, (int)sizeof(frame));
        else if (typ == VJHC_TYPE_UNCOMPRESSED_TCP)
            n = ppp_send(&D.ppp, PPP_PROTO_VJHC_UNC, body, clen, frame, (int)sizeof(frame));
        else
            n = ppp_send(&D.ppp, PPP_PROTO_IP, pkt, len, frame, (int)sizeof(frame));
    } else {
        n = ppp_send(&D.ppp, PPP_PROTO_IP, pkt, len, frame, (int)sizeof(frame));
    }
    if (n <= 0)
        fail("ppp_send failed");
    write_all(frame, n);
}

/* ---- RX dispatch ---- */

static int ip_proto_of(const unsigned char *pkt, int len)
{
    if (len < 20)
        return -1;
    return pkt[9];
}

static void capture_ip(const unsigned char *pkt, int len)
{
    int hl, proto;
    if (len < 20)
        return;
    hl = (pkt[0] & 0x0F) * 4;
    proto = pkt[9];
    if (hl < 20 || hl > len)
        return;
    if (proto == 1 && len - hl >= 8) {
        /* ICMP: keep the last echo reply seen. */
        if (pkt[hl] == 0 && len - hl <= (int)sizeof(D.icmp_reply)) {
            memcpy(D.icmp_reply, pkt + hl, (size_t)(len - hl));
            D.icmp_len = len - hl;
        }
    } else if (proto == 17 && len - hl >= 8) {
        int ulen = (pkt[hl + 4] << 8) | pkt[hl + 5];
        if (ulen >= 8 && hl + ulen <= len && ulen - 8 <= (int)sizeof(D.dns_reply)) {
            memcpy(D.dns_reply, pkt + hl + 8, (size_t)(ulen - 8));
            D.dns_len = ulen - 8;
        }
    }
}

static int drv_trace(void)
{
    static int v = -1;
    if (v < 0)
        v = getenv("DRV_TRACE") != NULL;
    return v;
}

static void slip_dispatch(unsigned char typ, const unsigned char *body, int len)
{
    unsigned char out[PKTMAX];
    int n;
    if (D.drop_synack_armed && D.dropped < 2 && typ == SLIP_T_IPV4 && len >= 34) {
        int hl = (body[0] & 0x0F) * 4;
        if (body[9] == IP4_PROTO_TCP && (body[hl + 13] & TCP_SYN)) {
            /* Drop every paced copy (serveBridge sends copies=2); the
             * frame is not recorded for dedupe. */
            D.dropped++;
            fprintf(stderr, "driver: simulated loss of SYN+ACK copy\n");
            return;
        }
    }
    if (D.prev_valid && len == D.prev_len && memcmp(D.prev, body, (size_t)len) == 0 &&
        typ != SLIP_T_CREDIT) {
        return; /* serveBridge copies=2 duplicate (see header note) */
    }
    if (len <= (int)sizeof(D.prev)) {
        memcpy(D.prev, body, (size_t)len);
        /* store typ in the comparison by keeping frames of one typ; the
         * dedupe above compares bodies only within the same case flow */
        D.prev_len = len;
        D.prev_valid = 1;
    }
    if (drv_trace()) {
        int hl = len >= 20 ? (body[0] & 0x0F) * 4 : 0;
        fprintf(stderr, "rx typ=%02x len=%d proto=%d flags=%02x state=%d\n", typ, len,
                len >= 20 ? body[9] : -1,
                (len >= 20 && body[9] == 6 && hl + 14 <= len) ? body[hl + 13] : 0,
                tcp_state_of(&D.tcp, D.conn_idx));
    }
    switch (typ) {
    case SLIP_T_IPV4:
        capture_ip(body, len);
        tcp_input(&D.tcp, body, len);
        break;
    case SLIP_T_UNCOMPRESSED_TCP:
    case SLIP_T_COMPRESSED_TCP:
        n = vjhc_decompress(&D.decomp, typ, body, len, out, (int)sizeof(out));
        if (n >= 0)
            tcp_input(&D.tcp, out, n);
        else
            vjhc_link_error(&D.decomp);
        break;
    default:
        break;
    }
}

static void ppp_dispatch(unsigned proto, const unsigned char *info, int len)
{
    if (drv_trace())
        fprintf(stderr, "rxppp proto=%04x len=%d\n", proto, len);
    unsigned char out[PKTMAX + 32];
    unsigned char pkt[PKTMAX];
    int n;
    if (proto == PPP_PROTO_LCP || proto == PPP_PROTO_IPCP) {
        n = ppp_input(&D.ppp, proto, info, len, out, (int)sizeof(out));
        if (n > 0)
            write_all(out, n);
        return;
    }
    if (proto == PPP_PROTO_IP) {
        capture_ip(info, len);
        if (ip_proto_of(info, len) == IP4_PROTO_TCP)
            tcp_input(&D.tcp, info, len);
        return;
    }
    if (proto == PPP_PROTO_VJHC_TCP || proto == PPP_PROTO_VJHC_UNC) {
        unsigned char typ = (proto == PPP_PROTO_VJHC_TCP) ? VJHC_TYPE_COMPRESSED_TCP
                                                           : VJHC_TYPE_UNCOMPRESSED_TCP;
        n = vjhc_decompress(&D.decomp, typ, info, len, pkt, (int)sizeof(pkt));
        if (n >= 0)
            tcp_input(&D.tcp, pkt, n);
        else
            vjhc_link_error(&D.decomp);
        return;
    }
}

/* One poll+tick step. Returns -1 on socket error/EOF. */
static int pump_once(int timeout_ms)
{
    struct pollfd pfd;
    unsigned char buf[1024];
    ssize_t n;
    int i, pr;
    pfd.fd = sockfd;
    pfd.events = POLLIN;
    pr = poll(&pfd, 1, timeout_ms);
    if (pr < 0 && errno != EINTR)
        return -1;
    if (pr > 0 && (pfd.revents & POLLIN)) {
        n = recv(sockfd, buf, sizeof(buf), 0);
        if (n <= 0)
            return -1;
        for (i = 0; i < n; i++) {
            if (D.mode_ppp) {
                if (ppp_rx_byte(&D.prx, buf[i]) == 1)
                    ppp_dispatch(D.prx.proto, ppp_rx_info(&D.prx), D.prx.plen);
            } else {
                unsigned char typ;
                int r = slip_rx_byte(&D.slip, buf[i]);
                if (r == 1) {
                    typ = D.slip.type;
                    slip_dispatch(typ, slip_rx_payload(&D.slip),
                                  slip_rx_payload_len(&D.slip));
                } else if (r < 0) {
                    vjhc_link_error(&D.decomp);
                }
            }
        }
    }
    tcp_tick(&D.tcp, now_ms());
    /* PPP bring-up retransmits are app-driven (ppp_core has no timers). */
    if (D.mode_ppp && !D.ppp.up && now_ms() - D.ppp_last_send > 2000) {
        unsigned char frame[PKTMAX];
        int fl;
        if (D.ppp_stage == 0) {
            fl = ppp_lcp_open(&D.ppp, frame, (int)sizeof(frame));
            if (fl > 0)
                write_all(frame, fl);
        } else if (D.ppp_stage == 1) {
            fl = ppp_ipcp_open(&D.ppp, frame, (int)sizeof(frame));
            if (fl > 0)
                write_all(frame, fl);
        }
        D.ppp_last_send = now_ms();
    }
    if (now_ms() - D.start_ms > CASE_TIMEOUT_MS)
        return 1;
    return 0;
}

/* Run progress() until it returns 1 (pass) or timeout/socket error. */
typedef int (*progress_fn)(void);

static void run(progress_fn progress, const char *timeout_msg)
{
    for (;;) {
        int r = pump_once(50);
        if (r < 0)
            fail("socket closed by peer");
        if (progress() > 0)
            return;
        if (r > 0)
            fail(timeout_msg);
    }
}

/* ---- echo case (SLIP and PPP variants share this progress) ---- */

typedef struct {
    unsigned char pat[600];
    unsigned char got[600];
    int want, sent, recvd, phase, verified, saw_established;
} echo_state;

static echo_state E;
static int echo_require_drop;

static int echo_progress(void)
{
    int st = tcp_state_of(&D.tcp, D.conn_idx);
    int n;
    if (st == TCP_ESTABLISHED)
        E.saw_established = 1;
    if (E.phase == 0) {
        if (st != TCP_ESTABLISHED)
            return 0;
        E.phase = 1;
    }
    if (E.phase == 1) {
        while (E.sent < E.want) {
            n = tcp_send(&D.tcp, D.conn_idx, E.pat + E.sent, E.want - E.sent);
            if (n <= 0)
                break;
            E.sent += n;
        }
        n = tcp_recv(&D.tcp, D.conn_idx, E.got + E.recvd, E.want - E.recvd);
        if (n > 0)
            E.recvd += n;
        if (E.recvd == E.want) {
            if (memcmp(E.got, E.pat, (size_t)E.want) != 0)
                fail("echo payload mismatch");
            E.verified = 1;
            tcp_close(&D.tcp, D.conn_idx);
            E.phase = 2;
        }
        return 0;
    }
    /* phase 2: graceful close must reach CLOSED (through TIME_WAIT) */
    if (st == TCP_CLOSED) {
        if (echo_require_drop && (D.dropped < 1 || D.tcp.retransmits == 0))
            fail("drop case completed without loss+retransmit");
        return 1;
    }
    return 0;
}

static int rst_progress(void)
{
    static int saw_established;
    int st = tcp_state_of(&D.tcp, D.conn_idx);
    if (st == TCP_ESTABLISHED)
        saw_established = 1;
    if (saw_established)
        fail("closed port accepted a connection");
    /* CLOSED within the case window can only come from the RST: the abort
     * path needs ~77 s of SYN retries at this RTO (budget is 30 s). */
    if (st == TCP_CLOSED)
        return 1;
    return 0;
}

typedef struct {
    unsigned char buf[2048];
    int len, sent_req, phase;
} http_state;

static http_state H;

static int http_progress(void)
{
    static const char req[] = "GET / HTTP/1.0\r\n\r\n";
    int st = tcp_state_of(&D.tcp, D.conn_idx);
    int n;
    if (st == TCP_ESTABLISHED && !H.sent_req) {
        tcp_send(&D.tcp, D.conn_idx, (const unsigned char *)req, (int)sizeof(req) - 1);
        H.sent_req = 1;
    }
    n = tcp_recv(&D.tcp, D.conn_idx, H.buf + H.len, (int)sizeof(H.buf) - H.len);
    if (n > 0)
        H.len += n;
    if (H.phase == 0) {
        int i, clen = -1, hdr_end = -1;
        for (i = 0; i + 3 < H.len; i++) {
            if (memcmp(H.buf + i, "\r\n\r\n", 4) == 0) {
                hdr_end = i + 4;
                break;
            }
        }
        if (hdr_end < 0)
            return 0;
        for (i = 0; i + 15 < hdr_end; i++) {
            if (memcmp(H.buf + i, "Content-Length:", 15) == 0) {
                clen = atoi((const char *)H.buf + i + 15);
                break;
            }
        }
        if (clen < 0 || memcmp(H.buf, "HTTP/1.0 200", 12) != 0)
            fail("bad HTTP response head");
        if (H.len - hdr_end < clen)
            return 0;
        tcp_close(&D.tcp, D.conn_idx);
        H.phase = 1;
        return 0;
    }
    if (tcp_state_of(&D.tcp, D.conn_idx) == TCP_CLOSED)
        return 1;
    return 0;
}

/* ---- PPP bring-up + ICMP/UDP case ---- */

static int ppp_bringup_progress(void)
{
    if (D.ppp_stage == 0 && D.ppp.lcp_open) {
        unsigned char frame[PKTMAX];
        int fl = ppp_ipcp_open(&D.ppp, frame, (int)sizeof(frame));
        if (fl > 0)
            write_all(frame, fl);
        D.ppp_last_send = now_ms();
        D.ppp_stage = 1;
    }
    return D.ppp.up ? 1 : 0;
}

typedef struct {
    int phase;
    unsigned long echo_before;
} ppp_case_state;

static ppp_case_state PC;

static void build_icmp_echo(void)
{
    unsigned char pkt[PKTMAX];
    unsigned char frame[PKTMAX];
    unsigned char icmp[32];
    int n, fl;
    memset(icmp, 0, sizeof(icmp));
    icmp[0] = 8; /* echo request */
    icmp[4] = 0x12;
    icmp[5] = 0x34;
    icmp[6] = 0;
    icmp[7] = 1;
    memcpy(icmp + 8, "interop-ping", 12);
    {
        uint16_t c = ip_checksum(icmp, 20);
        icmp[2] = (unsigned char)(c >> 8);
        icmp[3] = (unsigned char)c;
    }
    n = ip4_build(&D.ip4, D.ppp.local_ip, IP4_PEER, 1, 20, 0, 64, pkt, (int)sizeof(pkt));
    if (n < 0)
        fail("ip4_build icmp");
    memcpy(pkt + n, icmp, 20);
    fl = ppp_send(&D.ppp, PPP_PROTO_IP, pkt, n + 20, frame, (int)sizeof(frame));
    if (drv_trace())
        fprintf(stderr, "tx icmp fl=%d\n", fl);
    if (fl <= 0)
        fail("ppp_send icmp");
    write_all(frame, fl);
}

static void build_dns_query(void)
{
    unsigned char pkt[PKTMAX];
    unsigned char frame[PKTMAX];
    unsigned char udp[64];
    int n, fl;
    memset(udp, 0, sizeof(udp));
    udp[0] = 0x14;
    udp[1] = 0xE6; /* sport 5350 */
    udp[2] = 0;
    udp[3] = 53; /* dport */
    udp[8] = 0xBE;
    udp[9] = 0xEF; /* tid */
    udp[10] = 0x01;
    udp[11] = 0x00; /* rd=1 */
    udp[13] = 1;    /* qdcount=1 */
    {
        /* explicit copy: fortify memcpy_chk false-positives on udp+12 here */
        /* "localhost": resolves from /etc/hosts even with no network,
         * unlike a name that needs a live resolver round-trip. */
        static const unsigned char qname[11] = {
            9, 'l', 'o', 'c', 'a', 'l', 'h', 'o', 's', 't', 0
        };
        int qi;
        for (qi = 0; qi < 11; qi++)
            udp[20 + qi] = qname[qi]; /* DNS header is 12 B after UDP hdr */
    }
    udp[31] = 0;
    udp[32] = 1; /* qtype A */
    udp[33] = 0;
    udp[34] = 1; /* qclass IN */
    udp[4] = 0;
    udp[5] = 8 + 27; /* udp length (checksum 0: accepted) */
    n = ip4_build(&D.ip4, D.ppp.local_ip, IP4_PEER, 17, 8 + 27, 0, 64, pkt, (int)sizeof(pkt));
    if (n < 0)
        fail("ip4_build dns");
    memcpy(pkt + n, udp, 8 + 27);
    fl = ppp_send(&D.ppp, PPP_PROTO_IP, pkt, n + 8 + 27, frame, (int)sizeof(frame));
    if (drv_trace())
        fprintf(stderr, "tx dns fl=%d icmp_len=%d\n", fl, D.icmp_len);
    if (fl <= 0)
        fail("ppp_send dns");
    write_all(frame, fl);
}

static int ppp_icmp_udp_progress(void)
{
    unsigned char frame[PKTMAX];
    int fl;
    if (PC.phase == 0) {
        if (!ppp_bringup_progress())
            return 0;
        ip4_init(&D.ip4, D.ppp.local_ip, 0xFFFFFF00u, IP4_PEER, 576);
        PC.phase = 1;
        return 0;
    }
    if (PC.phase == 1) {
        build_icmp_echo();
        PC.phase = 2;
        return 0;
    }
    if (PC.phase == 2) {
        if (D.icmp_len >= 20 && D.icmp_reply[0] == 0 &&
            D.icmp_reply[4] == 0x12 && D.icmp_reply[5] == 0x34 &&
            memcmp(D.icmp_reply + 8, "interop-ping", 12) == 0) {
            build_dns_query();
            PC.phase = 3;
        }
        return 0;
    }
    if (PC.phase == 3) {
        if (D.dns_len >= 12 && D.dns_reply[0] == 0xBE && D.dns_reply[1] == 0xEF) {
            PC.echo_before = D.ppp.lcp.echorep;
            fl = ppp_lcp_echo(&D.ppp, (const unsigned char *)"hi", 2,
                              frame, (int)sizeof(frame));
            if (fl <= 0)
                fail("ppp_lcp_echo");
            write_all(frame, fl);
            PC.phase = 4;
        }
        return 0;
    }
    if (PC.phase == 4) {
        if (D.ppp.lcp.echorep > PC.echo_before) {
            fl = ppp_lcp_terminate(&D.ppp, frame, (int)sizeof(frame));
            if (fl <= 0)
                fail("ppp_lcp_terminate");
            write_all(frame, fl);
            PC.phase = 5;
        }
        return 0;
    }
    /* phase 5: peer TermAck -> our LCP state STOPPED */
    if (D.ppp.lcp.state == PPP_ST_STOPPED)
        return 1;
    return 0;
}

static int ppp_tcp_echo_progress(void)
{
    if (D.conn_idx < 0) {
        if (!ppp_bringup_progress())
            return 0;
        D.conn_idx = tcp_connect(&D.tcp, IP4_PEER, DRV_PORT_ECHO, 4007);
        if (D.conn_idx < 0)
            fail("ppp tcp_connect");
    }
    return echo_progress();
}

/* ---- setup + main ---- */

static void connect_sock(const char *portstr)
{
    struct sockaddr_in sa;
    int one = 1;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_port = htons((uint16_t)atoi(portstr));
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    sockfd = socket(AF_INET, SOCK_STREAM, 0);
    if (sockfd < 0)
        fail("socket");
    setsockopt(sockfd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    if (connect(sockfd, (struct sockaddr *)&sa, sizeof(sa)) < 0)
        fail("connect to a2slipd failed");
}

static void setup_slip(void)
{
    tcp_cfg cfg;
    memset(&D, 0, sizeof(D));
    D.mode_ppp = 0;
    D.conn_idx = -1;
    cfg.iss = 0xA7140000u;
    /* The SLIP serve path paces replies at 2.5 ms/byte with copies=2, so a
     * 296 B frame's RTT exceeds 1.5 s; an RTO below that only floods
     * retransmits. PPP mode (unpaced) keeps the 100 ms RTO. */
    cfg.rto_ticks = 2500;
    cfg.timewait_ticks = 200;
    tcp_init(&D.tcp, IP4_A2, &cfg, slip_tx_cb, (void *)0);
    slip_rx_init(&D.slip);
    vjhc_comp_init(&D.comp);
    vjhc_decomp_init(&D.decomp);
    D.start_ms = now_ms();
}

static void setup_ppp(void)
{
    tcp_cfg tcfg;
    ppp_cfg cfg;
    unsigned char frame[PKTMAX];
    int fl;
    memset(&D, 0, sizeof(D));
    D.mode_ppp = 1;
    D.conn_idx = -1;
    memset(&cfg, 0, sizeof(cfg));
    cfg.want_ip = IP4_A2;
    cfg.want_dns = 0;
    cfg.want_mru = 0;
    cfg.want_accm = 0;
    cfg.want_vjhc = 1;
    cfg.is_server = 0;
    cfg.assign_ip = 0;
    cfg.assign_dns = 0;
    cfg.assign_vjhc = 1;
    cfg.magic = 0xA2A21414u;
    ppp_init(&D.ppp, &cfg);
    tcfg.iss = 0xA7140000u;
    tcfg.rto_ticks = 100;
    tcfg.timewait_ticks = 200;
    tcp_init(&D.tcp, IP4_A2, &tcfg, ppp_tx_cb, (void *)0);
    ppp_rx_init(&D.prx);
    vjhc_comp_init(&D.comp);
    vjhc_decomp_init(&D.decomp);
    D.start_ms = now_ms();
    D.ppp_last_send = now_ms();
    fl = ppp_lcp_open(&D.ppp, frame, (int)sizeof(frame));
    if (fl <= 0)
        fail("ppp_lcp_open");
    write_all(frame, fl);
}

static void echo_setup(int want, uint16_t local_port)
{
    int i;
    for (i = 0; i < want; i++)
        E.pat[i] = (unsigned char)((i * 37 + 11) & 0xFF);
    E.want = want;
    E.sent = 0;
    E.recvd = 0;
    E.phase = 0;
    D.conn_idx = tcp_connect(&D.tcp, IP4_PEER, DRV_PORT_ECHO, local_port);
    if (D.conn_idx < 0)
        fail("tcp_connect echo");
}

int main(int argc, char **argv)
{
    if (argc != 3) {
        fprintf(stderr, "usage: %s <port> <case>\n", argv[0]);
        return 2;
    }
    casename = argv[2];
    connect_sock(argv[1]);

    if (strcmp(casename, "slip-echo") == 0) {
        setup_slip();
        echo_require_drop = 0;
        echo_setup(600, 4000);
        run(echo_progress, "slip-echo timed out");
    } else if (strcmp(casename, "slip-drop") == 0) {
        setup_slip();
        echo_require_drop = 1;
        D.drop_synack_armed = 1;
        echo_setup(300, 4003);
        run(echo_progress, "slip-drop timed out");
    } else if (strcmp(casename, "slip-http") == 0) {
        setup_slip();
        D.conn_idx = tcp_connect(&D.tcp, IP4_PEER, DRV_PORT_HTTP, 4001);
        if (D.conn_idx < 0)
            fail("tcp_connect http");
        run(http_progress, "slip-http timed out");
    } else if (strcmp(casename, "slip-rst") == 0) {
        setup_slip();
        D.conn_idx = tcp_connect(&D.tcp, IP4_PEER, 9999, 4002);
        if (D.conn_idx < 0)
            fail("tcp_connect rst");
        run(rst_progress, "slip-rst timed out");
    } else if (strcmp(casename, "ppp-icmp-udp") == 0) {
        setup_ppp();
        run(ppp_icmp_udp_progress, "ppp-icmp-udp timed out");
    } else if (strcmp(casename, "ppp-tcp-echo") == 0) {
        setup_ppp();
        echo_require_drop = 0;
        for (int i = 0; i < 600; i++)
            E.pat[i] = (unsigned char)((i * 37 + 11) & 0xFF);
        E.want = 600;
        run(ppp_tcp_echo_progress, "ppp-tcp-echo timed out");
    } else {
        fprintf(stderr, "unknown case %s\n", casename);
        return 2;
    }
    printf("PASS %s\n", casename);
    fflush(stdout);
    return 0;
}


