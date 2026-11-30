/* nget -- fetch a URL through the network coprocessor (sdk/maux net.h):
 *   nget [-o FILE] [-v] URL
 * The body goes to stdout (text) or to FILE byte for byte. Exit 0, or 1
 * with a message giving the FujiNet status code. */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include "../../sdk/maux/include/net.h"

int main(int argc, char *argv[])
{
    static unsigned char buf[256];
    const char *out = 0;
    int c, fd = 1, n;
    unsigned long total = 0;
    char verbose = 0;
    while ((c = getopt(argc, argv, "o:v")) != -1)
        if (c == 'o')
            out = optarg;
        else if (c == 'v')
            verbose = 1;
        else {
            fprintf(stderr, "usage: nget [-o file] [-v] url\n");
            return 2;
        }
    if (optind != argc - 1) {
        fprintf(stderr, "usage: nget [-o file] [-v] url\n");
        return 2;
    }
    if (net_open(argv[optind]) < 0) {
        fprintf(stderr, "nget: %s: %s (FujiNet status %u)\n", argv[optind], strerror(errno), net_error());
        return 1;
    }
    if (out && (fd = open(out, O_WRONLY | O_CREAT | O_TRUNC)) < 0) {
        fprintf(stderr, "nget: %s: %s\n", out, strerror(errno));
        return 1;
    }
    while ((n = net_read(buf, sizeof buf)) > 0) {
        if (write(fd, buf, n) != n) {
            fprintf(stderr, "nget: write: %s\n", strerror(errno));
            return 1;
        }
        total += n;
    }
    if (n < 0) {
        fprintf(stderr, "nget: read: %s (FujiNet status %u)\n", strerror(errno), net_error());
        return 1;
    }
    net_close();
    if (fd > 2)
        close(fd);
    if (verbose)
        fprintf(stderr, "nget: %lu bytes, %lu frames\n", total, net_frames());
    return 0;
}
