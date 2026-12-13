/* httpd -- a tiny HTTP/1.0 server for maux (A2-670).
 *
 *   httpd              inetd-style handler: serve the connection the gateway
 *                      has selected for this process (net_get_conn)
 *   httpd -p <port>    standalone: three concurrent one-request connections
 *
 * GET /        the live status page ("Served by a 1983 Apple IIe (maux)")
 * GET /metrics Prometheus text exposition format
 * Anything else 403 (a ".." path), 404 (unknown route), 405 (a method that is
 * not GET/HEAD) or 400 (malformed). 0 kernel bytes: net.h and SYS_KSTAT only.
 */
#include <fcntl.h>
#include <errno.h>
#include <poll.h>
#include "slab.h"
#ifndef HTTPD_HOST
#include <kstat.h>
#include <maux.h>
#include <net.h>
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "httpd_core.h"

#define HTTPD_REQ_MAX 2048
/* One slot covers the 2 KiB request cap and either complete response.
 * The loopback gate checks the metrics formatter at maximum counters. */
#define HTTPD_OUT_MAX 2304

#ifndef HTTPD_HOST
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

#endif

/* The gateway has connection IDs rather than Unix socket FDs. Select the
 * ID immediately before each exchange. Poll/fcntl take NET_FD(id). */
#define CLIENTS 3
#ifndef HTTPD_IDLE
#define HTTPD_IDLE (15UL * 60)
#define HTTPD_LIMIT (45UL * 60)
#endif

enum phase { READING, WRITING, DRAINING };
struct client {
    unsigned id;
    unsigned long started, progress;
    enum phase phase;
    int len, sent;
    char buf[HTTPD_OUT_MAX];  /* headers, then the formatted response */
};

static struct {
    struct client slots[CLIENTS];
    unsigned char links[CLIENTS];
} arena;
static maux_slab pool;
static struct client *active[CLIENTS];

static int respond(struct client *c, int code)
{
    struct httpd_req r;
    struct httpd_snap s;
    int n, h;
    char *buf = c->buf;
    const char *type = "text/html";

    if (!code)
        code = httpd_parse(buf, c->len, &r);
    if (!code)
        code = httpd_route(r.path);
    if (code != HTTPD_OK) {
        n = httpd_error(code, buf, HTTPD_OUT_MAX);
    } else {
        snapshot(&s);
        if (!strcmp(r.path, "/metrics")) {
            type = "text/plain; version=0.0.4";
            n = httpd_metrics(&s, buf + 128, HTTPD_OUT_MAX - 128);
        } else {
            n = httpd_index(&s, buf + 128, HTTPD_OUT_MAX - 128);
        }
        if (n <= 0 || n >= HTTPD_OUT_MAX - 128)
            return -1;
        h = httpd_head(code, type, n, buf, 128);
        if (h <= 0 || h >= 128)
            return -1;
        memmove(buf + h, buf + 128, (size_t)n);
        n += h;
    }
    if (n <= 0 || n > HTTPD_OUT_MAX)
        return -1;
    c->len = n;
    c->phase = WRITING;
    return 0;
}

static int add_client(int slot, unsigned id, unsigned long now)
{
    struct client *c;
    if (fcntl(NET_FD(id), F_SETFL, O_NONBLOCK) < 0)
        return -1;
    c = maux_slab_alloc(&pool);
    if (!c)
        return -1;
    active[slot] = c;
    c->id = id;
    c->started = c->progress = now;
    c->phase = READING;
    c->len = c->sent = 0;
    return 0;
}

static void release(int i)
{
    struct client *c = active[i];
    net_set_conn(c->id);
    net_close();
    active[i] = NULL;
    maux_slab_free(&pool, c);
}

/* One bounded I/O operation per ready client per round. A hard lifetime
 * bounds trickle requests even if each byte arrives before idle expiry. */
static int step(struct client *c, short events, unsigned long now)
{
    int n, i;
    if (now - c->started >= HTTPD_LIMIT || now - c->progress >= HTTPD_IDLE ||
        (events & (POLLERR | POLLNVAL)))
        return -1;
    net_set_conn(c->id);
    if (c->phase == DRAINING) {
        /* CLOSE can discard queued gateway output. poll() doesn't expose
         * NET_POLL_FIN, so ask once per turn without waiting in a loop. */
        n = net_poll();
        return n < 0 || (n & (NET_POLL_FIN | NET_POLL_ERR | NET_POLL_NVAL)) ? -1 : 0;
    }
    if (c->phase == WRITING) {
        if (!(events & POLLOUT))
            return events & POLLHUP ? -1 : 0;
        n = net_write(c->buf + c->sent, (unsigned)(c->len - c->sent));
        if (n > 0) {
            c->progress = now;
            c->sent += n;
            if (c->sent == c->len) {
                if (net_shutdown_write() < 0)
                    return -1;
                c->phase = DRAINING;
            }
            return 0;
        }
    } else {
        if (!(events & (POLLIN | POLLHUP)))
            return 0;
        n = net_read(c->buf + c->len, (unsigned)(HTTPD_REQ_MAX - c->len));
        if (n > 0) {
            c->progress = now;
            i = c->len;
            c->len += n;
            for (; i < c->len; ++i) {
                if (c->buf[i] == '\n' &&
                    ((i && c->buf[i-1] == '\n') ||
                     (i >= 3 && !memcmp(c->buf + i - 3, "\r\n\r\n", 4))))
                    return respond(c, 0);
            }
            return c->len == HTTPD_REQ_MAX ? respond(c, HTTPD_BADREQ) : 0;
        }
    }
    return n < 0 && (errno == EAGAIN || errno == EINTR) ? 0 : -1;
}

static int serve(unsigned listener, unsigned inherited)
{
    struct pollfd fds[CLIENTS + 1];
    struct maux_tickinfo tick;
    int i, slot, id, result = 1;

    if (maux_slab_init(&pool, &arena, sizeof arena, sizeof(struct client),
                       _Alignof(struct client)) < 0)
        goto done;
    if (listener) {
        if (fcntl(NET_FD(listener), F_SETFL, O_NONBLOCK) < 0)
            goto done;
    } else if (maux_tick(&tick) < 0 || add_client(0, inherited, tick.ticks) < 0) {
        net_set_conn(inherited);
        net_close();
        goto done;
    }
    for (;;) {
        slot = -1;
        for (i = 0; i < CLIENTS; ++i) {
            struct client *c = active[i];
            if (!c)
                slot = i;
            fds[i].fd = c && c->phase != DRAINING ? NET_FD(c->id) : -1;
            fds[i].events = c && c->phase == WRITING ? POLLOUT : POLLIN;
        }
        /* Leave excess peers queued at the listener while the pool is full. */
        fds[CLIENTS].fd = listener && slot >= 0 ? NET_FD(listener) : -1;
        fds[CLIENTS].events = POLLIN;
        if (poll(fds, CLIENTS + 1, 100) < 0) {
            if (errno == EINTR)
                continue;
            break;
        }
        if (maux_tick(&tick) < 0)
            break;
        for (i = 0; i < CLIENTS; ++i)
            if (active[i] && step(active[i], fds[i].revents, tick.ticks) < 0)
                release(i);
        if (!listener && !active[0]) {
            result = 0;
            break;
        }
        if (fds[CLIENTS].revents & (POLLERR | POLLNVAL | POLLHUP))
            break;
        if (fds[CLIENTS].revents & POLLIN) {
            id = net_accept(listener);
            if (id > 0 && add_client(slot, (unsigned)id, tick.ticks) < 0) {
                net_set_conn((unsigned)id);
                net_close();
            }
        }
    }
done:
    for (i = 0; i < CLIENTS; ++i)
        if (active[i])
            release(i);
    if (listener)
        net_listen_close(listener);
    return result;
}

#ifndef HTTPD_HOST
int main(int argc, char **argv)
{
    int i, port = 0;

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-p") == 0 && i + 1 < argc)
            port = atoi(argv[++i]);
        else {
            fputs("usage: httpd [-p <port>]\n", stderr);
            return 2;
        }
    }
    if (port > 0) {
        unsigned actual = 0;
        int lid = net_listen((unsigned)port, &actual);
        if (lid < 0) {
            fprintf(stderr, "httpd: cannot listen on %d\n", port);
            return 1;
        }
        printf("httpd listening on %u\n", actual);
        return serve((unsigned)lid, 0);
    }
    if (net_get_conn() == 0) {
        fputs("httpd: no connection (run under inetd, or use -p <port>)\n", stderr);
        return 1;
    }
    return serve(0, net_get_conn());
}
#endif
