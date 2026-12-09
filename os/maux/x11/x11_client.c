/* x11_client.c -- libx11-lite transport (A2-666). */
#include "x11_client.h"

#include <stdio.h>
#include <string.h>

#ifdef X11_HOST
#define _POSIX_C_SOURCE 200809L
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#else
#include <net.h>
#endif

static int tcp_open(const char *host, int port)
{
#ifdef X11_HOST
    struct sockaddr_in sa;
    int fd;

    fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0)
        return -1;
    memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET;
    sa.sin_port = htons((unsigned short)port);
    if (inet_pton(AF_INET, host, &sa.sin_addr) != 1) {
        close(fd);
        return -1;
    }
    if (connect(fd, (struct sockaddr *)&sa, sizeof sa) != 0) {
        close(fd);
        return -1;
    }
    return fd;
#else
    char spec[64];
    if ((int)strlen(host) + 16 >= (int)sizeof spec)
        return -1;
    sprintf(spec, "tcp://%s:%d", host, port);
    return net_open(spec);
#endif
}

static int tcp_read(int fd, void *buf, int n)
{
#ifdef X11_HOST
    return (int)read(fd, buf, (size_t)n);
#else
    return net_read(buf, (unsigned)n);
#endif
}

static int tcp_write(int fd, const void *buf, int n)
{
#ifdef X11_HOST
    int off = 0;
    while (off < n) {
        ssize_t r = write(fd, (const char *)buf + off, (size_t)(n - off));
        if (r <= 0)
            return -1;
        off += (int)r;
    }
    return n;
#else
    int off = 0;
    while (off < n) {
        int r = net_write((const char *)buf + off, (unsigned)(n - off));
        if (r <= 0)
            return -1;
        off += r;
    }
    return n;
#endif
}

static int tcp_wait(int fd, int timeout_ms, int for_write)
{
#ifdef X11_HOST
    struct pollfd p;
    p.fd = fd;
    p.events = (short)(for_write ? POLLOUT : POLLIN);
    p.revents = 0;
    return poll(&p, 1, timeout_ms) > 0 ? 1 : 0;
#else
    unsigned long deadline;
    struct net_status st;
    (void)timeout_ms;
    if (for_write)
        return 1;
    if (net_status(&st) != 0)
        return -1;
    if (st.avail > 0)
        return 1;
    deadline = 0;
    (void)deadline;
    return net_poll() >= 0 ? 1 : -1;
#endif
}

static void tcp_close(int fd)
{
#ifdef X11_HOST
    close(fd);
#else
    net_close();
    (void)fd;
#endif
}

/* Read exactly n bytes, waiting between reads. */
static int read_full(int fd, unsigned char *buf, int n, int timeout_ms)
{
    int got = 0;
    while (got < n) {
        int r = tcp_read(fd, buf + got, n - got);
        if (r > 0) {
            got += r;
            continue;
        }
        if (r == 0) {
            if (tcp_wait(fd, timeout_ms, 0) == 1)
                continue;
            return -1;
        }
        return -1;
    }
    return n;
}

int x11_connect(struct x11_conn *c, const char *display, const char *authname,
                const unsigned char *auth, int authlen, char *err, int errcap)
{
    unsigned char req[256], rep[512];
    char host[64];
    int port = 0, disp = 0, n, total, hl;

    memset(c, 0, sizeof *c);
    c->fd = -1;
    if (!x11_parse_display(display, host, sizeof host, &disp, &port)) {
        if (err && errcap)
            snprintf(err, (size_t)errcap, "bad DISPLAY \"%s\"", display ? display : "");
        return -1;
    }
    c->fd = tcp_open(host, port);
    if (c->fd < 0) {
        if (err && errcap)
            snprintf(err, (size_t)errcap, "cannot connect to %s:%d", host, port);
        return -1;
    }
    n = x11_build_setup(authname, auth, authlen, req, sizeof req);
    if (n < 0 || tcp_write(c->fd, req, n) != n) {
        if (err && errcap)
            snprintf(err, (size_t)errcap, "cannot send the setup request");
        tcp_close(c->fd);
        c->fd = -1;
        return -1;
    }
    if (read_full(c->fd, rep, 8, 3000) != 8) {
        if (err && errcap)
            snprintf(err, (size_t)errcap, "no setup reply");
        tcp_close(c->fd);
        c->fd = -1;
        return -1;
    }
    if (rep[0] != 1) {
        int rlen = (int)x11_get16(rep + 6) * 4;
        if (rlen > 0 && rlen < (int)sizeof rep - 8)
            (void)read_full(c->fd, rep + 8, rlen, 3000);
        if (err && errcap) {
            int m = rlen < errcap - 1 ? rlen : errcap - 1;
            if (m > 0)
                memcpy(err, rep + 8, (size_t)m);
            err[m > 0 ? m : 0] = '\0';
        }
        tcp_close(c->fd);
        c->fd = -1;
        return -1;
    }
    hl = (int)x11_get16(rep + 6) * 4;
    if (hl < 0 || 8 + hl > (int)sizeof rep) {
        if (err && errcap)
            snprintf(err, (size_t)errcap, "setup reply too large");
        tcp_close(c->fd);
        c->fd = -1;
        return -1;
    }
    total = 8 + hl;
    if (read_full(c->fd, rep + 8, hl, 3000) != hl) {
        if (err && errcap)
            snprintf(err, (size_t)errcap, "short setup reply");
        tcp_close(c->fd);
        c->fd = -1;
        return -1;
    }
    {
        /* The success byte plus the 7-byte prefix are part of the reply the
         * parser expects, so put the whole thing back together. */
        unsigned char full[544];
        if (total > (int)sizeof full)
            total = (int)sizeof full;
        memset(full, 0, sizeof full);
        full[0] = 1;
        x11_put16(full + 2, (unsigned)x11_get16(rep + 2));
        x11_put16(full + 4, (unsigned)x11_get16(rep + 4));
        x11_put16(full + 6, (unsigned)(hl / 4));
        memcpy(full + 8, rep + 8, (size_t)hl);
        if (!x11_parse_setup(full, total, &c->setup, err, errcap)) {
            tcp_close(c->fd);
            c->fd = -1;
            return -1;
        }
    }
    c->screen_w = c->setup.width_px;
    c->screen_h = c->setup.height_px;
    c->next_id = 0;
    c->connected = 1;
    return 0;
}

int x11_write(struct x11_conn *c, const unsigned char *req, int len)
{
    if (!c || !c->connected || len <= 0)
        return -1;
    return tcp_write(c->fd, req, len) == len ? len : -1;
}

int x11_send_buf(struct x11_conn *c, const unsigned char *req, int len)
{
    if (!c || !req)
        return -1;
    return x11_write(c, req, len);
}

unsigned x11_new_id(struct x11_conn *c)
{
    return c->setup.id_base | ((c->next_id++ << 3) & c->setup.id_mask);
}

int x11_read_event(struct x11_conn *c, struct x11_event *ev, int timeout_ms)
{
    unsigned char buf[X11_MAX_EVENT];
    int i;

    if (!c || !c->connected)
        return -1;
    for (;;) {
        int r = tcp_read(c->fd, buf, X11_MAX_EVENT);
        if (r == X11_MAX_EVENT)
            return x11_decode_event(buf, X11_MAX_EVENT, ev) >= 0 ? 1 : -1;
        if (r < 0)
            return -1;
        if (r == 0) {
            int w = tcp_wait(c->fd, timeout_ms, 0);
            if (w == 1)
                continue;
            return w < 0 ? -1 : 0;
        }
        /* A partial event can arrive in pieces; collect the rest. */
        for (i = r; i < X11_MAX_EVENT; i++) {
            int m = tcp_read(c->fd, buf + i, X11_MAX_EVENT - i);
            if (m > 0) {
                i += m - 1;
                continue;
            }
            if (tcp_wait(c->fd, timeout_ms, 0) != 1)
                return 0;
            i--;
        }
        return x11_decode_event(buf, X11_MAX_EVENT, ev) >= 0 ? 1 : -1;
    }
}

void x11_close(struct x11_conn *c)
{
    if (c && c->fd >= 0) {
        tcp_close(c->fd);
        c->fd = -1;
        c->connected = 0;
    }
}
