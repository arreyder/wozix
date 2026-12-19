/* bc -- tiny interactive calculator (A2-649).
 *
 *   bc [file ...]
 *
 * Reads ;- and newline-separated statements from the files (or stdin):
 * assignments (`a = 1 + 2`, `scale = 4`, `ibase = 16`), bare expressions
 * (printed), `scale`/`ibase`/`obase` variables, single-letter variables,
 * + - * / % ^, unary minus and parentheses. Errors go to stderr; a bad
 * statement is skipped, the rest of the line still runs, and the exit
 * status is 0 unless no output could be produced... in fact bc always
 * exits 0: even errors are just diagnostics for the next statement.
 *
 * Limits: int32 mantissas (overflow is an error, never a wrap), scale
 * 0..9, bases 2..16, lines <= 511 bytes. Fractions beyond the cap are
 * truncated.
 */
#include <fcntl.h>
#include <unistd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bc_core.h"

static bc_ctx g_c;
static char g_line[BC_LINE_MAX + 2];

static void put(void *ctx, char ch)
{
    (void)ctx;
    putchar(ch);
}

/* Run all ;-separated statements on one line. */
static void run_line(const char *line)
{
    char stmt[BC_LINE_MAX + 2];
    unsigned n = 0, i = 0;

    for (;;) {
        char ch = line[i++];

        if (ch == ';' || ch == '\0') {
            if (n) {
                bc_parse ps;
                bc_num out;
                int is_expr = 0;

                stmt[n] = 0;
                ps.ctx = &g_c;
                ps.p = stmt;
                if (bc_stmt(&ps, &out, &is_expr) < 0) {
                    fprintf(stderr, "bc: %s\n", g_c.err);
                } else if (ps.tok.type != BC_T_END) {
                    fprintf(stderr, "bc: trailing characters\n");
                } else if (is_expr) {
                    bc_print(&g_c, out, put, 0);
                    putchar('\n');
                }
                n = 0;
            }
            if (!ch)
                return;
        } else if (ch == '\n' || ch == '\r') {
            continue;
        } else {
            if (n < sizeof stmt - 1)
                stmt[n++] = ch;
            else {
                fprintf(stderr, "bc: line too long\n");
                return;
            }
        }
    }
}

/* A2-1744: raw read replaces stdio here -- the guest libc fopen needs heap
 * the process may not have (the A2-1643 inetd lesson) and the A2-1740
 * smoke showed the same for service/jq.  maux text arrives high-bit set
 * with CR ends, so mask + translate like the other text tools. */
static void run_fd(int fd)
{
    char buf[256];
    unsigned len = 0;
    int n, i, skip = 0;

    for (;;) {
        n = (int)read(fd, buf, sizeof buf);
        if (n < 0) {
            fprintf(stderr, "bc: read error\n");
            return;
        }
        if (n == 0)
            break;
        for (i = 0; i < n; ++i) {
            char c = (char)(buf[i] & 0x7f);

            if (c == '\r')
                c = '\n';
            if (c == '\n') {
                if (!skip && len) {
                    g_line[len] = 0;
                    run_line(g_line);
                }
                skip = 0;
                len = 0;
                continue;
            }
            if (skip)
                continue;
            if (len <= BC_LINE_MAX)
                g_line[len++] = c;
            else {
                /* Over-long line: fail it as one unit, skip to the end. */
                fprintf(stderr, "bc: line too long\n");
                skip = 1;
                len = 0;
            }
        }
    }
    if (!skip && len) {
        g_line[len] = 0;
        run_line(g_line);
    }
}

static void usage(void)
{
    fputs("usage: bc [file ...]\n", stderr);
}

int bc_run(int argc, char *argv[])
{
    int i, files = 0;

    bc_init(&g_c);
    for (i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "-h") || !strcmp(argv[i], "--help")) {
            usage();
            return 0;
        }
        if (!strcmp(argv[i], "-") || argv[i][0] != '-') {
            int fd = 0;

            if (strcmp(argv[i], "-")) {
                fd = open(argv[i], O_RDONLY);
                if (fd < 0) {
                    fprintf(stderr, "bc: cannot open %s\n", argv[i]);
                    return 1;
                }
            }
            run_fd(fd);
            if (fd != 0)
                close(fd);
            ++files;
        } else {
            fprintf(stderr, "bc: unknown flag %s\n", argv[i]);
            return 2;
        }
    }
    if (!files)
        run_fd(0);
    return 0;
}

#ifndef BC_TEST_MAIN
int main(int argc, char *argv[])
{
    return bc_run(argc, argv);
}
#endif
