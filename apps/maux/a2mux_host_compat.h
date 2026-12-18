/* a2mux_host_compat.h -- A2-1575 HOST shim so the real a2mux.c
 * server/client relay links and runs on Linux for the loopback test.
 *
 * It provides exactly the maux surface a2mux.c uses:
 *   - PTY pairs: one host pty per pair index, created lazily and kept
 *     in-process so pty_open_pair's "all pairs busy" contract holds for
 *     the window allocator (the control channel uses a socketpair
 *     override in the host test, see a2mux.c).
 *   - maux_spawn: fork + the MAUX_FDACT_* dup/close script + execve.
 * The guest's real <pty.h>/<maux.h> are not available here, so a2mux.c
 * includes this instead under A2MUX_HOST. */
#ifndef MAUX_A2MUX_HOST_COMPAT_H
#define MAUX_A2MUX_HOST_COMPAT_H

#include <errno.h>
#include <fcntl.h>
#include <pty.h>
#include <stdlib.h>
#include <unistd.h>

#define PTY_PAIRS 4

#define MAUX_FDACT_END   0
#define MAUX_FDACT_DUP   1
#define MAUX_FDACT_CLOSE 2

static int host_used[PTY_PAIRS];

/* Return a fresh host pty pair directly (ownership transfers to the
 * caller; no canonical fd is retained, so closing the slave really
 * closes it and the master EOFs, as the kernel's pair does). */
static int pty_open_pair(int n, int *master_out, int *slave_out)
{
    if (n < 0 || n >= PTY_PAIRS || !master_out || !slave_out) {
        errno = EINVAL;
        return -1;
    }
    if (host_used[n]) {
        errno = EBUSY;
        return -1;
    }
    if (openpty(master_out, slave_out, 0, 0, 0) < 0)
        return -1;
    host_used[n] = 1;
    return 0;
}

static int pty_open_any(int *master_out, int *slave_out, int *index_out)
{
    int n;

    for (n = 0; n < PTY_PAIRS; n++) {
        if (host_used[n])
            continue;
        if (pty_open_pair(n, master_out, slave_out) == 0) {
            if (index_out)
                *index_out = n;
            return 0;
        }
    }
    errno = EBUSY;
    return -1;
}

/* A window pair is released when its child is reaped; the host shim
 * cannot hook close(), so the guest calls this host-only helper. */
static void host_pty_release(int n)
{
    if (n >= 0 && n < PTY_PAIRS)
        host_used[n] = 0;
}

static int maux_spawn(const char *path, char *const argv[],
                      const unsigned char *fdact, char *const env[])
{
    pid_t p = fork();
    unsigned i = 0;

    if (p < 0)
        return -1;
    if (p == 0) {
        while (fdact[i] != MAUX_FDACT_END) {
            unsigned op = fdact[i++], tgt = fdact[i++], src = fdact[i++];

            if (op == MAUX_FDACT_DUP)
                dup2((int)src, (int)tgt);
            else if (op == MAUX_FDACT_CLOSE)
                close((int)tgt);
        }
        /* The guest child gets copies of fds 0-2 only (maux_spawn
         * contract); drop the inherited extras so the window shell
         * cannot keep the control channel alive across a detach. */
        {
            int fd, max = (int)sysconf(_SC_OPEN_MAX);

            if (max > 1024 || max < 0)
                max = 1024;
            for (fd = 3; fd < max; fd++)
                close(fd);
        }
        execve(path, argv, env);
        _exit(127);
    }
    return (int)p;
}

#endif
