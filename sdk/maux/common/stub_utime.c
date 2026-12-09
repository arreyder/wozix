/* ENOSYS stubs for utime(2)/utimes(2) (A2-701): the SDK clock/FS path has
 * no set-times operation yet (ProDOS dates are minute-resolution and
 * read-derived). touch(1) treats ENOSYS as create-only. */
#include <errno.h>
#include <utime.h>

int utime(const char *path, const struct utimbuf *times)
{
    (void)path;
    (void)times;
    errno = ENOSYS;
    return -1;
}

int utimes(const char *path, const struct timeval times[2])
{
    (void)path;
    (void)times;
    errno = ENOSYS;
    return -1;
}
