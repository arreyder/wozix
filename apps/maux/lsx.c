/* lsx -- POSIX-style ls (A2-704, M7+ Minix userland).
 *
 *   lsx [-lani−dR1] [path...]
 *
 * Named lsx (not ls) so it never shadows the native maux `ls` on any
 * image; the native ls keeps its own device heuristics. This tool is
 * the testable C core the Minix root will want later.
 *
 *   -l  long format: type+perms (incl. s/S/t/T), nlink, owner/group
 *       (names via /etc/passwd+/etc/group, numeric with -n or on lookup
 *       miss), size, fixed "YYYY-MM-DD HH:MM" mtime, name, and
 *       "-> target" for symlinks (omitted when readlink is ENOSYS).
 *   -a  include dot entries (and . / ..)   -i  inode number ('?' when
 *       stat carries none — the SDK zeroes st_ino today)
 *   -d  list directories themselves        -R  recurse (depth < 4)
 *   -n  numeric uid/gid                    -1  one per line (console default)
 *
 * Entries are collected (cap LSX_MAX_ENTRIES), sorted by name, then
 * statted for display. Symlink operands are listed, not followed.
 * Date dashes mean stat carried no date (st_mtime == 0 through GFI).
 * Exit: 0 ok, 1 any operand/entry error, 2 usage.
 */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#include "tinyfmt.h"

#include "lsx_core.h"

#define LSX_PATH_LEN 192

static char passwd_buf[2048];
static char group_buf[1024];
static char names[LSX_MAX_ENTRIES][LSX_NAME_CAP];
static char path_pool[LSX_MAX_DEPTH + 1][LSX_PATH_LEN];
static char link_buf[128];
static struct lsx_opts opts;
static int rc;
static int operand_count;

static int slurp(const char *path, char *buf, int cap)
{
    int fd = open(path, O_RDONLY);
    int n = 0;
    if (fd < 0)
        return 0;
    while (n < cap - 1) {
        int r = read(fd, buf + n, (unsigned)(cap - 1 - n));
        if (r <= 0)
            break;
        n += r;
    }
    close(fd);
    buf[n] = '\0';
    return n;
}

static void print_owner(unsigned long id, const char *text, int len)
{
    char name[32];
    if (!opts.numeric &&
        lsx_name_for_id(text, len, id, name, (int)sizeof name) == 0)
        tf_puts(1, name);
    else
        tf_u32(1, id);
}

static void print_entry(const char *display, const struct stat *st,
                        const char *fullpath)
{
    if (opts.inode) {
        if (st->st_ino == 0)
            tf_putc(1, '?');
        else
            tf_u32(1, (unsigned long)st->st_ino);
        tf_putc(1, ' ');
    }
    if (opts.long_fmt) {
        char perm[11];
        char date[17];
        lsx_perm_string((unsigned)st->st_mode, perm);
        tf_puts(1, perm);
        tf_putc(1, ' ');
        tf_u32(1, (unsigned long)st->st_nlink);
        tf_putc(1, ' ');
        print_owner((unsigned long)st->st_uid, passwd_buf,
                    (int)strlen(passwd_buf));
        tf_putc(1, ' ');
        print_owner((unsigned long)st->st_gid, group_buf,
                    (int)strlen(group_buf));
        tf_putc(1, ' ');
        tf_u32(1, (unsigned long)st->st_size);
        tf_putc(1, ' ');
        lsx_format_date((unsigned long)st->st_mtime, date);
        tf_puts(1, date);
        tf_putc(1, ' ');
    }
    tf_puts(1, display);
    if (opts.long_fmt && (st->st_mode & 0170000u) == 0120000u) {
        /* Raw mode check, not S_ISLNK: the SDK macro is 0 (no links on
         * ProDOS) while a Minix stat may still carry S_IFLNK bits. */
        int n = (int)readlink(fullpath, link_buf, sizeof link_buf - 1);
        if (n >= 0) {
            if (n >= (int)sizeof link_buf)
                n = (int)sizeof link_buf - 1;
            link_buf[n] = '\0';
            tf_puts(1, " -> ");
            tf_puts(1, link_buf);
        }
        /* ENOSYS (SDK stub until Phase 3b): omit the arrow cleanly. */
    }
    tf_nl(1);
}

static int join_path(char *dst, const char *dir, const char *name)
{
    unsigned n = 0;
    while (dir[n] && n < LSX_PATH_LEN - 2) {
        dst[n] = dir[n];
        n++;
    }
    if (n == 0 || dst[n - 1] != '/')
        dst[n++] = '/';
    while (*name && n < LSX_PATH_LEN - 1)
        dst[n++] = *name++;
    dst[n] = '\0';
    return *name != '\0';
}

static void list_dir(const char *path, int depth);

static void list_dir(const char *path, int depth)
{
    DIR *d;
    struct dirent *de;
    int count = 0, truncated = 0, i;

    d = opendir(path);
    if (!d) {
        tf_puts(2, "lsx: cannot open '");
        tf_puts(2, path);
        tf_puts(2, "'\n");
        rc = 1;
        return;
    }
    if (opts.recursive && depth > 0) {
        tf_puts(1, path);
        tf_puts(1, ":\n");
    } else if (operand_count > 1 && depth == 0) {
        tf_puts(1, path);
        tf_puts(1, ":\n");
    }
    while ((de = readdir(d)) != (struct dirent *)0) {
        const char *name = de->d_name;
        int is_dot = name[0] == '.' &&
                     (name[1] == '\0' || (name[1] == '.' && name[2] == '\0'));
        unsigned k = 0;
        if (is_dot && !opts.all)
            continue;
        if (name[0] == '.' && !is_dot && !opts.all)
            continue;
        if (count >= LSX_MAX_ENTRIES) {
            truncated = 1;
            continue;
        }
        while (name[k] && k < LSX_NAME_CAP - 1) {
            names[count][k] = name[k];
            k++;
        }
        names[count][k] = '\0';
        count++;
    }
    closedir(d);
    if (truncated) {
        tf_puts(2, "lsx: '");
        tf_puts(2, path);
        tf_puts(2, "': listing truncated at 128 entries\n");
        rc = 1;
    }
    lsx_sort_names(names, count);
    {
        char *child = path_pool[depth + 1];
        for (i = 0; i < count; i++) {
            struct stat st;
            if (join_path(child, path, names[i])) {
                tf_puts(2, "lsx: path too long at '");
                tf_puts(2, names[i]);
                tf_puts(2, "'\n");
                rc = 1;
                continue;
            }
            if (lstat(child, &st) != 0) {
                tf_puts(2, "lsx: cannot stat '");
                tf_puts(2, child);
                tf_puts(2, "'\n");
                rc = 1;
                continue;
            }
            print_entry(names[i], &st, child);
        }
    }
    if (opts.recursive && lsx_depth_ok(depth + 1)) {
        char *child = path_pool[depth + 1];
        for (i = 0; i < count; i++) {
            struct stat st;
            const char *name = names[i];
            if (name[0] == '.' &&
                (name[1] == '\0' || (name[1] == '.' && name[2] == '\0')))
                continue;
            if (join_path(child, path, name))
                continue;
            if (lstat(child, &st) != 0)
                continue;
            if ((st.st_mode & 0170000u) == 0040000u) {
                tf_nl(1);
                list_dir(child, depth + 1);
            }
        }
    }
}

int main(int argc, char **argv)
{
    int first, i, nops;
    int have_dirs = 0;

    if (lsx_parse(argc, argv, &opts, &first) != 0) {
        tf_puts(2, "usage: lsx [-lani-dR1] [path...]\n");
        return 2;
    }
    (void)slurp("/etc/passwd", passwd_buf, (int)sizeof passwd_buf);
    (void)slurp("/etc/group", group_buf, (int)sizeof group_buf);
    rc = 0;
    nops = argc - first;
    operand_count = nops > 0 ? nops : 1;

    if (nops == 0) {
        list_dir(".", 0);
        return rc;
    }
    /* Pass 1: operands that are not descended (files, -d dirs, errors). */
    for (i = first; i < argc; i++) {
        struct stat st;
        if (lstat(argv[i], &st) != 0) {
            tf_puts(2, "lsx: cannot access '");
            tf_puts(2, argv[i]);
            tf_puts(2, "'\n");
            rc = 1;
            continue;
        }
        if ((st.st_mode & 0170000u) == 0040000u && !opts.dir_only) {
            have_dirs = 1;
            continue;
        }
        print_entry(argv[i], &st, argv[i]);
    }
    /* Pass 2: descend directory operands in order. */
    if (have_dirs) {
        for (i = first; i < argc; i++) {
            struct stat st;
            if (lstat(argv[i], &st) != 0)
                continue;
            if ((st.st_mode & 0170000u) != 0040000u || opts.dir_only)
                continue;
            if (operand_count > 1)
                tf_nl(1);
            list_dir(argv[i], 0);
        }
    }
    return rc;
}
