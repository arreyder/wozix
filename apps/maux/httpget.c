/* httpget -- curl-lite: one HTTP/1.0 GET through the maux FujiNet gateway.
 *
 *   httpget [-I] [-o outfile] http://<host>[:port][/path]
 *
 * net_open() hands the whole "HTTP://..." devicespec to the coprocessor, which
 * performs the GET (sdk/maux/common/net.c); this program splits the reply's
 * headers from its body at CRLFCRLF, prints headers only with -I, and writes
 * the body to stdout or atomically to -o outfile (temp + same-directory
 * rename). Exit 0 on 2xx, non-zero on a transport error or a non-2xx status.
 *
 * URL/HTTP parsing lives in lanfmt.h (host-tested by lan_utils_host_test.c).
 */
#include <errno.h>
#include <fcntl.h>
#include <kstat.h>
#include <maux.h>
#include <net.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../os/maux/netd/netd_ipc.h"

#include "lanfmt.h"

#define BUF_MAX 256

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
static int netd_tcp_once(const char *ip, unsigned port,
                         const unsigned char *tx, int txlen,
                         unsigned char *rx, int *rxlen, int *status, int *err)
{
    static char line[1400];
    static char rbuf[4300];
    static netd_tcp_reply rep;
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
    n = netd_req_format(&r, line, sizeof line);
    if (n <= 0)
        return 0;
    fd = open(NETD_REQ_PATH, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0)
        return 0;
    if (write(fd, line, (unsigned)n) != n) {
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
            int rn = read(fd, rbuf, (int)sizeof rbuf - 1);
            close(fd);
            if (rn > 0 && netd_tcp_reply_parse(rbuf, rn, &rep)) {
                *status = rep.status;
                *err = rep.err;
                if (rep.status == 0) {
                    *rxlen = rep.dlen;
                    if (rep.dlen > 0)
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

static void usage(void)
{
    fprintf(stderr, "usage: httpget [-I] [-o outfile] http://host[:port][/path]\n");
}

int main(int argc, char *argv[])
{
    const char *outfile = 0;
    const char *url = 0;
    int headers_only = 0, i, status = -1, err = 0;
    char host[LAN_HOST_MAX], path[LAN_PATH_MAX];
    char spec[LAN_URL_MAX + 8], tmp[LAN_PATH_MAX + 8], hdr[LAN_HDR_MAX];
    unsigned hlen = 0;
    unsigned char buf[BUF_MAX];
    FILE *out = stdout;
    int port;

    for (i = 1; i < argc; ++i) {
        char *a = argv[i];
        if (strcmp(a, "-I") == 0)
            headers_only = 1;
        else if (strcmp(a, "-o") == 0 && i + 1 < argc)
            outfile = argv[++i];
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
    if (lan_parse_url(url, host, sizeof host, &port, path, sizeof path) != 0) {
        fprintf(stderr, "httpget: bad URL '%s'\n", url);
        return 2;
    }
    /* Native netd path first (A2-715): one NETD_REQ_TCP transaction
     * when a daemon is present and the host is an IPv4 literal. */
    {
        char req[NETD_TCP_TX_MAX + 1];
        static unsigned char resp[NETD_TCP_RX_MAX];
        int resplen = 0, st = 0, er = 0, rc, txlen;

        txlen = snprintf(req, sizeof req, "GET %s HTTP/1.0\r\nHost: %s\r\n\r\n",
                         path, host);
        if (txlen > 0 && txlen < (int)sizeof req) {
            rc = netd_tcp_once(host, (unsigned)port,
                               (const unsigned char *)req, txlen,
                               resp, &resplen, &st, &er);
            if (rc < 0) {
                fprintf(stderr, "httpget: connect %s:%d failed (%d)\n",
                        host, port, er);
                return 1;
            }
            if (rc > 0) {
                unsigned j = 0;
                int hs = lan_head_scan((const char *)resp, (unsigned)resplen, &j,
                                       hdr, &hlen, sizeof hdr);
                if (hs == 1) {
                    if (hlen < sizeof hdr)
                        hdr[hlen] = '\0';
                    status = lan_http_status(hdr);
                }
                if (outfile) {
                    if (lan_temp_path(outfile, tmp, sizeof tmp) != 0) {
                        fprintf(stderr, "httpget: output path too long\n");
                        return 1;
                    }
                    (void)remove(tmp);
                    out = fopen(tmp, "wb");
                    if (!out) {
                        fprintf(stderr, "httpget: cannot write %s\n", tmp);
                        return 1;
                    }
                }
                if (hs == 1) {
                    if (headers_only)
                        fwrite(hdr, 1, hlen < sizeof hdr ? hlen : sizeof hdr - 1, out);
                    else if (j < (unsigned)resplen)
                        fwrite(resp + j, 1, (unsigned)resplen - j, out);
                } else {
                    err = 1;
                }
                if (out != stdout) {
                    fclose(out);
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
                    fprintf(stderr, "httpget: HTTP %d\n", status);
                    return 1;
                }
                return 0;
            }
        }
    }
    if (port == 80)
        snprintf(spec, sizeof spec, "HTTP://%s%s", host, path);
    else
        snprintf(spec, sizeof spec, "HTTP://%s:%d%s", host, port, path);
    if (net_open(spec) < 0) {
        fprintf(stderr, "httpget: connect %s:%d failed (%u)\n", host, port, net_error());
        return 1;
    }

    if (outfile) {
        if (lan_temp_path(outfile, tmp, sizeof tmp) != 0) {
            fprintf(stderr, "httpget: output path too long\n");
            net_close();
            return 1;
        }
        (void)remove(tmp);              /* clear any stale temp */
        out = fopen(tmp, "wb");
        if (!out) {
            fprintf(stderr, "httpget: cannot write %s\n", tmp);
            net_close();
            return 1;
        }
    }

    /* Phase 1: read until the header terminator (may span several reads). */
    while (!err) {
        int r = net_read(buf, sizeof buf);
        unsigned j = 0;
        if (r < 0) {
            err = 1;
            break;
        }
        if (r == 0)
            break;
        /* lan_head_scan bounds the accumulation: on overflow it returns -1
         * (fail closed) instead of indexing past hdr[] (A2-515). */
        {
            int hs = lan_head_scan((const char *)buf, (unsigned)r, &j,
                                   hdr, &hlen, sizeof hdr);
            if (hs < 0) {
                err = 1;
                break;
            }
            if (hs == 1) {
                if (hlen < sizeof hdr)
                    hdr[hlen] = '\0';
                else
                    hdr[sizeof hdr - 1] = '\0';
                status = lan_http_status(hdr);
                if (headers_only)
                    fwrite(hdr, 1, hlen < sizeof hdr ? hlen : sizeof hdr - 1, out);
                else if (j < (unsigned)r)     /* body bytes already in this read */
                    fwrite(buf + j, 1, (unsigned)r - j, out);
                goto headers_done;
            }
        }
    }
headers_done:
    if (hlen >= sizeof hdr && status < 0)
        err = 1;                              /* header block too large */

    /* Phase 2: stream the rest of the body (unless -I or already failed). */
    if (!headers_only && !err && status >= 0) {
        for (;;) {
            int r = net_read(buf, sizeof buf);
            if (r < 0) {
                err = 1;
                break;
            }
            if (r == 0)
                break;
            fwrite(buf, 1, (unsigned)r, out);
        }
    }
    if (out != stdout) {
        fclose(out);
        if (!err && status >= 0) {
            (void)remove(outfile);      /* ProDOS MLI_RENAME fails EEXIST if it exists */
            rename(tmp, outfile);
        } else {
            (void)remove(tmp);
        }
    }
    net_close();

    if (err || status < 0) {
        fprintf(stderr, "httpget: transport error\n");
        return 1;
    }
    if (status < 200 || status > 299) {
        fprintf(stderr, "httpget: HTTP %d\n", status);
        return 1;
    }
    return 0;
}
