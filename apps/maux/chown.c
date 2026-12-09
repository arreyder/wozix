/* chown -- change file owner/group (A2-697, M7+ Minix userland).
 *
 *   chown owner[:group] file...
 *   chown :group file...
 *
 * Owner/group may be numeric ids or names resolved through /etc/passwd
 * and /etc/group (pure-C parser in chown_core.h). chown(2) is the SDK
 * ENOSYS stub (A2-701) until the VFS grows a setattr path (Phase 3b), so
 * this tool reports "operation not supported" per file today.
 * Exit: 0 ok, 1 any file failed, 2 usage/unknown user or group.
 */
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#include "tinyfmt.h"

#include "chown_core.h"

static char passwd_buf[2048];
static char group_buf[1024];

static int slurp(const char *path, char *buf, int cap)
{
    int fd = open(path, O_RDONLY);
    int n = 0;
    if (fd < 0)
        return 0;                         /* absent file = empty table */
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

static int unsupported(int e)
{
    return e == ENOSYS || e == EPERM || e == ENOTSUP;
}

int main(int argc, char **argv)
{
    int i, rc = 0;
    struct chown_spec spec;
    int plen, glen;

    if (argc < 3 || (argv[1][0] == '-' && argv[1][1])) {
        tf_puts(2, "usage: chown owner[:group] file...\n");
        return 2;
    }
    plen = slurp("/etc/passwd", passwd_buf, (int)sizeof passwd_buf);
    glen = slurp("/etc/group", group_buf, (int)sizeof group_buf);
    if (chown_resolve(argv[1], passwd_buf, plen, group_buf, glen, &spec) != 0) {
        tf_puts(2, "chown: unknown user or group '");
        tf_puts(2, argv[1]);
        tf_puts(2, "'\n");
        return 2;
    }
    for (i = 2; i < argc; i++) {
        uid_t uid = spec.uid < 0 ? (uid_t)-1 : (uid_t)spec.uid;
        gid_t gid = spec.gid < 0 ? (gid_t)-1 : (gid_t)spec.gid;
        if (chown(argv[i], uid, gid) != 0) {
            int e = errno;
            tf_puts(2, "chown: changing owner of '");
            tf_puts(2, argv[i]);
            if (unsupported(e))
                tf_puts(2, "': operation not supported on this filesystem\n");
            else {
                tf_puts(2, "': ");
                tf_i32(2, e);
                tf_puts(2, "\n");
            }
            rc = 1;
        }
    }
    return rc;
}
