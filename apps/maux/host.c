/* host -- resolve a hostname (A2-652).
 *
 *   host <name>     print the address(es), one per line
 *
 * /etc/hosts is authoritative, as on a real host: when the name is there the
 * gateway is never contacted. Otherwise net_resolve asks the gateway
 * (CmdResolve). A name that resolves to nothing is an error: a clean message
 * and exit 1. Bad usage (no name, extra arguments, empty name, or a name
 * over 191 bytes) exits 2.
 *
 * 0 kernel bytes: one file read plus one existing gateway exchange. */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <net.h>

#include "host_core.h"

static void usage(void)
{
    fputs("usage: host <name>\n", stderr);
}

/* print the canonical NUL-separated list, one address per line */
static void print_addrs(const char *list, int n)
{
    unsigned int off = 0;
    int i;

    for (i = 0; i < n; i++) {
        puts(list + off);
        off += (unsigned int)strlen(list + off) + 1u;
    }
}

int main(int argc, char *argv[])
{
    /* BSS, not stack: the 6502 C stack is small and these are file/reply sized. */
    static char raw[HC_HOSTS_MAX];
    static char out[HC_OUT_BYTES];
    const char *name;
    int fd, n;

    if (argc != 2 || !argv[1][0]) {
        usage();
        return 2;
    }
    name = argv[1];
    if (strlen(name) > 191) {
        fprintf(stderr, "host: %s: name too long\n", name);
        return 2;
    }

    fd = open(HC_HOSTS_PATH, O_RDONLY);
    if (fd >= 0) {
        int r = (int)read(fd, raw, sizeof raw);
        close(fd);
        if (r > 0) {
            n = hc_hosts_lookup(raw, (unsigned int)r, name, out, sizeof out);
            if (n > 0) {
                print_addrs(out, n);
                return 0;
            }
        }
    }

    n = net_resolve(name, out, sizeof out);
    if (n > 0) {
        print_addrs(out, n);
        return 0;
    }

    fprintf(stderr, "host: %s: not found\n", name);
    return 1;
}
