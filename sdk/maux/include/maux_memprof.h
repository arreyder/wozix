/* Opt-in runtime memory profiler for native maux (LLVM-MOS).
 *
 * ZERO overhead in ordinary builds: this header and sdk/maux/llvm-mos/memprof.c
 * are NEVER linked into libmaux.a or production binaries. Compile diagnostic
 * builds with:
 *   sdk/maux/bin/mos-maux-clang ... sdk/maux/llvm-mos/memprof.c \
 *       -Wl,--wrap=malloc -Wl,--wrap=calloc -Wl,--wrap=realloc -Wl,--wrap=free
 *
 * Measures:
 *   - Software stack high-water mark (painted 0xA5 below __stack)
 *   - Hardware stack high-water mark ($0100..$01FF, painted 0x5A under SEI)
 *   - Peak live heap bytes, peak heap span (max_end - __heap_start),
 *     fragmentation overhead (peak_span - peak_live), allocation count,
 *     free count, and allocation failures (NULL returns)
 *   - KSTAT kernel banks, lazy banks, pool banks, OFT entries, and pipes
 *     at startup and exit.
 */
#ifndef _MAUX_MEMPROF_H
#define _MAUX_MEMPROF_H

struct maux_memprof_stats {
    unsigned sw_stack_hwm;      /* bytes used from __stack downward */
    unsigned sw_stack_reserve;  /* configured reserve (default 2048 B) */
    unsigned hw_stack_hwm;      /* bytes used from $01FF downward */
    unsigned heap_start;        /* &__heap_start */
    unsigned heap_usable;       /* __stack - sw_stack_reserve - __heap_start */
    unsigned heap_live;         /* current live requested bytes */
    unsigned heap_peak_live;    /* peak live requested bytes */
    unsigned heap_peak_span;    /* peak (max_end - __heap_start) */
    unsigned alloc_calls;       /* malloc + calloc + realloc */
    unsigned free_calls;        /* free(non-null) */
    unsigned alloc_fails;       /* NULL returns from allocator */
    unsigned slot_overflows;    /* allocations beyond 64-slot tracker */
};

void maux_memprof_snapshot(struct maux_memprof_stats *out);
void maux_memprof_report(int fd);

#endif
