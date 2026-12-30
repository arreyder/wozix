/* Path calls for maux programs: mkdir, rmdir, chdir, getcwd, unlink,
 * access, umask, isatty, dup. Each is one ProDOS MLI call (or two)
 * through maux. rename/chmod live in vfs_sys.c (A2-732): keeping them
 * here would make every fs.o consumer pull the Phase 4b wrappers. */
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#include "internal.h"

static unsigned char parm[12];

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

/* Typed destroy through SYS_XUNLINK (kernel patch 0047): the
 * kernel GET_FILE_INFOs and refuses a type mismatch in the same
 * syscall body, so no context switch can swap the operand's
 * type between a userland stat() and DESTROY (the old rmdir
 * race: stat said dir, DESTROY then removed whatever file had
 * replaced it). pathcall() puts its count byte at parm[0], which
 * is exactly where XUNLINK carries the mode. */
static unsigned char typed_destroy(unsigned char mode, const char *name)
{
    /* pathcall's byte at parm[0] is the mode here, not a count. */
    unsigned char e = pathcall(SYS_XUNLINK, mode, name);
    if (e != MAUX_ERR_NOSYS)
        return e;
    /* No SYS_XUNLINK on this kernel (stock, or play before
     * cutover; direct images serve it, direct kernel
     * patch 0059): degrade to GET_FILE_INFO + DESTROY, KEEPING
     * the type guard -- the same GFI check stat() makes first
     * (type $0F or storage $0D/$0F = directory), written inline
     * because stat.o busts msh's $BE00 LC payload (judge
     * A2-3548 SDK-01). A bare DESTROY here deleted regular
     * files via rmdir() (data loss). If GFI fails, the type is
     * unknown: do not DESTROY at all. Only the atomicity (no
     * race window) is lost without the syscall. */
    {
        /* The GFI parmlist is 18 bytes (access at +3 through
         * create_time at +14..+17) and the direct kernel writes
         * the extended reply regardless of the count byte, so
         * ask for stock ProDOS's 10-parameter form (12 is
         * $04 BAD PARAMETER COUNT there) in stat()'s 20-byte
         * buffer shape (judge A2-3551 SDK-01: a 14-byte buffer
         * overflowed by 4 bytes on every direct unlink/rmdir). */
        unsigned char gfi[20];
        unsigned char ge;
        int isdir;
        if ((ge = maux_mkpath(maux_path, name)) != 0)
            return ge;
        gfi[0] = 10;
        gfi[1] = (unsigned char)(unsigned)maux_path;
        gfi[2] = (unsigned)maux_path >> 8;
        if ((ge = maux_syscall(MLI_GETINFO, gfi)) != 0)
            return ge;          /* type unknown: never DESTROY */
        isdir = (gfi[4] == 0x0F || gfi[7] == 0x0D || gfi[7] == 0x0F);
        if (mode == XUNLINK_DIR && !isdir)
            return MLI_ERR_NOTDIR;
        if (mode == XUNLINK_FILE && isdir)
            return MLI_ERR_ISDIR;
    }
    return pathcall(MLI_DESTROY, 1, name);
}

int rmdir(const char *name)
{
    unsigned char e = typed_destroy(XUNLINK_DIR, name);
    if (e == 0x4E) {            /* ProDOS refuses a non-empty directory */
        errno = ENOTEMPTY;
        OSERROR = e;
        return -1;
    }
    return done(e);             /* ERR_NOTDIR ($EC) maps to ENOTDIR */
}

int unlink(const char *name)
{
    /* ERR_ISDIR ($ED) maps to EISDIR: an empty directory is no
     * longer silently destroyed by unlink, as POSIX requires. */
    return done(typed_destroy(XUNLINK_FILE, name));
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

int access(const char *name, int mode)
{
    struct stat st;
    /* LLVM-MOS tries native PD_STAT_ACCESS first; cc65 keeps the legacy
     * stat-mode check to preserve its ld65 whole-object image size. */
#ifndef __CC65__
    unsigned char ap[6], e;
    if ((e = maux_mkpath(maux_path, name)) != 0)
        return maux_fail(e);
    ap[0] = PD_STAT_ACCESS;
    ap[1] = (unsigned char)(unsigned)maux_path;
    ap[2] = (unsigned)maux_path >> 8;
    ap[3] = (unsigned char)mode;
    ap[4] = (unsigned char)((unsigned)mode >> 8);
    ap[5] = 0;
    e = maux_syscall(MLI_STAT, ap);
    if (e == 0)
        return 0;
    if (!maux_native_unsupported(e))
        return maux_native_fail(e);
#endif
    if (stat(name, &st) < 0)
        return -1;
    if (((mode & R_OK) && !(st.st_mode & 0400)) || ((mode & W_OK) && !(st.st_mode & 0200))
        || ((mode & X_OK) && !(st.st_mode & 0100))) {
        errno = EACCES;
        return -1;
    }
    return 0;
}

mode_t umask(mode_t mask)
{
    (void)mask;
    return 022;                 /* no owners: nothing to mask */
}
