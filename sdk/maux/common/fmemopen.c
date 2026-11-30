/* fmemopen for reading (POSIX.1-2008), on maux: the buffer is written to
 * a temporary file in /tmp and opened; the files are removed at exit.
 * Write modes are not supported (EINVAL). */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static unsigned char nfiles;
static char names[8][24];

static void cleanup(void)
{
    while (nfiles)
        unlink(names[--nfiles]);
}

FILE *fmemopen(void *buf, size_t size, const char *mode)
{
    int fd;
    FILE *f;
    if (mode[0] != 'r' || strchr(mode, '+') || nfiles == 8) {
        errno = EINVAL;
        return 0;
    }
    sprintf(names[nfiles], "/tmp/fmem%d.%u", getpid(), (unsigned)nfiles);
    if ((fd = open(names[nfiles], O_WRONLY | O_CREAT | O_TRUNC)) < 0)
        return 0;
    if (size && write(fd, buf, size) != (int)size) {
        close(fd);
        return 0;
    }
    close(fd);
    if ((f = fopen(names[nfiles], "r")) == 0)
        return 0;
    if (!nfiles)
        atexit(cleanup);
    ++nfiles;
    return f;
}
