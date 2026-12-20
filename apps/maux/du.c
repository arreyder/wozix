/* du -- estimate file space usage (A2-699, M7+ Minix userland).
 *
 *   du [-a] [-s] [-k] [path...]
 *
 * Walks each path with opendir(3)/readdir(3), summing 512-byte blocks
 * rounded up to 1 KiB per file (guest dirent blocks when present,
 * lstat(2) otherwise; A2-1987). Prints one "<kb>\t<path>" line per
 * directory (and per file argument); -s prints only the per-argument
 * total. -k is accepted for compatibility (1K blocks are the only unit
 * here). -a (A2-2249) also writes one line per regular file found
 * during the walk. Hardlinked files are counted once per reference
 * (no dedup).
 * Symlinks are not followed. Exit 0, 1 on any unreadable entry, 2 usage.
 */

#include "cli_help.h"
#include <dirent.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#include "tinyfmt.h"

#include "du_core.h"

#define DU_MAX_DEPTH 4
#define DU_PATH_LEN 192

static char path_pool[DU_MAX_DEPTH][DU_PATH_LEN];
static struct du_opts opts;
static int rc;

/* A2-1766: one formatted line, one write().  tinyfmt's tf_u32 issued a
 * 1-byte write() per digit and tf_puts/tf_putc two more, so every printed
 * entry cost ~10 guest writes; the line is now assembled in a static
 * buffer (pair-table digits, pattern #40 family) and written once. */
static const char du_dec2[201] =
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
static char du_line[224];

static void print_total(unsigned long kb, const char *path)
{
    char dig[20];
    int nd = 0, n = 0;
    unsigned long v = kb;
    if (v == 0) {
        dig[nd++] = '0';
    } else {
        while (v >= 100UL) {
            unsigned long q = v / 100UL;
            unsigned r = (unsigned)(v - q * 100UL);
            dig[nd++] = du_dec2[r * 2 + 1];
            dig[nd++] = du_dec2[r * 2];
            v = q;
        }
        if (v >= 10UL) {
            unsigned r = (unsigned)v;
            dig[nd++] = du_dec2[r * 2 + 1];
            dig[nd++] = du_dec2[r * 2];
        } else {
            dig[nd++] = (char)('0' + (int)v);
        }
    }
    while (nd > 0)
        du_line[n++] = dig[--nd];
    du_line[n++] = '\t';
    while (*path && n < (int)sizeof du_line - 2)
        du_line[n++] = *path++;
    if (*path) {   /* over-long argv path: flush prefix, slow tail */
        if (write(1, du_line, (unsigned)n) < 0) {}
        tf_puts(1, path);
        tf_nl(1);
        return;
    }
    du_line[n++] = '\n';
    if (write(1, du_line, (unsigned)n) < 0) {}
}

/* A2-1987: on the guest, readdir(3) already carries each entry's type
 * and 512-byte block count from the directory block itself (sdk dir.c
 * BLOCKS(e)/d_type, zero extra syscalls). The old walk issued lstat()
 * per entry -- GET_FILE_INFO + OPEN + GET_EOF + CLOSE plus a kernel
 * path re-walk from the root -- which dominated `du /bin` (212 files,
 * ~143 s in RC5). Trust the dirent when it is meaningful: regular files
 * always (a 0-blocks/nonzero-size entry falls back to lstat), and
 * directories only with a nonzero block count (synthetic volume/root
 * entries carry 0 and keep the old lstat accounting). Everything else
 * (DT_UNKNOWN, links, devices) keeps the lstat path unchanged. Host
 * builds have no d_blocks in dirent(3), so they keep the old path. */
#if defined(__mos__) || defined(__CC65__)
#define DU_DENT_BLOCKS 1
#else
#define DU_DENT_BLOCKS 0
#endif

static unsigned long du_walk(const char *path, int depth, int is_arg);

/* Walk an already-stat'ed directory whose own space is `total` KiB. */
static unsigned long du_walk_dir(const char *path, int depth, unsigned long total)
{
    DIR *d;
    struct dirent *de;

    d = opendir(path);
    if (!d) {
        tf_puts(2, "du: cannot open '");
        tf_puts(2, path);
        tf_puts(2, "'\n");
        rc = 1;
        /* A2-1942 (F4): still emit this directory's own total so a
         * failed open does not swallow valid entries already walked. */
        if (!opts.summarize)
            print_total(total, path);
        return total;
    }
    while ((de = readdir(d)) != (struct dirent *)0) {
        const char *name = de->d_name;
        char *child;
        unsigned n = 0;
        if (name[0] == '\0')
            continue;
        if (name[0] == '.' && (name[1] == '\0' ||
            (name[1] == '.' && name[2] == '\0')))
            continue;
        if (depth + 1 >= DU_MAX_DEPTH) {
            tf_puts(2, "du: path too deep at '");
            tf_puts(2, path);
            tf_puts(2, "'\n");
            rc = 1;
            continue;
        }
        child = path_pool[depth + 1];
        while (path[n] && n < DU_PATH_LEN - 2) {
            child[n] = path[n];
            n++;
        }
        if (n == 0 || child[n - 1] != '/')
            child[n++] = '/';
        {
            unsigned k = 0;
            while (name[k] && n < DU_PATH_LEN - 1)
                child[n++] = name[k++];
        }
        child[n] = '\0';
#if DU_DENT_BLOCKS
        if (de->d_type == DT_REG &&
            !(de->d_blocks == 0 && de->d_size != 0)) {
            /* Free dirent blocks: no lstat, no path re-walk. Regular
             * files under a directory are only summed, unless -a asks
             * for one printed line per file as well (A2-2249). */
            {
                unsigned long kb =
                    du_kb_from_blocks512((unsigned long)de->d_blocks);
                if (opts.all && !opts.summarize)
                    print_total(kb, child);
                total += kb;
            }
            continue;
        }
        if (de->d_type == DT_DIR && de->d_blocks != 0) {
            total += du_walk_dir(child, depth + 1,
                                 du_kb_from_blocks512((unsigned long)de->d_blocks));
            continue;
        }
#endif
        total += du_walk(child, depth + 1, 0);
    }
    closedir(d);
    if (!opts.summarize)
        print_total(total, path);
    return total;
}

static unsigned long du_walk(const char *path, int depth, int is_arg)
{
    struct stat st;
    unsigned long total = 0;

    if (lstat(path, &st) != 0) {
        tf_puts(2, "du: cannot stat '");
        tf_puts(2, path);
        tf_puts(2, "'\n");
        rc = 1;
        return 0;
    }
    total += du_kb_from_blocks512((unsigned long)st.st_blocks);
    if (!S_ISDIR(st.st_mode)) {
        if (!opts.summarize && (is_arg || opts.all))
            print_total(total, path);
        return total;
    }
    return du_walk_dir(path, depth, total);
}

/* A2-1942 (F4): `du tarin` on the guest exited rc=1 with empty
 * stdout (A2-1928). The kernel VFS probe gates on absolute virtual
 * paths (the same CSEG_VPROBE class as chmod F8), while plain
 * relative operands pass through the SDK unchanged. Absolutize each
 * operand against getcwd() before walking so every lstat/opendir
 * (and every constructed child path) is absolute on the guest.
 * Printed paths for relative operands become absolute; this keeps
 * the operand name in the output. On getcwd failure or overflow the
 * operand is walked unchanged. */
static char du_abs[DU_PATH_LEN + 64];

static const char *du_absolutize(const char *path)
{
    char cwd[64];
    unsigned n = 0, k;

    if (!path || path[0] == '/')
        return path;
    if (getcwd(cwd, sizeof cwd) == (char *)0)
        return path;
    while (cwd[n] && n < sizeof du_abs - 1) {
        du_abs[n] = cwd[n];
        n++;
    }
    if (n > 1 && du_abs[n - 1] == '/')
        --n;
    if ((n == 0 || du_abs[n - 1] != '/') && n < sizeof du_abs - 1)
        du_abs[n++] = '/';
    if (n == 0)
        du_abs[n++] = '/';
    for (k = 0; path[k]; k++) {
        if (n >= sizeof du_abs - 1)
            return path;
        du_abs[n++] = path[k];
    }
    du_abs[n] = '\0';
    return du_abs;
}

int main(int argc, char **argv)
{
    if (cli_help(argc, argv, CLI_H_RESERVED_H)) {
        tf_puts(2, "usage: du [-a] [-s] [-k] [path...]\n");
        return 0;
    }
    int first, nops, i;

    if (du_parse(argc, argv, &opts, &first, &nops) != 0) {
        tf_puts(2, "usage: du [-a] [-s] [-k] [path...]\n");
        return 2;
    }
    rc = 0;
    if (nops == 0) {
        unsigned long t = du_walk(".", 0, 1);
        if (opts.summarize)
            print_total(t, ".");
        return rc;
    }
    for (i = first; i < argc; i++) {
        unsigned long t = du_walk(du_absolutize(argv[i]), 0, 1);
        if (opts.summarize)
            print_total(t, argv[i]);
    }
    return rc;
}
