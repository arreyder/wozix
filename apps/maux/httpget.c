/* httpget -- curl-lite: one HTTP/1.0 GET.
 *
 *   httpget [-I] [-o outfile] [--direct|--netd] http://<host>[:port][/path]
 *
 * To a dotted IPv4 host on a machine with chip sockets (<ksock.h>) it goes straight to the
 * chip (A2-992). Otherwise, and with --netd, netd when one is running and the host is an
 * IPv4 literal, else the FujiNet gateway. --direct fails where the chip cannot be used.
 *
 * net_open() hands the whole "HTTP://..." devicespec to the coprocessor, which
 * performs the GET (sdk/maux/common/net.c); this program splits the reply's
 * headers from its body at the header terminator (CRLFCRLF or LFLF),
 * streaming/discarding any header bytes past the capture buffer (A2-728:
 * oversized real-world headers no longer fail), prints headers only with
 * -I (first LAN_HDR_MAX-1 captured bytes), and writes the body to stdout
 * or atomically to -o outfile (temp + same-directory rename). Exit 0 on
 * 2xx, non-zero on a transport error, an output write error or a non-2xx
 * status. Redirects on the W5100/netd paths carry plain HTTP only.
 *
 * A2-1397: an https:// URL goes through the A2CoGS card instead, which
 * terminates TLS 1.2 itself (certificate verified on the card): the owned
 * async FIFO service (sdk/maux/include/cogs.h) submits one HTTP ($20)
 * request with STREAM + HDRECHO, DATA ($91) bodies stream to the same
 * output handling, HTTP_DONE ($95) carries the status and ERROR ($93) the
 * card's code. No card is a clear ENODEV, never a silent fallback to plain
 * HTTP. Plain http:// behaviour is untouched.
 *
 * URL/HTTP parsing lives in lanfmt.h (host-tested by lan_utils_host_test.c).
 */

#include "cli_help.h"
#include <errno.h>
#include <fcntl.h>
#include <ksock.h>
#include <kstat.h>
#include <maux.h>
#include <offload.h>          /* A2-1768: WOZIX_NO_OFFLOAD */
#include <net.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <cogs.h>
#include <cogs_port.h>

#include "tinyfmt.h"

/* A2-4160: printf/snprintf pull the ~5 KiB LLVM-MOS printf core, so route
 * all formatting (including netd_ipc.h's inline sites) through a tiny
 * local snprintf with just the conversions this tool uses. This frees the
 * flat region for the SHA-256 core (moved back out of the .lc overlay)
 * and for the HTTP_DONE total_len truncation check (F6). */
static int hg_snprintf(char *dst, size_t cap, const char *fmt, ...);
#define snprintf hg_snprintf
#include "../../os/maux/netd/netd_ipc.h"
#undef snprintf

#include "cogsfetch_core.h"
#include "ksockcli.h"
#include "lanfmt.h"

/* A2-4076 (gh#43): --sha256 <64-hex>. The compact C core hashes body bytes
 * in the one streaming pass that writes them; A2-4160 keeps it flat (the
 * printf-core removal freed enough flat room) so .lc holds only the CoGS
 * engine and https glue. No Slot-1 WPU path: linking the leased
 * wpu_s1_sha256_* SDK costs 2,531 B and the image would end 1,434 B past
 * $BE00 (A2-4076 report), so no unleased or dead MMIO code ships either. */
#include "httpget_sha.h"

/* Flat tiny formatter: literal text plus %s, %c, %d, %u, %x/%X with an
 * optional '0' flag and decimal width. Standard snprintf truncation/NUL
 * and return-would-be-length semantics. Decimal avoids /10 on 16-bit
 * values via a small subtraction table so no division helper is linked. */
struct hg_out {
    char *d;
    unsigned cap;
    unsigned n;
};

static void hgo_c(struct hg_out *o, char c)
{
    if (o->cap && o->n < o->cap - 1)
        o->d[o->n] = c;
    o->n++;
}

static unsigned hgo_u16(char *d, unsigned v)
{
    static const unsigned p10[4] = { 10000, 1000, 100, 10 };
    unsigned i, n = 0, started = 0;

    for (i = 0; i < 4; i++) {
        unsigned c = 0;
        while (v >= p10[i]) {
            v -= p10[i];
            c++;
        }
        if (c || started) {
            d[n++] = (char)('0' + c);
            started = 1;
        }
    }
    d[n++] = (char)('0' + v);
    return n;
}

/* Small fd emitters keep tinyfmt's 32-bit tf_i32/tf_u32 (and the 443 B
 * __udivmodsi4 helper) out of this image; values here fit 16 bits. */
static void eo_u(unsigned v)
{
    char b[6];
    unsigned n = hgo_u16(b, v);
    (void)write(2, b, n);
}

static void eo_i(int v)
{
    if (v < 0) {
        (void)write(2, "-", 1);
        eo_u((unsigned)(-(v + 1)) + 1u);
    } else {
        eo_u((unsigned)v);
    }
}

static void hgo_num(struct hg_out *o, unsigned v, unsigned width, char pad,
                    int base, int upper)
{
    char t[16];
    unsigned i = 0, d;

    if (base == 10) {
        if (width > 5) width = 5;
        /* width is the minimum field width; format digits once in t[] */
        char tmp[6];
        unsigned n = hgo_u16(tmp, v);
        for (d = n; d < width; d++)
            hgo_c(o, pad);
        while (i < n)
            hgo_c(o, tmp[i++]);
        return;
    }
    if (v == 0)
        t[i++] = '0';
    while (v) {
        unsigned x = v & 15u;
        t[i++] = (char)(x < 10 ? '0' + x : (upper ? 'A' : 'a') + x - 10);
        v >>= 4;
    }
    for (d = i; d < width; d++)
        hgo_c(o, pad);
    while (i)
        hgo_c(o, t[--i]);
}

static int hg_vsnprintf(char *dst, size_t cap, const char *fmt, va_list ap)
{
    struct hg_out o;

    o.d = dst;
    o.cap = cap;
    o.n = 0;
    while (*fmt) {
        char c, pad = ' ';
        unsigned width = 0;

        if (*fmt != '%') {
            hgo_c(&o, *fmt++);
            continue;
        }
        fmt++;
        if (*fmt == '0') {
            pad = '0';
            fmt++;
        }
        while (*fmt >= '0' && *fmt <= '9') {
            width = width * 10u + (unsigned)(*fmt - '0');
            fmt++;
        }
        if (*fmt == '.') {
            fmt++;
            while (*fmt >= '0' && *fmt <= '9')
                fmt++;
        }
        if (*fmt == 'l')
            fmt++;
        c = *fmt ? *fmt++ : 0;
        if (c == 's') {
            const char *s = va_arg(ap, const char *);
            if (!s)
                s = "(null)";
            while (*s)
                hgo_c(&o, *s++);
        } else if (c == 'c') {
            hgo_c(&o, (char)va_arg(ap, int));
        } else if (c == 'u') {
            hgo_num(&o, va_arg(ap, unsigned), width, pad, 10, 0);
        } else if (c == 'd') {
            int v = va_arg(ap, int);
            unsigned u = v < 0 ? (unsigned)(-(v + 1)) + 1u : (unsigned)v;
            if (v < 0)
                hgo_c(&o, '-');
            hgo_num(&o, u, width, pad, 10, 0);
        } else if (c == 'x' || c == 'X') {
            hgo_num(&o, va_arg(ap, unsigned), width, pad, 16, c == 'X');
        } else if (c == '%') {
            hgo_c(&o, '%');
        } else if (c) {
            hgo_c(&o, '%');
            hgo_c(&o, c);
        }
    }
    if (cap)
        dst[o.n < cap ? o.n : cap - 1] = '\0';
    return (int)o.n;
}

static int hg_snprintf(char *dst, size_t cap, const char *fmt, ...)
{
    va_list ap;
    int r;

    va_start(ap, fmt);
    r = hg_vsnprintf(dst, cap, fmt, ap);
    va_end(ap);
    return r;
}

#define BUF_MAX 512             /* what one read from a chip socket gives */

/* ---- netd native-TCP path (A2-715) ---- */

/* netd is "present" when its config is readable (ping.c pattern). */
static int netd_present(void)
{
    int fd = open(NETD_CONF_PATH, O_RDONLY);
    if (fd < 0)
        return 0;
    close(fd);
    return 1;
}

/* One NETD_REQ_TCP transaction. Returns 1 when the daemon completed it
 * (rx/rxlen filled), 0 when the native path does not apply (no netd,
 * host not an IPv4 literal, or tx over the 600-byte cap) so the caller
 * falls back to the a2netgw gateway, and -1 when netd is present but
 * the transaction failed (status/errno set; authoritative). The reply
 * file name carries a per-process unique tag; any stale reply is
 * unlinked before the request is written. */
/* The decoded reply. File scope (A2-732) so main can pass rep.data as
 * the rx buffer and skip its own 2 KiB resp static: rep's lifetime
 * (filled by netd_tcp_once, consumed by main's header scan) is exactly
 * the span resp used to cover, and httpget needed the RAM back for the
 * Phase 4b SDK wrappers its rename() now pulls in. */
static netd_tcp_reply rep;

/* The netd path's request line and reply buffer are live in disjoint phases (write, then
 * read), and the chip and gateway paths use neither: their read buffer shares it too.
 * A2-1397: the https path's owned-service session, HTTP request and header capture
 * live here as well -- none of them is live with the other buffers, and the session
 * frame buffer is ~1 KiB, which httpget's soft stack cannot hold (check-tool-stack). */
/* A2-4076: main's header capture moved here from its soft-stack frame (it is
 * live with chunk, never with line/rbuf, and main never runs with cx), and
 * the --sha256 digest state sits past every member live while body bytes
 * stream (chunk+hdr or cx), inside the rbuf span that is dead by then. */
struct hg_mx {
    unsigned char chunk[BUF_MAX];
    char hdr[LAN_HDR_MAX];
};
struct hg_cx {
    struct cogs_aq aq;
    char hdr[LAN_HDR_MAX];
    unsigned char req[288];
};
#define HG_PAD (sizeof(struct hg_mx) > sizeof(struct hg_cx) ? \
                sizeof(struct hg_mx) : sizeof(struct hg_cx))
static union {
    struct {                    /* request build: dead before rbuf is read */
        netd_req r;
        char line[1400];
        char req[NETD_TCP_TX_MAX + 1];
    } nq;
    char rbuf[4300];
    struct hg_mx mx;
    struct hg_cx cx;
    struct {
        unsigned char pad[HG_PAD];
        hg_sha256 sw;
    } hx;
} nbuf;
/* The digest state must not grow the union past rbuf. */
typedef char hg_hx_fits[sizeof nbuf.hx <= sizeof nbuf.rbuf ? 1 : -1];
typedef char hg_nq_fits[sizeof nbuf.nq <= sizeof nbuf.rbuf ? 1 : -1];

static int netd_tcp_once(const char *ip, unsigned port,
                         const unsigned char *tx, int txlen,
                         unsigned char *rx, int *rxlen, int *status, int *err)
{
    static unsigned tagseq;
    char tag[16], rpath[128];
    struct maux_tickinfo tick;
    unsigned long deadline;
    int n, fd;

    *rxlen = 0;
    *status = NETD_TCP_ERR_DOWN;
    *err = 0;
    if (!netd_present())
        return 0;
    if (txlen < 0 || txlen > NETD_TCP_TX_MAX)
        return 0;
    memset(&nbuf.nq.r, 0, sizeof nbuf.nq.r);
    if (!ip4_parse_dotted(ip, &nbuf.nq.r.dst))
        return 0;
    nbuf.nq.r.kind = NETD_REQ_TCP;
    nbuf.nq.r.dport = (unsigned short)port;
    if (txlen > 0) {
        memcpy(nbuf.nq.r.payload, tx, (size_t)txlen);
        nbuf.nq.r.plen = txlen;
    }
    hg_snprintf(tag, sizeof tag, "t%up%u", port, tagseq++ & 0xFFFFu);
    strcpy(nbuf.nq.r.tag, tag);
    strcpy(rpath, netd_tcp_reply_path(tag));
    (void)remove(rpath);
    n = netd_req_format(&nbuf.nq.r, nbuf.nq.line, sizeof nbuf.nq.line);
    if (n <= 0)
        return 0;
    fd = open(NETD_REQ_PATH, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0)
        return 0;
    if (write(fd, nbuf.nq.line, (unsigned)n) != n) {
        close(fd);
        return 0;
    }
    close(fd);
    if (maux_tick(&tick) != 0)
        return -1;
    deadline = tick.ticks + 60UL * 30UL;   /* daemon budget is ~18 s */
    for (;;) {
        unsigned long now;
        fd = open(rpath, O_RDONLY);
        if (fd >= 0) {
            int rn = read(fd, nbuf.rbuf, (int)sizeof nbuf.rbuf - 1);
            close(fd);
            if (rn > 0 && netd_tcp_reply_parse(nbuf.rbuf, rn, &rep)) {
                *status = rep.status;
                *err = rep.err;
                if (rep.status == 0) {
                    *rxlen = rep.dlen;
                    if (rep.dlen > 0 && rx != rep.data)
                        memcpy(rx, rep.data, (size_t)rep.dlen);
                    return 1;
                }
                return -1;
            }
        }
        if (maux_tick(&tick) != 0)
            return -1;
        now = tick.ticks;
        if (now >= deadline) {
            *status = NETD_TCP_ERR_TIMEOUT;
            *err = ETIMEDOUT;
            return -1;
        }
        if (maux_poll(0, now + 6) < 0 && errno != EINTR)
            return -1;
    }
}

/* Non-2xx diagnostic (A2-728): say what happened; a redirect to
 * https:// names the target and notes there is no TLS stack here. */
static void diag_status(int status, const char *hdr, unsigned hlen)
{
    char loc[128];
    if (lan_http_redirect_https(hdr, hlen, loc, sizeof loc)) {
        tf_puts(2, "httpget: HTTP ");
        eo_i(status);
        tf_puts(2, " redirect to ");
        tf_puts(2, loc);
        tf_puts(2, " -- HTTPS unavailable on 65C02 (no TLS stack)\n");
    } else {
        tf_puts(2, "httpget: HTTP ");
        eo_i(status);
        tf_nl(2);
    }
}

static void usage(void)
{
    tf_puts(2, "usage: httpget [-I | --sha256 hex64] [-o outfile] [--direct|--netd] http://host[:port][/path]\n");
}

/* The reply goes out with write(), not stdio: the full stdio a program like this links
 * writes stdout one byte a system call, 540 cycles each (A2-992: 8 KiB took 4.4 M cycles
 * of them). A failed write is noted and reported at the end. */
static int out_error;

/* --sha256 state; zeroed in main() so a warm respawn starts clean. The
 * running digest itself is nbuf.hx.sw (initialised on the first body byte). */
static struct {
    unsigned char want[32];
    unsigned char on;           /* 1 armed, 2 hashing, 0 off */
} sh;

static void hs_feed(const void *data, unsigned n)
{
    if (sh.on == 1) {
        sh.on = 2;
        hg_sha_init(&nbuf.hx.sw);
    }
    hg_sha_update(&nbuf.hx.sw, data, n);
}

/* Settle the digest on every exit path. ok = the transfer completed
 * cleanly. Returns 1 when the body must be rejected for a digest mismatch
 * (message already printed); a failed transfer keeps its own message. */
static int hs_verdict(int ok)
{
    unsigned char md[32];

    if (!sh.on)
        return 0;
    if (sh.on == 1)
        hs_feed("", 0);         /* an empty body still hashes */
    sh.on = 0;
    if (!ok)
        return 0;
    hg_sha_final(&nbuf.hx.sw, md);
    if (memcmp(md, sh.want, 32) != 0) {
        tf_puts(2, "httpget: SHA-256 mismatch\n");
        return 1;
    }
    return 0;
}

static void put(int fd, const void *data, unsigned n)
{
    const char *p = data;
    if (sh.on && n)
        hs_feed(data, n);
    while (n && !out_error) {
        int k = write(fd, p, n);
        if (k <= 0)
            out_error = errno ? errno : EIO;
        else {
            p += k;
            n -= (unsigned)k;
        }
    }
}

/* A local output failure is not a transport error. Report the target and
 * saved errno without pulling in strerror() (ksockcli.h: it costs ~4 KiB). */
static void report_out_error(const char *outfile)
{
    tf_puts(2, "httpget: cannot write ");
    tf_puts(2, outfile ? outfile : "stdout");
    tf_puts(2, " (errno ");
    eo_i(out_error);
    tf_puts(2, ")\n");
}

/* The reply comes from a chip socket, or (-1) from the gateway connection. */
static int chip = -1;

/* ---- HTTPS through the A2CoGS card (A2-1397) --------------------------- */

/* This tool is built with the Language Card overlay (-DHTTPGET_USE_LC) and
 * its https glue lives in .lc.text with the engine, so the flat region
 * stays under the $BE00 ceiling and check-tool-stack keeps its room.
 * Only these two functions are scoped -- the rest of httpget stays flat. */
#if defined(HTTPGET_USE_LC) && defined(__clang__)
#pragma clang attribute push(__attribute__((section(".lc.text"), noinline)), apply_to = function)
#endif

/* One bounded wait between non-blocking polls: sleep to a 60 Hz tick
 * boundary a few ticks out, so the SSC/W5100 interrupt handlers and other
 * runnable processes get the CPU (the owned service never spins). */
static void cogs_tick_wait(void)
{
    struct maux_tickinfo tick;

    if (maux_tick(&tick) == 0)
        (void)maux_poll(0, tick.ticks + 6);
}

/* One HTTPS GET through the card. HDRECHO puts the response header lines in
 * the first DATA event; the same lan_hdrscan the W5100 paths use splits them
 * from the body, so -I prints the captured head and the body streams to
 * stdout or -o (temp + atomic rename). Returns 0 on a 2xx body, 1 on a
 * transport/card error or a non-2xx status, 2 on a bad URL. */
static int https_get(const char *url, const char *outfile, int headers_only)
{
    struct cogs_aq *aq = &nbuf.cx.aq;
    struct cogs_port port;
    struct cogs_aq_event ev;
    lan_hdrscan_t scan;
    char tmp[LAN_PATH_MAX + 8];
    int rlen, status = -1, err = 0, out = 1, hlen = 0, hdone = 0, shabad;
    unsigned long got = 0, total = 0;

    if (cogs_open_default(aq, &port, 0) != 0) {
        tf_puts(2, "httpget: no A2CoGS card (errno ");
        eo_i(errno);
        tf_puts(2, ")\n");
        return 1;
    }
    rlen = cogsfetch_http_build(url,
                                COGSFETCH_HTTP_STREAM | COGSFETCH_HTTP_HDRS,
                                nbuf.cx.req, sizeof nbuf.cx.req);
    if (rlen < 0) {
        tf_puts(2, "httpget: bad URL '");
        tf_puts(2, url);
        tf_puts(2, "'\n");
        cogs_aq_close(aq);
        return 2;
    }
    if (outfile) {
        if (lan_temp_path(outfile, tmp, sizeof tmp) != 0) {
            tf_puts(2, "httpget: output path too long\n");
            cogs_aq_close(aq);
            return 1;
        }
        (void)remove(tmp);
        out = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (out < 0) {
            tf_puts(2, "httpget: cannot write ");
            tf_puts(2, tmp);
            tf_nl(2);
            cogs_aq_close(aq);
            return 1;
        }
    }
    if (cogs_aq_submit(aq, COGSFETCH_OP_HTTP, COGS_AQ_HTTP_DONE,
                       nbuf.cx.req, (unsigned)rlen, 60000) != 0) {
        tf_puts(2, "httpget: cannot submit the request (errno ");
        eo_i(errno);
        tf_puts(2, ")\n");
        err = 1;
    }
    lan_hdrscan_init(&scan, nbuf.cx.hdr, LAN_HDR_MAX - 1);
    while (!err && !out_error) {
        int r = cogs_aq_poll(aq, &ev);
        const unsigned char *p = cogs_aq_payload(aq);

        if (r < 0) {
            err = 1;
            break;
        }
        if (r == 0) {
            cogs_tick_wait();
            continue;
        }
        if (ev.kind == COGS_AQ_DATA) {
            const unsigned char *body;
            unsigned blen;

            if (cogsfetch_data_parse(p, ev.len, NULL, &body, &blen) != 0)
                continue;               /* another socket's event */
            got += blen;                /* F6: counts HDRECHO header bytes too */
            if (!hdone) {
                unsigned used = 0;
                if (lan_hdrscan_feed(&scan, body, blen, &used) == 1) {
                    hdone = 1;
                    hlen = (int)scan.hlen;
                    nbuf.cx.hdr[hlen] = '\0';
                    status = lan_http_status(nbuf.cx.hdr);
                    if (!headers_only && used < blen)
                        put(out, body + used, blen - used);
                }
            } else if (!headers_only) {
                put(out, body, blen);
            }
        } else if (ev.kind == COGS_AQ_HTTP_DONE) {
            unsigned st = 0;
            if (cogsfetch_httpdone_parse(p, ev.len, NULL, &st, &total) == 0) {
                if (status < 0)
                    status = (int)st;
                /* F6: a short/long CoGS DATA stream must fail, not rename
                 * a partial temp file over the destination. */
                if (!hg_total_ok(got, total)) {
                    tf_puts(2, "httpget: HTTP body length mismatch\n");
                    err = 1;
                }
            }
            break;
        } else if (ev.kind == COGS_AQ_ERROR) {
            tf_puts(2, "httpget: card refused the request (code ");
            eo_u(aq->card_err);
            tf_puts(2, ")\n");
            err = 1;
            break;
        } else if (ev.kind == COGS_AQ_TIMEOUT) {
            tf_puts(2, "httpget: request timed out\n");
            err = 1;
            break;
        }
    }
    cogs_aq_close(aq);
    if (!err && headers_only && hlen > 0)
        put(out, nbuf.cx.hdr, (unsigned)hlen);
    if (out_error)
        err = 1;
    shabad = hs_verdict(!err && status >= 0);
    if (out != 1) {
        close(out);
        if (!err && !shabad && status >= 0) {
            (void)remove(outfile);
            rename(tmp, outfile);
        } else {
            (void)remove(tmp);
        }
    }
    if (out_error) {
        report_out_error(outfile);
        return 1;
    }
    if (shabad)
        return 1;
    if (err || status < 0) {
        tf_puts(2, "httpget: transport error\n");
        return 1;
    }
    if (status < 200 || status > 299) {
        diag_status(status, nbuf.cx.hdr, (unsigned)hlen);
        return 1;
    }
    return 0;
}

#if defined(HTTPGET_USE_LC) && defined(__clang__)
#pragma clang attribute pop
#endif

static int reply_read(void *buf, unsigned n)
{
    return chip >= 0 ? kc_read(chip, buf, n) : net_read(buf, n);
}

static void reply_close(void)
{
    if (chip >= 0)
        close(chip);
    else
        net_close();
}

int main(int argc, char *argv[])
{
    if (cli_help(argc, argv, CLI_H_PLAIN)) {
        usage();
        return 0;
    }
    const char *outfile = 0;
    const char *url = 0;
    int headers_only = 0, i, status = -1, err = 0;
    char host[LAN_HOST_MAX], path[LAN_PATH_MAX];
    char spec[LAN_URL_MAX + 8], tmp[LAN_PATH_MAX + 8];
    char *const hdr = nbuf.mx.hdr;
    unsigned hlen = 0;
    unsigned char *const buf = nbuf.mx.chunk;
    int out = 1;                /* stdout, or -o's temporary file */
    unsigned port;
    int only = 0;               /* 'd' --direct, 'n' --netd */

    memset(&sh, 0, sizeof sh);
    for (i = 1; i < argc; ++i) {
        char *a = argv[i];
        if (strcmp(a, "-I") == 0)
            headers_only = 1;
        else if (strcmp(a, "-o") == 0 && i + 1 < argc)
            outfile = argv[++i];
        else if (strcmp(a, "--direct") == 0)
            only = 'd';
        else if (strcmp(a, "--netd") == 0)
            only = 'n';
        else if (strcmp(a, "--sha256") == 0) {
            if (hg_hex_digest(i + 1 < argc ? argv[i + 1] : 0, sh.want) != 0) {
                tf_puts(2, "httpget: --sha256 needs 64 hex digits\n");
                return 2;
            }
            ++i;
            sh.on = 1;
        }
        else if (a[0] == '-' && a[1] != '\0') {
            usage();
            return 2;
        } else if (!url)
            url = a;
        else {
            usage();
            return 2;
        }
    }
    if (!url || (sh.on && headers_only)) {
        usage();
        return 2;
    }
    if (strncmp(url, "https://", 8) == 0) {
        /* A2-1768: TLS exists only on the card; with the offload switch
         * off there is no 65C02 path to fall back to, so say so. */
        if (!maux_offload_enabled()) {
            tf_puts(2, "httpget: https needs the A2CoGS card (WOZIX_NO_OFFLOAD is set)\n");
            return 1;
        }
        return https_get(url, outfile, headers_only);   /* CoGS TLS 1.2 */
    }
    if (lan_parse_url(url, host, sizeof host, &port, path, sizeof path) != 0) {
        tf_puts(2, "httpget: bad URL '");
        tf_puts(2, url);
        tf_puts(2, "'\n");
        return 2;
    }
    /* The chip first (A2-992): a stream of any length, straight into this program. */
    if (only != 'n') {
        chip = kc_open(KSOCK_TCP, host, port);
        if (chip == -1 || (chip == KC_NONE && only == 'd')) {
            tf_puts(2, "httpget: connect ");
            tf_puts(2, host);
            tf_puts(2, ":");
            eo_u(port);
            tf_puts(2, " failed (errno ");
            eo_i(chip == -1 ? errno : ENODEV);
            tf_puts(2, ")\n");
            return 1;
        }
    }
    if (chip >= 0) {
        int n = hg_snprintf((char *)buf, BUF_MAX, "GET %s HTTP/1.0\r\nHost: %s\r\n\r\n",
                            path, host);
        if (n <= 0 || n >= BUF_MAX || write(chip, buf, (unsigned)n) != n) {
            tf_puts(2, "httpget: transport error\n");
            close(chip);
            return 1;
        }
    }
    /* Else the netd path (A2-715): one NETD_REQ_TCP transaction when a
     * daemon is present and the host is an IPv4 literal. */
    if (chip < 0) {
        char *const req = nbuf.nq.req;
        int resplen = 0, st = 0, er = 0, rc, txlen;

        txlen = hg_snprintf(req, sizeof nbuf.nq.req, "GET %s HTTP/1.0\r\nHost: %s\r\n\r\n",
                            path, host);
        if (txlen > 0 && txlen < (int)sizeof nbuf.nq.req) {
            rc = netd_tcp_once(host, (unsigned)port,
                               (const unsigned char *)req, txlen,
                               rep.data, &resplen, &st, &er);
            if (rc < 0) {
                tf_puts(2, "httpget: connect ");
                tf_puts(2, host);
                tf_puts(2, ":");
                eo_u(port);
                tf_puts(2, " failed (");
                eo_i(er);
                tf_puts(2, ")\n");
                return 1;
            }
            if (rc > 0) {
                lan_hdrscan_t scan;
                unsigned used = 0;
                int hs;
                lan_hdrscan_init(&scan, hdr, LAN_HDR_MAX - 1);
                hs = lan_hdrscan_feed(&scan, rep.data, (unsigned)resplen, &used);
                hlen = scan.hlen;
                hdr[hlen] = '\0';
                if (hs == 1)
                    status = lan_http_status(hdr);
                if (outfile) {
                    if (lan_temp_path(outfile, tmp, sizeof tmp) != 0) {
                        tf_puts(2, "httpget: output path too long\n");
                        return 1;
                    }
                    (void)remove(tmp);
                    out = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0644);
                    if (out < 0) {
                        tf_puts(2, "httpget: cannot write ");
                        tf_puts(2, tmp);
                        tf_nl(2);
                        return 1;
                    }
                }
                if (hs == 1) {
                    if (headers_only)
                        put(out, hdr, hlen);
                    else if (used < (unsigned)resplen)
                        put(out, rep.data + used, (unsigned)resplen - used);
                } else {
                    err = 1; /* header exceeds the one-shot IPC reply (2048 B) */
                }
                if (out_error)
                    err = 1;
                if (hs_verdict(!err && status >= 0))
                    err = 3;            /* digest reject, already reported */
                if (out != 1) {
                    close(out);
                    if (!err && status >= 0) {
                        (void)remove(outfile);
                        rename(tmp, outfile);
                    } else {
                        (void)remove(tmp);
                    }
                }
                if (out_error) {
                    report_out_error(outfile);
                    return 1;
                }
                if (err == 3)
                    return 1;
                if (err || status < 0) {
                    tf_puts(2, "httpget: transport error\n");
                    return 1;
                }
                if (status < 200 || status > 299) {
                    diag_status(status, hdr, hlen);
                    return 1;
                }
                return 0;
            }
        }
    }
    if (chip < 0) {             /* the gateway performs the request itself */
        if (port == 80)
            hg_snprintf(spec, sizeof spec, "HTTP://%s%s", host, path);
        else
            hg_snprintf(spec, sizeof spec, "HTTP://%s:%u%s", host, port, path);
        if (net_open(spec) < 0) {
            tf_puts(2, "httpget: connect ");
            tf_puts(2, host);
            tf_puts(2, ":");
            eo_u(port);
            tf_puts(2, " failed (");
            eo_u(net_error());
            tf_puts(2, ")\n");
            return 1;
        }
    }

    if (outfile) {
        if (lan_temp_path(outfile, tmp, sizeof tmp) != 0) {
            tf_puts(2, "httpget: output path too long\n");
            reply_close();
            return 1;
        }
        (void)remove(tmp);              /* clear any stale temp */
        out = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (out < 0) {
            tf_puts(2, "httpget: cannot write ");
            tf_puts(2, tmp);
            tf_nl(2);
            reply_close();
            return 1;
        }
    }

    /* Phase 1: read until the header terminator (may span many reads).
     * lan_hdrscan captures the first LAN_HDR_MAX-1 bytes and
     * streams/discards the rest of an oversized header block (A2-728);
     * -I prints the captured head. */
    {
        lan_hdrscan_t scan;
        lan_hdrscan_init(&scan, hdr, LAN_HDR_MAX - 1);
        while (!err && !out_error && !scan.done) {
            int r = reply_read(buf, BUF_MAX);
            unsigned used = 0;
            if (r < 0) {
                err = 1;
                break;
            }
            if (r == 0)
                break;
            if (lan_hdrscan_feed(&scan, buf, (unsigned)r, &used) == 1) {
                hlen = scan.hlen;
                hdr[hlen] = '\0';
                status = lan_http_status(hdr);
                if (headers_only)
                    put(out, hdr, hlen);
                else if (used < (unsigned)r)     /* body bytes already in this read */
                    put(out, buf + used, (unsigned)r - used);
            }
        }
        if (!scan.done && !out_error)
            err = 1;                            /* EOF/error before terminator */
        hlen = scan.hlen;
        hdr[hlen] = '\0';
    }

    /* Phase 2: stream the rest of the body (unless -I or already failed). */
    if (!headers_only && !err && status >= 0 && !out_error) {
        for (;;) {
            int r = reply_read(buf, BUF_MAX);
            if (r < 0) {
                err = 1;
                break;
            }
            if (r == 0)
                break;
            put(out, buf, (unsigned)r);
            if (out_error)
                break;                          /* close the peer promptly */
        }
    }
    if (out_error)
        err = 1;
    if (hs_verdict(!err && status >= 0))
        err = 3;                        /* digest reject, already reported */
    if (out != 1) {
        close(out);
        if (!err && status >= 0) {
            (void)remove(outfile);      /* ProDOS MLI_RENAME fails EEXIST if it exists */
            rename(tmp, outfile);
        } else {
            (void)remove(tmp);
        }
    }
    reply_close();

    if (out_error) {
        report_out_error(outfile);
        return 1;
    }
    if (err == 3)
        return 1;
    if (err || status < 0) {
        tf_puts(2, "httpget: transport error\n");
        return 1;
    }
    if (status < 200 || status > 299) {
        diag_status(status, hdr, hlen);
        return 1;
    }
    return 0;
}
