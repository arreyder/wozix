/* sscstat -- decode a Super Serial Card's 6551 ACIA (A2-653).
 *
 *   sscstat            slot 2 (the usual SSC slot; base $C0A8)
 *   sscstat -s <1..7>  another slot: base $C088 + slot*16
 *
 * Prints the control/command/status registers decoded, the raw bytes, and the
 * gateway serial counters from net_serial_stats(). The register base is the
 * same arithmetic net.c uses for the card's ACIA window; this is a userland
 * read of I/O space, so it costs 0 kernel bytes.
 *
 * The counters are the kernel's serial IRQ/overrun/drop totals accumulated by
 * the gateway link, not the card's own (the 6551 status register carries only
 * the live overrun/framing/parity bits, which are printed above). When the
 * gateway is not reachable the counter line says so instead of guessing.
 */
#include <stdio.h>
#include <string.h>

#include <net.h>

#include "sscstat_core.h"

#define SSC_DEFAULT_SLOT 2
#define SSC_SLOT_REG_BASE 0xC088
#define SSC_SLOT_REG_STRIDE 16

static void usage(void)
{
    fputs("usage: sscstat [-s <slot 1..7>]\n", stderr);
}

int main(int argc, char **argv)
{
    volatile unsigned char *r;
    unsigned char data, status, cmd, ctrl;
    char line[80];
    unsigned irqs = 0, overruns = 0, drops = 0;
    int slot = SSC_DEFAULT_SLOT, i, have_stats;

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-s") == 0 && i + 1 < argc) {
            unsigned long v;
            const char *p = argv[++i];
            v = 0;
            while (*p >= '0' && *p <= '9')
                v = v * 10UL + (unsigned long)(*p++ - '0');
            if (*p || v < 1 || v > 7) {
                usage();
                return 2;
            }
            slot = (int)v;
        } else {
            usage();
            return 2;
        }
    }

    r = (volatile unsigned char *)(SSC_SLOT_REG_BASE + slot * SSC_SLOT_REG_STRIDE);
    data = r[0];
    status = r[1];
    cmd = r[2];
    ctrl = r[3];

    printf("SSCSTAT slot %d base $C0%02X\n", slot, (unsigned)(0x88 + slot * SSC_SLOT_REG_STRIDE));
    ssc_fmt_control(ctrl, line, sizeof line);
    printf("  control $%02X: %s\n", ctrl, line);
    ssc_fmt_command(cmd, line, sizeof line);
    printf("  command $%02X: %s\n", cmd, line);
    ssc_fmt_status(status, line, sizeof line);
    printf("  status  $%02X: %s\n", status, line);
    printf("  raw     rxd $%02X status $%02X cmd $%02X ctrl $%02X\n", data, status, cmd, ctrl);

    have_stats = net_serial_stats(&irqs, &overruns, &drops) == 0;
    if (have_stats)
        printf("  serial  irqs=%u overruns=%u drops=%u\n", irqs, overruns, drops);
    else
        printf("  serial  unavailable (net error %u)\n", (unsigned)net_error());
    return 0;
}
