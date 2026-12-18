/* jq -- compact JSON parser, pretty-printer and query filter (A2-649).
 *
 *   jq [-r] [-c] [filter] [file ...]
 *
 * Reads JSON from the files (or stdin), runs the filter, prints each
 * result. Default filter ".". -r prints string results raw; -c is compact
 * output (default is pretty, 2-space indent). Non-zero exit with a message
 * on stderr for parse errors, bad queries, and empty input.
 *
 * Limits (see jq_core.h): input <= 4096 B, <= 256 nodes, nesting <= 24.
 */

#include "cli_help.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "jq_core.h"

static jq_ctx g_c;
static uint8_t g_in[JQ_IN_MAX + 1];   /* +1: read_all probes one past the limit */
static uint16_t g_results[JQ_MAX_RESULTS];

/* A2-1770: batched output.  jq_print's per-char put() callback and the
 * raw-string path both went through putchar() (one ministdio call per
 * character); output now accumulates in a 512-byte static buffer and
 * leaves by write(), flushed at the end of each input document. */
static unsigned char jbuf[512];
static unsigned jlen;

static void jflush(void)
{
    if (jlen) {
        if (write(1, jbuf, jlen) < 0) {}
        jlen = 0;
    }
}

static void put(void *ctx, char ch)
{
    (void)ctx;
    if (jlen == sizeof jbuf)
        jflush();
    jbuf[jlen++] = (unsigned char)ch;
}

static void put_raw(const jq_ctx *c, int node)
{
    const unsigned char *p = c->text + c->node[node].a;
    unsigned n = c->node[node].b;

    while (n) {
        unsigned room = sizeof jbuf - jlen;
        unsigned take = n < room ? n : room;
        memcpy(jbuf + jlen, p, take);
        jlen += take;
        p += take;
        n -= take;
        if (jlen == sizeof jbuf)
            jflush();
    }
}

static int run_one(uint8_t *buf, unsigned len, const char *filter,
                  int raw, int pretty)
{
    int root, n, i;

    jq_init(&g_c);
    root = jq_parse(&g_c, buf, len);
    if (root < 0) {
        fprintf(stderr, "jq: %s\n", g_c.err);
        return 1;
    }
    n = jq_query(&g_c, root, filter, g_results);
    if (n < 0) {
        fprintf(stderr, "jq: %s\n", g_c.err);
        return 1;
    }
    for (i = 0; i < n; ++i) {
        if (raw && g_c.node[g_results[i]].type == JQ_STR)
            put_raw(&g_c, g_results[i]);
        else
            jq_print(&g_c, g_results[i], pretty, 0, put, 0);
        put(0, '\n');
    }
    jflush();
    return 0;
}

/* A2-1770: block input.  The old path used fgetc()/getchar() per byte;
 * fread() pulls the (<= 4 KiB + 1) document in a few calls with the
 * same too-large/empty error semantics. */
static int read_all(FILE *f, unsigned *len_out)
{
    unsigned len = 0;
    while (len <= JQ_IN_MAX) {
        size_t n = fread(g_in + len, 1, (size_t)(JQ_IN_MAX + 1u - len), f);
        if (n == 0)
            break;
        len += (unsigned)n;
    }
    *len_out = len;
    return len > JQ_IN_MAX ? -1 : 0;
}

static int run_file(const char *path, const char *filter, int raw, int pretty)
{
    FILE *f = fopen(path, "rb");
    unsigned len = 0;
    int r;

    if (!f) {
        fprintf(stderr, "jq: cannot open %s\n", path);
        return 1;
    }
    r = read_all(f, &len);
    fclose(f);
    if (r < 0) {
        fprintf(stderr, "jq: input too large (max %u bytes)\n",
                (unsigned)JQ_IN_MAX);
        return 1;
    }
    if (!len) {
        fprintf(stderr, "jq: empty input\n");
        return 1;
    }
    return run_one(g_in, len, filter, raw, pretty);
}

static int run_stdin(const char *filter, int raw, int pretty)
{
    unsigned len = 0;

    if (read_all(stdin, &len) < 0) {
        fprintf(stderr, "jq: input too large (max %u bytes)\n",
                (unsigned)JQ_IN_MAX);
        return 1;
    }
    if (!len) {
        fprintf(stderr, "jq: empty input\n");
        return 1;
    }
    return run_one(g_in, len, filter, raw, pretty);
}

/* Factored for the host test (A2-649): the test links this TU with stub
 * input files and calls jq_run() directly. The target still enters through
 * main below. */
int jq_run(int argc, char *argv[])
{
    const char *filter = 0;
    int raw = 0, pretty = 1, rc = 0, i, nfiles = 0, dashdash = 0, fset = 0;

    for (i = 1; i < argc; ++i) {
        if (!dashdash && argv[i][0] == '-' && argv[i][1] &&
            argv[i][2] == '\0') {
            if (argv[i][1] == 'r')
                raw = 1;
            else if (argv[i][1] == 'c')
                pretty = 0;
            else if (argv[i][1] == 'h') {
                fputs("usage: jq [-r] [-c] [filter] [file ...]\n", stderr);
                return 0;
            } else {
                fprintf(stderr, "jq: unknown flag %s\n", argv[i]);
                return 2;
            }
        } else if (!dashdash && argv[i][0] == '-' && argv[i][1] == '-' &&
                   argv[i][2] == '\0') {
            dashdash = 1;
        } else if (!fset && !dashdash) {
            /* First bare word is the filter (filters never start with
             * '-', so no ambiguity with flags). */
            filter = argv[i];
            fset = 1;
        } else {
            rc |= run_file(argv[i], filter ? filter : ".", raw, pretty);
            ++nfiles;
        }
    }
    if (!filter)
        filter = ".";
    if (!nfiles)
        rc |= run_stdin(filter, raw, pretty);
    return rc != 0;
}

#ifndef JQ_TEST_MAIN
int main(int argc, char *argv[])
{
    if (cli_help(argc, argv, CLI_H_PLAIN)) {
        fputs("usage: jq [-r] [-c] [filter] [file ...]\n", stderr);
        return 0;
    }
    return jq_run(argc, argv);
}
#endif
