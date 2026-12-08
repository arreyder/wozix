/* nc -- netcat-lite over the maux host gateway (A2-648).
 *
 *   nc <host> <port>        open a TCP connection on the gateway and pump
 *   nc -z <host> <port>     reachability check (open, then close)
 *   nc -u <host> <port>     send one stdin datagram (<192 B) via net_send_udp
 *
 * Everything goes through the gateway's documented net.h surface, so it is a
 * userland client like httpget/telnet: no kernel bytes, and the UDP path is a
 * separate object (net_udp.o) that non-callers do not link. */
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <net.h>

#include "nc_core.h"

static void usage(void)
{
    fputs("usage: nc [-u] [-z] <host> <port>\n", stderr);
}

int main(int argc, char *argv[])
{
    int udp = 0, z = 0, i = 1;
    const char *host, *portstr;
    unsigned port;
    char spec[300];

    for (; i < argc; ++i) {
        if (strcmp(argv[i], "-u") == 0)
            udp = 1;
        else if (strcmp(argv[i], "-z") == 0)
            z = 1;
        else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            usage();
            return 0;
        } else if (argv[i][0] == '-') {
            fprintf(stderr, "nc: unknown option %s\n", argv[i]);
            usage();
            return 2;
        } else
            break;
    }
    if (argc - i != 2) {
        usage();
        return 2;
    }
    host = argv[i];
    portstr = argv[i + 1];
    if (!nc_host_ok(host) || !nc_port(portstr, &port)) {
        fputs("nc: bad host or port\n", stderr);
        return 2;
    }
    if (nc_spec(spec, sizeof spec, host, port, udp) != 0) {
        fputs("nc: address too long\n", stderr);
        return 2;
    }

    if (udp) {
        /* net_send_udp wants bare "host:port"; skip the "udp://" scheme. */
        char buf[192];
        int n = (int)read(0, buf, sizeof buf);
        if (net_send_udp(spec + 6, buf, n > 0 ? (unsigned)n : 0u) < 0) {
            perror("nc");
            return 1;
        }
        return 0;
    }

    if (net_open(spec) < 0) {
        perror("nc");
        return 1;
    }
    if (z) {                            /* reachability: connected, done */
        net_close();
        return 0;
    }

    for (;;) {
        char buf[128];
        int n = (int)read(0, buf, sizeof buf);

        if (n > 0) {
            if (net_write(buf, (unsigned)n) < 0) {
                perror("nc");
                break;
            }
        } else {
            net_shutdown_write();
        }
        {
            int r = net_read(buf, sizeof buf);
            if (r > 0) {
                if (write(1, buf, (unsigned)r) < 0)
                    break;
            } else if (r == 0) {
                break;                  /* EOF */
            } else {
                perror("nc");
                break;
            }
        }
        if (n <= 0)
            break;                      /* stdin closed: half-close, then drain */
    }
    net_close();
    return 0;
}
