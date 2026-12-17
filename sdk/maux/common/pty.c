/* pty_open_pair (A2-1381): open a named kernel PTY pair. The
 * path is built by hand -- this object is pulled in by fd-heavy
 * programs and should not drag sprintf in with it. */
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <pty.h>

int pty_open_pair(int n, int *master_out, int *slave_out)
{
    char path[16];
    int m, s, i;

    if (n < 0 || n >= PTY_PAIRS || !master_out || !slave_out) {
        errno = EINVAL;
        return -1;
    }
    /* "/dev/ptym" + digit + NUL */
    for (i = 0; i < 9; ++i)
        path[i] = "/dev/ptym"[i];
    path[9] = (char)('0' + n);
    path[10] = 0;
    m = open(path, O_RDWR);
    if (m < 0)
        return -1;
    /* "/dev/pty" + digit + NUL */
    for (i = 0; i < 8; ++i)
        path[i] = "/dev/pty"[i];
    path[8] = (char)('0' + n);
    path[9] = 0;
    s = open(path, O_RDWR);
    if (s < 0) {
        int e = errno;
        close(m);
        errno = e;
        return -1;
    }
    *master_out = m;
    *slave_out = s;
    return 0;
}

int pty_open_any(int *master_out, int *slave_out, int *index_out)
{
    int n;

    if (!master_out || !slave_out) {
        errno = EINVAL;
        return -1;
    }
    for (n = 0; n < PTY_PAIRS; ++n) {
        if (pty_open_pair(n, master_out, slave_out) == 0) {
            if (index_out)
                *index_out = n;
            return 0;
        }
    }
    errno = EBUSY;              /* every pair busy: fail closed */
    return -1;
}
