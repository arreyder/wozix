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
/* The real-time churn gate uses accelerated timeouts (the trickle client
 * relies on the 3 s hard cap).  The synthetic limit regression builds with
 * -DHTTPD_LIMIT_TEST so it exercises the production httpd limits instead. */
#ifndef HTTPD_LIMIT_TEST
#define HTTPD_IDLE 90UL
#define HTTPD_LIMIT 180UL
#endif
#define NET_FD(id) ((int)(id))
#define NET_POLL_FIN 16
#define NET_POLL_ERR 8
#define NET_POLL_NVAL 128

struct maux_tickinfo { unsigned long ticks; };
static int selected, opened, closed, retries, drains;
#ifndef HTTPD_LIMIT_TEST
static int writes;
#endif
static int delayed = -1;
static volatile sig_atomic_t stop;

#ifdef HTTPD_LIMIT_TEST
/* A2-3998: deterministic 8192 B serial-gateway response timing regression. */
#define SYNTH_FRAME 192u
#define SYNTH_CAP 8292u
static unsigned char synth_out[SYNTH_CAP];
static size_t synth_len;
static int synth_count, synth_shutdown, synth_polled;
static int synth_frame_sizes[64];
#endif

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
#ifdef HTTPD_LIMIT_TEST
    unsigned take = n > SYNTH_FRAME ? SYNTH_FRAME : n;
    assert(synth_count < (int)(sizeof synth_frame_sizes / sizeof synth_frame_sizes[0]));
    assert(synth_len + take <= sizeof synth_out);
    memcpy(synth_out + synth_len, buf, take);
    synth_len += take;
    synth_frame_sizes[synth_count++] = (int)take;
    return (int)take;
#else
    assert(fcntl(selected, F_GETFL) & O_NONBLOCK);
    if (++writes % 7 == 0) {
        ++retries;
        errno = EAGAIN;
        return -1;
    }
    return write(selected, buf, n > 37 ? 37 : n);
#endif
}
static int net_shutdown_write(void)
{
#ifdef HTTPD_LIMIT_TEST
    ++synth_shutdown;
    return 0;
#else
    return shutdown(selected, SHUT_WR);
#endif
}
static int net_poll(void)
{
#ifdef HTTPD_LIMIT_TEST
    ++synth_polled;
    return NET_POLL_FIN;
#else
    ++drains;
    /* Defer one FIN so the test detects immediate close after shutdown. */
    if (drains == 1) {
        delayed = selected;
        return 0;
    }
    if (selected == delayed)
        delayed = -1;
    return NET_POLL_FIN;
#endif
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

#ifdef HTTPD_LIMIT_TEST
/* A2-3998: drive the real step()/respond() state machine with a synthetic
 * 60 Hz clock.  The 8192 B file plus 100 B header is 47 frames (192 B max,
 * ending 192,192,192,64).  59 ticks/frame stays under HTTPD_IDLE while the
 * last frame lands past the old 45 s (2700 tick) hard limit. */
static int limit_regression(void)
{
    char dir[] = "/tmp/wozix-3998-httpd-limit-XXXXXX";
    char path[sizeof dir + 16];
    unsigned char body[8192];
    struct client c;
    int fd = -1, i, ok = 1, request_len;
    unsigned long now = 0;

    memset(&c, 0, sizeof c);
    c.file = -1;
    assert(HTTPD_IDLE > 59UL);
    if (!mkdtemp(dir)) {
        perror("mkdtemp");
        return 1;
    }
    if (snprintf(path, sizeof path, "%s/big.bin", dir) >= (int)sizeof path) {
        fprintf(stderr, "limit regression: temp path too long\n");
        ok = 0;
    }
    if (ok) {
        fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
        if (fd < 0) {
            perror("open");
            ok = 0;
        }
    }
    if (ok) {
        for (i = 0; i < (int)sizeof body; ++i)
            body[i] = (unsigned char)(32 + (i * 7 + i / 64) % 95);
        if (write(fd, body, sizeof body) != (ssize_t)sizeof body) {
            perror("write");
            ok = 0;
        }
    }
    if (fd >= 0) {
        close(fd);
        fd = -1;
    }
    if (ok) {
        docroot = dir;
        c.fd = 1;
        c.started = c.progress = 0;
        c.phase = READING;
        request_len = snprintf(c.buf, sizeof c.buf,
                               "GET /big.bin HTTP/1.0\r\nHost: loopback\r\n\r\n");
        if (request_len <= 0 || request_len >= (int)sizeof c.buf) {
            fprintf(stderr, "limit regression: bad request length\n");
            ok = 0;
        } else {
            c.len = request_len;
            if (respond(&c, 0, 0, 0) < 0 || c.phase != WRITING || c.file < 0 ||
                c.left != (long)sizeof body) {
                fprintf(stderr, "limit regression: respond failed\n");
                ok = 0;
            }
        }
    }
    if (ok) {
        for (i = 0; i < 47; ++i) {
            now = (unsigned long)i * 59UL;
            if (step(&c, POLLOUT, 0, now) < 0) {
                fprintf(stderr, "limit regression: FAIL at frame %d (now=%lu, sent %zu/%d bytes)\n",
                        i, now, synth_len, (int)SYNTH_CAP);
                ok = 0;
                break;
            }
        }
    }
    if (ok && (c.phase != DRAINING || c.file >= 0 || synth_shutdown != 1 ||
               synth_len != SYNTH_CAP || synth_count != 47)) {
        fprintf(stderr, "limit regression: FAIL after 47 frames (phase=%d, sent=%zu, frames=%d, shutdown=%d)\n",
                (int)c.phase, synth_len, synth_count, synth_shutdown);
        ok = 0;
    }
    if (ok) {
        for (i = 0; i < synth_count; ++i) {
            int want = i == 0 ? 100 : ((i % 10 == 0 || i == 46) ? 64 : 192);
            if (synth_frame_sizes[i] != want) {
                fprintf(stderr, "limit regression: FAIL frame %d is %d, want %d\n",
                        i, synth_frame_sizes[i], want);
                ok = 0;
                break;
            }
        }
    }
    if (ok && (memcmp(synth_out, "HTTP/1.0 200 OK\r\n", 17) != 0 ||
               memcmp(synth_out + 100, body, sizeof body) != 0)) {
        fprintf(stderr, "limit regression: FAIL response bytes differ\n");
        ok = 0;
    }
    if (ok && (step(&c, 0, 0, now) != -1 || synth_polled != 1)) {
        fprintf(stderr, "limit regression: FAIL DRAINING FIN path\n");
        ok = 0;
    }
    if (c.file >= 0)
        close(c.file);
    if (fd >= 0)
        close(fd);
    unlink(path);
    rmdir(dir);
    if (!ok)
        return 1;
    printf("limit regression: %d frames / %zu bytes through now=%lu (limit=%lu), DRAINING OK\n",
           synth_count, synth_len, now, (unsigned long)HTTPD_LIMIT);
    return 0;
}
#endif

int main(int argc, char **argv)
{
#ifdef HTTPD_LIMIT_TEST
    if (argc == 1)
        return limit_regression();
#endif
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
