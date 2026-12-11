/* A2-876 host tests: the few maux calls getty makes, over POSIX. Spawn
 * follows the maux contract: the child gets fds 0-2 and the DUP actions,
 * nothing else. */
#ifndef CLASSIC_HOST_MAUX_H
#define CLASSIC_HOST_MAUX_H
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define MAUX_FDACT_END 0
#define MAUX_FDACT_DUP 1
#define MAUX_POLL_FD(fd) ((unsigned char)(1u << (fd)))
extern char **environ;
#define maux_environ environ

static int maux_pipe(int fds[2]) { return pipe(fds); }
static int maux_sigdispatch(void) { return 0; }

static int maux_poll(unsigned char mask, unsigned long deadline)
{
    struct pollfd p[8];
    int n = 0, i, ready = 0;

    (void)deadline;
    for (i = 0; i < 8; i++)
        if (mask & (1u << i)) {
            p[n].fd = i;
            p[n].events = POLLIN;
            p[n++].revents = 0;
        }
    if (mask == 0 || poll(p, (nfds_t)n, -1) < 0)
        return -1;
    for (i = 0; i < n; i++)
        if (p[i].revents)
            ready |= 1 << p[i].fd;
    return ready;
}

static int maux_spawn(const char *path, char *const argv[],
                      const unsigned char *act, char *const envp[])
{
    int pid, i, from[3] = { -1, -1, -1 };

    if (strcmp(path, "/bin/msh")) {
        errno = ENOENT;
        return -1;
    }
    pid = fork();
    if (pid)
        return pid;
    for (i = 0; act[i] != MAUX_FDACT_END; i += 3)
        if (act[i] == MAUX_FDACT_DUP && act[i + 1] < 3)
            from[act[i + 1]] = fcntl(act[i + 2], F_DUPFD, 20);
    for (i = 0; i < 3; i++)
        if (from[i] >= 0)
            dup2(from[i], i);
    for (i = 3; i < 64; i++)
        close(i);
    execve(getenv("A2_SHELL"), argv, envp);
    _exit(127);
}
#endif
