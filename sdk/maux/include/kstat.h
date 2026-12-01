/* maux SDK: kernel process, terminal, device and resource accounting wrappers.
 * SYS_PSTAT, SYS_TICK, SYS_TTYGEO, SYS_DEVLIST and SYS_VROOT work on stock
 * maux 1.0; SYS_KSTAT (call 29) requires local kernel patch 0008 and returns
 * -1/ENOSYS on kernels without it. */
#ifndef _MAUX_KSTAT_H
#define _MAUX_KSTAT_H

#define MAUX_PCB_MAX      48
#define MAUX_PCB_UNUSED   0
#define MAUX_PCB_RUNNABLE 1
#define MAUX_PCB_RUNNING  2
#define MAUX_PCB_BLOCKED  3
#define MAUX_PCB_ZOMBIE   4
#define MAUX_PCB_STOPPED  5

struct maux_pstat {
    unsigned char pid;
    unsigned char state;
    unsigned char wchan;
    unsigned char bank;
    unsigned char parent;
    unsigned char exitstat;
};

struct maux_tickinfo {
    unsigned char mode;         /* 0=unprobed, 1=mouse, 2=MB VIA, 3=coop */
    unsigned long ticks;        /* 60 Hz counter */
};

struct maux_ttygeo {
    unsigned char cols;
    unsigned char rows;
    unsigned char flags;
    unsigned char extra;
};

/* SYS_KSTAT op 0: measured system-wide kernel counters (48 bytes). */
struct maux_kstat_sys {
    unsigned long ticks;        /* 60 Hz total serviced ticks */
    unsigned long idle_ticks;   /* ticks with K_CURPID == K_IDLE_PID */
    unsigned long kern_ticks;   /* ticks with K_NOSWITCH != 0 */
    unsigned long switches;     /* total SCH_SWITCH completions */
    unsigned long syscalls;     /* total syscall entries */
    unsigned long mli_reads;    /* ProDOS MLI READ calls */
    unsigned long mli_writes;   /* ProDOS MLI WRITE calls */
    unsigned long pipe_reads;   /* pipe READ operations */
    unsigned long pipe_writes;  /* pipe WRITE operations */
    unsigned short spawns;      /* successful SYS_SPAWN calls */
    unsigned short forks;       /* successful SYS_FORK calls */
    unsigned char timer_mode;   /* K_TIMER_MODE */
    unsigned char banks_total;  /* probed distinct aux banks (incl. bank 0) */
    unsigned char banks_free;   /* PRC_FREE_CNT */
    unsigned char banks_lazy;   /* LZ_HELD count (reusable cache banks) */
    unsigned char pool_total;   /* SYS_POOL banks total */
    unsigned char pool_free;    /* SYS_POOL banks free */
    unsigned char oft_used;     /* active OFT entries */
    unsigned char oft_max;      /* OFT_COUNT */
    unsigned char pipes_used;   /* active pipes */
    unsigned char pipes_max;    /* PIPE_COUNT */
};

/* SYS_KSTAT op 1: measured per-PID stats (12 bytes). */
struct maux_kstat_proc {
    unsigned char pid;
    unsigned char state;
    unsigned char bank;
    unsigned char parent;
    unsigned char wchan;
    unsigned char brk_pages;    /* PCB_BRK (0 = unset) */
    unsigned char open_fds;     /* count of open fds in 0..7 */
    unsigned char reserved;
    unsigned long cpu_ticks;    /* measured 60 Hz ticks billed to this PID */
};

int maux_pstat(unsigned char slot, struct maux_pstat *out);
int maux_pstat_cmd(unsigned char slot, char *buf, unsigned buflen);
int maux_tick(struct maux_tickinfo *out);
int maux_ttygeo(int fd, struct maux_ttygeo *out);
int maux_devlist(unsigned char *buf, unsigned maxn);
int maux_kstat_sys(struct maux_kstat_sys *out);
int maux_kstat_proc(unsigned char slot, struct maux_kstat_proc *out);

#endif
