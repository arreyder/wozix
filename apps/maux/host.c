/* host -- resolve a hostname (A2-652, shared resolver A2-1374).
 *
 *   host <name>     print the address(es), one per line
 *
 * The shared Linux-style resolver: a dotted-quad literal, then /etc/hosts
 * (authoritative -- the gateway is never contacted for a name that is there),
 * then /etc/resolv.conf DNS over the chip, then the a2netgw gateway
 * (CmdResolve) when nothing answered first. A name that resolves to nothing
 * is an error: a clean message and exit 1. Bad usage (no name, extra
 * arguments, empty name, or a name over 191 bytes) exits 2.
 *
 * 0 kernel bytes: file reads plus existing transports.
 */
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "../../sdk/maux/include/resolve.h"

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
    /* BSS, not stack: the 6502 C stack is small and this is reply sized. */
    static char out[RC_OUT_BYTES];
    const char *name;
    int n;

    if (argc != 2 || !argv[1][0]) {
        usage();
        return 2;
    }
    name = argv[1];
    if (strlen(name) > 191) {
        fprintf(stderr, "host: %s: name too long\n", name);
        return 2;
    }

    /* A2-1397: install the CoGS RESOLVE ($0B) backend when the op-3 map
     * proves a card; without one this is a clean ENODEV and the resolve
     * order is unchanged (literal, hosts, chip DNS, gateway). */
    (void)maux_resolve_install_cogs();
    n = maux_resolve_list(name, out, sizeof out);
    if (n > 0) {
        print_addrs(out, n);
        return 0;
    }

    fprintf(stderr, "host: %s: not found\n", name);
    return 1;
}
