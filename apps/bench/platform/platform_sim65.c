/* cc65 sim65 (sim65c02 target): exact cycle counts from the sim65
 * "counter" peripheral at $FFC0. */
#include <stdio.h>
#include <stdlib.h>
#include <sim65.h>
#include "platform.h"

const uint8_t plat_can_paint = 1;
static uint32_t t0;

void plat_init(void) {}
void plat_putc(char c) { putchar(c); }
void plat_nl(void) { putchar('\n'); }
void plat_exit(uint8_t fails) { exit(fails); }

static uint32_t now(void)
{
    peripherals.counter.select = COUNTER_SELECT_CLOCKCYCLE_COUNTER;
    peripherals.counter.latch = 0;
    return peripherals.counter.value32[0];
}

void cyc_start(void) { t0 = now(); }
uint32_t cyc_stop(void) { return now() - t0; }
const char *cyc_source(void) { return "sim65"; }

void mbox_begin(uint8_t t) { (void)t; }
void mbox_result(uint8_t k, uint8_t i, uint16_t c, uint32_t y, uint8_t h, uint16_t s)
{
    (void)k; (void)i; (void)c; (void)y; (void)h; (void)s;
}
void mbox_end(uint8_t f) { (void)f; }
void mbox_mark(uint8_t v) { (void)v; }
