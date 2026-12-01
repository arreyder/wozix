/* File calls for cc65 programs on maux: open/close/lseek/remove and errno
 * mapping. maux forwards these to ProDOS MLI with MLI-shaped parameter
 * lists (maux docs/SYSCALL.md items 3-6b); the kernel maps MLI refnums to
 * small fds (3+) and supplies the 1 KiB io buffers itself. */
#include <fcntl.h>
#include <errno.h>
#include <unistd.h>
#include <stdio.h>
#include "internal.h"

/* Shared by the cc65 and LLVM-MOS SDKs; the libcs spell a few names
 * differently. */
#ifdef __CC65__
#define SYSREMOVE _sysremove
#else
#define __fastcall__
#define SYSREMOVE __sysremove
#endif

#define SYS_CREAT   0xC0
#define SYS_UNLINK  0xC1
#define SYS_OPEN    0xC8
#define SYS_CLOSE   0xCC
#define SYS_FLUSH   0xCD
#define SYS_SETMARK 0xCE
#define SYS_GETMARK 0xCF
#define SYS_SETEOF  0xD0
#define SYS_GETEOF  0xD1
#define OPEN_RO     0x83
#define OPEN_APPEND 0x23
#define MLI_DUPLICATE 0x47

unsigned char maux_path[65];            /* length-prefixed, 7-bit */
#define path maux_path
static unsigned char parm[12];

void (*maux_intr_hook)(void);           /* set by signal(): run handlers on EINTR */
signed char maux_fdopen_fd = -1;        /* one-shot hijack for fdopen() */

int maux_fail(unsigned char code)
{
    OSERROR = code;
    errno = __osmaperrno(code);
    if (code == 0xE8 && maux_intr_hook) /* ERR_INTR: a held signal */
        maux_intr_hook();
    return -1;
}
#define fail maux_fail

static unsigned char isdot(const char *c)  /* "." or ".." component: 1 or 2 */
{
    if (c[0] != '.')
        return 0;
    if (!c[1] || c[1] == '/')
        return 1;
    return (c[1] == '.' && (!c[2] || c[2] == '/')) ? 2 : 0;
}

/* Copy a C path into a length-prefixed MLI path; 0 or an MLI error.
 * ProDOS (and so maux) has no "." or ".." entries: a path using them is
 * made absolute against the prefix and resolved here. */
unsigned char maux_mkpath(unsigned char *dst, const char *name)
{
    static unsigned char pfx[65];
    const char *c;
    unsigned char n = 0, dots = 0, k;
    for (c = name; *c; ++c)
        if ((c == name || c[-1] == '/') && isdot(c))
            dots = 1;
    if (!dots) {
        const char *s = name;
        while (*s) {
            if (*s == '/' && n > 0 && dst[n] == '/') {
                ++s;                    /* collapse consecutive '/' */
                continue;
            }
            if (n == 64)
                return 0x40;            /* MLI: invalid pathname */
            dst[++n] = *s++ & 0x7F;
        }
        if (n > 1 && dst[n] == '/')
            --n;
        dst[0] = n;
        return n ? 0 : 0x40;
    }
    if (name[0] != '/') {               /* start from the prefix */
        unsigned char p[3];
        p[0] = 1;
        p[1] = (unsigned char)(unsigned)pfx;
        p[2] = (unsigned)pfx >> 8;
        if ((k = maux_syscall(0xC7, p)) != 0)
            return k;
        for (k = 0; k < pfx[0]; ++k)
            dst[1 + k] = pfx[1 + k] & 0x7F;
        n = pfx[0];
        if (n && dst[n] == '/')
            --n;
    }
    for (c = name; *c;) {
        while (*c == '/')
            ++c;
        if (!*c)
            break;
        if ((k = isdot(c)) != 0) {
            if (k == 2)                 /* drop the last component */
                while (n && dst[n--] != '/')
                    ;
            c += k;
            continue;
        }
        if (n == 64)
            return 0x40;
        dst[++n] = '/';
        while (*c && *c != '/') {
            if (n == 64)
                return 0x40;
            dst[++n] = *c++ & 0x7F;
        }
    }
    if (!n)
        dst[++n] = '/';
    dst[0] = n;
    return 0;
}
#define mkpath(name) maux_mkpath(path, name)

static unsigned char markcall(unsigned char call, int fd, unsigned long *v)
{
    unsigned char e;
    parm[0] = 2;
    parm[1] = fd;
    parm[2] = (unsigned char)*v;
    parm[3] = (unsigned char)(*v >> 8);
    parm[4] = (unsigned char)(*v >> 16);
    e = maux_syscall(call, parm);
    *v = parm[2] | ((unsigned long)parm[3] << 8) | ((unsigned long)parm[4] << 16);
    return e;
}

int open(const char *name, int flags, ...)
{
    unsigned char e;
    unsigned long zero = 0;
    if (maux_fdopen_fd >= 0) {
        int fd = maux_fdopen_fd;
        maux_fdopen_fd = -1;
        return fd;
    }
    if ((e = mkpath(name)) != 0)
        return fail(e);
    if (flags & O_CREAT) {
        parm[0] = 7;                    /* CREATE */
        parm[1] = (unsigned char)(unsigned)path;
        parm[2] = (unsigned)path >> 8;
        parm[3] = 0xC3;                 /* access: destroy/rename/write/read */
        parm[4] = 0x04;                 /* TXT */
        parm[5] = 0; parm[6] = 0;       /* aux type */
        parm[7] = 0x01;                 /* seedling */
        parm[8] = parm[9] = parm[10] = parm[11] = 0;    /* date/time: now */
        e = maux_syscall(SYS_CREAT, parm);
        if (e == MLI_DUPLICATE) {
            if (flags & O_EXCL)
                return fail(e);
        } else if (e)
            return fail(e);
    }
    parm[0] = (flags & O_APPEND) ? OPEN_APPEND : ((flags & O_RDWR) == O_RDONLY ? OPEN_RO : 3);
    parm[1] = (unsigned char)(unsigned)path;
    parm[2] = (unsigned)path >> 8;
    parm[3] = parm[4] = 0;              /* io_buffer: kernel-owned */
    parm[5] = 0;
    if ((e = maux_syscall(SYS_OPEN, parm)) != 0)
        return fail(e);
    {
        int fd = parm[5];
        if ((flags & O_TRUNC) && (flags & O_WRONLY)) {
            parm[0] = 2;
            parm[1] = fd;
            parm[2] = parm[3] = parm[4] = 0;
            if ((e = maux_syscall(SYS_SETEOF, parm)) != 0) {
                close(fd);
                return fail(e);
            }
        }
        (void)zero;
        return fd;
    }
}

int __fastcall__ close(int fd)
{
    unsigned char e;
    if (fd < 0 || fd > 7) {
        errno = EBADF;
        return -1;
    }
    maux_rw_reset(fd);
    parm[0] = 1;
    parm[1] = fd;
    if ((e = maux_syscall(SYS_CLOSE, parm)) != 0)
        return fail(e);
    return 0;
}

off_t __fastcall__ lseek(int fd, off_t offset, int whence)
{
    unsigned long base = 0;
    unsigned char e;
    if (fd < 0 || fd > 7) {
        errno = EBADF;
        return -1;
    }
    if (fd < 3 && maux_fdstat(fd) != FDST_FILE) {
        errno = ESPIPE;
        return -1;
    }
    if (whence == SEEK_CUR)
        e = markcall(SYS_GETMARK, fd, &base);
    else if (whence == SEEK_END)
        e = markcall(SYS_GETEOF, fd, &base);
    else if (whence == SEEK_SET)
        e = 0;
    else {
        errno = EINVAL;
        return -1;
    }
    if (e)
        return fail(e);
    base += offset;
    if ((long)base < 0 || base > 0xFFFFFFUL) {
        errno = EINVAL;
        return -1;
    }
    if ((e = markcall(SYS_SETMARK, fd, &base)) != 0)
        return fail(e);
    maux_rw_reset(fd);
    return (off_t)base;
}

int ftruncate(int fd, off_t length)
{
    unsigned long v;
    unsigned char e;
    if (length < 0 || (unsigned long)length > 0xFFFFFFUL) {
        errno = EINVAL;
        return -1;
    }
    v = (unsigned long)length;
    if ((e = markcall(SYS_SETEOF, fd, &v)) != 0)
        return fail(e);
    return 0;
}

int truncate(const char *name, off_t length)
{
    int fd, r;
    fd = open(name, O_RDWR);
    if (fd < 0)
        return -1;
    r = ftruncate(fd, length);
    close(fd);
    return r;
}

int fsync(int fd)
{
    unsigned char e;
    if (fd < 0 || fd > 7 || maux_fdstat(fd) < 0) {
        errno = EBADF;
        return -1;
    }
    if (maux_fdstat(fd) != FDST_FILE)
        return 0;
    parm[0] = 1;
    parm[1] = fd;
    e = maux_syscall(SYS_FLUSH, parm);
    /* maux 1.0 returns ERR_PRODOS_UNWIRED ($E6) for MLI FLUSH ($CD); flush happens on close */
    if (e && e != 0x01 && e != 0xE6 && e != MAUX_ERR_NOSYS && e != MAUX_ERR_INVAL)
        return fail(e);
    return 0;
}

/* remove() calls this; returns the OS error code (0 = ok). */
unsigned char __fastcall__ SYSREMOVE(const char *name)
{
    unsigned char e;
    if ((e = mkpath(name)) != 0)
        return e;
    parm[0] = 1;
    parm[1] = (unsigned char)(unsigned)path;
    parm[2] = (unsigned)path >> 8;
    return maux_syscall(SYS_UNLINK, parm);
}

int __fastcall__ __osmaperrno(unsigned char oserror)
{
    switch (oserror) {
    case 0x00: return 0;
    case 0x27: return EIO;
    case 0x2B: case 0x4E: return EACCES;   /* write protected, access */
    case 0x40: case 0x44: case 0x45: case 0x46: return ENOENT;
    case 0x47: return EEXIST;
    case 0x48: case 0x49: return ENOSPC;
    case 0x4D: return EINVAL;              /* position out of range */
    case 0x42: case 0xE9: return EMFILE;
    case 0x50: return EBUSY;                /* file is open */
    case 0x43: return EBADF;
    case 0x4A: case 0x4B: case 0x52: return EINVAL; /* version, storage type, not ProDOS */
    case 0x2F: return ENODEV;               /* device offline */
    case 0x51: case 0x5A: return EIO;       /* directory/bitmap damaged */
    case 0x53: return EINVAL;
    case 0xE3: return ECHILD;
    case 0xE5: return EPIPE;
    case 0xE7: return E2BIG;
    case 0xE8: return EINTR;
    case 0xEB: return ENOEXEC;
    case 0xE0: return ENOMEM;
    case 0xE1: return EINVAL;
    case 0xE2: return ENOSYS;
    case 0xE4: return EAGAIN;
    }
    return EUNKNOWN;
}
