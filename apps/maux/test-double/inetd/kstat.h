/* Host-test double for <kstat.h> for the A2-1325/KSTAT inetd paths. */
#ifndef INETD_BRIDGE_TEST_KSTAT_H
#define INETD_BRIDGE_TEST_KSTAT_H
struct maux_tickinfo {
    unsigned char mode;
    unsigned long ticks;
};
struct maux_kstat_sys {
    unsigned long ticks, idle_ticks, kern_ticks, switches, syscalls;
    unsigned long mli_reads, mli_writes, pipe_reads, pipe_writes;
    unsigned short spawns, forks;
    unsigned char timer_mode, banks_total, banks_free, banks_lazy;
    unsigned char pool_total, pool_free, oft_used, oft_max, pipes_used, pipes_max;
};
int maux_tick(struct maux_tickinfo *out);
int maux_kstat_sys(struct maux_kstat_sys *out);
#endif
