/* A2-1280 ROCK-45 differential harness for the pinned httpd_core.h.
 *
 * The Rust side resolves the read-only A2-1263 tree, checks the sha256
 * pin and copies the header verbatim into this build directory (or a
 * single-needle mutation of it), so the code under test is the shipped
 * revision and nothing else.
 *
 * Input: argv[1] is a script (ASCII, no embedded NUL), one op per
 * '\n'-terminated line (or "-" for no ops):
 *
 *   P <hex>                                   parse + route
 *   R <hex>                                   route only
 *   C <hex> <n> <hexlit>                      httpd_ci(s, n, lit)
 *   H <code> <bodylen> <cap> <ctypehex|N>     httpd_head (N = NULL)
 *   E <code> <cap>                            httpd_error
 *   F <cap> <item>...                         put/putc/putu then end
 *   M <cap> <hostnamehex|N> <v0..v19>         httpd_metrics (N = NULL)
 *   I <cap> <hostnamehex|N> <v0..v19>         httpd_index
 *
 * F items: u<16 hex> putu, s<4 hex len><hex> put, c<2 hex> putc.
 * The output buffer is prefilled with 0x5A so every visible byte is
 * deterministic; each record prints the bytes `httpd_end` (or the API
 * return value) makes visible, which is where the bounds contract lives.
 *
 * Output records (one per op, in order):
 *   H tag=<build tag>
 *   P rc=<n> method=<hex|-> path=<hex|-> major=<n> minor=<n> keep=<n>
 *     body_off=<n> body_len=<n> form=<n> route=<n>
 *   P rc=<n> nonce=1                          (len <= 0: struct untouched)
 *   R rc=<n>
 *   C rc=<n>
 *   H rc=<n> <hex|-> / E rc=<n> <hex|->
 *   F rc=<n> <hex|->
 *   M rc=<n> <hex|-> / I rc=<n> <hex|->
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "httpd_core.h"

#ifndef HCP_BUILD_TAG
#define HCP_BUILD_TAG "unknown"
#endif

#define HCP_BUF 8192
#define HCP_CAP_MAX 8192

static unsigned char hbuf[HCP_BUF];
static unsigned char reqbuf[65536];
static char sbuf[8192];
static char cbuf[512];
static char hostbuf[256];

static int hexval(int c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* Decode exactly n bytes of hex (for length-prefixed items). */
static int hex_decode_n(const char *h, unsigned char *out, int n)
{
    int i;
    for (i = 0; i < n; i++) {
        int hi = hexval(h[i * 2]), lo = hexval(h[i * 2 + 1]);
        if (hi < 0 || lo < 0) return -1;
        out[i] = (unsigned char)((hi << 4) | lo);
    }
    return 0;
}

/* Decode hex into out (cap bytes); returns the length or -1. The
 * empty field is `-`, matching the op scripts. */
static int hex_decode(const char *h, unsigned char *out, int cap)
{
    int len = 0;
    if (!h) return -1;
    if (strcmp(h, "-") == 0) return 0;
    while (h[0] && h[1]) {
        int hi = hexval(h[0]), lo = hexval(h[1]);
        if (hi < 0 || lo < 0 || len >= cap) return -1;
        out[len++] = (unsigned char)((hi << 4) | lo);
        h += 2;
    }
    if (h[0]) return -1;
    return len;
}

/* Decode hex into a C string (NUL-terminated, truncated at cap-1); the
 * empty field is `-`, the same convention the op scripts use. */
static int hex_cstr(const char *h, char *out, int cap, int *len)
{
    int n;
    if (h && strcmp(h, "-") == 0) {
        out[0] = 0;
        if (len) *len = 0;
        return 0;
    }
    n = hex_decode(h, (unsigned char *)out, cap - 1);
    if (n < 0) return -1;
    out[n] = 0;
    if (len) *len = n;
    return 0;
}

static void print_bytes(const unsigned char *b, int n)
{
    int i;
    if (n <= 0) { putchar('-'); return; }
    for (i = 0; i < n; i++) printf("%02x", b[i]);
}

static void print_hexstr(const char *s)
{
    const unsigned char *p = (const unsigned char *)s;
    if (!p || !*p) { putchar('-'); return; }
    while (*p) printf("%02x", *p++);
}

/* The bytes a caller can inspect: cap bytes when the result hit (or
 * passed) the cap, otherwise the result plus its terminator. `special`
 * covers httpd_error's 0 (the head fit, the body did not) and
 * httpd_metrics' -1 (truncated). */
static int visible(int cap, int rc, int zero_is_cap)
{
    if (cap <= 0) return 0;
    if (zero_is_cap && rc == 0) return cap;
    return (rc >= 0 && rc < cap) ? rc + 1 : cap;
}

static int get_cap(const char *tok, int *cap)
{
    long v = atol(tok);
    if (v < 0 || v > HCP_CAP_MAX) return -1;
    *cap = (int)v;
    return 0;
}

static int op_parse(char *hex)
{
    struct httpd_req r;
    int len, rc, route;
    if (!hex) return -1;
    len = hex_decode(hex, reqbuf, (int)sizeof reqbuf);
    if (len < 0) return -1;
    memset(&r, 0, sizeof r);
    rc = httpd_parse((const char *)reqbuf, len, &r);
    if (len <= 0) {
        printf("P rc=%d nonce=1\n", rc);
        return 0;
    }
    route = httpd_route(r.path);
    printf("P rc=%d method=", rc);
    print_hexstr(r.method);
    printf(" path=");
    print_hexstr(r.path);
    printf(" major=%d minor=%d keep=%d body_off=%d body_len=%d form=%d route=%d\n",
           r.major, r.minor, r.keep_alive, r.body_off, r.body_len, r.form_type,
           route);
    return 0;
}

static int op_route(char *hex)
{
    int n, rc;
    if (!hex) return -1;
    n = hex_decode(hex, (unsigned char *)sbuf, (int)sizeof sbuf - 1);
    if (n < 0) return -1;
    sbuf[n] = 0;
    rc = httpd_route(sbuf);
    printf("R rc=%d\n", rc);
    return 0;
}

static int op_ci(char *hexs, char *nt, char *hexlit)
{
    int n = 0, rc;
    long avail;
    if (!hexs || !nt || !hexlit) return -1;
    if (hex_cstr(hexs, sbuf, (int)sizeof sbuf, &n) < 0) return -1;
    avail = atol(nt);
    if (avail < 0 || avail > n) return -1;
    if (hex_cstr(hexlit, cbuf, (int)sizeof cbuf, NULL) < 0) return -1;
    rc = httpd_ci(sbuf, (int)avail, cbuf);
    printf("C rc=%d\n", rc);
    return 0;
}

static int op_head(char *codet, char *bodyt, char *capt, char *ct)
{
    int cap, rc;
    long code, bodylen;
    const char *ctp = NULL;
    if (!codet || !bodyt || !capt || !ct) return -1;
    code = atol(codet);
    bodylen = atol(bodyt);
    if (get_cap(capt, &cap) < 0) return -1;
    if (strcmp(ct, "N") != 0) {
        if (hex_cstr(ct, cbuf, (int)sizeof cbuf, NULL) < 0) return -1;
        ctp = cbuf;
    }
    memset(hbuf, 0x5A, sizeof hbuf);
    rc = httpd_head((int)code, ctp, bodylen, (char *)hbuf, cap);
    printf("H rc=%d ", rc);
    print_bytes(hbuf, visible(cap, rc, 0));
    putchar('\n');
    return 0;
}

static int op_error(char *codet, char *capt)
{
    int cap, rc;
    long code;
    if (!codet || !capt) return -1;
    code = atol(codet);
    if (get_cap(capt, &cap) < 0) return -1;
    memset(hbuf, 0x5A, sizeof hbuf);
    rc = httpd_error((int)code, (char *)hbuf, cap);
    printf("E rc=%d ", rc);
    print_bytes(hbuf, visible(cap, rc, 1));
    putchar('\n');
    return 0;
}

static int op_put(char *capt, char *items)
{
    struct httpd_out o;
    int cap, rc;
    const char *p = items;
    if (!capt || !items) return -1;
    if (get_cap(capt, &cap) < 0) return -1;
    memset(hbuf, 0x5A, sizeof hbuf);
    o.to = (char *)hbuf;
    o.len = 0;
    o.cap = cap;
    while (*p) {
        if (*p == 'u') {
            char tmp[17];
            unsigned long v;
            memcpy(tmp, p + 1, 16);
            tmp[16] = 0;
            v = strtoul(tmp, NULL, 16);
            httpd_putu(&o, v);
            p += 17;
        } else if (*p == 'c') {
            int hi = hexval(p[1]), lo = hexval(p[2]);
            if (hi < 0 || lo < 0) return -1;
            httpd_putc(&o, (char)((hi << 4) | lo));
            p += 3;
        } else if (*p == 's') {
            char lt[5];
            long n;
            memcpy(lt, p + 1, 4);
            lt[4] = 0;
            n = strtol(lt, NULL, 16);
            if (n < 0 || n >= (long)sizeof sbuf) return -1;
            if ((long)strlen(p + 5) < n * 2) return -1;
            if (hex_decode_n(p + 5, (unsigned char *)sbuf, (int)n) < 0) return -1;
            sbuf[n] = 0;
            httpd_put(&o, sbuf);
            p += 5 + n * 2;
        } else {
            return -1;
        }
    }
    rc = httpd_end(&o);
    printf("F rc=%d ", rc);
    print_bytes(hbuf, visible(cap, rc, 0));
    putchar('\n');
    return 0;
}

static int op_snap(const char *which, char *capt, char *hostt, char *toks[], int ntok)
{
    struct httpd_snap s;
    unsigned long *fld[20];
    int cap, rc, i;
    const char *hostp = NULL;
    if (!capt || !hostt || ntok != 20) return -1;
    if (get_cap(capt, &cap) < 0) return -1;
    if (strcmp(hostt, "N") != 0) {
        if (hex_cstr(hostt, hostbuf, (int)sizeof hostbuf, NULL) < 0) return -1;
        hostp = hostbuf;
    }
    memset(&s, 0, sizeof s);
    s.hostname = hostp;
    fld[0] = &s.ticks;
    fld[1] = &s.banks_total;
    fld[2] = &s.banks_free;
    fld[3] = &s.syscalls;
    fld[4] = &s.switches;
    fld[5] = &s.spawns;
    fld[6] = &s.forks;
    fld[7] = &s.mli_reads;
    fld[8] = &s.mli_writes;
    fld[9] = &s.pipe_reads;
    fld[10] = &s.pipe_writes;
    fld[11] = &s.procs;
    fld[12] = &s.serial_overruns;
    fld[13] = &s.tmpfs_dirs;
    fld[14] = &s.tmpfs_bytes;
    fld[15] = &s.requests;
    fld[16] = &s.posts;
    fld[17] = &s.rejects;
    fld[18] = &s.guest_files;
    fld[19] = &s.guest_bytes;
    for (i = 0; i < 20; i++) {
        if (strlen(toks[i]) != 16) return -1;
        *fld[i] = strtoul(toks[i], NULL, 16);
    }
    memset(hbuf, 0x5A, sizeof hbuf);
    if (which[0] == 'M') {
        rc = httpd_metrics(&s, (char *)hbuf, cap);
        printf("M rc=%d ", rc);
        print_bytes(hbuf, visible(cap, rc, 1));
    } else {
        rc = httpd_index(&s, (char *)hbuf, cap);
        printf("I rc=%d ", rc);
        print_bytes(hbuf, visible(cap, rc, 0));
    }
    putchar('\n');
    return 0;
}

/* Run one script line; 0 ok, -1 bad. */
static int run_op(char *line)
{
    char *op = strtok(line, " ");
    if (!op) return 0;
    if (strcmp(op, "P") == 0) {
        return op_parse(strtok(NULL, " "));
    }
    if (strcmp(op, "R") == 0) {
        return op_route(strtok(NULL, " "));
    }
    if (strcmp(op, "C") == 0) {
        char *a = strtok(NULL, " ");
        char *b = strtok(NULL, " ");
        char *c = strtok(NULL, " ");
        return op_ci(a, b, c);
    }
    if (strcmp(op, "H") == 0) {
        char *a = strtok(NULL, " ");
        char *b = strtok(NULL, " ");
        char *c = strtok(NULL, " ");
        char *d = strtok(NULL, " ");
        return op_head(a, b, c, d);
    }
    if (strcmp(op, "E") == 0) {
        char *a = strtok(NULL, " ");
        char *b = strtok(NULL, " ");
        return op_error(a, b);
    }
    if (strcmp(op, "F") == 0) {
        char *a = strtok(NULL, " ");
        char *b = strtok(NULL, " ");
        return op_put(a, b);
    }
    if (strcmp(op, "M") == 0 || strcmp(op, "I") == 0) {
        char *a = strtok(NULL, " ");
        char *b = strtok(NULL, " ");
        char *toks[20];
        int i;
        for (i = 0; i < 20; i++) {
            toks[i] = strtok(NULL, " ");
            if (!toks[i]) return -1;
        }
        return op_snap(op, a, b, toks, 20);
    }
    return -1;
}

int main(int argc, char **argv)
{
    char *script, *p;
    if (argc != 2) {
        fprintf(stderr, "usage: hcp_harness <script|->\n");
        return 2;
    }
    printf("H tag=%s\n", HCP_BUILD_TAG);
    if (strcmp(argv[1], "-") == 0) return 0;
    script = (char *)malloc(strlen(argv[1]) + 1);
    if (!script) return 2;
    strcpy(script, argv[1]);
    p = script;
    while (p) {
        char *nl = strchr(p, '\n');
        if (nl) *nl = 0;
        if (run_op(p) != 0) {
            fprintf(stderr, "hcp harness: bad op line %s\n", p);
            return 2;
        }
        p = nl ? nl + 1 : NULL;
    }
    free(script);
    return 0;
}
