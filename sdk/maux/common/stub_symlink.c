/* ENOSYS stub for symlink(2) (A2-701): ProDOS has no symlinks yet. */
#include <errno.h>
#include <unistd.h>

int symlink(const char *target, const char *linkpath)
{
    (void)target;
    (void)linkpath;
    errno = ENOSYS;
    return -1;
}
