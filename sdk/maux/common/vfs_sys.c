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

/* Explicit LE readers for the 28-byte statfs wire block (mended-order
 * safe on 64-bit hosts: every shift is cast before it widens). */
static unsigned get16(const unsigned char *p)
{
    return (unsigned)p[0] | ((unsigned)p[1] << 8);
}

static unsigned long get32(const unsigned char *p)
{
    return (unsigned long)p[0] |
           ((unsigned long)p[1] << 8) |
           ((unsigned long)p[2] << 16) |
           ((unsigned long)p[3] << 24);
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

int maux_settime(unsigned long secs)
{
    struct maux_vsetattr a;

    a.path = "/";
    a.mask = VSA_M_CLOCK;
    a.mode = a.uid = a.gid = 0;
    a.mtime = secs;
    return maux_vsetattr(&a);
}

int maux_syncfs(void)
{
    struct maux_vsetattr a;

    a.path = "/";
    a.mask = VSA_M_SYNC;
    a.mode = a.uid = a.gid = 0;
    a.mtime = 0;
    return maux_vsetattr(&a);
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

/* VFS statfs (SYS_VSTATFS 34, lab patch 0025): the path only selects
 * the mount -- the op always reads the mount root into the 28-byte LE
 * block, so the kernel probe's remainder is irrelevant and any servable
 * VFS path returns the same geometry. The outbuf rides the stack: the
 * kernel copies out to it like any caller BSS. */
int maux_vstatfs(const char *path, struct maux_vstatfs *out)
{
    unsigned char blk[MSA_BLOCK_LEN];
    unsigned char sfs[28], e;
    if (!path || !out) {
        errno = EINVAL;
        return -1;
    }
    if ((e = maux_mkpath(maux_path, path)) != 0)
        return maux_fail(e);
    blk[0] = MSA_PCOUNT;
    blk[MSA_OFF_PATH + 0] = (unsigned char)(unsigned)maux_path;
    blk[MSA_OFF_PATH + 1] = (unsigned)maux_path >> 8;
    blk[MSA_OFF_OUT + 0] = (unsigned char)(unsigned)sfs;
    blk[MSA_OFF_OUT + 1] = (unsigned)sfs >> 8;
    e = maux_syscall(SYS_VSTATFS, blk);
    if (e)
        return maux_fail(e);
    maux_vstatfs_fill(out, sfs);
    return 0;
}

/* Pure field splitter for the 28-byte LE statfs wire block (own function
 * so the host test pins the offset map directly -- the mock cannot reach
 * maux_vstatfs's stack outbuf through its truncated wire pointer). */
void maux_vstatfs_fill(struct maux_vstatfs *out, const unsigned char sfs[28])
{
    out->total_blocks = get32(sfs + 0);
    out->free_blocks = get32(sfs + 4);
    out->total_inodes = get32(sfs + 8);
    out->free_inodes = get32(sfs + 12);
    out->block_size = get16(sfs + 16);
    out->s_state = get16(sfs + 18);
    out->first_data_zone = get32(sfs + 20);
    out->reserved = get32(sfs + 24);
}

/* VFS hard link (SYS_VLINK 35, lab patch 0025): OLD in PTR1, NEW in
 * PTR2 -- the mended 0025 order (the 0024 kernel sent them swapped).
 * The parm block is MLI-RENAME-shaped, so the wire layout matches
 * maux_vrename's with only the call number changed. */
int maux_vlink(const char *oldpath, const char *newpath)
{
    unsigned char blk[MLK_BLOCK_LEN];
    unsigned char e;
    if (!oldpath || !newpath) {
        errno = EINVAL;
        return -1;
    }
    if ((e = maux_mkpath(maux_path, oldpath)) != 0 ||
        (e = maux_mkpath(vpath1, newpath)) != 0)
        return maux_fail(e);
    blk[0] = MLK_PCOUNT;
    blk[MLK_OFF_OLD + 0] = (unsigned char)(unsigned)maux_path;
    blk[MLK_OFF_OLD + 1] = (unsigned)maux_path >> 8;
    blk[MLK_OFF_NEW + 0] = (unsigned char)(unsigned)vpath1;
    blk[MLK_OFF_NEW + 1] = (unsigned)vpath1 >> 8;
    blk[MLK_BLOCK_LEN - 1] = 0;
    e = maux_syscall(SYS_VLINK, blk);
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

/* A2-1942 (F8): the cutseg VFS probe (CSEG_VPROBE/VFS_PROBE) gates
 * SYS_VSETATTR on an ABSOLUTE virtual path; a plain relative name such
 * as "a" fails the probe and returns MLIE_NOVOL even on the Minix root.
 * chmod() then fell into the ProDOS GETINFO/SETINFO fallback, whose
 * access byte can only express owner write + exec-by-type, so e.g.
 * chmod 755 on a 0777 file returned 0 without changing any mode bit
 * the caller asked for (A2-1928/A2-1935 dogfood F8). Absolutize a
 * relative name against the MLI prefix here (no fs.o pull: GETPFX is a
 * direct MLI call, the same shape getcwd() in fs.c uses) so VSETATTR
 * reaches the kernel's mx_setattr with the full mode. On any GETPFX
 * failure or overflow the original name is used unchanged. */
static char chmod_abs[129];

static const char *chmod_absolutize(const char *name)
{
    static unsigned char pfx[65];
    unsigned char p[3];
    unsigned n = 0, i, k;

    if (!name || name[0] == '/')
        return name;
    p[0] = 1;
    p[1] = (unsigned char)(unsigned)pfx;
    p[2] = (unsigned)(unsigned)pfx >> 8;
    if (maux_syscall(MLI_GETPFX, p) != 0)
        return name;
    for (i = 0; i < pfx[0]; i++) {
        if (n >= sizeof chmod_abs - 1)
            return name;
        chmod_abs[n++] = (char)(pfx[1 + i] & 0x7F);
    }
    if (n > 1 && chmod_abs[n - 1] == '/')
        --n;
    if (n == 0 || chmod_abs[n - 1] != '/') {
        if (n >= sizeof chmod_abs - 1)
            return name;
        chmod_abs[n++] = '/';
    }
    for (k = 0; name[k]; k++) {
        if (n >= sizeof chmod_abs - 1)
            return name;
        chmod_abs[n++] = name[k];
    }
    chmod_abs[n] = '\0';
    return chmod_abs;
}

/* A2-1942 (F8): the ProDOS fallback can only reproduce modes whose
 * group and other classes exactly equal the owner class (access byte
 * carries read/write for all classes alike; the kernel's SET_INFO
 * rewrites only write bits + exec-by-type). Anything else (0755,
 * 0644, 0600, ...) silently keeping the old group/other bits while
 * returning 0 is the F8 bug: fail honestly with ENOSYS instead. */
static int chmod_fallback_representable(mode_t mode)
{
    unsigned owner = ((unsigned)mode >> 6) & 7u;
    unsigned group = ((unsigned)mode >> 3) & 7u;
    unsigned other = (unsigned)mode & 7u;

    return group == owner && other == owner;
}

/* ProDOS access byte: $80 destroy, $40 rename, $02 write, $01 read. */
int chmod(const char *name, mode_t mode)
{
    struct maux_vsetattr a;
    unsigned char g[18], e;
    const char *absname = chmod_absolutize(name);

    a.path = absname;
    a.mask = VSA_M_MODE;
    a.mode = mode;
    a.uid = 0;
    a.gid = 0;
    a.mtime = 0;
    if (maux_vsetattr(&a) == 0)
        return 0;
    if (!vfs_fallback())
        return -1;              /* errno already set by maux_vsetattr */
    if (!chmod_fallback_representable(mode))
        return maux_fail(MAUX_ERR_NOSYS);   /* honest ENOSYS, not silent 0 */
    if ((e = maux_mkpath(maux_path, absname)) != 0)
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
