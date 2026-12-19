#ifndef MAUX_SLAB_H
#define MAUX_SLAB_H

#include <stddef.h>

/* Caller owns a separate descriptor and a contiguous writable arena in
 * one mapping. Serialize access, including from signal/interrupt handlers.
 * Initialize once before use. Reinitializing invalidates all references.
 * Arena layout: N blocks followed by N private link bytes (N <= 254).
 * Request bytes = N * (size + 1). Base and size must be multiples of
 * alignment (a power of two). Remaining tail bytes are unused.
 * Init/free/stats return 0 on success and -1 without changes on error.
 * Alloc returns NULL on exhaustion. Payload bytes are never cleared.
 * Free requires the exact live address. As with malloc, a stale pointer
 * cannot be distinguished once the block has been reissued. */
typedef struct {
    unsigned char *base, *links;
    size_t size;
    unsigned char capacity, head, used, peak;
} maux_slab;

typedef struct {
    size_t block_size;
    unsigned char capacity, used, peak;
} maux_slab_info;

int maux_slab_init(maux_slab *pool, void *arena, size_t bytes,
                   size_t size, size_t alignment);
void *maux_slab_alloc(maux_slab *pool);
int maux_slab_free(maux_slab *pool, void *block);
int maux_slab_stats(const maux_slab *pool, maux_slab_info *out);

#endif
