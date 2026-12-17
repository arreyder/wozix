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
        tf_puts(2, "tree: ");
        tf_puts(2, tr_path);
        tf_puts(2, ": cannot read\n");
        tr_errors = 1;
        return;
    }
    cur = readdir(d);
    while (cur) {
        struct dirent *next;
        char name[16], pre[TR_MAX_DEPTH * 4 + 8];
        unsigned char isdir;
        int last, restore;

        memcpy(name, cur->d_name, sizeof name);
        name[sizeof name - 1] = 0;
        isdir = (unsigned char)(cur->d_type == DT_DIR);
        if (cur->d_type == DT_UNKNOWN) {
            struct stat st;
            int r = tr_push(name);

            isdir = (unsigned char)(r && stat(tr_path, &st) == 0 &&
                                    S_ISDIR(st.st_mode));
            if (r)
                tr_path[tr_len = (unsigned)r] = 0;
        }
        next = readdir(d);
        last = next == 0;
        if (!strcmp(name, ".") || !strcmp(name, "..")) {
            if (last)
                break;
            cur = next;
            continue;
        }
        if (tr_prefix(pre, sizeof pre, tr_anc, depth, last) == 0) {
            tf_puts(1, pre);
            tf_puts(1, name);
            tf_nl(1);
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
    tf_puts(1, tr_path);
    tf_nl(1);
    tr_walk(1);
    tf_nl(1);
    tf_u32(1, tr_dirs);
    tf_puts(1, " directories, ");
    tf_u32(1, tr_files);
    tf_puts(1, " files\n");
    return tr_errors ? 1 : 0;
}
