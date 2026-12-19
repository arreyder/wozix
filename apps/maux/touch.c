/* touch -- create empty files / update access and modification times
 * (A2-699, M7+ Minix userland).
 *
 *   touch [-c] path...
 *
 * Missing files are created empty (0644) unless -c is given. Existing
 * files get their times set to now via utime(2) -- real since A2-732
 * (SYS_VSETATTR) on Minix paths; on a stock/pre-0024 kernel utime is
 * ENOSYS, so touch prints a one-time create-only note and leaves
 * existing files unchanged (missing files are still created).
 * Exit 0, 1 on any failure, 2 usage.
 */

#include "cli_help.h"
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#include <utime.h>
#include "tinyfmt.h"

#include "touch_core.h"

static int noted;

static void note_once(void)
{
    if (!noted) {
        noted = 1;
        tf_puts(2, "touch: note: no utime in this SDK; "
                   "existing files are left unchanged (create-only)\n");
    }
}

int main(int argc, char **argv)
{
    if (cli_help(argc, argv, CLI_H_PLAIN)) {
        tf_puts(2, "usage: touch [-c] path...\n");
        return 0;
    }
    struct touch_opts o;
    struct stat st;
    int first, i, rc = 0;

    if (touch_parse(argc, argv, &o, &first) != 0) {
        tf_puts(2, "usage: touch [-c] path...\n");
        return 2;
    }
    for (i = first; i < argc; i++) {
        const char *path = argv[i];
        if (stat(path, &st) == 0) {
            if (utime(path, (const struct utimbuf *)0) != 0) {
                if (errno == ENOSYS || errno == ENOTSUP) {
                    note_once();
                } else {
                    tf_puts(2, "touch: cannot update times of '");
                    tf_puts(2, path);
                    tf_puts(2, "'\n");
                    rc = 1;
                }
            }
            continue;
        }
        if (o.no_create)
            continue;
        {
            int fd = open(path, O_WRONLY | O_CREAT, 0644);
            if (fd < 0) {
                tf_puts(2, "touch: cannot create '");
                tf_puts(2, path);
                tf_puts(2, "'\n");
                rc = 1;
                continue;
            }
            close(fd);
        }
    }
    return rc;
}
