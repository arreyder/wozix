/* Shared PID-lease file helpers (A2-4141).
 *
 * A2-3696's Slot-1 WPU stream and A2-4120's CoGS port both own a PID file
 * lease with an O_EXCL <.lck>.rlk reclaim lock. Keeping the identical
 * read/write/cleanup/release helpers in one translation unit lets
 * sha256sum.bin (which links both features) pay for them once; httpget/top
 * link the LC copy via COGS_LC_OBJS. */
#if defined(COGS_PORT_HOST_TEST) || defined(WPU_S1_HOST_TEST)
#define _POSIX_C_SOURCE 200809L
#endif
#include <errno.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>

#include "cogs_lease.h"
#ifdef COGS_LC
#include "internal.h"
#endif

#if defined(COGS_LC)
#pragma clang attribute push(__attribute__((section(".lc.text"), noinline)), apply_to = function)
#endif

#ifdef COGS_LC
/* LC callers must not pull flat unlink() (A2-4121): remove a regular
 * lease/lock path through the VFS syscall here, with MLI DESTROY fallback. */
int maux_lease_unlink(const char *path)
{
    unsigned char p[12], e;
    if ((e = maux_mkpath(maux_path, path)) != 0)
        return maux_fail(e);
    p[0] = XUNLINK_FILE;
    p[1] = (unsigned char)(unsigned)maux_path;
    p[2] = (unsigned)maux_path >> 8;
    e = maux_syscall(SYS_XUNLINK, p);
    if (e == MAUX_ERR_NOSYS) {
        p[0] = 1;
        e = maux_syscall(MLI_DESTROY, p);
    }
    if (e)
        return maux_fail(e);
    return 0;
}
#else
int maux_lease_unlink(const char *path)
{
    return unlink(path);
}
#endif

#if defined(COGS_PORT_HOST_TEST) || defined(WPU_S1_HOST_TEST)
static char maux_pidbuf[16];
#else
static char maux_pidbuf[8];
#endif

/* Read an owner pid from path: >0 pid, 0 for a present but empty file,
 * -1 for an open/read/format failure. Existing leases/locks with -1 are
 * contention, never stale. */
int maux_lease_read_pid_at(const char *path)
{
#if defined(COGS_PORT_HOST_TEST) || defined(WPU_S1_HOST_TEST)
    int fd = open(path, O_RDONLY);
    ssize_t n;
    int v = 0, i;
    if (fd < 0)
        return -1;
    n = read(fd, maux_pidbuf, sizeof maux_pidbuf - 1);
    close(fd);
    if (n < 0)
        return -1;
    if (n == 0)
        return 0;
    maux_pidbuf[n] = '\0';
    for (i = 0; maux_pidbuf[i] >= '0' && maux_pidbuf[i] <= '9'; i++) {
        if (v > (2147483647 - (maux_pidbuf[i] - '0')) / 10)
            return -1;
        v = v * 10 + (maux_pidbuf[i] - '0');
    }
    if (i == 0 || v == 0)
        return -1;
    return v;
#else
    int fd, n, i;
    unsigned char v = 0;
    fd = open(path, O_RDONLY);
    if (fd < 0)
        return -1;
    n = (int)read(fd, maux_pidbuf, sizeof maux_pidbuf - 1);
    close(fd);
    if (n < 0 || n > 4)
        return -1;
    if (n == 0)
        return 0;
    maux_pidbuf[n] = '\0';
    for (i = 0; i < 3; i++) {
        unsigned char c = (unsigned char)maux_pidbuf[i];
        if (c < '0' || c > '9')
            break;
        if (v > 25 || (v == 25 && (unsigned char)(c - '0') > 5))
            return -1;
        v = (unsigned char)(v * 10 + (unsigned char)(c - '0'));
    }
    if (i == 0 || v == 0)
        return -1;
    return (int)v;
#endif
}

int maux_lease_write_pid(int fd, int pid)
{
    int n = 0;
#if defined(COGS_PORT_HOST_TEST) || defined(WPU_S1_HOST_TEST)
    int i;
    int rn = 0;
    if (pid <= 0)
        pid = 1;
    while (pid > 0 && rn < 8) {
        maux_pidbuf[8 + rn] = (char)('0' + pid % 10);
        pid /= 10;
        rn++;
    }
    for (i = rn - 1; i >= 0; i--)
        maux_pidbuf[n++] = maux_pidbuf[8 + i];
#else
    /* Guest pid is 1..255: at most three decimal digits. */
    unsigned char p = (unsigned char)pid;
    unsigned char d = 0;
    if (p == 0)
        p = 1;
    if (p >= 200) {
        maux_pidbuf[n++] = '2';
        p = (unsigned char)(p - 200);
    } else if (p >= 100) {
        maux_pidbuf[n++] = '1';
        p = (unsigned char)(p - 100);
    }
    if (p >= 80) {
        d += 8;
        p = (unsigned char)(p - 80);
    }
    if (p >= 40) {
        d += 4;
        p = (unsigned char)(p - 40);
    }
    if (p >= 20) {
        d += 2;
        p = (unsigned char)(p - 20);
    }
    if (p >= 10) {
        d += 1;
        p = (unsigned char)(p - 10);
    }
    if (n != 0 || d != 0)
        maux_pidbuf[n++] = (char)('0' + d);
    maux_pidbuf[n++] = (char)('0' + p);
#endif
    maux_pidbuf[n++] = '\n';
    return write(fd, maux_pidbuf, (size_t)n) == n ? 0 : -1;
}

/* Close then unlink only if the path still records us: an orphan-lock
 * breaker with a stale read must not make us unlink its new lock.  Returns
 * true when we owned the lock and removed it. */
int maux_lock_release(int rfd, const char *rpath, int self)
{
    int owned;
    close(rfd);
    owned = maux_lease_read_pid_at(rpath) == self;
    if (owned)
        (void)maux_lease_unlink(rpath);
    return owned;
}

/* Close a lease fd and unlink the path only if it still records us. */
void maux_lease_cleanup(int fd, const char *path, int self)
{
    close(fd);
    if (maux_lease_read_pid_at(path) == self)
        (void)maux_lease_unlink(path);
}

#if defined(COGS_LC)
#pragma clang attribute pop
#endif
