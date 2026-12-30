/* chime_bare.c -- the a2emu65 leg of scripts/test-boot-chime.py (A2-1074).
 *
 * The tool's core (apps/maux/chime_core.h), built freestanding and run
 * against a2emu65's 6522/AY model: the test loads a boot command line at
 * $0300 and the raw slot-4 register stream comes from --mb-trace.  The
 * tick is a write to $C0FF, the program-mark address sim.c documents
 * (A2-982), which the same model logs as TICK -- so the trace carries
 * the exact tick grouping the sequence asks for, not just the order of
 * the register writes.  BRK ends the run (a2emu65 halts on it by
 * default), so an escaped program fails on its cycle bound instead of
 * spinning forever.
 */
#include <stdint.h>

#include "chime_core.h"

#define CHIME_TEST_CMDLINE ((const char *)0x0300)
#define CHIME_TEST_MARK    ((volatile uint8_t *)0xC0FF)

void chime_delay_ticks(uint16_t ticks)
{
    while (ticks--)
        *CHIME_TEST_MARK = 1;
}

__attribute__((noreturn, section(".text.start"))) void _start(void)
{
    (void)chime_boot(CHIME_TEST_CMDLINE);
    __asm__ volatile ("brk");
    for (;;)
        ;
}
