/* wpu_res_store.c - GH #102 Slice 1: bounded, persistent, owner-scoped
 * Core-0 WPU resource handle store (A2-4167).
 *
 * Pure C11, no dynamic allocation, no stdio/POSIX dependencies.
 * See include/wpu_res_store.h for the ABI and error semantics.
 */
#include "wpu_res_store.h"

#include <string.h>

_Static_assert(WPU_RES_MAX_HANDLES <= (1u << WPU_RES_SLOT_BITS),
               "handle slot field too small");
_Static_assert(WPU_RES_SLOT_BITS + WPU_RES_EPOCH_BITS +
                   WPU_RES_GEN_BITS == 32u,
               "handle packing must fill exactly 32 bits");
_Static_assert((WPU_RES_POOL_ALIGN & (WPU_RES_POOL_ALIGN - 1u)) == 0u,
               "pool alignment must be a power of two");

/* Volatile byte scrub: the compiler is not permitted to elide these
 * stores, so freed/cancelled/reset payload bytes leave zero remanence. */
static void res_scrub(void *p, size_t n)
{
    volatile uint8_t *v;

    if (p == NULL || n == 0u)
        return;
    v = (volatile uint8_t *)p;
    while (n > 0u) {
        *v++ = 0u;
        n--;
    }
}

static uint16_t res_next_generation(uint16_t gen, uint32_t *wraps)
{
    if (gen == (uint16_t)WPU_RES_GEN_MASK) {
        (*wraps)++;
        return 1u;
    }
    return (uint16_t)(gen + 1u);
}

static uint32_t res_next_epoch(uint32_t epoch, uint32_t *wraps)
{
    if (epoch == 0u || epoch >= WPU_RES_EPOCH_MASK) {
        (*wraps)++;
        return 1u;
    }
    return epoch + 1u;
}

static int res_config_valid(const wpu_res_config_t *cfg)
{
    if (cfg->max_handles == 0u || cfg->max_handles > WPU_RES_MAX_HANDLES)
        return 0;
    if (cfg->max_owners == 0u || cfg->max_owners > WPU_RES_MAX_OWNERS)
        return 0;
    if (cfg->max_pool_bytes == 0u ||
        cfg->max_pool_bytes > WPU_RES_MAX_POOL_BYTES)
        return 0;
    if (cfg->max_owner_bytes == 0u ||
        cfg->max_owner_bytes > WPU_RES_MAX_POOL_BYTES)
        return 0;
    if (cfg->max_owner_handles == 0u ||
        cfg->max_owner_handles > cfg->max_handles)
        return 0;
    if (cfg->max_alloc_bytes == 0u ||
        cfg->max_alloc_bytes > WPU_RES_MAX_POOL_BYTES)
        return 0;
    return 1;
}

static int res_store_valid(const wpu_res_store_t *store)
{
    return store != NULL && store->pool != NULL &&
           store->pool_bytes != 0u && store->pool_cap_bytes <= store->pool_bytes &&
           store->cfg.max_handles != 0u && store->cfg.max_owners != 0u;
}

static int res_owner_index(const wpu_res_store_t *store, uint32_t owner_id)
{
    uint32_t i;

    for (i = 0u; i < store->cfg.max_owners; i++) {
        if (store->owners[i].owner_id == owner_id)
            return (int)i;
    }
    return -1;
}

static void res_slot_clear_inactive(wpu_res_slot_t *slot)
{
    uint16_t generation = slot->generation;

    res_scrub(slot, sizeof *slot);
    slot->generation = generation;
}

/* Compact all active payloads toward offset 0 in deterministic ascending
 * offset order, then scrub every byte in [new_used, old_used).  The caller
 * must already have scrubbed every freed slot's old payload.  Bytes above
 * old_used are kept zero by the init/alloc/free/reap/reset invariants. */
static void res_compact(wpu_res_store_t *store, uint32_t old_used)
{
    uint8_t moved[WPU_RES_MAX_HANDLES];
    uint32_t remaining = 0u;
    uint32_t cursor = 0u;
    uint32_t i;

    for (i = 0u; i < store->cfg.max_handles; i++) {
        moved[i] = 0u;
        if (store->slots[i].active)
            remaining++;
    }
    while (remaining > 0u) {
        uint32_t best = WPU_RES_MAX_HANDLES;
        uint32_t best_off = UINT32_MAX;

        for (i = 0u; i < store->cfg.max_handles; i++) {
            if (store->slots[i].active != 0u && moved[i] == 0u &&
                store->slots[i].offset < best_off) {
                best_off = store->slots[i].offset;
                best = i;
            }
        }
        if (best == WPU_RES_MAX_HANDLES)
            break; /* defensive: metadata corruption */
        if (store->slots[best].offset != cursor) {
            memmove(store->pool + cursor,
                    store->pool + store->slots[best].offset,
                    (size_t)store->slots[best].size);
        }
        store->slots[best].offset = cursor;
        cursor += store->slots[best].size;
        moved[best] = 1u;
        remaining--;
    }
    if (old_used > cursor)
        res_scrub(store->pool + cursor, (size_t)(old_used - cursor));
    store->used_bytes = cursor;
}

/* Validate an opaque handle for owner_id.  Returns PARAM for NULL/zero
 * arguments, STALE for a handle that is not current (bad epoch, bad slot,
 * inactive slot, generation mismatch), and OWNER for a current handle
 * owned by someone else.  On success writes the slot index. */
static wpu_res_status_t res_lookup_const(const wpu_res_store_t *store,
                                         uint32_t owner_id, uint32_t handle,
                                         uint32_t *slot_idx_out)
{
    const wpu_res_slot_t *slot;
    uint32_t idx;
    uint32_t epoch;
    uint32_t gen;

    if (store == NULL || owner_id == 0u || handle == 0u)
        return WPU_RES_ERR_PARAM;
    if (!res_store_valid(store))
        return WPU_RES_ERR_PARAM;
    idx = WPU_RES_HANDLE_SLOT(handle);
    if (idx >= store->cfg.max_handles)
        return WPU_RES_ERR_STALE;
    epoch = WPU_RES_HANDLE_EPOCH(handle);
    gen = WPU_RES_HANDLE_GENERATION(handle);
    if (epoch == 0u || gen == 0u || epoch != store->epoch)
        return WPU_RES_ERR_STALE;
    slot = &store->slots[idx];
    if (slot->active == 0u)
        return WPU_RES_ERR_STALE;
    if ((uint32_t)slot->generation != gen)
        return WPU_RES_ERR_STALE;
    if (slot->owner_id != owner_id)
        return WPU_RES_ERR_OWNER;
    *slot_idx_out = idx;
    return WPU_RES_OK;
}

static wpu_res_status_t res_lookup(wpu_res_store_t *store, uint32_t owner_id,
                                   uint32_t handle, wpu_res_slot_t **slot_out)
{
    uint32_t idx = 0u;
    wpu_res_status_t st;

    st = res_lookup_const(store, owner_id, handle, &idx);
    if (st != WPU_RES_OK)
        return st;
    *slot_out = &store->slots[idx];
    return WPU_RES_OK;
}

void wpu_res_config_default(wpu_res_config_t *cfg)
{
    if (cfg == NULL)
        return;
    cfg->max_handles = WPU_RES_DEFAULT_MAX_HANDLES;
    cfg->max_owners = WPU_RES_DEFAULT_MAX_OWNERS;
    cfg->max_pool_bytes = WPU_RES_DEFAULT_MAX_POOL_BYTES;
    cfg->max_owner_bytes = WPU_RES_DEFAULT_MAX_OWNER_BYTES;
    cfg->max_owner_handles = WPU_RES_DEFAULT_MAX_OWNER_HANDLES;
    cfg->max_alloc_bytes = WPU_RES_DEFAULT_MAX_ALLOC_BYTES;
}

wpu_res_status_t wpu_res_store_init(wpu_res_store_t *store, uint8_t *pool_buf,
                                    size_t pool_bytes,
                                    const wpu_res_config_t *cfg)
{
    wpu_res_config_t defaults;
    const wpu_res_config_t *use_cfg = cfg;

    if (store == NULL)
        return WPU_RES_ERR_PARAM;
    if (((uintptr_t)store % _Alignof(wpu_res_store_t)) != 0u)
        return WPU_RES_ERR_PARAM;
    /* Fail closed: any failed init leaves zeroed metadata. */
    res_scrub(store, sizeof *store);
    if (pool_buf == NULL ||
        ((uintptr_t)pool_buf % WPU_RES_POOL_ALIGN) != 0u)
        return WPU_RES_ERR_PARAM;
    if (pool_bytes == 0u || pool_bytes > (size_t)WPU_RES_MAX_POOL_BYTES ||
        (pool_bytes % WPU_RES_POOL_ALIGN) != 0u)
        return WPU_RES_ERR_PARAM;
    if (use_cfg == NULL) {
        wpu_res_config_default(&defaults);
        use_cfg = &defaults;
    }
    if (!res_config_valid(use_cfg))
        return WPU_RES_ERR_PARAM;

    store->pool = pool_buf;
    store->pool_bytes = (uint32_t)pool_bytes;
    store->pool_cap_bytes = (uint32_t)(pool_bytes < (size_t)use_cfg->max_pool_bytes
                                           ? pool_bytes
                                           : (size_t)use_cfg->max_pool_bytes);
    store->used_bytes = 0u;
    store->epoch = 1u;
    store->cfg = *use_cfg;
    res_scrub(pool_buf, pool_bytes);
    return WPU_RES_OK;
}

wpu_res_status_t wpu_res_alloc(wpu_res_store_t *store, uint32_t owner_id,
                               size_t size, uint32_t kind_tag,
                               uint32_t *handle_out)
{
    wpu_res_config_t *cfg;
    wpu_res_slot_t *slot = NULL;
    wpu_res_owner_rec_t *owner;
    uint32_t slot_idx = WPU_RES_MAX_HANDLES;
    uint32_t owner_idx = WPU_RES_MAX_OWNERS;
    uint16_t generation;
    uint32_t offset;
    uint32_t i;

    if (store == NULL || handle_out == NULL || owner_id == 0u || size == 0u)
        return WPU_RES_ERR_PARAM;
    if (!res_store_valid(store))
        return WPU_RES_ERR_PARAM;
#if SIZE_MAX > UINT32_MAX
    if (size > (size_t)UINT32_MAX)
        return WPU_RES_ERR_TOO_BIG;
#endif
    cfg = &store->cfg;
    if (size > (size_t)cfg->max_alloc_bytes ||
        size > (size_t)cfg->max_owner_bytes ||
        size > (size_t)store->pool_cap_bytes)
        return WPU_RES_ERR_TOO_BIG;

    for (i = 0u; i < cfg->max_handles; i++) {
        if (store->slots[i].active == 0u) {
            slot_idx = i;
            slot = &store->slots[i];
            break;
        }
    }
    if (slot_idx == WPU_RES_MAX_HANDLES)
        return WPU_RES_ERR_FULL;

    owner_idx = (uint32_t)res_owner_index(store, owner_id);
    if (owner_idx >= cfg->max_owners) {
        for (i = 0u; i < cfg->max_owners; i++) {
            if (store->owners[i].owner_id == 0u) {
                owner_idx = i;
                break;
            }
        }
        if (owner_idx >= cfg->max_owners)
            return WPU_RES_ERR_FULL;
    }
    owner = &store->owners[owner_idx];
    if (owner->owner_id == 0u) {
        res_scrub(owner, sizeof *owner);
        owner->owner_id = owner_id;
    }
    if (owner->handles >= cfg->max_owner_handles)
        return WPU_RES_ERR_FULL;
    if (owner->used_bytes > cfg->max_owner_bytes ||
        size > (size_t)(cfg->max_owner_bytes - owner->used_bytes)) {
        /* The new owner record must not linger after a failed alloc. */
        if (owner->handles == 0u && owner->active_ops == 0u)
            res_scrub(owner, sizeof *owner);
        return WPU_RES_ERR_FULL;
    }
    if (store->used_bytes > store->pool_cap_bytes ||
        size > (size_t)(store->pool_cap_bytes - store->used_bytes)) {
        if (owner->handles == 0u && owner->active_ops == 0u)
            res_scrub(owner, sizeof *owner);
        return WPU_RES_ERR_FULL;
    }

    offset = store->used_bytes;
    res_scrub(store->pool + offset, size);
    generation = res_next_generation(slot->generation,
                                     &store->generation_wraps);
    slot->offset = offset;
    slot->size = (uint32_t)size;
    slot->owner_id = owner_id;
    slot->kind_tag = kind_tag;
    slot->generation = generation;
    slot->active = 1u;
    slot->op_active = 0u;
    slot->op_cancelled = 0u;
    slot->reserved = 0u;
    owner->handles++;
    owner->used_bytes += (uint32_t)size;
    store->used_bytes += (uint32_t)size;
    store->total_allocs++;
    if (store->used_bytes > store->high_water_bytes)
        store->high_water_bytes = store->used_bytes;
    *handle_out = WPU_RES_HANDLE_MAKE(store->epoch, generation, slot_idx);
    return WPU_RES_OK;
}

wpu_res_status_t wpu_res_write(wpu_res_store_t *store, uint32_t owner_id,
                               uint32_t handle, size_t off,
                               const uint8_t *data, size_t len)
{
    wpu_res_slot_t *slot;
    wpu_res_status_t st;

    if (store == NULL || data == NULL)
        return WPU_RES_ERR_PARAM;
    st = res_lookup(store, owner_id, handle, &slot);
    if (st != WPU_RES_OK)
        return st;
    if (slot->op_active != 0u && slot->op_cancelled != 0u)
        return WPU_RES_ERR_CANCELLED;
    if (off > (size_t)slot->size || len > (size_t)slot->size - off)
        return WPU_RES_ERR_RANGE;
    if (len > 0u)
        memcpy(store->pool + (size_t)slot->offset + off, data, len);
    return WPU_RES_OK;
}

wpu_res_status_t wpu_res_read(wpu_res_store_t *store, uint32_t owner_id,
                              uint32_t handle, size_t off,
                              uint8_t *dst, size_t len)
{
    const wpu_res_slot_t *slot;
    uint32_t idx = 0u;
    wpu_res_status_t st;

    if (store == NULL || dst == NULL)
        return WPU_RES_ERR_PARAM;
    st = res_lookup_const(store, owner_id, handle, &idx);
    if (st != WPU_RES_OK)
        return st;
    slot = &store->slots[idx];
    if (slot->op_active != 0u && slot->op_cancelled != 0u)
        return WPU_RES_ERR_CANCELLED;
    if (off > (size_t)slot->size || len > (size_t)slot->size - off)
        return WPU_RES_ERR_RANGE;
    if (len > 0u)
        memcpy(dst, store->pool + (size_t)slot->offset + off, len);
    return WPU_RES_OK;
}

wpu_res_status_t wpu_res_peek_ro(const wpu_res_store_t *store,
                                 uint32_t owner_id, uint32_t handle,
                                 const uint8_t **ptr_out, size_t *len_out)
{
    const wpu_res_slot_t *slot;
    uint32_t idx = 0u;
    wpu_res_status_t st;

    if (ptr_out != NULL)
        *ptr_out = NULL;
    if (len_out != NULL)
        *len_out = 0u;
    if (store == NULL || ptr_out == NULL || len_out == NULL)
        return WPU_RES_ERR_PARAM;
    st = res_lookup_const(store, owner_id, handle, &idx);
    if (st != WPU_RES_OK)
        return st;
    slot = &store->slots[idx];
    if (slot->op_active != 0u && slot->op_cancelled != 0u)
        return WPU_RES_ERR_CANCELLED;
    *ptr_out = store->pool + slot->offset;
    *len_out = (size_t)slot->size;
    return WPU_RES_OK;
}

wpu_res_status_t wpu_res_free(wpu_res_store_t *store, uint32_t owner_id,
                              uint32_t handle)
{
    wpu_res_slot_t *slot;
    wpu_res_status_t st;
    uint32_t old_used;
    uint32_t size;
    int owner_idx;
    uint8_t op_active;
    uint8_t op_cancelled;

    if (store == NULL)
        return WPU_RES_ERR_PARAM;
    st = res_lookup(store, owner_id, handle, &slot);
    if (st != WPU_RES_OK)
        return st;
    old_used = store->used_bytes;
    size = slot->size;
    op_active = slot->op_active;
    op_cancelled = slot->op_cancelled;
    res_scrub(store->pool + slot->offset, (size_t)size);
    res_slot_clear_inactive(slot);
    owner_idx = res_owner_index(store, owner_id);
    if (owner_idx >= 0) {
        wpu_res_owner_rec_t *owner = &store->owners[(uint32_t)owner_idx];

        if (owner->handles > 0u)
            owner->handles--;
        if (owner->used_bytes >= size)
            owner->used_bytes -= size;
        else
            owner->used_bytes = 0u;
        if (op_active != 0u) {
            if (owner->active_ops > 0u)
                owner->active_ops--;
            if (op_cancelled != 0u && owner->cancelled_ops > 0u)
                owner->cancelled_ops--;
        }
        if (owner->handles == 0u && owner->active_ops == 0u)
            res_scrub(owner, sizeof *owner);
    }
    store->total_frees++;
    res_compact(store, old_used);
    return WPU_RES_OK;
}

wpu_res_status_t wpu_res_begin_op(wpu_res_store_t *store, uint32_t owner_id,
                                  uint32_t handle)
{
    wpu_res_slot_t *slot;
    wpu_res_status_t st;
    int owner_idx;

    if (store == NULL)
        return WPU_RES_ERR_PARAM;
    st = res_lookup(store, owner_id, handle, &slot);
    if (st != WPU_RES_OK)
        return st;
    if (slot->op_active != 0u)
        return WPU_RES_ERR_BUSY;
    owner_idx = res_owner_index(store, owner_id);
    if (owner_idx < 0)
        return WPU_RES_ERR_BAD_STATE;
    slot->op_active = 1u;
    slot->op_cancelled = 0u;
    store->owners[(uint32_t)owner_idx].active_ops++;
    return WPU_RES_OK;
}

wpu_res_status_t wpu_res_end_op(wpu_res_store_t *store, uint32_t owner_id,
                                uint32_t handle)
{
    wpu_res_slot_t *slot;
    wpu_res_status_t st;
    int owner_idx;
    uint8_t was_cancelled;

    if (store == NULL)
        return WPU_RES_ERR_PARAM;
    st = res_lookup(store, owner_id, handle, &slot);
    if (st != WPU_RES_OK)
        return st;
    if (slot->op_active == 0u)
        return WPU_RES_ERR_BAD_STATE;
    was_cancelled = slot->op_cancelled;
    slot->op_active = 0u;
    slot->op_cancelled = 0u;
    owner_idx = res_owner_index(store, owner_id);
    if (owner_idx >= 0) {
        wpu_res_owner_rec_t *owner = &store->owners[(uint32_t)owner_idx];

        if (owner->active_ops > 0u)
            owner->active_ops--;
        if (was_cancelled != 0u && owner->cancelled_ops > 0u)
            owner->cancelled_ops--;
    }
    return was_cancelled != 0u ? WPU_RES_ERR_CANCELLED : WPU_RES_OK;
}

wpu_res_status_t wpu_res_cancel_op(wpu_res_store_t *store, uint32_t owner_id,
                                   uint32_t handle)
{
    wpu_res_slot_t *slot;
    wpu_res_status_t st;
    int owner_idx;

    if (store == NULL)
        return WPU_RES_ERR_PARAM;
    st = res_lookup(store, owner_id, handle, &slot);
    if (st != WPU_RES_OK)
        return st;
    if (slot->op_active == 0u)
        return WPU_RES_ERR_BAD_STATE;
    if (slot->op_cancelled == 0u) {
        slot->op_cancelled = 1u;
        owner_idx = res_owner_index(store, owner_id);
        if (owner_idx >= 0)
            store->owners[(uint32_t)owner_idx].cancelled_ops++;
        store->total_cancels++;
    }
    return WPU_RES_OK;
}

wpu_res_status_t wpu_res_cancel_owner(wpu_res_store_t *store,
                                      uint32_t owner_id)
{
    int owner_idx;
    uint32_t i;

    if (store == NULL || owner_id == 0u)
        return WPU_RES_ERR_PARAM;
    if (!res_store_valid(store))
        return WPU_RES_ERR_PARAM;
    owner_idx = res_owner_index(store, owner_id);
    if (owner_idx < 0)
        return WPU_RES_ERR_OWNER;
    for (i = 0u; i < store->cfg.max_handles; i++) {
        wpu_res_slot_t *slot = &store->slots[i];

        if (slot->active != 0u && slot->owner_id == owner_id &&
            slot->op_active != 0u && slot->op_cancelled == 0u) {
            slot->op_cancelled = 1u;
            store->owners[(uint32_t)owner_idx].cancelled_ops++;
            store->total_cancels++;
        }
    }
    return WPU_RES_OK;
}

wpu_res_status_t wpu_res_reap_owner(wpu_res_store_t *store, uint32_t owner_id,
                                    uint32_t *reclaimed_handles,
                                    uint32_t *reclaimed_bytes)
{
    int owner_idx;
    uint32_t old_used;
    uint32_t handles = 0u;
    uint32_t bytes = 0u;
    uint32_t i;

    if (reclaimed_handles != NULL)
        *reclaimed_handles = 0u;
    if (reclaimed_bytes != NULL)
        *reclaimed_bytes = 0u;
    if (store == NULL || owner_id == 0u || reclaimed_handles == NULL ||
        reclaimed_bytes == NULL)
        return WPU_RES_ERR_PARAM;
    if (!res_store_valid(store))
        return WPU_RES_ERR_PARAM;
    owner_idx = res_owner_index(store, owner_id);
    if (owner_idx < 0)
        return WPU_RES_OK;
    old_used = store->used_bytes;
    for (i = 0u; i < store->cfg.max_handles; i++) {
        wpu_res_slot_t *slot = &store->slots[i];

        if (slot->active != 0u && slot->owner_id == owner_id) {
            res_scrub(store->pool + slot->offset, (size_t)slot->size);
            handles++;
            bytes += slot->size;
            res_slot_clear_inactive(slot);
        }
    }
    res_scrub(&store->owners[(uint32_t)owner_idx],
              sizeof store->owners[0]);
    if (handles > 0u) {
        store->total_reaps++;
        res_compact(store, old_used);
    }
    *reclaimed_handles = handles;
    *reclaimed_bytes = bytes;
    return WPU_RES_OK;
}

wpu_res_status_t wpu_res_reset_all(wpu_res_store_t *store)
{
    uint32_t i;

    if (store == NULL)
        return WPU_RES_ERR_PARAM;
    if (!res_store_valid(store))
        return WPU_RES_ERR_PARAM;
    store->epoch = res_next_epoch(store->epoch, &store->epoch_wraps);
    for (i = 0u; i < WPU_RES_MAX_HANDLES; i++)
        res_slot_clear_inactive(&store->slots[i]);
    res_scrub(store->owners, sizeof store->owners);
    store->used_bytes = 0u;
    store->total_resets++;
    res_scrub(store->pool, (size_t)store->pool_bytes);
    return WPU_RES_OK;
}

wpu_res_status_t wpu_res_stats(const wpu_res_store_t *store,
                               wpu_res_stats_t *out)
{
    uint32_t active_handles = 0u;
    uint32_t active_owners = 0u;
    uint32_t active_ops = 0u;
    uint32_t cancelled_ops = 0u;
    uint32_t i;

    if (store == NULL || out == NULL)
        return WPU_RES_ERR_PARAM;
    if (!res_store_valid(store))
        return WPU_RES_ERR_PARAM;
    memset(out, 0, sizeof *out);
    for (i = 0u; i < store->cfg.max_handles; i++) {
        const wpu_res_slot_t *slot = &store->slots[i];

        if (slot->active != 0u) {
            active_handles++;
            if (slot->op_active != 0u) {
                active_ops++;
                if (slot->op_cancelled != 0u)
                    cancelled_ops++;
            }
        }
    }
    for (i = 0u; i < store->cfg.max_owners; i++) {
        if (store->owners[i].owner_id != 0u)
            active_owners++;
    }
    out->epoch = store->epoch;
    out->pool_bytes = store->pool_bytes;
    out->pool_cap_bytes = store->pool_cap_bytes;
    out->used_bytes = store->used_bytes;
    out->free_bytes = store->pool_cap_bytes - store->used_bytes;
    out->active_handles = active_handles;
    out->active_owners = active_owners;
    out->active_ops = active_ops;
    out->cancelled_ops = cancelled_ops;
    out->max_handles = store->cfg.max_handles;
    out->max_owners = store->cfg.max_owners;
    out->max_pool_bytes = store->cfg.max_pool_bytes;
    out->max_owner_bytes = store->cfg.max_owner_bytes;
    out->max_owner_handles = store->cfg.max_owner_handles;
    out->max_alloc_bytes = store->cfg.max_alloc_bytes;
    out->total_allocs = store->total_allocs;
    out->total_frees = store->total_frees;
    out->total_reaps = store->total_reaps;
    out->total_resets = store->total_resets;
    out->total_cancels = store->total_cancels;
    out->high_water_bytes = store->high_water_bytes;
    out->generation_wraps = store->generation_wraps;
    out->epoch_wraps = store->epoch_wraps;
    return WPU_RES_OK;
}

wpu_res_status_t wpu_res_owner_stats(const wpu_res_store_t *store,
                                     uint32_t owner_id,
                                     wpu_res_owner_stats_t *out)
{
    int owner_idx;

    if (store == NULL || owner_id == 0u || out == NULL)
        return WPU_RES_ERR_PARAM;
    if (!res_store_valid(store))
        return WPU_RES_ERR_PARAM;
    memset(out, 0, sizeof *out);
    out->owner_id = owner_id;
    out->present = 0u;
    out->max_bytes = store->cfg.max_owner_bytes;
    out->max_handles = store->cfg.max_owner_handles;
    owner_idx = res_owner_index(store, owner_id);
    if (owner_idx >= 0) {
        const wpu_res_owner_rec_t *owner =
            &store->owners[(uint32_t)owner_idx];

        out->present = 1u;
        out->handles = owner->handles;
        out->used_bytes = owner->used_bytes;
        out->active_ops = owner->active_ops;
        out->cancelled_ops = owner->cancelled_ops;
    }
    return WPU_RES_OK;
}
