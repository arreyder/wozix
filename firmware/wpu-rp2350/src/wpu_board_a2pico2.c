/* wpu_board_a2pico2.c — A2Pico2 reference-peripheral board target.
 *
 * Slot 5.  The bench A2Pico2 runs A2retroNET-Link today (recognized in
 * maux by its SmartPort ROM page: CRC-16/CCITT-FALSE 0xB67E or an
 * "A2Pico"/"A2retro" ASCII tag, apps/maux/lsslot_core.h, A2-1373/A2-1477).
 * The WPU reference firmware is a *reversible* overlay: RP2350 BootROM
 * drag-and-drop UF2 (BOOTSEL strap) restores any other firmware, so the
 * carrier is never a one-way door.
 *
 * The GPIO map is UNPROBED until the owner confirms the slot connector
 * pinout on the bench; do not build a bus decoder against these zeros.
 */
#include "wpu_bsp.h"

static const wpu_pinmap_t a2pico2_pins = {
    .gpio = {0u},
    .flags = WPU_PINMAP_FLAG_UNPROBED
};

static const wpu_board_t a2pico2_board = {
    .board_id = WPU_BOARD_A2PICO2,
    .name = "A2Pico2 reference peripheral",
    .slot = WPU_SLOT_A2PICO2,
    .caps = WPU_CAP_PING | WPU_CAP_CAPS | WPU_CAP_ECHO |
            WPU_CAP_RESET_SOFT | WPU_CAP_IRQ | WPU_CAP_DMA_BULK |
            WPU_CAP_UF2_RECOVERY | WPU_CAP_SLOT_ROM_SHADOW |
            WPU_CAP_SMARTPORT | WPU_CAP_TRACE,
    .max_frame = WPU_FRAME_MAX,
    .tx_ring = 1024u,
    .rx_ring = 1024u,
    .recovery = WPU_REC_UF2 | WPU_REC_BOOTSEL,
    .coGS_guard = 0u,
    .clock_khz = 150000u,
    .pins = &a2pico2_pins
};

const wpu_board_t *wpu_board_a2pico2(void)
{
    return &a2pico2_board;
}

const wpu_board_t *wpu_board_find(uint16_t board_id)
{
    if (board_id == WPU_BOARD_A2PICO2)
        return wpu_board_a2pico2();
    if (board_id == WPU_BOARD_COGS_CARRIER)
        return wpu_board_cogs();
    if (board_id == WPU_BOARD_COGS_OPEN)
        return wpu_board_cogs_open();
    if (board_id == WPU_BOARD_A2PICO2_SLOT1)
        return wpu_board_a2pico2_slot1();
    return NULL;
}

const char *wpu_board_name(uint16_t board_id)
{
    const wpu_board_t *b = wpu_board_find(board_id);

    return b != NULL ? b->name : "unknown";
}

uint16_t wpu_caps_encode(const wpu_board_t *b, uint8_t out[WPU_CAPS_PAYLOAD_LEN],
                         uint8_t *flags_out)
{
    uint8_t flags = 0u;

    if (b == NULL || out == NULL)
        return 0u;

    if ((b->recovery & (WPU_REC_UF2 | WPU_REC_BOOTSEL)) ==
        (WPU_REC_UF2 | WPU_REC_BOOTSEL))
        flags |= WPU_CAPS_FLAG_REVERSIBLE_BOOT;
    if (b->coGS_guard != 0u)
        flags |= WPU_CAPS_FLAG_OWNER_GATED;
    /* "Probed" means the metered continuity record is compiled in, not
     * merely that the placeholder flag was cleared (A2-1900). */
    if (b->pins != NULL &&
        (b->pins->flags & WPU_PINMAP_FLAG_UNPROBED) == 0u &&
        (b->pins->flags & WPU_PINMAP_FLAG_CONTINUITY_VERIFIED) != 0u)
        flags |= WPU_CAPS_FLAG_PINMAP_PROBED;

    wpu_wr16(&out[WPU_CAPS_OFF_BOARD_ID], b->board_id);
    wpu_wr16(&out[WPU_CAPS_OFF_ABI], WPU_ABI_VERSION);
    wpu_wr32(&out[WPU_CAPS_OFF_CAPS], b->caps);
    wpu_wr16(&out[WPU_CAPS_OFF_MAX_FRAME], b->max_frame);
    wpu_wr16(&out[WPU_CAPS_OFF_TX_RING], b->tx_ring);
    wpu_wr16(&out[WPU_CAPS_OFF_RX_RING], b->rx_ring);
    out[WPU_CAPS_OFF_SLOT] = b->slot;
    out[WPU_CAPS_OFF_FLAGS] = flags;
    wpu_wr32(&out[WPU_CAPS_OFF_CLOCK_KHZ], b->clock_khz);

    if (flags_out != NULL)
        *flags_out = flags;
    return (uint16_t)WPU_CAPS_PAYLOAD_LEN;
}
