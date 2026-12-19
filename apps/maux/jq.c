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
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "jq_core.h"

static jq_ctx g_c;
static uint8_t g_in[JQ_IN_MAX];
static uint16_t g_results[JQ_MAX_RESULTS];

static void put(void *ctx, char ch)
{
    (void)ctx;
    putchar(ch);
}

static void put_raw(const jq_ctx *c, int node)
{
    unsigned i;

    for (i = 0; i < c->node[node].b; ++i)
        putchar((char)c->text[c->node[node].a + i]);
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
        putchar('\n');
    }
    return 0;
}

/* A2-1658: open/read, not fopen -- jq's __heap_start sits inside the 2 KiB
 * soft-stack reserve, so stdio's FILE malloc had no heap: `jq . FILE` failed
 * ("bad value") while stdin worked (the A2-1643 inetd pattern). */
static int run_file(const char *path, const char *filter, int raw, int pretty)
{
    unsigned len = 0;
    int fd = open(path, O_RDONLY);

    if (fd < 0) {
        fprintf(stderr, "jq: cannot open %s\n", path);
        return 1;
    }
    for (;;) {
        uint8_t extra;
        ssize_t r;

        if (len < JQ_IN_MAX)
            r = read(fd, g_in + len, JQ_IN_MAX - len);
        else
            r = read(fd, &extra, 1);        /* probe for overflow */
        if (r <= 0)
            break;
        if (len >= JQ_IN_MAX) {
            close(fd);
            fprintf(stderr, "jq: input too large (max %u bytes)\n",
                    (unsigned)JQ_IN_MAX);
            return 1;
        }
        len += (unsigned)r;
    }
    close(fd);
    {
        /* A2-1658: a guest file is maux text (bit 7 set, CR line ends);
         * stdin arrives already folded by rw.c, a FILE operand did not --
         * that, not the heap, was the "jq: bad value" on `jq . FILE`.
         * Fold the same way; plain-ASCII files pass unchanged. */
        unsigned i;
        for (i = 0; i < len; ++i) {
            uint8_t c = (uint8_t)(g_in[i] & 0x7F);
            g_in[i] = c == 0x0D ? '\n' : c;
        }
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
    int ch;

    while ((ch = getchar()) != EOF) {
        if (len >= JQ_IN_MAX) {
            fprintf(stderr, "jq: input too large (max %u bytes)\n",
                    (unsigned)JQ_IN_MAX);
            return 1;
        }
        g_in[len++] = (uint8_t)ch;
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
