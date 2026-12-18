/* wpuctl_slot.h — validated Apple //e slot I/O address math (A2-1824, GH16).
 *
 * A slot-card register window sits at $C080 + (slot << 4) + reg:
 *
 *   slot 1 = $C090   slot 4 = $C0C0   slot 7 = $C0F0
 *   slot 2 = $C0A0   slot 5 = $C0D0   (reg 0..15 inside the window)
 *   slot 3 = $C0B0   slot 6 = $C0E0
 *
 * $C000-$C08F is the motherboard softswitch / slot-0 region: the old
 * $C000 + (slot << 4) base put slot 5 reg 0 at $C050 (GRAPHICS), slot 6
 * reg 0 at $C060 (TEXT/VIDEO), etc. -- reading or writing motherboard
 * softswitches instead of the card.  This header is the single place the
 * math lives so the guest transport and the host tests cannot drift.
 *
 * Pure, host-testable: no dependencies beyond <stdint.h>.
 */
#ifndef WPUCTL_SLOT_H
#define WPUCTL_SLOT_H

#include <stdint.h>

#define WCTL_SLOT_IO_BASE      0xC080u /* first slot window is $C090 */
#define WCTL_SLOT_FIRST        1u
#define WCTL_SLOT_LAST         7u
#define WCTL_SLOT_REG_COUNT    16u
#define WCTL_SOFT_SWITCH_LIMIT 0xC090u /* below this = motherboard region */

/* Compute the absolute register address for slot 1..7, reg 0..15.
 * Returns 0 and stores the address in *out, or -1 (leaving *out alone)
 * for any out-of-range slot or register. */
static inline int wctl_slot_reg_addr(unsigned slot, unsigned reg, uint16_t *out)
{
    if (slot < WCTL_SLOT_FIRST || slot > WCTL_SLOT_LAST ||
        reg >= WCTL_SLOT_REG_COUNT)
        return -1;
    *out = (uint16_t)(WCTL_SLOT_IO_BASE + (slot << 4) + reg);
    return 0;
}

/* True when addr is in the motherboard softswitch / slot-0 region
 * ($C000-$C08F), which no slot-card register may ever occupy. */
static inline int wctl_addr_is_softswitch(uint16_t addr)
{
    return addr >= 0xC000u && addr < WCTL_SOFT_SWITCH_LIMIT;
}

#endif /* WPUCTL_SLOT_H */
