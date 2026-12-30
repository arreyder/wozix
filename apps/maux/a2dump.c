/* a2dump -- print netd's captured datagrams (A2-663).
 *
 *   a2dump [-c count] [-f file]
 *
 * Reads "RX/TX <hex>" lines from netd's tap file (default /var/run/netd.tap),
 * decodes each datagram and prints one 80-column line. -c stops after count
 * datagrams; -f reads a different tap file.
 */

#include "cli_help.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../../os/maux/netd/a2dump_core.h"
#include "../../os/maux/netd/netd_ipc.h"

#define A2DUMP_FILE_MAX 8192

int main(int argc, char **argv)
{
    if (cli_help(argc, argv, CLI_H_PLAIN)) {
        fputs("usage: a2dump [-c count] [-f file]\n", stderr);
        return 0;
    }
    const char *path = NETD_TAP_PATH;
    int count = -1, i;
    static char text[A2DUMP_FILE_MAX];
    static unsigned char pkt[1200];
    int fd, n, off = 0, printed = 0;

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-c") == 0 && i + 1 < argc) {
            count = atoi(argv[++i]);
            if (count < 0)
                count = 0;
        } else if (strcmp(argv[i], "-f") == 0 && i + 1 < argc) {
            path = argv[++i];
        } else {
            fputs("usage: a2dump [-c count] [-f file]\n", stderr);
            return 2;
        }
    }

    fd = open(path, O_RDONLY);
    if (fd < 0) {
        fprintf(stderr, "a2dump: cannot read %s: %s\n", path, strerror(errno));
        return 1;
    }
    close(fd);
    /* A2-698: read the newest records, not the first bufferful: the tap is
     * bounded but far larger than this buffer, and a2dump's job is to show
     * what just happened. */
    n = netd_tap_read_recent(path, text, sizeof text);
    if (n < 0)
        n = 0;
    text[n] = '\0';

    for (;;) {
        char line[96];
        int tx = 0, plen = (int)sizeof pkt, rc;
        if (count >= 0 && printed >= count)
            break;
        rc = netd_tap_next(text, n, &off, &tx, pkt, &plen);
        if (rc == 0)
            break;
        if (rc < 0)
            continue;
        if (a2dump_format(pkt, plen, line, sizeof line) <= 0)
            continue;
        printf("%s %s\n", tx ? "TX" : "RX", line);
        printed++;
    }
    return 0;
}
