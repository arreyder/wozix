/* wpu_res_store.h - GH #102 Slice 1: bounded, persistent, owner-scoped
 * Core-0 WPU resource handle store (A2-4167).
 *
 * Pure-C11, allocation-free (no malloc) resource storage designed for
 * RP2350 Core 0.  Persistent payload bytes live exclusively in the
 * caller-supplied backing pool passed to wpu_res_store_init(); the
 * store never aliases, points into, or clears the per-EXEC VM scratch
 * arena.  All metadata and counters are fixed-size inside the
 * wpu_res_store_t object, so the whole store can be statically
 * allocated on RP2350.  All APIs are single-threaded Core-0 operations
 * (no atomics/locks); Core 1 never calls them directly.
 *
 * Handles are opaque nonzero 32-bit values:
 *
 *   bits  0..3   slot_idx   (WPU_RES_MAX_HANDLES = 16 -> 4 bits)
 *   bits  4..15  epoch      (nonzero, wrapped 0xFFF -> 1)
 *   bits 16..31  generation (nonzero, wrapped 0xFFFF -> 1)
 *
 * `handle == 0` is strictly invalid (WPU_RES_ERR_PARAM).  The global
 * reset epoch changes on wpu_res_reset_all().  Each slot has a
 * monotonic nonzero generation counter that advances on every
 * allocation; generation wrap skips zero.  A handle is valid only when
 * its epoch matches the store, its slot is active, its slot generation
 * matches the handle, and its owner matches the caller:
 *
 *   - zero epoch/generation, invalid/out-of-range slot, or inactive
 *     slot/generation mismatch -> STALE
 *   - valid current handle owned by another owner -> OWNER
 *   - otherwise the caller's owner_id mismatch check happens before
 *     any mutation (OWNER); stale handles are rejected before owner
 *     matching.
 *
 * Quotas and error classification:
 *   - PARAM: NULL required pointers/objects, owner_id == 0,
 *     handle == 0, size == 0, malformed config/alignment.
 *   - TOO_BIG: requested allocation exceeds the single-object limit
 *     (max_alloc_bytes), the per-owner byte ceiling (max_owner_bytes),
 *     or the effective global pool cap.
 *   - FULL: request fits the configured ceilings, but no handle slot
 *     (global or per-owner), no owner record (max_owners), no owner
 *     byte quota remaining, or no global pool bytes remain.
 *   - RANGE: read/write offset/length exceeds the resource size
 *     (overflow-safe: off > size || len > size - off).
 *   - STALE: invalid, freed, reused, reaped, or reset handle.
 *   - OWNER: valid handle accessed with a different owner_id, or
 *     cancel_owner for an owner with no tracked resources.
 *   - BUSY: begin_op on a handle that already has an active op.
 *   - BAD_STATE: end_op/cancel_op without an active op.
 *   - CANCELLED: read/write/peek on a handle whose in-flight op was
 *     cancelled, or end_op reporting that its op was cancelled.
 *
 * Pool allocation is deterministic and compaction-only: live payloads
 * are packed toward offset 0 in ascending-offset order after every
 * free/reap; freed payloads and all vacated/inactive pool bytes are
 * volatile-scrubbed to zero.  At all times pool[used_bytes .. pool_bytes)
 * is zero, so repeated alloc/free/reap cycles recover 100% of usable
 * capacity without external fragmentation.  The backing pool must be
 * 8-byte aligned and its length a nonzero multiple of 8 bytes, at most
 * WPU_RES_MAX_POOL_BYTES.  Bytes above min(pool_bytes, max_pool_bytes)
 * are scrubbed at init and never used.
 *
 * Operation/cancellation model:
 *   - wpu_res_begin_op() marks one handle as having an in-flight op.
 *   - wpu_res_cancel_owner() marks every active op of that owner
 *     cancelled; wpu_res_cancel_op() marks one active op cancelled.
 *   - While an op is active and cancelled, read/write/peek_ro fail
 *     closed with CANCELLED without touching data/pointers/slots.
 *   - wpu_res_end_op() clears the op state (and cancellation) and
 *     returns CANCELLED if the op had been cancelled, otherwise OK.
 *   - wpu_res_free()/wpu_res_reap_owner() during an active op abort
 *     the op and invalidate its handles (subsequent end_op -> STALE).
 *   - wpu_res_reset_all() bumps epoch, clears all slots/owners/ops, and
 *     volatile-scrubs the full backing pool.
 */
#ifndef WPU_RES_STORE_H
#define WPU_RES_STORE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Hard maximums (fixed metadata arrays; configurable limits in
 * wpu_res_config_t may be set lower, but not higher). */
#define WPU_RES_MAX_HANDLES 16u
#define WPU_RES_MAX_OWNERS 4u
#define WPU_RES_MAX_POOL_BYTES (64u * 1024u)
#define WPU_RES_POOL_ALIGN 8u

/* Sensible RP2350 defaults used by wpu_res_config_default() and by
 * wpu_res_store_init(..., NULL). */
#define WPU_RES_DEFAULT_MAX_HANDLES WPU_RES_MAX_HANDLES
#define WPU_RES_DEFAULT_MAX_OWNERS WPU_RES_MAX_OWNERS
#define WPU_RES_DEFAULT_MAX_POOL_BYTES WPU_RES_MAX_POOL_BYTES
#define WPU_RES_DEFAULT_MAX_OWNER_BYTES (16u * 1024u)
#define WPU_RES_DEFAULT_MAX_OWNER_HANDLES 8u
#define WPU_RES_DEFAULT_MAX_ALLOC_BYTES (16u * 1024u)

/* 32-bit handle packing layout.  handle == 0 is reserved invalid. */
#define WPU_RES_HANDLE_INVALID 0u
#define WPU_RES_SLOT_BITS 4u
#define WPU_RES_SLOT_MASK 0xFu
#define WPU_RES_EPOCH_SHIFT 4u
#define WPU_RES_EPOCH_BITS 12u
#define WPU_RES_EPOCH_MASK 0xFFFu
#define WPU_RES_GEN_SHIFT 16u
#define WPU_RES_GEN_BITS 16u
#define WPU_RES_GEN_MASK 0xFFFFu

#define WPU_RES_HANDLE_MAKE(epoch, gen, slot)                              \
    ((((uint32_t)(gen) & WPU_RES_GEN_MASK) << WPU_RES_GEN_SHIFT) |         \
     (((uint32_t)(epoch) & WPU_RES_EPOCH_MASK) << WPU_RES_EPOCH_SHIFT) |   \
     ((uint32_t)(slot) & WPU_RES_SLOT_MASK))
#define WPU_RES_HANDLE_SLOT(h)                                             \
    ((uint32_t)(h) & WPU_RES_SLOT_MASK)
#define WPU_RES_HANDLE_EPOCH(h)                                            \
    (((uint32_t)(h) >> WPU_RES_EPOCH_SHIFT) & WPU_RES_EPOCH_MASK)
#define WPU_RES_HANDLE_GENERATION(h)                                       \
    (((uint32_t)(h) >> WPU_RES_GEN_SHIFT) & WPU_RES_GEN_MASK)

typedef enum {
    WPU_RES_OK = 0,
    WPU_RES_ERR_PARAM = 1,
    WPU_RES_ERR_TOO_BIG = 2,
    WPU_RES_ERR_FULL = 3,
    WPU_RES_ERR_STALE = 4,
    WPU_RES_ERR_OWNER = 5,
    WPU_RES_ERR_RANGE = 6,
    WPU_RES_ERR_BAD_STATE = 7,
    WPU_RES_ERR_BUSY = 8,
    WPU_RES_ERR_CANCELLED = 9
} wpu_res_status_t;

typedef struct {
    uint32_t max_handles;        /* 1..WPU_RES_MAX_HANDLES */
    uint32_t max_owners;         /* 1..WPU_RES_MAX_OWNERS */
    uint32_t max_pool_bytes;     /* 1..WPU_RES_MAX_POOL_BYTES; usable cap */
    uint32_t max_owner_bytes;    /* 1..WPU_RES_MAX_POOL_BYTES */
    uint32_t max_owner_handles;  /* 1..max_handles */
    uint32_t max_alloc_bytes;    /* 1..WPU_RES_MAX_POOL_BYTES */
} wpu_res_config_t;

typedef struct {
    uint32_t epoch;
    uint32_t pool_bytes;          /* caller backing bytes */
    uint32_t pool_cap_bytes;      /* usable bytes = min(pool_bytes, max_pool_bytes) */
    uint32_t used_bytes;
    uint32_t free_bytes;
    uint32_t active_handles;
    uint32_t active_owners;
    uint32_t active_ops;
    uint32_t cancelled_ops;
    uint32_t max_handles;
    uint32_t max_owners;
    uint32_t max_pool_bytes;
    uint32_t max_owner_bytes;
    uint32_t max_owner_handles;
    uint32_t max_alloc_bytes;
    uint32_t total_allocs;        /* successful allocs since init */
    uint32_t total_frees;         /* successful frees since init */
    uint32_t total_reaps;         /* reap calls that reclaimed >=1 handle */
    uint32_t total_resets;        /* reset_all calls since init */
    uint32_t total_cancels;       /* handles marked cancelled since init */
    uint32_t high_water_bytes;    /* max used_bytes observed */
    uint32_t generation_wraps;    /* slot generation wraps skipping zero */
    uint32_t epoch_wraps;         /* reset_all epoch wraps skipping zero */
} wpu_res_stats_t;

typedef struct {
    uint32_t owner_id;
    uint32_t present;             /* 1 if owner has tracked resources/ops */
    uint32_t handles;
    uint32_t used_bytes;
    uint32_t max_bytes;
    uint32_t max_handles;
    uint32_t active_ops;
    uint32_t cancelled_ops;
} wpu_res_owner_stats_t;

/* Internal slot/owner state.  Treat layout as private except for
 * static allocation and white-box generation-wrap tests; only the
 * functions below may mutate it. */
typedef struct {
    uint32_t offset;              /* byte offset into backing pool */
    uint32_t size;
    uint32_t owner_id;
    uint32_t kind_tag;
    uint16_t generation;          /* nonzero when active */
    uint8_t active;
    uint8_t op_active;
    uint8_t op_cancelled;
    uint8_t reserved;
} wpu_res_slot_t;

typedef struct {
    uint32_t owner_id;            /* 0 = unused owner record */
    uint32_t used_bytes;
    uint32_t handles;
    uint32_t active_ops;
    uint32_t cancelled_ops;
} wpu_res_owner_rec_t;

typedef struct {
    uint8_t *pool;
    uint32_t pool_bytes;
    uint32_t pool_cap_bytes;
    uint32_t used_bytes;
    uint32_t epoch;
    wpu_res_config_t cfg;
    wpu_res_slot_t slots[WPU_RES_MAX_HANDLES];
    wpu_res_owner_rec_t owners[WPU_RES_MAX_OWNERS];
    uint32_t total_allocs;
    uint32_t total_frees;
    uint32_t total_reaps;
    uint32_t total_resets;
    uint32_t total_cancels;
    uint32_t high_water_bytes;
    uint32_t generation_wraps;
    uint32_t epoch_wraps;
} wpu_res_store_t;

/* Fill *cfg with the RP2350 defaults.  NULL is ignored. */
void wpu_res_config_default(wpu_res_config_t *cfg);

/* Initialize a store over a caller-owned backing pool.  cfg == NULL
 * selects wpu_res_config_default().  Validates store/pool alignment,
 * pool_bytes (nonzero, multiple of WPU_RES_POOL_ALIGN, <=
 * WPU_RES_MAX_POOL_BYTES), and all cfg ceilings.  Zeroes metadata and
 * volatile-scrubs the entire backing pool via wpu_res_store_t's
 * volatile scrubber.  On failure returns PARAM and, when the store
 * pointer is aligned, leaves the store metadata zeroed. */
wpu_res_status_t wpu_res_store_init(wpu_res_store_t *store, uint8_t *pool_buf,
                                    size_t pool_bytes,
                                    const wpu_res_config_t *cfg);

/* Allocate a zero-initialized object of `size` bytes.  On success
 * writes a nonzero opaque generation-tagged handle to *handle_out;
 * *handle_out is untouched on failure. */
wpu_res_status_t wpu_res_alloc(wpu_res_store_t *store, uint32_t owner_id,
                               size_t size, uint32_t kind_tag,
                               uint32_t *handle_out);

/* Explicit bounds-checked copy-in write and copy-out read.  off/len are
 * checked with overflow-safe arithmetic against the resource size.
 * Failures (including cancelled op) leave pool and dst untouched. */
wpu_res_status_t wpu_res_write(wpu_res_store_t *store, uint32_t owner_id,
                               uint32_t handle, size_t off,
                               const uint8_t *data, size_t len);
wpu_res_status_t wpu_res_read(wpu_res_store_t *store, uint32_t owner_id,
                              uint32_t handle, size_t off,
                              uint8_t *dst, size_t len);

/* Read-only zero-copy slice inspection.  Returns a pointer into the
 * store's backing pool and the resource length.  The pointer is valid
 * only while the handle remains valid/uncancelled and until any
 * mutating store call; callers must not retain it across calls.
 * On error *ptr_out = NULL and *len_out = 0 when non-NULL. */
wpu_res_status_t wpu_res_peek_ro(const wpu_res_store_t *store,
                                 uint32_t owner_id, uint32_t handle,
                                 const uint8_t **ptr_out, size_t *len_out);

/* Free one handle: volatile-scrubs its payload, clears its slot/op
 * state, compacts live payloads toward offset 0, and volatile-scrubs
 * all vacated pool bytes.  Old handle is permanently STALE.  Allowed
 * during an active op (aborts it). */
wpu_res_status_t wpu_res_free(wpu_res_store_t *store, uint32_t owner_id,
                              uint32_t handle);

/* In-flight operation tracking.  begin_op succeeds once per handle;
 * end_op clears op state and returns CANCELLED if it was cancelled,
 * else OK. */
wpu_res_status_t wpu_res_begin_op(wpu_res_store_t *store, uint32_t owner_id,
                                  uint32_t handle);
wpu_res_status_t wpu_res_end_op(wpu_res_store_t *store, uint32_t owner_id,
                                uint32_t handle);

/* Mark one handle's active op cancelled (OWNER/STALE/BAD_STATE checked
 * in that order).  Idempotent while the op is already cancelled. */
wpu_res_status_t wpu_res_cancel_op(wpu_res_store_t *store, uint32_t owner_id,
                                   uint32_t handle);

/* Mark every active op of owner_id cancelled.  Returns OWNER if the
 * owner has no tracked resources (e.g. wrong owner / already reaped). */
wpu_res_status_t wpu_res_cancel_owner(wpu_res_store_t *store,
                                      uint32_t owner_id);

/* Automatic owner cleanup: reclaims 100% of owner_id's handles and
 * bytes, volatile-scrubs them, clears its owner record and op state,
 * and compacts the pool.  Reclaimed outputs are zero when no owner
 * record exists (idempotent, wrong-owner isolation); other owners are
 * untouched.  Both reclaimed output pointers must be non-NULL. */
wpu_res_status_t wpu_res_reap_owner(wpu_res_store_t *store, uint32_t owner_id,
                                    uint32_t *reclaimed_handles,
                                    uint32_t *reclaimed_bytes);

/* Invalidate every handle by bumping the global epoch (skipping zero
 * on wrap), clear all slots/owners/ops, and volatile-scrub the entire
 * backing pool (including bytes above pool_cap_bytes). */
wpu_res_status_t wpu_res_reset_all(wpu_res_store_t *store);

/* Snapshot current/lifetime stats for the store, or state for one
 * owner (present=0 with zero counters if absent). */
wpu_res_status_t wpu_res_stats(const wpu_res_store_t *store,
                               wpu_res_stats_t *out);
wpu_res_status_t wpu_res_owner_stats(const wpu_res_store_t *store,
                                     uint32_t owner_id,
                                     wpu_res_owner_stats_t *out);

#ifdef __cplusplus
}
#endif

#endif /* WPU_RES_STORE_H */
