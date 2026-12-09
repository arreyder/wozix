/* Phase 4b VFS syscalls (lab patch 0024, A2-732): SYS_CUTOVER (31),
 * SYS_VSETATTR (32) and SYS_VRENAME (33) wrappers, plus the POSIX
 * chmod(2)/rename(2) entry points built on them, all in their own
 * translation unit so binaries that never call them link 0 extra bytes
 * (fs.c must not reference these symbols: fs.o consumers would pull
 * this object, and httpget -- a rename caller with ~80 B RAM slack --
 * would overflow; see A2-732 report).
 *
 * Wire shapes (inc/sc.proc.equ, byte-exact):
 *   VSETATTR 14 bytes: {pcount=6, path(2), mask, mode(2), uid(2), gid(2),
 *                       mtime(4 LE)}   -- path at MLI_PATHLO offset
 *   VRENAME   6 bytes: {pcount=2, old(2), new(2), pad}
 * Paths are length-prefixed via maux_mkpath, the fs.c convention the
 * kernel's PCPY slot copies expect. Path buffer 1 is the shared
 * maux_path (fileio.o, already linked by any fs consumer); buffer 2 is
 * ours alone. Parm blocks live on the stack (synchronous syscall).
 * Errors come back as the raw kernel byte through maux_fail
 * (ERR_NOSYS $E2 -> ENOSYS on stock kernels, MLIE_NOVOL $45 off-VFS);
 * OSERROR keeps the raw byte for the POSIX fallbacks' test. */
#include <stddef.h>   /* first: host builds need its size_t before the SDK's */
#include <errno.h>
#include <sys/stat.h>
#include "internal.h"

static unsigned char vpath1[65];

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
    unsigned char blk[VSA_BLOCK_LEN];
    unsigned char e;

    if (!a || !a->path) {
        errno = EINVAL;
        return -1;
    }
    if ((e = maux_mkpath(maux_path, a->path)) != 0)
        return maux_fail(e);
    blk[0] = VSA_PCOUNT;
    blk[1] = (unsigned char)(unsigned)maux_path;
    blk[2] = (unsigned)maux_path >> 8;
    blk[VSA_OFF_MASK] = (unsigned char)a->mask;
    put16(blk + VSA_OFF_MODE, a->mode);
    put16(blk + VSA_OFF_UID, a->uid);
    put16(blk + VSA_OFF_GID, a->gid);
    put32(blk + VSA_OFF_MTIME, a->mtime);
    e = maux_syscall(SYS_VSETATTR, blk);
    return e ? maux_fail(e) : 0;
}

int maux_vrename(const char *from, const char *to)
{
    unsigned char blk[VRN_BLOCK_LEN];
    unsigned char e;

    if (!from || !to) {
        errno = EINVAL;
        return -1;
    }
    if ((e = maux_mkpath(maux_path, from)) != 0 || (e = maux_mkpath(vpath1, to)) != 0)
        return maux_fail(e);
    blk[0] = VRN_PCOUNT;
    blk[1] = (unsigned char)(unsigned)maux_path;
    blk[2] = (unsigned)maux_path >> 8;
    blk[3] = (unsigned char)(unsigned)vpath1;
    blk[4] = (unsigned)vpath1 >> 8;
    blk[5] = 0;
    e = maux_syscall(SYS_VRENAME, blk);
    return e ? maux_fail(e) : 0;
}

int maux_cutover(void)
{
    unsigned char e = maux_syscall(SYS_CUTOVER, (void *)0);

    return e ? maux_fail(e) : 0;
}

/* Fallback test shared by both POSIX entry points: ENOSYS (stock
 * kernel) or MLIE_NOVOL (path not on a VFS mount) means "try ProDOS";
 * every other error is final (errno already set by the wrapper). */
static int vfs_fallback(void)
{
    unsigned char e = OSERROR;

    return e == MAUX_ERR_NOSYS || e == MLI_ERR_NOVOL;
}

int rename(const char *from, const char *to)
{
    unsigned char blk[12];
    unsigned char e;

    if (maux_vrename(from, to) == 0)
        return 0;
    if (!vfs_fallback())
        return -1;              /* errno already set by maux_vrename */
    if ((e = maux_mkpath(maux_path, from)) != 0 || (e = maux_mkpath(vpath1, to)) != 0)
        return maux_fail(e);
    blk[0] = 2;
    blk[1] = (unsigned char)(unsigned)maux_path;
    blk[2] = (unsigned)maux_path >> 8;
    blk[3] = (unsigned char)(unsigned)vpath1;
    blk[4] = (unsigned)vpath1 >> 8;
    blk[5] = 0;
    e = maux_syscall(MLI_RENAME, blk);
    return e ? maux_fail(e) : 0;
}

/* ProDOS access byte: $80 destroy, $40 rename, $02 write, $01 read. */
int chmod(const char *name, mode_t mode)
{
    struct maux_vsetattr a;
    unsigned char g[18], e;

    a.path = name;
    a.mask = VSA_M_MODE;
    a.mode = mode;
    a.uid = 0;
    a.gid = 0;
    a.mtime = 0;
    if (maux_vsetattr(&a) == 0)
        return 0;
    if (!vfs_fallback())
        return -1;              /* errno already set by maux_vsetattr */
    if ((e = maux_mkpath(maux_path, name)) != 0)
        return maux_fail(e);
    g[0] = 10;
    g[1] = (unsigned char)(unsigned)maux_path;
    g[2] = (unsigned)maux_path >> 8;
    if ((e = maux_syscall(MLI_GETINFO, g)) != 0)
        return maux_fail(e);
    g[0] = 7;                   /* SET_FILE_INFO keeps GET_FILE_INFO's layout */
    g[3] = (g[3] & ~0xC3) | ((mode & 0400) ? 0x01 : 0)
           | ((mode & 0200) ? 0xC2 : 0);
    return (e = maux_syscall(MLI_SETINFO, g)) ? maux_fail(e) : 0;
}
