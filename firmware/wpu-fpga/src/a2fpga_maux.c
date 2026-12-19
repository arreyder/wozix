/*
 * a2fpga_maux.c — maux userland transport for the A2FPGA SDK (A2-1679).
 * See include/a2fpga_maux.h and the softswitch rule in a2fpga_sdk.h.
 */
#include "a2fpga_maux.h"

#include "a2fpga_bulkio.h" /* A2F_BULKIO_SW_RAMRD_* / RAMWRT_* */

#include <stdlib.h>        /* getenv */

uint8_t a2f_maux_peek(uint16_t addr)
{
    return *(volatile uint8_t *)addr;
}

void a2f_maux_poke(uint16_t addr, uint8_t value)
{
    *(volatile uint8_t *)addr = value;
}

/* Direct 65C02 bus access.  RAMRD/RAMWRT writes are dropped: the process
 * lives in aux RAM, and letting the SDK switch to main would redirect its
 * own instruction fetch. */
static uint8_t maux_read(void *ctx, uint16_t addr)
{
    (void)ctx;
    return a2f_maux_peek(addr);
}

static void maux_write(void *ctx, uint16_t addr, uint8_t value)
{
    (void)ctx;
    if (addr == A2F_BULKIO_SW_RAMRD_OFF || addr == A2F_BULKIO_SW_RAMRD_ON ||
        addr == A2F_BULKIO_SW_RAMWRT_OFF || addr == A2F_BULKIO_SW_RAMWRT_ON) {
        return;
    }
    a2f_maux_poke(addr, value);
}

static const char *maux_getenv(void *ctx, const char *name)
{
    (void)ctx;
    return getenv(name);
}

void a2f_maux_io_init(a2f_sdk_io_t *io)
{
    io->ctx = 0;
    io->read = maux_read;
    io->write = maux_write;
    io->getenv = maux_getenv;
}

int a2f_maux_sdk_init(a2f_sdk_t *s, a2f_sdk_io_t *io)
{
    a2f_maux_io_init(io);
    return a2f_sdk_init(s, io);
}
