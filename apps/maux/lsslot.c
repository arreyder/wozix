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
 * 0 kernel bytes: a userland probe of documented soft switches. */
#include <string.h>

#include <kstat.h>

#include "lsslot_core.h"
#include "tinyfmt.h"

#define FBB3 (*(volatile unsigned char *)0xFBB3)
#define FBC0 (*(volatile unsigned char *)0xFBC0)
#define C017 (*(volatile unsigned char *)0xC017)
#define CLRROM (*(volatile unsigned char *)0xCFFF)

/* One pure bus read: the value is returned, nothing is written back. The
 * A2-657 audit found `p[x] = p[x]` here, which the compiler faithfully
 * turned into LDA+STA pairs -- store cycles to slot ROM space. */
static unsigned char slot_rd(volatile unsigned char *p, unsigned off)
{
    return p[off];
}

int main(void)
{
    unsigned slot;

    tf_puts(1, "CPU      65C02 (required by this maux build)\n");
    tf_puts(1, "ROM      ");
    tf_puts(1, lss_rom(FBB3, FBC0));
    tf_puts(1, " ($FBB3=");
    tf_hex8u(1, FBB3);
    tf_puts(1, " $FBC0=");
    tf_hex8u(1, FBC0);
    tf_puts(1, ")\n");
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

    for (slot = 1; slot <= 7; ++slot) {
        volatile unsigned char *p = (volatile unsigned char *)(0xC000u + (slot << 8));
        unsigned char b05, b07, b0b, b0c;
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
            unsigned char b03 = slot_rd(p, 3);
            unsigned char b01 = slot_rd(p, 1);  /* only inside the matched pattern */
            type = lss_classify(b01, b03, b05, b07, b0b, b0c);
        }
        tf_puts(1, "slot ");
        tf_u32(1, slot);
        tf_puts(1, "   ");
        tf_puts(1, lss_name(type));
        tf_nl(1);
    }
    (void)CLRROM;                       /* any $CFFF access (even a read)
                                         * deselects a selected $C800 ROM */
    return 0;
}
