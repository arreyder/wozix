/* chown(2)/lchown(2) via SYS_VSETATTR (A2-732, lab patch 0024): real
 * Bank-59 VFS_SETATTR on a Minix path. uid_t/gid_t are the SDK's unsigned
 * char; (uid_t)-1 / (gid_t)-1 leave that side unchanged (its mask bit
 * stays clear). On a stock/pre-0024 kernel maux_vsetattr fails with
 * ENOSYS, which is exactly what this entry point used to return
 * unconditionally (A2-701 stub). ProDOS has no owners, so there is no
 * MLI fallback: non-VFS paths fail with the kernel's MLIE_NOVOL.
 * lchown is identical: the SDK has no symlink distinction on either FS. */
#include <stddef.h>   /* first: host builds need its size_t before the SDK's */
#include <sys/stat.h>
#include <sys/types.h>
#include "internal.h"

static int vchown(const char *path, uid_t uid, gid_t gid)
{
    struct maux_vsetattr a;

    a.path = path;
    a.mask = 0;
    a.mode = 0;
    a.mtime = 0;
    if (uid != (uid_t)-1) {
        a.mask |= VSA_M_UID;
        a.uid = uid;
    } else {
        a.uid = 0;
    }
    if (gid != (gid_t)-1) {
        a.mask |= VSA_M_GID;
        a.gid = gid;
    } else {
        a.gid = 0;
    }
    return maux_vsetattr(&a);
}

int chown(const char *path, uid_t uid, gid_t gid)
{
    return vchown(path, uid, gid);
}

int lchown(const char *path, uid_t uid, gid_t gid)
{
    return vchown(path, uid, gid);
}
