/* readlink -- print the target of a symbolic link (A2-697).
 *
 *   readlink [-f] path
 *
 * Prints the link target plus a newline. With -f the path is first
 * canonicalised with realpath(3) (the SDK provides it) and the resolved
 * path printed; if realpath fails, the plain readlink(2) result (or its
 * error) is reported. readlink(2) is not in the current SDK and ProDOS
 * has no symlinks, so the weak fallback fails with ENOSYS and this tool
 * reports "operation not supported" cleanly. Exit 0/1/2 as usual.
 */
#include <errno.h>
#include <fcntl.h>
#include <sys/types.h>
#include <unistd.h>
#include "tinyfmt.h"

#include "ln_core.h"

#define RL_BUFSZ 256

ssize_t readlink(const char *path, char *buf, size_t bufsiz);

#if defined(__GNUC__) || defined(__clang__)
__attribute__((weak)) ssize_t readlink(const char *path, char *buf,
                                       size_t bufsiz)
{
    (void)path; (void)buf; (void)bufsiz;
    errno = ENOSYS;
    return -1;
}
#endif

static char buf[RL_BUFSZ];
static char resolved[RL_BUFSZ];

static int unsupported(int e)
{
    return e == ENOSYS || e == EPERM || e == ENOTSUP;
}

int main(int argc, char **argv)
{
    struct readlink_opts o;
    int n;

    if (readlink_parse(argc, argv, &o) != 0) {
        tf_puts(2, "usage: readlink [-f] path\n");
        return 2;
    }
    if (o.canonical && realpath(o.path, resolved) != (char *)0) {
        tf_puts(1, resolved);
        tf_nl(1);
        return 0;
    }
    n = (int)readlink(o.path, buf, sizeof buf - 1);
    if (n < 0) {
        int e = errno;
        tf_puts(2, "readlink: '");
        tf_puts(2, o.path);
        if (unsupported(e))
            tf_puts(2, "': operation not supported on this filesystem\n");
        else {
            tf_puts(2, "': ");
            tf_i32(2, e);
            tf_puts(2, "\n");
        }
        return 1;
    }
    if (n >= (int)sizeof buf)
        n = (int)sizeof buf - 1;
    buf[n] = '\0';
    tf_puts(1, buf);
    tf_nl(1);
    return 0;
}
