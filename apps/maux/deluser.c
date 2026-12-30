/* deluser -- remove a user from /etc/passwd (A2-1070).
 *
 *   deluser [-r] name
 *
 * Removes the user's line (atomic rewrite, as adduser). -r also removes the
 * home directory, recursively and depth-bounded; the user is removed first,
 * so a home that cannot be removed leaves the card consistent and is
 * reported. root (uid 0) is never removed, and a home of "/" is refused.
 * Installed 0700 (root's tool); run it through doas. Exit: 0 ok, 1 refused
 * or a home that could not be removed, 2 usage.
 */

#include "cli_help.h"
#include <dirent.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "tinyfmt.h"
#include "userdb_core.h"

#define UD_MAX_DEPTH 8

static void usage(void)
{
    tf_puts(2, "usage: deluser [-r] name\n");
}

/* Remove a directory tree, no deeper than UD_MAX_DEPTH. One small frame per
 * level, no per-directory arrays. 0 ok, -1 something could not be removed. */
static int ud_rmtree(const char *path, int depth)
{
    DIR *d;
    struct dirent *e;
    /* A2-1920: child sits at function scope, not in the loop.  The wider
     * struct dirent (d_name[31]) made ld.lld's Greedy Register Allocator
     * assert in SplitKit.cpp:743 (enterIntvAfter) on the in-loop form; the
     * buffer is fully written before each use either way. */
    char child[96];
    int rc = 0;

    if (depth > UD_MAX_DEPTH)
        return -1;
    d = opendir(path);
    if (!d)
        return -1;
    while ((e = readdir(d)) != 0) {
        unsigned n = (unsigned)strlen(path), en = (unsigned)strlen(e->d_name);
        int isdir = e->d_type == DT_DIR;

        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
            continue;
        if (n + 1 + en + 1 > sizeof child) {
            rc = -1;
            continue;
        }
        memcpy(child, path, n);
        child[n] = '/';
        memcpy(child + n + 1, e->d_name, en + 1);
        if (e->d_type == DT_UNKNOWN) {
            struct stat st;

            isdir = stat(child, &st) == 0 && S_ISDIR(st.st_mode);
        }
        if (isdir) {
            if (ud_rmtree(child, depth + 1) || rmdir(child))
                rc = -1;
        } else if (unlink(child)) {
            rc = -1;
        }
    }
    closedir(d);
    if (rmdir(path))
        rc = -1;
    return rc;
}

int main(int argc, char **argv)
{
    if (cli_help(argc, argv, CLI_H_PLAIN)) {
        usage();
        return 0;
    }
    struct pwdb_ent e;
    const char *name = 0;
    int rmhome = 0, i, r;

    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-r")) {
            rmhome = 1;
        } else if (argv[i][0] == '-' && argv[i][1]) {
            usage();
            return 2;
        } else if (!name) {
            name = argv[i];
        } else {
            usage();
            return 2;
        }
    }
    if (!name) {
        usage();
        return 2;
    }
    if (pwdb_lock()) {
        tf_puts(2, "deluser: /etc/passwd is locked\n");
        return 1;
    }
    if (pwdb_load()) {
        pwdb_unlock();
        tf_puts(2, "deluser: cannot read /etc/passwd\n");
        return 1;
    }
    if (pwdb_find(name, &e)) {
        pwdb_unlock();
        tf_puts(2, "deluser: no such user\n");
        return 1;
    }
    if (e.uid == 0) {
        pwdb_unlock();
        tf_puts(2, "deluser: refusing to remove root\n");
        return 1;
    }
    udb_remove(&e);
    r = pwdb_commit();
    pwdb_unlock();
    if (r) {
        tf_puts(2, "deluser: cannot write /etc/passwd\n");
        return 1;
    }
    if (rmhome && e.dir[0] && strcmp(e.dir, "/")) {
        if (ud_rmtree(e.dir, 1)) {
            tf_puts(2, "deluser: user removed, but cannot remove ");
            tf_puts(2, e.dir);
            tf_nl(2);
            return 1;
        }
    }
    tf_puts(1, "deluser: removed ");
    tf_puts(1, name);
    tf_nl(1);
    return 0;
}
