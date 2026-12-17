/* A2-1474 classic-host stub for the guest <pty.h> (A2-1381 kernel PTYs).
 *
 * getty.c includes "pty.h" and (A2-1383) calls pty_open_any from its -P
 * session path.  The guest build resolves the SDK header via the cross
 * include path; the classic host build (-I scripts/classic-host) finds this
 * stub instead of silently picking up glibc's <pty.h> (which has no
 * pty_open_any, so the compile failed with an implicit declaration).
 *
 * The classic tests drive the default pipe session, not -P, so the stub
 * keeps the contract and fails closed the way a full kernel would.
 */
#ifndef CLASSIC_HOST_PTY_H
#define CLASSIC_HOST_PTY_H

#define PTY_PAIRS 4

#include <errno.h>

static int pty_open_pair(int n, int *master_out, int *slave_out)
{
    (void)n;
    (void)master_out;
    (void)slave_out;
    errno = ENOSYS;
    return -1;
}

static int pty_open_any(int *master_out, int *slave_out, int *index_out)
{
    (void)master_out;
    (void)slave_out;
    (void)index_out;
    errno = ENOSYS;
    return -1;
}

#endif
