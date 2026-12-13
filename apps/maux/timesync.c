/* timesync -- RFC 868 time client (and SNTP query builder) for maux.
 *
 *   timesync [-s] [-p port] <host>   RFC 868 Time Protocol over TCP (default 37);
 *                                    -s sets the system clock to it (root)
 *   timesync --sntp-query <host>     print a 48-byte SNTP client request (hex)
 *
 * RFC 868 returns 4 big-endian bytes = seconds since 1900-01-01 UTC; it works
 * today because the maux gateway (a2netgw v3 over the SSC) is TCP-only, with
 * no UDP sendto. The matching RFC 5905 SNTP 48-byte builder/parser lives in
 * lanfmt.h (lan_sntp_build/lan_sntp_parse) and is exercised by the host test,
 * ready for the future Uthernet II UDP/123 path. Printing the time is enough
 * to set the maux clock from /etc/rc; maux has no RT clock syscall to call.
 */
#include <errno.h>
#include <maux.h>
#include <net.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lanfmt.h"

#define RFC868_1970_1900 2208988800UL

static void usage(void)
{
    fprintf(stderr, "usage: timesync [-s] [-p port] <host>\n"
                    "       timesync --sntp-query <host>\n");
}

int main(int argc, char *argv[])
{
    const char *host = 0;
    unsigned port = 37;
    int want_sntp = 0, set = 0, i;
    char spec[LAN_HOST_MAX + 16], out[40];
    unsigned char buf[48];

    for (i = 1; i < argc; ++i) {
        char *a = argv[i];
        if (strcmp(a, "--sntp-query") == 0)
            want_sntp = 1;
        else if (strcmp(a, "-s") == 0)
            set = 1;
        else if (strcmp(a, "-p") == 0 && i + 1 < argc) {
            long given = atol(argv[++i]);       /* int is 16 bits (A2-992) */
            if (given < 1 || given > 65535L) {
                usage();
                return 2;
            }
            port = (unsigned)given;
        }
        else if (a[0] == '-' && a[1] != '\0') {
            usage();
            return 2;
        } else if (!host)
            host = a;
        else {
            usage();
            return 2;
        }
    }
    if (!host) {
        usage();
        return 2;
    }

    if (want_sntp) {
        /* Build the RFC 5905 client request (no UDP transport yet: this is a
         * diagnostic so the packet builder has a call site on the guest). */
        int k;
        lan_sntp_build(buf, 0);            /* RFC 5905 allows a zero transmit ts */
        for (k = 0; k < 48; ++k)
            printf("%02X", buf[k]);
        printf("\n");
        return 0;
    }

    snprintf(spec, sizeof spec, "tcp://%s:%u", host, port);
    net_prefer_ksock(1);
    if (net_open(spec) < 0) {
        fprintf(stderr, "timesync: connect %s:%u failed (%u)\n", host, port, net_error());
        return 1;
    }
    {
        int got = 0;
        while (got < 4) {
            int r = net_read(buf + got, (unsigned)(4 - got));
            if (r < 0) {
                fprintf(stderr, "timesync: read failed (%u)\n", net_error());
                net_close();
                return 1;
            }
            if (r == 0)
                break;
            got += r;
        }
        net_close();
        if (got < 4) {
            fprintf(stderr, "timesync: short time reply (%d/4 bytes)\n", got);
            return 1;
        }
    }
    {
        unsigned long secs1900 = ((unsigned long)buf[0] << 24) |
                                 ((unsigned long)buf[1] << 16) |
                                 ((unsigned long)buf[2] << 8) |
                                 (unsigned long)buf[3];
        if (lan_format_unix(secs1900, 1, out, sizeof out) != 0) {
            fprintf(stderr, "timesync: time reply out of range\n");
            return 1;
        }
        printf("%s\n", out);
        if (set && maux_settime(secs1900 - RFC868_1970_1900) != 0) {
            fprintf(stderr, "timesync: cannot set the clock (%s)\n", strerror(errno));
            return 1;
        }
    }
    return 0;
}
