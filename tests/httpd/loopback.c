/* Run the production state machine against loopback sockets. Constrain
 * reads/writes like the gateway and occasionally return EAGAIN after poll. */
#define _POSIX_C_SOURCE 200809L
#include <arpa/inet.h>
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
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

static void snapshot(struct httpd_snap *s)
{
    memset(s, 0, sizeof *s);
    s->hostname = "apple2e";
    s->ticks = 420;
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

    snapshot(&s);
    if (argc == 2) {
        int metrics = !strcmp(argv[1], "/metrics");
        n = metrics ? httpd_metrics(&s, body, sizeof body) : httpd_index(&s, body, sizeof body);
        h = httpd_head(200, metrics ? "text/plain; version=0.0.4" : "text/html", n, head, sizeof head);
        assert(n > 0 && h > 0);
        fwrite(head, 1, h, stdout);
        fwrite(body, 1, n, stdout);
        return 0;
    }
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
    assert(opened == closed && !info.used && info.peak == CLIENTS);
    assert(retries && drains >= 200);
    return 0;
}
