/* Path calls for maux programs: mkdir, rmdir, chdir, getcwd, unlink,
 * rename, access, chmod, umask, isatty, dup. Each is one ProDOS MLI call
 * (or two) through maux, except rename/chmod which try the Phase 4b VFS
 * syscalls first and fall back to MLI (A2-732). */
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#include "internal.h"

static unsigned char parm[12];
static unsigned char path2[65];

static unsigned char pathcall(unsigned char call, unsigned char count, const char *name)
{
    unsigned char e;
    if ((e = maux_mkpath(maux_path, name)) != 0)
        return e;
    parm[0] = count;
    parm[1] = (unsigned char)(unsigned)maux_path;
    parm[2] = (unsigned)maux_path >> 8;
    return maux_syscall(call, parm);
}

static int done(unsigned char e)
{
    return e ? maux_fail(e) : 0;
}

int mkdir(const char *name, ...)
{
    unsigned char e;
    if ((e = maux_mkpath(maux_path, name)) != 0)
        return maux_fail(e);
    parm[0] = 7;
    parm[1] = (unsigned char)(unsigned)maux_path;
    parm[2] = (unsigned)maux_path >> 8;
    parm[3] = 0xC3;             /* destroy/rename/write/read */
    parm[4] = 0x0F;             /* DIR */
    parm[5] = parm[6] = 0;
    parm[7] = 0x0D;             /* subdirectory */
    parm[8] = parm[9] = parm[10] = parm[11] = 0;
    return done(maux_syscall(MLI_CREATE, parm));
}

int rmdir(const char *name)
{
    struct stat st;
    unsigned char e;
    if (stat(name, &st) < 0)
        return -1;
    if (!S_ISDIR(st.st_mode)) {
        errno = ENOTDIR;
        return -1;
    }
    e = pathcall(MLI_DESTROY, 1, name);
    if (e == 0x4E) {            /* ProDOS refuses a non-empty directory */
        errno = ENOTEMPTY;
        OSERROR = e;
        return -1;
    }
    return done(e);
}

int unlink(const char *name)
{
    return done(pathcall(MLI_DESTROY, 1, name));
}

int chdir(const char *name)
{
    return done(pathcall(MLI_SETPFX, 1, name));
}

char *getcwd(char *buf, size_t size)
{
    static unsigned char pfx[65];
    unsigned char e, n;
    parm[0] = 1;
    parm[1] = (unsigned char)(unsigned)pfx;
    parm[2] = (unsigned)pfx >> 8;
    if ((e = maux_syscall(MLI_GETPFX, parm)) != 0) {
        maux_fail(e);
        return 0;
    }
    n = pfx[0];
    if (n > 1 && (pfx[n] & 0x7F) == '/')
        --n;                    /* ProDOS prefixes end in '/' */
    if (!buf) {                 /* glibc's extension, common in ports */
        if (!size)
            size = n + 1;
        if ((buf = malloc(size)) == 0) {
            errno = ENOMEM;
            return 0;
        }
    }
    if (n + 1 > size) {
        errno = ERANGE;
        return 0;
    }
    for (e = 0; e < n; ++e)
        buf[e] = pfx[e + 1] & 0x7F;
    buf[n] = 0;
    return buf;
}

int rename(const char *from, const char *to)
{
    unsigned char e;
    /* Phase 4b (A2-732): VFS-native cross-directory rename first. On a
     * stock/pre-0024 kernel (ENOSYS) or a non-VFS path (MLIE_NOVOL) the
     * legacy ProDOS MLI_RENAME below is the transparent fallback. */
    if (maux_vrename(from, to) == 0)
        return 0;
    e = OSERROR;
    if (e != MAUX_ERR_NOSYS && e != MLI_ERR_NOVOL)
        return -1;              /* errno already set by maux_vrename */
    if ((e = maux_mkpath(maux_path, from)) != 0 || (e = maux_mkpath(path2, to)) != 0)
        return maux_fail(e);
    parm[0] = 2;
    parm[1] = (unsigned char)(unsigned)maux_path;
    parm[2] = (unsigned)maux_path >> 8;
    parm[3] = (unsigned char)(unsigned)path2;
    parm[4] = (unsigned)path2 >> 8;
    return done(maux_syscall(MLI_RENAME, parm));
}

int access(const char *name, int mode)
{
    struct stat st;
    if (stat(name, &st) < 0)
        return -1;
    if (((mode & R_OK) && !(st.st_mode & 0400)) || ((mode & W_OK) && !(st.st_mode & 0200))
        || ((mode & X_OK) && !(st.st_mode & 0100))) {
        errno = EACCES;
        return -1;
    }
    return 0;
}

/* ProDOS access byte: $80 destroy, $40 rename, $02 write, $01 read. */
int chmod(const char *name, mode_t mode)
{
    struct maux_vsetattr a;
    unsigned char g[18], e;
    /* Phase 4b (A2-732): VFS-native setattr first (full mode bits on a
     * Minix root). ENOSYS (stock kernel) or MLIE_NOVOL (ProDOS path)
     * falls through to the legacy GETINFO/SETINFO mapping below. */
    a.path = name;
    a.mask = VSA_M_MODE;
    a.mode = mode;
    a.uid = 0;
    a.gid = 0;
    a.mtime = 0;
    if (maux_vsetattr(&a) == 0)
        return 0;
    e = OSERROR;
    if (e != MAUX_ERR_NOSYS && e != MLI_ERR_NOVOL)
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
    return done(maux_syscall(MLI_SETINFO, g));
}

mode_t umask(mode_t mask)
{
    (void)mask;
    return 022;                 /* no owners: nothing to mask */
}
