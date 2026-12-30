/*
 * cogs_bsp_pio.c - PIO0 setup for the three cogs_bus.pio programs and
 * the deterministic Core 0 bus loop (no SPI, no network, no blocking
 * calls other than the PIO FIFOs that pace the bus).
 */
#include "cogs_bsp.h"

#include "hardware/gpio.h"
#include "hardware/pio.h"

#include "cogs_bus.pio.h"

#define COGS_SIDE_BASE COGS_GPIO_ADDR_OE /* 26..28: ADDR_OE, DATA_OE, DIR */

_Static_assert(COGS_GPIO_DATA_OE == COGS_SIDE_BASE + 1u &&
                   COGS_GPIO_DATA_DIR == COGS_SIDE_BASE + 2u,
               "side-set pins must be contiguous 26..28");
_Static_assert(COGS_GPIO_RW == COGS_ADDR_FIRST_GPIO + COGS_ADDR_COUNT,
               "address capture reads A0-A11 + R/W as 13 contiguous pins");

static void cogs_pio_common(pio_sm_config *c, unsigned in_count)
{
    sm_config_set_in_pins(c, COGS_ADDR_FIRST_GPIO);
    sm_config_set_in_shift(c, false, false, in_count);
    sm_config_set_out_shift(c, true, false, 32);
    sm_config_set_sideset_pins(c, COGS_SIDE_BASE);
    sm_config_set_jmp_pin(c, COGS_GPIO_ENBL);
}

int cogs_bsp_pio_init(cogs_bsp_pio_t *p)
{
    PIO pio = pio0;
    pio_sm_config c;
    unsigned off_a, off_r, off_w;
    unsigned i;

    if (!pio_can_add_program(pio, &cogs_addr_capture_program) ||
        !pio_can_add_program(pio, &cogs_data_read_program) ||
        !pio_can_add_program(pio, &cogs_data_write_program)) {
        return -1;
    }
    off_a = (unsigned)pio_add_program(pio, &cogs_addr_capture_program);
    off_r = (unsigned)pio_add_program(pio, &cogs_data_read_program);
    off_w = (unsigned)pio_add_program(pio, &cogs_data_write_program);
    p->sm_addr = (unsigned)pio_claim_unused_sm(pio, true);
    p->sm_read = (unsigned)pio_claim_unused_sm(pio, true);
    p->sm_write = (unsigned)pio_claim_unused_sm(pio, true);
    p->enabled = 0;

    /* Inputs: ENBL, A0-A11/D0-D7, R/W. Pins remain inputs here. */
    pio_gpio_init(pio, COGS_GPIO_ENBL);
    for (i = 0; i < COGS_ADDR_COUNT + 1u; i++) {
        pio_gpio_init(pio, COGS_ADDR_FIRST_GPIO + i);
    }

    c = cogs_addr_capture_program_get_default_config(off_a);
    cogs_pio_common(&c, 13);
    pio_sm_init(pio, p->sm_addr, off_a, &c);

    c = cogs_data_read_program_get_default_config(off_r);
    cogs_pio_common(&c, 8);
    sm_config_set_out_pins(&c, COGS_DATA_FIRST_GPIO, COGS_DATA_COUNT);
    pio_sm_init(pio, p->sm_read, off_r, &c);

    c = cogs_data_write_program_get_default_config(off_w);
    cogs_pio_common(&c, 8);
    sm_config_set_jmp_pin(&c, COGS_GPIO_ENBL); /* GPIO 2 late-token guard */
    pio_sm_init(pio, p->sm_write, off_w, &c);

#if COGS_CONTINUITY_VERIFIED
    /* Only with a continuity record: hand OE/DIR to PIO side-set. */
    for (i = 0; i < 3u; i++) {
        pio_gpio_init(pio, COGS_SIDE_BASE + i);
    }
    pio_sm_set_consecutive_pindirs(pio, p->sm_addr, COGS_SIDE_BASE, 3, true);
    pio_set_sm_mask_enabled(pio, (1u << p->sm_addr) | (1u << p->sm_read) |
                                     (1u << p->sm_write),
                            true);
    p->enabled = 1;
#endif
    return 0;
}

void cogs_bsp_core0_bus_loop(cogs_dev_t *dev, const cogs_bsp_pio_t *p)
{
    PIO pio = pio0;
    for (;;) {
        (void)cogs_dev_ack_generation(dev);
        if (!p->enabled || pio_sm_is_rx_fifo_empty(pio, p->sm_addr)) {
            continue;
        }
        uint32_t cap = pio_sm_get(pio, p->sm_addr);
        unsigned offset = (unsigned)(cap & 0xFu);
        bool is_write = ((cap >> COGS_ADDR_COUNT) & 1u) == 0u; /* R/W low */
        if (is_write) {
            pio_sm_put(pio, p->sm_write, 1u);
            uint32_t sample = pio_sm_get_blocking(pio, p->sm_write);
            (void)cogs_bus_write_sample(dev, offset, sample);
        } else {
            pio_sm_put(pio, p->sm_read, cogs_reg_read(dev, offset));
        }
    }
}
