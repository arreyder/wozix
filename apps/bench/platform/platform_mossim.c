/* LLVM-MOS mos-sim: cycle counter at $FFF0 (32-bit, write resets).
 * Run with `mos-sim --cmos` so the 65C02 instruction set is emulated. */
#include <stdio.h>
#include <stdlib.h>
#include "platform.h"

#define SIM_CYCLES ((volatile uint8_t *)0xFFF0)

const uint8_t plat_can_paint = 1;
static uint32_t t0;

void plat_init(void) {}
void plat_putc(char c) { putchar(c); }
void plat_nl(void) { putchar('\n'); }
void plat_exit(uint8_t fails) { exit(fails); }

static uint32_t now(void)
{
    return (uint32_t)SIM_CYCLES[0] | ((uint32_t)SIM_CYCLES[1] << 8) |
           ((uint32_t)SIM_CYCLES[2] << 16) | ((uint32_t)SIM_CYCLES[3] << 24);
}

void cyc_start(void) { t0 = now(); }
uint32_t cyc_stop(void) { return now() - t0; }
const char *cyc_source(void) { return "mos-sim"; }

void mbox_begin(uint8_t t) { (void)t; }
void mbox_result(uint8_t k, uint8_t i, uint16_t c, uint32_t y, uint8_t h, uint16_t s)
{
    (void)k; (void)i; (void)c; (void)y; (void)h; (void)s;
}
void mbox_end(uint8_t f) { (void)f; }
void mbox_mark(uint8_t v) { (void)v; }
