/* Host oracle build (gcc/clang): computes the expected checksums. */
#include <stdio.h>
#include <stdlib.h>
#include "platform.h"

const uint8_t plat_can_paint = 0;

void plat_init(void) {}
void plat_putc(char c) { putchar(c); }
void plat_nl(void) { putchar('\n'); }
void plat_exit(uint8_t fails) { exit(fails); }
void cyc_start(void) {}
uint32_t cyc_stop(void) { return CYC_NA; }
const char *cyc_source(void) { return "none"; }
uint8_t hw_sp(void) { return 0; }
uint8_t *sw_sp(void) { return 0; }
void mbox_begin(uint8_t t) { (void)t; }
void mbox_result(uint8_t k, uint8_t i, uint16_t c, uint32_t y, uint8_t h, uint16_t s)
{
    (void)k; (void)i; (void)c; (void)y; (void)h; (void)s;
}
void mbox_end(uint8_t f) { (void)f; }
void mbox_mark(uint8_t v) { (void)v; }
