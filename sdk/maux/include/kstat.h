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

/* SYS_KSTAT op 0: measured system-wide kernel counters (50 bytes).
 * (op 2 is the live-PID mask and op 3 the hardware capability map, both
 * defined at the end of this header.) */
struct maux_kstat_sys {
    unsigned long ticks;        /* 60 Hz total serviced ticks */
    unsigned long idle_ticks;   /* ticks with K_CURPID == K_IDLE_PID */
    unsigned long kern_ticks;   /* system ticks: K_NOSWITCH or main-context MAIN_IRQ_SHIM (A2-2218) */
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

/* SYS_KSTAT op 2: batched live-slot snapshot (8 bytes, A2-1103).
 * Bit (slot & 7) of bits[slot >> 3] is 1 iff the annex PCB state
 * for that slot is not MAUX_PCB_UNUSED; count is popcount(bits).
 * One call replaces the 48 op-1 calls a process-table scan used to
 * need. Requires the direct kernel's patch 0023; returns -1/ENOSYS
 * on kernels without it, so callers keep the per-slot op-1 scan
 * as their fallback. */
#define MAUX_KSTAT_MASK_BYTES 6
struct maux_kstat_mask {
    unsigned char bits[MAUX_KSTAT_MASK_BYTES];
    unsigned char count;        /* live slots (popcount of bits) */
    unsigned char reserved;
};

int maux_kstat_mask(struct maux_kstat_mask *out);

/* Is slot live in a snapshot? 0 if slot is out of range. A macro:
 * top's scan tests 48 slots per refresh and a call per slot costs
 * more than the bit test it wraps. */
#define maux_kstat_live(m, slot) \
    ((slot) < MAUX_PCB_MAX && \
     ((((m)->bits[(slot) >> 3] >> ((slot) & 7)) & 1) != 0))

/* ---- SYS_KSTAT op 3: boot-discovered hardware capability map (A2-1384) ----
 *
 * One call answers "which coprocessors and expansion capabilities does this
 * machine have, and in which slots", so a tool picks a native 65C02 path or
 * falls back to a clean ENODEV instead of probing the bus itself. The record
 * is what the kernel can PROVE, not what any card claims:
 *
 *   caps      MAUX_CAP_* bits, from live kernel cells and the /lib/drv
 *             micro-driver arena scan (a resident cogs/w5100/nsc image)
 *   banks     probed RamWorks aux banks (maux_kstat_sys.banks_total)
 *   timer     60 Hz timer source (struct maux_tickinfo.mode)
 *   drivers   micro-driver images found in the LC arena
 *   slots[8]  slot class, indexed by slot number. Only a driver that
 *             publishes a mailbox (header+24 -> mailbox[0] = its slot)
 *             can name its slot; the rest stay MAUX_HW_SLOT_NONE.
 *
 * op 3 requires kernel patch 0039; kernels without it return -1/ENOSYS,
 * which is the caller's cue to fall back to a single pass of direct
 * read-only presence probes. */
#define MAUX_CAP_SERIAL   0x01      /* a Super Serial Card answers */
#define MAUX_CAP_MB       0x02      /* Mockingboard VIA is the tick source */
#define MAUX_CAP_RAMWORKS 0x04      /* >= 16 probed aux banks (1 MB+) */
#define MAUX_CAP_COGS     0x08      /* /lib/drv/cogs.drv is resident */
#define MAUX_CAP_W5100    0x10      /* /lib/drv/w5100.drv is resident */
#define MAUX_CAP_NSC      0x20      /* /lib/drv/nsc.drv is resident */
#define MAUX_CAP_WPU      0x40      /* A2-1650: a2pico2-wpu $C0nX MMIO math/CRC window answers (sdk/maux/include/wpu.h) */
#define MAUX_CAP_RESERVED 0x40      /* pre-A2-1650 name for the WPU bit */
#define MAUX_CAP_RESERVED2 0x80

#define MAUX_HW_SLOTS     8
#define MAUX_HW_SLOT_NONE  0
#define MAUX_HW_SLOT_COGS  1
#define MAUX_HW_SLOT_W5100 2
#define MAUX_HW_SLOT_NSC   3
#define MAUX_HW_SLOT_WPU   4      /* A2-1650: wpu-rp2350 MMIO window */
#define MAUX_HW_VER        1

struct maux_kstat_hw {
    unsigned char ver;                  /* MAUX_HW_VER */
    unsigned char caps;                 /* MAUX_CAP_* */
    unsigned char caps_hi;              /* reserved, 0 */
    unsigned char banks;                /* probed aux banks */
    unsigned char timer_mode;           /* tickinfo mode */
    unsigned char drivers;              /* resident micro-driver count */
    unsigned char reserved[2];          /* 0 */
    unsigned char slots[MAUX_HW_SLOTS]; /* slot class by slot number */
};

int maux_kstat_hw(struct maux_kstat_hw *out);

/* Decoders (sdk/maux/common/hwcap.c, pure C: no syscall, host-testable in
 * kstat_hw_host_test.c). Each is a separate library member so a tool that
 * asks one question does not pull in the other two. */
int maux_hw_has(const struct maux_kstat_hw *hw, unsigned cap);
int maux_hw_slot_of(const struct maux_kstat_hw *hw, unsigned cls);
const char *maux_hw_slot_name(unsigned cls);

#endif
