/* gopherd -- a tiny RFC 1436 Gopher server for maux (A2-674).
 *
 *   gopherd              inetd-style handler: serve the connection the gateway
 *                        has selected for this process (net_get_conn)
 *   gopherd -p <port>    standalone: net_listen(port) then one request per
 *                        accept, matching httpd.c's convention
 *
 * Selector routes (the whole request line is the selector):
 *   /            a text (type 0) info page
 *   /status      live SYS_KSTAT status text
 *   /fortunes    a cookie from the built-in table (fortune_core.h)
 *   anything else  a static file below $GOPHER_ROOT (default /var/gopher),
 *                  after the traversal guard rejects ".." and "//"
 *
 * 0 kernel bytes: net.h, kstat.h and the console only. The response is built in
 * one buffer (no <stdio.h>) and written with net_write.
 */

#include "cli_help.h"
#include <fcntl.h>
#include <kstat.h>
#include <net.h>
#include <maux.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "fortune_core.h"
#include "gopher_core.h"
#include "tinyfmt.h"

#define GOPHERD_REQ_MAX 512
#define GOPHERD_OUT_MAX 4096
#define GOPHERD_ROOT    "/var/gopher"

/* A bounds-checked appender: every builder writes CRLF-terminated text. */
struct gout {
    char *b;
    int cap;
    int o;
};

/* A2-1083: append through a local pointer and commit g->o once. The old
 * form reloaded g->o/g->cap and stored the NUL for every byte, which cost
 * ~250 cyc/B on mos-sim; this is 3x faster on the same output. */
static void go_s(struct gout *g, const char *s)
{
    char *d = g->b + g->o;
    int left = g->cap - 1 - g->o;

    while (*s && left > 0) {
        *d++ = *s++;
        left--;
    }
    *d = '\0';
    g->o = (int)(d - g->b);
}

static void go_c(struct gout *g, char c)
{
    if (g->o < g->cap - 1) {
        g->b[g->o++] = c;
        g->b[g->o] = '\0';
    }
}

/* Decimal. A2-1083: no 32-bit -- or 16-bit -- division on 65C02. The
 * LLVM-MOS divide helpers cost ~2,000 cycles per digit here (a /status
 * had ten of these and was ~150K cycles); subtract the power of ten with
 * a two-step compare instead. 16-bit values (the common case) never leave
 * 16-bit arithmetic. */
static void go_u(struct gout *g, unsigned long v)
{
    /* place value * 8/4/2/1; 8*10000 and 8*10^9 are not representable, and
     * a digit there is at most 6 / 4, so the 4/2/1 steps cover it. */
    static const unsigned long pw8[10] = {
        8UL, 80UL, 800UL, 8000UL, 80000UL, 800000UL, 8000000UL, 80000000UL,
        800000000UL, 0UL
    };
    static const unsigned long pw4[10] = {
        4UL, 40UL, 400UL, 4000UL, 40000UL, 400000UL, 4000000UL, 40000000UL,
        400000000UL, 4000000000UL
    };
    static const unsigned long pw2[10] = {
        2UL, 20UL, 200UL, 2000UL, 20000UL, 200000UL, 2000000UL, 20000000UL,
        200000000UL, 2000000000UL
    };
    static const unsigned long pw1[10] = {
        1UL, 10UL, 100UL, 1000UL, 10000UL, 100000UL, 1000000UL, 10000000UL,
        100000000UL, 1000000000UL
    };
    char d[12];
    char *p;
    int n = 0, i, left, k;

    if (v == 0) {
        go_c(g, '0');
        return;
    }
    if (v <= 0xFFFFUL) {
        static const unsigned p8[5] = { 0u, 8000u, 800u, 80u, 8u };
        static const unsigned p4[5] = { 40000u, 4000u, 400u, 40u, 4u };
        static const unsigned p2[5] = { 20000u, 2000u, 200u, 20u, 2u };
        static const unsigned p1[5] = { 10000u, 1000u, 100u, 10u, 1u };
        unsigned w = (unsigned)v;
        int started = 0;

        for (i = 0; i < 5; i++) {
            unsigned q = 0;

            if (p8[i] && w >= p8[i]) { q = 8; w -= p8[i]; }
            if (w >= p4[i]) { q += 4; w -= p4[i]; }
            if (w >= p2[i]) { q += 2; w -= p2[i]; }
            if (w >= p1[i]) { q += 1; w -= p1[i]; }
            if (q || started || i == 4) {
                d[n++] = (char)('0' + (int)q);
                started = 1;
            }
        }
    } else {
        for (i = 9; i > 0 && v < pw1[i]; i--)
            ;
        for (; i >= 0; i--) {
            unsigned q = 0;

            if (pw8[i] && v >= pw8[i]) { q = 8; v -= pw8[i]; }
            if (v >= pw4[i]) { q += 4; v -= pw4[i]; }
            if (v >= pw2[i]) { q += 2; v -= pw2[i]; }
            if (v >= pw1[i]) { q += 1; v -= pw1[i]; }
            d[n++] = (char)('0' + (int)q);
        }
    }
    /* one bulk append instead of one go_c per digit */
    p = g->b + g->o;
    left = g->cap - 1 - g->o;
    for (k = 0; k < n && left > 0; k++) {
        *p++ = d[k];
        left--;
    }
    *p = '\0';
    g->o = (int)(p - g->b);
}

static void go_nl(struct gout *g)
{
    go_s(g, "\r\n");
}

static void put_info(struct gout *g)
{
    go_s(g, "Welcome to gopherd on a 1983 Apple IIe (Wozix).\r\n\r\n");
    go_s(g, "Runs in userland over net.h; 0 kernel bytes.\r\n\r\n");
    go_s(g, " 0  /status      live kernel status (SYS_KSTAT)\r\n");
    go_s(g, " 0  /fortunes    a saying from the built-in table\r\n");
    go_s(g, " 0  <path>       a static file below the server root\r\n");
    go_s(g, "\r\nSend a selector followed by CRLF, then close the write side.\r\n");
}

static void put_status(struct gout *g)
{
    struct maux_kstat_sys k;
    struct maux_kstat_proc p;
    struct maux_kstat_mask m;
    unsigned slot, procs = 0;

    memset(&k, 0, sizeof k);
    (void)maux_kstat_sys(&k);
    /* A2-1103: one op-2 scan answers what 48 op-1 calls did; keep
     * the per-slot scan for kernels without the op. */
    if (maux_kstat_mask(&m) == 0) {
        procs = m.count;
    } else {
        for (slot = 0; slot < MAUX_PCB_MAX; slot++) {
            if (maux_kstat_proc((unsigned char)slot, &p) != 0)
                break;
            if (p.state != MAUX_PCB_UNUSED)
                procs++;
        }
    }
    go_s(g, "Apple IIe (Wozix) gopherd status\r\n\r\n");
    go_s(g, "uptime      "); go_u(g, k.ticks / 60UL); go_s(g, " s"); go_nl(g);
    go_s(g, "banks       "); go_u(g, k.banks_total); go_s(g, " total, ");
    go_u(g, k.banks_free); go_s(g, " free, ");
    go_u(g, (unsigned long)k.banks_total - (unsigned long)k.banks_free); go_s(g, " used"); go_nl(g);
    go_s(g, "processes   "); go_u(g, procs); go_nl(g);
    go_s(g, "syscalls    "); go_u(g, k.syscalls); go_nl(g);
    go_s(g, "switches    "); go_u(g, k.switches); go_nl(g);
    go_s(g, "disk r/w    "); go_u(g, k.mli_reads); go_s(g, " / "); go_u(g, k.mli_writes); go_nl(g);
    go_s(g, "pipe r/w    "); go_u(g, k.pipe_reads); go_s(g, " / "); go_u(g, k.pipe_writes); go_nl(g);
    go_s(g, "spawns/forks "); go_u(g, k.spawns); go_s(g, " / "); go_u(g, k.forks); go_nl(g);
}

static void put_fortune(struct gout *g)
{
    /* A2-1397: CoGS RANDOM ($31) seeds it when the map proves a card,
     * the SYS_TICK/pid software mixer otherwise. */
    go_s(g, fortune_builtin[fortune_pick(maux_random_seed(), FORTUNE_BUILTIN_N)]);
    go_nl(g);
}

/* Serve "<root>/<selector>" after the traversal guard. Returns 0 on success. */
static int put_file(struct gout *g, const char *sel)
{
    char path[512];
    const char *root;
    int fd, n, o = 0, i;

    if (!gopher_path_ok(sel))
        return -1;
    root = getenv("GOPHER_ROOT");
    if (!root || !root[0])
        root = GOPHERD_ROOT;
    for (i = 0; root[i] && o < (int)sizeof path - 2; i++)
        path[o++] = root[i];
    if (o == 0 || path[o - 1] != '/')
        path[o++] = '/';
    for (i = 0; sel[i] == '/'; i++)
        ;                               /* the selector is relative to the root */
    for (; sel[i] && o < (int)sizeof path - 1; i++)
        path[o++] = sel[i];
    path[o] = '\0';
    fd = open(path, O_RDONLY);
    if (fd < 0)
        return -1;
    n = (int)read(fd, g->b + g->o, (unsigned)(g->cap - 1 - g->o));
    close(fd);
    if (n <= 0)
        return -1;
    g->o += n;
    g->b[g->o] = '\0';
    return 0;
}

static int respond(const char *sel, char *out, int cap)
{
    struct gout g;

    g.b = out;
    g.cap = cap;
    g.o = 0;
    out[0] = '\0';
    if (sel[0] == '\0' || strcmp(sel, "/") == 0)
        put_info(&g);
    else if (strcmp(sel, "/status") == 0)
        put_status(&g);
    else if (strcmp(sel, "/fortunes") == 0)
        put_fortune(&g);
    else if (put_file(&g, sel) < 0) {
        g.o = 0;
        go_s(&g, "gopherd: not found"); go_nl(&g);
    }
    return g.o;
}

static int serve_conn(void)
{
    static char req[GOPHERD_REQ_MAX];
    static char out[GOPHERD_OUT_MAX];
    int n, olen, sent = 0, i;

    n = 0;
    do {
        int got = net_read(req + n, sizeof req - 1 - n);
        if (got <= 0) {
            if (got < 0 || !n)
                return -1;
            break;
        }
        i = n;
        n += got;
        for (; i < n && req[i] != '\r' && req[i] != '\n'; ++i)
            ;
        if (i < n)
            break;
    } while (n < sizeof req - 1);
    req[n] = '\0';
    for (i = 0; req[i] && req[i] != '\r' && req[i] != '\n'; i++)
        ;
    req[i] = '\0';                      /* the selector is the whole line */
    olen = respond(req, out, (int)sizeof out);
    while (sent < olen) {
        int w = net_write(out + sent, (unsigned)(olen - sent));
        if (w <= 0)
            break;
        sent += w;
    }
    if (!NET_IS_CHIP(net_get_conn()))
        net_shutdown_write();
    return 0;
}

int main(int argc, char **argv)
{
    if (cli_help(argc, argv, CLI_H_PLAIN)) {
        tf_puts(2, "usage: gopherd [-p <port>]\n");
        return 0;
    }
    int i;
    unsigned port = 0;
    long given;

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-p") == 0 && i + 1 < argc) {
            given = atol(argv[++i]);    /* a port need not fit a 16-bit int (A2-992) */
            if (given < 1 || given > 65535L) {
                tf_puts(2, "gopherd: no such port\n");
                return 2;
            }
            port = (unsigned)given;
        } else {
            tf_puts(2, "usage: gopherd [-p <port>]\n");
            return 2;
        }
    }
    net_prefer_ksock(1);
    if (port) {
        unsigned actual = 0;
        int lid = net_listen(port, &actual);
        if (lid < 0) {
            tf_puts(2, "gopherd: cannot listen\n");
            return 1;
        }
        tf_puts(1, "gopherd listening on ");
        tf_u32(1, actual);
        tf_nl(1);
        for (;;) {
            int conn;
            if (NET_IS_CHIP((unsigned)lid) &&
                maux_poll((unsigned char)(1u << NET_FD(lid)), 0) < 0)
                break;
            conn = net_accept((unsigned)lid);
            if (conn > 0) {
                net_set_conn((unsigned)conn);
                (void)serve_conn();
                net_close();
            }
            net_set_conn((unsigned)lid);
        }
        net_listen_close((unsigned)lid);
        return 1;
    }
    if (net_get_conn() == 0) {
        tf_puts(2, "gopherd: no connection (run under inetd, or use -p <port>)\n");
        return 1;
    }
    (void)serve_conn();
    return 0;
}
