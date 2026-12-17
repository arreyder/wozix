/* hostname -- print or set /etc/hostname (A2-648).
 *
 *   hostname            print /etc/hostname (first token), or "apple2e" when
 *                       the file is missing or empty
 *   hostname <name>     validate the name and write /etc/hostname
 *
 * 0 kernel bytes: it is an ordinary maux file write. */

#include "cli_help.h"
#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <unistd.h>

#include "hostname_core.h"
#include "tinyfmt.h"

static void usage(void)
{
    tf_puts(2, "usage: hostname [name]\n");
}

int main(int argc, char *argv[])
{
    if (cli_help(argc, argv, CLI_H_PLAIN)) {
        usage();
        return 0;
    }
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
            tf_puts(2, "hostname: invalid name (RFC 1123 label, 1..63 bytes of [A-Za-z0-9-],\n"
                       "           not starting or ending with '-')\n");
            return 1;
        }
        len = (unsigned)strlen(n);
        memcpy(buf, n, len);
        buf[len] = '\n';
        fd = open(HN_PATH, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (fd < 0) {
            tf_puts(2, "hostname: cannot write ");
            tf_puts(2, HN_PATH);
            tf_puts(2, ": ");
            tf_puts(2, strerror(errno));
            tf_nl(2);
            return 1;
        }
        if (write(fd, buf, (int)(len + 1u)) != (int)(len + 1u)) {
            tf_puts(2, "hostname: write ");
            tf_puts(2, HN_PATH);
            tf_puts(2, " failed: ");
            tf_puts(2, strerror(errno));
            tf_nl(2);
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
                tf_puts(1, out);
                tf_nl(1);
                return 0;
            }
        }
    }
    tf_puts(1, HN_FALLBACK);
    tf_nl(1);
    return 0;
}
