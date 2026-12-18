/* time -- run a command and report its elapsed wall time (A2-1645).
 *
 *   time [-p] command [args...]
 *
 * real is the kernel's 60 Hz tick delta to 0.01 s.  user is the child's
 * billed CPU ticks sampled while it runs (0.00 when the kernel has no
 * KSTAT op 1); sys is not separable and stays 0.00.  -p prints the POSIX
 * three-line form, the default a one-line concise form.  The child's exit
 * status is forwarded: 127 not found, 126 not startable, 0x80|signo when
 * it was killed (maux's own convention, as in execve()).
 *
 * WOZIX_NO_OFFLOAD in the environment is inherited by the child, so
 *   WOZIX_NO_OFFLOAD=1 time sha256sum big   (65C02 software)
 *   time sha256sum big                      (card path when present)
 * is a real A/B on the same machine.  time itself is pure 65C02.
 */
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/wait.h>

#include <kstat.h>
#include <maux.h>

#include "cli_help.h"
#include "time_core.h"

#define USAGE "usage: time [-p] command [args...]\n"

static void report(int posix, uint32_t real_cs, uint32_t user_cs, uint32_t sys_cs)
{
    char buf[64];
    unsigned n = tc_render(real_cs, user_cs, sys_cs, posix, buf, sizeof buf);

    if (n == 0)
        return;
    buf[n++] = '\n';
    (void)!write(2, buf, n);
}

/* maux_spawn() with the execvp() PATH search: a name with a slash is used
 * as-is, otherwise PATH (default /bin) is walked left to right.  A missing
 * candidate is decided by stat() -- the kernel's spawn reports several
 * not-found refusals with its own codes, so errno alone cannot tell "no
 * such command" (127) from "found but not executable" (126) -- exactly the
 * probe msh's find_cmd uses.  Returns the pid, or -1 with errno. */
static int spawn_cmd(char *const argv[])
{
    const char *file = argv[0];
    const char *p, *e;
    struct stat sb;
    char buf[80];
    unsigned n;
    int saved = ENOENT, pid;

    if (strchr(file, '/')) {
        if (stat(file, &sb) != 0)
            return -1;                  /* ENOENT -> 127, else 126 */
        return maux_spawn(file, argv, 0, maux_environ);
    }
    if ((p = getenv("PATH")) == 0 || !*p)
        p = "/bin";
    for (;; p = e + 1) {
        if ((e = strchr(p, ':')) == 0)
            e = p + strlen(p);
        n = (unsigned)(e - p);
        if (n + strlen(file) + 2 <= sizeof buf) {
            memcpy(buf, p, n);
            if (n && buf[n - 1] != '/')
                buf[n++] = '/';
            strcpy(buf + n, file);
            if (stat(buf, &sb) != 0) {
                if (errno != ENOENT)
                    saved = errno;
            } else if ((pid = maux_spawn(buf, argv, 0, maux_environ)) >= 0) {
                return pid;
            } else {
                return -1;              /* found but not startable */
            }
        }
        if (!*e)
            break;
    }
    errno = saved;
    return -1;
}

int main(int argc, char **argv)
{
    struct maux_tickinfo ti;
    int posix = 0, sep = 0, have_tick, i, pid, st = 0;
    unsigned long t0 = 0, t1 = 0, user_ticks = 0;

    if (cli_help(argc, argv, CLI_H_PLAIN)) {
        (void)!write(2, USAGE, sizeof USAGE - 1);
        return 0;
    }
    for (i = 1; i < argc; i++) {
        if (!sep && strcmp(argv[i], "-p") == 0)
            posix = 1;
        else if (!sep && strcmp(argv[i], "--") == 0)
            sep = 1;
        else if (!sep && argv[i][0] == '-' && argv[i][1] != '\0') {
            (void)!write(2, USAGE, sizeof USAGE - 1);
            return 2;
        } else
            break;
    }
    if (i >= argc) {
        (void)!write(2, USAGE, sizeof USAGE - 1);
        return 2;
    }
    have_tick = maux_tick(&ti) == 0;
    if (have_tick)
        t0 = ti.ticks;
    if ((pid = spawn_cmd(&argv[i])) < 0) {
        int missing = errno == ENOENT;
        (void)!write(2, "time: ", 6);
        (void)!write(2, argv[i], strlen(argv[i]));
        (void)!write(2, missing ? ": command not found\n" : ": cannot execute\n",
                     strlen(missing ? ": command not found\n" : ": cannot execute\n"));
        return missing ? 127 : 126;
    }
    if (have_tick) {
        for (;;) {
            struct maux_kstat_proc ps;
            int r = waitpid(pid, &st, WNOHANG);

            if (r == pid)
                break;
            if (r < 0)
                break;                  /* ECHILD: nothing left to wait for */
            if (maux_kstat_proc((unsigned char)pid, &ps) == 0)
                user_ticks = ps.cpu_ticks;
            if (maux_tick(&ti) != 0) {  /* tick source vanished: block */
                while (waitpid(pid, &st, 0) != pid && errno == EINTR)
                    ;
                break;
            }
            (void)maux_poll(0, ti.ticks + 1);
        }
    } else {
        while (waitpid(pid, &st, 0) != pid)
            if (errno != EINTR)
                break;
    }
    if (have_tick && maux_tick(&ti) == 0)
        t1 = ti.ticks;
    report(posix,
           have_tick ? tc_cs((uint32_t)t1, (uint32_t)t0) : 0,
           tc_cs((uint32_t)user_ticks, 0), 0);
    if (WIFEXITED(st))
        return WEXITSTATUS(st);
    if (WIFSIGNALED(st))
        return 0x80 | WTERMSIG(st);
    return 1;
}
