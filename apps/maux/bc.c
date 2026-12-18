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
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "bc_core.h"

static bc_ctx g_c;
static char g_line[BC_LINE_MAX + 2];

/* A2-1779: batched output behind the per-char callback (512-byte
 * buffer, flushed after every printed statement, before every stderr
 * diagnostic, and at bc_run exits). */
static unsigned char bc_buf[512];
static unsigned bc_len;

static void bc_flush(void)
{
    if (bc_len) {
        if (write(1, bc_buf, bc_len) < 0) {}
        bc_len = 0;
    }
}

static void put(void *ctx, char ch)
{
    (void)ctx;
    if (bc_len == sizeof bc_buf)
        bc_flush();
    bc_buf[bc_len++] = (unsigned char)ch;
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
                    bc_flush();
                    fprintf(stderr, "bc: %s\n", g_c.err);
                } else if (ps.tok.type != BC_T_END) {
                    bc_flush();
                    fprintf(stderr, "bc: trailing characters\n");
                } else if (is_expr) {
                    bc_print(&g_c, out, put, 0);
                    put(0, '\n');
                    bc_flush();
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

static void run_file(FILE *f)
{
    while (fgets(g_line, (int)sizeof g_line, f)) {
        if (!strchr(g_line, '\n') && !feof(f)) {
            /* Over-long line: drain it, then fail it as one unit. */
            int ch;

            fprintf(stderr, "bc: line too long\n");
            do {
                ch = fgetc(f);
            } while (ch != EOF && ch != '\n');
            continue;
        }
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
            FILE *f = !strcmp(argv[i], "-") ? stdin : fopen(argv[i], "r");

            if (!f) {
                fprintf(stderr, "bc: cannot open %s\n", argv[i]);
                return 1;
            }
            run_file(f);
            if (f != stdin)
                fclose(f);
            ++files;
        } else {
            fprintf(stderr, "bc: unknown flag %s\n", argv[i]);
            return 2;
        }
    }
    if (!files)
        run_file(stdin);
    return 0;
}

#ifndef BC_TEST_MAIN
int main(int argc, char *argv[])
{
    return bc_run(argc, argv);
}
#endif
