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
#include <net.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lanfmt.h"

#define BUF_MAX 256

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
