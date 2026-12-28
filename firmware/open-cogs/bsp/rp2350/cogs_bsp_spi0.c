/*
 * cogs_bsp_spi0.c - RP2350 SPI0 transport for cogs_w5500 (Core 1 only).
 * Pins from cogs_pinmap.h: CS=GPIO0 (software CS), INT=GPIO1 (input),
 * MOSI=GPIO19, MISO=GPIO20, SCK=GPIO22. W5500 /RST is an RC power-on
 * reset on the carrier (no GPIO), so hw_reset is a bounded settle wait
 * only and the driver falls back to its MR soft reset.
 */
#include "cogs_bsp.h"

#include "hardware/gpio.h"
#include "hardware/spi.h"
#include "pico/time.h"

_Static_assert(COGS_GPIO_W5500_CS == 0u && COGS_GPIO_W5500_INT == 1u &&
                   COGS_GPIO_W5500_MOSI == 19u &&
                   COGS_GPIO_W5500_MISO == 20u &&
                   COGS_GPIO_W5500_SCK == 22u,
               "W5500 SPI0 pin drift vs cogs_pinmap.h");

static int spi0_frame(void *ctx, const uint8_t hdr[3], const uint8_t *tx,
                      uint8_t *rx, uint16_t len)
{
    (void)ctx;
    gpio_put(COGS_GPIO_W5500_CS, 0);
    spi_write_blocking(spi0, hdr, 3);
    if (len != 0u) {
        if (tx != NULL) {
            spi_write_blocking(spi0, tx, len);
        } else if (rx != NULL) {
            spi_read_blocking(spi0, 0x00, rx, len);
        } else {
            gpio_put(COGS_GPIO_W5500_CS, 1);
            return -1;
        }
    }
    gpio_put(COGS_GPIO_W5500_CS, 1);
    return 0;
}

static void spi0_hw_reset(void *ctx)
{
    (void)ctx;
    /* No /RST GPIO: wait out the RC power-on reset (W5500 needs >=1 ms
     * after reset release for PLL lock). Bounded, never toggles a pin. */
    sleep_ms(2);
}

static void spi0_delay_us(void *ctx, uint32_t us)
{
    (void)ctx;
    busy_wait_us_32(us);
}

static const cogs_w5500_spi_ops spi0_ops = {
    .ctx = NULL,
    .frame = spi0_frame,
    .hw_reset = spi0_hw_reset,
    .delay_us = spi0_delay_us,
};

const cogs_w5500_spi_ops *cogs_bsp_spi0_init(void)
{
    spi_init(spi0, COGS_BSP_SPI_HZ);
    spi_set_format(spi0, 8, SPI_CPOL_0, SPI_CPHA_0, SPI_MSB_FIRST);
    gpio_set_function(COGS_GPIO_W5500_MOSI, GPIO_FUNC_SPI);
    gpio_set_function(COGS_GPIO_W5500_MISO, GPIO_FUNC_SPI);
    gpio_set_function(COGS_GPIO_W5500_SCK, GPIO_FUNC_SPI);
    gpio_init(COGS_GPIO_W5500_CS);
    gpio_put(COGS_GPIO_W5500_CS, 1);
    gpio_set_dir(COGS_GPIO_W5500_CS, GPIO_OUT);
    gpio_init(COGS_GPIO_W5500_INT);
    gpio_set_dir(COGS_GPIO_W5500_INT, GPIO_IN);
    gpio_pull_up(COGS_GPIO_W5500_INT);
    return &spi0_ops;
}
