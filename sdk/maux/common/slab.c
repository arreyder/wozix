#include <stdint.h>
#include "slab.h"

#define END_LIST 254
#define IN_USE   255

int maux_slab_init(maux_slab *p, void *arena, size_t bytes,
                   size_t size, size_t alignment)
{
    uintptr_t base = (uintptr_t)arena;
    uintptr_t desc = (uintptr_t)p;
    size_t count;
    unsigned char i;

    /* Check before adding one to size or forming any arena pointers. */
    if (!p || !arena || !size || size >= bytes || !alignment ||
        (alignment & (alignment - 1)) || ((base | size) & (alignment - 1)) ||
        bytes > (uintptr_t)-1 - base)
        return -1;
    if (desc < base ? base - desc < sizeof(*p) : desc - base < bytes)
        return -1;

    count = bytes / (size + 1);
    if (count > END_LIST)
        count = END_LIST;
    p->base = arena;
    p->size = size;
    p->links = p->base + count * size;
    p->capacity = (unsigned char)count;
    p->used = p->peak = p->head = 0;
    for (i = 0; i < count; ++i)
        p->links[i] = i + 1;
    p->links[count - 1] = END_LIST;
    return 0;
}

void *maux_slab_alloc(maux_slab *p)
{
    unsigned char i;
    if (!p || p->head >= p->capacity)
        return NULL;
    i = p->head;
    p->head = p->links[i];
    p->links[i] = IN_USE;
    if (++p->used > p->peak)
        p->peak = p->used;
    return p->base + i * p->size;
}

int maux_slab_free(maux_slab *p, void *block)
{
    uintptr_t addr = (uintptr_t)block;
    size_t offset;
    unsigned char i;
    if (!p || addr < (uintptr_t)p->base || addr >= (uintptr_t)p->links)
        return -1;
    offset = addr - (uintptr_t)p->base;
    i = (unsigned char)(offset / p->size);
    if (i * p->size != offset || p->links[i] != IN_USE)
        return -1;
    p->links[i] = p->head;
    p->head = i;
    --p->used;
    return 0;
}

int maux_slab_stats(const maux_slab *p, maux_slab_info *out)
{
    if (!p || !out)
        return -1;
    out->block_size = p->size;
    out->capacity = p->capacity;
    out->used = p->used;
    out->peak = p->peak;
    return 0;
}
