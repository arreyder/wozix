/* x11_client.c -- libx11-lite transport (A2-666). */
#include "x11_client.h"

#include <stdio.h>
#include <string.h>

#ifdef X11_HOST
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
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

/* A server resource id (Xwayland's id_base is 0x00400000) does not fit a
 * 16-bit `unsigned`, which is what `unsigned` is on the 6502: keep next_id
 * 32-bit. On llvm-mos this typedef fails to compile if next_id ever regresses. */
typedef char x11_id_type_must_be_32_bit[
    (sizeof(((struct x11_conn *)0)->next_id) == 4) ? 1 : -1];

/* A2-1626: printf-free text for clients built with -DX11_NO_PRINTF
 * (a2xterm): snprintf/sprintf pulled the libc print core (~4.3 KiB) into its
 * link, the room its chip resolver needed. Writes a, b, c and (when has_num)
 * the decimal num into out, truncated to cap-1 like snprintf. Other clients
 * keep snprintf (they print anyway, and their images stay byte-identical). */
#ifdef X11_NO_PRINTF
static void x11_cat(char *out, int cap, const char *a, const char *b,
                    const char *c, int has_num, unsigned num)
{
    const char *part[4];
    char d[6], *p = out, *end;
    int i, k = 5;

    if (!out || cap <= 0)
        return;
    end = out + cap - 1;
    d[5] = '\0';
    if (has_num)
        do {
            d[--k] = (char)('0' + num % 10u);
            num /= 10u;
        } while (num && k);
    part[0] = a; part[1] = b; part[2] = c; part[3] = has_num ? d + k : 0;
    for (i = 0; i < 4; i++)
        for (a = part[i]; a && *a && p < end; )
            *p++ = *a++;
    *p = '\0';
}
#define X11_PICK(printf_form, cat_form) cat_form
#else
#define X11_PICK(printf_form, cat_form) printf_form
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
    X11_PICK((sprintf(spec, "tcp://%s:%d", host, port)),
             (x11_cat(spec, (int)sizeof spec, "tcp://", host, ":", 1, (unsigned)port)));
    net_prefer_ksock(1);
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
    if (NET_IS_CHIP(net_get_conn()))
        return -1;                    /* a zero-byte chip read is EOF */
    if (net_status(&st) != 0)
        return -1;
    if (st.avail > 0)
        return 1;
    deadline = 0;
    (void)deadline;
    {
        int p = net_poll();
        if (p < 0)
            return -1;
        if (p & (NET_POLL_HUP | NET_POLL_ERR | NET_POLL_NVAL))
            return -1;      /* a hung-up/errored socket must not spin (A2-678) */
        return 1;
    }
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

/* Consume n bytes without keeping them: a modern Xwayland/Xorg setup reply
 * appends GLX visuals and more after Screen 0, so it can be far larger than
 * the prefix we parse. 256-byte chunks (A2-678: 4x fewer serial round-trips
 * than 64) keep the stack cost low and let any reply size (16 KiB and up)
 * drain with 0 extra RAM. */
static int drain(int fd, int n, int timeout_ms)
{
    unsigned char sink[256];

    while (n > 0) {
        int chunk = n < (int)sizeof sink ? n : (int)sizeof sink;
        if (read_full(fd, sink, chunk, timeout_ms) != chunk)
            return -1;
        n -= chunk;
    }
    return 0;
}

int x11_connect(struct x11_conn *c, const char *display, const char *authname,
                const unsigned char *auth, int authlen, char *err, int errcap)
{
    unsigned char req[256], rep[512];
    char host[64];
    int port = 0, disp = 0, n, hl;

    memset(c, 0, sizeof *c);
    c->fd = -1;
    if (!x11_parse_display(display, host, sizeof host, &disp, &port)) {
        if (err && errcap)
            X11_PICK((snprintf(err, (size_t)errcap, "bad DISPLAY \"%s\"", display ? display : "")),
                     (x11_cat(err, errcap, "bad DISPLAY \"", display ? display : "", "\"", 0, 0)));
        return -1;
    }
    c->fd = tcp_open(host, port);
    if (c->fd < 0) {
        if (err && errcap)
            X11_PICK((snprintf(err, (size_t)errcap, "cannot connect to %s:%d", host, port)),
                     (x11_cat(err, errcap, "cannot connect to ", host, ":", 1, (unsigned)port)));
        return -1;
    }
    n = x11_build_setup(authname, auth, authlen, req, sizeof req);
    if (n < 0 || tcp_write(c->fd, req, n) != n) {
        if (err && errcap)
            X11_PICK((snprintf(err, (size_t)errcap, "cannot send the setup request")), (x11_cat(err, errcap, "cannot send the setup request", 0, 0, 0, 0)));
        tcp_close(c->fd);
        c->fd = -1;
        return -1;
    }
    if (read_full(c->fd, rep, 8, 3000) != 8) {
        if (err && errcap)
            X11_PICK((snprintf(err, (size_t)errcap, "no setup reply")), (x11_cat(err, errcap, "no setup reply", 0, 0, 0, 0)));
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
    {
        /* Keep only the ~512-byte prefix that carries the 40-byte header,
         * the vendor string, the pixmap FORMATs and Screen 0; stream-drain
         * whatever follows (GLX visuals on real servers) in 256-byte chunks. */
        int body = hl;
        int cap = (int)sizeof rep - 8;
        int keep = body < cap ? body : cap;

        if (read_full(c->fd, rep + 8, keep, 3000) != keep) {
            if (err && errcap)
                X11_PICK((snprintf(err, (size_t)errcap, "short setup reply")), (x11_cat(err, errcap, "short setup reply", 0, 0, 0, 0)));
            tcp_close(c->fd);
            c->fd = -1;
            return -1;
        }
        if (body > keep && drain(c->fd, body - keep, 3000) != 0) {
            if (err && errcap)
                X11_PICK((snprintf(err, (size_t)errcap, "short setup reply")), (x11_cat(err, errcap, "short setup reply", 0, 0, 0, 0)));
            tcp_close(c->fd);
            c->fd = -1;
            return -1;
        }
        /* The parser checks the header length against the buffer, so point
         * it at the prefix we kept. A reply that already fits is unchanged. */
        x11_put16(rep + 6, (unsigned)(keep / 4));
        if (!x11_parse_setup(rep, 8 + keep, &c->setup, err, errcap)) {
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

#ifdef X11_HOST
int x11_write_calls;   /* host tests count transport writes (A2-894) */
#endif

int x11_write(struct x11_conn *c, const unsigned char *req, int len)
{
    if (!c || !c->connected || len <= 0)
        return -1;
#ifdef X11_HOST
    x11_write_calls++;
#endif
    return tcp_write(c->fd, req, len) == len ? len : -1;
}

int x11_send_buf(struct x11_conn *c, const unsigned char *req, int len)
{
    if (!c || !req)
        return -1;
    return x11_write(c, req, len);
}

void x11_batch_init(struct x11_batch *b, unsigned char *buf, int cap)
{
    if (!b)
        return;
    b->buf = buf;
    b->cap = cap > 0 ? cap : 0;
    b->len = 0;
    b->count = 0;
}

int x11_batch_add(struct x11_batch *b, const unsigned char *req, int len)
{
    if (!b || !req || len <= 0 || b->len + len > b->cap)
        return -1;
    memcpy(b->buf + b->len, req, (size_t)len);
    b->len += len;
    b->count++;
    return 0;
}

int x11_batch_send(struct x11_conn *c, struct x11_batch *b)
{
    if (!b || b->len <= 0)
        return -1;
    return x11_send_buf(c, b->buf, b->len);   /* one transport write per frame */
}

uint32_t x11_new_id(struct x11_conn *c)
{
    return c->setup.id_base | ((c->next_id++ << 3) & c->setup.id_mask);
}

int x11_read_event(struct x11_conn *c, struct x11_event *ev, int timeout_ms)
{
    unsigned char buf[X11_MAX_EVENT];
    int i;

    if (!c || !c->connected)
        return -1;
#ifdef X11_HOST
    /* A2-1474: the host arm must honor the same timeout-0 contract as the
     * target arm below -- a blocking read would hang the host test.  Only
     * read when POLLIN says a byte is waiting (a bare HUP means EOF, which
     * the read loop would otherwise spin on). */
    if (timeout_ms == 0) {
        struct pollfd p;
        p.fd = c->fd;
        p.events = POLLIN;
        p.revents = 0;
        if (poll(&p, 1, 0) <= 0 || !(p.revents & POLLIN))
            return 0;
    }
#else
    /* A2-1418: timeout 0 means "try once, do not wait".  The frame
     * transport's read is a request/response exchange that blocks for
     * the gateway's reply -- and it is the only place that grants the
     * next credit window, so a gated non-blocking read deadlocks.  Pump
     * the window with one status exchange (net_poll, itself a frame
     * round trip) and only read when data is actually waiting. */
    if (timeout_ms == 0) {
        int p = net_poll();
        if (p < 0)
            return -1;
        if (!(p & NET_POLL_IN))
            return 0;
    }
#endif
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

/* Setup-time replies are read before any events can be generated. */
int x11_keyboard_map(struct x11_conn *c, uint16_t map[256][2])
{
    unsigned char q[8], reply[128];
    unsigned first, count, per, last;
    uint32_t words;

    memset(map, 0, 256u * 2u * sizeof(uint16_t));
    if (c->setup.min_keycode > c->setup.max_keycode)
        return -1;
    /* Narrow the query to keycodes <= 127 when the server range extends
     * past them (A2-1013). The only consumer, a2xterm, translates just
     * the keysyms in xt_key (ASCII/control/BackSpace/Tab/Return/Escape,
     * arrows, Page_Up/Down); on every real evdev/Xwayland/Xorg server
     * those sit at keycodes 9..117, so keycodes 128+ (media keys etc.)
     * would only download dead keysyms at keysyms_per_keycode rates.
     * Entries above the queried range stay zero, as before for
     * keycodes below min_keycode. */
    last = c->setup.max_keycode;
    if (last > 127 && c->setup.min_keycode <= 127)
        last = 127;
    for (first = c->setup.min_keycode; first <= last; first += count) {
        unsigned key = first, column = 0;

        count = last - first + 1;
        if (count > 16)
            count = 16;
        memset(q, 0, sizeof q);
        q[0] = 101;
        q[2] = 2;
        q[4] = (unsigned char)first;
        q[5] = (unsigned char)count;
        if (x11_write(c, q, sizeof q) != sizeof q ||
            read_full(c->fd, reply, 32, 3000) != 32 || reply[0] != 1)
            return -1;
        per = reply[1];
        words = x11_get32(reply + 4);
        if (!per || per > 32 || words != (uint32_t)count * per)
            return -1;

        /* Read whole keysyms in batches. Keep the key/column cursor across
         * batches because the server's row width need not divide 32. */
        while (words) {
            unsigned batch = words > sizeof reply / 4 ? sizeof reply / 4 : (unsigned)words;
            unsigned i;

            if (read_full(c->fd, reply, batch * 4, 3000) != (int)(batch * 4))
                return -1;
            for (i = 0; i < batch; i++) {
                if (column < 2) {
                    uint32_t value = x11_get32(reply + i * 4);
                    if (value <= 0xffffu)
                        map[key][column] = (uint16_t)value;
                }
                if (++column == per) {
                    column = 0;
                    key++;
                }
            }
            words -= batch;
        }
    }
    return 0;
}

/* A2-1256: `name` selects the font ("fixed" keeps the old behavior).
 * OpenFont is 12 fixed bytes plus the name padded to a 4-byte unit, so
 * X11_FONT_NAME_MAX keeps the request inside one 80-byte buffer; the
 * QueryFont reply is then read back into that same buffer, which is
 * what keeps this function's soft-stack frame at the old 80 bytes
 * (check-tool-stack). */
int x11_fixed_font(struct x11_conn *c, uint32_t font, const char *name,
                   unsigned char namelen, unsigned *width,
                   unsigned *height, unsigned *ascent)
{
    unsigned char q[80];
    uint32_t words;
    int extra, len;
    if(!name || !namelen || namelen>X11_FONT_NAME_MAX) return -1;
    len=12+((namelen+3)&~3);
    memset(q,0,(size_t)len); q[0]=45; q[2]=(unsigned char)(len>>2);
    x11_put32(q+4,font); x11_put16(q+8,namelen);
    memcpy(q+12,name,namelen);
    if(x11_write(c,q,len)!=len) return -1;
    memset(q,0,8); q[0]=47; q[2]=2; x11_put32(q+4,font);
    if(x11_write(c,q,8)!=8 || read_full(c->fd,q,60,3000)!=60 || q[0]!=1) return -1;
    words=x11_get32(q+4);
    if(words<7 || words>8000) return -1;
    extra=(int)((words-7)*4);
    if(extra && drain(c->fd,extra,3000)) return -1;
    *width=x11_get16(q+12); *ascent=x11_get16(q+52);
    *height=*ascent+x11_get16(q+54);
    if(!*width || *width>32 || !*height || *height>64 ||
       *ascent>*height || x11_get16(q+28)!=*width) return -1;
    return 0;
}

/* A2-1470: AllocColor (opcode 84, 16 bytes): colormap, RGB16, pad.
 * Reply is 32 bytes with the pixel at offset 8. */
uint32_t x11_alloc_color(struct x11_conn *c, unsigned red, unsigned green, unsigned blue)
{
    unsigned char q[16], reply[32];
    memset(q, 0, sizeof q);
    q[0] = X11_AllocColor;
    q[2] = 4;
    x11_put32(q + 4, c->setup.default_colormap);
    x11_put16(q + 8, red & 0xffffu);
    x11_put16(q + 10, green & 0xffffu);
    x11_put16(q + 12, blue & 0xffffu);
    if (x11_write(c, q, sizeof q) != sizeof q ||
        read_full(c->fd, reply, 32, 3000) != 32 || reply[0] != 1)
        return (uint32_t)-1;
    return x11_get32(reply + 8);
}

void x11_close(struct x11_conn *c)
{
    if (c && c->fd >= 0) {
        tcp_close(c->fd);
        c->fd = -1;
        c->connected = 0;
    }
}
