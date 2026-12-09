/* Stub for sync(2) (A2-701): the kernel has no global sync syscall yet;
 * /bin/sync pairs this no-op with best-effort fsync(2) on the roots. */
#include <unistd.h>

void sync(void)
{
}
