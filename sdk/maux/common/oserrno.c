/* ProDOS and maux error codes -> errno. Its own module (was in fileio.c) so
 * that ___mappederrno, used by the cc65 read/write paths, links only this
 * table and not the whole POSIX file layer (integration fix, 2026-12-01:
 * cc65 hello world 12,203 -> see docs/integration/review-0008-repair.md). */
#include <errno.h>
#include "internal.h"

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
