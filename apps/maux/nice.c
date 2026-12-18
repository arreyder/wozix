/* nice -- run a command at a different scheduling priority (A2-1619).
 *
 *   nice [-n N] [--] command [args...]
 *   nice                       print the caller's nice
 *
 * Adds N (default 10; "-N"/"--N" are the historical spellings) to this
 * process's nice and runs the command, which inherits it (maux's execvp
 * spawns the command and waits, so `ps` shows both at the new nice). The
 * kernel clamps to -20..+19; only root may lower a nice: if the change is
 * refused, nice says so and still runs the command (GNU).
 * Exit: the command's status; 125 usage or nice's own failure; 126 found but
 * not runnable; 127 not found.
 */

#include "cli_help.h"
#include <errno.h>
#include <string.h>
#include <unistd.h>

#include <maux.h>
#include <tinyfmt.h>

#include "nice_core.h"

static void usage(void)
{
    tf_puts(2, "usage: nice [-n N] [--] command [args...]\n");
}

static void err(const char *what)
{
    tf_puts(2, "nice: ");
    tf_puts(2, what);
    tf_puts(2, ": ");
    tf_puts(2, strerror(errno));
    tf_nl(2);
}

int main(int argc, char **argv)
{
    struct nice_args a;
    int cur;

    if (cli_help(argc, argv, CLI_H_PLAIN)) {
        usage();
        return 0;
    }
    if (nice_parse(argc, argv, &a) < 0) {
        usage();
        return 125;
    }
    if (a.cmd >= argc) {
        errno = 0;
        cur = maux_getpriority(0);
        if (cur == -1 && errno) {
            err("cannot get niceness");
            return 125;
        }
        tf_i32(1, cur);
        tf_nl(1);
        return 0;
    }
    errno = 0;
    if (maux_nice(a.adj) == -1 && errno)
        err("cannot set niceness");
    execvp(argv[a.cmd], argv + a.cmd);
    tf_puts(2, "nice: ");
    tf_puts(2, argv[a.cmd]);
    tf_puts(2, ": ");
    tf_puts(2, strerror(errno));
    tf_nl(2);
    return errno == ENOENT ? 127 : 126;
}
