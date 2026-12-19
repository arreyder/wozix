/* netstat -- read-only network transport and local IPC status for maux
 *   netstat [-s]
 * Queries the existing SYS_NET (call 28, patch 0005) read-only operations
 * NETOP_STATS and NETOP_AVAIL plus SYS_KSTAT (patch 0008) IPC pipe stats.
 * Does not initialize, lock, or alter the network stack. */
#include <errno.h>
#include <kstat.h>
#include <maux.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define SYS_NET_CALL  28
#define NETOP_AVAIL   1
#define NETOP_STATS   5

int main(int argc, char *argv[])
{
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
