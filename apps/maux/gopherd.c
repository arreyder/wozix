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

static void go_s(struct gout *g, const char *s)
{
    while (*s && g->o < g->cap - 1)
        g->b[g->o++] = *s++;
    g->b[g->o] = '\0';
}

static void go_c(struct gout *g, char c)
{
    if (g->o < g->cap - 1) {
        g->b[g->o++] = c;
        g->b[g->o] = '\0';
    }
}

static void go_u(struct gout *g, unsigned long v)
{
    char d[12];
    int n = 0;

    if (v == 0) {
        go_c(g, '0');
        return;
    }
    while (v > 0 && n < (int)sizeof d) {
        d[n++] = (char)('0' + (int)(v % 10UL));
        v /= 10UL;
    }
    while (n > 0)
        go_c(g, d[--n]);
}

static void go_nl(struct gout *g)
{
    go_s(g, "\r\n");
}

static void put_info(struct gout *g)
{
    go_s(g, "Welcome to gopherd on a 1983 Apple IIe (maux).\r\n\r\n");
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
    go_s(g, "Apple IIe (maux) gopherd status\r\n\r\n");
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
    struct maux_tickinfo t;
    unsigned long seed = 0;

    memset(&t, 0, sizeof t);
    if (maux_tick(&t) == 0)
        seed = t.ticks;
    seed = seed * 2654435761UL + (unsigned long)getpid();
    go_s(g, fortune_builtin[fortune_pick(seed, FORTUNE_BUILTIN_N)]);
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
