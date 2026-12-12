/* lsslot -- what is in each Apple II slot (A2-648).
 *
 * Reads $C100-$C7FF the way the lab's hwprobe.s does: the side-effect-free
 * offsets ($Cn05/$Cn07/$Cn0B/$Cn0C) first, $Cn03/$Cn01 only when the
 * Disk II/SmartPort pattern already matched, $C3xx skipped when the internal
 * 80-column ROM is mapped there ($C017 bit 7 clear), and BIT $CFFF
 * (CLRROM) after the scan so a $C800 expansion ROM is not left selected.
 * CPU type is the build's requirement (maux is 65C02-only); the ROM byte pair
 * and the RamWorks bank count come from $FBB3/$FBC0 and SYS_KSTAT.
 *
 *   lsslot [-v]
 *
 * -v (A2-894) adds read-only detail after each line: the motherboard ROM
 * CRC-16 ($D000-$FFFF) and $FBBF, each populated slot's $Cn00-$CnFF ROM
 * CRC-16, the live $C011-$C01F softswitch page, and a SmartPort signature
 * summary. The default output is unchanged, byte for byte.
 *
 * 0 kernel bytes: a userland probe of documented soft switches. */
#include <string.h>

#include <kstat.h>

#include "lsslot_core.h"
#include "tinyfmt.h"

extern void lss_read_page(unsigned char page);
extern unsigned char lss_page[256];

/* CRC work runs with the normal interrupt state and LC mapping. */
__attribute__((noinline, used))
unsigned lss_rom_crc(void)
{
    unsigned page, crc = 0xFFFF;
    for (page = 0xD0; page <= 0xFF; ++page) {
        lss_read_page((unsigned char)page);
        crc = lss_crc_update(crc, lss_page, 256);
    }
    return crc;
}

#define C017 (*(volatile unsigned char *)0xC017)
#define CLRROM (*(volatile unsigned char *)0xCFFF)

/* One pure bus read: the value is returned, nothing is written back. The
 * A2-657 audit found `p[x] = p[x]` here, which the compiler faithfully
 * turned into LDA+STA pairs -- store cycles to slot ROM space. */
static unsigned char slot_rd(volatile unsigned char *p, unsigned off)
{
    return p[off];
}

static void hex16(int fd, unsigned v)
{
    tf_hex8u(fd, (v >> 8) & 0xFFu);
    tf_hex8u(fd, v & 0xFFu);
}

/* A2-894: the live $C011-$C01F page, named. Two lines keep it readable on a
 * 40-column console as well as an 80-column one. */
static void sw_summary(const unsigned char *sw)
{
    int i, half = LSS_NSWITCH / 2;

    tf_puts(1, "sw raw   C011-1F");
    for (i = 0; i < 15; i++) {
        tf_putc(1, ' ');
        tf_hex8u(1, sw[i]);
    }
    tf_nl(1);
    for (i = 0; i < LSS_NSWITCH; i++) {
        if (i == 0)
            tf_puts(1, "switches ");
        else if (i == half)
            tf_puts(1, "switches ");
        else
            tf_putc(1, ' ');
        tf_puts(1, lss_switches[i].name);
        tf_putc(1, '=');
        tf_u32(1, (unsigned long)lss_switch_on(sw, i));
        if (i == LSS_NSWITCH - 1 || i == half - 1)
            tf_nl(1);
    }
}

int main(int argc, char **argv)
{
    unsigned slot;
    unsigned char id, revision, model;
    int verbose = 0, i;

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-v") == 0) {
            verbose = 1;
        } else {
            tf_puts(2, "usage: lsslot [-v]\n");
            return 2;
        }
    }

    lss_read_page(0xFB);
    id = lss_page[0xB3];
    revision = lss_page[0xC0];
    model = lss_page[0xBF];
    tf_puts(1, "CPU      65C02 (required by this maux build)\n");
    tf_puts(1, "ROM      ");
    tf_puts(1, lss_rom(id, revision));
    tf_puts(1, " ($FBB3=");
    tf_hex8u(1, id);
    tf_puts(1, " $FBC0=");
    tf_hex8u(1, revision);
    tf_puts(1, ")\n");
    if (verbose) {
        tf_puts(1, "rom crc  D000-FFFF ");
        hex16(1, lss_rom_crc());
        tf_puts(1, " (CRC-16/CCITT-FALSE)\n");
        tf_puts(1, "rom id   FBB3=");
        tf_hex8u(1, id);
        tf_puts(1, " FBC0=");
        tf_hex8u(1, revision);
        tf_puts(1, " FBBF=");
        tf_hex8u(1, model);
        tf_nl(1);
    }
    {
        struct maux_kstat_sys ks;
        if (maux_kstat_sys(&ks) == 0) {
            tf_puts(1, "banks    ");
            tf_u32(1, (unsigned)ks.banks_total);
            tf_puts(1, " total, ");
            tf_u32(1, (unsigned)ks.banks_free);
            tf_puts(1, " free, ");
            tf_u32(1, (unsigned)ks.banks_lazy);
            tf_puts(1, " lazy (SYS_KSTAT)\n");
        } else {
            tf_puts(1, "banks    unknown (SYS_KSTAT unavailable)\n");
        }
    }
    if (verbose) {
        unsigned char sw[15];
        volatile unsigned char *page = (volatile unsigned char *)0xC000u;
        for (i = 0; i < 15; i++)
            sw[i] = page[0x11 + i];     /* pure reads, $C011-$C01F */
        sw_summary(sw);
    }

    for (slot = 1; slot <= 7; ++slot) {
        volatile unsigned char *p = (volatile unsigned char *)(0xC000u + (slot << 8));
        unsigned char b01 = 0, b03 = 0, b05, b07, b0b, b0c;
        unsigned type;

        if (slot == 3 && (C017 & 0x80) == 0) {
            tf_puts(1, "slot ");
            tf_u32(1, slot);
            tf_puts(1, "   internal 80-column ROM (not scanned)\n");
            continue;
        }
        b05 = slot_rd(p, 5);            /* pure reads: no store cycles */
        b07 = slot_rd(p, 7);
        b0b = slot_rd(p, 0x0B);
        b0c = slot_rd(p, 0x0C);
        type = lss_classify(0, 0, b05, b07, b0b, b0c);
        if (type == LSS_NONE && b05 == 0x03 && (b07 == 0x00 || b07 == 0x3C)) {
            b03 = slot_rd(p, 3);
            b01 = slot_rd(p, 1);        /* only inside the matched pattern */
            type = lss_classify(b01, b03, b05, b07, b0b, b0c);
        }
        tf_puts(1, "slot ");
        tf_u32(1, slot);
        tf_puts(1, "   ");
        tf_puts(1, lss_name(type));
        tf_nl(1);
        if (verbose && type != LSS_NONE) {
            /* The slot's own $Cn00-$CnFF page. These are reads of the card's
             * ROM (or, for a Disk II, its registers); $CFFF at the end of the
             * scan deselects whatever this mapped. */
            tf_puts(1, "rom      C");
            tf_hex8u(1, slot);
            tf_puts(1, "00-C");
            tf_hex8u(1, slot);
            tf_puts(1, "FF crc ");
            hex16(1, lss_crc16(p, 256));
            tf_nl(1);
        }
        if (verbose && type == LSS_SMARTPORT) {
            /* A device count means a ProDOS MLI STATUS call, which can
             * disturb the card mid-transfer; the signature is free. */
            tf_puts(1, "smartport slot ");
            tf_u32(1, slot);
            tf_puts(1, "  signature ");
            tf_hex8u(1, b05); tf_putc(1, ' ');
            tf_hex8u(1, b07); tf_putc(1, ' ');
            tf_hex8u(1, b0b); tf_putc(1, ' ');
            tf_hex8u(1, b0c);
            tf_puts(1, " (no MLI probe: active I/O left alone)\n");
        }
    }
    (void)CLRROM;                       /* any $CFFF access (even a read)
                                         * deselects a selected $C800 ROM */
    return 0;
}
