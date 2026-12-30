/* ssc_slot.h -- find the Super Serial Card from userland (A2-876). Target
 * only: these are I/O space reads. Slot ROM reads have no effect on the
 * card; slot 3 is skipped because reading it on a //e maps the internal
 * ROM into $C800. */
#ifndef MAUX_SSC_SLOT_H
#define MAUX_SSC_SLOT_H

#include <kstat.h>
#include <unistd.h>

#include "pgrep_core.h"
#include "ssc_core.h"

/* Pid of a live netd/pppnetd process, or 0 (A2-1252). Ownership is a
 * process question, answered by scanning the process table the way
 * pgrep does (SYS_PSTAT): the kernel line lock behind NETOP_STATS
 * only covers one transaction at a time (netd locks per frame), and
 * the 6551 RX-IRQ bit is on whenever the kernel ttyS0 driver has
 * read the line -- neither proves a daemon is, or is not, running. */
static int ssc_net_holder(void)
{
    struct maux_pstat st;
    char cmd[64], name[16];
    int i, me = (int)getpid();

    for (i = 0; i < MAUX_PCB_MAX; i++) {
        if (maux_pstat((unsigned char)i, &st) < 0 ||
            st.state == MAUX_PCB_UNUSED)
            continue;
        if ((int)st.pid == me)
            continue;
        if (maux_pstat_cmd((unsigned char)i, cmd, sizeof cmd) < 0)
            continue;
        pg_name(cmd, name, sizeof name);
        if (!strcmp(name, "netd") || !strcmp(name, "pppnetd"))
            return st.pid;
    }
    return 0;
}

/* Is the card in `slot` a Super Serial Card? Never program one that is not:
 * these addresses are some other card's switches. */
static int ssc_present(int slot)
{
    volatile unsigned char *rom;

    if (slot < 1 || slot > 7 || slot == 3)
        return 0;
    rom = (volatile unsigned char *)(0xC000u + ((unsigned)slot << 8));
    return ssc_rom_matches(rom[0x05], rom[0x07], rom[0x0B], rom[0x0C]);
}

static int ssc_find(void)
{
    static const unsigned char order[6] = { 2, 1, 4, 5, 6, 7 };
    unsigned char i;

    for (i = 0; i < 6; i++)
        if (ssc_present(order[i]))
            return order[i];
    return 0;
}

/* Control, then command, each by an absolute STA. In assembly because the
 * compiler turns constant addresses into an indexed or pointer store, and an
 * indexed store reads the address first -- fatal on the data register. */
#define SSC_STA(addr, v) __asm__ volatile("sta " addr :: "a"(v))
#define SSC_SLOT_WRITE(n, ctl, cmd)             \
    case n:                                     \
        SSC_STA(ctl, control);                  \
        SSC_STA(cmd, command);                  \
        break
static void ssc_write(int slot, unsigned char control, unsigned char command)
{
    switch (slot) {
    SSC_SLOT_WRITE(1, "$c09b", "$c09a");
    SSC_SLOT_WRITE(2, "$c0ab", "$c0aa");
    SSC_SLOT_WRITE(4, "$c0cb", "$c0ca");
    SSC_SLOT_WRITE(5, "$c0db", "$c0da");
    SSC_SLOT_WRITE(6, "$c0eb", "$c0ea");
    SSC_SLOT_WRITE(7, "$c0fb", "$c0fa");
    }
}

/* $C088 + slot*16: the card's data register. For reading +2 and +3. */
static volatile unsigned char *ssc_registers(int slot)
{
    return (volatile unsigned char *)(0xC088u + ((unsigned)slot << 4));
}

#endif
