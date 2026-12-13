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
 * 2xx, non-zero on a transport error or a non-2xx status. Redirects to
 * https:// and direct https:// URLs get a clear no-TLS diagnostic.
 *
 * URL/HTTP parsing lives in lanfmt.h (host-tested by lan_utils_host_test.c).
 */
#include <errno.h>
#include <fcntl.h>
#include <ksock.h>
#include <kstat.h>
#include <maux.h>
#include <net.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../../os/maux/netd/netd_ipc.h"

#include "ksockcli.h"
#include "lanfmt.h"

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
 * read), and the chip and gateway paths use neither: their read buffer shares it too. */
static union {
    char line[1400];
    char rbuf[4300];
    unsigned char chunk[BUF_MAX];
} nbuf;

static int netd_tcp_once(const char *ip, unsigned port,
                         const unsigned char *tx, int txlen,
                         unsigned char *rx, int *rxlen, int *status, int *err)
{
    static unsigned tagseq;
    netd_req r;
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
    memset(&r, 0, sizeof r);
    if (!ip4_parse_dotted(ip, &r.dst))
        return 0;
    r.kind = NETD_REQ_TCP;
    r.dport = (unsigned short)port;
    if (txlen > 0) {
        memcpy(r.payload, tx, (size_t)txlen);
        r.plen = txlen;
    }
    snprintf(tag, sizeof tag, "t%up%u", port, tagseq++ & 0xFFFFu);
    strcpy(r.tag, tag);
    strcpy(rpath, netd_tcp_reply_path(tag));
    (void)remove(rpath);
    n = netd_req_format(&r, nbuf.line, sizeof nbuf.line);
    if (n <= 0)
        return 0;
    fd = open(NETD_REQ_PATH, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0)
        return 0;
    if (write(fd, nbuf.line, (unsigned)n) != n) {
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
    if (lan_http_redirect_https(hdr, hlen, loc, sizeof loc))
        fprintf(stderr,
                "httpget: HTTP %d redirect to %s -- HTTPS unavailable on 65C02 (no TLS stack)\n",
                status, loc);
    else
        fprintf(stderr, "httpget: HTTP %d\n", status);
}

static void usage(void)
{
    fprintf(stderr, "usage: httpget [-I] [-o outfile] [--direct|--netd] http://host[:port][/path]\n");
}

/* The reply goes out with write(), not stdio: the full stdio a program like this links
 * writes stdout one byte a system call, 540 cycles each (A2-992: 8 KiB took 4.4 M cycles
 * of them). A failed write is noted and reported at the end. */
static int out_failed;

static void put(int fd, const void *data, unsigned n)
{
    const char *p = data;
    while (n && !out_failed) {
        int k = write(fd, p, n);
        if (k <= 0)
            out_failed = 1;
        else {
            p += k;
            n -= (unsigned)k;
        }
    }
}

/* The reply comes from a chip socket, or (-1) from the gateway connection. */
static int chip = -1;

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
    const char *outfile = 0;
    const char *url = 0;
    int headers_only = 0, i, status = -1, err = 0;
    char host[LAN_HOST_MAX], path[LAN_PATH_MAX];
    char spec[LAN_URL_MAX + 8], tmp[LAN_PATH_MAX + 8], hdr[LAN_HDR_MAX];
    unsigned hlen = 0;
    unsigned char *const buf = nbuf.chunk;
    int out = 1;                /* stdout, or -o's temporary file */
    unsigned port;
    int only = 0;               /* 'd' --direct, 'n' --netd */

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
    if (!url) {
        usage();
        return 2;
    }
    if (strncmp(url, "https://", 8) == 0) {
        fprintf(stderr,
                "httpget: '%s': HTTPS unavailable on 65C02 (no TLS stack); use http:// instead\n",
                url);
        return 2;
    }
    if (lan_parse_url(url, host, sizeof host, &port, path, sizeof path) != 0) {
        fprintf(stderr, "httpget: bad URL '%s'\n", url);
        return 2;
    }
    /* The chip first (A2-992): a stream of any length, straight into this program. */
    if (only != 'n') {
        chip = kc_open(KSOCK_TCP, host, port);
        if (chip == -1 || (chip == KC_NONE && only == 'd')) {
            fprintf(stderr, "httpget: connect %s:%u failed (errno %d)\n", host, port,
                    chip == -1 ? errno : ENODEV);
            return 1;
        }
    }
    if (chip >= 0) {
        int n = snprintf((char *)buf, BUF_MAX, "GET %s HTTP/1.0\r\nHost: %s\r\n\r\n",
                         path, host);
        if (n <= 0 || n >= BUF_MAX || write(chip, buf, (unsigned)n) != n) {
            fprintf(stderr, "httpget: transport error\n");
            close(chip);
            return 1;
        }
    }
    /* Else the netd path (A2-715): one NETD_REQ_TCP transaction when a
     * daemon is present and the host is an IPv4 literal. */
    if (chip < 0) {
        char req[NETD_TCP_TX_MAX + 1];
        int resplen = 0, st = 0, er = 0, rc, txlen;

        txlen = snprintf(req, sizeof req, "GET %s HTTP/1.0\r\nHost: %s\r\n\r\n",
                         path, host);
        if (txlen > 0 && txlen < (int)sizeof req) {
            rc = netd_tcp_once(host, (unsigned)port,
                               (const unsigned char *)req, txlen,
                               rep.data, &resplen, &st, &er);
            if (rc < 0) {
                fprintf(stderr, "httpget: connect %s:%u failed (%d)\n",
                        host, port, er);
                return 1;
            }
            if (rc > 0) {
                lan_hdrscan_t scan;
                unsigned used = 0;
                int hs;
                lan_hdrscan_init(&scan, hdr, sizeof hdr - 1);
                hs = lan_hdrscan_feed(&scan, rep.data, (unsigned)resplen, &used);
                hlen = scan.hlen;
                hdr[hlen] = '\0';
                if (hs == 1)
                    status = lan_http_status(hdr);
                if (outfile) {
                    if (lan_temp_path(outfile, tmp, sizeof tmp) != 0) {
                        fprintf(stderr, "httpget: output path too long\n");
                        return 1;
                    }
                    (void)remove(tmp);
                    out = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0644);
                    if (out < 0) {
                        fprintf(stderr, "httpget: cannot write %s\n", tmp);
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
                if (out_failed)
                    err = 1;
                if (out != 1) {
                    close(out);
                    if (!err && status >= 0) {
                        (void)remove(outfile);
                        rename(tmp, outfile);
                    } else {
                        (void)remove(tmp);
                    }
                }
                if (err || status < 0) {
                    fprintf(stderr, "httpget: transport error\n");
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
            snprintf(spec, sizeof spec, "HTTP://%s%s", host, path);
        else
            snprintf(spec, sizeof spec, "HTTP://%s:%u%s", host, port, path);
        if (net_open(spec) < 0) {
            fprintf(stderr, "httpget: connect %s:%u failed (%u)\n", host, port, net_error());
            return 1;
        }
    }

    if (outfile) {
        if (lan_temp_path(outfile, tmp, sizeof tmp) != 0) {
            fprintf(stderr, "httpget: output path too long\n");
            reply_close();
            return 1;
        }
        (void)remove(tmp);              /* clear any stale temp */
        out = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (out < 0) {
            fprintf(stderr, "httpget: cannot write %s\n", tmp);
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
        lan_hdrscan_init(&scan, hdr, sizeof hdr - 1);
        while (!err && !scan.done) {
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
        if (!scan.done)
            err = 1;                            /* EOF/error before terminator */
        hlen = scan.hlen;
        hdr[hlen] = '\0';
    }

    /* Phase 2: stream the rest of the body (unless -I or already failed). */
    if (!headers_only && !err && status >= 0) {
        for (;;) {
            int r = reply_read(buf, BUF_MAX);
            if (r < 0) {
                err = 1;
                break;
            }
            if (r == 0)
                break;
            put(out, buf, (unsigned)r);
        }
    }
    if (out_failed)
        err = 1;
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

    if (err || status < 0) {
        fprintf(stderr, "httpget: transport error\n");
        return 1;
    }
    if (status < 200 || status > 299) {
        diag_status(status, hdr, hlen);
        return 1;
    }
    return 0;
}
