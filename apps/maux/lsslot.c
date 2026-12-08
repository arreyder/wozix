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
#include <stdio.h>
#include <string.h>

#include <kstat.h>

#include "lsslot_core.h"

#define FBB3 (*(volatile unsigned char *)0xFBB3)
#define FBC0 (*(volatile unsigned char *)0xFBC0)
#define C017 (*(volatile unsigned char *)0xC017)
#define CLRROM (*(volatile unsigned char *)0xCFFF)

int main(void)
{
    unsigned slot;

    printf("CPU      65C02 (required by this maux build)\n");
    printf("ROM      %s ($FBB3=%02X $FBC0=%02X)\n", lss_rom(FBB3, FBC0), FBB3, FBC0);
    {
        struct maux_kstat_sys ks;
        if (maux_kstat_sys(&ks) == 0)
            printf("banks    %u total, %u free, %u lazy (SYS_KSTAT)\n",
                   (unsigned)ks.banks_total, (unsigned)ks.banks_free, (unsigned)ks.banks_lazy);
        else
            puts("banks    unknown (SYS_KSTAT unavailable)");
    }

    for (slot = 1; slot <= 7; ++slot) {
        volatile unsigned char *p = (volatile unsigned char *)(0xC000u + (slot << 8));
        unsigned type;

        if (slot == 3 && (C017 & 0x80) == 0) {
            printf("slot %u   internal 80-column ROM (not scanned)\n", slot);
            continue;
        }
        p[5] = p[5];                    /* side-effect-free reads first */
        p[7] = p[7];
        p[0x0B] = p[0x0B];
        p[0x0C] = p[0x0C];
        type = lss_classify(0, 0, p[5], p[7], p[0x0B], p[0x0C]);
        if (type == LSS_NONE && p[5] == 0x03 && (p[7] == 0x00 || p[7] == 0x3C)) {
            unsigned char b03, b01;
            p[3] = p[3];
            b03 = p[3];
            b01 = p[1];                 /* only inside the matched pattern */
            type = lss_classify(b01, b03, p[5], p[7], p[0x0B], p[0x0C]);
        }
        printf("slot %u   %s\n", slot, lss_name(type));
    }
    CLRROM = CLRROM;                    /* BIT $CFFF: deselect any $C800 ROM */
    return 0;
}
