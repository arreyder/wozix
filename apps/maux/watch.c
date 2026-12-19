/* watch -- run a command periodically (A2-1070, A2-1616).
 *
 *   watch [-x] [-n secs] command [args...]
 *
 * Clears the screen (ESC[2J ESC[H, as clear does), prints a header, runs the
 * command with maux_spawn() and waits for it, then sleeps and repeats until
 * interrupted. The default interval is 2 seconds; -n takes 0.1..3600 with at
 * most one fractional digit. The command is resolved through $PATH (maux_spawn
 * itself takes a path).
 *
 * A2-1616: when any command argument holds a shell metacharacter the whole
 * command line is joined and run through /bin/msh -c, so `watch 'ls | wc -l'`
 * and friends work. -x forces the old direct exec even then (e.g. to keep a
 * literal glob argument); -h/--help prints this usage and exits 0. Exit:
 * 2 usage, 1 the command cannot be started.
 */

#include "cli_help.h"
#include <errno.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include <maux.h>
#include <tinyfmt.h>

#include "watch_core.h"
#include "which_core.h"

#define WT_CLEAR "\033[2J\033[H"
#define WT_DEFAULT_PATH "/bin:/usr/bin"

static void usage(void)
{
    tf_puts(2, "usage: watch [-x] [-n secs] command [args...]\n");
}

/* Wait for one child, dispatching held signals (as su does). */
static int wt_wait(int pid)
{
    int status = 0;

    while (waitpid(pid, &status, 0) < 0 && errno == EINTR)
        maux_sigdispatch();
    return (status >> 8) & 0xFF;
}

/* The command as a maux path: with a '/', as given; otherwise the first
 * executable match in $PATH. Returns 0 and fills path, or -1. */
static int wt_resolve(const char *name, char *path, unsigned cap)
{
    static char dir[WC_PATH_MAX];
    const char *list;
    unsigned pos = 0;

    if (strchr(name, '/'))
        return wc_join("", name, path, cap) == 0 && access(path, X_OK) == 0 ? 0 : -1;
    list = getenv("PATH");
    if (!list || !*list)
        list = WT_DEFAULT_PATH;
    while (wc_next(list, &pos, dir, sizeof dir)) {
        if (wc_join(dir, name, path, cap))
            continue;
        if (access(path, X_OK) == 0)
            return 0;
    }
    return -1;
}

int main(int argc, char **argv)
{
    if (cli_help(argc, argv, CLI_H_PLAIN)) {
        usage();
        return 0;
    }
    static char path[WC_PATH_MAX];
    static char line[WT_CMD_MAX];
    char *shargv[4];
    unsigned long usec = 2000000UL;
    int i = 1, j, pid, shell = 0, xflag = 0;

    while (i < argc && argv[i][0] == '-' && argv[i][1]) {
        if (!strcmp(argv[i], "-n") && i + 1 < argc) {
            if (wt_interval(argv[i + 1], &usec)) {
                tf_puts(2, "watch: -n takes 0.1 to 3600 seconds\n");
                return 2;
            }
            i += 2;
        } else if (!strcmp(argv[i], "-x")) {
            xflag = 1;
            i++;
        } else if (!strcmp(argv[i], "-h") || !strcmp(argv[i], "--help")) {
            usage();
            return 0;
        } else {
            usage();
            return 2;
        }
    }
    if (i >= argc) {
        usage();
        return 2;
    }
    shell = !xflag && wt_needs_shell_argv(&argv[i], argc - i);
    if (shell) {
        if (wt_join(line, sizeof line, &argv[i], argc - i)) {
            tf_puts(2, "watch: command line too long\n");
            return 2;
        }
        if (wt_resolve("msh", path, sizeof path)) {
            tf_puts(2, "watch: msh: command not found\n");
            return 1;
        }
        shargv[0] = path;
        shargv[1] = (char *)"-c";
        shargv[2] = line;
        shargv[3] = 0;
    } else if (wt_resolve(argv[i], path, sizeof path)) {
        tf_puts(2, "watch: ");
        tf_puts(2, argv[i]);
        tf_puts(2, ": command not found\n");
        return 1;
    }
    for (;;) {
        unsigned long s = usec / 1000000UL, t = (usec / 100000UL) % 10UL;

        tf_puts(1, WT_CLEAR);
        tf_puts(1, "Every ");
        tf_u32(1, s);
        if (t) {
            tf_putc(1, '.');
            tf_u32(1, t);
        }
        tf_puts(1, "s: ");
        for (j = i; j < argc; j++) {
            tf_puts(1, argv[j]);
            if (j + 1 < argc)
                tf_putc(1, ' ');
        }
        tf_nl(1);
        pid = maux_spawn(path, shell ? shargv : &argv[i], 0, maux_environ);
        if (pid < 0) {
            tf_puts(2, "watch: cannot run ");
            tf_puts(2, path);
            tf_nl(2);
            return 1;
        }
        wt_wait(pid);
        usleep(usec);
    }
}
