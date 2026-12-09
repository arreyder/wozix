/* ENOSYS stub for link(2) (A2-701): ProDOS has no hard links and the VFS
 * has no link op yet (Phase 3b). Own object so non-callers pay 0 B. */
#include <errno.h>
#include <unistd.h>

int link(const char *oldpath, const char *newpath)
{
    (void)oldpath;
    (void)newpath;
    errno = ENOSYS;
    return -1;
}
