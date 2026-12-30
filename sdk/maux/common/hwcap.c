/* A2-1384: decoders for the SYS_KSTAT op-3 hardware capability record.
 *
 * Pure C (no syscall, no SDK dependency) so the same bytes that the ambient
 * 65C02 links are the ones scripts/test-cogs-async.py drives on the host.
 * The record itself comes from the kernel (see kstat.h); these functions only
 * read it. */
#include <kstat.h>

int maux_hw_has(const struct maux_kstat_hw *hw, unsigned cap)
{
    return (hw->caps & cap) != 0;
}

int maux_hw_slot_of(const struct maux_kstat_hw *hw, unsigned cls)
{
    unsigned char i;
    for (i = 0; i < MAUX_HW_SLOTS; ++i)
        if (hw->slots[i] == (unsigned char)cls)
            return (int)i;
    return -1;
}

const char *maux_hw_slot_name(unsigned cls)
{
    switch (cls) {
    case MAUX_HW_SLOT_COGS:
        return "cogs";
    case MAUX_HW_SLOT_W5100:
        return "w5100";
    case MAUX_HW_SLOT_NSC:
        return "nsc";
    case MAUX_HW_SLOT_WPU:
        return "wpu";
    default:
        return "-";
    }
}
