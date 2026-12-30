/* msh_writecount_host.c -- A2-1921 host test transport for msh's write(2).
 *
 * msh.c is compiled with -Dwrite=msh_count_write, so every write(2) the
 * shell makes lands here; each fd-1 call is appended to $MSH_WRITE_LOG as
 * "<fd> <len> <hex bytes>" (raw open/write, no stdio FILE) and then
 * forwarded with a raw syscall.  scripts/test-a21921-console-ux.py parses
 * the log to assert the line editor's write counts: an end-of-line
 * Backspace is one 3-byte "\b \b" write, not three 1-byte writes.
 *
 * Test-only: never linked into a guest build.
 */
#define _GNU_SOURCE
#include <fcntl.h>
#include <stdlib.h>
#include <sys/syscall.h>
#include <unistd.h>

static const char hexd[] = "0123456789abcdef";

ssize_t msh_count_write(int fd, const void *buf, size_t n)
{
    static int logfd = -1;
    char line[600];
    size_t o = 0, i;
    const unsigned char *b = buf;

    if (fd == 1) {
        if (logfd == -1) {
            const char *p = getenv("MSH_WRITE_LOG");
            logfd = p ? open(p, O_WRONLY | O_APPEND | O_CREAT, 0600) : -2;
        }
        if (logfd >= 0) {
            unsigned v = (unsigned)n;
            char tmp[6];
            int t = 0;

            if (v == 0)
                tmp[t++] = '0';
            while (v) {
                tmp[t++] = (char)('0' + v % 10);
                v /= 10;
            }
            line[o++] = '1';
            line[o++] = ' ';
            while (t)
                line[o++] = tmp[--t];
            line[o++] = ' ';
            for (i = 0; i < n && o + 3 < sizeof line; ++i) {
                line[o++] = hexd[(b[i] >> 4) & 0x0F];
                line[o++] = hexd[b[i] & 0x0F];
            }
            line[o++] = '\n';
            (void)write(logfd, line, o);
        }
    }
    return syscall(SYS_write, fd, buf, n);
}
