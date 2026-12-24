/* main_a2pico2_slot1.c - standard A2Pico2 Slot-1 WPU firmware entry.
 *
 * MIT License - Copyright (c) 2026 Oliver Schmidt (https://a2retro.de/)
 * (upstream a2pico2.c/.pio bus semantics this entry adapts; see
 * include/wpu_a2pico2_slot1.h for the full notice and pinned commit
 * oliverschmidt/a2pico @ 3dde515a6b8d49f6dbe7855406b2f3e635e40a98).
 *
 * Shape (bench bring-up code; HOST tests cover the portable logic in
 * src/wpu_a2pico2_slot1.c, not the PIO timing here):
 *   - Core 1 owns the time-critical bus: PIO0 addr SM latches
 *     A0..A11/D0..D7/RW on each ENBL fall (a2pico2_slot1.pio), the C
 *     loop qualifies the window, and only a Slot 1 DEVSEL read queues
 *     a reply byte for the PIO read SM, which drives D0..D7 until ENBL
 *     rises. IOSEL, IOSTROBE, inactive-ENBL and write cycles never
 *     queue a reply, so D0..D7 stay high-Z inputs for them.
 *   - GPIO_RESET (both edges, standard board only) mirrors upstream
 *     a2_reset(): fall disables both SMs and forces D0..D7 pindirs to
 *     inputs immediately; rise re-initialises and re-enables them.
 *   - Core 0 runs USB CDC stdio telemetry only (banner + heartbeat);
 *     it never touches the bus.
 *   - Variant gate first: Lite package (package_sel bit 0) or an
 *     RP2350A build halts with the bus held input-only, because the
 *     select/reset wiring differs from the standard card.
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
#include "wpu_mmio.h"

#define WPU_SM_ADDR 0u
#define WPU_SM_READ 1u
#define WPU_DATA_MASK (0xFFu << WPU_A2P2_GPIO_DATA)

static wpu_mmio_t g_mmio;
static wpu_a2pico2_bus_state_t g_bus;
static uint g_addr_offset;
static uint g_read_offset;
static pio_sm_config g_addr_config;
static pio_sm_config g_read_config;

static void wpu_bus_release(void)
{
    /* Upstream a2_reset() fall path: SMs off, D0..D7 to inputs now. */
    pio_set_sm_mask_enabled(pio0, 0b11u, false);
    pio_sm_set_pindirs_with_mask(pio0, 0, 0, WPU_DATA_MASK);
    wpu_a2pico2_bus_reset_fall(&g_bus);
}

static void wpu_bus_rearm(void)
{
    pio_sm_init(pio0, WPU_SM_ADDR, g_addr_offset, &g_addr_config);
    pio_sm_init(pio0, WPU_SM_READ, g_read_offset, &g_read_config);
    pio_set_sm_mask_enabled(pio0, 0b11u, true);
    wpu_a2pico2_bus_reset_rise(&g_bus);
}

static void __time_critical_func(wpu_reset_irq)(uint gpio, uint32_t events)
{
    (void)gpio;
    if (events & GPIO_IRQ_EDGE_FALL) {
        wpu_bus_release();
    } else if (events & GPIO_IRQ_EDGE_RISE) {
        wpu_bus_rearm();
    }
}

/* Latched FIFO word layout (21 bits left-justified: A0 at bit31 down
 * to R/W at bit11). Bench-verify against a logic analyser before any
 * Slot-1 flash; HOST tests prove the window logic on extracted fields. */
static uint8_t wpu_reverse8(uint8_t v)
{
    v = (uint8_t)(((v & 0x55u) << 1) | ((v & 0xAAu) >> 1));
    v = (uint8_t)(((v & 0x33u) << 2) | ((v & 0xCCu) >> 2));
    v = (uint8_t)((v << 4) | (v >> 4));
    return v;
}

static void wpu_core1(void)
{
    uint gpio;

    if (!wpu_a2pico2_slot1_supported(sysinfo_hw->package_sel,
                                     PICO_RP2350A)) {
        /* Wrong variant (Lite/RP2350A): stay off the bus forever. */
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

    pio_claim_sm_mask(pio0, 0b11u);
    g_addr_offset = pio_add_program(pio0, &wpu_addr_program);
    g_addr_config = wpu_addr_program_get_default_config(g_addr_offset);
    wpu_addr_program_set_config(&g_addr_config);
    g_read_offset = pio_add_program(pio0, &wpu_read_program);
    g_read_config = wpu_read_program_get_default_config(g_read_offset);
    wpu_read_program_set_config(&g_read_config);

    wpu_mmio_reset(&g_mmio);
    wpu_bus_rearm();

    gpio_set_irq_enabled_with_callback(WPU_A2P2_GPIO_RESET,
                                       GPIO_IRQ_EDGE_FALL | GPIO_IRQ_EDGE_RISE,
                                       true, wpu_reset_irq);
    if (gpio_get(WPU_A2P2_GPIO_RESET))
        wpu_bus_rearm();

    for (;;) {
        uint32_t v;
        uint16_t addr12;
        uint8_t data;
        int rw_read;
        wpu_a2pico2_window_t win;

        while (pio_sm_is_rx_fifo_empty(pio0, WPU_SM_ADDR)) {
            if (!g_bus.sm_enabled)
                wpu_bus_release(); /* stay released until reset rise */
            tight_loop_contents();
        }
        v = pio_sm_get(pio0, WPU_SM_ADDR);
        addr12 = (uint16_t)((v >> 20) & 0x0FFFu);
        data = wpu_reverse8((uint8_t)((v >> 12) & 0xFFu));
        rw_read = (int)((v >> 11) & 1u);

        win = wpu_a2pico2_slot1_window(addr12, 1);
        if (win != WPU_A2P2_WIN_DEVSEL)
            continue; /* IOSEL/IOSTROBE/other: never drive, never reply */
        if (rw_read) {
            if (wpu_a2pico2_slot1_should_drive(win, 1) &&
                !pio_sm_is_tx_fifo_full(pio0, WPU_SM_READ)) {
                pio_sm_put(pio0, WPU_SM_READ,
                           wpu_mmio_read(&g_mmio, addr12 & 0x0Fu));
            }
        } else {
            wpu_mmio_write(&g_mmio, addr12 & 0x0Fu, data);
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
        printf("slot1-wpu alive, sm_enabled=%u\n", g_bus.sm_enabled);
        sleep_ms(5000);
    }
}
