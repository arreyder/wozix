/* ENOSYS stub for readlink(2) (A2-701): ProDOS has no symlinks yet. */
#include <errno.h>
#include <unistd.h>

ssize_t readlink(const char *path, char *buf, size_t bufsiz)
{
    (void)path;
    (void)buf;
    (void)bufsiz;
    errno = ENOSYS;
    return -1;
}
