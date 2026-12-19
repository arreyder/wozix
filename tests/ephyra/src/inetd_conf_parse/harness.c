/* A2-1276 ROCK-43 differential harness for the pinned inetd_conf.h.
 *
 * The Rust side resolves the read-only A2-1263 tree, checks the sha256
 * pin and copies the header verbatim into this build directory (or a
 * single-needle mutation of it), so the parser under test is the shipped
 * revision and nothing else.
 *
 * Input: argv[1] is the config text as lowercase hex (or "-" for empty).
 * The text is a C string (no 0x00; a 0x80 byte is the high-bit NUL and
 * masks to an embedded 0x00 inside the parser's line buffer).
 *
 * Output records, one per line:
 *   H tag=<build tag> line_max=200 arg_max=32 max_args=4 prog_max=64
 *     max_services=4
 *   P rc=<rc> err=<hex|->     (- is the untouched sentinel)
 *   N n=<n>
 *   S <i> port=<u> proto=<hex> prog=<hex> nargs=<k> a0=<hex> a1=<hex> ...
 *   Z
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "inetd_conf.h"

#ifndef ICP_BUILD_TAG
#define ICP_BUILD_TAG "unknown"
#endif

static int hexval(int c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

static void put_hex(const char *s)
{
    const unsigned char *p = (const unsigned char *)s;
    if (!p || !*p) { putchar('-'); return; }
    while (*p) printf("%02x", *p++);
}

int main(int argc, char **argv)
{
    static unsigned char text[8192];
    struct inetd_conf cfg;
    const char *err = "UNSET";
    size_t len = 0;
    int rc, i, j;

    if (argc != 2) {
        fprintf(stderr, "usage: icp_harness <hex|->\n");
        return 2;
    }
    if (strcmp(argv[1], "-") != 0) {
        const char *h = argv[1];
        while (h[0] && h[1]) {
            int hi = hexval(h[0]);
            int lo = hexval(h[1]);
            if (hi < 0 || lo < 0) {
                fprintf(stderr, "bad hex\n");
                return 2;
            }
            if (len >= sizeof text - 1) {
                fprintf(stderr, "input too long\n");
                return 2;
            }
            text[len++] = (unsigned char)((hi << 4) | lo);
            h += 2;
        }
        if (h[0]) {
            fprintf(stderr, "odd hex\n");
            return 2;
        }
    }
    text[len] = 0;

    memset(&cfg, 0, sizeof cfg);
    rc = inetd_parse((const char *)text, &cfg, &err);

    printf("H tag=%s line_max=%d arg_max=%d max_args=%d prog_max=%d "
           "max_services=%d\n",
           ICP_BUILD_TAG, INETD_LINE_MAX, INETD_ARG_MAX, INETD_MAX_ARGS,
           INETD_PROG_MAX, INETD_MAX_SERVICES);
    printf("P rc=%d err=", rc);
    put_hex(err);
    putchar('\n');
    printf("N n=%d\n", cfg.n);
    for (i = 0; i < cfg.n && i < INETD_MAX_SERVICES; ++i) {
        printf("S %d port=%u proto=", i, cfg.svc[i].port);
        put_hex(cfg.svc[i].proto);
        printf(" prog=");
        put_hex(cfg.svc[i].prog);
        printf(" nargs=%d", cfg.svc[i].nargs);
        for (j = 0; j < cfg.svc[i].nargs && j < INETD_MAX_ARGS; ++j) {
            printf(" a%d=", j);
            put_hex(cfg.svc[i].args[j]);
        }
        putchar('\n');
    }
    if (cfg.n > INETD_MAX_SERVICES) printf("OVF n=%d\n", cfg.n);
    printf("Z\n");
    return 0;
}
