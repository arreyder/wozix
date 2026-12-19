/* Run the production state machine against loopback sockets. Constrain
 * reads/writes like the gateway and occasionally return EAGAIN after poll. */
#define _POSIX_C_SOURCE 200809L
#include <arpa/inet.h>
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#include "httpd_core.h"

#define HTTPD_HOST
#define HTTPD_IDLE 90UL
#define HTTPD_LIMIT 180UL
#define NET_FD(id) ((int)(id))
#define NET_POLL_FIN 16
#define NET_POLL_ERR 8
#define NET_POLL_NVAL 128

struct maux_tickinfo { unsigned long ticks; };
static int selected, opened, closed, writes, retries, drains;
static int delayed = -1;
static volatile sig_atomic_t stop;

static int maux_tick(struct maux_tickinfo *t)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts))
        return -1;
    t->ticks = ts.tv_sec * 60UL + ts.tv_nsec * 60UL / 1000000000UL;
    return 0;
}

static void snapshot(struct httpd_snap *s, int with_tmpfs)
{
    memset(s, 0, sizeof *s);
    s->hostname = "apple2e";
    s->ticks = 420;
    s->banks_total = 64;
    s->banks_free = 59;
    s->procs = 3;
    s->syscalls = 4242;
    s->switches = 77;
    s->requests = httpd_stats.requests;
    s->posts = httpd_stats.posts;
    s->rejects = httpd_stats.rejects;
    if (with_tmpfs) {
        /* A2-1250: production's snapshot fills the guestbook numbers as well
         * as the tmpfs ones, so the loopback page matches the real page and
         * the / vs /status parity test covers both lines. */
        char tiny[2];
        int entries;
        s->tmpfs_dirs = 2;
        s->tmpfs_bytes = 1024;
        httpd_guest_load(tiny, sizeof tiny, &s->guest_bytes, &entries);
        s->guest_files = (unsigned long)entries;
    }
}

/* The guestbook lives in one host file, so GET/POST cross paths exactly as
 * they do through /var/www/guestbook.txt.  HTTPD_GUEST_FULL forces the
 * full-book path (507) without filling the file. */
static const char *guest_path(void)
{
    const char *p = getenv("HTTPD_GUEST_FILE");
    return p && *p ? p : "httpd-loopback-guestbook";
}

int httpd_guest_append(const char *line, int len, char *buf, int cap)
{
    FILE *f;
    int n;
    (void)buf;
    (void)cap;
    if (getenv("HTTPD_GUEST_FULL"))
        return -2;
    f = fopen(guest_path(), "ab");
    if (!f)
        return -1;
    n = (int)fwrite(line, 1, (size_t)len, f);
    fclose(f);
    return n == len ? 0 : -1;
}

int httpd_guest_load(char *buf, int cap, unsigned long *bytes, int *entries)
{
    FILE *f = fopen(guest_path(), "rb");
    int n = 0, c, e = 0, have = 0;

    *bytes = 0;
    *entries = 0;
    if (!f)
        return 0;
    while ((c = fgetc(f)) != EOF) {
        (*bytes)++;
        if (c == '\n')
            e++;
        if (have < cap - 1)
            buf[have++] = (char)c;
        else {
            memmove(buf, buf + 1, (size_t)(cap - 2));
            buf[cap - 2] = (char)c;
        }
    }
    fclose(f);
    buf[have] = '\0';
    *entries = e;
    n = have;
    return n;
}

static void net_set_conn(unsigned id) { selected = (int)id; }
static int net_accept(unsigned id)
{
    int fd;
    assert(fcntl(id, F_GETFL) & O_NONBLOCK);
    fd = accept(id, NULL, NULL);
    if (fd >= 0)
        ++opened;
    return fd;
}
static int net_read(void *buf, unsigned n)
{
    assert(fcntl(selected, F_GETFL) & O_NONBLOCK);
    return read(selected, buf, n > 13 ? 13 : n);
}
static int net_write(const void *buf, unsigned n)
{
    assert(fcntl(selected, F_GETFL) & O_NONBLOCK);
    if (++writes % 7 == 0) {
        ++retries;
        errno = EAGAIN;
        return -1;
    }
    return write(selected, buf, n > 37 ? 37 : n);
}
static int net_shutdown_write(void) { return shutdown(selected, SHUT_WR); }
static int net_poll(void)
{
    ++drains;
    /* Defer one FIN so the test detects immediate close after shutdown. */
    if (drains == 1) {
        delayed = selected;
        return 0;
    }
    if (selected == delayed)
        delayed = -1;
    return NET_POLL_FIN;
}
static void net_close(void)
{
    assert(selected != delayed);
    assert(!close(selected));
    ++closed;
}
static void net_listen_close(unsigned id) { assert(!close(id)); }
static void finish(int sig) { (void)sig; stop = 1; }

static int host_poll(struct pollfd *fds, nfds_t n, int ms)
{
    if (stop) {
        errno = EIO;
        return -1;
    }
    return poll(fds, n, ms);
}
#define poll host_poll
#include "../../apps/maux/httpd.c"

int main(int argc, char **argv)
{
    struct sockaddr_in addr = {0};
    socklen_t len = sizeof addr;
    maux_slab_info info;
    int fd;
    char body[4096], head[128];
    struct httpd_snap s;
    int n, h;

    if (argc == 2) {
        int metrics = !strcmp(argv[1], "/metrics");
        /* A2-1250: production fills the tmpfs and guestbook numbers for both /
         * and /status now; only /metrics keeps the cheaper snapshot. */
        int with_tmpfs = !metrics;
        snapshot(&s, with_tmpfs);
        if (!strcmp(argv[1], "/guestbook")) {
            /* A2-1227: one context byte, so only a partial leading line is
             * skipped (same rule as respond()). */
            char book[HTTPD_GUEST_TAIL + 2];
            unsigned long bytes = 0;
            int entries = 0, bl, tn;
            const char *tail;
            bl = httpd_guest_load(book, sizeof book, &bytes, &entries);
            tn = bl > HTTPD_GUEST_TAIL ? HTTPD_GUEST_TAIL : bl;
            tail = book + bl - tn;
            if (bl > HTTPD_GUEST_TAIL && tail[-1] != '\n') {
                while (tn > 0 && *tail != '\n') {
                    tail++;
                    tn--;
                }
                if (tn) {
                    tail++;
                    tn--;
                }
            }
            n = httpd_guest_render(tail, tn, (unsigned long)entries, bytes,
                                   bl > HTTPD_GUEST_TAIL, body, sizeof body);
        } else if (metrics) {
            n = httpd_metrics(&s, body, sizeof body);
        } else {
            n = httpd_index(&s, body, sizeof body);
        }
        h = httpd_head(200, metrics ? "text/plain; version=0.0.4" : "text/html", n, head, sizeof head);
        assert(n > 0 && h > 0);
        fwrite(head, 1, h, stdout);
        fwrite(body, 1, n, stdout);
        return 0;
    }
    snapshot(&s, 0);
    memset(&s, 0xff, sizeof s);
    s.hostname = "apple2e";
    assert(httpd_metrics(&s, body, HTTPD_OUT_MAX - 128) > 0);
    signal(SIGPIPE, SIG_IGN);
    signal(SIGTERM, finish);
    fd = socket(AF_INET, SOCK_STREAM, 0);
    assert(fd >= 0);
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    assert(!bind(fd, (void *)&addr, len));
    assert(!listen(fd, 16));
    assert(!getsockname(fd, (void *)&addr, &len));
    printf("%u\n", ntohs(addr.sin_port));
    fflush(stdout);
    serve(fd, -1, 0, 0);
    assert(stop && !maux_slab_stats(&pool, &info));
    printf("opened=%d closed=%d used=%u peak=%u retries=%d drains=%d\n",
           opened, closed, info.used, info.peak, retries, drains);
    if (!getenv("HTTPD_LOOPBACK_QUIET"))
        assert(opened == closed && !info.used && info.peak == CLIENTS);
    if (!getenv("HTTPD_LOOPBACK_QUIET"))
        assert(retries && drains >= 200);
    return 0;
}
