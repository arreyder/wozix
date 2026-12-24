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
 *   - Core 0 runs the armed fast-plane CRC32/SHA-256 worker
 *     (wpu_a2pico2_slot1_fast_worker_step) plus USB CDC stdio
 *     telemetry; it never touches the bus. Core 1 is dedicated to the
 *     bus: it only does bounded register service and publication, so
 *     $C094 STATUS stays served while a job is BUSY (A2-3630 BUS-01).
 *     The reset IRQ only records a generation bump/abort flag; Core 1
 *     poll applies the abort in the publishing context (IRQ-01).
 *
 * Register window served on Core 1 is the portable wpu_mmio model
 * (fast MMIO profile at $C090-$C09F when seated in Slot 1). NOT
 * flashed by automation; owner flashing approval required.
 */
#include <stdint.h>
#include <stdio.h>

#include "pico/multicore.h"
#include "pico/stdlib.h"
#include "hardware/sync.h"
#include "hardware/clocks.h"
#include "hardware/gpio.h"
#include "hardware/pio.h"
#include "hardware/structs/busctrl.h"
#include "hardware/structs/sysinfo.h"

#include "a2pico2_slot1.pio.h"
#include "wpu_a2pico2_slot1.h"
#include "wpu_gpio_safe.h"
#include "wpu_mmio.h"
#include "wpu_a2pico2_slot1_fast.h"

#if PICO_RP2350A != 0
#error "wpu-rp2350-a2pico2-slot1 requires the RP2350B board header (pico/boards/a2pico2.h, PICO_RP2350A=0); the SDK pico2 board (RP2350A=1) must not be used"
#endif

#define WPU_SM_ADDR  0u
#define WPU_SM_READ  1u
#define WPU_SM_WRITE 2u
#define WPU_SM_MASK  0x7u
#define WPU_PIO_IRQ_WRITE 1u /* WPU_IRQ_WRITE in a2pico2_slot1.pio */
#define WPU_DATA_MASK (0xFFu << WPU_A2P2_GPIO_DATA)
/* Bound on waiting for the delayed write SM sample; the PIO program
 * produces it in ~64 cycles, so 1024 loop polls is a generous cap that
 * keeps the bus loop from ever spinning forever on a missing byte. */
#define WPU_WRITE_WAIT_MAX 1024u

#if defined(WPU_A2PICO2_SLOT1_ARMED) && WPU_A2PICO2_SLOT1_ARMED
static wpu_a2pico2_slot1_fast_t g_fast;
#else
static wpu_mmio_t g_mmio;
#endif
static volatile uint32_t g_devsel_rd, g_devsel_wr, g_resets;
/* A2-3643 diagnostics: every latched ENBL cycle dequeued, and every
 * qualified DEVSEL read reply dropped because ENBL rose (or epoch /
 * FIFO state changed) before pio_sm_put could queue it. */
static volatile uint32_t g_enbl_cycles, g_dropped_late;
static wpu_a2pico2_bus_state_t g_bus;
static wpu_bus_safe_t g_safe;
/* Bumped on every release. A cycle latched under an older epoch was cut
 * short by RESET: its FIFO entries are gone, so it must be dropped. */
static volatile uint32_t g_epoch;
static uint g_addr_offset;
static uint g_read_offset;
static uint g_write_offset;
static pio_sm_config g_addr_config;
static pio_sm_config g_read_config;
static pio_sm_config g_write_config;

/* Onboard LED (GPIO 28): solid ON while the PIO bus machines are
 * armed, OFF in RESET/un-armed (A2-3643). Called from release/rearm
 * and from the IRQ-safe contexts that change sm_enabled. */
static void wpu_led_update(void)
{
    gpio_put(WPU_A2P2_GPIO_LED, g_bus.sm_enabled != 0u);
}

/* Brief blink on DEVSEL activity so a reply/drop is visible on the
 * board itself; ends in the sm_enabled level. */
static void wpu_led_activity(void)
{
    if (!g_bus.sm_enabled)
        return;
    gpio_put(WPU_A2P2_GPIO_LED, false);
    gpio_put(WPU_A2P2_GPIO_LED, true);
}

static void wpu_bus_release(void)
{
    /* Upstream a2_reset() fall path: SMs off, D0..D7 to inputs now. */
    pio_set_sm_mask_enabled(pio0, WPU_SM_MASK, false);
    pio_sm_set_pindirs_with_mask(pio0, 0, 0, WPU_DATA_MASK);
#if defined(WPU_A2PICO2_SLOT1_ARMED) && WPU_A2PICO2_SLOT1_ARMED
    /* ISR-safe only: bump generation + set volatile abort flag. Core 1
     * poll applies the abort in the publishing context (A2-3630
     * IRQ-01); never mutate/publish fast state directly from the IRQ. */
    wpu_a2pico2_slot1_fast_irq_abort(&g_fast);
#endif
    wpu_a2pico2_bus_reset_fall(&g_bus);
    wpu_led_update();
    g_resets++;
    g_epoch++;
}

static void wpu_bus_rearm(void)
{
    pio_sm_init(pio0, WPU_SM_ADDR, g_addr_offset, &g_addr_config);
    pio_sm_init(pio0, WPU_SM_READ, g_read_offset, &g_read_config);
    pio_sm_init(pio0, WPU_SM_WRITE, g_write_offset, &g_write_config);
    /* pio_sm_init keeps PIO IRQ flags: a write cut off by RESET must not
     * leave a sample request that skews the write FIFO by one byte. */
    pio_interrupt_clear(pio0, WPU_PIO_IRQ_WRITE);
    pio_set_sm_mask_enabled(pio0, WPU_SM_MASK, true);
    wpu_a2pico2_bus_reset_rise(&g_bus);
    wpu_led_update();
}

/* Arm only while RESET is high. Caller keeps the reset IRQ from running
 * concurrently (it is the IRQ handler, or interrupts are masked). */
static void wpu_bus_apply_reset_level(void)
{
    if (gpio_get(WPU_A2P2_GPIO_RESET))
        wpu_bus_rearm();
    else
        wpu_bus_release();
}

static void __time_critical_func(wpu_reset_irq)(uint gpio, uint32_t events)
{
    (void)gpio;
    (void)events;
    /* Release on any edge, then follow the pin level: a short pulse can
     * deliver fall and rise in one call. */
    wpu_bus_release();
    /* Re-arm only behind the continuity gate: an UNPROBED descriptor
     * never locks, so it stays released. */
    if (wpu_bus_safe_locked(&g_safe))
        wpu_bus_apply_reset_level();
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
    uint gpio;

    (void)ctx;
    /* Called exactly once, after every mapped pin is high-Z: this is
     * the one place the PIO bus machines are first armed.
     * A2-3643: exact upstream a2pico2.c pad electrical setup. All 21
     * bus pins GPIO 2..22 (A0..A11, D0..D7, R/W) get PIO0 function,
     * pulls off, input hysteresis off, and 12 mA drive (the 4 mA
     * default is too weak for 5 V TTL through the series resistors).
     * wpu_pin_high_z left D0..D7 (+RW/ENBL) on SIO, so this also hands
     * them back to PIO0; D0..D7 pindirs stay inputs until a qualified
     * DEVSEL read drives them. PHI0 (1) and ENBL (26) get PIO0 +
     * pulls off likewise. */
    for (gpio = WPU_A2P2_GPIO_ADDR; gpio <= WPU_A2P2_GPIO_RW; gpio++) {
        pio_gpio_init(pio0, gpio);
        gpio_disable_pulls(gpio);
        gpio_set_input_hysteresis_enabled(gpio, false);
        gpio_set_drive_strength(gpio, GPIO_DRIVE_STRENGTH_12MA);
    }
    pio_gpio_init(pio0, WPU_A2P2_GPIO_ENBL);
    gpio_disable_pulls(WPU_A2P2_GPIO_ENBL);
    pio_gpio_init(pio0, WPU_A2P2_GPIO_PHI0);
    gpio_disable_pulls(WPU_A2P2_GPIO_PHI0);
    pio_sm_set_pindirs_with_mask(pio0, 0, 0, WPU_DATA_MASK);
    /* RESET IRQ installed cleanly AFTER wpu_pin_high_z (which left
     * GPIO27 on SIO) so the SIO re-init can never disturb it; core 1
     * still has interrupts masked here, so no edge is lost. */
    gpio_set_irq_enabled_with_callback(WPU_A2P2_GPIO_RESET,
                                       GPIO_IRQ_EDGE_FALL | GPIO_IRQ_EDGE_RISE,
                                       true, wpu_reset_irq);
    wpu_bus_apply_reset_level();
    return 0;
}

static const wpu_gpio_ops_t wpu_gpio_ops = {
    wpu_pin_high_z, wpu_pin_drive, wpu_bus_timing_lock
};

static void wpu_core1(void)
{
    uint gpio;
    wpu_bus_safe_result_t safe_result;
    uint32_t irq_state;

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

    /* Onboard LED (GPIO 28): output, off until the lock arms the bus. */
    gpio_init(WPU_A2P2_GPIO_LED);
    gpio_put(WPU_A2P2_GPIO_LED, false);
    gpio_set_dir(WPU_A2P2_GPIO_LED, true);
    gpio_put(WPU_A2P2_GPIO_LED, false);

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

#if defined(WPU_A2PICO2_SLOT1_ARMED) && WPU_A2PICO2_SLOT1_ARMED
    /* g_fast is initialized by Core 0 in main() before Core 1 launch so
     * the worker never races a concurrent reset on Core 1. */
#else
    wpu_mmio_reset(&g_mmio);
#endif

    /* Reset IRQ is installed inside wpu_bus_timing_lock(), cleanly
     * after wpu_pin_high_z (A2-3643); interrupts stay masked below
     * until the lock is recorded, so no edge can be lost. */

    /* Continuity gate: arms the SMs only via the lock callback when
     * the descriptor is CONTINUITY_VERIFIED. UNPROBED (today) leaves
     * every SM disabled and the bus input-only. */
    /* Interrupts stay masked so no reset edge can run between arming
     * and the lock being recorded; a pending edge is taken afterwards. */
    irq_state = save_and_disable_interrupts();
#if defined(WPU_A2PICO2_SLOT1_ARMED) && WPU_A2PICO2_SLOT1_ARMED
    safe_result = wpu_bus_safe_start(&g_safe, wpu_a2pico2_slot1_active_board(),
                                     &wpu_gpio_ops, NULL);
#else
    safe_result = wpu_bus_safe_start(&g_safe, wpu_board_a2pico2_slot1(),
                                     &wpu_gpio_ops, NULL);
#endif
    restore_interrupts(irq_state);
    if (safe_result != WPU_BUS_SAFE_LOCKED) {
        for (;;)
            tight_loop_contents(); /* bus-silent by design */
    }
    for (;;) {
        uint32_t v;
        wpu_a2pico2_latched_t lat;
        wpu_a2pico2_window_t win;
        uint32_t epoch;

        /* The reset IRQ alone releases and re-arms; polling here must not.
         * FW-02: the final nonempty check, the epoch snapshot and the
         * dequeue are one masked section. A RESET fall+rise inside it
         * reinitializes the addr FIFO and bumps g_epoch, so without
         * masking the loop could snapshot the NEW epoch and then dequeue
         * from the reinitialized (empty) FIFO, desyncing write pairing.
         * Masked, the reset edge stays pending until after the dequeue:
         * the latched cycle is then dropped by the epoch checks below
         * and the next cycle starts aligned. Retry while empty. */
        /* A2-3643 hot path: peek the addr FIFO FIRST, unmasked. The
         * old loop masked interrupts and ran fast_poll() (several
         * Flash calls out of SRAM) before every ENBL check, blowing
         * the ~450 ns read window. Now: a nonempty FIFO is dequeued
         * under one masked section (FW-02 preserved: final nonempty
         * check + epoch snapshot + dequeue are atomic w.r.t. the
         * reset IRQ), and fast_poll() runs only when the FIFO is
         * empty or poll_pending() says an abort/handoff/result is
         * actually waiting. Poll still runs masked before the cycle
         * is served, so STATUS reads observe BUSY/DONE publication
         * exactly as before (BUS-01/IRQ-01/FAST-01 preserved). */
        for (;;) {
            if (pio_sm_is_rx_fifo_empty(pio0, WPU_SM_ADDR)) {
#if defined(WPU_A2PICO2_SLOT1_ARMED) && WPU_A2PICO2_SLOT1_ARMED
                if (wpu_a2pico2_slot1_fast_poll_pending(&g_fast)) {
                    irq_state = save_and_disable_interrupts();
                    /* Re-check pending under the mask: the IRQ that
                     * sets abort_pending cannot land mid-poll. */
                    if (wpu_a2pico2_slot1_fast_poll_pending(&g_fast))
                        wpu_a2pico2_slot1_fast_poll(&g_fast);
                    restore_interrupts(irq_state);
                    continue;
                }
#endif
                tight_loop_contents();
                continue;
            }
            irq_state = save_and_disable_interrupts();
            if (pio_sm_is_rx_fifo_empty(pio0, WPU_SM_ADDR)) {
                restore_interrupts(irq_state);
                continue;
            }
            epoch = g_epoch;
            v = pio_sm_get(pio0, WPU_SM_ADDR);
#if defined(WPU_A2PICO2_SLOT1_ARMED) && WPU_A2PICO2_SLOT1_ARMED
            if (wpu_a2pico2_slot1_fast_poll_pending(&g_fast))
                wpu_a2pico2_slot1_fast_poll(&g_fast);
#endif
            restore_interrupts(irq_state);
            break;
        }
        g_enbl_cycles++;
        lat = wpu_a2pico2_decode_latched(v);

        win = wpu_a2pico2_slot1_window(lat.addr12, 1);
        if (lat.rw_read) {
            if (wpu_a2pico2_slot1_should_drive(win, 1)) {
#if defined(WPU_A2PICO2_SLOT1_ARMED) && WPU_A2PICO2_SLOT1_ARMED
                uint8_t reply = wpu_a2pico2_slot1_fast_read(&g_fast, lat.addr12 & 0x0Fu);
#else
                uint8_t reply = wpu_mmio_read(&g_mmio, lat.addr12 & 0x0Fu);
#endif
                g_devsel_rd++;

                /* The read SM drives as soon as it has a byte: never queue
                 * one for a cycle that is no longer current (FW-01). The
                 * reply is bound to its originating cycle by requiring,
                 * under masked interrupts: same epoch, ENBL still low
                 * (the selected read is still on the bus), and no newer
                 * latched cycle waiting in the addr FIFO (an ENBL rise
                 * plus a following write/IOSEL fall would have latched
                 * one there). The read SM rechecks ENBL before enabling
                 * its outputs and discards the byte if ENBL has risen. */
                irq_state = save_and_disable_interrupts();
                if (epoch == g_epoch && g_bus.sm_enabled &&
                    !gpio_get(WPU_A2P2_GPIO_ENBL) &&
                    pio_sm_is_rx_fifo_empty(pio0, WPU_SM_ADDR) &&
                    !pio_sm_is_tx_fifo_full(pio0, WPU_SM_READ)) {
                    pio_sm_put(pio0, WPU_SM_READ, reply);
                    wpu_led_activity();
                } else {
                    /* Qualified DEVSEL read whose reply missed the
                     * ENBL window (A2-3643 diagnostic). */
                    g_dropped_late++;
                }
                restore_interrupts(irq_state);
            }
        } else {
            /* Delayed write byte from the write SM (BUS-01): exactly
             * one sample per write cycle, consumed for every window
             * so the write SM never backs up. */
            {
                unsigned wait = 0;
                while (epoch == g_epoch &&
                       pio_sm_is_rx_fifo_empty(pio0, WPU_SM_WRITE) &&
                       wait++ < WPU_WRITE_WAIT_MAX)
                    tight_loop_contents();
            }
            irq_state = save_and_disable_interrupts();
            if (epoch == g_epoch &&
                !pio_sm_is_rx_fifo_empty(pio0, WPU_SM_WRITE)) {
                uint8_t data = (uint8_t)(pio_sm_get(pio0, WPU_SM_WRITE) & 0xFFu);
                if (win == WPU_A2P2_WIN_DEVSEL) {
                    g_devsel_wr++;
                    wpu_led_activity();
#if defined(WPU_A2PICO2_SLOT1_ARMED) && WPU_A2PICO2_SLOT1_ARMED
                    wpu_a2pico2_slot1_fast_write(&g_fast, lat.addr12 & 0x0Fu, data);
#else
                    wpu_mmio_write(&g_mmio, lat.addr12 & 0x0Fu, data);
#endif
                }
            }
            restore_interrupts(irq_state);
        }
    }
}

int main(void)
{
    stdio_init_all();
    set_sys_clock_khz(200000, false); /* upstream a2pico_init() clock */

    #if defined(WPU_A2PICO2_SLOT1_ARMED) && WPU_A2PICO2_SLOT1_ARMED
    printf("wpu-rp2350-a2pico2-slot1-armed: Slot 1 DEVSEL-only fast WPU (no boot ROM)\n");
    wpu_a2pico2_slot1_fast_reset(&g_fast);
#else
    printf("wpu-rp2350-a2pico2-slot1: Slot 1 DEVSEL-only WPU (no boot ROM)\n");
#endif
    /* Upstream a2pico2.c: Core 1 owns the bus fabric priority so its
     * SRAM-resident loop is never starved by Core 0 (A2-3643). */
    busctrl_hw->priority = BUSCTRL_BUS_PRIORITY_PROC1_BITS;
    multicore_launch_core1(wpu_core1);

#if defined(WPU_A2PICO2_SLOT1_ARMED) && WPU_A2PICO2_SLOT1_ARMED
    /* Core 0 is the hash worker: spin on the generation-tagged job and
     * sleep only while idle (1 ms poll keeps START->BUSY latency low
     * without ever blocking Core 1's bus service). */
    {
        uint32_t idle_ticks = 0;
        for (;;) {
            if (wpu_a2pico2_slot1_fast_worker_step(&g_fast, 64u) != 0) {
                idle_ticks = 0;
                continue;
            }
            if (idle_ticks == 0u) {
                printf("slot1-wpu alive, armed=1 sm_enabled=%u locked=%u devsel_rd=%lu devsel_wr=%lu resets=%lu enbl_cycles=%lu dropped_late=%lu\n",
                       g_bus.sm_enabled, wpu_bus_safe_locked(&g_safe),
                       (unsigned long)g_devsel_rd,
                       (unsigned long)g_devsel_wr,
                       (unsigned long)g_resets,
                       (unsigned long)g_enbl_cycles,
                       (unsigned long)g_dropped_late);
            }
            if (++idle_ticks >= 5000u)
                idle_ticks = 0u;
            sleep_ms(1);
        }
    }
#else
    for (;;) {
        printf("slot1-wpu alive, armed=0 sm_enabled=%u locked=%u enbl_cycles=%lu dropped_late=%lu\n",
               g_bus.sm_enabled, wpu_bus_safe_locked(&g_safe),
               (unsigned long)g_enbl_cycles,
               (unsigned long)g_dropped_late);
        sleep_ms(5000);
    }
#endif
}
