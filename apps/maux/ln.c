/* ln -- make a hard or symbolic link (A2-697, M7+ Minix userland).
 *
 *   ln [-s] [-f] target link_name
 *
 * Without -s: link(2) -- real SYS_VLINK on Minix paths since A2-738
 * (lab patch 0025); ENOSYS on stock kernels, "not supported" below.
 * With -s: symlink(2), still an SDK ENOSYS stub (A2-701): ProDOS and
 * Minix v2 have no symlinks. -f unlinks an existing link_name first.
 * Exit 0/1/2 as usual.
 */

#include "cli_help.h"
#include <errno.h>
#include <unistd.h>
#include "tinyfmt.h"

#include "ln_core.h"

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
    if (cli_help(argc, argv, CLI_H_PLAIN)) {
        tf_puts(2, "usage: ln [-s] [-f] target link_name\n");
        return 0;
    }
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
