/* cc: native maux remote C compiler client (A2CC v1 protocol).
 *
 * Speaks the transport-independent A2CC v1 binary protocol documented in
 * docs/remote-compile-protocol.md over:
 *   - maux SDK net.h TCP (a2netgw / future native sockets),
 *   - file-based request/response streams (--req/--resp), or
 *   - POSIX TCP sockets when built on Linux host (-DCC_HOST) for testing.
 *
 * Features:
 *   - Conventional CLI: cc [--compiler=cc65|llvm-mos] [-O2] [-o out] src.c ...
 *   - Automatic local #include "..." dependency discovery
 *   - Bounded 4 KiB ZX02 block decompression (Agent 2's dmsc/zx02 format)
 *   - Streaming IEEE CRC-32 verification + optional SHA-256 (--verify=sha256)
 *   - Atomic publication with ProDOS BIN ($06) aux=$0800 stamping via MLI
 *
 * Build (maux LLVM-MOS): MAUX_NOSTDIO=1 sdk/maux/bin/mos-maux-clang -Oz -o cc.bin apps/maux/cc.c
 * Build (Linux host):    gcc -O2 -Wall -DCC_HOST -o build/host/cc apps/maux/cc.c
 */

#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#ifdef CC_HOST
#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <stdio.h>
#include <sys/socket.h>
#include <sys/stat.h>
#else
#include <maux.h>
#include <net.h>
#include <time.h>
extern int rename(const char *oldpath, const char *newpath);
#endif

typedef uint8_t  u8;
typedef uint16_t u16;
typedef uint32_t u32;

/* A2CC v1 protocol constants */
#define REC_REQ_META   0x01
#define REC_REQ_FILE   0x02
#define REC_REQ_END    0x03
#define REC_RESP_STAT  0x10
#define REC_RESP_DIAG  0x11
#define REC_RESP_BIN   0x12
#define REC_RESP_MAP   0x13
#define REC_RESP_ASM   0x14
#define REC_RESP_END   0x1F

#define COMP_NONE      0
#define COMP_ZX02_4K   1
#define BLK_RAW        0
#define BLK_ZX02       1
#define BLK_MAX        4096

#define MAX_SRCS       16
#define MAX_WARNS      8
#define MAX_DEFS       16
#define NET_CHUNK      128

/* Static buffers keep heap/stack footprint minimal on 65C02 (~9 KiB total). */
static u8  z_in[BLK_MAX + 16];
/* z_out (4 KiB) is only used during CHUNK_BIN ZX02 decode (lines 913-918),
 * strictly disjoint from metadata assembly (meta_buf) and source/diag I/O
 * (io_buf). Reusing z_out via a union reclaims 1,280 B of BSS for heap. */
static union {
    u8 z_out[BLK_MAX];
    struct {
        char meta_buf[1024];
        u8   io_buf[256];
    } phase;
} cc_buf;
#define z_out    (cc_buf.z_out)
#define meta_buf (cc_buf.phase.meta_buf)
#define io_buf   (cc_buf.phase.io_buf)

/* ---- Minimal zero-stdio output helpers ---- */

static void wr_all(int fd, const void *buf, u16 n)
{
    const u8 *p = (const u8 *)buf;
    while (n) {
        int r = (int)write(fd, p, n);
        if (r <= 0) break;
        p += r;
        n = (u16)(n - (u16)r);
    }
}

static void wr_str(int fd, const char *s)
{
    wr_all(fd, s, (u16)strlen(s));
}

static void wr_u32(int fd, u32 v)
{
    char b[12];
    int i = 0;
    if (!v) { wr_all(fd, "0", 1); return; }
    while (v) { b[i++] = (char)('0' + (v % 10)); v /= 10; }
    while (i--) wr_all(fd, &b[i], 1);
}

static void wr_hex32(int fd, u32 v)
{
    static const char hx[] = "0123456789abcdef";
    char b[8];
    int i;
    for (i = 7; i >= 0; --i) { b[i] = hx[v & 15]; v >>= 4; }
    wr_all(fd, b, 8);
}

/* ---- Streaming IEEE CRC-32 (16-entry nibble table = 64 B) ---- */

static const u32 crc_nib[16] = {
    0x00000000UL, 0x1db71064UL, 0x3b6e20c8UL, 0x26d930acUL,
    0x76dc4190UL, 0x6b6b51f4UL, 0x4db26158UL, 0x5005713cUL,
    0xedb88320UL, 0xf00f9344UL, 0xd6d6a3e8UL, 0xcb61b38cUL,
    0x9b64c2b0UL, 0x86d3d2d4UL, 0xa00ae278UL, 0xbdbdf21cUL
};

static u32 crc32_update(u32 crc, const u8 *p, u16 n)
{
    while (n--) {
        crc ^= *p++;
        crc = (crc >> 4) ^ crc_nib[crc & 15];
        crc = (crc >> 4) ^ crc_nib[crc & 15];
    }
    return crc;
}

/* ---- Optional compact streaming SHA-256 (--verify=sha256) ---- */

static const u32 sha_k[64] = {
    0x428a2f98UL,0x71374491UL,0xb5c0fbcfUL,0xe9b5dba5UL,0x3956c25bUL,0x59f111f1UL,0x923f82a4UL,0xab1c5ed5UL,
    0xd807aa98UL,0x12835b01UL,0x243185beUL,0x550c7dc3UL,0x72be5d74UL,0x80deb1feUL,0x9bdc06a7UL,0xc19bf174UL,
    0xe49b69c1UL,0xefbe4786UL,0x0fc19dc6UL,0x240ca1ccUL,0x2de92c6fUL,0x4a7484aaUL,0x5cb0a9dcUL,0x76f988daUL,
    0x983e5152UL,0xa831c66dUL,0xb00327c8UL,0xbf597fc7UL,0xc6e00bf3UL,0xd5a79147UL,0x06ca6351UL,0x14292967UL,
    0x27b70a85UL,0x2e1b2138UL,0x4d2c6dfcUL,0x53380d13UL,0x650a7354UL,0x766a0abbUL,0x81c2c92eUL,0x92722c85UL,
    0xa2bfe8a1UL,0xa81a664bUL,0xc24b8b70UL,0xc76c51a3UL,0xd192e819UL,0xd6990624UL,0xf40e3585UL,0x106aa070UL,
    0x19a4c116UL,0x1e376c08UL,0x2748774cUL,0x34b0bcb5UL,0x391c0cb3UL,0x4ed8aa4aUL,0x5b9cca4fUL,0x682e6ff3UL,
    0x748f82eeUL,0x78a5636fUL,0x84c87814UL,0x8cc70208UL,0x90befffaUL,0xa4506cebUL,0xbef9a3f7UL,0xc67178f2UL
};

static struct {
    u32 h[8];
    u32 len;
    u8  buf[64];
    u8  blen;
} sha_ctx;

static u32 rotr32(u32 x, u8 n) { return (x >> n) | (x << (32 - n)); }

static void sha256_block(const u8 *b)
{
    static u32 w[64];
    u32 a, bb, c, d, e, f, g, h, t1, t2;
    u8 i;
    for (i = 0; i < 16; ++i) {
        w[i] = ((u32)b[0] << 24) | ((u32)b[1] << 16) | ((u32)b[2] << 8) | b[3];
        b += 4;
    }
    for (i = 16; i < 64; ++i) {
        u32 s0 = rotr32(w[i-15], 7) ^ rotr32(w[i-15], 18) ^ (w[i-15] >> 3);
        u32 s1 = rotr32(w[i-2], 17) ^ rotr32(w[i-2], 19) ^ (w[i-2] >> 10);
        w[i] = w[i-16] + s0 + w[i-7] + s1;
    }
    a = sha_ctx.h[0]; bb = sha_ctx.h[1]; c = sha_ctx.h[2]; d = sha_ctx.h[3];
    e = sha_ctx.h[4]; f  = sha_ctx.h[5]; g = sha_ctx.h[6]; h = sha_ctx.h[7];
    for (i = 0; i < 64; ++i) {
        u32 S1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
        u32 ch = (e & f) ^ ((~e) & g);
        u32 S0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
        u32 mj = (a & bb) ^ (a & c) ^ (bb & c);
        t1 = h + S1 + ch + sha_k[i] + w[i];
        t2 = S0 + mj;
        h = g; g = f; f = e; e = d + t1;
        d = c; c = bb; bb = a; a = t1 + t2;
    }
    sha_ctx.h[0] += a; sha_ctx.h[1] += bb; sha_ctx.h[2] += c; sha_ctx.h[3] += d;
    sha_ctx.h[4] += e; sha_ctx.h[5] += f;  sha_ctx.h[6] += g; sha_ctx.h[7] += h;
}

static void sha256_init(void)
{
    sha_ctx.h[0] = 0x6a09e667UL; sha_ctx.h[1] = 0xbb67ae85UL;
    sha_ctx.h[2] = 0x3c6ef372UL; sha_ctx.h[3] = 0xa54ff53aUL;
    sha_ctx.h[4] = 0x510e527fUL; sha_ctx.h[5] = 0x9b05688cUL;
    sha_ctx.h[6] = 0x1f83d9abUL; sha_ctx.h[7] = 0x5be0cd19UL;
    sha_ctx.len = 0;
    sha_ctx.blen = 0;
}

static void sha256_update(const u8 *p, u16 n)
{
    sha_ctx.len += n;
    while (n--) {
        sha_ctx.buf[sha_ctx.blen++] = *p++;
        if (sha_ctx.blen == 64) {
            sha256_block(sha_ctx.buf);
            sha_ctx.blen = 0;
        }
    }
}

static void sha256_final(u8 out[32])
{
    u32 bits = sha_ctx.len << 3;
    u8 i;
    sha_ctx.buf[sha_ctx.blen++] = 0x80;
    if (sha_ctx.blen > 56) {
        while (sha_ctx.blen < 64) sha_ctx.buf[sha_ctx.blen++] = 0;
        sha256_block(sha_ctx.buf);
        sha_ctx.blen = 0;
    }
    while (sha_ctx.blen < 60) sha_ctx.buf[sha_ctx.blen++] = 0;
    sha_ctx.buf[60] = (u8)(bits >> 24);
    sha_ctx.buf[61] = (u8)(bits >> 16);
    sha_ctx.buf[62] = (u8)(bits >> 8);
    sha_ctx.buf[63] = (u8)bits;
    sha256_block(sha_ctx.buf);
    for (i = 0; i < 8; ++i) {
        out[i*4+0] = (u8)(sha_ctx.h[i] >> 24);
        out[i*4+1] = (u8)(sha_ctx.h[i] >> 16);
        out[i*4+2] = (u8)(sha_ctx.h[i] >> 8);
        out[i*4+3] = (u8)sha_ctx.h[i];
    }
}

/* ---- Bounded ZX02 decoder (matches dmsc/zx02 & Agent 2's zx02b.s) ---- */

static u16 zx_pos, zx_slen;
static u8  zx_bitr;

static int zx_rbyte(const u8 *src)
{
    if (zx_pos >= zx_slen) return -1;
    return src[zx_pos++];
}

static u8 zx_asl(void)
{
    u8 c = (zx_bitr & 0x80) ? 1 : 0;
    zx_bitr = (u8)(zx_bitr << 1);
    return c;
}

static int zx_elias(const u8 *src, u8 init, u8 have_first, u8 first_c)
{
    u8 a = init, c;
    if (have_first) {
        c = first_c;
        while (c) {
            if (zx_bitr == 0x80) return -1;
            a = (u8)((a << 1) | zx_asl());
            c = zx_asl();
            if (zx_bitr == 0) {
                int b = zx_rbyte(src);
                if (b < 0) return -1;
                c = (b & 0x80) ? 1 : 0;
                zx_bitr = (u8)((b << 1) | 1);
            }
        }
        return (int)a;
    }
    for (;;) {
        c = zx_asl();
        if (zx_bitr == 0) {
            int b = zx_rbyte(src);
            if (b < 0) return -1;
            c = (b & 0x80) ? 1 : 0;
            zx_bitr = (u8)((b << 1) | 1);
        }
        if (!c) return (int)a;
        if (zx_bitr == 0x80) return -1;
        a = (u8)((a << 1) | zx_asl());
    }
}

/* Returns decoded byte count on success, or -1 on any bound violation. */
static int zx02_decode(const u8 *src, u16 slen, u8 *dst, u16 max_out)
{
    u16 dpos = 0, off = 1;
    u8 state = 0; /* 0=lit, 1=rep, 2=newoff */
    if (!slen) return -1;
    zx_pos = 0; zx_slen = slen; zx_bitr = 0x80;
    for (;;) {
        if (state == 0) {
            int e = zx_elias(src, 1, 0, 0);
            u16 cnt;
            if (e < 0) return -1;
            cnt = e ? (u16)e : 256;
            if ((u32)dpos + cnt > max_out) return -1;
            while (cnt--) {
                int b = zx_rbyte(src);
                if (b < 0) return -1;
                dst[dpos++] = (u8)b;
            }
            if (zx_bitr == 0x80) return -1;
            state = zx_asl() ? 2 : 1;
        } else if (state == 1) {
            int e = zx_elias(src, 1, 0, 0);
            u16 cnt;
            if (e < 0) return -1;
            cnt = e ? (u16)e : 256;
            if (!off || off > dpos || (u32)dpos + cnt > max_out) return -1;
            while (cnt--) {
                dst[dpos] = dst[dpos - off];
                ++dpos;
            }
            if (zx_bitr == 0x80) return -1;
            state = zx_asl() ? 2 : 0;
        } else {
            int msb = zx_elias(src, 1, 0, 0);
            int raw, x;
            u16 offhi, offlo, cnt;
            if (msb < 0) return -1;
            if (msb == 0) return (int)dpos;
            msb = (msb - 1) & 0xFF;
            offhi = (u16)(msb >> 1);
            raw = zx_rbyte(src);
            if (raw < 0) return -1;
            offlo = (u16)(((msb & 1) << 7) | (raw >> 1));
            off = (u16)(((offhi << 8) | offlo) + 1);
            if (off > dpos) return -1;
            x = zx_elias(src, 1, 1, (u8)(raw & 1));
            if (x < 0) return -1;
            cnt = (u8)(x + 1);
            if (!cnt) cnt = 256;
            if ((u32)dpos + cnt > max_out) return -1;
            while (cnt--) {
                dst[dpos] = dst[dpos - off];
                ++dpos;
            }
            if (zx_bitr == 0x80) return -1;
            state = zx_asl() ? 2 : 0;
        }
    }
}

/* ---- Transport abstraction (TCP via net.h / POSIX, or File) ---- */

enum { TR_TCP = 0, TR_FILE = 1 };

static struct {
    u8   mode;
    u8   window;
    u16  timeout_ticks;
    int  rfd;
    int  wfd;
    const char *server;
    const char *req_file;
    const char *resp_file;
} tr;

#ifdef CC_HOST
static int tcp_dial_host(const char *url)
{
    char host[128], port[16];
    const char *p = url, *colon;
    struct addrinfo hints, *res = 0;
    int fd = -1;
    if (!strncmp(p, "tcp://", 6)) p += 6;
    colon = strrchr(p, ':');
    if (!colon || (size_t)(colon - p) >= sizeof(host) || strlen(colon + 1) >= sizeof(port))
        return -1;
    memcpy(host, p, (size_t)(colon - p));
    host[colon - p] = 0;
    strcpy(port, colon + 1);
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(host, port, &hints, &res) != 0 || !res) return -1;
    fd = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
    if (fd >= 0 && connect(fd, res->ai_addr, res->ai_addrlen) < 0) {
        close(fd); fd = -1;
    }
    freeaddrinfo(res);
    return fd;
}
#endif

static int tr_open_write(void)
{
    if (tr.mode == TR_FILE) {
        tr.wfd = open(tr.req_file, O_WRONLY | O_CREAT | O_TRUNC, 0666);
        if (tr.wfd < 0) return -1;
#ifndef CC_HOST
        maux_set_binary(tr.wfd, 1);
#endif
        return 0;
    }
#ifdef CC_HOST
    tr.wfd = tcp_dial_host(tr.server);
    tr.rfd = tr.wfd;
    return tr.wfd < 0 ? -1 : 0;
#else
    net_set_timeout(tr.timeout_ticks);
    if (tr.window >= 1 && tr.window <= 8)
        net_set_reply_window(tr.window);
    return net_open(tr.server);
#endif
}

static int tr_write(const void *buf, u16 n)
{
    const u8 *p = (const u8 *)buf;
    if (tr.mode == TR_FILE) {
        while (n) {
            int r = (int)write(tr.wfd, p, n);
            if (r <= 0) return -1;
            p += r; n = (u16)(n - (u16)r);
        }
        return 0;
    }
#ifdef CC_HOST
    while (n) {
        int r = (int)write(tr.wfd, p, n);
        if (r <= 0) return -1;
        p += r; n = (u16)(n - (u16)r);
    }
    return 0;
#else
    {
        unsigned last = (unsigned)clock();
        while (n) {
            int fl = net_poll();
            if (fl < 0 || (fl & (NET_POLL_NVAL | NET_POLL_ERR))) return -1;
            if (fl & NET_POLL_OUT) {
                u16 chunk = n > NET_CHUNK ? NET_CHUNK : n;
                int r = net_write(p, chunk);
                if (r < 0) return -1;
                if (r > 0) {
                    p += r; n = (u16)(n - (u16)r);
                    last = (unsigned)clock();
                    continue;
                }
            }
            if ((unsigned)((unsigned)clock() - last) >= tr.timeout_ticks) return -1;
            usleep(16667UL);
        }
        return 0;
    }
#endif
}

static int tr_finish_write(void)
{
    if (tr.mode == TR_FILE) {
        if (tr.wfd >= 0) { close(tr.wfd); tr.wfd = -1; }
        if (!tr.resp_file) return 0;
        tr.rfd = open(tr.resp_file, O_RDONLY);
        if (tr.rfd < 0) return -1;
#ifndef CC_HOST
        maux_set_binary(tr.rfd, 1);
#endif
        return 0;
    }
#ifdef CC_HOST
    return shutdown(tr.wfd, SHUT_WR);
#else
    return net_shutdown_write();
#endif
}

static int tr_read_exact(void *buf, u16 n)
{
    u8 *p = (u8 *)buf;
    if (tr.mode == TR_FILE) {
        while (n) {
            int r = (int)read(tr.rfd, p, n);
            if (r <= 0) return -1;
            p += r; n = (u16)(n - (u16)r);
        }
        return 0;
    }
#ifdef CC_HOST
    while (n) {
        int r = (int)read(tr.rfd, p, n);
        if (r <= 0) return -1;
        p += r; n = (u16)(n - (u16)r);
    }
    return 0;
#else
    {
        unsigned last = (unsigned)clock();
        while (n) {
            int fl = net_poll();
            if (fl < 0 || (fl & NET_POLL_NVAL)) return -1;
            if ((fl & NET_POLL_IN) || (fl & NET_POLL_ERR) || (fl & NET_POLL_HUP)) {
                u16 chunk = n > NET_CHUNK ? NET_CHUNK : n;
                int r = net_read(p, chunk);
                if (r <= 0) return -1;
                p += r; n = (u16)(n - (u16)r);
                last = (unsigned)clock();
                continue;
            }
            if ((unsigned)((unsigned)clock() - last) >= tr.timeout_ticks) return -1;
            usleep(16667UL);
        }
        return 0;
    }
#endif
}

static void tr_close(int ok)
{
    if (tr.mode == TR_FILE) {
        if (tr.wfd >= 0) { close(tr.wfd); tr.wfd = -1; }
        if (tr.rfd >= 0) { close(tr.rfd); tr.rfd = -1; }
        return;
    }
#ifdef CC_HOST
    (void)ok;
    if (tr.wfd >= 0) { close(tr.wfd); tr.wfd = tr.rfd = -1; }
#else
    if (ok) net_close();
    else    net_cancel();
#endif
}

/* ---- Little-endian helpers & A2CC framing ---- */

static u16 get_u16(const u8 *p) { return (u16)p[0] | ((u16)p[1] << 8); }
static u32 get_u32(const u8 *p)
{
    return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) | ((u32)p[3] << 24);
}
static void put_u16(u8 *p, u16 v) { p[0] = (u8)v; p[1] = (u8)(v >> 8); }
static void put_u32(u8 *p, u32 v)
{
    p[0] = (u8)v; p[1] = (u8)(v >> 8); p[2] = (u8)(v >> 16); p[3] = (u8)(v >> 24);
}

static int send_rec_hdr(u8 typ, u32 len)
{
    u8 h[5];
    h[0] = typ;
    put_u32(h + 1, len);
    return tr_write(h, 5);
}

/* ---- Local #include "..." dependency collection ---- */

static char src_paths[MAX_SRCS][64];
static u8   n_srcs;

static int has_src(const char *p)
{
    u8 i;
    for (i = 0; i < n_srcs; ++i)
        if (!strcmp(src_paths[i], p)) return 1;
    return 0;
}

static void add_src(const char *p)
{
    if (n_srcs >= MAX_SRCS || strlen(p) >= 63 || has_src(p)) return;
    strcpy(src_paths[n_srcs++], p);
}

static const char *base_name(const char *p)
{
    const char *s = strrchr(p, '/');
    return s ? s + 1 : p;
}

/* Scan a source/header file for local #include "..." lines and queue them. */
static void scan_includes(const char *path)
{
    static char lbuf[160];
    int fd = open(path, O_RDONLY);
    int n, i;
    u8 llen = 0;
    if (fd < 0) return;
#ifndef CC_HOST
    maux_set_binary(fd, 1);
#endif
    while ((n = (int)read(fd, io_buf, sizeof io_buf)) > 0) {
        for (i = 0; i < n; ++i) {
            char c = (char)(io_buf[i] & 0x7F);
            if (c == '\r' || c == '\n') {
                lbuf[llen] = 0;
                /* Check for "#include \"...\"" */
                {
                    char *q = lbuf;
                    while (*q == ' ' || *q == '\t') ++q;
                    if (*q == '#') {
                        ++q;
                        while (*q == ' ' || *q == '\t') ++q;
                        if (!strncmp(q, "include", 7)) {
                            q += 7;
                            while (*q == ' ' || *q == '\t') ++q;
                            if (*q == '"') {
                                char *e = strchr(++q, '"');
                                if (e && (e - q) > 0 && (e - q) < 60) {
                                    *e = 0;
                                    add_src(q);
                                }
                            }
                        }
                    }
                }
                llen = 0;
            } else if (llen < sizeof(lbuf) - 1) {
                lbuf[llen++] = c;
            }
        }
    }
    close(fd);
}

static long file_size(const char *path)
{
    int fd = open(path, O_RDONLY);
    long tot = 0;
    int n;
    if (fd < 0) return -1;
#ifndef CC_HOST
    maux_set_binary(fd, 1);
#endif
    while ((n = (int)read(fd, io_buf, sizeof io_buf)) > 0) tot += n;
    close(fd);
    return n < 0 ? -1 : tot;
}

static int send_file(const char *path)
{
    const char *wire_name = base_name(path);
    u16 nlen = (u16)strlen(wire_name);
    long sz = file_size(path);
    int fd, n;
    u8 nb[2];
    if (sz < 0) {
        wr_str(2, "cc: cannot read "); wr_str(2, path); wr_str(2, "\n");
        return -1;
    }
    if (send_rec_hdr(REC_REQ_FILE, (u32)2 + nlen + (u32)sz) < 0) return -1;
    put_u16(nb, nlen);
    if (tr_write(nb, 2) < 0) return -1;
    if (tr_write(wire_name, nlen) < 0) return -1;
    fd = open(path, O_RDONLY);
    if (fd < 0) return -1;
#ifndef CC_HOST
    maux_set_binary(fd, 1);
#endif
    while ((n = (int)read(fd, io_buf, sizeof io_buf)) > 0) {
        /* Normalize Apple II high-bit ASCII and CR-only ProDOS text lines. */
        int i;
        for (i = 0; i < n; ++i) {
            u8 b = (u8)(io_buf[i] & 0x7F);
            io_buf[i] = (b == '\r') ? '\n' : b;
        }
        if (tr_write(io_buf, (u16)n) < 0) { close(fd); return -1; }
    }
    close(fd);
    return n < 0 ? -1 : 0;
}

/* ---- ProDOS BIN ($06) aux=$0800 atomic publication ---- */

static int stamp_prodos_bin(const char *path)
{
#ifdef CC_HOST
    return chmod(path, 0755);
#else
    /* Direct ProDOS MLI GET_FILE_INFO ($C4) + SET_FILE_INFO ($C3) via
     * maux_syscall() (same read-modify-write contract as /bin/chtyp). */
    static u8 pbuf[66], g[18];
    u16 len = (u16)strlen(path);
    if (!len || len > 64) return -1;
    pbuf[0] = (u8)len;
    memcpy(pbuf + 1, path, len);
    g[0] = 10;
    g[1] = (u8)((u16)pbuf & 0xFF);
    g[2] = (u8)((u16)pbuf >> 8);
    if (maux_syscall(0xC4, g) != 0) return -1;
    g[0] = 7;
    g[3] = 0xC3; /* destroy | rename | write | read */
    g[4] = 0x06; /* FTYPE_BIN */
    g[5] = 0x00; /* aux_type lo ($0800) */
    g[6] = 0x08; /* aux_type hi ($0800) */
    return maux_syscall(0xC3, g) == 0 ? 0 : -1;
#endif
}

static void append_kv(u16 *mlen, const char *k, const char *v)
{
    u16 kl = (u16)strlen(k), vl = (u16)strlen(v);
    if (!vl || (u32)*mlen + kl + vl + 2 >= sizeof(meta_buf)) return;
    memcpy(meta_buf + *mlen, k, kl); *mlen += kl;
    meta_buf[(*mlen)++] = '=';
    memcpy(meta_buf + *mlen, v, vl); *mlen += vl;
    meta_buf[(*mlen)++] = '\n';
}

static void usage(void)
{
    wr_str(2,
        "usage: cc [options] file.c ... [-o out]\n"
        "  --compiler=llvm-mos|cc65  select target compiler (default llvm-mos)\n"
        "  -O0|-O1|-O2|-O3|-Os|-Oz   optimization level\n"
        "  -std=c89|c99|c11          C language standard\n"
        "  -DNAME[=VAL] -Wall -Wextra preprocessor/warnings\n"
        "  -o FILE                   output executable name (default a.out)\n"
        "  -S                        save generated assembly (<out>.s)\n"
        "  --map                     save linker map (<out>.map)\n"
        "  --nostdio                 omit stdio on llvm-mos\n"
        "  --compress=zx02|none      wire compression (default zx02)\n"
        "  --verify=crc32|sha256     integrity check (default crc32)\n"
        "  --server=tcp://HOST:PORT  compile server (or $CC_SERVER)\n"
        "  --window=1..8             SSC reply credit window (default 4)\n"
        "  --req=FILE --resp=FILE    file transport mode\n"
        "  --shared-dir=DIR          request host shared-fs direct publish\n"
        "  -v                        verbose build summary\n");
}

int main(int argc, char **argv)
{
    const char *compiler = "llvm-mos";
    const char *opt = "";
    const char *std = "";
    const char *out_path = "a.out";
    const char *compress = "zx02";
    const char *shared_dir = "";
    const char *warns[MAX_WARNS], *defs[MAX_DEFS];
    u8 n_warns = 0, n_defs = 0;
    u8 want_asm = 0, want_map = 0, nostdio = 0, verbose = 0, verify_sha = 0;
    int i;
    u16 mlen = 0;

    /* Response tracking */
    u8 exit_code = 1, cache_hit = 0, comp_used = 0, seen_stat = 0;
    u32 raw_size = 0, want_crc = 0, got_crc = 0xFFFFFFFFUL, got_bytes = 0, wire_bytes = 0;
    u8 want_sha[32], got_sha[32];
    char build_id[36];
    char tmp_path[72];
    int out_fd = -1;
    u8 tr_ok = 0;

    build_id[0] = 0;
    tr.mode = TR_TCP;
    tr.window = 4;
    tr.timeout_ticks = 3600; /* 60 s */
    tr.rfd = tr.wfd = -1;
    tr.server = getenv("CC_SERVER");
    if (!tr.server || !*tr.server) tr.server = "tcp://127.0.0.1:7700";

    for (i = 1; i < argc; ++i) {
        const char *a = argv[i];
        if (!strcmp(a, "-h") || !strcmp(a, "--help")) { usage(); return 0; }
        else if (!strcmp(a, "-v")) verbose = 1;
        else if (!strcmp(a, "-S")) want_asm = 1;
        else if (!strcmp(a, "--map")) want_map = 1;
        else if (!strcmp(a, "--nostdio")) nostdio = 1;
        else if (!strcmp(a, "-o") && i + 1 < argc) out_path = argv[++i];
        else if (!strncmp(a, "-o", 2) && a[2]) out_path = a + 2;
        else if (!strncmp(a, "--compiler=", 11)) compiler = a + 11;
        else if (!strncmp(a, "--compress=", 11)) compress = a + 11;
        else if (!strncmp(a, "--verify=", 9)) verify_sha = !strcmp(a + 9, "sha256");
        else if (!strncmp(a, "--server=", 9)) tr.server = a + 9;
        else if (!strncmp(a, "--window=", 9)) tr.window = (u8)atoi(a + 9);
        else if (!strncmp(a, "--req=", 6)) { tr.mode = TR_FILE; tr.req_file = a + 6; }
        else if (!strncmp(a, "--resp=", 7)) { tr.mode = TR_FILE; tr.resp_file = a + 7; }
        else if (!strncmp(a, "--shared-dir=", 13)) shared_dir = a + 13;
        else if (!strncmp(a, "-O", 2)) opt = a;
        else if (!strncmp(a, "-std=", 5)) std = a + 5;
        else if (!strcmp(a, "-Wall") || !strcmp(a, "-Wextra") || !strcmp(a, "-Wno-unused-parameter")) {
            if (n_warns < MAX_WARNS) warns[n_warns++] = a + 1;
        }
        else if (!strncmp(a, "-D", 2)) {
            const char *d = a[2] ? a + 2 : (i + 1 < argc ? argv[++i] : 0);
            if (d && n_defs < MAX_DEFS) defs[n_defs++] = d;
        }
        else if (a[0] == '-') {
            wr_str(2, "cc: unsupported option: "); wr_str(2, a); wr_str(2, "\n");
            return 2;
        } else {
            add_src(a);
        }
    }
    if (!n_srcs) { usage(); return 2; }

    /* Recursively discover local #include "..." headers in uploaded files. */
    for (i = 0; i < (int)n_srcs; ++i)
        scan_includes(src_paths[i]);

    /* Assemble REQ_META */
    append_kv(&mlen, "compiler", compiler);
    if (*opt) append_kv(&mlen, "opt", opt);
    append_kv(&mlen, "cpu", "65c02");
    append_kv(&mlen, "abi", "maux-1.0");
    append_kv(&mlen, "sdk", "maux-sdk-1");
    append_kv(&mlen, "out", base_name(out_path));
    append_kv(&mlen, "compress", compress);
    if (nostdio) append_kv(&mlen, "nostdio", "1");
    if (*std) append_kv(&mlen, "std", std);
    for (i = 0; i < (int)n_warns; ++i) append_kv(&mlen, "warn", warns[i]);
    for (i = 0; i < (int)n_defs; ++i) append_kv(&mlen, "define", defs[i]);
    if (want_asm) append_kv(&mlen, "want_asm", "1");
    if (want_map) append_kv(&mlen, "want_map", "1");
    if (*shared_dir) append_kv(&mlen, "shared_dir", shared_dir);

    /* Open transport and transmit request */
    if (tr_open_write() < 0) {
        wr_str(2, "cc: cannot connect to ");
        wr_str(2, tr.mode == TR_FILE ? tr.req_file : tr.server);
        wr_str(2, "\n");
        return 1;
    }
    {
        static const u8 hdr[8] = { 'A', '2', 'C', 'C', 1, 0, 0, 0 };
        if (tr_write(hdr, 8) < 0 ||
            send_rec_hdr(REC_REQ_META, mlen) < 0 ||
            tr_write(meta_buf, mlen) < 0)
            goto net_err;
    }
    for (i = 0; i < (int)n_srcs; ++i) {
        if (send_file(src_paths[i]) < 0) goto net_err;
    }
    if (send_rec_hdr(REC_REQ_END, 0) < 0 || tr_finish_write() < 0)
        goto net_err;

    /* File-transport write-only mode (generate request only) */
    if (tr.mode == TR_FILE && !tr.resp_file) {
        tr_close(1);
        return 0;
    }

    /* Read A2CC v1 response header */
    {
        u8 rhdr[8];
        if (tr_read_exact(rhdr, 8) < 0 ||
            rhdr[0] != 'A' || rhdr[1] != '2' || rhdr[2] != 'C' || rhdr[3] != 'C' ||
            rhdr[4] != 1)
            goto net_err;
    }

    /* Prepare temp output path: <out>.t (fits ProDOS 15-char component limit) */
    {
        u16 ol = (u16)strlen(out_path);
        if (ol >= sizeof(tmp_path) - 3) {
            wr_str(2, "cc: output path too long\n");
            goto fail;
        }
        memcpy(tmp_path, out_path, ol);
        tmp_path[ol] = '.'; tmp_path[ol + 1] = 't'; tmp_path[ol + 2] = 0;
    }

    if (verify_sha) sha256_init();

    for (;;) {
        u8 rh[5];
        u8 rtyp;
        u32 rlen;
        if (tr_read_exact(rh, 5) < 0) goto net_err;
        rtyp = rh[0];
        rlen = get_u32(rh + 1);

        if (rtyp == REC_RESP_STAT) {
            u8 fix[45];
            u8 blen;
            u32 rem;
            if (rlen < 45 || tr_read_exact(fix, 45) < 0) goto net_err;
            seen_stat = 1;
            exit_code = fix[0];
            cache_hit = fix[1];
            comp_used = fix[2];
            raw_size  = get_u32(fix + 4);
            want_crc  = get_u32(fix + 8);
            memcpy(want_sha, fix + 12, 32);
            blen = fix[44];
            if ((u32)45 + blen > rlen) goto net_err;
            if (blen >= sizeof(build_id)) blen = sizeof(build_id) - 1;
            if (fix[44]) {
                u8 skip = (u8)(fix[44] - blen);
                if (tr_read_exact(build_id, blen) < 0) goto net_err;
                build_id[blen] = 0;
                while (skip) {
                    u8 ch;
                    if (tr_read_exact(&ch, 1) < 0) goto net_err;
                    --skip;
                }
            }
            /* Drain remaining meta_kv */
            rem = rlen - 45 - fix[44];
            while (rem) {
                u16 c = rem > sizeof(io_buf) ? (u16)sizeof(io_buf) : (u16)rem;
                if (tr_read_exact(io_buf, c) < 0) goto net_err;
                rem -= c;
            }
        } else if (rtyp == REC_RESP_DIAG) {
            while (rlen) {
                u16 c = rlen > sizeof(io_buf) ? (u16)sizeof(io_buf) : (u16)rlen;
                if (tr_read_exact(io_buf, c) < 0) goto net_err;
                wr_all(2, io_buf, c);
                rlen -= c;
            }
        } else if (rtyp == REC_RESP_BIN) {
            const u8 *wptr;
            u16 wlen;
            if (!seen_stat || rlen > sizeof(z_in)) goto net_err;
            if (tr_read_exact(z_in, (u16)rlen) < 0) goto net_err;
            wire_bytes += rlen;
            if (comp_used == COMP_ZX02_4K) {
                u8 bflag;
                u16 want;
                if (rlen < 3) goto net_err;
                bflag = z_in[0];
                want = get_u16(z_in + 1);
                if (!want || want > BLK_MAX) goto net_err;
                if (bflag == BLK_RAW) {
                    if (rlen != (u32)3 + want) goto net_err;
                    wptr = z_in + 3;
                    wlen = want;
                } else if (bflag == BLK_ZX02) {
                    int dn = zx02_decode(z_in + 3, (u16)(rlen - 3), z_out, want);
                    if (dn != (int)want) {
                        wr_str(2, "cc: zx02 decode error\n");
                        goto fail;
                    }
                    wptr = z_out;
                    wlen = want;
                } else {
                    goto net_err;
                }
            } else {
                wptr = z_in;
                wlen = (u16)rlen;
            }
            if (out_fd < 0) {
                out_fd = open(tmp_path, O_WRONLY | O_CREAT | O_TRUNC, 0755);
                if (out_fd < 0) {
                    wr_str(2, "cc: cannot create "); wr_str(2, tmp_path); wr_str(2, "\n");
                    goto fail;
                }
#ifndef CC_HOST
                maux_set_binary(out_fd, 1);
#endif
            }
            {
                u16 off = 0;
                while (off < wlen) {
                    u16 chunk = (wlen - off) > 255 ? 255 : (u16)(wlen - off);
                    int r = (int)write(out_fd, wptr + off, chunk);
                    if (r <= 0) {
                        wr_str(2, "cc: write error on "); wr_str(2, tmp_path); wr_str(2, "\n");
                        goto fail;
                    }
                    off = (u16)(off + (u16)r);
                }
            }
            got_crc = crc32_update(got_crc, wptr, wlen);
            if (verify_sha) sha256_update(wptr, wlen);
            got_bytes += wlen;
        } else if (rtyp == REC_RESP_MAP || rtyp == REC_RESP_ASM) {
            char spath[74];
            u16 ol = (u16)strlen(out_path);
            int sfd = -1;
            if (ol < sizeof(spath) - 5) {
                memcpy(spath, out_path, ol);
                strcpy(spath + ol, rtyp == REC_RESP_MAP ? ".map" : ".s");
                sfd = open(spath, O_WRONLY | O_CREAT | O_TRUNC, 0666);
            }
            while (rlen) {
                u16 c = rlen > sizeof(io_buf) ? (u16)sizeof(io_buf) : (u16)rlen;
                if (tr_read_exact(io_buf, c) < 0) { if (sfd >= 0) close(sfd); goto net_err; }
                if (sfd >= 0) wr_all(sfd, io_buf, c);
                rlen -= c;
            }
            if (sfd >= 0) close(sfd);
        } else if (rtyp == REC_RESP_END) {
            tr_ok = 1;
            break;
        } else {
            /* Drain unknown record cleanly */
            while (rlen) {
                u16 c = rlen > sizeof(io_buf) ? (u16)sizeof(io_buf) : (u16)rlen;
                if (tr_read_exact(io_buf, c) < 0) goto net_err;
                rlen -= c;
            }
        }
    }

    tr_close(tr_ok);
    if (!seen_stat) {
        wr_str(2, "cc: missing server status\n");
        goto fail;
    }

    if (exit_code == 0 && out_fd >= 0) {
        close(out_fd); out_fd = -1;
        got_crc ^= 0xFFFFFFFFUL;
        if (got_bytes != raw_size || got_crc != want_crc) {
            wr_str(2, "cc: integrity error (size/crc32 mismatch)\n");
            unlink(tmp_path);
            return 1;
        }
        if (verify_sha) {
            sha256_final(got_sha);
            if (memcmp(got_sha, want_sha, 32) != 0) {
                wr_str(2, "cc: integrity error (sha256 mismatch)\n");
                unlink(tmp_path);
                return 1;
            }
        }
        if (stamp_prodos_bin(tmp_path) < 0) {
            wr_str(2, "cc: failed to stamp BIN/$0800\n");
            unlink(tmp_path);
            return 1;
        }
        unlink(out_path);
        if (rename(tmp_path, out_path) < 0) {
            wr_str(2, "cc: rename failed\n");
            unlink(tmp_path);
            return 1;
        }
    } else if (out_fd >= 0) {
        close(out_fd); out_fd = -1;
        unlink(tmp_path);
    }

    if (verbose || (exit_code == 0 && !*shared_dir)) {
        wr_str(1, "cc: "); wr_str(1, out_path);
        wr_str(1, " ["); wr_str(1, build_id);
        wr_str(1, " "); wr_str(1, compiler);
        if (exit_code == 0) {
            wr_str(1, " "); wr_u32(1, raw_size); wr_str(1, "B");
            if (wire_bytes && wire_bytes != raw_size) {
                wr_str(1, " wire="); wr_u32(1, wire_bytes); wr_str(1, "B");
            }
            wr_str(1, " crc="); wr_hex32(1, want_crc);
            wr_str(1, cache_hit ? " cache=hit" : " cache=miss");
        } else {
            wr_str(1, " exit="); wr_u32(1, exit_code);
        }
        wr_str(1, "]\n");
    }
    return (int)exit_code;

net_err:
    wr_str(2, "cc: transport error\n");
fail:
    tr_close(0);
    if (out_fd >= 0) { close(out_fd); unlink(tmp_path); }
    return 1;
}
