/* cogsbench -- bounded A2CoGS FIFO + network throughput benchmark (A2-1362).
 *
 * The card has no userland driver entry (cogs-abi.md: "No userland syscall
 * exposes the entry"), so this tool talks to the slot registers directly,
 * exactly as /bin/cogsctl does: the same absolute single-bus-cycle access
 * pattern (scripts/check-cogs-io.py audits it) and the same frame protocol
 * from the CoGS Technical Reference (docs/hardware/a2cogs/techref.md).
 *
 * Every subcommand is non-interactive and prints machine-parseable
 * KEY=VALUE lines so a host peer (scripts/bench-cogs-throughput.py) can log
 * a run.  The pure logic (framing, math, CLI) lives in cogsbench_core.h and
 * is exercised on the host by apps/maux/cogsbench_host_test.c.
 *
 *   cogsbench [--slot 1..7] ping [-n N]
 *   cogsbench [--slot 1..7] fifo [-n N] [-b BYTES]
 *   cogsbench [--slot 1..7] tcpping <host> <port> [-n N]
 *   cogsbench [--slot 1..7] stream <host> <port> [-b BYTES] [-r]
 *   cogsbench [--slot 1..7] all <host> <port>
 */

#include "cli_help.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <kstat.h>              /* struct maux_tickinfo, maux_tick */
#include "cogsbench_core.h"

/* ---- slot registers (identical shape to cogsctl.c) --------------------- */

static unsigned char slot;

#define R(h) case 0x##h: __asm__ volatile("php\n\tlda $C0" #h "\n\tplp" : "=a"(v) :: "memory"); break;
#define W(h) case 0x##h: __asm__ volatile("sta $C0" #h :: "a"(v) : "memory"); break;
#define SLOTR(x) R(x##0) R(x##1) R(x##2) R(x##3) R(x##4) R(x##5) R(x##6) R(x##A)
#define SLOTW(x) W(x##0) W(x##4)

enum { DATA = 0, STATUS = 1, RXLO = 2, RXHI = 3, CONTROL = 4, ID = 5, VERSION = 6, SYNC = 10 };

static __attribute__((noinline)) unsigned char rd(unsigned char reg) {
    unsigned char v = 0;
    switch ((unsigned char)(0x80 + (slot << 4) + reg)) {
    SLOTR(9) SLOTR(A) SLOTR(B) SLOTR(C) SLOTR(D) SLOTR(E) SLOTR(F)
    }
    return v;
}
static __attribute__((noinline)) void wr(unsigned char reg, unsigned char v) {
    switch ((unsigned char)(0x80 + (slot << 4) + reg)) {
    SLOTW(9) SLOTW(A) SLOTW(B) SLOTW(C) SLOTW(D) SLOTW(E) SLOTW(F)
    }
}

static unsigned char irq_off(void) {
    unsigned char flags;
    __asm__ volatile("php\n\tpla\n\tsei" : "=a"(flags) :: "cc", "memory");
    return flags;
}
static void irq_restore(unsigned char flags) {
    __asm__ volatile("pha\n\tplp" :: "a"(flags) : "cc", "memory");
}

/* The Technical Reference presence test: reads only, never DATA. */
static int present(void) {
    unsigned char i, v = 0;
    for (i = 0; i < 4; i++) {
        unsigned char now;
        if (rd(ID) != 0xA2) return 0;
        now = rd(VERSION);
        if (i == 0) v = now;
        if (now != v || v == 0 || v == 0xFF || v == 0xA2 || rd(STATUS) == 0xFF) return 0;
    }
    return 1;
}

/* CONTROL bit 3 then bit 2, then wait for SYNC to move (techref Chapter 3).
 * Call with interrupts masked; the FIFOs may not be at a frame boundary. */
static int flush_card(void) {
    unsigned char was = rd(SYNC);
    unsigned n = 0;
    wr(CONTROL, 0x08);
    wr(CONTROL, 0x04);
    if (rd(VERSION) < 4) return 1;
    while (--n)
        if (rd(SYNC) != was) return 1;
    return 0;
}

static unsigned char detected_slot(void) {
    static const char tag[] = "Driver cogs: CoGS slot ";
    unsigned char buf[96];
    unsigned matched = 0, i;
    int fd = open("/var/log/dmesg", O_RDONLY), n;
    if (fd < 0) return 0;
    while ((n = read(fd, buf, sizeof buf)) > 0) {
        for (i = 0; i < (unsigned)n; i++) {
            unsigned char c = buf[i] & 127;
            if (matched == sizeof tag - 1) {
                close(fd);
                return c >= '1' && c <= '7' ? c - '0' : 0;
            }
            matched = c == (unsigned char)tag[matched] ? matched + 1 : c == (unsigned char)tag[0];
        }
    }
    close(fd);
    return 0;
}

/* ---- time and transfer ------------------------------------------------- */

/* Fast commands (PING, RANDOM, HASH) answer before the dispatcher returns;
 * the network commands may take seconds.  Both are bounded, never infinite. */
#define CB_WAIT_FAST 120UL      /* ~2 s */
#define CB_WAIT_NET  1800UL     /* ~30 s */

#define RXMAX 4096
static unsigned char rxbuf[RXMAX];
static unsigned rxlen;
static unsigned char rxop;
static unsigned char card_code;
static unsigned char g_clean;
static unsigned long g_deadline;    /* absolute 60 Hz tick; 0 = no deadline */

enum { XOK = 0, XTIMEOUT, XNOROOM, XREFUSED, XNOSYNC, XTICK };

static unsigned long now_ticks(void) {
    struct maux_tickinfo t;
    if (maux_tick(&t) != 0)
        return 0;
    return t.ticks;
}

/* Wait for a STATUS mask, bounded by g_deadline. Returns 1 ready, 0 timeout. */
static int wait_mask(unsigned char mask) {
    unsigned long n = 0;
    for (;;) {
        if (rd(STATUS) & mask)
            return 1;
        if (g_deadline && (++n & 0x3FUL) == 0) {
            unsigned long now = now_ticks();
            if (now == 0 || now >= g_deadline)
                return 0;
        }
    }
}

/* Read one whole frame into rxbuf (overlong frames are consumed). */
static int read_frame(void) {
    unsigned char h[3];
    unsigned i;
    for (i = 0; i < 3; i++) {
        if (!wait_mask(0x80)) return -1;
        h[i] = rd(DATA);
    }
    cb_frame_parse(h, &rxop, &rxlen);
    for (i = 0; i < rxlen; i++) {
        unsigned char b;
        if (!wait_mask(0x80)) return -1;
        b = rd(DATA);
        if (i < RXMAX) rxbuf[i] = b;
    }
    return 0;
}

static int write_frame(unsigned char op, const unsigned char *p, unsigned n) {
    unsigned i;
    if (!wait_mask(0x40)) return -1;
    wr(DATA, op);
    wr(DATA, (unsigned char)n);
    wr(DATA, (unsigned char)(n >> 8));
    for (i = 0; i < n; i++) wr(DATA, p[i]);
    return 0;
}

/* Send one command and wait for `want` (0 => op|$80), skipping events.
 * Interrupts are masked only for the flush/drain/write; the (possibly
 * long) reply wait runs with them enabled because no interrupt handler
 * touches the card (cogs-abi.md). */
static int cogs_xfer(unsigned char op, const unsigned char *p, unsigned n,
                     unsigned char want, unsigned long wait_ticks)
{
    unsigned char flags;
    unsigned skipped = 0;
    int result = XTIMEOUT;

    if (now_ticks() == 0)
        return XTICK;
    g_deadline = wait_ticks ? now_ticks() + wait_ticks : 0;

    flags = irq_off();
    if (!g_clean) {
        if (!flush_card()) { irq_restore(flags); g_deadline = 0; return XNOSYNC; }
        g_clean = 1;
    }
    while ((rd(STATUS) & 0x80) && skipped < 64) {
        if (read_frame()) { irq_restore(flags); g_deadline = 0; return XTIMEOUT; }
        skipped++;
    }
    if (write_frame(op, p, n)) { irq_restore(flags); g_deadline = 0; return XNOROOM; }
    irq_restore(flags);

    if (!want)
        want = (unsigned char)(op | 0x80);
    for (;;) {
        if (read_frame()) { result = XTIMEOUT; break; }
        if (rxop == want) { result = XOK; break; }
        if (rxop == CB_EV_ERROR && rxlen >= 2 && rxbuf[0] == 0xFF) {
            card_code = rxbuf[1];
            result = XREFUSED;
            break;
        }
        if (++skipped > 600) { result = XTIMEOUT; break; }
    }
    g_deadline = 0;
    return result;
}

static const char *xerr(int r) {
    switch (r) {
    case XTIMEOUT: return "timeout";
    case XNOROOM:  return "no-tx-room";
    case XREFUSED: return "refused";
    case XNOSYNC:  return "no-sync";
    case XTICK:    return "no-tick";
    default:       return "error";
    }
}

/* ---- commands ---------------------------------------------------------- */

static int cmd_ping(const struct cb_args *a) {
    struct cb_stats st;
    unsigned long i, fail = 0;
    cb_stats_init(&st);
    for (i = 0; i < a->count; i++) {
        unsigned long t0 = now_ticks(), t1, ms;
        int r = cogs_xfer(CB_OP_PING, 0, 0, 0, CB_WAIT_FAST);
        t1 = now_ticks();
        if (r == XOK && rxlen >= 4) {
            ms = cb_ticks_to_ms(t1 - t0);
            cb_stats_add(&st, ms);
            printf("PING seq=%lu rtt_ms=%lu fw=%u.%u proto=%u caps=%02x\n",
                   i + 1, ms, rxbuf[0], rxbuf[1], rxbuf[2], rxbuf[3]);
        } else {
            fail++;
            printf("PING seq=%lu fail=%s card=%u\n", i + 1, xerr(r), (unsigned)card_code);
        }
    }
    printf("PING_OK=%lu PING_FAIL=%lu PING_MIN_MS=%lu PING_AVG_MS=%lu PING_MAX_MS=%lu\n",
           st.n, fail, st.min, cb_stats_avg(&st), st.max);
    return fail ? 1 : 0;
}

static int cmd_fifo(const struct cb_args *a) {
    static unsigned char payload[CB_MAX_PAYLOAD];
    unsigned long i, tx, rx, t0, t1, ticks;
    unsigned count, hlen, rc = 0;

    /* RANDOM ($31): count bytes from the hardware TRNG, 1..255 a call. */
    count = (unsigned)(a->bytes > 255 ? 255 : a->bytes);
    payload[0] = (unsigned char)count;
    tx = rx = 0;
    t0 = now_ticks();
    for (i = 0; i < a->count; i++) {
        int r = cogs_xfer(CB_OP_RANDOM, payload, 1, 0, CB_WAIT_FAST);
        if (r != XOK || rxlen < count) { printf("FIFO_RANDOM_FAIL=%s card=%u\n", xerr(r), (unsigned)card_code); rc = 1; break; }
        tx += CB_FRAME_HDR + 1;
        rx += CB_FRAME_HDR + count;
    }
    t1 = now_ticks();
    ticks = t1 - t0;
    printf("FIFO_RANDOM_BYTES=%lu FIFO_RANDOM_TX=%lu FIFO_RANDOM_RX=%lu "
           "FIFO_RANDOM_TICKS=%lu FIFO_RANDOM_MS=%lu FIFO_RANDOM_KBPS=%lu\n",
           tx + rx, tx, rx, ticks, cb_ticks_to_ms(ticks), cb_kbps(tx + rx, ticks));

    /* HASH ($30, SHA-256): algo 0, data_len, data.  A frame carries at most
     * 2048 payload bytes, so 2045 data bytes.  The reply is a 32-byte digest. */
    hlen = (unsigned)(a->bytes > CB_MAX_PAYLOAD - 3 ? CB_MAX_PAYLOAD - 3 : a->bytes);
    payload[0] = 0;
    payload[1] = (unsigned char)(hlen & 0xFF);
    payload[2] = (unsigned char)(hlen >> 8);
    for (i = 0; i < hlen; i++)
        payload[3 + i] = (unsigned char)(i & 0xFF);
    tx = rx = 0;
    t0 = now_ticks();
    for (i = 0; i < a->count; i++) {
        int r = cogs_xfer(CB_OP_HASH, payload, 3 + hlen, 0, CB_WAIT_FAST);
        if (r != XOK || rxlen < 32) { printf("FIFO_HASH_FAIL=%s card=%u\n", xerr(r), (unsigned)card_code); rc = 1; break; }
        tx += CB_FRAME_HDR + 3 + hlen;
        rx += CB_FRAME_HDR + 32;
    }
    t1 = now_ticks();
    ticks = t1 - t0;
    printf("FIFO_HASH_BYTES=%lu FIFO_HASH_TX=%lu FIFO_HASH_RX=%lu "
           "FIFO_HASH_TICKS=%lu FIFO_HASH_MS=%lu FIFO_HASH_KBPS=%lu\n",
           tx + rx, tx, rx, ticks, cb_ticks_to_ms(ticks), cb_kbps(tx + rx, ticks));
    return (int)rc;
}

static int cmd_tcpping(const struct cb_args *a) {
    static unsigned char payload[300];
    unsigned hlen = (unsigned)strlen(a->host);
    unsigned long i, fail = 0;
    struct cb_stats st;
    if (hlen < 1 || hlen > 255) { fputs("cogsbench: host name too long\n", stderr); return 2; }
    payload[0] = (unsigned char)(a->port & 0xFF);
    payload[1] = (unsigned char)(a->port >> 8);
    memcpy(payload + 2, a->host, hlen);
    cb_stats_init(&st);
    for (i = 0; i < a->count; i++) {
        struct cb_tcpping t;
        int r = cogs_xfer(CB_OP_TCP_PING, payload, 2 + hlen, 0, CB_WAIT_NET);
        if (r == XOK && cb_tcpping_decode(rxbuf, rxlen, &t) && t.result == 0) {
            cb_stats_add(&st, t.rtt_ms);
            printf("TCPPING seq=%lu rtt_ms=%u addr=%u.%u.%u.%u\n",
                   i + 1, t.rtt_ms, t.ip[0], t.ip[1], t.ip[2], t.ip[3]);
        } else {
            unsigned res = (r == XOK && rxlen >= 1) ? rxbuf[0] : 0xFF;
            fail++;
            printf("TCPPING seq=%lu fail=%s result=%u card=%u\n",
                   i + 1, xerr(r), res, (unsigned)card_code);
        }
    }
    printf("TCPPING_OK=%lu TCPPING_FAIL=%lu TCPPING_MIN_MS=%lu "
           "TCPPING_AVG_MS=%lu TCPPING_MAX_MS=%lu\n",
           st.n, fail, st.min, cb_stats_avg(&st), st.max);
    return fail ? 1 : 0;
}

#define STREAM_SOCK 0
#define HTTP_SOCK   1

static int stream_connect(unsigned char sock, const char *host, unsigned port) {
    static unsigned char p[280];
    unsigned hlen = (unsigned)strlen(host);
    int r;
    if (hlen < 1 || hlen > 255) return -1;
    p[0] = sock;
    p[1] = 0;                       /* plain TCP, no TLS */
    p[2] = (unsigned char)(port & 0xFF);
    p[3] = (unsigned char)(port >> 8);
    p[4] = (unsigned char)hlen;
    memcpy(p + 5, host, hlen);
    r = cogs_xfer(CB_OP_CONNECT, p, 5 + hlen, CB_EV_CONNECTED, CB_WAIT_NET);
    if (r != XOK)
        return r;
    if (rxlen < 2 || rxbuf[1] != 0)
        return XREFUSED;
    return 0;
}

static void stream_close(unsigned char sock) {
    unsigned char p = sock;
    cogs_xfer(CB_OP_CLOSE, &p, 1, CB_EV_CLOSED, CB_WAIT_NET);
}

static int stream_tx(unsigned char sock, unsigned long total) {
    static unsigned char p[1 + 2047];
    unsigned long sent = 0, t0, t1, ticks;
    p[0] = sock;
    t0 = now_ticks();
    while (sent < total) {
        unsigned chunk = (unsigned)(total - sent);
        int r;
        if (chunk > 2047) chunk = 2047;
        memset(p + 1, (int)(sent & 0xFF), chunk);   /* deterministic payload */
        r = cogs_xfer(CB_OP_SEND, p, 1 + chunk, CB_EV_SEND_ACK, CB_WAIT_NET);
        if (r != XOK || rxlen < 2 || rxbuf[1] != 0) {
            printf("STREAM_TX_ERROR sent=%lu err=%s card=%u\n", sent, xerr(r), (unsigned)card_code);
            return 1;
        }
        sent += chunk;
    }
    t1 = now_ticks();
    ticks = t1 - t0;
    printf("STREAM_TX_BYTES=%lu STREAM_TX_TICKS=%lu STREAM_TX_MS=%lu STREAM_TX_KBPS=%lu\n",
           sent, ticks, cb_ticks_to_ms(ticks), cb_kbps(sent, ticks));
    return 0;
}

static int stream_rx(unsigned char sock, unsigned long want) {
    unsigned long got = 0, t0, t1, ticks;
    (void)sock;
    if (now_ticks() == 0) return 1;
    t0 = now_ticks();
    g_deadline = t0 + CB_WAIT_NET;
    while (got < want) {
        if (read_frame()) {
            printf("STREAM_RX_TIMEOUT got=%lu\n", got);
            g_deadline = 0;
            return 1;
        }
        if (rxop == CB_EV_DATA && rxlen >= 1) {
            got += rxlen - 1;           /* sock byte + payload */
            if (got > want) got = want;
        } else if (rxop == CB_EV_CLOSED) {
            break;                      /* clean EOF */
        } else if (rxop == CB_EV_ERROR) {
            printf("STREAM_RX_ERROR code=%u\n", rxlen >= 2 ? rxbuf[1] : 0);
            break;
        }
    }
    g_deadline = 0;
    t1 = now_ticks();
    ticks = t1 - t0;
    printf("STREAM_RX_BYTES=%lu STREAM_RX_TICKS=%lu STREAM_RX_MS=%lu STREAM_RX_KBPS=%lu\n",
           got, ticks, cb_ticks_to_ms(ticks), cb_kbps(got, ticks));
    return 0;
}

static int cmd_stream(const struct cb_args *a) {
    int r = stream_connect(STREAM_SOCK, a->host, a->port);
    if (r != 0) {
        printf("STREAM_CONNECT_FAIL err=%s card=%u\n", xerr(r), (unsigned)card_code);
        return 1;
    }
    if (a->recv)
        r = stream_rx(STREAM_SOCK, a->bytes);
    else
        r = stream_tx(STREAM_SOCK, a->bytes);
    stream_close(STREAM_SOCK);
    return r;
}

/* HTTP ($20) with the STREAM flag: body arrives as DATA events, then one
 * HTTP_DONE.  This is the "HTTP streaming" half of the benchmark. */
static int cmd_http(const char *host, unsigned port, unsigned long want) {
    static unsigned char p[512];
    char url[256];
    unsigned n = 0, ulen, mlen = 3, i;
    unsigned long got = 0, t0, t1, ticks;
    int rc = 0, r;

    url[0] = '\0';
    /* http://host:port/bench ; the host peer answers Content-Length: want */
    snprintf(url, sizeof url, "http://%s:%u/bench?bytes=%lu", host, port, want);
    ulen = (unsigned)strlen(url);
    if (ulen < 1 || ulen > 255) return 1;

    p[n++] = HTTP_SOCK;
    p[n++] = CB_HTTP_STREAM;
    p[n++] = (unsigned char)mlen;
    p[n++] = 'G'; p[n++] = 'E'; p[n++] = 'T';
    p[n++] = (unsigned char)ulen;
    for (i = 0; i < ulen; i++) p[n++] = (unsigned char)url[i];
    p[n++] = 0; p[n++] = 0;         /* hdrs_len */
    p[n++] = 0; p[n++] = 0;         /* body_len */

    if (now_ticks() == 0) return 1;
    t0 = now_ticks();
    /* DATA events precede HTTP_DONE and cogs_xfer skips them by length;
     * HTTP_DONE's total_len is the sum of their payloads (techref Chapter
     * 5), so it is the delivered body count. */
    r = cogs_xfer(CB_OP_HTTP, p, n, CB_EV_HTTP_DONE, CB_WAIT_NET);
    t1 = now_ticks();
    ticks = t1 - t0;
    if (r == XOK && rxlen >= 7) {
        unsigned status = (unsigned)(rxbuf[1] | ((unsigned)rxbuf[2] << 8));
        unsigned long total = (unsigned long)rxbuf[3] |
                              ((unsigned long)rxbuf[4] << 8) |
                              ((unsigned long)rxbuf[5] << 16) |
                              ((unsigned long)rxbuf[6] << 24);
        got = total;
        printf("HTTP_STATUS=%u HTTP_TOTAL=%lu HTTP_TICKS=%lu HTTP_MS=%lu HTTP_KBPS=%lu\n",
               status, got, ticks, cb_ticks_to_ms(ticks), cb_kbps(got, ticks));
    } else {
        printf("HTTP_FAIL err=%s\n", xerr(r));
        rc = 1;
    }
    return rc;
}

static int cmd_all(const char *host, unsigned port) {
    unsigned char st[32];
    static const char *link[] = {"down", "joining", "up"};
    unsigned stlen = 0;
    int r;

    puts("COGSBENCH_BEGIN");

    /* PING latency */
    {
        struct cb_args a;
        memset(&a, 0, sizeof a);
        a.cmd = CB_CMD_PING;
        a.count = 4;
        cmd_ping(&a);
    }

    /* FIFO RANDOM/HASH */
    {
        struct cb_args a;
        memset(&a, 0, sizeof a);
        a.cmd = CB_CMD_FIFO;
        a.count = 2;
        a.bytes = 256;
        cmd_fifo(&a);
    }

    /* TCP_PING latency */
    {
        struct cb_args a;
        memset(&a, 0, sizeof a);
        a.cmd = CB_CMD_TCPPING;
        a.host = host;
        a.port = port;
        a.count = 3;
        cmd_tcpping(&a);
    }

    /* TCP stream, both directions */
    r = stream_connect(STREAM_SOCK, host, port);
    if (r == 0) {
        stream_tx(STREAM_SOCK, 65536);
        stream_close(STREAM_SOCK);
    } else {
        printf("STREAM_TX_ERROR connect=%s\n", xerr(r));
    }
    r = stream_connect(STREAM_SOCK, host, port);
    if (r == 0) {
        stream_rx(STREAM_SOCK, 65536);
        stream_close(STREAM_SOCK);
    } else {
        printf("STREAM_RX_ERROR connect=%s\n", xerr(r));
    }

    /* HTTP GET stream */
    cmd_http(host, port, 65536);

    /* Card status: link/rssi/heap/sockets/temperature/supply (techref $01). */
    r = cogs_xfer(CB_OP_STATUS, 0, 0, 0, CB_WAIT_FAST);
    if (r == XOK) {
        stlen = rxlen < sizeof st ? rxlen : (unsigned)sizeof st;
        memcpy(st, rxbuf, stlen);
        printf("STATUS_LINK=%s STATUS_IP=%u.%u.%u.%u STATUS_RSSI=%d STATUS_HEAP_KB=%u "
               "STATUS_SOCKETS=%u\n",
               st[0] < 3 ? link[st[0]] : "?",
               stlen > 4 ? st[1] : 0, stlen > 4 ? st[2] : 0,
               stlen > 4 ? st[3] : 0, stlen > 4 ? st[4] : 0,
               stlen > 5 ? (int)(signed char)st[5] : 0,
               stlen > 7 ? (unsigned)(st[6] | ((unsigned)st[7] << 8)) : 0,
               stlen > 8 ? st[8] : 0);
        if (stlen >= 11) {
            int t = (int)(st[9] | ((unsigned)st[10] << 8));
            printf("STATUS_TEMP_C=%d.%d\n", t / 10, t < 0 ? -(t % 10) : t % 10);
        }
        if (stlen >= 17)
            printf("STATUS_SUPPLY_MV=%u STATUS_UPTIME_S=%lu\n",
                   (unsigned)(st[11] | ((unsigned)st[12] << 8)),
                   (unsigned long)(st[13] | ((unsigned)st[14] << 8)) |
                   ((unsigned long)(st[15] | ((unsigned)st[16] << 8)) << 16));
        printf("IRQ_COUNTERS=unavailable\n");
    } else {
        printf("STATUS_FAIL err=%s\n", xerr(r));
    }
    puts("COGSBENCH_END");
    return 0;
}

/* ---- main -------------------------------------------------------------- */

static int usage(void) {
    fputs("usage: cogsbench [--slot 1..7] ping [-n N]\n"
          "       cogsbench [--slot 1..7] fifo [-n N] [-b BYTES]\n"
          "       cogsbench [--slot 1..7] tcpping <host> <port> [-n N]\n"
          "       cogsbench [--slot 1..7] stream <host> <port> [-b BYTES] [-r]\n"
          "       cogsbench [--slot 1..7] all <host> <port>\n", stderr);
    return 2;
}

int main(int argc, char **argv) {
    if (cli_help(argc, argv, CLI_H_PLAIN)) {
        usage();
        return 0;
    }
    struct cb_args a;
    int rc;

    if (argc >= 3 && !strcmp(argv[1], "--slot")) {
        if (strlen(argv[2]) != 1 || argv[2][0] < '1' || argv[2][0] > '7') {
            fputs("cogsbench: slot must be 1..7\n", stderr);
            return 2;
        }
        slot = (unsigned char)(argv[2][0] - '0');
        argv += 2;
        argc -= 2;
    }
    cb_parse(argc - 1, argv + 1, &a);
    if (!a.ok) {
        if (a.err)
            fprintf(stderr, "cogsbench: %s\n", a.err);
        return usage();
    }

    if (!slot) slot = detected_slot();
    if (!slot || !present()) {
        fputs("cogsbench: no CoGS found\n", stderr);
        return 1;
    }

    if (a.cmd == CB_CMD_PING)
        rc = cmd_ping(&a);
    else if (a.cmd == CB_CMD_FIFO)
        rc = cmd_fifo(&a);
    else if (a.cmd == CB_CMD_TCPPING)
        rc = cmd_tcpping(&a);
    else if (a.cmd == CB_CMD_STREAM)
        rc = cmd_stream(&a);
    else
        rc = cmd_all(a.host, a.port);
    return rc;
}
