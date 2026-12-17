/* wpu_ring.c — bounded lock-free SPSC byte ring (C11 atomics).
 *
 * Invariants:
 *   - capacity is a power of two, >= WPU_RING_MIN_CAP
 *   - only the producer writes head, only the consumer writes tail
 *   - count = head - tail (mod 2^16), so a full ring is distinguishable
 *     from an empty one as long as capacity < 2^16 (always: u16 indices)
 */
#include "wpu_bsp.h"

static int is_pow2(uint16_t v)
{
    return v != 0u && (v & (uint16_t)(v - 1u)) == 0u;
}

int wpu_ring_init(wpu_ring_t *r, uint8_t *storage, uint16_t cap)
{
    if (r == NULL || storage == NULL)
        return -1;
    if (!is_pow2(cap) || cap < WPU_RING_MIN_CAP)
        return -1;

    r->storage = storage;
    r->mask = (uint16_t)(cap - 1u);
    atomic_store_explicit(&r->head, 0u, memory_order_relaxed);
    atomic_store_explicit(&r->tail, 0u, memory_order_relaxed);
    return 0;
}

void wpu_ring_reset(wpu_ring_t *r)
{
    if (r == NULL || r->storage == NULL)
        return;
    atomic_store_explicit(&r->head, 0u, memory_order_relaxed);
    atomic_store_explicit(&r->tail, 0u, memory_order_relaxed);
}

uint16_t wpu_ring_capacity(const wpu_ring_t *r)
{
    if (r == NULL || r->storage == NULL)
        return 0u;
    return (uint16_t)(r->mask + 1u);
}

uint16_t wpu_ring_count(const wpu_ring_t *r)
{
    uint16_t head, tail;

    if (r == NULL || r->storage == NULL)
        return 0u;
    head = atomic_load_explicit(&r->head, memory_order_acquire);
    tail = atomic_load_explicit(&r->tail, memory_order_acquire);
    return (uint16_t)(head - tail);
}

uint16_t wpu_ring_space(const wpu_ring_t *r)
{
    uint16_t cap = wpu_ring_capacity(r);

    if (cap == 0u)
        return 0u;
    return (uint16_t)(cap - wpu_ring_count(r));
}

uint16_t wpu_ring_write(wpu_ring_t *r, const uint8_t *src, uint16_t n)
{
    uint16_t cap, head, tail, space, i;

    if (r == NULL || r->storage == NULL || src == NULL)
        return 0u;
    cap = wpu_ring_capacity(r);
    head = atomic_load_explicit(&r->head, memory_order_relaxed);
    tail = atomic_load_explicit(&r->tail, memory_order_acquire);
    space = (uint16_t)(cap - (uint16_t)(head - tail));
    if (n > space)
        n = space;

    for (i = 0; i < n; i++)
        r->storage[(uint16_t)(head + i) & r->mask] = src[i];

    /* Release: the consumer must see the bytes when it sees the new head. */
    atomic_store_explicit(&r->head, (uint16_t)(head + n), memory_order_release);
    return n;
}

uint16_t wpu_ring_read(wpu_ring_t *r, uint8_t *dst, uint16_t n)
{
    uint16_t head, tail, count, i;

    if (r == NULL || r->storage == NULL || dst == NULL)
        return 0u;
    tail = atomic_load_explicit(&r->tail, memory_order_relaxed);
    head = atomic_load_explicit(&r->head, memory_order_acquire);
    count = (uint16_t)(head - tail);
    if (n > count)
        n = count;

    for (i = 0; i < n; i++)
        dst[i] = r->storage[(uint16_t)(tail + i) & r->mask];

    /* Release: the producer must not overwrite until we publish the tail. */
    atomic_store_explicit(&r->tail, (uint16_t)(tail + n), memory_order_release);
    return n;
}
