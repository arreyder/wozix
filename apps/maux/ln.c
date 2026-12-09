/* ln -- make a hard or symbolic link (A2-697, M7+ Minix userland).
 *
 *   ln [-s] [-f] target link_name
 *
 * Without -s: link(2). With -s: symlink(2). -f unlinks an existing
 * link_name first. Neither call is in the current SDK and ProDOS has no
 * links, so the weak fallbacks below fail with ENOSYS and this tool
 * reports "operation not supported on this filesystem" cleanly; a future
 * strong SDK implementation overrides them. Exit 0/1/2 as usual.
 */
#include <errno.h>
#include <unistd.h>
#include "tinyfmt.h"

#include "ln_core.h"

int link(const char *oldpath, const char *newpath);
int symlink(const char *target, const char *linkpath);

#if defined(__GNUC__) || defined(__clang__)
__attribute__((weak)) int link(const char *oldpath, const char *newpath)
{
    (void)oldpath; (void)newpath;
    errno = ENOSYS;
    return -1;
}
__attribute__((weak)) int symlink(const char *target, const char *linkpath)
{
    (void)target; (void)linkpath;
    errno = ENOSYS;
    return -1;
}
#endif

static int unsupported(int e)
{
    return e == ENOSYS || e == EPERM || e == ENOTSUP;
}

static int do_link(struct ln_opts *o)
{
    if (o->symbolic)
        return symlink(o->target, o->link_name);
    return link(o->target, o->link_name);
}

int main(int argc, char **argv)
{
    struct ln_opts o;
    int r;

    if (ln_parse(argc, argv, &o) != 0) {
        tf_puts(2, "usage: ln [-s] [-f] target link_name\n");
        return 2;
    }
    r = do_link(&o);
    if (r != 0 && o.force && errno == EEXIST) {
        unlink(o.link_name);
        r = do_link(&o);
    }
    if (r != 0) {
        int e = errno;
        tf_puts(2, "ln: cannot create link '");
        tf_puts(2, o.link_name);
        if (unsupported(e))
            tf_puts(2, "': operation not supported on this filesystem\n");
        else {
            tf_puts(2, "': ");
            tf_i32(2, e);
            tf_puts(2, "\n");
        }
        return 1;
    }
    return 0;
}
