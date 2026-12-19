/* A2-1268 ROCK-37 (lsslot_via_probe) harness: drives the pinned A2-1250
 * lsslot_core.h -- lss_via() (the 6522 T1L-L safe probe) and lss_wants_via()
 * (the gating rule) -- over a script of cases.
 *
 * The production header is copied verbatim into the build directory
 * (mutations patch only that copy). Its access macros are overridden here
 * with the test model (via_model.h), which echoes, floats, sticks and logs
 * every access; the header's own default macros are behind #ifndef, so
 * defining LSS_IO_RD / LSS_IO_WR before the include is the supported hook
 * (apps/maux/lsslot_host_test.c does the same).
 *
 * Input, one line per case:
 *   V <model> <latch> <ier> <t1>   (0 full VIA, 1 no IER bit 7, 2 stuck $A5,
 *                                   3 floating zeros; latch = the initial
 *                                   $06 register, ier = the $0E bits,
 *                                   t1 = the T1C-L counter)
 *   G <type> <w5100> <internal> <spare>   (lss_wants_via)
 * Output per case:
 *   V <ok> <rd_mask> <wr_mask> <first6> <last6> <nwr6> <t1r> <t1w> <t1ch>
 *     <nrd6> <nrd14>
 *   G <wants>
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "via_model.h"

static unsigned char lvp_rd_hook(volatile unsigned char *io, unsigned off)
{
    (void)io;
    return lvp_rd(off);
}

static void lvp_wr_hook(volatile unsigned char *io, unsigned off, unsigned char v)
{
    (void)io;
    lvp_wr(off, v);
}

#define LSS_IO_RD(io, r)    lvp_rd_hook((io), (r))
#define LSS_IO_WR(io, r, v) lvp_wr_hook((io), (r), (unsigned char)(v))
#include "lsslot_core.h"

#ifndef LVP_BUILD_TAG
#define LVP_BUILD_TAG "?"
#endif

static void via_case(unsigned a, unsigned b, unsigned c, unsigned d)
{
    unsigned char page[16];
    int ok;

    memset(page, 0, sizeof page);
    lvp_reset(a & 3u, (unsigned char)b, (unsigned char)c, (unsigned char)d);
    ok = lss_via(page);
    printf("V %d %u %u %u %u %u %u %u %u %u %u\n", ok,
           lvp_bus.rd_mask, lvp_bus.wr_mask, (unsigned)lvp_bus.first6,
           (unsigned)lvp_bus.last6, lvp_bus.nwr6, lvp_bus.t1r, lvp_bus.t1w,
           lvp_bus.t1ch, lvp_bus.nrd6, lvp_bus.nrd14);
}

static void gate_case(unsigned type, unsigned w5100, unsigned internal, unsigned d)
{
    (void)d;
    printf("G %d\n", lss_wants_via(type, (int)w5100, (int)internal));
}

int main(int argc, char **argv)
{
    char line[256];

    if (argc < 0 || !argv)
        return 2;
    printf("Z %s\n", LVP_BUILD_TAG);
    while (fgets(line, (int)sizeof line, stdin)) {
        unsigned a, b, c, d;
        if (line[0] == 'V') {
            printf("X 0\n");
            if (sscanf(line, "V %u %u %u %u", &a, &b, &c, &d) != 4) {
                printf("E bad-via\n");
                continue;
            }
            via_case(a, b, c, d);
        } else if (line[0] == 'G') {
            printf("X 1\n");
            if (sscanf(line, "G %u %u %u %u", &a, &b, &c, &d) != 4) {
                printf("E bad-gate\n");
                continue;
            }
            gate_case(a, b, c, d);
        }
        fflush(stdout);
    }
    return 0;
}
