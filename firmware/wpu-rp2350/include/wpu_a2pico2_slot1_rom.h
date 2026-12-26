/* wpu_a2pico2_slot1_rom.h - bounded Slot-1 executable IOSEL ROM template.
 *
 * gh#50 / A2-3798: a Slot-1 card can answer a JSR into its IOSEL page
 * ($C100-$C1FF) with instruction bytes instead of a DMA transfer.  This
 * module owns only the bounded, validated 7-byte template at $C180 (latched
 * address A0..A11 = 0x0180):
 *
 *     $C180: A9 aa   LDA #aa
 *     $C182: A2 xx   LDX #xx
 *     $C184: A0 yy   LDY #yy
 *     $C186: 60      RTS
 *
 * The opcodes and length are fixed; only the three immediate operands vary.
 * No other IOSEL address, no write cycle and no $C800 IOSTROBE access is
 * ever driven by this module.  The card deliberately does not advertise a
 * bootable slot ROM at $C100.
 *
 * Snapshot publication contract:
 *   - Every published image is a complete validated template stored in an
 *     inactive snapshot bank.  The active bank is never edited bytewise.
 *   - A read of $C180 sets a single-bit `pinned` flag; a read of the RTS
 *     opcode at $C186 clears it.  A reference-counted pin_depth is NOT
 *     used: the expansion bus has no instruction-boundary signal and
 *     W65C02S IRQ/NMI entry performs two dummy bus reads of PC without
 *     incrementing it, so a counter leaks (+2) on an IRQ at PC=$C180 or
 *     drops early on an IRQ at PC=$C186.  The flag self-heals: repeated
 *     or stray $C180 reads simply re-set it, and the next $C186 read
 *     clears it and commits any pending snapshot exactly once.  A dummy
 *     $C186 read can clear the flag early, but by then the caller has
 *     already fetched all three immediates and the only remaining byte
 *     is the fixed 0x60 RTS opcode, identical in every snapshot, so no
 *     mixed snapshot is observable.
 *   - CALLER PRECONDITION (mandatory): hold SEI across `JSR $C180` so
 *     no IRQ handler can enter the template mid-call.  Canonical shape
 *     is `PHP / SEI / JSR $C180 / PLP` (+3+2+4 = 9 guest cycles over the
 *     bare call; use bare `SEI ... CLI` only when the caller knows IRQs
 *     were already enabled).  NMI cannot be masked, which is exactly
 *     why the pin is a self-healing flag rather than a counter.
 *   - A pending publication commits when a pinned call reads the RTS
 *     opcode at $C186 (the final ROM byte of that call); the byte
 *     returned for that cycle is still the old snapshot's 0x60.  Thus a
 *     call always observes one immutable snapshot through RTS.
 *   - Reset releases any pin, drops a pending publication and restores the
 *     fixed baseline template.
 *
 * The module is hardware-independent; the RP2350 wrapper uses it on the
 * cold IOSEL path while keeping the DEVSEL read hot path unchanged.
 */
#ifndef WPU_A2PICO2_SLOT1_ROM_H
#define WPU_A2PICO2_SLOT1_ROM_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define WPU_S1ROM_FIXED_A 0x11u
#define WPU_S1ROM_FIXED_X 0x22u
#define WPU_S1ROM_FIXED_Y 0x33u

/* Full guest-bus address of the entry point. */
#define WPU_S1ROM_BUS_ADDR 0xC180u
/* Latched A0..A11 value on the RP2350 (low 12 bits of $C180).  All
 * functions/fields named addr12 use this 12-bit form, matching the
 * hardware latched word (upstream a2pico demo: addr = pico & 0x0FFF). */
#define WPU_S1ROM_ENTRY_ADDR 0x0180u
#define WPU_S1ROM_TEMPLATE_LEN 7u
#define WPU_S1ROM_RTS_OFFSET 6u
#define WPU_S1ROM_LAST_ADDR \
    (WPU_S1ROM_ENTRY_ADDR + WPU_S1ROM_TEMPLATE_LEN - 1u)

/* One complete immutable snapshot (two banks live in the state below). */
typedef struct {
    uint8_t bytes[WPU_S1ROM_TEMPLATE_LEN];
    uint32_t generation;
    uint8_t valid;
} wpu_s1rom_snapshot_t;

typedef struct {
    wpu_s1rom_snapshot_t snap[2];
    uint32_t active_generation;
    uint32_t next_generation;
    uint32_t reads;
    uint32_t enters;
    uint32_t returns;
    uint32_t publishes_committed;
    uint32_t publishes_pending;
    uint32_t rejects;
    uint32_t resets;
    uint8_t active_idx;
    uint8_t pending_idx;
    uint8_t pending_valid;
    uint8_t pinned;
} wpu_a2pico2_slot1_rom_t;

/* Initialise to the fixed baseline snapshot, generation 1, unpinned. */
void wpu_a2pico2_slot1_rom_init(wpu_a2pico2_slot1_rom_t *r);

/* True only for the exact 7-byte LDA/LDX/LDY immediate + RTS shape. */
int wpu_a2pico2_slot1_rom_validate_template(const uint8_t *bytes,
                                            size_t len);

/* Publish one complete validated template.  Returns 1 if accepted and
 * stored (active immediately if unpinned, otherwise pending until the
 * active call reaches RTS), 0 if rejected.  Rejected publications never
 * disturb the active or pending snapshot. */
int wpu_a2pico2_slot1_rom_publish(wpu_a2pico2_slot1_rom_t *r,
                                  const uint8_t *bytes, size_t len);

/* Address visibility / drive rules for the card's IOSEL response. */
int wpu_a2pico2_slot1_rom_is_exec_addr(uint16_t addr12);
int wpu_a2pico2_slot1_rom_should_drive_at(
    const wpu_a2pico2_slot1_rom_t *r, uint16_t addr12, int rw_read);

/* Read one cycle from $C180-$C186 (caller checked should_drive_at).
 * Addresses outside the bounded window return 0xFF without side effects. */
uint8_t wpu_a2pico2_slot1_rom_read(wpu_a2pico2_slot1_rom_t *r,
                                   uint16_t addr12);

/* Bus reset: drop pending, clear the pin flag, restore fixed baseline. */
void wpu_a2pico2_slot1_rom_reset(wpu_a2pico2_slot1_rom_t *r);

uint32_t wpu_a2pico2_slot1_rom_active_generation(
    const wpu_a2pico2_slot1_rom_t *r);
int wpu_a2pico2_slot1_rom_pinned(const wpu_a2pico2_slot1_rom_t *r);
void wpu_a2pico2_slot1_rom_get_active(
    const wpu_a2pico2_slot1_rom_t *r, uint8_t out[WPU_S1ROM_TEMPLATE_LEN]);

#ifdef __cplusplus
}
#endif

#endif /* WPU_A2PICO2_SLOT1_ROM_H */
