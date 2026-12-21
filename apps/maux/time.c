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
 *
 * A2-2000: the wrapper no longer wakes on every 60 Hz tick.  It hands the
 * child a write-only pipe fd and blocks on the read end, so the kernel
 * reports EOF the moment the child exits; the poll deadline only resamples
 * the child's billed ticks every TC_SAMPLE_TICKS (~0.5 s) for `user`.
 * A2-1982 measured the old per-tick poll stealing ~65 s of a 14.7 s `ls`.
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

/* time_core.h pins the fdaction encoding it shares with the host test;
 * these fail the compile if the SDK's encoder ever renumbers. */
typedef char tc_fdact_dup_abi[(MAUX_FDACT_DUP == TC_FDACT_DUP) ? 1 : -1];
typedef char tc_fdact_end_abi[(MAUX_FDACT_END == TC_FDACT_END) ? 1 : -1];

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
 * as-is, otherwise PATH (default /bin) is walked left to right.  A2-2926:
 * try spawn first, and stat() only a failed candidate to classify it.  The
 * old stat-before-spawn duplicated every successful path lookup inside the
 * measured interval (W15 `time -p true` paid two `/bin` scans).  The
 * failure probe stays: the kernel's spawn reports several not-found
 * refusals with its own codes, so errno alone cannot tell "no such command"
 * (127) from "found but not executable" (126) -- the same probe msh's
 * find_cmd uses.  Returns the pid, or -1 with errno. */
static int spawn_cmd(char *const argv[], const unsigned char *fdact)
{
    const char *file = argv[0];
    const char *p, *e;
    struct stat sb;
    char buf[80];
    unsigned n;
    int saved = ENOENT, pid, spawn_errno;

    if (strchr(file, '/')) {
        if ((pid = maux_spawn(file, argv, fdact, maux_environ)) >= 0)
            return pid;
        spawn_errno = errno;
        if (stat(file, &sb) != 0)
            return -1;                  /* ENOENT -> 127, else 126 */
        errno = spawn_errno;            /* exists, but not startable */
        return -1;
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
            if ((pid = maux_spawn(buf, argv, fdact, maux_environ)) >= 0)
                return pid;
            spawn_errno = errno;
            if (stat(buf, &sb) != 0) {
                if (errno != ENOENT)
                    saved = errno;
            } else {
                errno = spawn_errno;    /* found but not startable */
                return -1;
            }
        }
        if (!*e)
            break;
    }
    errno = saved;
    return -1;
}

/* A2-2000: the maux back ends of the pure child-wait loop in time_core.h.
 * The four poll-loop syscalls keep the semantics the old inline loop
 * called; gw_waitblock is the blocking waitpid the loop falls back to
 * when the tick source vanishes mid-run. */
static int gw_waitpid(int pid, int *st) { return waitpid(pid, st, WNOHANG); }

static int gw_kstat(int pid, uint32_t *ticks)
{
    struct maux_kstat_proc ps;

    if (maux_kstat_proc((unsigned char)pid, &ps) != 0)
        return -1;
    *ticks = (uint32_t)ps.cpu_ticks;
    return 0;
}

static int gw_tick(uint32_t *now)
{
    struct maux_tickinfo ti;

    if (maux_tick(&ti) != 0)
        return -1;
    *now = (uint32_t)ti.ticks;
    return 0;
}

static int gw_poll(int fd, uint32_t deadline)
{
    return maux_poll(MAUX_POLL_FD(fd), (unsigned long)deadline);
}

static int gw_waitblock(int pid, int *st)
{
    int r;

    while ((r = waitpid(pid, st, 0)) != pid && errno == EINTR)
        ;
    return r;
}

int main(int argc, char **argv)
{
    struct maux_tickinfo ti;
    int posix = 0, sep = 0, have_tick, i, pid, st = 0;
    int pipefd[2] = { -1, -1 };
    unsigned char fdact[4];
    const unsigned char *acts = 0;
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
    if (have_tick) {
        /* A2-2000: the blocking-wait pipe.  The child inherits the write
         * end as fd TC_PIPE_CHILD_FD, the parent keeps the read end and
         * closes its own copy, so the read end reports EOF the moment the
         * child exits.  Anything that cannot give us that pair (no pipe,
         * an fd the kernel's fdaction check would refuse) keeps the
         * pre-A2-2000 per-tick poll loop below. */
        if (maux_pipe(pipefd) == 0) {
            if (tc_fdact_dup3((unsigned char)pipefd[1], fdact) == 4) {
                acts = fdact;
            } else {
                close(pipefd[0]);
                close(pipefd[1]);
                pipefd[0] = pipefd[1] = -1;
            }
        }
        /* A2-2926: t0 starts with the command spawn, not time's own pipe
         * setup; sample it after the wrapper's infrastructure is ready. */
        if (maux_tick(&ti) == 0) {
            t0 = ti.ticks;
        } else {
            have_tick = 0;
            acts = 0;
            if (pipefd[0] >= 0) {
                close(pipefd[0]);
                close(pipefd[1]);
                pipefd[0] = pipefd[1] = -1;
            }
        }
    }
    if ((pid = spawn_cmd(&argv[i], acts)) < 0) {
        int missing = errno == ENOENT;
        if (pipefd[0] >= 0) {
            close(pipefd[0]);
            close(pipefd[1]);
        }
        (void)!write(2, "time: ", 6);
        (void)!write(2, argv[i], strlen(argv[i]));
        (void)!write(2, missing ? ": command not found\n" : ": cannot execute\n",
                     strlen(missing ? ": command not found\n" : ": cannot execute\n"));
        return missing ? 127 : 126;
    }
    if (pipefd[0] >= 0)
        close(pipefd[1]);               /* the child holds the only writer */

    if (have_tick && pipefd[0] >= 0) {
        struct tc_wait_ops ops;
        struct tc_wait_result w;

        ops.wait_nohang = gw_waitpid;
        ops.kstat_ticks = gw_kstat;
        ops.tick = gw_tick;
        ops.poll_pipe = gw_poll;
        ops.wait_block = gw_waitblock;
        tc_wait_child(&ops, pid, pipefd[0], (uint32_t)t0, &w);
        close(pipefd[0]);
        st = w.st;
        user_ticks = (unsigned long)w.user_ticks;
    } else if (have_tick) {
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
