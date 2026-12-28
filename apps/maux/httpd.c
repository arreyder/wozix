/* httpd -- a tiny HTTP/1.0 server for maux (A2-670).
 *
 *   httpd              inetd-style handler: serve the connection the gateway
 *                      has selected for this process (net_get_conn)
 *   httpd -p <port>    standalone: three concurrent clients, using chip sockets
 *                      when available or the serial gateway otherwise
 *       --direct       require chip sockets
 *       --netd         use the serial gateway
 *       -r <dir>       also serve files under dir
 *       -n <count>     exit after count connections
 *
 * GET /        the live status page ("Served by a 1983 Apple IIe (Wozix)")
 * GET /metrics Prometheus text exposition format
 * Other paths serve files under -r, when configured and present.
 * Each client uses one slab slot for request and response bytes.
 */

#include <fcntl.h>
#include <errno.h>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#include <poll.h>
#include "slab.h"
#ifndef HTTPD_HOST
#include <ksock.h>
#include <kstat.h>
#include <maux.h>
#include <net.h>
#include <tinyfmt.h>
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "httpd_core.h"

/* A2-1073: zero-page promotions (a2zp-advisor). The SDK crt0 zeroes .zp.bss,
 * so these keep their .bss semantics; clang-only so HTTPD_HOST builds are
 * unchanged. */
#if defined(__clang__)
#define HTTPD_ZP __attribute__((section(".zp.bss")))
#else
#define HTTPD_ZP
#endif

/* A2-1075: the LC overlay budget shrank the request slot to 1,792 bytes. */
#define HTTPD_REQ_MAX 1792
/* One slot covers the request cap and either complete response (metrics at
 * maximum counters is 1,626 B, so 1,792 leaves what the arena has room for).
 * The loopback gate checks the formatter at those maximum counters. */
#define HTTPD_OUT_MAX 1792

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

/* The guestbook's file (A2-1075): a small, line-oriented text file on the
 * persistent Minix volume.  Appends are a bounded read-rewrite with O_TRUNC,
 * not O_APPEND or lseek: the kernel's seek family has no VFS arm (netd.c
 * documents the daemons O_APPEND killed), so a fresh fd written from offset 0
 * is the only safe way to grow it.  The rate and size caps bound the work. */
#define GUESTBOOK_FILE "/var/www/guestbook.txt"

/* The whole file, but only the last cap-1 bytes of it in buf (counts are of
 * the whole file).  A single forward pass, no seek: the kernel has no VFS
 * seek arm. */
HTTPD_LC int httpd_guest_load(char *buf, int cap, unsigned long *bytes, int *entries)
{
    int fd = open(GUESTBOOK_FILE, O_RDONLY), n, i, e = 0, have = 0;
    unsigned long total = 0;
    char chunk[64];

    *bytes = 0;
    *entries = 0;
    if (fd < 0)
        return 0;
    while ((n = read(fd, chunk, sizeof chunk)) > 0) {
        total += (unsigned long)n;
        for (i = 0; i < n; i++)
            if (chunk[i] == '\n')
                e++;
        if (have + n > cap - 1) {
            int drop = have + n - (cap - 1), k;
            for (k = 0; k < have - drop; k++)
                buf[k] = buf[k + drop];
            have -= drop;
        }
        for (i = 0; i < n; i++)
            buf[have + i] = chunk[i];
        have += n;
    }
    close(fd);
    buf[have] = '\0';
    *bytes = total;
    *entries = e;
    return have;
}

/* Read the whole book (bounded by buf) and write it back with the new line,
 * from a fresh fd at offset 0: no O_APPEND and no lseek, which the kernel's
 * VFS does not support (see netd.c).  buf is the caller's scratch (the
 * response buffer, free until the reply is built). */
HTTPD_LC int httpd_guest_append(const char *line, int len, char *buf, int cap)
{
    int fd, n = 0, e;

    if (len <= 0 || len > HTTPD_LINE_MAX || len > cap)
        return -1;
    if (cap > HTTPD_GUEST_MAX)
        cap = HTTPD_GUEST_MAX;
    fd = open(GUESTBOOK_FILE, O_RDONLY);
    if (fd >= 0) {
        n = read(fd, buf, (unsigned)cap);
        close(fd);
        if (n < 0)
            return -1;
    }
    if (n + len > cap)
        return -2;
    for (e = 0; e < len; e++)
        buf[n + e] = line[e];
    n += len;
    fd = open(GUESTBOOK_FILE, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fd < 0)
        return -1;
    e = write(fd, buf, (unsigned)n);
    close(fd);
    return e == n ? 0 : -1;
}

/* Files and bytes under one tmpfs directory, bounded at 48 entries. */
/* Bank-58 tmpfs stats without a directory walk: walking /tmp pulls the
 * whole dir.o/readdir/malloc chain into the overlay (~4 KiB, A2-1075), so the
 * page reports what the tmpfs itself computes -- each mounted directory's
 * live block size (dispatch.c dir_size: 512 B per 13 names, so it moves with
 * the file count) -- plus the persistent Minix volume's free space for the
 * guestbook.  The tmpfs has no stats syscall; this is its live accounting. */
static HTTPD_LC void tmpfs_stats(struct httpd_snap *s)
{
    struct stat st;

    if (stat("/tmp", &st) == 0) {
        s->tmpfs_dirs++;
        s->tmpfs_bytes += (unsigned long)st.st_size;
    }
    if (stat("/var/run", &st) == 0) {
        s->tmpfs_dirs++;
        s->tmpfs_bytes += (unsigned long)st.st_size;
    }
}

static HTTPD_LC void snapshot(struct httpd_snap *s, int with_tmpfs)
{
    struct maux_kstat_sys k;
    struct maux_kstat_proc p;
    unsigned char slot;
    unsigned irqs = 0, over = 0, drops = 0;
    unsigned i;

    for (i = 0; i < sizeof *s; i++)
        ((char *)s)[i] = 0;
    s->hostname = host_name();
    if (maux_kstat_sys(&k) == 0) {
        s->ticks = k.ticks;
        s->banks_total = k.banks_total;
        s->banks_free = k.banks_free;
        s->syscalls = k.syscalls;
        s->switches = k.switches;
        s->spawns = k.spawns;
        s->forks = k.forks;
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
    s->requests = httpd_stats.requests;
    s->posts = httpd_stats.posts;
    s->rejects = httpd_stats.rejects;
    if (with_tmpfs) {
        char tiny[2];
        int entries;
        tmpfs_stats(s);
        httpd_guest_load(tiny, sizeof tiny, &s->guest_bytes, &entries);
        s->guest_files = (unsigned long)entries;
    }
}

#endif

/* The gateway has connection IDs rather than Unix socket FDs. Select the
 * ID immediately before each exchange. Poll/fcntl take NET_FD(id). */
#define CLIENTS 3
#ifndef HTTPD_IDLE
#define HTTPD_IDLE (15UL * 60)
#define HTTPD_LIMIT (300UL * 60)
#endif

enum phase { READING, PREPARING, WRITING, DRAINING };
struct client {
    int fd, file;
    long left;
    unsigned long started, progress;
    enum phase phase;
    int len, sent, need;      /* need: the body end a POST is waiting for */
    char buf[HTTPD_OUT_MAX];  /* headers, then the formatted response */
};

static struct {
    struct client slots[CLIENTS];
    unsigned char links[CLIENTS];
} arena;
static HTTPD_ZP maux_slab pool;          /* A2-1073: 40 abs refs through &pool */
static HTTPD_ZP struct client *active[CLIENTS];   /* A2-1073: 12 refs, indexed */

static HTTPD_ZP const char *docroot;     /* A2-1073: 4 refs */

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

    if (!docroot || strlen(docroot) + strlen(path) >= sizeof name) {
        errno = ENOENT;
        return -1;
    }
    strcpy(name, docroot);
    strcat(name, path);
    if (stat(name, &st) < 0)
        return -1;
    if (!S_ISREG(st.st_mode)) {
        errno = ENOENT;
        return -1;
    }
    fd = open(name, O_RDONLY);
    *size = fd < 0 ? 0 : (long)st.st_size;
    return fd;
}

/* The kernel allocates only fds 3–7 and reports EINVAL when they are full.
 * Count the chip listener, accepted sockets and open files before stat/open or polling for another accept. */
static int direct_fd_room(void)
{
    int i, used = 1;
    for (i = 0; i < CLIENTS; ++i)
        if (active[i])
            used += 1 + (active[i]->file >= 0);
    return used < 5;
}

static int respond(struct client *c, int code, int direct, unsigned long now)
{
    static struct httpd_req r;
    struct httpd_snap s;
    /* A2-1227: name/msg are write-only decode outputs (httpd_form_decode
     * NUL-terminates them on success, and a failure returns before either is
     * read), so their zero-init was dead code against the $BE00 ceiling. */
    char name[HTTPD_NAME_MAX], msg[HTTPD_MSG_MAX], line[HTTPD_LINE_MAX] = {0};
    char *buf = c->buf;
    const char *type = "text/html";
    int n, h, post = 0;

    memset(&r, 0, sizeof r);
    if (!code)
        code = httpd_parse(buf, c->len, &r);
    if (!code && r.body_len < 0)
        code = HTTPD_BADREQ;
    if (!code && !strcmp(r.method, "POST")) {
        if (!r.body_off)
            return 0;                   /* the head is still arriving */
        if (r.body_len > HTTPD_POST_MAX || r.body_off + r.body_len > HTTPD_REQ_MAX)
            code = HTTPD_TOOBIG;
        else if (c->len < r.body_off + r.body_len) {
            c->need = r.body_off + r.body_len;  /* wait for the rest */
            return 0;
        }
    }
    if (!code)
        code = httpd_route(r.path);
    if (code == HTTPD_OK && !strcmp(r.method, "POST")) {
        if (strcmp(r.path, "/guestbook")) {
            code = HTTPD_METHOD;
        } else if (!r.form_type) {
            code = HTTPD_CTYPE;
        } else if (!r.body_len) {
            code = HTTPD_BADREQ;
        } else {
            int ln = 0, err;
            post = 1;
            err = httpd_form_decode(buf + r.body_off, r.body_len, name, sizeof name,
                                    msg, sizeof msg, line, sizeof line, &ln);
            if (!err && !httpd_rate_allow(&httpd_stats.rate, now))
                err = HTTPD_TOOMANY;
            if (!err) {
                if (direct && !direct_fd_room())
                    err = HTTPD_BUSY;
                else {
                    int rc = httpd_guest_append(line, ln, buf, HTTPD_OUT_MAX);
                    if (rc == -2)
                        err = HTTPD_FULL;
                    else if (rc < 0)
                        err = HTTPD_ERROR;
                }
            }
            if (err)
                code = err;     /* code stays 200 on success */
        }
    }
    c->need = 0;
    if (code == HTTPD_NOTFOUND && docroot) {
        if (direct && !direct_fd_room()) {
            c->phase = PREPARING;
            return 0;
        }
        c->file = open_file(r.path, &c->left);
        if (c->file < 0 && errno == EMFILE) {
            c->phase = PREPARING;
            return 0;
        }
    }
    if (c->file >= 0)
        code = HTTPD_OK;                /* a served file answers 200 */
    httpd_stats.requests++;
    if (post && code == HTTPD_OK)
        httpd_stats.posts++;
    if (code != HTTPD_OK)
        httpd_stats.rejects++;
    if (c->file >= 0) {
        n = httpd_head(HTTPD_OK, content_type(r.path), c->left, buf, HTTPD_OUT_MAX);
    } else if (code != HTTPD_OK) {
        n = httpd_error(code, buf, HTTPD_OUT_MAX);
    } else {
        char *body = buf + 128;
        if (post) {
            n = httpd_guest_thanks(body, HTTPD_OUT_MAX - 128);
        } else if (!strcmp(r.path, "/metrics")) {
            snapshot(&s, 0);
            type = "text/plain; version=0.0.4";
            n = httpd_metrics(&s, body, HTTPD_OUT_MAX - 128);
        } else if (!strcmp(r.path, "/guestbook")) {
            const char *tail;
            /* A2-1227: one byte of context before the 192-byte tail tells
             * a window that starts on a line boundary from one that starts
             * mid-entry, so only a partial leading line is skipped. */
            char tailbuf[HTTPD_GUEST_TAIL + 2];
            int bl, be = 0, tn;
            unsigned long bytes = 0;
            bl = httpd_guest_load(tailbuf, sizeof tailbuf, &bytes, &be);
            s.guest_bytes = bytes;
            s.guest_files = (unsigned long)be;
            tn = bl > HTTPD_GUEST_TAIL ? HTTPD_GUEST_TAIL : bl;
            tail = tailbuf + bl - tn;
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
            n = httpd_guest_render(tail, tn, (unsigned long)be, bytes,
                                   bl > HTTPD_GUEST_TAIL, body, HTTPD_OUT_MAX - 128);
        } else {
            /* A2-1250: / and /status are the same page (httpd_index) and must
             * show the same tmpfs and guestbook numbers. This call used to be
             * snapshot(&s, !strcmp(r.path, "/status")), so on the physical //e
             * GET / printed "tmpfs 0 dirs, 0" and an empty guestbook line
             * while GET /status was right. Only /metrics keeps the cheaper
             * snapshot, which is why the parameter still exists. */
            snapshot(&s, 1);
            n = httpd_index(&s, body, HTTPD_OUT_MAX - 128);
        }
        if (n <= 0 || n >= HTTPD_OUT_MAX - 128)
            return -1;
        h = httpd_head(code, type, n, buf, 128);
        if (h <= 0 || h >= 128)
            return -1;
        memmove(buf + h, buf + 128, (size_t)n);
        n += h;
    }
    if (n <= 0 || n >= HTTPD_OUT_MAX)
        return -1;
    if (!strcmp(r.method, "HEAD")) {
        char *end;
        buf[n] = '\0';
        end = strstr(buf, "\r\n\r\n");
        if (c->file >= 0) {
            close(c->file);
            c->file = -1;
        }
        if (end)
            n = (int)(end + 4 - buf);
        c->left = 0;
    }
    c->len = n;
    c->phase = WRITING;
    return 0;
}

static void close_client(int fd, int direct)
{
    if (direct) {
        close(fd);
    } else {
        net_set_conn((unsigned)fd);
        net_close();
    }
}

static int poll_fd(int fd, int direct)
{
    return direct ? fd : NET_FD((unsigned)fd);
}

static int add_client(int slot, int fd, int direct, unsigned long now)
{
    struct client *c;
    if (fcntl(poll_fd(fd, direct), F_SETFL, O_NONBLOCK) < 0)
        return -1;
    c = maux_slab_alloc(&pool);
    if (!c)
        return -1;
    active[slot] = c;
    c->fd = fd;
    c->file = -1;
    c->left = 0;
    c->started = c->progress = now;
    c->phase = READING;
    c->len = c->sent = c->need = 0;
    return 0;
}

static void release(int i, int direct)
{
    struct client *c = active[i];
    if (c->file >= 0)
        close(c->file);
    close_client(c->fd, direct);
    active[i] = NULL;
    maux_slab_free(&pool, c);
}

/* One bounded I/O operation per ready client per round. A hard lifetime
 * bounds trickle requests even if each byte arrives before idle expiry. */
static int step(struct client *c, short events, int direct, unsigned long now)
{
    int n, i;
    if (now - c->started >= HTTPD_LIMIT || now - c->progress >= (direct ? 600UL : HTTPD_IDLE) ||
        (events & (POLLERR | POLLNVAL)))
        return -1;
    if (c->phase == PREPARING)
        return respond(c, 0, direct, now);
    if (!direct)
        net_set_conn((unsigned)c->fd);
    if (c->phase == DRAINING) {
        /* CLOSE can discard queued gateway output. poll() doesn't expose
         * NET_POLL_FIN, so ask once per turn without waiting in a loop. */
        n = net_poll();
        return n < 0 || (n & (NET_POLL_FIN | NET_POLL_ERR | NET_POLL_NVAL)) ? -1 : 0;
    }
    if (c->phase == WRITING) {
        if (!(events & POLLOUT))
            return events & POLLHUP ? -1 : 0;
        if (c->sent == c->len && c->left > 0) {
            n = read(c->file, c->buf, c->left < HTTPD_OUT_MAX ?
                     (unsigned)c->left : HTTPD_OUT_MAX);
            if (n <= 0)
                return n < 0 && errno == EINTR ? 0 : -1;
            c->left -= n;
            c->sent = 0;
            c->len = n;
        }
        n = direct ? write(c->fd, c->buf + c->sent, (unsigned)(c->len - c->sent))
                   : net_write(c->buf + c->sent, (unsigned)(c->len - c->sent));
        if (n > 0) {
            c->progress = now;
            c->sent += n;
            if (c->sent == c->len && !c->left) {
                if (direct)
                    return -1;
                if (c->file >= 0) {
                    close(c->file);
                    c->file = -1;
                }
                if (net_shutdown_write() < 0)
                    return -1;
                c->phase = DRAINING;
            }
            return 0;
        }
    } else {
        if (!(events & (POLLIN | POLLHUP)))
            return 0;
        n = direct ? read(c->fd, c->buf + c->len, (unsigned)(HTTPD_REQ_MAX - c->len))
                   : net_read(c->buf + c->len, (unsigned)(HTTPD_REQ_MAX - c->len));
        if (n > 0) {
            c->progress = now;
            i = c->len;
            c->len += n;
            for (; i < c->len; ++i) {
                if (c->buf[i] == '\n' &&
                    ((i && c->buf[i-1] == '\n') ||
                     (i >= 3 && !memcmp(c->buf + i - 3, "\r\n\r\n", 4))))
                    return respond(c, 0, direct, now);
            }
            if (c->need && c->len >= c->need)
                return respond(c, 0, direct, now);
            return c->len == HTTPD_REQ_MAX ? respond(c, HTTPD_BADREQ, direct, now) : 0;
        }
    }
    return n < 0 && (errno == EAGAIN || errno == EINTR) ? 0 : -1;
}

static int serve(int listener, int inherited, int direct, int count)
{
    struct pollfd fds[CLIENTS + 1];
    struct maux_tickinfo tick;
    int i, slot, fd, accepted = 0, busy, result = 1;

    if (maux_slab_init(&pool, &arena, sizeof arena, sizeof(struct client),
                       _Alignof(struct client)) < 0)
        goto done;
    if (listener >= 0) {
        if (fcntl(poll_fd(listener, direct), F_SETFL, O_NONBLOCK) < 0)
            goto done;
    } else if (maux_tick(&tick) < 0 || add_client(0, inherited, direct, tick.ticks) < 0) {
        close_client(inherited, direct);
        goto done;
    }
    for (;;) {
        slot = -1;
        busy = 0;
        for (i = 0; i < CLIENTS; ++i) {
            struct client *c = active[i];
            if (!c)
                slot = i;
            else
                ++busy;
            fds[i].fd = c && (c->phase == READING || c->phase == WRITING)
                      ? poll_fd(c->fd, direct) : -1;
            fds[i].events = c && c->phase == WRITING ? POLLOUT : POLLIN;
        }
        if (!busy && count && accepted >= count) {
            result = 0;
            break;
        }
        fds[CLIENTS].fd = listener >= 0 && slot >= 0 && (!count || accepted < count)
                        && (!direct || direct_fd_room())
                        ? poll_fd(listener, direct) : -1;
        fds[CLIENTS].events = POLLIN;
        if (poll(fds, CLIENTS + 1, 100) < 0) {
            if (errno == EINTR)
                continue;
            break;
        }
        if (maux_tick(&tick) < 0)
            break;
        for (i = 0; i < CLIENTS; ++i)
            if (active[i] && step(active[i], fds[i].revents, direct, tick.ticks) < 0)
                release(i, direct);
        if (listener < 0 && !active[0]) {
            result = 0;
            break;
        }
        if (fds[CLIENTS].revents & (POLLERR | POLLNVAL | POLLHUP))
            break;
        if (fds[CLIENTS].revents & POLLIN) {
#ifndef HTTPD_HOST
            if (direct)
                fd = ksock_accept(listener);
            else
#endif
            {
                fd = net_accept((unsigned)listener);
                if (!fd)
                    fd = -1;
            }
            if (fd >= 0) {
                if (count)
                    ++accepted;
                if (add_client(slot, fd, direct, tick.ticks) < 0)
                    close_client(fd, direct);
            }
        }
    }
done:
    for (i = 0; i < CLIENTS; ++i)
        if (active[i])
            release(i, direct);
    if (listener >= 0) {
        if (direct)
            close(listener);
        else
            net_listen_close((unsigned)listener);
    }
    return result;
}

#ifndef HTTPD_HOST
enum { AUTO, DIRECT, SERIAL };

int main(int argc, char **argv)
{
    if (argc > 1 && (!strcmp(argv[1], "-h") || !strcmp(argv[1], "--help"))) {
        tf_puts(2, "usage: httpd [-p <port> [--direct|--netd] [-n <count>]] [-r <dir>]\n");
        return 0;
    }
    int i, lfd, count = 0, want = AUTO;
    unsigned port = 0;
    long given;

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-p") == 0 && i + 1 < argc) {
            given = atol(argv[++i]);    /* int is 16 bits: a port need not fit one */
            if (given < 1 || given > 65535L) {
                tf_puts(2, "httpd: no such port: ");
                tf_puts(2, argv[i]);
                tf_nl(2);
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
            tf_puts(2, "usage: httpd [-p <port> [--direct|--netd] [-n <count>]] [-r <dir>]\n");
            return 2;
        }
    }
    if (count < 0)
        return 2;
    if (port) {
        if (want != SERIAL) {
            lfd = ksock_listen(port);
            if (lfd >= 0) {
                tf_puts(1, "httpd listening on ");
                tf_u32(1, port);
                tf_puts(1, " (chip sockets)\n");
                return serve(lfd, -1, 1, count);
            }
            /* no chip, no socket driver, or a kernel without sockets: the gateway */
            if (want == DIRECT || (errno != ENODEV && errno != ENOSYS && errno != EINVAL)) {
                int error = errno;
                tf_puts(2, "httpd: no chip socket for ");
                tf_u32(2, port);
                tf_puts(2, ": errno ");
                tf_i32(2, error);
                tf_nl(2);
                return 1;
            }
        }
        {
            unsigned actual;
            int lid = net_listen(port, &actual);
            if (lid < 0) {
                tf_puts(2, "httpd: cannot listen on ");
                tf_u32(2, port);
                tf_nl(2);
                return 1;
            }
            tf_puts(1, "httpd listening on ");
            tf_u32(1, actual);
            tf_nl(1);
            return serve(lid, -1, 0, count);
        }
    }
    if (net_get_conn() == 0) {
        tf_puts(2, "httpd: no connection (run under inetd, or use -p <port>)\n");
        return 1;
    }
    return serve(-1, (int)net_get_conn(), 0, 0);
}
#endif
