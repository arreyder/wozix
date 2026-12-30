/* adduser -- add a user to /etc/passwd (A2-1070).
 *
 *   adduser [-u uid] [-g gid] [-d dir] [-s shell] name
 *
 * The new line is name:*:uid:gid::dir:shell (* = locked until chpasswd sets
 * a password). uid defaults to the first free one at or above 1000, gid to
 * 100 (users), dir to the user's home directory, shell to /bin/msh. The home
 * directory is created (0755) and chowned to the new user after the passwd file is
 * rewritten atomically (lock, /etc/passwd.new, rename). Refuses an invalid
 * or duplicate name and a uid already in use. Installed 0700 (root's tool);
 * run it through doas. Exit: 0 ok, 1 refused, 2 usage.
 */

#include "cli_help.h"
#include <errno.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "tinyfmt.h"
#include "userdb_core.h"

static void usage(void)
{
    tf_puts(2, "usage: adduser [-u uid] [-g gid] [-d dir] [-s shell] name\n");
}

static int parse_u(const char *s, unsigned *out)
{
    unsigned v = 0;

    if (!s || !*s)
        return -1;
    while (*s) {
        if (*s < '0' || *s > '9')
            return -1;
        v = v * 10 + (unsigned)(*s++ - '0');
        if (v > UDB_UID_MAX)
            return -1;
    }
    *out = v;
    return 0;
}

int main(int argc, char **argv)
{
    if (cli_help(argc, argv, CLI_H_PLAIN)) {
        usage();
        return 0;
    }
    static char dir[48], shell[32], line[160];
    const char *name = 0;
    unsigned uid = 0, gid = 100;
    int have_uid = 0, i, r;

    for (i = 1; i < argc; i++) {
        const char *a = argv[i];

        if (!strcmp(a, "-u") && i + 1 < argc) {
            if (parse_u(argv[++i], &uid)) {
                usage();
                return 2;
            }
            have_uid = 1;
        } else if (!strcmp(a, "-g") && i + 1 < argc) {
            if (parse_u(argv[++i], &gid)) {
                usage();
                return 2;
            }
        } else if (!strcmp(a, "-d") && i + 1 < argc) {
            if (strlen(argv[++i]) >= sizeof dir) {
                usage();
                return 2;
            }
            strcpy(dir, argv[i]);
        } else if (!strcmp(a, "-s") && i + 1 < argc) {
            if (strlen(argv[++i]) >= sizeof shell) {
                usage();
                return 2;
            }
            strcpy(shell, argv[i]);
        } else if (a[0] == '-' && a[1]) {
            usage();
            return 2;
        } else if (!name) {
            name = a;
        } else {
            usage();
            return 2;
        }
    }
    if (!name) {
        usage();
        return 2;
    }
    if (!udb_valid_name(name)) {
        tf_puts(2, "adduser: invalid user name\n");
        return 1;
    }
    if (!dir[0]) {
        strcpy(dir, "/home/");
        strncat(dir, name, sizeof dir - 7);
    }
    if (!shell[0])
        strcpy(shell, "/bin/msh");
    if (pwdb_lock()) {
        tf_puts(2, "adduser: /etc/passwd is locked\n");
        return 1;
    }
    if (pwdb_load()) {
        pwdb_unlock();
        tf_puts(2, "adduser: cannot read /etc/passwd\n");
        return 1;
    }
    {
        struct pwdb_ent e;

        if (pwdb_find(name, &e) == 0) {
            pwdb_unlock();
            tf_puts(2, "adduser: that user already exists\n");
            return 1;
        }
    }
    if (!have_uid)
        uid = udb_next_uid();
    if (uid < 1 || uid > UDB_UID_MAX || udb_uid_used(uid)) {
        pwdb_unlock();
        tf_puts(2, "adduser: uid out of range or already in use\n");
        return 1;
    }
    if (udb_line(line, sizeof line, name, "*", uid, gid, "", dir, shell) < 0 ||
        udb_insert(line)) {
        pwdb_unlock();
        tf_puts(2, "adduser: the new line does not fit /etc/passwd\n");
        return 1;
    }
    r = pwdb_commit();
    pwdb_unlock();
    if (r) {
        tf_puts(2, "adduser: cannot write /etc/passwd\n");
        return 1;
    }
    if (mkdir(dir, 0755) && errno != EEXIST) {
        tf_puts(2, "adduser: user added, but cannot create ");
        tf_puts(2, dir);
        tf_nl(2);
        return 1;
    }
    chown(dir, uid, gid);
    tf_puts(1, "adduser: added ");
    tf_puts(1, name);
    tf_puts(1, " (uid ");
    tf_u32(1, uid);
    tf_puts(1, ", home ");
    tf_puts(1, dir);
    tf_puts(1, ")\n");
    return 0;
}
