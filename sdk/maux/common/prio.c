/* prio.c -- A2-1619: process priority (nice) for maux C programs, its own
 * module so a caller (top, ps-like tools) links only these few functions,
 * not the rest of posixextra.c. */
#include <errno.h>
#include <unistd.h>
#include <kstat.h>
#include <maux.h>
#include <sys/resource.h>
#include "internal.h"

/* A2-1619: process priority, SYS_CRED ops 7/8 of the direct-boot kernel.
 * The kernel keeps a signed nice a pid, -20..+19 (default 0, inherited by
 * spawn and fork), and turns it into the pid's timeslice. pid 0 is the
 * caller (getpid() is the bank, not the process-table pid). Root may set
 * anything; anyone else only its own processes and only up (EPERM). Other
 * kernels refuse the ops: EINVAL. As POSIX getpriority, a nice of -1 is a
 * valid answer: clear errno first to tell it from an error. */
static int prio_pid_ok(int pid)
{
    struct maux_pstat st;

    if (pid < 0 || pid >= MAUX_PCB_MAX) {
        errno = ESRCH;
        return 0;
    }
    if (pid && (maux_pstat((unsigned char)pid, &st) < 0 || st.state == MAUX_PCB_UNUSED)) {
        errno = ESRCH;
        return 0;
    }
    return 1;
}

int maux_getpriority(int pid)
{
    unsigned char parm[3];
    unsigned r;

    if (!prio_pid_ok(pid))
        return -1;
    parm[0] = 7;
    parm[1] = (unsigned char)pid;
    parm[2] = 0;
    r = maux_syscall_a(SYS_CRED, parm);
    if (r & 0x100)
        return maux_fail((unsigned char)r);
    return (int)(signed char)(unsigned char)r;
}

int maux_setpriority(int pid, int prio)
{
    unsigned char parm[3], e;

    if (!prio_pid_ok(pid))
        return -1;
    if (prio < MAUX_NICE_MIN)
        prio = MAUX_NICE_MIN;
    if (prio > MAUX_NICE_MAX)
        prio = MAUX_NICE_MAX;
    parm[0] = 8;
    parm[1] = (unsigned char)pid;
    parm[2] = (unsigned char)(signed char)prio;
    e = maux_syscall(SYS_CRED, parm);
    return e ? maux_fail(e) : 0;
}

/* nice(inc): the caller's nice += inc (clamped); the new value, or -1 with
 * errno set (a new value of -1 leaves errno untouched, as POSIX). */
int maux_nice(int inc)
{
    int cur;

    errno = 0;
    cur = maux_getpriority(0);
    if (cur == -1 && errno)
        return -1;
    if (inc > 40)
        inc = 40;
    if (inc < -40)
        inc = -40;
    if (maux_setpriority(0, cur + inc) < 0)
        return -1;
    return maux_getpriority(0);
}

int nice(int inc) { return maux_nice(inc); }

int getpriority(int which, id_t who)
{
    if (which != PRIO_PROCESS) {
        errno = EINVAL;
        return -1;
    }
    return maux_getpriority((int)who);
}

int setpriority(int which, id_t who, int prio)
{
    if (which != PRIO_PROCESS) {
        errno = EINVAL;
        return -1;
    }
    return maux_setpriority((int)who, prio);
}
