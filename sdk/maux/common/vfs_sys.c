/* Phase 4b VFS syscalls (lab patch 0024, A2-732): SYS_CUTOVER (31),
 * SYS_VSETATTR (32) and SYS_VRENAME (33) wrappers, kept in their own
 * translation unit so binaries that never call them link 0 extra bytes.
 *
 * Wire shapes (inc/sc.proc.equ, byte-exact):
 *   VSETATTR 14 bytes: {pcount=6, path(2), mask, mode(2), uid(2), gid(2),
 *                       mtime(4 LE)}   -- path at MLI_PATHLO offset
 *   VRENAME   6 bytes: {pcount=2, old(2), new(2), pad}
 * Paths are length-prefixed via maux_mkpath, the fs.c convention the
 * kernel's PCPY slot copies expect. Errors come back as the raw kernel
 * byte through maux_fail (ERR_NOSYS $E2 -> ENOSYS on stock kernels,
 * MLIE_NOVOL $45 off-VFS); OSERROR keeps the raw byte for fs.c's
 * fallback test. */
#include <errno.h>
#include "internal.h"

static unsigned char vpath0[65];
static unsigned char vpath1[65];
static unsigned char vblk[VSA_BLOCK_LEN];

static void put16(unsigned char *p, unsigned int v)
{
    p[0] = (unsigned char)v;
    p[1] = (unsigned char)(v >> 8);
}

static void put32(unsigned char *p, unsigned long v)
{
    p[0] = (unsigned char)v;
    p[1] = (unsigned char)(v >> 8);
    p[2] = (unsigned char)(v >> 16);
    p[3] = (unsigned char)(v >> 24);
}

int maux_vsetattr(const struct maux_vsetattr *a)
{
    unsigned char e;

    if (!a || !a->path) {
        errno = EINVAL;
        return -1;
    }
    if ((e = maux_mkpath(vpath0, a->path)) != 0)
        return maux_fail(e);
    vblk[0] = VSA_PCOUNT;
    vblk[1] = (unsigned char)(unsigned)vpath0;
    vblk[2] = (unsigned)vpath0 >> 8;
    vblk[VSA_OFF_MASK] = (unsigned char)a->mask;
    put16(vblk + VSA_OFF_MODE, a->mode);
    put16(vblk + VSA_OFF_UID, a->uid);
    put16(vblk + VSA_OFF_GID, a->gid);
    put32(vblk + VSA_OFF_MTIME, a->mtime);
    e = maux_syscall(SYS_VSETATTR, vblk);
    return e ? maux_fail(e) : 0;
}

int maux_vrename(const char *from, const char *to)
{
    unsigned char e;

    if (!from || !to) {
        errno = EINVAL;
        return -1;
    }
    if ((e = maux_mkpath(vpath0, from)) != 0 || (e = maux_mkpath(vpath1, to)) != 0)
        return maux_fail(e);
    vblk[0] = VRN_PCOUNT;
    vblk[1] = (unsigned char)(unsigned)vpath0;
    vblk[2] = (unsigned)vpath0 >> 8;
    vblk[3] = (unsigned char)(unsigned)vpath1;
    vblk[4] = (unsigned)vpath1 >> 8;
    vblk[5] = 0;
    e = maux_syscall(SYS_VRENAME, vblk);
    return e ? maux_fail(e) : 0;
}

int maux_cutover(void)
{
    unsigned char e = maux_syscall(SYS_CUTOVER, (void *)0);

    return e ? maux_fail(e) : 0;
}
