/* N13 *at() wrappers (sdk/maux/common/at.c).
 *
 * maux has no fd-relative syscalls: the kernel resolves every path against
 * the process prefix, never against an open fd. So each *at() call with
 * AT_FDCWD or an absolute path dispatches straight to the plain call, and
 * anything else fails cleanly without touching the filesystem:
 *
 *   EBADF   dirfd is neither AT_FDCWD nor a valid open fd (via fstat)
 *   ENOTDIR dirfd is valid but not a directory
 *   ENOTSUP dirfd is a valid directory but the path is relative (the kernel
 *           cannot anchor a lookup to it)
 *   EINVAL  bad path/flags (NULL or empty path, unknown flag bits)
 *
 * AT_REMOVEDIR makes unlinkat() dispatch to rmdir(); AT_SYMLINK_NOFOLLOW
 * makes fstatat() dispatch to lstat() (a no-op on ProDOS, which has no
 * links). There is no AT_EMPTY_PATH. Zero new syscalls: this file only
 * calls open/stat/lstat/fstat/unlink/rmdir/rename/mkdir.
 *
 * _POSIX_C_SOURCE exposes AT_* and lstat() in hosted libc headers; the
 * maux SDK headers declare them unconditionally and ignore this macro.
 */
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>

/* 1 when the call may proceed on path directly; 0 after setting errno. */
static int at_resolve(int dirfd, const char *path)
{
    struct stat st;
    if (!path || !*path) {
        errno = EINVAL;
        return 0;
    }
    if (dirfd == AT_FDCWD || path[0] == '/')
        return 1;
    if (fstat(dirfd, &st) != 0)
        return 0;               /* EBADF (or other) from fstat */
    if (!S_ISDIR(st.st_mode)) {
        errno = ENOTDIR;
        return 0;
    }
    errno = ENOTSUP;            /* valid dirfd, but no fd-relative lookup */
    return 0;
}

int openat(int dirfd, const char *path, int flags, ...)
{
    /* mode intentionally unread: ProDOS CREATE uses fixed access 0xC3,
     * exactly like open() above. */
    if (!at_resolve(dirfd, path))
        return -1;
    return open(path, flags);
}

int fstatat(int dirfd, const char *path, struct stat *st, int flags)
{
    if ((flags & ~AT_SYMLINK_NOFOLLOW) != 0) {
        errno = EINVAL;
        return -1;
    }
    if (!at_resolve(dirfd, path))
        return -1;
    if ((flags & AT_SYMLINK_NOFOLLOW) != 0)
        return lstat(path, st);
    return stat(path, st);
}

int unlinkat(int dirfd, const char *path, int flags)
{
    if ((flags & ~AT_REMOVEDIR) != 0) {
        errno = EINVAL;
        return -1;
    }
    if (!at_resolve(dirfd, path))
        return -1;
    if ((flags & AT_REMOVEDIR) != 0)
        return rmdir(path);
    return unlink(path);
}

int renameat(int olddirfd, const char *oldpath, int newdirfd, const char *newpath)
{
    if (!at_resolve(olddirfd, oldpath))
        return -1;
    if (!at_resolve(newdirfd, newpath))
        return -1;
    return rename(oldpath, newpath);
}

int mkdirat(int dirfd, const char *path, mode_t mode)
{
    if (!at_resolve(dirfd, path))
        return -1;
    return mkdir(path, mode);
}
