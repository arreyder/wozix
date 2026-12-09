/* link(2) via SYS_VLINK (A2-738, lab patch 0025): the real Bank-59
 * VFS_LINK on a Minix path pair (OLD in PTR1, NEW in PTR2). ProDOS has
 * no hard links, so there is no MLI fallback: stock/pre-0025 kernels
 * fail ENOSYS -- the A2-701 value, which ln(1) already reports as
 * "operation not supported on this filesystem" -- and off-VFS paths
 * fail with the kernel's MLIE_NOVOL. Own object so non-callers pay 0 B,
 * same granularity as the A2-732 chmod/rename split. */
#include <stddef.h>

#include "internal.h"

int link(const char *oldpath, const char *newpath)
{
    return maux_vlink(oldpath, newpath);
}
