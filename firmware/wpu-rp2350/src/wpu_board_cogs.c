/* wpu_board_cogs.c — A2CoGS carrier board target (Slot 6, owner-gated).
 *
 * The bench A2CoGS (fw 1.51, docs/hardware/cogs/phase-c-runbook.md) is
 * production equipment the Wozix guest depends on; Stage 2 of the bridge
 * work is the A2CoGS/RP2350 hardware offload
 * (docs/architecture/wozix-ssh-bridge.md).  The WPU carrier target is
 * therefore the *conservative* one:
 *
 *   - every destructive operation is owner-gated (WPU_CAP_OWNER_GATED_RESET)
 *   - the resident CoGS firmware must never be overwritten implicitly
 *     (coGS_guard = 1)
 *   - recovery metadata is UF2 + BOOTSEL + WPU_REC_OWNER_ONLY: the only
 *     sanctioned recovery is an explicit owner action, not an automated
 *     flash
 *
 * The GPIO map is UNPROBED (see the A2Pico2 board file).
 */
#include "wpu_bsp.h"

static const wpu_pinmap_t cogs_pins = {
    .gpio = {0u},
    .flags = WPU_PINMAP_FLAG_UNPROBED
};

static const wpu_board_t cogs_board = {
    .board_id = WPU_BOARD_COGS_CARRIER,
    .name = "CoGS carrier (owner-gated)",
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
    .pins = &cogs_pins
};

const wpu_board_t *wpu_board_cogs(void)
{
    return &cogs_board;
}

/* --- Descriptor validation --------------------------------------------- */

static int is_pow2(uint16_t v)
{
    return v != 0u && (v & (uint16_t)(v - 1u)) == 0u;
}

static int fail(char *err, size_t errlen, const char *msg)
{
    if (err != NULL && errlen != 0u) {
        size_t i = 0;

        while (msg[i] != '\0' && i + 1u < errlen) {
            err[i] = msg[i];
            i++;
        }
        err[i] = '\0';
    }
    return -1;
}

int wpu_board_validate(const wpu_board_t *b, char *err, size_t errlen)
{
    uint32_t recoverable = WPU_REC_UF2 | WPU_REC_BOOTSEL;

    if (b == NULL)
        return fail(err, errlen, "null board");
    if (b->board_id == 0u)
        return fail(err, errlen, "board_id 0");
    if (b->name == NULL || b->name[0] == '\0')
        return fail(err, errlen, "empty name");
    if (b->slot < 1u || b->slot > 7u)
        return fail(err, errlen, "slot out of range");
    if (b->max_frame < WPU_HDR_LEN + WPU_CRC_LEN || b->max_frame > WPU_FRAME_MAX)
        return fail(err, errlen, "max_frame out of range");
    if (!is_pow2(b->tx_ring) || b->tx_ring < b->max_frame ||
        b->tx_ring < WPU_RING_MIN_CAP)
        return fail(err, errlen, "tx_ring must be a power of two >= max_frame");
    if (!is_pow2(b->rx_ring) || b->rx_ring < b->max_frame ||
        b->rx_ring < WPU_RING_MIN_CAP)
        return fail(err, errlen, "rx_ring must be a power of two >= max_frame");
    if ((b->caps & (WPU_CAP_PING | WPU_CAP_CAPS)) !=
        (WPU_CAP_PING | WPU_CAP_CAPS))
        return fail(err, errlen, "caps must include PING and CAPS");
    if ((b->recovery & recoverable) == 0u)
        return fail(err, errlen, "no recovery path (UF2 or BOOTSEL)");
    if (b->coGS_guard != 0u) {
        if ((b->recovery & WPU_REC_OWNER_ONLY) == 0u)
            return fail(err, errlen, "CoGS guard without WPU_REC_OWNER_ONLY");
        if ((b->caps & WPU_CAP_OWNER_GATED_RESET) == 0u)
            return fail(err, errlen, "CoGS guard without owner-gated reset");
    }
    if (b->pins == NULL)
        return fail(err, errlen, "missing pin map");
    if ((b->pins->flags & WPU_PINMAP_FLAG_UNPROBED) != 0u) {
        /* A placeholder map must not claim continuity (A2-1900), and its
         * GPIO entries are unknown by definition: nothing to range-check. */
        if ((b->pins->flags & WPU_PINMAP_FLAG_CONTINUITY_VERIFIED) != 0u)
            return fail(err, errlen, "unprobed map claims continuity");
    } else {
        unsigned i, j;

        /* A usable bus map must carry the compiled-in continuity marker:
         * merely clearing UNPROBED is not a record (A2-1900). */
        if ((b->pins->flags & WPU_PINMAP_FLAG_CONTINUITY_VERIFIED) == 0u)
            return fail(err, errlen, "probed map without continuity record");

        for (i = 0; i < WPU_SIG_COUNT; i++) {
            if (b->pins->gpio[i] >= WPU_GPIO_MAX)
                return fail(err, errlen, "probed gpio out of range");
            for (j = i + 1u; j < WPU_SIG_COUNT; j++) {
                /* The standard A2Pico2 has one ENBL pin for all three
                 * slot selects (A2-3607); every other overlap is an
                 * error. */
                if (b->board_id == WPU_BOARD_A2PICO2_SLOT1 &&
                    i >= WPU_SIG_DEVSEL && j <= WPU_SIG_IOSTROBE)
                    continue;
                if (b->pins->gpio[i] == b->pins->gpio[j])
                    return fail(err, errlen, "duplicate gpio in probed map");
            }
        }
    }
    return 0;
}
