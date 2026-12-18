/* renice -- change the priority of running processes (A2-1619).
 *
 *   renice N [-p] pid...       set each pid's nice to N (BSD)
 *   renice -n N [-p] pid...    add N to each pid's nice (POSIX)
 *
 * The kernel clamps to -20..+19. Root may set anything; anyone else only
 * its own processes, and only up. One line a pid, as util-linux:
 *   3: old priority 0, new priority 10
 * Exit: 0 all changed, 1 any pid failed (each one reported), 2 usage.
 */

#include "cli_help.h"
#include <errno.h>
#include <string.h>

#include <maux.h>
#include <tinyfmt.h>

#include "nice_core.h"

static void usage(void)
{
    tf_puts(2, "usage: renice [-n] N [-p] pid...\n");
}

static void fail(const char *pid)
{
    tf_puts(2, "renice: ");
    tf_puts(2, pid);
    tf_puts(2, ": ");
    tf_puts(2, strerror(errno));
    tf_nl(2);
}

int main(int argc, char **argv)
{
    struct renice_args a;
    int i, bad = 0;

    if (cli_help(argc, argv, CLI_H_PLAIN)) {
        usage();
        return 0;
    }
    if (renice_parse(argc, argv, &a) < 0) {
        usage();
        return 2;
    }
    for (i = a.first; i < argc; i++) {
        int pid, old, want, now;

        if (!strcmp(argv[i], "-p"))
            continue;
        if ((pid = renice_pid(argv[i])) < 0) {
            errno = ESRCH;
            fail(argv[i]);
            bad = 1;
            continue;
        }
        errno = 0;
        old = maux_getpriority(pid);
        if (old == -1 && errno) {
            fail(argv[i]);
            bad = 1;
            continue;
        }
        want = renice_target(&a, old);
        if (maux_setpriority(pid, want) < 0) {
            fail(argv[i]);
            bad = 1;
            continue;
        }
        errno = 0;
        now = maux_getpriority(pid);
        if (now == -1 && errno)
            now = want;
        tf_u32(1, (unsigned long)pid);
        tf_puts(1, ": old priority ");
        tf_i32(1, old);
        tf_puts(1, ", new priority ");
        tf_i32(1, now);
        tf_nl(1);
    }
    return bad;
}
