/* touch -- create empty files / update access and modification times
 * (A2-699, M7+ Minix userland).
 *
 *   touch [-c] path...
 *
 * Missing files are created empty (0644) unless -c is given. Existing
 * files get their times set to now via utime(2) when the SDK provides it;
 * the current SDK has no utime, so the weak fallback below reports
 * ENOSYS and touch prints a one-time create-only note and leaves existing
 * files unchanged (missing files are still created). No syscall invented.
 * Exit 0, 1 on any failure, 2 usage.
 */
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#include "tinyfmt.h"

#include "touch_core.h"

/* Pointer-typed to match a future SDK/libc utime() ABI (path, times). */
int utime(const char *path, const void *times);

#if defined(__GNUC__) || defined(__clang__)
__attribute__((weak)) int utime(const char *path, const void *times)
{
    (void)path; (void)times;
    errno = ENOSYS;
    return -1;
}
#endif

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
            if (utime(path, (const void *)0) != 0) {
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
