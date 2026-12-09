/* ENOSYS stubs for chown(2)/lchown(2) (A2-701): ProDOS has no owners and
 * the VFS has no setattr path yet (Phase 3b VFS_SETATTR). uid_t/gid_t are
 * the SDK's unsigned char; callers pass (uid_t)-1 to leave a side unchanged. */
#include <errno.h>
#include <sys/stat.h>
#include <sys/types.h>

int chown(const char *path, uid_t uid, gid_t gid)
{
    (void)path;
    (void)uid;
    (void)gid;
    errno = ENOSYS;
    return -1;
}

int lchown(const char *path, uid_t uid, gid_t gid)
{
    (void)path;
    (void)uid;
    (void)gid;
    errno = ENOSYS;
    return -1;
}
