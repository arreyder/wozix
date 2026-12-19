/* tree -- a compact ASCII directory tree (A2-1070).
 *
 *   tree [-L depth] [dir]
 *
 * Prints dir (default .) and its children with |-- / `-- connectors, at most
 * -L levels deep (default 8, the hard cap; 1 lists only the direct
 * children). Directories are not sorted: the order is the filesystem's, so
 * the output is stable for a given card. The recursive walk is bounded by
 * the depth cap and one small frame per level (no per-directory arrays),
 * which keeps the soft stack tiny. Exit: 0 ok, 1 a directory could not be
 * read, 2 usage.
 */

#include "cli_help.h"
#include <dirent.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <tinyfmt.h>

#include "tree_core.h"

/* A2-1775: batched stdout.  Every line previously cost separate
 * tinyfmt writes for prefix, name, and newline (plus one write per
 * summary digit); fd-1 output now accumulates in a 512-byte buffer
 * flushed when full and at main() exit.  fd-2 diagnostics flush it
 * first to preserve ordering. */
static const char tr_dec2[201] =
    "00010203040506070809"
    "10111213141516171819"
    "20212223242526272829"
    "30313233343536373839"
    "40414243444546474849"
    "50515253545556575859"
    "60616263646566676869"
    "70717273747576777879"
    "80818283848586878889"
    "90919293949596979899";
static char tr_buf[512];
static unsigned tr_olen;

static void tr_flush(void)
{
    if (tr_olen) {
        if (write(1, tr_buf, tr_olen) < 0) {}
        tr_olen = 0;
    }
}

static void tr_ch(char c)
{
    if (tr_olen == sizeof tr_buf)
        tr_flush();
    tr_buf[tr_olen++] = c;
}

static void tr_str(const char *s)
{
    while (*s)
        tr_ch(*s++);
}

static void tr_u(unsigned long v)
{
    char d[20];
    int nd = 0;
    if (v == 0) {
        d[nd++] = '0';
    } else {
        while (v >= 100UL) {
            unsigned long q = v / 100UL;
            unsigned r = (unsigned)(v - q * 100UL);
            d[nd++] = tr_dec2[r * 2 + 1];
            d[nd++] = tr_dec2[r * 2];
            v = q;
        }
        if (v >= 10UL) {
            unsigned r = (unsigned)v;
            d[nd++] = tr_dec2[r * 2 + 1];
            d[nd++] = tr_dec2[r * 2];
        } else {
            d[nd++] = (char)('0' + (int)v);
        }
    }
    while (nd > 0)
        tr_ch(d[--nd]);
}

static char tr_path[TR_MAX_PATH];
static unsigned tr_len;
static unsigned char tr_anc[TR_MAX_DEPTH];
static unsigned long tr_dirs, tr_files;
static int tr_errors, tr_maxdepth = TR_MAX_DEPTH;

static void tr_usage(void)
{
    tf_puts(2, "usage: tree [-L depth] [dir]\n");
}

/* Append "/name" to tr_path (no second slash after a trailing one).
 * Returns the length to restore on success, or 0 when it does not fit. */
static int tr_push(const char *name)
{
    unsigned n = (unsigned)strlen(name);
    unsigned old = tr_len;
    unsigned need = old + ((old && tr_path[old - 1] == '/') ? 0 : 1) + n + 1;

    if (need > sizeof tr_path)
        return 0;
    if (!old || tr_path[old - 1] != '/')
        tr_path[tr_len++] = '/';
    memcpy(tr_path + tr_len, name, n + 1);
    tr_len += n;
    return (int)old;
}

static void tr_walk(int depth)
{
    DIR *d;
    struct dirent *cur;

    d = opendir(tr_path);
    if (!d) {
        tr_flush();
        tf_puts(2, "tree: ");
        tf_puts(2, tr_path);
        tf_puts(2, ": cannot read\n");
        tr_errors = 1;
        return;
    }
    cur = readdir(d);
    for (;;) {
        struct dirent *next;
        char name[31];           /* A2-1920: Minix v2 names reach 30 chars */
        unsigned char dtype, isdir;
        int last, restore;

        /* A2-1822: skip "." and ".." before deciding whether the current
         * entry is the last one.  The old raw peek made `last` depend on
         * whether readdir happened to return a dot entry right after a real
         * one -- per-directory hash order means a last real child printed
         * "|-- " whenever a dot entry followed it (nested levels always
         * did).  Peeking the next *real* entry fixes the connectors. */
        while (cur && (!strcmp(cur->d_name, ".") ||
                       !strcmp(cur->d_name, "..")))
            cur = readdir(d);
        if (!cur)
            break;
        /* A2-1835: sdk/maux readdir() returns one shared per-DIR slot
         * (&d->ent.p), so copy the entry out BEFORE the lookahead readdir()
         * can overwrite it.  Holding `cur` across the peek printed the
         * *next* entry's name (shifted list, duplicated last entry) on
         * guest; glibc's per-entry buffers hid that on the host. */
        memcpy(name, cur->d_name, sizeof name);
        name[sizeof name - 1] = 0;
        dtype = (unsigned char)cur->d_type;

        next = readdir(d);
        while (next && (!strcmp(next->d_name, ".") ||
                        !strcmp(next->d_name, "..")))
            next = readdir(d);
        last = next == 0;

        isdir = (unsigned char)(dtype == DT_DIR);
        if (dtype == DT_UNKNOWN) {
            struct stat st;
            int r = tr_push(name);

            isdir = (unsigned char)(r && stat(tr_path, &st) == 0 &&
                                    S_ISDIR(st.st_mode));
            if (r)
                tr_path[tr_len = (unsigned)r] = 0;
        }
        /* A2-1775: prefix appended straight into the output buffer
         * (same bytes as tr_prefix into pre[] + tr_str, one less pass) */
        {
            unsigned di;
            for (di = 1; di < (unsigned)depth; ++di)
                tr_str(tr_anc[di - 1] ? "    " : "|   ");
            tr_str(last ? "`-- " : "|-- ");
            tr_str(name);
            tr_ch('\n');
        }
        if (isdir) {
            tr_dirs++;
            restore = tr_push(name);
            if (restore && depth < tr_maxdepth) {
                tr_anc[depth - 1] = (unsigned char)last;
                tr_walk(depth + 1);
            }
            if (restore)
                tr_path[tr_len = (unsigned)restore] = 0;
        } else {
            tr_files++;
        }
        if (last)
            break;
        cur = next;
    }
    closedir(d);
}

int main(int argc, char **argv)
{
    if (cli_help(argc, argv, CLI_H_PLAIN)) {
        tr_usage();
        return 0;
    }
    const char *dir = 0;
    int i;

    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-L") && i + 1 < argc) {
            const char *v = argv[++i];
            int n = 0;

            while (*v >= '0' && *v <= '9')
                n = n * 10 + (*v++ - '0');
            if (*v || n < 1 || n > TR_MAX_DEPTH) {
                tr_usage();
                return 2;
            }
            tr_maxdepth = n;
        } else if (argv[i][0] == '-' && argv[i][1]) {
            tr_usage();
            return 2;
        } else if (!dir) {
            dir = argv[i];
        } else {
            tr_usage();
            return 2;
        }
    }
    if (!dir)
        dir = ".";
    tr_len = (unsigned)strlen(dir);
    if (tr_len == 0 || tr_len >= sizeof tr_path) {
        tf_puts(2, "tree: path too long\n");
        return 2;
    }
    strcpy(tr_path, dir);
    while (tr_len > 1 && tr_path[tr_len - 1] == '/')
        tr_path[--tr_len] = 0;
    tr_str(tr_path);
    tr_ch('\n');
    tr_walk(1);
    tr_ch('\n');
    tr_u(tr_dirs);
    tr_str(" directories, ");
    tr_u(tr_files);
    tr_str(" files\n");
    tr_flush();
    return tr_errors ? 1 : 0;
}
