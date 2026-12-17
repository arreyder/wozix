/* mount.c -- SYS_VROOT MOUNT/UMOUNT/MNTROW wrappers (A2-1391).
 *
 * The direct kernel forwards VROOT ops 1/2/6 to the Bank-59 mount table:
 * the 4-byte parm block {op, pointer, unit}. Op 6 copies the three unit
 * bytes, in slot order "/" / "/mnt" / "/home". A kernel without the table
 * answers ERR_INVAL ($53): the wrappers map it to ENOSYS/EINVAL through
 * maux_fail like every other VFS call (osmaperrno). Own object so tools
 * that never mount link no extra bytes. */
#include <errno.h>
#include "internal.h"
#include "mount.h"

static unsigned char mp[4];

const char *maux_mount_point(unsigned int slot)
{
    if (slot == 1)
        return "/mnt";
    if (slot == 2)
        return "/home";
    return "/";
}

int maux_mount(unsigned int unit, const char *dir)
{
    unsigned char e;

    if (!dir || unit < 1 || unit > 8) {
        errno = EINVAL;
        return -1;
    }
    if ((e = maux_mkpath(maux_path, dir)) != 0)
        return maux_fail(e);
    mp[0] = 1;
    mp[1] = (unsigned char)(unsigned)maux_path;
    mp[2] = (unsigned)maux_path >> 8;
    mp[3] = (unsigned char)unit;
    e = maux_syscall(SYS_VROOT, mp);
    return e ? maux_fail(e) : 0;
}

int maux_umount(const char *dir)
{
    unsigned char e;

    if (!dir) {
        errno = EINVAL;
        return -1;
    }
    if ((e = maux_mkpath(maux_path, dir)) != 0)
        return maux_fail(e);
    mp[0] = 2;
    mp[1] = (unsigned char)(unsigned)maux_path;
    mp[2] = (unsigned)maux_path >> 8;
    mp[3] = 0;
    e = maux_syscall(SYS_VROOT, mp);
    return e ? maux_fail(e) : 0;
}

int maux_mount_list(unsigned char *units)
{
    unsigned char e;

    if (!units) {
        errno = EINVAL;
        return -1;
    }
    mp[0] = 6;
    mp[1] = (unsigned char)(unsigned)units;
    mp[2] = (unsigned)units >> 8;
    mp[3] = 0;
    e = maux_syscall(SYS_VROOT, mp);
    return e ? maux_fail(e) : 0;
}
