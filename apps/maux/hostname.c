/* hostname -- print or set /etc/hostname (A2-648).
 *
 *   hostname            print /etc/hostname (first token), or "apple2e" when
 *                       the file is missing or empty
 *   hostname <name>     validate the name and write /etc/hostname
 *
 * 0 kernel bytes: it is an ordinary maux file write. */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "hostname_core.h"

static void usage(void)
{
    fputs("usage: hostname [name]\n", stderr);
}

int main(int argc, char *argv[])
{
    if (argc > 2) {
        usage();
        return 2;
    }

    if (argc == 2) {
        const char *n = argv[1];
        char buf[HN_MAX + 2];
        unsigned len;
        int fd;

        if (!hn_valid(n)) {
            fputs("hostname: invalid name (RFC 1123 label, 1..63 bytes of [A-Za-z0-9-],\n"
                  "           not starting or ending with '-')\n", stderr);
            return 1;
        }
        len = (unsigned)strlen(n);
        memcpy(buf, n, len);
        buf[len] = '\n';
        fd = open(HN_PATH, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (fd < 0) {
            fprintf(stderr, "hostname: cannot write %s: %s\n", HN_PATH, strerror(errno));
            return 1;
        }
        if (write(fd, buf, (int)(len + 1u)) != (int)(len + 1u)) {
            fprintf(stderr, "hostname: write %s failed: %s\n", HN_PATH, strerror(errno));
            close(fd);
            return 1;
        }
        close(fd);
        return 0;
    }

    {
        char raw[256], out[HN_MAX + 1];
        int fd = open(HN_PATH, O_RDONLY);

        if (fd >= 0) {
            int n = (int)read(fd, raw, sizeof raw);
            close(fd);
            if (n > 0 && hn_trim(raw, (unsigned)n, out, sizeof out) > 0) {
                puts(out);
                return 0;
            }
        }
    }
    puts(HN_FALLBACK);
    return 0;
}
