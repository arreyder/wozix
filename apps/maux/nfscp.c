/* nfscp -- a stateless RFC 1094 NFSv2 client for maux (P6.3).
 *
 *   nfscp [-a] [-t secs] [-p mnt:nfs] host:/export ls [path]
 *   nfscp [-a] [-t secs] [-p mnt:nfs] host:/export cat <path>
 *   nfscp [-a] [-t secs] [-p mnt:nfs] host:/export get <remote> <local>
 *   nfscp [-a] [-t secs] [-p mnt:nfs] host:/export put <local> <remote>
 *
 * The client speaks SunRPC v2 (RFC 1057) with XDR (RFC 1014) over one UDP
 * socket: Portmapper PMAPPROC_GETPORT (UDP 111) unless -p gives the mount and
 * NFS ports, Mount v1 MOUNTPROC_MNT, then NFSv2 LOOKUP/GETATTR/READ/WRITE/
 * CREATE/READDIR. Every request is one datagram; replies are matched by xid
 * and bounds-checked before a byte is used, so a truncated or hostile reply
 * fails closed instead of wandering.
 *
 * The 65C02 build runs over the network chip's UDP sockets (<ksock.h>): a
 * datagram is at most 512 bytes, so READ/WRITE carry NFSCP_IO data bytes and
 * larger files are a loop of offset NFS calls. The serial gateway is TCP-only
 * (no reply-bearing UDP), so nfscp needs W5100/CoGS-style chip sockets and
 * says so when a machine only has the gateway. The host build (-DNFSCP_HOST)
 * uses the same core over POSIX UDP; scripts/test-nfscp.py drives it against
 * a loopback mock under ASan/UBSan.
 *
 * Size: no stdio, no 32-bit division, static buffers (small soft stack).
 * Built with -Oz MAUX_NOSTDIO=1. 0 kernel bytes. */
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>

#ifdef NFSCP_HOST
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <time.h>
#else
#include <ksock.h>
#include <kstat.h>
#include <maux.h>
#endif

#define NFSCP_BUF 512u          /* one chip datagram; nothing bigger is sent */
#define NFSCP_IO 384u           /* file bytes per READ/WRITE RPC (reply fits) */
#define NFSCP_TMO 120ul         /* ticks (60/s) to wait for one reply (2 s) */
#define NFSCP_RETRY 2u          /* extra sends after the first */
#define NFSCP_NAMEMAX 128u
#define NFSCP_FH 32u
#define NFSCP_PMAP 111u
#define NFSCP_ATTRS 68u         /* NFSv2 fattr: 17 words */

#define PROG_PORTMAP 100000ul
#define PROG_MOUNT 100005ul
#define PROG_NFS 100003ul
#define VERS_PORTMAP 2ul
#define VERS_MOUNT 1ul
#define VERS_NFS 2ul
#define PROC_GETPORT 3ul
#define PROC_MNT 1ul
#define PROC_GETATTR 1ul
#define PROC_LOOKUP 4ul
#define PROC_READ 6ul
#define PROC_WRITE 8ul
#define PROC_CREATE 9ul
#define PROC_READDIR 16ul

#define NFST_REG 1u
#define NFST_DIR 2u

static int auth_unix;
static unsigned long tmo_ticks = NFSCP_TMO;
static uint32_t rpc_xid = 0x4e465343ul;         /* "NFSC" */
static unsigned rpc_accept;                     /* accept_stat of the last failure */
static uint32_t nfs_status;                     /* NFS status of the last failure */
static const char *proto_why;                   /* why a reply was malformed */

/* ---- tiny output (no stdio) ---- */

static void outs(int fd, const char *s)
{
    if (s && *s) {
        if (write(fd, s, (unsigned)strlen(s)) < 0)
            return;
    }
}

static const char *why_str(void)
{
    if (proto_why)
        return proto_why;
    switch (nfs_status) {
    case 2:  return "no such file or directory";
    case 13: return "permission denied";
    case 17: return "file exists";
    case 19: return "not a directory";
    case 20: return "is a directory";
    case 28: return "no space left";
    case 30: return "read-only filesystem";
    case 0:  break;
    default: return "nfs error";
    }
    if (rpc_accept)
        return "rpc error";
    if (errno == ETIMEDOUT)
        return "timed out";
    if (errno == EACCES)
        return "permission denied";
    if (errno == ENOENT)
        return "no such file or directory";
    if (errno == ENAMETOOLONG)
        return "name too long";
    if (errno == E2BIG)
        return "request too large";
    if (errno == ENODEV)
        return "no UDP socket (need a network chip, not the serial gateway)";
    if (errno == EIO)
        return "protocol error";
    return "failed";
}

/* ---- XDR, bounds first (RFC 1014) ---- */

struct xb {                             /* writer over the one request buffer */
    unsigned char *b;
    unsigned n, cap;
    int err;
};

static void xb_u32(struct xb *x, uint32_t v)
{
    if (x->err || x->n + 4u > x->cap) {
        x->err = 1;
        return;
    }
    x->b[x->n++] = (unsigned char)(v >> 24);
    x->b[x->n++] = (unsigned char)(v >> 16);
    x->b[x->n++] = (unsigned char)(v >> 8);
    x->b[x->n++] = (unsigned char)v;
}

static void xb_put(struct xb *x, const void *p, unsigned n)
{
    unsigned pad = (n + 3u) & ~3u;

    if (x->err || x->n + pad > x->cap) {
        x->err = 1;
        return;
    }
    if (n)
        memcpy(x->b + x->n, p, n);
    if (pad > n)
        memset(x->b + x->n + n, 0, pad - n);
    x->n += pad;
}

static void xb_data(struct xb *x, const void *p, unsigned n)
{
    xb_u32(x, n);
    xb_put(x, p, n);
}

static void xb_str(struct xb *x, const char *s)
{
    xb_data(x, s, (unsigned)strlen(s));
}

/* A fixed 32-byte NFSv2 file handle: no length word. */
static void xb_fh(struct xb *x, const unsigned char *fh)
{
    xb_put(x, fh, NFSCP_FH);
}

struct xr {                             /* reader: every step bounds-checks */
    const unsigned char *b;
    unsigned n;
};

static int xr_u32(struct xr *r, unsigned cap, uint32_t *v)
{
    if (r->n + 4u > cap)
        return -1;
    *v = ((uint32_t)r->b[r->n] << 24) | ((uint32_t)r->b[r->n + 1] << 16) |
         ((uint32_t)r->b[r->n + 2] << 8) | (uint32_t)r->b[r->n + 3];
    r->n += 4;
    return 0;
}

static int xr_skip(struct xr *r, unsigned cap, unsigned n)
{
    unsigned pad = (n + 3u) & ~3u;

    if (pad > cap - r->n)
        return -1;
    r->n += pad;
    return 0;
}

static int xr_data(struct xr *r, unsigned cap, const unsigned char **p, unsigned *n)
{
    uint32_t len;

    if (xr_u32(r, cap, &len) != 0)
        return -1;
    if (len > cap - r->n)
        return -1;
    *p = r->b + r->n;
    *n = len;
    return xr_skip(r, cap, len);
}

/* ---- transport: one UDP peer; chip sockets on the 65C02, POSIX on the host ---- */

struct tx {
    int fd;
};

static struct tx g_tx = { -1 };

#ifdef NFSCP_HOST
static unsigned pmap_port = NFSCP_PMAP;
#else
#define pmap_port NFSCP_PMAP
#endif

#ifndef NFSCP_HOST
static unsigned long tx_now(void)
{
    struct maux_tickinfo t;

    return maux_tick(&t) ? 0ul : t.ticks;
}
#endif

static int tx_open(const unsigned char *ip, unsigned port)
{
    if (g_tx.fd >= 0)
        close(g_tx.fd);
    g_tx.fd = -1;
#ifdef NFSCP_HOST
    {
        struct sockaddr_in sa;

        memset(&sa, 0, sizeof sa);
        sa.sin_family = AF_INET;
        sa.sin_port = htons((uint16_t)(port & 0xffffu));
        memcpy(&sa.sin_addr, ip, 4);
        g_tx.fd = socket(AF_INET, SOCK_DGRAM, 0);
        if (g_tx.fd < 0)
            return -1;
        if (connect(g_tx.fd, (struct sockaddr *)&sa, sizeof sa) != 0) {
            close(g_tx.fd);
            g_tx.fd = -1;
            return -1;
        }
    }
    return 0;
#else
    g_tx.fd = ksock_open(KSOCK_UDP, ip, port, 0);
    if (g_tx.fd < 0) {
        if (errno == EINVAL)
            errno = ENODEV;
        return -1;
    }
    return 0;
#endif
}

static void tx_close(void)
{
    if (g_tx.fd >= 0)
        close(g_tx.fd);
    g_tx.fd = -1;
}

static int tx_send(const void *buf, unsigned n)
{
#ifdef NFSCP_HOST
    return send(g_tx.fd, buf, n, 0) == (int)n ? 0 : -1;
#else
    return write(g_tx.fd, buf, n) == (int)n ? 0 : -1;
#endif
}

/* One datagram, waiting up to tmo_ticks. -1 with errno when none arrived. */
static int tx_recv(void *buf, unsigned cap)
{
#ifdef NFSCP_HOST
    struct pollfd p;
    int ms = (int)(tmo_ticks * 1000ul / 60ul);
    int r;

    p.fd = g_tx.fd;
    p.events = POLLIN;
    p.revents = 0;
    if (ms <= 0)
        ms = 1;
    r = poll(&p, 1, ms);
    if (r <= 0) {
        if (r == 0)
            errno = ETIMEDOUT;
        return -1;
    }
    return (int)recv(g_tx.fd, buf, cap, 0);
#else
    unsigned long end = tx_now() + tmo_ticks;
    int r;

    for (;;) {
        r = maux_poll((unsigned char)(1u << g_tx.fd), end);
        if (r < 0)
            return -1;
        if (r == 0) {
            errno = ETIMEDOUT;
            return -1;
        }
        r = (int)read(g_tx.fd, buf, cap);
        if (r >= 0 || errno != EAGAIN)
            return r;
    }
#endif
}

/* ---- SunRPC v2 (RFC 1057) ---- */

static unsigned char rbuf[NFSCP_BUF];    /* the one reply buffer */
static unsigned char wbuf[NFSCP_BUF];    /* the one request buffer */
static struct xb rpc;                    /* the request under construction */

static void rpc_cred(void)
{
    if (auth_unix) {
        /* AUTH_UNIX: stamp 0, machine "maux", uid/gid 0, no groups. */
        xb_u32(&rpc, 1);
        xb_u32(&rpc, 24);
        xb_u32(&rpc, 0);
        xb_str(&rpc, "maux");
        xb_u32(&rpc, 0);
        xb_u32(&rpc, 0);
        xb_u32(&rpc, 0);
    } else {
        xb_u32(&rpc, 0);                /* AUTH_NULL */
        xb_u32(&rpc, 0);
    }
}

static uint32_t rpc_begin(uint32_t prog, uint32_t vers, uint32_t proc)
{
    uint32_t xid = ++rpc_xid;

    rpc_accept = 0;
    nfs_status = 0;
    proto_why = 0;
    rpc.b = wbuf;
    rpc.n = 0;
    rpc.cap = NFSCP_BUF;
    rpc.err = 0;
    xb_u32(&rpc, xid);
    xb_u32(&rpc, 0);                    /* CALL */
    xb_u32(&rpc, 2);                    /* RPC version */
    xb_u32(&rpc, prog);
    xb_u32(&rpc, vers);
    xb_u32(&rpc, proc);
    rpc_cred();
    xb_u32(&rpc, 0);                    /* verifier AUTH_NULL */
    xb_u32(&rpc, 0);
    return xid;
}

/* 0 = ours and well-formed; 1 = not ours (keep waiting); -1 = fatal. */
static int rpc_check(const unsigned char *b, unsigned n, uint32_t xid,
                     const unsigned char **pay, unsigned *plen)
{
    struct xr r;
    uint32_t v, vl;

    r.b = b;
    r.n = 0;
    if (xr_u32(&r, n, &v) != 0)
        return 1;                       /* too short to identify */
    if (v != xid)
        return 1;
    if (xr_u32(&r, n, &v) != 0 || v != 1) {
        proto_why = "not a reply";
        return -1;
    }
    if (xr_u32(&r, n, &v) != 0) {
        proto_why = "truncated reply";
        return -1;
    }
    if (v == 1) {                       /* MSG_DENIED */
        errno = EACCES;
        return -1;
    }
    if (v != 0) {
        proto_why = "unknown reply status";
        return -1;
    }
    if (xr_u32(&r, n, &v) != 0 || xr_u32(&r, n, &vl) != 0 ||
        xr_skip(&r, n, vl) != 0) {
        proto_why = "truncated verifier";
        return -1;
    }
    if (xr_u32(&r, n, &v) != 0) {
        proto_why = "truncated accept status";
        return -1;
    }
    rpc_accept = (unsigned)v;
    if (v != 0) {
        errno = EIO;
        return -1;
    }
    *pay = b + r.n;
    *plen = n - r.n;
    return 0;
}

static int rpc_finish(const unsigned char **pay, unsigned *plen)
{
    uint32_t xid = rpc_xid;
    unsigned attempt;

    if (rpc.err) {
        errno = E2BIG;
        return -1;
    }
    for (attempt = 0; attempt <= NFSCP_RETRY; attempt++) {
        int r;

        if (tx_send(wbuf, rpc.n) != 0)
            return -1;
        for (;;) {
            int c;

            r = tx_recv(rbuf, NFSCP_BUF);
            if (r < 0)
                break;                  /* silence: resend */
            c = rpc_check(rbuf, (unsigned)r, xid, pay, plen);
            if (c == 0)
                return 0;
            if (c < 0)
                return -1;              /* our xid, malformed: fatal */
        }
        if (errno != ETIMEDOUT)
            return -1;
    }
    errno = ETIMEDOUT;
    return -1;
}

static int rpc_status(const unsigned char *pay, unsigned plen, struct xr *r)
{
    uint32_t st;

    r->b = pay;
    r->n = 0;
    if (xr_u32(r, plen, &st) != 0) {
        proto_why = "truncated status";
        errno = EIO;
        return -1;
    }
    if (st != 0) {
        nfs_status = st;
        errno = EIO;
        return -1;
    }
    return 0;
}

/* ---- Portmapper + Mount v1 ---- */

static int pmap_getport(const unsigned char *ip, uint32_t prog, uint32_t vers,
                        unsigned *port)
{
    const unsigned char *pay;
    unsigned plen;
    struct xr r;
    uint32_t v;

    if (tx_open(ip, pmap_port) != 0)
        return -1;
    rpc_begin(PROG_PORTMAP, VERS_PORTMAP, PROC_GETPORT);
    xb_u32(&rpc, prog);
    xb_u32(&rpc, vers);
    xb_u32(&rpc, 17);                   /* IPPROTO_UDP */
    xb_u32(&rpc, 0);
    if (rpc_finish(&pay, &plen) != 0)
        return -1;
    r.b = pay;
    r.n = 0;
    if (xr_u32(&r, plen, &v) != 0) {
        proto_why = "truncated port";
        errno = EIO;
        return -1;
    }
    if (v == 0) {
        proto_why = "program not registered";
        errno = ENOENT;
        return -1;
    }
    *port = (unsigned)v;
    return 0;
}

/* MOUNTPROC_MNT (mount v1): fhstatus = status word + 32 fixed handle bytes. */
static int mount_mnt(const unsigned char *ip, unsigned port, const char *dir,
                     unsigned char *fh)
{
    const unsigned char *pay;
    unsigned plen;
    struct xr r;
    uint32_t st;

    if (tx_open(ip, port) != 0)
        return -1;
    rpc_begin(PROG_MOUNT, VERS_MOUNT, PROC_MNT);
    xb_str(&rpc, dir);
    if (rpc_finish(&pay, &plen) != 0)
        return -1;
    r.b = pay;
    r.n = 0;
    if (xr_u32(&r, plen, &st) != 0) {
        proto_why = "truncated mount reply";
        errno = EIO;
        return -1;
    }
    if (st != 0) {
        nfs_status = st;
        errno = EIO;
        return -1;
    }
    if (xr_skip(&r, plen, NFSCP_FH) != 0) {
        proto_why = "short file handle";
        errno = EIO;
        return -1;
    }
    memcpy(fh, pay + 4, NFSCP_FH);
    return 0;
}

/* ---- NFSv2 procedures ---- */

static int nfs_getattr(const unsigned char *fh, uint32_t *type)
{
    const unsigned char *pay;
    unsigned plen;
    struct xr r;

    rpc_begin(PROG_NFS, VERS_NFS, PROC_GETATTR);
    xb_fh(&rpc, fh);
    if (rpc_finish(&pay, &plen) != 0)
        return -1;
    if (rpc_status(pay, plen, &r) != 0)
        return -1;
    if (xr_u32(&r, plen, type) != 0 ||
        xr_skip(&r, plen, NFSCP_ATTRS - 4u) != 0) {
        proto_why = "truncated attributes";
        errno = EIO;
        return -1;
    }
    return 0;
}

static int nfs_lookup(const unsigned char *dir, const char *name,
                      unsigned char *fh)
{
    const unsigned char *pay;
    unsigned plen;
    struct xr r;

    rpc_begin(PROG_NFS, VERS_NFS, PROC_LOOKUP);
    xb_fh(&rpc, dir);
    xb_str(&rpc, name);
    if (rpc_finish(&pay, &plen) != 0)
        return -1;
    if (rpc_status(pay, plen, &r) != 0)
        return -1;
    if (xr_skip(&r, plen, NFSCP_FH) != 0 ||
        xr_skip(&r, plen, NFSCP_ATTRS) != 0) {
        proto_why = "truncated lookup reply";
        errno = EIO;
        return -1;
    }
    memcpy(fh, pay + 4, NFSCP_FH);
    return 0;
}

/* READ: reply = status, attributes, count, then count bytes of data padded
 * to four (RFC 1094's data is a fixed-size opaque: no length word). */
static int nfs_read(const unsigned char *fh, uint32_t off,
                    unsigned char *out, unsigned *outn)
{
    const unsigned char *pay;
    unsigned plen, pad;
    struct xr r;
    uint32_t count;

    rpc_begin(PROG_NFS, VERS_NFS, PROC_READ);
    xb_fh(&rpc, fh);
    xb_u32(&rpc, off);
    xb_u32(&rpc, NFSCP_IO);
    xb_u32(&rpc, 0);                    /* totalcount: hint only */
    if (rpc_finish(&pay, &plen) != 0)
        return -1;
    if (rpc_status(pay, plen, &r) != 0)
        return -1;
    if (xr_skip(&r, plen, NFSCP_ATTRS) != 0 || xr_u32(&r, plen, &count) != 0) {
        proto_why = "truncated read reply";
        errno = EIO;
        return -1;
    }
    if (count > NFSCP_IO)
        count = NFSCP_IO;
    if (count > plen - r.n) {
        proto_why = "short read data";
        errno = EIO;
        return -1;
    }
    memcpy(out, r.b + r.n, count);
    pad = (count + 3u) & ~3u;
    if (pad > plen - r.n) {
        proto_why = "short read padding";
        errno = EIO;
        return -1;
    }
    *outn = count;
    return 0;
}

/* WRITE: args = handle, offset, count, then count bytes of data padded to
 * four. Reply = status, attributes. */
static int nfs_write(const unsigned char *fh, uint32_t off,
                     const unsigned char *buf, unsigned n)
{
    const unsigned char *pay;
    unsigned plen;
    struct xr r;

    rpc_begin(PROG_NFS, VERS_NFS, PROC_WRITE);
    xb_fh(&rpc, fh);
    xb_u32(&rpc, off);
    xb_u32(&rpc, n);
    xb_put(&rpc, buf, n);
    if (rpc_finish(&pay, &plen) != 0)
        return -1;
    if (rpc_status(pay, plen, &r) != 0)
        return -1;
    if (xr_skip(&r, plen, NFSCP_ATTRS) != 0) {
        proto_why = "truncated write reply";
        errno = EIO;
        return -1;
    }
    return 0;
}

/* CREATE: args = dir handle, name, sattr. Reply = status, handle, attributes. */
static int nfs_create(const unsigned char *dir, const char *name,
                      unsigned char *fh)
{
    const unsigned char *pay;
    unsigned plen;
    struct xr r;

    rpc_begin(PROG_NFS, VERS_NFS, PROC_CREATE);
    xb_fh(&rpc, dir);
    xb_str(&rpc, name);
    xb_u32(&rpc, 0644);                 /* mode */
    xb_u32(&rpc, 0xfffffffful);         /* uid: do not change */
    xb_u32(&rpc, 0xfffffffful);         /* gid: do not change */
    xb_u32(&rpc, 0);                    /* size */
    if (rpc_finish(&pay, &plen) != 0)
        return -1;
    if (rpc_status(pay, plen, &r) != 0)
        return -1;
    if (xr_skip(&r, plen, NFSCP_FH) != 0 ||
        xr_skip(&r, plen, NFSCP_ATTRS) != 0) {
        proto_why = "truncated create reply";
        errno = EIO;
        return -1;
    }
    memcpy(fh, pay + 4, NFSCP_FH);
    return 0;
}

/* READDIR: one RPC per page. The reply is a linked list of entries, each
 * preceded by value_follows; the terminating value_follows=0 is followed by
 * the RFC 1094 bool eof word. *cookie carries the last entry's cookie into
 * the next call, and *eof is set from that word so a directory larger than
 * one datagram is read page by page. */
static int nfs_readdir(const unsigned char *fh, uint32_t *cookie, int *eof)
{
    const unsigned char *pay;
    unsigned plen;
    struct xr r;

    rpc_begin(PROG_NFS, VERS_NFS, PROC_READDIR);
    xb_fh(&rpc, fh);
    xb_u32(&rpc, *cookie);
    xb_u32(&rpc, NFSCP_IO);
    if (rpc_finish(&pay, &plen) != 0)
        return -1;
    if (rpc_status(pay, plen, &r) != 0)
        return -1;
    for (;;) {
        uint32_t has, id, ck;
        const unsigned char *name;
        unsigned nlen;

        if (xr_u32(&r, plen, &has) != 0) {
            proto_why = "truncated directory list";
            errno = EIO;
            return -1;
        }
        if (!has) {
            uint32_t done;

            if (xr_u32(&r, plen, &done) != 0) {
                proto_why = "truncated directory list";
                errno = EIO;
                return -1;
            }
            *eof = done != 0;
            return 0;
        }
        if (xr_u32(&r, plen, &id) != 0 || xr_data(&r, plen, &name, &nlen) != 0 ||
            xr_u32(&r, plen, &ck) != 0) {
            proto_why = "truncated directory entry";
            errno = EIO;
            return -1;
        }
        if (write(1, name, nlen) != (int)nlen || write(1, "\n", 1) != 1)
            return -1;
        *cookie = ck;
    }
    return 0;
}

/* ---- paths ---- */

/* Walk `path` under `root`. With last == 0 the handle of the final object
 * comes back in `out`; with last != 0 walking stops at the last component,
 * whose name is copied to `last` and whose parent handle to `out`. */
static int walk_path(const unsigned char *root, const char *path,
                     unsigned char *out, char *last, unsigned lastcap)
{
    unsigned char cur[NFSCP_FH], nxt[NFSCP_FH];
    char comp[NFSCP_NAMEMAX + 1];

    memcpy(cur, root, NFSCP_FH);
    while (*path == '/')
        path++;
    for (;;) {
        unsigned n = 0;

        while (path[n] && path[n] != '/') {
            if (n >= NFSCP_NAMEMAX) {
                errno = ENAMETOOLONG;
                return -1;
            }
            comp[n] = path[n];
            n++;
        }
        comp[n] = '\0';
        path += n;
        while (*path == '/')
            path++;
        if (n == 0) {                   /* "" or "/" */
            if (last) {
                errno = EINVAL;
                return -1;
            }
            memcpy(out, cur, NFSCP_FH);
            return 0;
        }
        if ((n == 1 && comp[0] == '.') ||
            (n == 2 && comp[0] == '.' && comp[1] == '.')) {
            errno = EINVAL;
            return -1;
        }
        if (last && *path == '\0') {
            if (n >= lastcap) {
                errno = ENAMETOOLONG;
                return -1;
            }
            memcpy(last, comp, n + 1);
            memcpy(out, cur, NFSCP_FH);
            return 0;
        }
        if (nfs_lookup(cur, comp, nxt) != 0)
            return -1;
        memcpy(cur, nxt, NFSCP_FH);
    }
}

/* ---- commands ---- */

static unsigned char iobuf[NFSCP_IO];

/* cat/get: copy the file, a bounded READ at a time. */
static int copy_out(const unsigned char *fh, int outfd)
{
    uint32_t off = 0;
    unsigned long guard = 0;

    for (;;) {
        unsigned n = 0;

        if (nfs_read(fh, off, iobuf, &n) != 0)
            return -1;
        if (n == 0)
            return 0;
        if (write(outfd, iobuf, n) != (int)n)
            return -1;
        off += n;
        if (++guard > 0x100000ul) {
            proto_why = "file too large";
            errno = EIO;
            return -1;
        }
    }
}

/* ---- argument parsing ---- */

static int parse_u32(const char *s, uint32_t max, uint32_t *out)
{
    uint32_t v = 0;
    int any = 0;

    while (*s >= '0' && *s <= '9') {
        v = v * 10u + (uint32_t)(*s - '0');
        if (v > max)
            return -1;
        s++;
        any = 1;
    }
    if (!any || *s)
        return -1;
    *out = v;
    return 0;
}

static int parse_ip4(const char *s, unsigned char *ip)
{
    int i;

    for (i = 0; i < 4; i++) {
        unsigned v = 0;
        int d = 0;

        while (*s >= '0' && *s <= '9') {
            v = v * 10u + (unsigned)(*s - '0');
            if (v > 255u)
                return -1;
            s++;
            d++;
        }
        if (!d)
            return -1;
        ip[i] = (unsigned char)v;
        if (i < 3) {
            if (*s != '.')
                return -1;
            s++;
        }
    }
    return *s ? -1 : 0;
}

static void usage(void)
{
    outs(2, "usage: nfscp [-a] [-t secs] [-p mnt:nfs] host:/export "
            "{ls [path]|cat <path>|get <remote> <local>|put <local> <remote>}\n");
}

int main(int argc, char **argv)
{
    unsigned char ip[4], root[NFSCP_FH];
    unsigned mnt_port = 0, nfs_port = 0;
    int have_ports = 0;
    int i = 1;
    const char *target, *cmd, *a1 = 0, *a2 = 0;
    const char *export;
    char *colon;
    const unsigned char *fh = root;
    const char *why = 0;

    for (; i < argc && argv[i][0] == '-' && argv[i][1]; i++) {
        const char *o = argv[i];

        if (strcmp(o, "-a") == 0)
            auth_unix = 1;
        else if (strcmp(o, "--help") == 0 || strcmp(o, "-h") == 0) {
            usage();
            return 0;
        } else if (strcmp(o, "-t") == 0) {
            uint32_t secs;

            if (i + 1 >= argc || parse_u32(argv[++i], 600, &secs) != 0 || secs < 1) {
                usage();
                return 2;
            }
            tmo_ticks = (unsigned long)secs * 60ul;
        } else if (strcmp(o, "-p") == 0) {
            char *c;
            uint32_t m, n;

            if (i + 1 >= argc)
                goto bad;
            c = strchr(argv[++i], ':');
            if (!c)
                goto bad;
            *c = '\0';
            if (parse_u32(argv[i], 65535, &m) != 0 || m < 1 ||
                parse_u32(c + 1, 65535, &n) != 0 || n < 1)
                goto bad;
            mnt_port = (unsigned)m;
            nfs_port = (unsigned)n;
            have_ports = 1;
        } else {
            goto bad;
        }
    }
    if (argc - i < 2)
        goto bad;
    target = argv[i++];
    cmd = argv[i++];
    if (argc - i > 2)
        goto bad;
    if (argc - i > 0)
        a1 = argv[i++];
    if (argc - i > 0)
        a2 = argv[i++];

    colon = strchr(target, ':');
    if (!colon)
        goto bad;
    *colon = '\0';
    export = colon + 1;
    if (*export != '/' || parse_ip4(target, ip) != 0) {
        outs(2, "nfscp: target must be dotted-IPv4:/export\n");
        return 2;
    }

    if (have_ports) {
        if (tx_open(ip, mnt_port) != 0) {
            why = "mount port";
            goto netfail;
        }
    } else {
#ifdef NFSCP_HOST
        {
            const char *e = getenv("NFSCP_PMAP_PORT");
            uint32_t v;

            if (e && parse_u32(e, 65535, &v) == 0 && v >= 1)
                pmap_port = (unsigned)v;
        }
#endif
        if (pmap_getport(ip, PROG_MOUNT, VERS_MOUNT, &mnt_port) != 0) {
            why = "portmapper (mount)";
            goto netfail;
        }
        if (pmap_getport(ip, PROG_NFS, VERS_NFS, &nfs_port) != 0) {
            why = "portmapper (nfs)";
            goto netfail;
        }
    }

    if (mount_mnt(ip, mnt_port, export, root) != 0) {
        why = "mount";
        goto netfail;
    }
    if (tx_open(ip, nfs_port) != 0) {
        why = "nfs port";
        goto netfail;
    }

    if (strcmp(cmd, "ls") == 0) {
        unsigned char dirfh[NFSCP_FH];
        uint32_t cookie = 0;
        int eof = 0;
        unsigned long guard = 0;

        if (walk_path(root, a1 ? a1 : "/", dirfh, 0, 0) != 0) {
            why = a1 ? a1 : "/";
            goto fail;
        }
        {
            uint32_t type = 0;

            if (nfs_getattr(dirfh, &type) != 0) {
                why = a1 ? a1 : "/";
                goto fail;
            }
            if (type != NFST_DIR) {
                nfs_status = 19;
                why = a1 ? a1 : "/";
                goto fail;
            }
        }
        fh = dirfh;
        while (!eof) {
            uint32_t before = cookie;

            if (nfs_readdir(fh, &cookie, &eof) != 0) {
                why = "readdir";
                goto fail;
            }
            if (!eof && cookie == before) {
                proto_why = "directory made no progress";
                errno = EIO;
                why = "readdir";
                goto fail;
            }
            if (++guard > 0x10000ul) {
                proto_why = "directory too large";
                errno = EIO;
                why = "readdir";
                goto fail;
            }
        }
    } else if (strcmp(cmd, "cat") == 0) {
        unsigned char f[NFSCP_FH];

        if (!a1) {
            usage();
            return 2;
        }
        if (walk_path(root, a1, f, 0, 0) != 0) {
            why = a1;
            goto fail;
        }
        if (copy_out(f, 1) != 0) {
            why = a1;
            goto fail;
        }
    } else if (strcmp(cmd, "get") == 0) {
        unsigned char f[NFSCP_FH];
        int outfd;

        if (!a1 || !a2) {
            usage();
            return 2;
        }
        if (walk_path(root, a1, f, 0, 0) != 0) {
            why = a1;
            goto fail;
        }
        outfd = open(a2, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (outfd < 0) {
            why = a2;
            goto fail;
        }
        if (copy_out(f, outfd) != 0) {
            close(outfd);
            why = a1;
            goto fail;
        }
        close(outfd);
    } else if (strcmp(cmd, "put") == 0) {
        unsigned char dirfh[NFSCP_FH], f[NFSCP_FH];
        char name[NFSCP_NAMEMAX + 1];
        int infd;
        uint32_t off = 0;

        if (!a1 || !a2) {
            usage();
            return 2;
        }
        if (walk_path(root, a2, dirfh, name, sizeof name) != 0) {
            why = a2;
            goto fail;
        }
        if (nfs_create(dirfh, name, f) != 0) {
            if (nfs_status != 17) {     /* EEXIST: an existing file is fine */
                why = a2;
                goto fail;
            }
            nfs_status = 0;
            if (nfs_lookup(dirfh, name, f) != 0) {
                why = a2;
                goto fail;
            }
        }
        infd = open(a1, O_RDONLY);
        if (infd < 0) {
            why = a1;
            goto fail;
        }
        for (;;) {
            int n = (int)read(infd, iobuf, NFSCP_IO);

            if (n < 0) {
                close(infd);
                why = a1;
                goto fail;
            }
            if (n == 0)
                break;
            if (nfs_write(f, off, iobuf, (unsigned)n) != 0) {
                close(infd);
                why = a2;
                goto fail;
            }
            off += (uint32_t)n;
        }
        close(infd);
    } else {
        usage();
        return 2;
    }

    tx_close();
    return 0;

netfail:
    outs(2, "nfscp: ");
    outs(2, why ? why : "network");
    outs(2, ": ");
    outs(2, why_str());
    outs(2, "\n");
    tx_close();
    return 1;

fail:
    outs(2, "nfscp: ");
    outs(2, why ? why : cmd);
    outs(2, ": ");
    outs(2, why_str());
    outs(2, "\n");
    tx_close();
    return 1;

bad:
    usage();
    return 2;
}
