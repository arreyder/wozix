/* httpd -- a tiny HTTP/1.0 server for maux (A2-670, A2-989).
 *
 *   httpd              inetd-style handler: serve the connection the gateway
 *                      has selected for this process (net_get_conn)
 *   httpd -p <port>    standalone. On a machine with chip sockets (<ksock.h>) it serves on
 *                      them, two connections at once; without them (no chip, no socket
 *                      driver) on the serial gateway, one at a time
 *       --direct       chip sockets only: fail without them
 *       --netd         the serial gateway (a2netgw), as before. (netd itself has no server
 *                      calls; the name is the one the other network tools use for "not the
 *                      chip")
 *       -r <dir>       also serve the files under <dir>
 *       -n <count>     exit after <count> connections (for tests)
 *
 * GET /        the live status page ("Served by a 1983 Apple IIe (maux)")
 * GET /metrics Prometheus text exposition format
 * Anything else: a file under -r, else 404; 403 (a ".." path), 405 (a method that is not
 * GET/HEAD) or 400 (malformed). 0 kernel bytes.
 */
#include <errno.h>
#include <fcntl.h>
#include <ksock.h>
#include <kstat.h>
#include <maux.h>
#include <net.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "httpd_core.h"

#define REQ_MAX   1024
#define OUT_MAX   2560
#define HEAD_ROOM 128           /* a generated page is built after this, then its head */
#define CONNS     2             /* with the listener, three of the chip's four sockets */
#define IDLE      600u          /* ticks (10 s) a connection may make no progress */

#define AUTO   0
#define DIRECT 1
#define SERIAL 2

struct conn {
    int fd;                     /* a chip socket; -1: free */
    int file;                   /* -r: the file being sent, or -1 */
    int writing;
    long left;                  /* bytes of it not yet read */
    unsigned reqlen, pos, len;  /* out[pos..len) is still to send */
    unsigned long due;          /* dropped if nothing has moved by then */
    char req[REQ_MAX];
    char out[OUT_MAX];
};
static struct conn conns[CONNS];        /* the serial path uses the first */
static const char *docroot;

static const char *host_name(void)
{
    static char buf[64];
    int n, i;

    if (buf[0])
        return buf;
    strcpy(buf, "apple2e");
    {
        int fd = open("/etc/hostname", O_RDONLY);
        if (fd >= 0) {
            n = read(fd, buf, sizeof buf - 1);
            close(fd);
            if (n > 0) {
                buf[n] = '\0';
                for (i = 0; i < n; i++)
                    if (buf[i] == '\n' || buf[i] == '\r' || buf[i] == ' ' || buf[i] == '\t') {
                        buf[i] = '\0';
                        break;
                    }
                if (buf[0] == '\0')
                    strcpy(buf, "apple2e");
            } else {
                strcpy(buf, "apple2e");
            }
        }
    }
    return buf;
}

static void snapshot(struct httpd_snap *s)
{
    struct maux_kstat_sys k;
    struct maux_kstat_proc p;
    unsigned char slot;
    unsigned irqs = 0, over = 0, drops = 0;

    memset(s, 0, sizeof *s);
    s->hostname = host_name();
    if (maux_kstat_sys(&k) == 0) {
        s->ticks = k.ticks;
        s->banks_total = k.banks_total;
        s->banks_free = k.banks_free;
        s->syscalls = k.syscalls;
        s->switches = k.switches;
        s->mli_reads = k.mli_reads;
        s->mli_writes = k.mli_writes;
        s->pipe_reads = k.pipe_reads;
        s->pipe_writes = k.pipe_writes;
    }
    for (slot = 0; slot < MAUX_PCB_MAX; slot++) {
        if (maux_kstat_proc(slot, &p) != 0)
            break;
        if (p.state != MAUX_PCB_UNUSED)
            s->procs++;
    }
    if (net_serial_stats(&irqs, &over, &drops) == 0)
        s->serial_overruns = over;
}

static const char *content_type(const char *path)
{
    const char *dot = strrchr(path, '.');
    if (dot && !strcmp(dot, ".html"))
        return "text/html";
    if (dot && !strcmp(dot, ".txt"))
        return "text/plain";
    return "application/octet-stream";
}

/* The regular file -r holds at path (it has no ".."): its descriptor and size, or -1. */
static int open_file(const char *path, long *size)
{
    static char name[224];
    struct stat st;
    int fd;

    if (!docroot || strlen(docroot) + strlen(path) >= sizeof name)
        return -1;
    strcpy(name, docroot);
    strcat(name, path);
    if (stat(name, &st) < 0 || !S_ISREG(st.st_mode))
        return -1;
    fd = open(name, O_RDONLY);
    *size = fd < 0 ? 0 : (long)st.st_size;
    return fd;
}

/* The answer to c->req: the head, and any page made here, in c->out; a file to send after
 * it in c->file. -1: there is nothing to send. */
static int respond(struct conn *c)
{
    static struct httpd_req r;
    struct httpd_snap s;
    char *out = c->out, *page = c->out + HEAD_ROOM, *end;
    int code, blen, hlen, metrics;

    c->file = -1;
    c->left = 0;
    c->pos = c->len = 0;
    memset(&r, 0, sizeof r);
    code = httpd_parse(c->req, (int)c->reqlen, &r);
    if (code == 0)
        code = httpd_route(r.path);
    if (code == HTTPD_NOTFOUND && (c->file = open_file(r.path, &c->left)) >= 0) {
        blen = httpd_head(HTTPD_OK, content_type(r.path), c->left, out, OUT_MAX);
    } else if (code != HTTPD_OK) {
        blen = httpd_error(code, out, OUT_MAX);
    } else {
        snapshot(&s);
        metrics = !strcmp(r.path, "/metrics");
        blen = metrics ? httpd_metrics(&s, page, OUT_MAX - HEAD_ROOM)
                       : httpd_index(&s, page, OUT_MAX - HEAD_ROOM);
        if (blen <= 0 || blen >= OUT_MAX - HEAD_ROOM)
            return -1;
        hlen = httpd_head(HTTPD_OK, metrics ? "text/plain; version=0.0.4" : "text/html",
                          (long)blen, out, HEAD_ROOM);
        memmove(out + hlen, page, (size_t)blen);
        blen += hlen;
    }
    if (!strcmp(r.method, "HEAD")) {    /* the head alone */
        end = strstr(out, "\r\n\r\n");
        if (end)
            blen = (int)(end + 4 - out);
        if (c->file >= 0)
            close(c->file);
        c->file = -1;
        c->left = 0;
    }
    if (blen <= 0)
        return -1;
    c->len = (unsigned)blen;
    return 0;
}

/* 1: c->out holds bytes to send (refilled from the file); 0: all sent; -1: it failed */
static int more(struct conn *c)
{
    int n;
    if (c->pos < c->len)
        return 1;
    if (c->file < 0 || c->left <= 0)
        return 0;
    n = read(c->file, c->out, c->left < OUT_MAX ? (unsigned)c->left : OUT_MAX);
    if (n <= 0)
        return -1;
    c->left -= n;
    c->pos = 0;
    c->len = (unsigned)n;
    return 1;
}

static void end_file(struct conn *c)
{
    if (c->file >= 0)
        close(c->file);
    c->file = -1;
}

static unsigned long ticks(void)
{
    struct maux_tickinfo t;
    return maux_tick(&t) ? 0 : t.ticks;
}

/* The serial gateway: the selected connection, start to finish. */
static int serve_serial_conn(void)
{
    struct conn *c = &conns[0];
    int n, w, waits = 0;

    n = net_read(c->req, REQ_MAX - 1);
    if (n <= 0)
        return -1;
    c->reqlen = (unsigned)n;
    c->req[n] = '\0';
    if (respond(c) < 0)
        return -1;
    while (more(c) > 0) {
        w = net_write(c->out + c->pos, c->len - c->pos);
        if (w < 0)
            break;
        if (!w) {               /* the gateway's queue is full: wait a little */
            if (++waits > 200)
                break;
            (void)maux_poll(0, ticks() + 3);
            continue;
        }
        waits = 0;
        c->pos += (unsigned)w;
    }
    end_file(c);
    net_shutdown_write();
    return 0;
}

static int serve_serial(unsigned port, int count)
{
    unsigned actual = 0;
    int served = 0, conn, lid = net_listen(port, &actual);

    if (lid < 0) {
        fprintf(stderr, "httpd: cannot listen on %u\n", port);
        return 1;
    }
    printf("httpd listening on %u\n", actual);
    fflush(stdout);
    while (!count || served < count) {
        conn = net_accept((unsigned)lid);
        if (conn > 0) {
            net_set_conn((unsigned)conn);
            (void)serve_serial_conn();
            net_close();
            ++served;
        }
        net_set_conn((unsigned)lid);
    }
    net_listen_close((unsigned)lid);
    return 0;
}

/* A chip connection moves one step: what has come of the request, or the next piece of the
 * answer. It does not wait. 1: finished with it. */
static int step(struct conn *c, unsigned long now)
{
    int n;
    if (!c->writing) {
        n = read(c->fd, c->req + c->reqlen, REQ_MAX - 1 - c->reqlen);
        if (n <= 0)             /* gone before the request ended */
            return !(n < 0 && errno == EAGAIN);
        c->reqlen += (unsigned)n;
        c->req[c->reqlen] = '\0';
        c->due = now + IDLE;
        if (c->reqlen < REQ_MAX - 1 && !strstr(c->req, "\r\n\r\n") && !strstr(c->req, "\n\n"))
            return 0;
        if (respond(c) < 0)
            return 1;
        c->writing = 1;
    }
    if (more(c) <= 0)
        return 1;
    n = write(c->fd, c->out + c->pos, c->len - c->pos);
    if (n < 0)
        return errno != EAGAIN;
    if (n)
        c->due = now + IDLE;
    c->pos += (unsigned)n;
    return c->pos == c->len && (c->file < 0 || c->left <= 0);
}

/* The listener and up to CONNS connections, one wait for all of them, so a client that says
 * nothing holds up no other. A third client waits in the chip until a connection is free.
 * The wait is SYS_POLL (maux_poll), which knows when a socket can be read; whether one can
 * be written is asked. */
static int serve_direct(int lfd, int count)
{
    struct conn *c, *spare;
    unsigned long now, until;
    int served = 0, busy, fd, st, got;
    unsigned char mask, can, asking;

    fcntl(lfd, F_SETFL, O_NONBLOCK);
    for (c = conns; c < conns + CONNS; ++c)
        c->fd = -1;
    for (;;) {
        spare = 0;
        busy = 0;
        mask = can = asking = 0;
        until = 0;
        for (c = conns; c < conns + CONNS; ++c) {
            if (c->fd < 0) {
                spare = c;
                continue;
            }
            ++busy;
            if (!until || c->due < until)
                until = c->due;
            if (!c->writing) {
                mask |= MAUX_POLL_FD(c->fd);
                continue;
            }
            st = ksock_status(c->fd);
            if (st < 0 || (st & (KSOCK_OUT | KSOCK_ERR | KSOCK_HUP)))
                can |= MAUX_POLL_FD(c->fd);
            else
                asking = 1;
        }
        if (spare && (!count || served + busy < count))
            mask |= MAUX_POLL_FD(lfd);
        else if (!busy)
            return 0;           /* -n: all served */
        now = ticks();
        if (can)
            until = now ? now : 1;      /* only look (0 would wait for ever) */
        else if (asking && until > now + 2)
            until = now + 2;    /* and ask again soon */
        got = maux_poll(mask, until);
        if (got < 0) {
            if (errno == EINTR)
                continue;
            fprintf(stderr, "httpd: poll: errno %d\n", errno);
            return 1;
        }
        got |= can;
        now = ticks();
        for (c = conns; c < conns + CONNS; ++c)
            if (c->fd >= 0 &&
                (((got & MAUX_POLL_FD(c->fd)) && step(c, now)) || now >= c->due)) {
                end_file(c);
                close(c->fd);
                c->fd = -1;
                ++served;
            }
        if (spare && (got & MAUX_POLL_FD(lfd)) && (fd = ksock_accept(lfd)) >= 0) {
            fcntl(fd, F_SETFL, O_NONBLOCK);
            spare->fd = fd;
            spare->file = -1;
            spare->writing = 0;
            spare->reqlen = 0;
            spare->due = now + IDLE;
        }
    }
}

int main(int argc, char **argv)
{
    int i, lfd, count = 0, want = AUTO;
    unsigned port = 0;
    long given;

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-p") == 0 && i + 1 < argc) {
            given = atol(argv[++i]);    /* int is 16 bits: a port need not fit one */
            if (given < 1 || given > 65535L) {
                fprintf(stderr, "httpd: no such port: %s\n", argv[i]);
                return 2;
            }
            port = (unsigned)given;
        } else if (strcmp(argv[i], "-r") == 0 && i + 1 < argc)
            docroot = argv[++i];
        else if (strcmp(argv[i], "-n") == 0 && i + 1 < argc)
            count = atoi(argv[++i]);
        else if (strcmp(argv[i], "--direct") == 0)
            want = DIRECT;
        else if (strcmp(argv[i], "--netd") == 0)
            want = SERIAL;
        else {
            fputs("usage: httpd [-p <port> [--direct|--netd] [-n <count>]] [-r <dir>]\n",
                  stderr);
            return 2;
        }
    }
    if (port) {
        if (want != SERIAL) {
            lfd = ksock_listen(port);
            if (lfd >= 0) {
                printf("httpd listening on %u (chip sockets)\n", port);
                fflush(stdout);
                i = serve_direct(lfd, count);
                close(lfd);
                return i;
            }
            /* no chip, no socket driver, or a kernel without sockets: the gateway */
            if (want == DIRECT || (errno != ENODEV && errno != ENOSYS && errno != EINVAL)) {
                fprintf(stderr, "httpd: no chip socket for %u: errno %d\n", port, errno);
                return 1;
            }
        }
        return serve_serial(port, count);
    }
    if (net_get_conn() == 0) {
        fputs("httpd: no connection (run under inetd, or use -p <port>)\n", stderr);
        return 1;
    }
    (void)serve_serial_conn();
    return 0;
}
