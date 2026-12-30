/* wpu_board_cogs_open.c - clean-slate open CoGS board target (A2-1900).
 *
 * This is the spare-socketed-Pico-2-WH target from the A2-1866 spec
 * (docs/architecture/cogs-open-wpu-target.md): one more board descriptor on
 * the common WPU architecture, not a fork of the bridge.  It keeps the
 * conservative CoGS contract (owner-gated reset, resident-firmware guard,
 * UF2+BOOTSEL owner-only recovery) and adds the two clean-slate
 * requirements:
 *
 *   - the carrier pin map is an explicit *placeholder*: every physical pin
 *     assignment is NEEDS-PHYSICAL-CONTINUITY-CHECK (spec section 2), so
 *     the descriptor ships WPU_PINMAP_FLAG_UNPROBED with all-zero GPIOs and
 *     `wpu_bus_safe_start()` (wpu_gpio_safe.h) touches no pin and never
 *     locks the Apple II bus for it;
 *   - the compile-time guard below refuses to compile the build that claims
 *     a continuity record while this file still carries the placeholder
 *     map.  The weapon is deliberate: a build flag may not turn the
 *     placeholder into a "verified" target.
 *
 * The installed Slot-6 original CoGS Pico (fw 1.51) is production
 * equipment and is not touched by this target or by any automation.
 */
#include "wpu_bsp.h"

#ifdef WPU_COGS_OPEN_CONTINUITY_RECORD
#error "NEEDS-PHYSICAL-CONTINUITY-CHECK: WPU_COGS_OPEN_CONTINUITY_RECORD is set, but src/wpu_board_cogs_open.c still carries the placeholder pin map. Replace .gpio with the metered per-net map from the continuity record first (docs/architecture/cogs-open-wpu-target.md section 2); only then define the record macro."
#endif

static const wpu_pinmap_t cogs_open_pins = {
    .gpio = {0u}, /* placeholder: no GPIO number is invented for this carrier */
    .flags = WPU_PINMAP_FLAG_UNPROBED
};

static const wpu_board_t cogs_open_board = {
    .board_id = WPU_BOARD_COGS_OPEN,
    .name = "CoGS open (clean-slate, continuity pending)",
    .slot = WPU_SLOT_COGS,
    .caps = WPU_CAP_PING | WPU_CAP_CAPS | WPU_CAP_ECHO |
            WPU_CAP_RESET_SOFT | WPU_CAP_IRQ | WPU_CAP_UF2_RECOVERY |
            WPU_CAP_OWNER_GATED_RESET | WPU_CAP_TRACE,
    .max_frame = WPU_FRAME_MAX,
    .tx_ring = 512u,
    .rx_ring = 512u,
    .recovery = WPU_REC_UF2 | WPU_REC_BOOTSEL | WPU_REC_OWNER_ONLY,
    .coGS_guard = 1u,
    .clock_khz = 150000u,
    .pins = &cogs_open_pins
};

const wpu_board_t *wpu_board_cogs_open(void)
{
    return &cogs_open_board;
}
