/* main_a2pico2_slot1.c - standard A2Pico2 Slot-1 WPU firmware entry.
 *
 * MIT License - Copyright (c) 2026 Oliver Schmidt (https://a2retro.de/)
 * (upstream a2pico2.c/.pio bus semantics this entry adapts; see
 * include/wpu_a2pico2_slot1.h for the full notice and pinned commit
 * oliverschmidt/a2pico @ 3dde515a6b8d49f6dbe7855406b2f3e635e40a98).
 *
 * Shape (bench bring-up code; HOST tests cover the portable logic in
 * src/wpu_a2pico2_slot1.c, not the PIO timing here):
 *   - Build variant is compile-time gated: this entry requires the
 *     RP2350B board header (pico/boards/a2pico2.h, PICO_RP2350A=0).
 *   - Core 1 owns the time-critical bus: PIO0 addr SM latches
 *     A0..A11/R/W on each ENBL fall (a2pico2_slot1.pio) and raises
 *     IRQ_WRITE for write cycles; the delayed write SM samples D0..D7
 *     after the CPU setup delay; the C loop qualifies the window and
 *     only a Slot 1 DEVSEL read queues a reply byte for the read SM,
 *     which drives D0..D7 until ENBL rises. IOSEL, IOSTROBE,
 *     inactive-ENBL and write cycles never queue a reply, so D0..D7
 *     stay high-Z inputs for them.
 *   - Bus-safe gate (A2-3603 SAFE-01): the PIO machines are armed
 *     only inside the bus_timing_lock callback of
 *     wpu_bus_safe_start() for wpu_board_a2pico2_slot1(). While the
 *     descriptor is UNPROBED (no continuity record compiled in) the
 *     startup returns UNPROBED, no pad is touched by it, the SMs stay
 *     disabled, and the card remains input-only forever. GPIO_RESET
 *     fall releases unconditionally; rise re-arms only if locked.
 *   - Core 0 runs USB CDC stdio telemetry only (banner + heartbeat);
 *     it never touches the bus.
 *
 * Register window served on Core 1 is the portable wpu_mmio model
 * (fast MMIO profile at $C090-$C09F when seated in Slot 1). NOT
 * flashed by automation; owner flashing approval required.
 */
#include <stdint.h>
#include <stdio.h>

#include "pico/multicore.h"
#include "pico/stdlib.h"
#include "hardware/clocks.h"
#include "hardware/gpio.h"
#include "hardware/pio.h"
#include "hardware/structs/sysinfo.h"

#include "a2pico2_slot1.pio.h"
#include "wpu_a2pico2_slot1.h"
#include "wpu_gpio_safe.h"
#include "wpu_mmio.h"

#if PICO_RP2350A != 0
#error "wpu-rp2350-a2pico2-slot1 requires the RP2350B board header (pico/boards/a2pico2.h, PICO_RP2350A=0); the SDK pico2 board (RP2350A=1) must not be used"
#endif

#define WPU_SM_ADDR  0u
#define WPU_SM_READ  1u
#define WPU_SM_WRITE 2u
#define WPU_SM_MASK  0b111u
#define WPU_DATA_MASK (0xFFu << WPU_A2P2_GPIO_DATA)

static wpu_mmio_t g_mmio;
static wpu_a2pico2_bus_state_t g_bus;
static wpu_bus_safe_t g_safe;
static uint g_addr_offset;
static uint g_read_offset;
static uint g_write_offset;
static pio_sm_config g_addr_config;
static pio_sm_config g_read_config;
static pio_sm_config g_write_config;

static void wpu_bus_release(void)
{
    /* Upstream a2_reset() fall path: SMs off, D0..D7 to inputs now. */
    pio_set_sm_mask_enabled(pio0, WPU_SM_MASK, false);
    pio_sm_set_pindirs_with_mask(pio0, 0, 0, WPU_DATA_MASK);
    wpu_a2pico2_bus_reset_fall(&g_bus);
}

static void wpu_bus_rearm(void)
{
    pio_sm_init(pio0, WPU_SM_ADDR, g_addr_offset, &g_addr_config);
    pio_sm_init(pio0, WPU_SM_READ, g_read_offset, &g_read_config);
    pio_sm_init(pio0, WPU_SM_WRITE, g_write_offset, &g_write_config);
    pio_set_sm_mask_enabled(pio0, WPU_SM_MASK, true);
    wpu_a2pico2_bus_reset_rise(&g_bus);
}

static void __time_critical_func(wpu_reset_irq)(uint gpio, uint32_t events)
{
    (void)gpio;
    if (events & GPIO_IRQ_EDGE_FALL) {
        wpu_bus_release();
    } else if (events & GPIO_IRQ_EDGE_RISE) {
        /* Re-arm only behind the continuity gate: an UNPROBED
         * descriptor never locks, so rise stays a no-op release. */
        if (wpu_bus_safe_locked(&g_safe))
            wpu_bus_rearm();
        else
            wpu_bus_release();
    }
}

/* --- bus-safe ops (hardware seam for wpu_bus_safe_start) ------------- */
static int wpu_pin_high_z(void *ctx, uint8_t gpio)
{
    (void)ctx;
    gpio_set_function(gpio, GPIO_FUNC_SIO);
    gpio_disable_pulls(gpio);
    gpio_set_input_enabled(gpio, true);
    gpio_set_dir(gpio, false); /* input: driver off, high-Z */
    if (gpio >= WPU_A2P2_GPIO_DATA &&
        gpio < WPU_A2P2_GPIO_DATA + WPU_A2P2_DATA_COUNT)
        pio_sm_set_pindirs_with_mask(pio0, 0, 0, WPU_DATA_MASK);
    return 0;
}

static int wpu_pin_drive(void *ctx, uint8_t gpio, int level)
{
    (void)ctx;
    (void)gpio;
    (void)level;
    return -1; /* startup must never drive; a call here is a bug */
}

static int wpu_bus_timing_lock(void *ctx)
{
    (void)ctx;
    /* Called exactly once, after every mapped pin is high-Z: this is
     * the one place the PIO bus machines are armed. */
    wpu_bus_rearm();
    return 0;
}

static const wpu_gpio_ops_t wpu_gpio_ops = {
    wpu_pin_high_z, wpu_pin_drive, wpu_bus_timing_lock
};

static void wpu_core1(void)
{
    uint gpio;
    wpu_bus_safe_result_t safe_result;

    if (!wpu_a2pico2_slot1_supported(sysinfo_hw->package_sel,
                                     PICO_RP2350A)) {
        /* Wrong variant (Lite package): stay off the bus forever.
         * PICO_RP2350A is compile-time gated above; this is the
         * runtime package_sel half of the same gate. */
        for (;;)
            tight_loop_contents();
    }

    /* Address + R/W + ENBL inputs for PIO; D0..D7 start as inputs. */
    for (gpio = WPU_A2P2_GPIO_ADDR;
         gpio <= WPU_A2P2_GPIO_RW; gpio++) {
        pio_gpio_init(pio0, gpio);
        gpio_disable_pulls(gpio);
    }
    pio_gpio_init(pio0, WPU_A2P2_GPIO_ENBL);
    gpio_disable_pulls(WPU_A2P2_GPIO_ENBL);
    pio_sm_set_pindirs_with_mask(pio0, 0, 0, WPU_DATA_MASK);

    gpio_init(WPU_A2P2_GPIO_RESET);
    gpio_disable_pulls(WPU_A2P2_GPIO_RESET);

    pio_claim_sm_mask(pio0, WPU_SM_MASK);
    g_addr_offset = pio_add_program(pio0, &wpu_addr_program);
    g_addr_config = wpu_addr_program_get_default_config(g_addr_offset);
    wpu_addr_program_set_config(&g_addr_config);
    g_read_offset = pio_add_program(pio0, &wpu_read_program);
    g_read_config = wpu_read_program_get_default_config(g_read_offset);
    wpu_read_program_set_config(&g_read_config);
    g_write_offset = pio_add_program(pio0, &wpu_write_program);
    g_write_config = wpu_write_program_get_default_config(g_write_offset);
    wpu_write_program_set_config(&g_write_config);

    wpu_mmio_reset(&g_mmio);

    /* Reset IRQ is installed before arming so a fall at any time
     * releases; the rise path is gated on the bus-safe lock below. */
    gpio_set_irq_enabled_with_callback(WPU_A2P2_GPIO_RESET,
                                       GPIO_IRQ_EDGE_FALL | GPIO_IRQ_EDGE_RISE,
                                       true, wpu_reset_irq);

    /* Continuity gate: arms the SMs only via the lock callback when
     * the descriptor is CONTINUITY_VERIFIED. UNPROBED (today) leaves
     * every SM disabled and the bus input-only. */
    safe_result = wpu_bus_safe_start(&g_safe, wpu_board_a2pico2_slot1(),
                                     &wpu_gpio_ops, NULL);
    if (safe_result != WPU_BUS_SAFE_LOCKED) {
        for (;;)
            tight_loop_contents(); /* bus-silent by design */
    }
    if (gpio_get(WPU_A2P2_GPIO_RESET))
        wpu_bus_rearm();

    for (;;) {
        uint32_t v;
        wpu_a2pico2_latched_t lat;
        wpu_a2pico2_window_t win;

        while (pio_sm_is_rx_fifo_empty(pio0, WPU_SM_ADDR)) {
            if (!g_bus.sm_enabled)
                wpu_bus_release(); /* stay released until reset rise */
            tight_loop_contents();
        }
        v = pio_sm_get(pio0, WPU_SM_ADDR);
        lat = wpu_a2pico2_decode_latched(v);

        win = wpu_a2pico2_slot1_window(lat.addr12, 1);
        if (lat.rw_read) {
            if (wpu_a2pico2_slot1_should_drive(win, 1) &&
                !pio_sm_is_tx_fifo_full(pio0, WPU_SM_READ)) {
                pio_sm_put(pio0, WPU_SM_READ,
                           wpu_mmio_read(&g_mmio, lat.addr12 & 0x0Fu));
            }
        } else {
            /* Delayed write byte from the write SM (BUS-01): exactly
             * one sample per write cycle, consumed for every window
             * so the write SM never backs up. */
            while (pio_sm_is_rx_fifo_empty(pio0, WPU_SM_WRITE))
                tight_loop_contents();
            {
                uint8_t data = (uint8_t)(pio_sm_get(pio0, WPU_SM_WRITE) & 0xFFu);
                if (win == WPU_A2P2_WIN_DEVSEL)
                    wpu_mmio_write(&g_mmio, lat.addr12 & 0x0Fu, data);
            }
        }
    }
}

int main(void)
{
    stdio_init_all();
    set_sys_clock_khz(200000, false); /* upstream a2pico_init() clock */

    printf("wpu-rp2350-a2pico2-slot1: Slot 1 DEVSEL-only WPU (no boot ROM)\n");
    multicore_launch_core1(wpu_core1);

    for (;;) {
        printf("slot1-wpu alive, sm_enabled=%u locked=%u\n",
               g_bus.sm_enabled, wpu_bus_safe_locked(&g_safe));
        sleep_ms(5000);
    }
}
