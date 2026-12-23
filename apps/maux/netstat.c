/* netstat -- read-only network transport and local IPC status for maux
 *   netstat [-s]
 * Queries the existing SYS_NET (call 28, patch 0005) read-only operations
 * NETOP_STATS and NETOP_AVAIL plus SYS_KSTAT (patch 0008) IPC pipe stats.
 * Does not initialize, lock, or alter the network stack.
 *
 * A2-1546: adds -h/--help and the W5100 chip-socket summary. Presence and
 * slot come from the SYS_KSTAT op-3 hardware map (patch 0039); the four
 * sockets' mode, status, local port and peer are read through the chip's
 * indirect registers exactly as w5100ctl does: interrupts are masked, MR
 * and the address pair are saved and put back, and no register is written
 * beyond that. A machine without op 3, without the driver, or without the
 * chip degrades to one explanatory line, never an error. */
#include "cli_help.h"
#include "netstat_core.h"
#include <errno.h>
#include <kstat.h>
#include <maux.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define SYS_NET_CALL  28
#define NETOP_AVAIL   1
#define NETOP_STATS   5

/* ---- W5100 chip sockets -------------------------------------------------
 * The Uthernet II is a WIZnet W5100 behind four slot registers: MR (mode),
 * the indirect address pair and DR (data). Constant-address access only:
 * an indexed store to a data port can perform a dummy read and advance the
 * chip's pointer (w5100ctl's rule, copied here). */
#define REG(a) (*(volatile unsigned char *)(a))
#define RDCASE(s,b) case s: switch(reg) { \
    case 0:return REG(b); case 1:return REG((b)+1); \
    case 2:return REG((b)+2); default:return REG((b)+3); }
/* Socket register blocks start at $0400 + $100*n on the W5100 (socket
 * page base 4, as in os/maux/direct/drv/w5100.s sockpage = 4 + n);
 * pages $0000-$03FF are the common registers and reserved space. */
#define W5100_SOCK_PAGE_BASE 4

#define STORE(a) __asm__ volatile("sta " a :: "a"(v) : "memory")
#define WRCASE(s,a,b,c,d) case s: switch(reg) { \
    case 0:STORE(a);break; case 1:STORE(b);break; \
    case 2:STORE(c);break; default:STORE(d);break; } break

static unsigned char rd(unsigned char slot, unsigned char reg)
{
    switch (slot) {
    RDCASE(1,0xC094) RDCASE(2,0xC0A4) RDCASE(3,0xC0B4) RDCASE(4,0xC0C4)
    RDCASE(5,0xC0D4) RDCASE(6,0xC0E4) RDCASE(7,0xC0F4)
    default:return 0;
    }
}

static __attribute__((noinline)) void wr(unsigned char slot, unsigned char reg,
                                         unsigned char v)
{
    switch (slot) {
    WRCASE(1,"$C094","$C095","$C096","$C097");
    WRCASE(2,"$C0A4","$C0A5","$C0A6","$C0A7");
    WRCASE(3,"$C0B4","$C0B5","$C0B6","$C0B7");
    WRCASE(4,"$C0C4","$C0C5","$C0C6","$C0C7");
    WRCASE(5,"$C0D4","$C0D5","$C0D6","$C0D7");
    WRCASE(6,"$C0E4","$C0E5","$C0E6","$C0E7");
    WRCASE(7,"$C0F4","$C0F5","$C0F6","$C0F7");
    }
}

/* Snapshot all four sockets' register blocks through the indirect bus.
 * Returns -1 for a slot that cannot hold the chip. */
static int w5100_snapshot(unsigned char slot, unsigned char out[NS_SOCKETS][NS_SNAP])
{
    unsigned char flags, mr, hi, lo, s, i;

    if (slot < 1 || slot > 7)
        return -1;
    /* The driver and this tool share MR and the address pair; the kernel is
     * cooperative, so masking interrupts keeps another task's socket call
     * from entering it between the save and the restore. */
    __asm__ volatile("php\n\tpla\n\tsei" : "=a"(flags) :: "cc", "memory");
    mr = rd(slot, 0) & 0x7f;
    hi = rd(slot, 1);
    lo = rd(slot, 2);
    wr(slot, 0, 3);                 /* indirect bus, address auto-increment */
    for (s = 0; s < NS_SOCKETS; s++) {
        wr(slot, 1, W5100_SOCK_PAGE_BASE + s);  /* $0400 + $100*s */
        wr(slot, 2, 0);
        for (i = 0; i < NS_SNAP; i++)
            out[s][i] = rd(slot, 3);
    }
    wr(slot, 1, hi);
    wr(slot, 2, lo);
    wr(slot, 0, mr);
    __asm__ volatile("pha\n\tplp" :: "a"(flags) : "cc", "memory");
    return 0;
}

static void chip_sockets(void)
{
    struct maux_kstat_hw hw;
    unsigned char snap[NS_SOCKETS][NS_SNAP];
    unsigned char i;
    int slot;

    if (maux_kstat_hw(&hw) != 0) {
        printf("\n%s\n", netstat_chip_absent(NS_ABSENT_NO_OP));
        return;
    }
    if (!maux_hw_has(&hw, MAUX_CAP_W5100)) {
        printf("\n%s\n", netstat_chip_absent(NS_ABSENT_NO_CHIP));
        return;
    }
    slot = maux_hw_slot_of(&hw, MAUX_HW_SLOT_W5100);
    if (slot < 1 || slot > 7) {
        printf("\n%s\n", netstat_chip_absent(NS_ABSENT_NO_SLOT));
        return;
    }
    printf("\nW5100 chip sockets (slot %d):\n", slot);
    if (w5100_snapshot((unsigned char)slot, snap) != 0) {
        puts("  snapshot failed");
        return;
    }
    for (i = 0; i < NS_SOCKETS; i++) {
        char line[64];

        puts(netstat_fmt_sock(i, snap[i], line, sizeof line));
    }
}

int main(int argc, char *argv[])
{
    if (cli_help(argc, argv, CLI_H_PLAIN)) {
        fprintf(stderr,
                "usage: netstat [-s]\n"
                "  -s  summary only: skip the local IPC section\n");
        return 0;
    }
    unsigned char parm[6];
    unsigned char st[7];
    unsigned char e;
    struct maux_kstat_sys ks;
    int summary_only = 0, c;

    while ((c = getopt(argc, argv, "s")) != -1) {
        switch (c) {
        case 's': summary_only = 1; break;
        default:
            fprintf(stderr, "usage: netstat [-s]\n");
            return 1;
        }
    }

    puts("Network transport (SYS_NET / 6551 SSC coprocessor link):");
    memset(parm, 0, sizeof parm);
    memset(st, 0, sizeof st);
    parm[0] = NETOP_STATS;
    parm[2] = (unsigned char)(unsigned)st;
    parm[3] = (unsigned)st >> 8;
    e = maux_syscall(SYS_NET_CALL, parm);
    if (e == 0xE1) {
        puts("  status: inactive (no SSC initialized via NETOP_INIT)");
    } else if (e != 0) {
        printf("  status: unavailable (kernel error 0x%02X)\n", (unsigned)e);
    } else {
        unsigned irqs = st[0] | ((unsigned)st[1] << 8);
        unsigned overruns = st[2] | ((unsigned)st[3] << 8);
        unsigned drops = st[4] | ((unsigned)st[5] << 8);
        unsigned holder = st[6];
        unsigned avail = 0;
        unsigned r;
        char cmd[32];

        memset(parm, 0, sizeof parm);
        parm[0] = NETOP_AVAIL;
        r = maux_syscall_a(SYS_NET_CALL, parm);
        if ((r & 0x100) == 0)
            avail = r & 0xFF;

        printf("  irqs: %u  rx_ring_avail: %u B  overruns: %u  drops: %u\n",
               irqs, avail, overruns, drops);
        if (holder != 0) {
            maux_pstat_cmd((unsigned char)holder, cmd, sizeof cmd);
            printf("  line_lock: held by pid %u (%s)\n", holder, cmd);
        } else {
            puts("  line_lock: free (idle)");
        }
    }

    chip_sockets();

    if (!summary_only) {
        puts("\nLocal IPC (kernel ring pipes):");
        if (maux_kstat_sys(&ks) == 0) {
            printf("  active pipes: %u / %u  (reads: %lu, writes: %lu)\n",
                   (unsigned)ks.pipes_used, (unsigned)ks.pipes_max,
                   ks.pipe_reads, ks.pipe_writes);
            printf("  open files:   %u / %u  (spawns: %u, forks: %u)\n",
                   (unsigned)ks.oft_used, (unsigned)ks.oft_max,
                   (unsigned)ks.spawns, (unsigned)ks.forks);
        } else {
            puts("  SYS_KSTAT unavailable");
        }
    }
    return 0;
}
