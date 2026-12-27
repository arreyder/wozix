/* ProDOS MLI and maux error mapping + core error helper.
 * Kept in its own translation unit so cc65's ld65 links only this small
 * error module when ___mappederrno, maux_fail(), or maux_oserror() is
 * referenced, without pulling fileio.o (open/lseek/maux_mkpath) or proc.o. */
#include <errno.h>
#include "internal.h"

void (*maux_intr_hook)(void);           /* set by signal(): run handlers on EINTR */

int __fastcall__ __osmaperrno(unsigned char oserror)
{
    /* M7+ VFS gap codes ($EC-$EF): no ProDOS byte maps to the right errno.
     * One 8-bit subtract + compare, then a 4-byte table. Four more switch
     * cases instead (A2-554's first form) pushed cc65 past a short-branch
     * ("Range error (130 not in [-128..127])") and grew llvm-mos's $E0-$FF
     * jump table by 42 B, which cost msh 55 B of its $BE00 margin. This form
     * keeps the big switch's table at its pre-A2-554 size (A2-595). */
    {
        unsigned char g = (unsigned char)(oserror - 0xECu);
        if (g < 4u) {
            static const unsigned char gap[4] = { ENOTDIR, EISDIR, ENOTEMPTY, EROFS };
            return gap[g];
        }
    }
    if (oserror == 0xF1u)                  /* ERR_PERM (A2-893) */
        return EPERM;
    switch (oserror) {
    case 0x00: return 0;
    case 0x27: return EIO;
    case 0x2B: case 0x4E: return EACCES;   /* write protected, access */
    case 0x40: case 0x44: case 0x45: case 0x46: return ENOENT;
    case 0x47: return EEXIST;
    case 0x48: case 0x49: return ENOSPC;
    case 0x4D: return EINVAL;              /* position out of range */
    case 0x42: case 0xE9: return EMFILE;
    case 0x50: return EBUSY;               /* file is open */
    case 0x43: return EBADF;
    case 0x4A: case 0x4B: case 0x52: return EINVAL; /* version, storage type, not ProDOS */
    case 0x2F: return ENODEV;              /* device offline */
    case 0x51: case 0x5A: return EIO;      /* directory/bitmap damaged */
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

#ifndef __CC65__
__attribute__((noinline))
#endif
int maux_fail(unsigned char code)
{
    OSERROR = code;
    errno = __osmaperrno(code);
    if (code == 0xE8 && maux_intr_hook) /* ERR_INTR: a held signal */
        maux_intr_hook();
    return -1;
}

unsigned char maux_oserror(void)
{
    return OSERROR;
}

/* A2-3860: native opcodes (PD_STAT 0xDE) return direct POSIX errno values
 * (see pdos.h). Unsupportable/unsupported markers mean "try the legacy MLI
 * path" (stock ProDOS bad command $01, old kernel unwired $E6, ERR_INVAL
 * $E1, ERR_NOSYS $E2, legacy $53). */
int maux_native_unsupported(unsigned char e)
{
    return e == 0x01 || e == 0x04 || e == 0x53 ||
           e == 0xE1 || e == 0xE2 || e == 0xE6;
}

#ifdef __CC65__
static int native_errno(unsigned char e)
{
    switch (e) {
    case 1: return EPERM;
    case 2: return ENOENT;
    case 5: return EIO;
    case 9: return EBADF;
    case 13: return EACCES;
    case 16: return EBUSY;
    case 17: return EEXIST;
    case 19: return ENODEV;
    case 20: return ENOTDIR;
    case 21: return EISDIR;
    case 22: return EINVAL;
    case 24: return EMFILE;
    case 28: return ENOSPC;
    case 30: return EROFS;
    case 38: return ENOSYS;
    case 39: return ENOTEMPTY;
    default: return EIO;
    }
}
#else
#define native_errno(e) ((int)(e))
#endif

#ifndef __CC65__
__attribute__((noinline))
#endif
int maux_native_fail(unsigned char e)
{
    OSERROR = e;
    errno = native_errno(e);
    return -1;
}
