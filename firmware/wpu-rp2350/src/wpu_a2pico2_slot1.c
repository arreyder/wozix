/* wpu_a2pico2_slot1.c - standard A2Pico2 Slot-1 WPU target (A2-3598).
 *
 * Derived from the upstream MIT a2pico project (see wpu_a2pico2_slot1.h
 * for the full attribution): standard-A2Pico2 GPIO map, the ENBL-based
 * PIO0 bus shape, and the GPIO_RESET both-edge release semantics.
 *
 * This target is deliberately non-booting: it implements no IOSEL page
 * and no $C800 expansion ROM, and its window qualification refuses to
 * drive D0..D7 for anything but Slot 1 DEVSEL reads.
 */
#include "wpu_a2pico2_slot1.h"

static const wpu_a2pico2_pinout_t a2pico2_pinout = {
    .irq = WPU_A2P2_GPIO_IRQ,
    .phi0 = WPU_A2P2_GPIO_PHI0,
    .addr_base = WPU_A2P2_GPIO_ADDR,
    .addr_count = WPU_A2P2_ADDR_COUNT,
    .data_base = WPU_A2P2_GPIO_DATA,
    .data_count = WPU_A2P2_DATA_COUNT,
    .rw = WPU_A2P2_GPIO_RW,
    .enbl = WPU_A2P2_GPIO_ENBL,
    .reset = WPU_A2P2_GPIO_RESET
};

const wpu_a2pico2_pinout_t *wpu_a2pico2_pinout(void)
{
    return &a2pico2_pinout;
}

/* The Slot-1 BSP board descriptor (wpu_board_a2pico2_slot1) lives in
 * wpu_board_a2pico2.c next to wpu_board_find(): several host/bench
 * source lists link that file by name without this one, so defining
 * the descriptor here left them with an undefined reference (A2-3601).
 * This file keeps only the pinout record, window qualification, the
 * variant gate, and the reset model. */

int wpu_a2pico2_is_lite_package(uint32_t package_sel)
{
    return (package_sel & 1u) != 0u;
}

int wpu_a2pico2_slot1_supported(uint32_t package_sel, int pico_rp2350a)
{
    if (wpu_a2pico2_is_lite_package(package_sel))
        return 0;
    if (pico_rp2350a != 0)
        return 0;
    return 1;
}

wpu_a2pico2_window_t wpu_a2pico2_slot1_window(uint16_t addr12, int enbl_active)
{
    addr12 &= 0x0FFFu;

    if (!enbl_active)
        return WPU_A2P2_WIN_NONE;
    /* $C800-$CFFF: A11 set. Expansion-ROM window: never drive. */
    if ((addr12 & 0x0800u) != 0u)
        return WPU_A2P2_WIN_IOSTROBE;
    /* Slot 1 IOSEL page $C100-$C1FF: card page this target never drives. */
    if ((addr12 & 0x0F00u) == 0x0100u)
        return WPU_A2P2_WIN_IOSEL;
    /* Slot 1 DEVSEL window $C090-$C09F: the only drivable window. */
    if ((addr12 & 0x0FF0u) == 0x0090u)
        return WPU_A2P2_WIN_DEVSEL;
    return WPU_A2P2_WIN_NONE;
}

wpu_a2pico2_latched_t wpu_a2pico2_decode_latched(uint32_t fifo_word)
{
    wpu_a2pico2_latched_t t;

    t.addr12 = (uint16_t)(fifo_word & 0x0FFFu);
    t.data = (uint8_t)((fifo_word >> 12) & 0xFFu);
    t.rw_read = (fifo_word & WPU_A2P2_RW_BIT) != 0u;
    return t;
}

int wpu_a2pico2_slot1_should_drive(wpu_a2pico2_window_t window, int rw_read)
{
    return window == WPU_A2P2_WIN_DEVSEL && rw_read != 0;
}

void wpu_a2pico2_bus_reset_fall(wpu_a2pico2_bus_state_t *s)
{
    if (s == NULL)
        return;
    /* Unconditional release, upstream a2_reset() fall path: state
     * machines off, D0..D7 pindirs forced to inputs (high-Z). */
    s->sm_enabled = 0u;
    s->data_driving = 0u;
    s->data_pindirs_out = 0u;
}

void wpu_a2pico2_bus_reset_rise(wpu_a2pico2_bus_state_t *s)
{
    if (s == NULL)
        return;
    /* Re-arm only: data pindirs stay inputs until a DEVSEL read. */
    s->sm_enabled = 1u;
    s->data_driving = 0u;
    s->data_pindirs_out = 0u;
}
