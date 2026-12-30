/*
 * main.c - Open CoGS RP2350 entry (Phase 1C, A2-4087).
 * Core 0: deterministic bus loop. Core 1: service loop that drains H2C
 * unconditionally, runs the frame parser and W5500 driver, and pushes
 * responses to C2H. All loops are bounded per iteration.
 */
#include "cogs_bsp.h"

#include "pico/multicore.h"
#include "pico/stdlib.h"

static cogs_dev_t g_dev;
static cogs_w5500_t g_w5500;
static cogs_bsp_pio_t g_pio;

#define CORE1_DRAIN_BUDGET 64u
#define CORE1_LINK_POLL_US 100000u

static void core1_service(void)
{
    const cogs_w5500_spi_ops *ops = cogs_bsp_spi0_init();
    static const cogs_w5500_netcfg cfg = {
        .mac = {0x02, 0x00, 0x4F, 0x43, 0x47, 0x53}, /* local-admin "OCGS" */
    };
    int w_ok = cogs_w5500_init(&g_w5500, ops, &cfg) == COGS_W5500_OK;
    absolute_time_t next_link = get_absolute_time();
    uint32_t gen_seen = g_dev.generation;

    for (;;) {
        uint8_t byte;
        unsigned n;
        uint32_t gen = g_dev.generation;
        if (gen != gen_seen) {
            /* Reset/cancel: stale handles die with the old generation. */
            gen_seen = gen;
            if (w_ok) {
                (void)cogs_w5500_reset_recover(&g_w5500);
            }
        }
        cogs_ring_consumer_sync(&g_dev.h2c);
        for (n = 0; n < CORE1_DRAIN_BUDGET &&
                    cogs_ring_pop(&g_dev.h2c, &byte) == COGS_OK;
             n++) {
            enum cogs_parse_event ev = cogs_proto_feed(&g_dev, byte);
            if (ev == COGS_EVENT_FRAME_READY &&
                cogs_proto_service_core_frame(&g_dev) == 0) {
                uint8_t e = COGS_WIRE_ERR_STATE; /* services land in Phase 2 */
                (void)cogs_c2h_push_frame(&g_dev, COGS_OP_ERROR, &e, 1u);
            }
        }
        if (w_ok && time_reached(next_link)) {
            int up = cogs_w5500_link_up(&g_w5500);
            g_dev.link_up = up > 0;
            if (up < 0) {
                w_ok = cogs_w5500_reset_recover(&g_w5500) == COGS_W5500_OK;
            }
            next_link = make_timeout_time_us(CORE1_LINK_POLL_US);
        }
    }
}

int main(void)
{
    cogs_dev_init(&g_dev);
    if (cogs_bsp_pio_init(&g_pio) != 0) {
        for (;;) {
            tight_loop_contents();
        }
    }
    multicore_launch_core1(core1_service);
    cogs_bsp_core0_bus_loop(&g_dev, &g_pio);
    return 0;
}
