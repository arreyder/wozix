/*
 * opencogs_probe65.c - standalone no-kernel 65C02 Open CoGS probe.
 * Links the unmodified portable client core with a slot-6 memory-mapped
 * Layer-2 adapter ($C0E0-$C0EF). Results land at $0300 for the
 * emulator oracle:
 *   $0300 probe rc (int8)   $0301 VERSION   $0302 SYNC
 *   $0303 caps-query rc     $0304 $A5 done marker
 * Build: mos-apple2-clang -Os -I../include opencogs_probe65.c
 *        ../src/opencogs_client.c -o probe65
 */
#include "opencogs_client.h"

#ifndef OPENCOGS_SLOT
#define OPENCOGS_SLOT 6
#endif
#define IOBASE ((volatile uint8_t *)(0xC080u + (OPENCOGS_SLOT << 4)))
#define RESULT ((volatile uint8_t *)0x0300u)

static uint32_t ticks;

static uint8_t slot_read(void *ctx, uint8_t reg)
{
    (void)ctx;
    return IOBASE[reg & 0x0Fu];
}

static void slot_write(void *ctx, uint8_t reg, uint8_t val)
{
    (void)ctx;
    IOBASE[reg & 0x0Fu] = val;
}

static uint32_t slot_now(void *ctx)
{
    (void)ctx;
    return ++ticks; /* poll-count clock; a real adapter reads a timer */
}

static const opencogs_bus_ops_t slot_ops = {slot_read, slot_write, slot_now,
                                            NULL};

int main(void)
{
    opencogs_client_t cl;
    int rc;
    opencogs_init(&cl, &slot_ops, 0);
    rc = opencogs_probe(&cl);
    RESULT[0] = (uint8_t)rc;
    RESULT[1] = cl.version;
    RESULT[2] = cl.sync;
    RESULT[3] = (uint8_t)opencogs_query_caps(&cl, 64u);
    RESULT[4] = 0xA5u;
    for (;;) {
    }
}
