/* sscstat -- decode a Super Serial Card's 6551 ACIA (A2-653, A2-654).
 *
 *   sscstat [-s <1..7>] [--raw-status --force]     default slot 2, base $C0A8
 *
 * Non-destructive by default. The 6551 is not passive: reading the receive
 * register ($C0A8+0) consumes a byte and clears RDRF, and reading status
 * (+1) clears the IRQ flag. Slot 2 normally carries the maux gateway link,
 * whose receiver is IRQ-driven, so a diagnostic that pokes those offsets can
 * drop a byte or make the ISR miss an edge on the link it is inspecting.
 *
 * Therefore the default path reads ONLY the two side-effect-free registers
 * (command $+2 and control $+3) and takes the IRQ/overrun/drop counters from
 * net_serial_stats(). It never reads the receive register in any mode.
 * --raw-status adds the status register and prints a warning; because the
 * gateway's slot is chosen by the kernel and is not visible to userland,
 * sscstat cannot tell whether the slot in hand is the live link, so a status
 * read also requires --force.
 *
 * The register base is the same arithmetic net.c uses for the card's ACIA
 * window; this is a userland read of I/O space, so it costs 0 kernel bytes.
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
    fputs("usage: sscstat [-s <slot 1..7>] [--raw-status --force]\n"
          "  default: read only the command/control registers and the gateway\n"
          "           serial counters (safe on a live link)\n"
          "  --raw-status: also read the status register (clears its IRQ flag)\n"
          "  --force:      confirm --raw-status (required: the gateway's ACIA\n"
          "                slot is kernel-chosen and not visible to userland)\n", stderr);
}

/* The real accessor: one volatile I/O byte per offset, never offset 0. */
static unsigned char slot_rd(void *ctx, int off)
{
    return ((volatile unsigned char *)ctx)[off];
}

/* Adapter for the SDK call, which takes no context pointer. */
static int stats_rd(void *ctx, unsigned *irqs, unsigned *overruns, unsigned *drops)
{
    (void)ctx;
    return net_serial_stats(irqs, overruns, drops);
}

static unsigned long parse_dec(const char *p)
{
    unsigned long v = 0;
    for (; *p >= '0' && *p <= '9'; p++)
        v = v * 10UL + (unsigned long)(*p - '0');
    return v;
}

int main(int argc, char **argv)
{
    volatile unsigned char *base;
    struct ssc_probe p;
    char line[80];
    int slot = SSC_DEFAULT_SLOT, want_status = 0, force = 0, i;

    for (i = 1; i < argc; ) {
        int used = ssc_parse_arg(argv[i], i + 1 < argc ? argv[i + 1] : NULL,
                                 &slot, &want_status, &force);
        if (used <= 0) {
            usage();
            return 2;
        }
        i += used;
    }
    if (!ssc_status_allowed(want_status, force)) {
        fputs("sscstat: --raw-status can clear the IRQ flag on a live serial link,\n"
              "         and the gateway's ACIA slot is not visible to userland;\n"
              "         add --force to confirm.\n", stderr);
        return 2;
    }

    base = (volatile unsigned char *)(SSC_SLOT_REG_BASE + slot * SSC_SLOT_REG_STRIDE);
    ssc_probe_run(slot_rd, (void *)base, want_status, stats_rd, NULL, &p);

    printf("SSCSTAT slot %d base $C0%02X\n", slot, (unsigned)(0x88 + slot * SSC_SLOT_REG_STRIDE));
    ssc_fmt_control(p.control, line, sizeof line);
    printf("  control $%02X: %s\n", p.control, line);
    ssc_fmt_command(p.command, line, sizeof line);
    printf("  command $%02X: %s\n", p.command, line);
    if (p.have_status) {
        ssc_fmt_status(p.status, line, sizeof line);
        printf("  status  $%02X: %s\n", p.status, line);
        printf("  raw     status $%02X cmd $%02X ctrl $%02X\n", p.status, p.command, p.control);
    } else {
        printf("  raw     cmd $%02X ctrl $%02X (status not read: --raw-status)\n",
               p.command, p.control);
    }
    if (p.have_stats)
        printf("  serial  irqs=%u overruns=%u drops=%u\n", p.irqs, p.overruns, p.drops);
    else
        printf("  serial  unavailable (net error %u)\n", (unsigned)net_error());

    if (p.have_status)
        fputs("sscstat: read the status register; its IRQ flag is now cleared\n", stderr);
    return 0;
}
