/* rand -- random bytes for scripts and PRNG seeding (A2-1413).
 *
 *   rand [-n count] [-x]   count bytes (default 16): raw, or hex with -x
 *   rand -s                a 32-bit seed in decimal (maux_random_seed)
 *
 * The bytes come from the CoGS RANDOM ($31) hardware TRNG over the owned
 * async service when SYS_KSTAT op 3 proves a card (A2-1397); with no card,
 * or when the FIFO lease is busy or the card errors, the SDK's splitmix32
 * mixer fills the request, so the command always succeeds.
 *
 * /dev/urandom is not available: the kernel's virtual /dev/ table is flat
 * kernel bytes (held at zero by the Phase C budget), so this tool is the
 * userland equivalent -- `rand -s` is the entropy seed for /etc/rc.
 */

#include "cli_help.h"
#include <string.h>
#include <unistd.h>

#include <maux.h>

static const char hexd[] = "0123456789abcdef";

static int usage(void)
{
    static const char u[] = "usage: rand [-n count] [-x] | rand -s\n";
    (void)!write(2, u, sizeof u - 1);
    return 2;
}

int main(int argc, char **argv)
{
    if (cli_help(argc, argv, CLI_H_PLAIN)) {
        usage();
        return 0;
    }
    static unsigned char buf[256];
    static char line[2 * sizeof buf + 1];
    unsigned long count = 16;
    int hex = 0, seed = 0, i;

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-x") == 0)
            hex = 1;
        else if (strcmp(argv[i], "-s") == 0)
            seed = 1;
        else if (strcmp(argv[i], "-n") == 0 && i + 1 < argc) {
            const char *p = argv[++i];
            if (!*p)
                return usage();
            count = 0;
            for (; *p; p++) {
                if (*p < '0' || *p > '9')
                    return usage();
                count = count * 10 + (unsigned)(*p - '0');
                if (count > 65536)
                    return usage();
            }
        } else
            return usage();
    }
    if (seed) {
        char num[12];
        unsigned long s = maux_random_seed();
        int n = 0, k = 0;
        if (s == 0)
            num[n++] = '0';
        else {
            char tmp[12];
            while (s) {
                tmp[k++] = (char)('0' + s % 10);
                s /= 10;
            }
            while (k)
                num[n++] = tmp[--k];
        }
        num[n++] = '\n';
        return write(1, num, (unsigned)n) == n ? 0 : 1;
    }
    if (count == 0)
        return usage();
    while (count) {
        unsigned n = count > sizeof buf ? sizeof buf : (unsigned)count;
        unsigned k;

        if (maux_random_bytes(buf, n) != 0)
            return 1;
        if (hex) {
            for (k = 0; k < n; k++) {
                line[2 * k] = hexd[buf[k] >> 4];
                line[2 * k + 1] = hexd[buf[k] & 15];
            }
            line[2 * n] = '\n';
            if (write(1, line, 2 * n + 1) != (long)(2 * n + 1))
                return 1;
        } else if (write(1, buf, n) != (long)n)
            return 1;
        count -= n;
    }
    return 0;
}
