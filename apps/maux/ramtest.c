/* ramtest -- userland RAM pattern test (A2-653).
 *
 *   ramtest            one pass
 *   ramtest -p <n>     n passes (1..1000)
 *
 * Tests one malloc'd buffer: march 0xAA, march 0x55, the 0xAA/0x55
 * checkerboard, and address uniqueness. It never probes bare addresses, so it
 * can only touch memory the kernel handed to this process -- no chance of
 * corrupting another task's pages or the kernel itself. A fault prints the
 * exact offset with the expected and actual byte and exits 1; success reports
 * KiB tested, passes done, and the 60 Hz tick delta.
 */

#include "cli_help.h"
#include <kstat.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ramtest_core.h"

#define RT_BYTES (16UL * 1024UL)   /* one 16 KiB buffer of userland pages */
#define RT_MAX_PASSES 1000UL

static unsigned long ticks(void)
{
    struct maux_tickinfo t;
    return maux_tick(&t) == 0 ? t.ticks : 0;
}

static void usage(void)
{
    fputs("usage: ramtest [-p <passes 1..1000>]\n", stderr);
}

int main(int argc, char **argv)
{
    if (cli_help(argc, argv, CLI_H_PLAIN)) {
        usage();
        return 0;
    }
    unsigned char *buf;
    char line[80];
    unsigned long passes = 1, p, t0, t1;
    int i;

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-p") == 0 && i + 1 < argc) {
            unsigned long v = 0;
            const char *q = argv[++i];
            if (!*q) {
                usage();
                return 2;
            }
            for (; *q; q++) {
                if (*q < '0' || *q > '9') {
                    usage();
                    return 2;
                }
                v = v * 10UL + (unsigned long)(*q - '0');
                if (v > RT_MAX_PASSES) {
                    usage();
                    return 2;
                }
            }
            if (v < 1) {
                usage();
                return 2;
            }
            passes = v;
        } else {
            usage();
            return 2;
        }
    }

    buf = (unsigned char *)malloc((size_t)RT_BYTES);
    if (!buf) {
        fputs("ramtest: cannot allocate the test buffer\n", stderr);
        return 1;
    }

    t0 = ticks();
    for (p = 0; p < passes; p++) {
        struct rt_fail r;
        rt_walk(buf, RT_BYTES, 0xAA, &r);
        if (!r.ok) {
            rt_fmt("march AA", &r, line, sizeof line);
            printf("RAMTEST FAIL %s\n", line);
            free(buf);
            return 1;
        }
        rt_walk(buf, RT_BYTES, 0x55, &r);
        if (!r.ok) {
            rt_fmt("march 55", &r, line, sizeof line);
            printf("RAMTEST FAIL %s\n", line);
            free(buf);
            return 1;
        }
        rt_checkerboard(buf, RT_BYTES, &r);
        if (!r.ok) {
            rt_fmt("checkerboard", &r, line, sizeof line);
            printf("RAMTEST FAIL %s\n", line);
            free(buf);
            return 1;
        }
        rt_addr_unique(buf, RT_BYTES, &r);
        if (!r.ok) {
            rt_fmt("address", &r, line, sizeof line);
            printf("RAMTEST FAIL %s\n", line);
            free(buf);
            return 1;
        }
    }
    t1 = ticks();
    printf("RAMTEST OK %lu KiB, %lu pass%s, %lu ticks\n",
           RT_BYTES / 1024UL, passes, passes == 1 ? "" : "es", t1 - t0);
    free(buf);
    return 0;
}
