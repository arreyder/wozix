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
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "tinyfmt.h"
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
                    tf_puts(2, "bc: ");
                    tf_puts(2, g_c.err);
                    tf_putc(2, '\n');
                } else if (ps.tok.type != BC_T_END) {
                    bc_flush();
                    tf_puts(2, "bc: trailing characters\n");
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
                bc_flush();
                tf_puts(2, "bc: line too long\n");
                return;
            }
        }
    }
}

/* A2-1822: raw input with the maux text decode.  fopen()/fgets() read fd>=3
 * files with the storage bytes untouched (rw.c decodes fds 0-2 only), so
 * `bc file` on a card file was a parse error; the libc fopen also needed
 * guest heap (the A2-1744/A2-1785 class).  Decode each chunk exactly as
 * rw.c does for fds 0-2 (A2-1782): mask 0x7F, 0x0D/0x8D -> LF. */
struct rd {
    int fd;
    unsigned char buf[256];
    unsigned pos, len;
};

static int rd_getc(struct rd *r)
{
    if (r->pos >= r->len) {
        int n = (int)read(r->fd, r->buf, sizeof r->buf);
        unsigned i;

        if (n <= 0)
            return -1;
        for (i = 0; i < (unsigned)n; i++) {
            unsigned char c = (unsigned char)(r->buf[i] & 0x7F);
            r->buf[i] = (unsigned char)(c == '\r' ? '\n' : c);
        }
        r->len = (unsigned)n;
        r->pos = 0;
    }
    return r->buf[r->pos++];
}

/* fgets() line semantics: collect up to sizeof g_line - 1 chars into
 * g_line; a longer line is diagnosed once and drained (fgets' "no newline
 * and not EOF" case). */
static void run_fd(int fd)
{
    struct rd r;
    unsigned n = 0;

    r.fd = fd;
    r.pos = r.len = 0;
    for (;;) {
        int ch = rd_getc(&r);

        if (n == sizeof g_line - 1) {
            int drain = ch;

            bc_flush();
            tf_puts(2, "bc: line too long\n");
            while (drain >= 0 && drain != '\n')
                drain = rd_getc(&r);
            n = 0;
            continue;
        }
        if (ch < 0) {
            if (n) {
                g_line[n] = 0;
                run_line(g_line);
            }
            break;
        }
        g_line[n++] = (char)ch;
        if (ch == '\n') {
            g_line[n] = 0;
            run_line(g_line);
            n = 0;
        }
    }
}

static void usage(void)
{
    tf_puts(2, "usage: bc [file ...]\n");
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
            int fd = !strcmp(argv[i], "-") ? 0 : open(argv[i], O_RDONLY);

            if (fd < 0) {
                tf_puts(2, "bc: cannot open ");
                tf_puts(2, argv[i]);
                tf_putc(2, '\n');
                return 1;
            }
            run_fd(fd);
            if (fd != 0)
                close(fd);
            ++files;
        } else {
            tf_puts(2, "bc: unknown flag ");
            tf_puts(2, argv[i]);
            tf_putc(2, '\n');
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
