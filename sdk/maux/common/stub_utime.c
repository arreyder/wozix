/* utime(2)/utimes(2) via SYS_VSETATTR (A2-732, lab patch 0024): sets the
 * Minix mtime (VSA_M_MTIME) through Bank-59 VFS_SETATTR. A NULL times
 * pointer means "now" (time(NULL)); utimes uses tv[1].tv_sec. On a
 * stock/pre-0024 kernel maux_vsetattr fails with ENOSYS -- the value
 * this entry point returned unconditionally as the A2-701 stub, which
 * touch(1) treats as create-only, so stock behavior is unchanged.
 * Non-VFS paths fail with the kernel's MLIE_NOVOL (no MLI fallback:
 * ProDOS SET_FILE_INFO has no usable time field). */
#include <stddef.h>   /* first: host builds need its size_t before the SDK's */
#include <time.h>
#include <utime.h>
#include "internal.h"

int utime(const char *path, const struct utimbuf *times)
{
    struct maux_vsetattr a;

    a.path = path;
    a.mask = VSA_M_MTIME;
    a.mode = 0;
    a.uid = 0;
    a.gid = 0;
    a.mtime = times ? (unsigned long)times->modtime : (unsigned long)time(NULL);
    return maux_vsetattr(&a);
}

int utimes(const char *path, const struct timeval times[2])
{
    struct maux_vsetattr a;

    a.path = path;
    a.mask = VSA_M_MTIME;
    a.mode = 0;
    a.uid = 0;
    a.gid = 0;
    a.mtime = times ? (unsigned long)times[1].tv_sec : (unsigned long)time(NULL);
    return maux_vsetattr(&a);
}
