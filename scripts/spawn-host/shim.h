/* Linux adapter for HOST exercises of maux launch code.
 * The exercised actions duplicate parent fds onto 0-2. Other fds
 * are private to the parent, as with SYS_SPAWN. */
#ifndef MAUX_SPAWN_HOST_SHIM
#define MAUX_SPAWN_HOST_SHIM
#include <errno.h>
#include <fcntl.h>
#include <spawn.h>
#include <unistd.h>

extern char **environ;
#define maux_environ environ
#define MAUX_FDACT_END 0
#define MAUX_FDACT_DUP 1

static inline int close_pipe(int fds[2], int err)
{
    close(fds[0]);
    close(fds[1]);
    errno = err;
    return -1;
}

static inline int maux_pipe(int fds[2])
{
    if (pipe(fds) < 0)
        return -1;
    for (int i = 0; i < 2; ++i) {
        if (fds[i] < 3) {
            int fd = fcntl(fds[i], F_DUPFD, 3);
            if (fd < 0)
                return close_pipe(fds, errno);
            close(fds[i]);
            fds[i] = fd;
        }
        if (fds[i] > 255)
            return close_pipe(fds, EBADF);
    }
    return 0;
}

static inline int maux_spawn(const char *path, char *const argv[],
                             const unsigned char *act, char *const envp[])
{
    posix_spawn_file_actions_t fa;
    pid_t pid;
    int err = posix_spawn_file_actions_init(&fa);
    if (err == 0) {
        for (; !err && act && *act; act += 3) {
            if (act[0] != MAUX_FDACT_DUP || act[1] > 2)
                err = EINVAL;
            else
                err = posix_spawn_file_actions_adddup2(&fa, act[2], act[1]);
        }
        if (!err)
            err = posix_spawn_file_actions_addclosefrom_np(&fa, 3);
        if (!err)
            err = posix_spawn(&pid, path, &fa, 0, argv, envp);
        posix_spawn_file_actions_destroy(&fa);
    }
    if (err) {
        errno = err;
        return -1;
    }
    return pid;
}
#endif
