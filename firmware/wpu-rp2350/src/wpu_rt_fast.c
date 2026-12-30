/* wpu_rt_fast.c - dynamic WPU runtime Slice 1 (A2-3971, RFC #125 gh#17).
 *
 * Slot-1 fast-plane runtime commands 0x10..0x1B backed by the
 * wpu-runtime verifier/VM (wpu_verify / wpu_vm_exec_fuel), zero
 * dynamic allocation.  0x1B (A2-4161) is RT_LOAD_CACHED over an
 * attached Core-0 wpu_sd_store_ops_t backend. Executes on the Core-0 worker path only
 * (fast-plane bank handoff); the verifier's static scratch is
 * serialized by the single in-flight load. References to the
 * verifier/VM are weak: a binary that does not link them reports
 * unavailable and every RT command fails closed UNSUPPORTED. */
#include "wpu_a2pico2_slot1_fast.h"

/* Relative include: every SRCS compile reaches this file with or
 * without -I../wpu-runtime/include (test_plain, slot1 sim stubs). */
#include "../../wpu-runtime/include/wpu_mod.h"

#include <string.h>

/* Weak references: NULL when the hosting binary linked no VM. */
extern int wpu_verify(const uint8_t *mod, size_t len) __attribute__((weak));
extern int wpu_parse_header(const uint8_t *mod, size_t len,
                            wpu_header_t *hdr,
                            const uint8_t **code_out) __attribute__((weak));
extern int wpu_vm_exec_fuel(const uint8_t *mod, size_t len, uint8_t *mem,
                            size_t mem_cap, wpu_vm_t *vm, uint32_t in_len,
                            uint32_t fuel_budget,
                            uint32_t *result_out) __attribute__((weak));
/* A2-4161 (GH #104 Slice 2): weak cache references keep binaries that
 * link the runtime without wpu_sd_cache.c linkable; CAPS bit6 stays 0
 * and RT_LOAD_CACHED fails closed when the cache is absent. */
extern wpu_sd_status_t wpu_sd_cache_load_frame(
    const wpu_sd_store_ops_t *ops, const uint8_t *frame, size_t frame_len,
    uint8_t *dst, size_t dst_cap, size_t *out_len) __attribute__((weak));
extern wpu_sd_status_t wpu_sd_cache_store(
    const wpu_sd_store_ops_t *ops, const wpu_sd_rt_load_cached_t *req,
    const uint8_t *image, size_t len) __attribute__((weak));

int wpu_rt_fast_available(void)
{
    return wpu_verify != NULL && wpu_parse_header != NULL &&
           wpu_vm_exec_fuel != NULL;
}

static int rt_sd_ops_valid(const wpu_sd_store_ops_t *ops)
{
    return ops != NULL && ops->is_present != NULL && ops->read_file != NULL;
}

uint8_t wpu_rt_fast_caps(const wpu_a2pico2_slot1_fast_t *f)
{
    uint8_t caps = WPU_S1F_CAPS;

    if (wpu_rt_fast_available())
        caps |= WPU_S1F_CAP_RUNTIME | WPU_S1F_CAP_RES_HANDLES;
    /* Core-1-safe: single acquire load of the Core-0-maintained cached
     * flag; never dereferences sd_store or calls store callbacks. */
    if (f != NULL &&
        __atomic_load_n(&f->sd_present, __ATOMIC_ACQUIRE) != 0u)
        caps |= WPU_S1F_CAP_SD_CACHE;
    return caps;
}

/* Core 0 only: attach (NULL detaches) and cache initial card presence.
 * Core 1 never calls this or any wpu_sd_store_ops_t callback. */
void wpu_rt_fast_attach_sd(wpu_a2pico2_slot1_fast_t *f,
                           const wpu_sd_store_ops_t *ops)
{
    int present = 0;

    if (f == NULL)
        return;
    if (!rt_sd_ops_valid(ops) || wpu_sd_cache_load_frame == NULL)
        ops = NULL;
    /* Publish sd_present=0 before changing sd_store so a concurrent
     * Core-1 caps() acquire-load can never see the bit without a valid
     * attached backend. */
    __atomic_store_n(&f->sd_present, 0u, __ATOMIC_RELEASE);
    f->sd_store = ops;
    if (ops != NULL)
        present = ops->is_present(ops->ctx) != 0;
    __atomic_store_n(&f->sd_present, present ? 1u : 0u, __ATOMIC_RELEASE);
}

/* Core 0 only: refresh cached card presence after insertion/removal. */
int wpu_rt_fast_sd_present_refresh(wpu_a2pico2_slot1_fast_t *f)
{
    int present = 0;

    if (f == NULL)
        return 0;
    if (rt_sd_ops_valid(f->sd_store) && wpu_sd_cache_load_frame != NULL)
        present = f->sd_store->is_present(f->sd_store->ctx) != 0;
    __atomic_store_n(&f->sd_present, present ? 1u : 0u, __ATOMIC_RELEASE);
    return present;
}

static uint8_t rt_sd_status_to_err(wpu_sd_status_t st)
{
    switch (st) {
    case WPU_SD_OK: return WPU_S1F_ERR_OK;
    case WPU_SD_ERR_NO_CARD: return WPU_RT_ERR_CACHE_NO_CARD;
    case WPU_SD_ERR_MISS: return WPU_RT_ERR_CACHE_MISS;
    case WPU_SD_ERR_IO: return WPU_RT_ERR_CACHE_IO;
    case WPU_SD_ERR_SIZE: return WPU_RT_ERR_CACHE_SIZE;
    case WPU_SD_ERR_HASH: return WPU_RT_ERR_CACHE_HASH;
    case WPU_SD_ERR_VERIFY: return WPU_RT_ERR_VERIFY;
    case WPU_SD_ERR_PARAM:
    default: return WPU_RT_ERR_BAD_PAYLOAD;
    }
}

uint32_t wpu_rt_fast_info(uint32_t selector)
{
    /* A2-4001 FW-06: unavailable binaries (CAPS bit5=0, RT commands
     * UNSUPPORTED) must not advertise a live INFO descriptor. */
    if (!wpu_rt_fast_available())
        return 0u;
    switch (selector) {
    case 0: return WPU_RT_SIGNATURE;
    case 1: return WPU_RT_ABI_VERSION;
    case 2: return WPU_RT_MAX_MODULE_BYTES;
    case 3: return WPU_RT_MAX_ARENA_BYTES;
    case 4: return WPU_RT_MAX_INSTRUCTION_BUDGET;
    case 5: return WPU_RT_MAX_STACK_ENTRIES;
    case 6: return WPU_RT_MAX_LOAD_CHUNK_BYTES;
    case 7: return WPU_RT_MAX_STREAM_CHUNK_BYTES;
    case 8: return WPU_RT_MAX_EXEC_ONESHOT_BYTES;
    case 9: return WPU_RT_MAX_OUTPUT_BYTES;
    case 10: return WPU_RT_MAX_MODULES;
    case 11: return WPU_RT_STREAM_WINDOW_BYTES;
    case 12: return WPU_RT_FEATURE_FLAGS_V1;
    case 13: return WPU_RT_STAGE_BYTES;
    default: return 0u;
    }
}

static uint16_t rt_rd16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t rt_rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* A2-4001 FW-02: Core 0 stages output only; the Core-1-visible
 * rt_out_len/rt_out_pos/rt_out_active are published by poll()
 * from work_rt_out_* on a matching result_gen. Invalidation here
 * therefore clears only the staged pair (rt_out bytes are reused
 * lazily, and are unreachable while the visible active flag the
 * worker never touches stays as Core 1 left it). */
static void rt_invalidate_output(wpu_a2pico2_slot1_fast_t *f)
{
    f->work_rt_out_len = 0;
    f->work_rt_out_active = 0;
}

static void rt_clear_load(wpu_a2pico2_slot1_fast_t *f)
{
    f->rt_load_active = 0;
    f->rt_load_received = 0;
    f->rt_load_total = 0;
}

static void rt_clear_session(wpu_a2pico2_slot1_fast_t *f)
{
    f->rt_exec_active = 0;
    f->rt_exec_slot = -1;
    f->rt_exec_max_out = 0;
    f->rt_total_in = 0;
    f->rt_chunk_count = 0;
}

/* --- A2-4180 (GH #102 Slice 2): persistent resource handle bridge ---- */
/* All store initialization/mutation/reset runs here on Core 0 only. */

static void rt_wr32_le(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static uint32_t rt_res_next_epoch(uint32_t epoch)
{
    if (epoch == 0u || epoch >= WPU_RES_EPOCH_MASK)
        return 1u;
    return epoch + 1u;
}

/* Lazily initialize the embedded store over the static 16 KiB pool.
 * A full struct reset leaves res_reset_epoch_hint holding the previous
 * epoch; adopt its successor so pre-reset handles stay STALE. */
static uint8_t rt_res_ensure(wpu_a2pico2_slot1_fast_t *f)
{
    wpu_res_config_t cfg;
    uint32_t next;

    if (f->res_store.pool == f->res_pool &&
        f->res_store.pool_bytes == WPU_RT_RES_POOL_BYTES &&
        f->res_store.pool_cap_bytes != 0u)
        return WPU_S1F_ERR_OK;
    wpu_res_config_default(&cfg);
    cfg.max_pool_bytes = WPU_RT_RES_POOL_BYTES;
    if (wpu_res_store_init(&f->res_store, f->res_pool,
                           (size_t)WPU_RT_RES_POOL_BYTES, &cfg) !=
        WPU_RES_OK)
        return WPU_RT_ERR_RES_PARAM;
    if (f->res_reset_epoch_hint != 0u) {
        next = rt_res_next_epoch(f->res_reset_epoch_hint);
        f->res_store.epoch = next;
        f->res_reset_epoch_hint = 0u;
    }
    return WPU_S1F_ERR_OK;
}

static void rt_res_reset_all(wpu_a2pico2_slot1_fast_t *f)
{
    if (rt_res_ensure(f) == WPU_S1F_ERR_OK)
        (void)wpu_res_reset_all(&f->res_store);
}

static uint8_t rt_res_map_status(wpu_res_status_t st)
{
    switch (st) {
    case WPU_RES_OK: return WPU_S1F_ERR_OK;
    case WPU_RES_ERR_PARAM: return WPU_RT_ERR_RES_PARAM;
    case WPU_RES_ERR_TOO_BIG: return WPU_RT_ERR_RES_TOO_BIG;
    case WPU_RES_ERR_FULL: return WPU_RT_ERR_RES_FULL;
    case WPU_RES_ERR_STALE: return WPU_RT_ERR_RES_STALE;
    case WPU_RES_ERR_OWNER: return WPU_RT_ERR_RES_OWNER;
    case WPU_RES_ERR_RANGE: return WPU_RT_ERR_RES_BOUNDS;
    case WPU_RES_ERR_BAD_STATE: return WPU_RT_ERR_RES_BAD_STATE;
    case WPU_RES_ERR_BUSY: return WPU_RT_ERR_RES_BUSY;
    case WPU_RES_ERR_CANCELLED: return WPU_RT_ERR_RES_CANCELLED;
    default: return WPU_RT_ERR_RES_BAD_STATE;
    }
}

static uint8_t rt_res_fail(wpu_a2pico2_slot1_fast_t *f,
                           wpu_res_status_t st)
{
    /* RESULT carries the raw wpu_res_status_t value as secondary detail. */
    f->work_result = (uint32_t)st;
    return rt_res_map_status(st);
}

static uint8_t rt_res_op(wpu_a2pico2_slot1_fast_t *f, uint8_t op,
                         const uint8_t *payload, uint32_t len)
{
    uint32_t owner, handle, off, rlen, handles, bytes;
    wpu_res_status_t st;
    wpu_res_stats_t gs;
    wpu_res_owner_stats_t os;

    if (rt_res_ensure(f) != WPU_S1F_ERR_OK)
        return rt_res_fail(f, WPU_RES_ERR_PARAM);
    switch (op) {
    case WPU_S1F_OP_RES_ALLOC:
        if (len != 12u)
            return rt_res_fail(f, WPU_RES_ERR_PARAM);
        owner = rt_rd32(payload);
        off = rt_rd32(payload + 4);
        handle = 0u;
        st = wpu_res_alloc(&f->res_store, owner, (size_t)off,
                           rt_rd32(payload + 8), &handle);
        if (st != WPU_RES_OK)
            return rt_res_fail(f, st);
        f->work_result = handle;
        return WPU_S1F_ERR_OK;

    case WPU_S1F_OP_RES_WRITE:
        if (len < 12u)
            return rt_res_fail(f, WPU_RES_ERR_PARAM);
        owner = rt_rd32(payload);
        handle = rt_rd32(payload + 4);
        off = rt_rd32(payload + 8);
        rlen = len - 12u;
        st = wpu_res_write(&f->res_store, owner, handle, (size_t)off,
                           payload + 12, (size_t)rlen);
        if (st != WPU_RES_OK)
            return rt_res_fail(f, st);
        f->work_result = rlen;
        return WPU_S1F_ERR_OK;

    case WPU_S1F_OP_RES_READ:
        if (len != 16u)
            return rt_res_fail(f, WPU_RES_ERR_PARAM);
        owner = rt_rd32(payload);
        handle = rt_rd32(payload + 4);
        off = rt_rd32(payload + 8);
        rlen = rt_rd32(payload + 12);
        if (rlen > WPU_RT_MAX_OUTPUT_BYTES)
            return rt_res_fail(f, WPU_RES_ERR_TOO_BIG);
        st = wpu_res_read(&f->res_store, owner, handle, (size_t)off,
                          f->rt_out, (size_t)rlen);
        if (st != WPU_RES_OK)
            return rt_res_fail(f, st);
        f->work_rt_out_len = (uint16_t)rlen;
        f->work_rt_out_active = 1u;
        f->work_result = rlen;
        return WPU_S1F_ERR_OK;

    case WPU_S1F_OP_RES_FREE:
        if (len != 8u)
            return rt_res_fail(f, WPU_RES_ERR_PARAM);
        st = wpu_res_free(&f->res_store, rt_rd32(payload),
                          rt_rd32(payload + 4));
        if (st != WPU_RES_OK)
            return rt_res_fail(f, st);
        f->work_result = 0u;
        return WPU_S1F_ERR_OK;

    case WPU_S1F_OP_RES_REAP:
        if (len != 4u)
            return rt_res_fail(f, WPU_RES_ERR_PARAM);
        owner = rt_rd32(payload);
        handles = 0u;
        bytes = 0u;
        st = wpu_res_reap_owner(&f->res_store, owner, &handles, &bytes);
        if (st != WPU_RES_OK)
            return rt_res_fail(f, st);
        rt_wr32_le(f->rt_out, handles);
        rt_wr32_le(f->rt_out + 4, bytes);
        f->work_rt_out_len = 8u;
        f->work_rt_out_active = 1u;
        f->work_result = ((handles & 0xFFFFu) << 16) | (bytes & 0xFFFFu);
        return WPU_S1F_ERR_OK;

    case WPU_S1F_OP_RES_CANCEL: {
        uint32_t before_c = 0u, after_c = 0u;

        if (len != 4u)
            return rt_res_fail(f, WPU_RES_ERR_PARAM);
        owner = rt_rd32(payload);
        if (wpu_res_owner_stats(&f->res_store, owner, &os) == WPU_RES_OK)
            before_c = os.cancelled_ops;
        st = wpu_res_cancel_owner(&f->res_store, owner);
        if (st != WPU_RES_OK)
            return rt_res_fail(f, st);
        if (wpu_res_owner_stats(&f->res_store, owner, &os) == WPU_RES_OK)
            after_c = os.cancelled_ops;
        f->work_result = after_c - before_c;
        return WPU_S1F_ERR_OK;
    }

    case WPU_S1F_OP_RES_INFO:
        if (len != 4u)
            return rt_res_fail(f, WPU_RES_ERR_PARAM);
        owner = rt_rd32(payload);
        st = wpu_res_stats(&f->res_store, &gs);
        if (st != WPU_RES_OK)
            return rt_res_fail(f, st);
        if (owner != 0u) {
            st = wpu_res_owner_stats(&f->res_store, owner, &os);
            if (st != WPU_RES_OK)
                return rt_res_fail(f, st);
        } else {
            memset(&os, 0, sizeof os);
        }
        rt_wr32_le(f->rt_out + 0, gs.epoch);
        rt_wr32_le(f->rt_out + 4, gs.active_handles);
        rt_wr32_le(f->rt_out + 8, gs.used_bytes);
        rt_wr32_le(f->rt_out + 12, gs.pool_cap_bytes);
        rt_wr32_le(f->rt_out + 16, gs.active_owners);
        rt_wr32_le(f->rt_out + 20, owner);
        rt_wr32_le(f->rt_out + 24, owner != 0u ? os.handles : 0u);
        rt_wr32_le(f->rt_out + 28, owner != 0u ? os.used_bytes : 0u);
        f->work_rt_out_len = 32u;
        f->work_rt_out_active = 1u;
        f->work_result = 32u;
        return WPU_S1F_ERR_OK;

    default:
        return WPU_RT_ERR_UNSUPPORTED;
    }
}

void wpu_rt_fast_on_reset(wpu_a2pico2_slot1_fast_t *f)
{
    uint32_t g;

    if (f == NULL)
        return;
    /* Generation-tag invalidation only: no image/arena memset on
     * the bus path (RFC #125 section 3.6). */
    g = f->rt_gen + 1u;
    f->rt_gen = (g == 0u) ? 1u : g;
    rt_clear_load(f);
    rt_clear_session(f);
    rt_invalidate_output(f);
    /* A2-4180: hard reset bumps the resource epoch and volatile-scrubs
     * every persistent pool byte (zero stale handles/remanence). */
    rt_res_reset_all(f);
}

void wpu_rt_fast_idle_cleanup(wpu_a2pico2_slot1_fast_t *f)
{
    if (f == NULL)
        return;
    rt_clear_load(f);
    rt_clear_session(f);
    rt_invalidate_output(f);
}

/* A2-4001 FW-02: reconcile Core-1 abort requests on Core 0. Runs at
 * the start of every RT job (the only context that may mutate
 * rt_slots/load/session state). A pending reset dominates a pending
 * cancel: it generation-invalidates modules. The seen counters are
 * Core-0 private; the request counters are Core-1 bumped atomics.
 * An aborted in-flight job that already published into slot state
 * is undone here before any new job can observe it, and its stale
 * result_gen never publishes output (worker generation gate). */
static void rt_reconcile_gens(wpu_a2pico2_slot1_fast_t *f)
{
    /* A2-4002 FW-08: reconcile strictly against the per-job snapshot
     * taken at handoff (w_rt_reset_gen/w_rt_cancel_gen), never the
     * live rt_reset_gen/rt_cancel_gen counters. An abort landing
     * after s1f_try_handoff() targets this in-flight job, not a
     * predecessor: consuming it here would advance rt_seen_* past
     * it and then execute the already-aborted command, resurrecting
     * load/exec state that the next job would never clean up. The
     * in-flight job's result is discarded by the worker generation
     * gate, and the next job's snapshot includes the abort, so
     * reconciliation happens exactly once, before the next job. */
    uint32_t cur_reset =
        __atomic_load_n(&f->w_rt_reset_gen, __ATOMIC_ACQUIRE);
    uint32_t cur_cancel =
        __atomic_load_n(&f->w_rt_cancel_gen, __ATOMIC_ACQUIRE);

    if (cur_reset != f->rt_seen_reset_gen) {
        wpu_rt_fast_on_reset(f);
        f->rt_seen_reset_gen = cur_reset;
        f->rt_seen_cancel_gen = cur_cancel;
        return;
    }
    if (cur_cancel != f->rt_seen_cancel_gen) {
        wpu_rt_fast_idle_cleanup(f);
        f->rt_seen_cancel_gen = cur_cancel;
    }
}

static int rt_slot_current(const wpu_rt_slot_t *s, uint32_t gen)
{
    return s->loaded != 0u && s->generation == gen;
}

static int rt_find_slot(wpu_a2pico2_slot1_fast_t *f, uint32_t module_id)
{
    unsigned i;

    for (i = 0; i < WPU_RT_MAX_MODULES; i++) {
        if (rt_slot_current(&f->rt_slots[i], f->rt_gen) &&
            f->rt_slots[i].module_id == module_id)
            return (int)i;
    }
    return -1;
}

static uint8_t rt_err_from_vm(int rc)
{
    switch (rc) {
    case WPU_ERR_FUEL: return WPU_RT_ERR_FUEL;
    case WPU_ERR_BOUNDS: return WPU_RT_ERR_BOUNDS;
    case WPU_ERR_TRAP: return WPU_RT_ERR_TRAP;
    case WPU_ERR_CAP: return WPU_RT_ERR_CAP;
    case WPU_ERR_FORMAT:
    case WPU_ERR_VERIFY: return WPU_RT_ERR_VERIFY;
    default: return WPU_RT_ERR_BAD_STATE;
    }
}

/* Publish final output (RFC #125 section 3.4.1 rule 3). On success
 * copies arena[0..actual) into the FIFO output area. */
static uint8_t rt_publish_output(wpu_a2pico2_slot1_fast_t *f,
                                 const wpu_rt_slot_t *slot,
                                 uint32_t vm_result, uint32_t max_out_len)
{
    uint32_t actual = (slot->caps & WPU_CAP_OUT_LEN) ? vm_result
                                                     : max_out_len;
    if (actual > max_out_len || actual > WPU_RT_MAX_OUTPUT_BYTES) {
        rt_invalidate_output(f);
        f->work_result = 0u;
        return WPU_S1F_ERR_OVERFLOW;
    }
    if (actual > 0u)
        memcpy(f->rt_out, f->rt_arena, actual);
    /* FW-02: stage the publish; poll() copies these to the visible
     * fields only on a matching (non-aborted) result_gen. */
    f->work_rt_out_len = (uint16_t)actual;
    f->work_rt_out_active = 1;
    f->work_result = vm_result;
    return WPU_S1F_ERR_OK;
}

static uint8_t rt_check_exec_header(wpu_a2pico2_slot1_fast_t *f,
                                    uint32_t module_id,
                                    uint32_t max_out_len, uint32_t flags,
                                    int *slot_out)
{
    int slot;

    if (flags != 0u)
        return WPU_RT_ERR_BAD_PAYLOAD;
    if (f->rt_exec_active || f->rt_load_active)
        return WPU_RT_ERR_BAD_STATE;
    slot = rt_find_slot(f, module_id);
    if (slot < 0)
        return WPU_RT_ERR_NO_MODULE;
    if (max_out_len > WPU_RT_MAX_OUTPUT_BYTES ||
        max_out_len > f->rt_slots[slot].mem_ceiling)
        return WPU_RT_ERR_BAD_PAYLOAD;
    if (f->rt_slots[slot].mem_ceiling > WPU_RT_MAX_ARENA_BYTES ||
        f->rt_slots[slot].fuel_budget > WPU_RT_MAX_INSTRUCTION_BUDGET)
        return WPU_RT_ERR_VERIFY;
    *slot_out = slot;
    return WPU_S1F_ERR_OK;
}

/* Parse/validate a verified image and atomically publish it into a
 * module slot (same-id replace, else free/stale slot, else round-robin
 * eviction). The caller owns any prior load/exec discipline. */
static uint8_t rt_publish_module(wpu_a2pico2_slot1_fast_t *f,
                                 const uint8_t *image, uint32_t len,
                                 uint32_t expected_id)
{
    wpu_header_t hdr;
    const uint8_t *code = NULL;
    wpu_rt_slot_t *slot;
    int slot_idx;
    unsigned i;

    if (wpu_parse_header(image, len, &hdr, &code) != WPU_OK ||
        hdr.module_id != expected_id ||
        hdr.mem_ceiling > WPU_RT_MAX_ARENA_BYTES ||
        hdr.fuel_budget > WPU_RT_MAX_INSTRUCTION_BUDGET ||
        hdr.stack_ceiling > WPU_RT_MAX_STACK_ENTRIES) {
        f->work_result = WPU_ERR_FORMAT;
        return WPU_RT_ERR_VERIFY;
    }
    (void)code;
    slot_idx = rt_find_slot(f, expected_id);
    if (slot_idx < 0) {
        for (i = 0; i < WPU_RT_MAX_MODULES; i++) {
            if (!rt_slot_current(&f->rt_slots[i], f->rt_gen)) {
                slot_idx = (int)i;
                break;
            }
        }
    }
    if (slot_idx < 0) {
        slot_idx = (int)(f->rt_evict_cursor % WPU_RT_MAX_MODULES);
        f->rt_evict_cursor = (slot_idx + 1) % WPU_RT_MAX_MODULES;
    }
    slot = &f->rt_slots[slot_idx];
    memcpy(slot->image, image, len);
    slot->module_id = hdr.module_id;
    slot->len = len;
    slot->mem_ceiling = hdr.mem_ceiling;
    slot->fuel_budget = hdr.fuel_budget;
    slot->caps = hdr.caps;
    slot->generation = f->rt_gen;
    slot->loaded = 1;
    return WPU_S1F_ERR_OK;
}

/* Optional Core-0 write-through after a verified $C090 stream load.
 * Strictly non-fatal: absent cards, read-only stores and write errors
 * never affect the already-published streamed module. */
static void rt_sd_write_through(wpu_a2pico2_slot1_fast_t *f,
                                const uint8_t *image, uint32_t len,
                                uint32_t module_id)
{
    wpu_sd_rt_load_cached_t req;

    if (!rt_sd_ops_valid(f->sd_store) ||
        f->sd_store->write_file == NULL || wpu_sd_cache_store == NULL ||
        len < WPU_HEADER_LEN || len > WPU_SD_MAX_IMAGE_BYTES)
        return;
    req.module_id = module_id;
    req.version = (uint32_t)image[4] | ((uint32_t)image[5] << 8);
    wpu_s1f_sha256(image, (uint16_t)len, req.expected_sha256);
    (void)wpu_sd_cache_store(f->sd_store, &req, image, (size_t)len);
}

static uint8_t rt_run_vm(wpu_a2pico2_slot1_fast_t *f,
                         const wpu_rt_slot_t *slot, uint32_t in_len,
                         uint32_t fuel, uint32_t *fuel_left_out,
                         uint32_t *result_out)
{
    wpu_vm_t vm;
    int rc = wpu_vm_exec_fuel(slot->image, slot->len, f->rt_arena,
                              WPU_RT_MAX_ARENA_BYTES, &vm, in_len, fuel,
                              result_out);
    if (fuel_left_out != NULL)
        *fuel_left_out = vm.fuel_left;
    if (rc != WPU_OK) {
        f->work_result = (uint32_t)rc;
        return rt_err_from_vm(rc);
    }
    return WPU_S1F_ERR_OK;
}

uint8_t wpu_rt_fast_exec(wpu_a2pico2_slot1_fast_t *f, uint8_t op,
                         const uint8_t *payload, uint32_t len)
{
    uint32_t id, total, max_out, flags, res;
    wpu_rt_slot_t *slot;
    int slot_idx;
    uint8_t rc;

    if (f == NULL || payload == NULL)
        return WPU_RT_ERR_BAD_STATE;
    f->work_result = 0u;
    if (!wpu_rt_fast_available())
        return WPU_RT_ERR_UNSUPPORTED;
    /* FW-02/FW-03: reconcile Core-1 abort requests before touching
     * any runtime state, and stage no output for this job unless a
     * successful EXEC/EXEC_END publishes it below. */
    rt_reconcile_gens(f);
    f->work_rt_out_len = 0;
    f->work_rt_out_active = 0;
    /* A2-4161: Core 0 refreshes cached card presence once per RT job
     * so CAPS bit6 follows card insertion/removal without Core-1 I/O. */
    if (f->sd_store != NULL)
        (void)wpu_rt_fast_sd_present_refresh(f);

    switch (op) {
    case WPU_S1F_OP_RT_LOAD_BEGIN:
        if (len != 6u)
            return WPU_RT_ERR_BAD_PAYLOAD;
        id = rt_rd32(payload);
        total = rt_rd16(payload + 4);
        if (f->rt_load_active || f->rt_exec_active)
            return WPU_RT_ERR_BAD_STATE;
        if (total == 0u)
            return WPU_RT_ERR_BAD_PAYLOAD;
        if (total > WPU_RT_MAX_MODULE_BYTES)
            return WPU_S1F_ERR_TOO_BIG;
        f->rt_load_active = 1;
        f->rt_load_id = id;
        f->rt_load_total = total;
        f->rt_load_received = 0;
        return WPU_S1F_ERR_OK;

    case WPU_S1F_OP_RT_LOAD_CHUNK:
        if (!f->rt_load_active)
            return WPU_RT_ERR_BAD_STATE;
        if (len == 0u || len > WPU_RT_MAX_LOAD_CHUNK_BYTES ||
            len > f->rt_load_total - f->rt_load_received) {
            rt_clear_load(f); /* staging discarded, published intact */
            return WPU_RT_ERR_BAD_PAYLOAD;
        }
        memcpy(f->rt_load_image + f->rt_load_received, payload, len);
        f->rt_load_received += len;
        return WPU_S1F_ERR_OK;

    case WPU_S1F_OP_RT_LOAD_END: {
        int vrc; /* FW-07: wpu_verify returns int, keep full width */
        uint32_t saved_len, saved_id;

        if (len != 0u) {
            rt_clear_load(f);
            return WPU_RT_ERR_BAD_PAYLOAD;
        }
        if (!f->rt_load_active)
            return WPU_RT_ERR_BAD_STATE;
        if (f->rt_load_received != f->rt_load_total) {
            rt_clear_load(f);
            return WPU_RT_ERR_TRUNCATED;
        }
        saved_len = f->rt_load_received;
        saved_id = f->rt_load_id;
        vrc = wpu_verify(f->rt_load_image, saved_len);
        if (vrc != WPU_OK) {
            f->work_result = (uint32_t)vrc;
            rt_clear_load(f);
            return WPU_RT_ERR_VERIFY;
        }
        rc = rt_publish_module(f, f->rt_load_image, saved_len, saved_id);
        if (rc != WPU_S1F_ERR_OK) {
            rt_clear_load(f);
            return rc;
        }
        rt_sd_write_through(f, f->rt_load_image, saved_len, saved_id);
        rt_clear_load(f);
        return WPU_S1F_ERR_OK;
    }

    case WPU_S1F_OP_RT_LOAD_CACHED: {
        wpu_sd_status_t sdst;
        size_t got = 0;
        uint32_t req_id;

        if (len != WPU_SD_REQUEST_BYTES) {
            f->work_result = (uint32_t)WPU_SD_ERR_PARAM;
            return WPU_RT_ERR_BAD_PAYLOAD;
        }
        if (f->rt_load_active || f->rt_exec_active)
            return WPU_RT_ERR_BAD_STATE;
        if (f->sd_store == NULL || wpu_sd_cache_load_frame == NULL) {
            f->work_result = (uint32_t)WPU_SD_ERR_NO_CARD;
            return WPU_RT_ERR_CACHE_NO_CARD;
        }
        /* Request frame is exactly 40 B; module_id is LE at +0. */
        req_id = rt_rd32(payload);
        sdst = wpu_sd_cache_load_frame(f->sd_store, payload, len,
                                       f->rt_load_image,
                                       sizeof f->rt_load_image, &got);
        if (sdst != WPU_SD_OK) {
            /* Cache helper scrubbed the staging buffer; active slots
             * and load/exec session state are untouched. */
            f->work_result = (uint32_t)sdst;
            return rt_sd_status_to_err(sdst);
        }
        if (got < WPU_HEADER_LEN || got > WPU_RT_MAX_MODULE_BYTES) {
            memset(f->rt_load_image, 0, sizeof f->rt_load_image);
            f->work_result = (uint32_t)WPU_SD_ERR_SIZE;
            return WPU_RT_ERR_CACHE_SIZE;
        }
        rc = rt_publish_module(f, f->rt_load_image, (uint32_t)got, req_id);
        if (rc != WPU_S1F_ERR_OK) {
            memset(f->rt_load_image, 0, sizeof f->rt_load_image);
            /* Cached-load RESULT uses the wpu_sd_status_t namespace. */
            f->work_result = (uint32_t)WPU_SD_ERR_VERIFY;
            return rc;
        }
        return WPU_S1F_ERR_OK;
    }

    case WPU_S1F_OP_RT_LOAD_ABORT:
        if (len != 0u)
            return WPU_RT_ERR_BAD_PAYLOAD;
        rt_clear_load(f);
        return WPU_S1F_ERR_OK;

    case WPU_S1F_OP_RT_EXEC:
        if (len < 8u)
            return WPU_RT_ERR_BAD_PAYLOAD;
        id = rt_rd32(payload);
        max_out = rt_rd16(payload + 4);
        flags = rt_rd16(payload + 6);
        rc = rt_check_exec_header(f, id, max_out, flags, &slot_idx);
        if (rc != WPU_S1F_ERR_OK)
            return rc;
        slot = &f->rt_slots[slot_idx];
        /* A2-4001 FW-05: one-shot input must fit the module's
         * cleared mem_ceiling window (as EXEC_CHUNK enforces). */
        if (len - 8u > WPU_RT_MAX_EXEC_ONESHOT_BYTES ||
            len - 8u > slot->mem_ceiling)
            return WPU_S1F_ERR_TOO_BIG;
        rt_invalidate_output(f);
        memset(f->rt_arena, 0, slot->mem_ceiling);
        if (len > 8u)
            memcpy(f->rt_arena, payload + 8, len - 8u);
        rc = rt_run_vm(f, slot, len - 8u, slot->fuel_budget, NULL, &res);
        if (rc != WPU_S1F_ERR_OK)
            return rc;
        return rt_publish_output(f, slot, res, max_out);

    case WPU_S1F_OP_RT_EXEC_BEGIN:
        if (len != 8u)
            return WPU_RT_ERR_BAD_PAYLOAD;
        id = rt_rd32(payload);
        max_out = rt_rd16(payload + 4);
        flags = rt_rd16(payload + 6);
        rc = rt_check_exec_header(f, id, max_out, flags, &slot_idx);
        if (rc != WPU_S1F_ERR_OK)
            return rc;
        slot = &f->rt_slots[slot_idx];
        rt_invalidate_output(f);
        memset(f->rt_arena, 0, slot->mem_ceiling);
        f->rt_exec_active = 1;
        f->rt_exec_slot = (int8_t)slot_idx;
        f->rt_exec_max_out = max_out;
        f->rt_exec_fuel_left = slot->fuel_budget;
        f->rt_total_in = 0;
        f->rt_chunk_count = 0;
        f->work_result = 0u;
        return WPU_S1F_ERR_OK;

    case WPU_S1F_OP_RT_EXEC_CHUNK: {
        uint32_t window, fuel_left = 0u;

        if (!f->rt_exec_active)
            return WPU_RT_ERR_BAD_STATE;
        /* FW-02 defense in depth: never index with an out-of-range
         * session slot (e.g. -1 left by any future abort path). */
        if (f->rt_exec_slot < 0 ||
            f->rt_exec_slot >= (int8_t)WPU_RT_MAX_MODULES) {
            rt_clear_session(f);
            rt_invalidate_output(f);
            return WPU_RT_ERR_BAD_STATE;
        }
        slot = &f->rt_slots[f->rt_exec_slot];
        if (len == 0u) {
            rt_clear_session(f);
            rt_invalidate_output(f);
            return WPU_RT_ERR_BAD_PAYLOAD;
        }
        if (len > WPU_RT_MAX_STREAM_CHUNK_BYTES ||
            len > slot->mem_ceiling) {
            rt_clear_session(f);
            rt_invalidate_output(f);
            return WPU_S1F_ERR_TOO_BIG;
        }
        memcpy(f->rt_arena, payload, len);
        window = WPU_RT_STREAM_WINDOW_BYTES;
        if (window > slot->mem_ceiling)
            window = slot->mem_ceiling;
        if (window > len)
            memset(f->rt_arena + len, 0, window - len);
        rc = rt_run_vm(f, slot, len, f->rt_exec_fuel_left, &fuel_left,
                       &res);
        if (rc != WPU_S1F_ERR_OK) {
            rt_clear_session(f);
            rt_invalidate_output(f);
            return rc;
        }
        f->rt_exec_fuel_left = fuel_left;
        f->rt_total_in += len;
        f->rt_chunk_count++;
        f->work_result = res;
        rt_invalidate_output(f); /* chunk publishes no output */
        return WPU_S1F_ERR_OK;
    }

    case WPU_S1F_OP_RT_EXEC_END: {
        uint32_t window, fuel_left = 0u;

        if (!f->rt_exec_active)
            return WPU_RT_ERR_BAD_STATE;
        if (f->rt_exec_slot < 0 ||
            f->rt_exec_slot >= (int8_t)WPU_RT_MAX_MODULES) {
            rt_clear_session(f);
            rt_invalidate_output(f);
            return WPU_RT_ERR_BAD_STATE;
        }
        slot = &f->rt_slots[f->rt_exec_slot];
        if (len != 0u) {
            rt_clear_session(f);
            rt_invalidate_output(f);
            return WPU_RT_ERR_BAD_PAYLOAD;
        }
        window = WPU_RT_STREAM_WINDOW_BYTES;
        if (window > slot->mem_ceiling)
            window = slot->mem_ceiling;
        memset(f->rt_arena, 0, window);
        rc = rt_run_vm(f, slot, 0u, f->rt_exec_fuel_left, &fuel_left,
                       &res);
        if (rc != WPU_S1F_ERR_OK) {
            rt_clear_session(f);
            rt_invalidate_output(f);
            return rc;
        }
        f->rt_exec_fuel_left = fuel_left;
        f->rt_chunk_count++;
        max_out = f->rt_exec_max_out;
        rt_clear_session(f);
        return rt_publish_output(f, slot, res, max_out);
    }

    case WPU_S1F_OP_RT_CANCEL:
        if (len != 0u)
            return WPU_RT_ERR_BAD_PAYLOAD;
        rt_clear_load(f);
        rt_clear_session(f);
        rt_invalidate_output(f);
        f->work_result = 0u;
        return WPU_S1F_ERR_OK;

    case WPU_S1F_OP_RT_UNLOAD:
        if (len != 4u)
            return WPU_RT_ERR_BAD_PAYLOAD;
        id = rt_rd32(payload);
        rt_invalidate_output(f); /* any UNLOAD clears pending output */
        if (f->rt_exec_active)
            return WPU_RT_ERR_BAD_STATE;
        if (f->rt_load_active && f->rt_load_id != id)
            return WPU_RT_ERR_BAD_STATE;
        slot_idx = rt_find_slot(f, id);
        if (f->rt_load_active && f->rt_load_id == id) {
            rt_clear_load(f);
            if (slot_idx >= 0)
                f->rt_slots[slot_idx].loaded = 0;
            return WPU_S1F_ERR_OK;
        }
        if (slot_idx < 0)
            return WPU_RT_ERR_NO_MODULE;
        if (slot_idx >= 0)
            f->rt_slots[slot_idx].loaded = 0;
        return WPU_S1F_ERR_OK;

    case WPU_S1F_OP_RES_ALLOC:
    case WPU_S1F_OP_RES_WRITE:
    case WPU_S1F_OP_RES_READ:
    case WPU_S1F_OP_RES_FREE:
    case WPU_S1F_OP_RES_REAP:
    case WPU_S1F_OP_RES_CANCEL:
    case WPU_S1F_OP_RES_INFO:
        return rt_res_op(f, op, payload, len);

    default:
        return WPU_RT_ERR_UNSUPPORTED;
    }
}
