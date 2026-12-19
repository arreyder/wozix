/* sync(2). On the ProDOS-free kernel (A2-902) the file layer takes it as a
 * setattr whose whole mask is VSA_M_SYNC and flushes everything, marking the
 * volume clean; on any other kernel that is refused and sync stays the no-op
 * it was (A2-701), /bin/sync pairing it with fsync(2) on the roots. */
#include <stddef.h>
#include <sys/types.h>
#include <unistd.h>

#include <maux.h>

void sync(void)
{
    (void)maux_syncfs();
}
