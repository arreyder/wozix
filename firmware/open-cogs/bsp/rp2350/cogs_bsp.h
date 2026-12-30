/*
 * cogs_bsp.h - Open CoGS RP2350 board support (Phase 1C, A2-4087).
 * Pico SDK only; never compiled by the host test build.
 */
#ifndef COGS_BSP_H
#define COGS_BSP_H

#include <stdint.h>

#include "cogs_proto.h"
#include "cogs_w5500.h"

/* SPI0 at 24 MHz, mode 0, on the cogs_pinmap.h W5500 pins. */
#define COGS_BSP_SPI_HZ 24000000u

/* Bus PIO is configured but its state machines stay disabled and the
 * transceiver OE/DIR pins stay inputs until an unpowered DMM continuity
 * record exists (cogs_pinmap.h ELECTRICAL BOUNDARY). Bench builds that
 * have that record pass -DCOGS_CONTINUITY_VERIFIED=1. */
#ifndef COGS_CONTINUITY_VERIFIED
#define COGS_CONTINUITY_VERIFIED 0
#endif

typedef struct {
    unsigned sm_addr;
    unsigned sm_read;
    unsigned sm_write;
    int enabled; /* state machines running */
} cogs_bsp_pio_t;

const cogs_w5500_spi_ops *cogs_bsp_spi0_init(void);
int cogs_bsp_pio_init(cogs_bsp_pio_t *pio);
void cogs_bsp_core0_bus_loop(cogs_dev_t *dev, const cogs_bsp_pio_t *pio);

#endif /* COGS_BSP_H */
