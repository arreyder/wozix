/* Host-test double for <kstat.h> (A2-640). Mirrors
 * sdk/maux/include/kstat.h @ 0bfb4e0 with exact-width types: on the
 * 6502 target `unsigned long` is 32 bits, so the double uses uint32_t /
 * uint16_t / uint8_t. iotop.c only narrows these into obs_* structs, so
 * in-range behaviour is identical; the double exists because the real
 * SDK headers (notably <unistd.h>) cannot coexist with host libc.
 */
#ifndef IOTOP_TEST_KSTAT_H
#define IOTOP_TEST_KSTAT_H

#include <stdint.h>

#define MAUX_PCB_MAX      48
#define MAUX_PCB_UNUSED   0

struct maux_kstat_sys {
    uint32_t ticks;
    uint32_t idle_ticks;
    uint32_t kern_ticks;
    uint32_t switches;
    uint32_t syscalls;
    uint32_t mli_reads;
    uint32_t mli_writes;
    uint32_t pipe_reads;
    uint32_t pipe_writes;
    uint16_t spawns;
    uint16_t forks;
    uint8_t timer_mode;
    uint8_t banks_total;
    uint8_t banks_free;
    uint8_t banks_lazy;
    uint8_t pool_total;
    uint8_t pool_free;
    uint8_t oft_used;
    uint8_t oft_max;
    uint8_t pipes_used;
    uint8_t pipes_max;
};

struct maux_kstat_proc {
    uint8_t pid;
    uint8_t state;
    uint8_t bank;
    uint8_t parent;
    uint8_t wchan;
    uint8_t brk_pages;
    uint8_t open_fds;
    uint8_t reserved;
    uint32_t cpu_ticks;
};

int maux_kstat_sys(struct maux_kstat_sys *out);
int maux_kstat_proc(unsigned char slot, struct maux_kstat_proc *out);

/* A2-1103 (mirrors sdk/maux/include/kstat.h): op 2 batched scan. */
#define MAUX_KSTAT_MASK_BYTES 6
struct maux_kstat_mask {
    uint8_t bits[MAUX_KSTAT_MASK_BYTES];
    uint8_t count;
    uint8_t reserved;
};

int maux_kstat_mask(struct maux_kstat_mask *out);

#define maux_kstat_live(m, slot) \
    ((slot) < MAUX_PCB_MAX && \
     ((((m)->bits[(slot) >> 3] >> ((slot) & 7)) & 1) != 0))

#endif
