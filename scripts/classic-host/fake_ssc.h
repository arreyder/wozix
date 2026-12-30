/* A2-876 host tests: a Super Serial Card in slot 2 whose registers are four
 * bytes of memory, written to $A2_REGS when the program exits. */
#define MAUX_SSC_SLOT_H
#include <stdio.h>
#include <stdlib.h>
#include "ssc_core.h"

static unsigned char fake_reg[4];

static void fake_dump(void)
{
    FILE *f = fopen(getenv("A2_REGS"), "w");

    fprintf(f, "%02X %02X %02X %02X\n", fake_reg[0], fake_reg[1],
            fake_reg[2], fake_reg[3]);
    fclose(f);
}
/* A2-1252: the netd/pppnetd holder pid, faked by $A2_HOLDER (the
 * live network daemon's pid; unset/0 = no daemon, free line). */
static int ssc_net_holder(void)
{
    const char *v = getenv("A2_HOLDER");
    return v ? atoi(v) : 0;
}
static int ssc_present(int slot) { return slot == 2; }
static int ssc_find(void) { return 2; }
static volatile unsigned char *ssc_registers(int slot);
static void ssc_write(int slot, unsigned char control, unsigned char command)
{
    volatile unsigned char *reg = ssc_registers(slot);

    reg[3] = control;
    reg[2] = command;
}
static volatile unsigned char *ssc_registers(int slot)
{
    static int up;
    const char *c = getenv("A2_CMD"), *t = getenv("A2_CTL");

    (void)slot;
    if (!up++) {
        fake_reg[0] = 0xAA;     /* data and status: must not be written */
        fake_reg[1] = 0x55;
        fake_reg[2] = (unsigned char)(c ? strtol(c, 0, 16) : 0x02);
        fake_reg[3] = (unsigned char)(t ? strtol(t, 0, 16) : 0x00);
        atexit(fake_dump);
    }
    return fake_reg;
}
