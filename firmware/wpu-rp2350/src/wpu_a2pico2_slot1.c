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

/* BSP pin map in the shared 15-signal enum. On the standard board the
 * three slot selects collapse onto the single ENBL pin (GPIO26), hence
 * the shared entry; the map stays UNPROBED until metered continuity
 * on the physical spare replaces this upstream-published record. */
static const wpu_pinmap_t a2pico2_slot1_pins = {
    .gpio = {
        [WPU_SIG_PHI0] = WPU_A2P2_GPIO_PHI0,
        [WPU_SIG_RW] = WPU_A2P2_GPIO_RW,
        [WPU_SIG_RES] = WPU_A2P2_GPIO_RESET,
        [WPU_SIG_IRQ] = WPU_A2P2_GPIO_IRQ,
        [WPU_SIG_DEVSEL] = WPU_A2P2_GPIO_ENBL,
        [WPU_SIG_IOSEL] = WPU_A2P2_GPIO_ENBL,
        [WPU_SIG_IOSTROBE] = WPU_A2P2_GPIO_ENBL,
        [WPU_SIG_D0] = WPU_A2P2_GPIO_DATA + 0u,
        [WPU_SIG_D1] = WPU_A2P2_GPIO_DATA + 1u,
        [WPU_SIG_D2] = WPU_A2P2_GPIO_DATA + 2u,
        [WPU_SIG_D3] = WPU_A2P2_GPIO_DATA + 3u,
        [WPU_SIG_D4] = WPU_A2P2_GPIO_DATA + 4u,
        [WPU_SIG_D5] = WPU_A2P2_GPIO_DATA + 5u,
        [WPU_SIG_D6] = WPU_A2P2_GPIO_DATA + 6u,
        [WPU_SIG_D7] = WPU_A2P2_GPIO_DATA + 7u
    },
    .flags = WPU_PINMAP_FLAG_UNPROBED
};

static const wpu_board_t a2pico2_slot1_board = {
    .board_id = WPU_BOARD_A2PICO2_SLOT1,
    .name = "A2Pico2 standard (Slot 1 WPU)",
    .slot = WPU_SLOT_A2PICO2_SPARE,
    .caps = WPU_CAP_PING | WPU_CAP_CAPS | WPU_CAP_ECHO |
            WPU_CAP_RESET_SOFT | WPU_CAP_IRQ | WPU_CAP_UF2_RECOVERY |
            WPU_CAP_TRACE,
    .max_frame = WPU_FRAME_MAX,
    .tx_ring = 1024u,
    .rx_ring = 1024u,
    .recovery = WPU_REC_UF2 | WPU_REC_BOOTSEL,
    .coGS_guard = 0u,
    .clock_khz = 200000u, /* upstream init runs the RP2350 at 200 MHz */
    .pins = &a2pico2_slot1_pins
};

const wpu_board_t *wpu_board_a2pico2_slot1(void)
{
    return &a2pico2_slot1_board;
}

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
