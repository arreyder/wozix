/* chime_core_test.c -- the host leg of scripts/test-boot-chime.py (A2-1074).
 *
 * Builds apps/maux/chime_core.h with a mock 6522/AY and a logging tick,
 * and runs the scenarios the test asserts: a floating slot 4 (the probe
 * must fail before anything is written), a Mockingboard (the whole
 * sequence), and the nochime boot option in every position it can occupy
 * on /boot/cmdline.  The log is the raw register stream on purpose: the
 * test decodes it exactly as it decodes a2emu65's --mb-trace, so the host
 * leg and the 65C02 leg are checked against one description.
 *
 *   cc -I apps/maux -o build/chime-test/host apps/maux/chime_core_test.c
 */
#include <stdint.h>
#include <stdio.h>

#define CHIME_HOST
#include "chime_core.h"

static uint8_t io_regs[16];
static uint8_t io_card;

uint8_t chime_io_read(uint8_t reg)
{
    uint8_t v = io_card ? io_regs[reg] : 0xFF;   /* 0xFF: a floating bus */

    printf("R %02X %02X\n", reg, v);
    return v;
}

void chime_io_write(uint8_t reg, uint8_t val)
{
    printf("W %02X %02X\n", reg, val);
    if (io_card)
        io_regs[reg] = val;
}

void chime_delay_ticks(uint16_t ticks)
{
    printf("T %u\n", ticks);
}

static void scenario(const char *name, int card, const char *cmdline)
{
    int i;

    printf("== %s card=%d cmdline=%s\n", name, card, cmdline);
    for (i = 0; i < 16; i++)
        io_regs[i] = 0;
    io_card = (uint8_t)card;
    (void)chime_boot(cmdline);
}

int main(void)
{
    scenario("absent", 0, "");
    scenario("absent-nochime", 0, "nochime");
    scenario("present", 1, "");
    scenario("present-nochime", 1, "nochime");
    scenario("present-word", 1, "nodrv=ssc nochime timer=auto");
    scenario("present-options", 1, "timer=auto nodrv=all");
    return 0;
}
