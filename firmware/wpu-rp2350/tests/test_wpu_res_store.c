/* test_wpu_res_store.c - A2-4167 exhaustive HOST tests for the GH #102
 * Slice 1 bounded, persistent, owner-scoped Core-0 WPU resource store.
 *
 * Covers quotas/TOO_BIG/PARAM, generation/epoch stale handles (including
 * forced wrap), cross-owner isolation, overflow-safe bounds, volatile
 * scrub/compaction remanence, in-flight cancellation and free/reap during
 * active ops, and >=500 randomized fragmentation/reclaim operations. */
#include "wpu_res_store.h"

#include <stdio.h>
#include <string.h>

static unsigned checks;
static unsigned failures;

#define CHECK(cond, msg)                                                     \
    do {                                                                     \
        checks++;                                                            \
        if (!(cond)) {                                                       \
            failures++;                                                      \
            printf("FAIL: %s (%s:%d)\n", (msg), __FILE__, __LINE__);         \
        }                                                                    \
    } while (0)

static int all_zero(const uint8_t *p, size_t n)
{
    size_t i;

    for (i = 0u; i < n; i++) {
        if (p[i] != 0u)
            return 0;
    }
    return 1;
}

static void fill_pattern(uint8_t *buf, size_t n, uint8_t seed)
{
    size_t i;

    for (i = 0u; i < n; i++)
        buf[i] = (uint8_t)(0x21u + ((seed + (unsigned)(i * 37u)) % 0xD0u));
}

static int contains_pattern(const uint8_t *hay, size_t hlen,
                            const uint8_t *needle, size_t nlen)
{
    size_t i;

    if (nlen == 0u || nlen > hlen)
        return 0;
    for (i = 0u; i + nlen <= hlen; i++) {
        if (memcmp(hay + i, needle, nlen) == 0)
            return 1;
    }
    return 0;
}

/* Verify full storage invariants, including raw zero-scrub of every
 * inactive byte and owner-record accounting. */
static int pool_is_hygienic(const wpu_res_store_t *st)
{
    uint32_t i;
    uint32_t s;
    uint32_t o;
    uint32_t sum = 0u;
    uint32_t covered = 0u;

    if (st->pool == NULL || st->used_bytes > st->pool_cap_bytes ||
        st->pool_cap_bytes > st->pool_bytes)
        return 0;
    for (s = 0u; s < st->cfg.max_handles; s++) {
        const wpu_res_slot_t *slot = &st->slots[s];

        if (slot->active != 0u) {
            if (slot->size == 0u || slot->owner_id == 0u ||
                slot->generation == 0u)
                return 0;
            if (slot->op_active == 0u && slot->op_cancelled != 0u)
                return 0;
            if ((uint64_t)slot->offset + (uint64_t)slot->size >
                (uint64_t)st->used_bytes)
                return 0;
            sum += slot->size;
        } else {
            if (slot->offset != 0u || slot->size != 0u ||
                slot->owner_id != 0u || slot->kind_tag != 0u ||
                slot->op_active != 0u || slot->op_cancelled != 0u ||
                slot->reserved != 0u)
                return 0;
        }
    }
    if (sum != st->used_bytes)
        return 0;
    for (i = 0u; i < st->pool_bytes; i++) {
        int live = 0;

        for (s = 0u; s < st->cfg.max_handles; s++) {
            const wpu_res_slot_t *slot = &st->slots[s];

            if (slot->active != 0u && i >= slot->offset &&
                i < slot->offset + slot->size) {
                live = 1;
                break;
            }
        }
        if (i < st->pool_cap_bytes) {
            if (live)
                covered++;
            else if (st->pool[i] != 0u)
                return 0;
        } else if (st->pool[i] != 0u) {
            return 0;
        }
    }
    if (covered != st->used_bytes)
        return 0;
    for (o = 0u; o < st->cfg.max_owners; o++) {
        const wpu_res_owner_rec_t *owner = &st->owners[o];
        uint32_t handles = 0u;
        uint32_t bytes = 0u;
        uint32_t active_ops = 0u;
        uint32_t cancelled = 0u;

        for (s = 0u; s < st->cfg.max_handles; s++) {
            const wpu_res_slot_t *slot = &st->slots[s];

            if (slot->active != 0u && slot->owner_id == owner->owner_id) {
                handles++;
                bytes += slot->size;
                if (slot->op_active != 0u) {
                    active_ops++;
                    if (slot->op_cancelled != 0u)
                        cancelled++;
                }
            }
        }
        if (owner->owner_id == 0u) {
            if (owner->handles != 0u || owner->used_bytes != 0u ||
                owner->active_ops != 0u || owner->cancelled_ops != 0u)
                return 0;
        } else if (owner->handles == 0u || handles != owner->handles ||
                   bytes != owner->used_bytes ||
                   active_ops != owner->active_ops ||
                   cancelled != owner->cancelled_ops) {
            return 0;
        }
    }
    return 1;
}

static void init_ok(wpu_res_store_t *st, uint8_t *pool, size_t len,
                    const wpu_res_config_t *cfg)
{
    CHECK(wpu_res_store_init(st, pool, len, cfg) == WPU_RES_OK,
          "store init succeeds");
}

static void expect_init_param(wpu_res_store_t *st, uint8_t *pool,
                              size_t len, const wpu_res_config_t *cfg,
                              const char *msg)
{
    memset(st, 0xCC, sizeof *st);
    CHECK(wpu_res_store_init(st, pool, len, cfg) == WPU_RES_ERR_PARAM, msg);
    CHECK(all_zero((const uint8_t *)st, sizeof *st),
          "failed init zeroes metadata");
}

static void expect_bad_cfg(wpu_res_store_t *st, uint8_t *pool, size_t len,
                           wpu_res_config_t *cfg, const char *msg)
{
    expect_init_param(st, pool, len, cfg, msg);
}

static wpu_res_config_t default_cfg(void)
{
    wpu_res_config_t cfg;

    wpu_res_config_default(&cfg);
    return cfg;
}

static void test_init_and_defaults(void)
{
    static _Alignas(8) uint8_t pool[512];
    static _Alignas(8) uint8_t misaligned_storage[sizeof(wpu_res_store_t) + 8];
    static wpu_res_store_t st;
    wpu_res_config_t cfg;
    wpu_res_config_t def;
    wpu_res_stats_t stats;
    wpu_res_owner_stats_t ostate;
    wpu_res_store_t *misaligned_store;
    uint32_t h = 0xDEADBEEFu;

    wpu_res_config_default(NULL);
    def = default_cfg();
    CHECK(def.max_handles == WPU_RES_DEFAULT_MAX_HANDLES,
          "default max handles");
    CHECK(def.max_owners == WPU_RES_DEFAULT_MAX_OWNERS,
          "default max owners");
    CHECK(def.max_pool_bytes == WPU_RES_DEFAULT_MAX_POOL_BYTES,
          "default max pool");
    CHECK(def.max_owner_bytes == WPU_RES_DEFAULT_MAX_OWNER_BYTES,
          "default max owner bytes");
    CHECK(def.max_owner_handles == WPU_RES_DEFAULT_MAX_OWNER_HANDLES,
          "default max owner handles");
    CHECK(def.max_alloc_bytes == WPU_RES_DEFAULT_MAX_ALLOC_BYTES,
          "default max alloc");
    CHECK(def.max_handles <= WPU_RES_MAX_HANDLES &&
              def.max_owners <= WPU_RES_MAX_OWNERS &&
              def.max_pool_bytes <= WPU_RES_MAX_POOL_BYTES,
          "defaults within hard limits");

    memset(pool, 0xA5, sizeof pool);
    memset(&st, 0xCC, sizeof st);
    CHECK(wpu_res_store_init(&st, pool, sizeof pool, NULL) == WPU_RES_OK,
          "default init");
    CHECK(st.pool == pool && st.pool_bytes == 512u &&
              st.pool_cap_bytes == 512u,
          "init stores backing coordinates");
    CHECK(st.epoch == 1u && st.used_bytes == 0u, "init epoch/used");
    CHECK(all_zero(pool, sizeof pool), "init volatile-scrubs pool");
    CHECK(wpu_res_stats(&st, &stats) == WPU_RES_OK, "stats on init");
    CHECK(stats.epoch == 1u && stats.pool_bytes == 512u &&
              stats.pool_cap_bytes == 512u && stats.used_bytes == 0u &&
              stats.free_bytes == 512u,
          "stats pool accounting");
    CHECK(stats.active_handles == 0u && stats.active_owners == 0u &&
              stats.active_ops == 0u && stats.cancelled_ops == 0u,
          "stats zero active on init");
    CHECK(stats.max_handles == def.max_handles &&
              stats.max_owners == def.max_owners &&
              stats.max_pool_bytes == def.max_pool_bytes &&
              stats.max_owner_bytes == def.max_owner_bytes &&
              stats.max_owner_handles == def.max_owner_handles &&
              stats.max_alloc_bytes == def.max_alloc_bytes,
          "stats echo config ceilings");
    CHECK(wpu_res_owner_stats(&st, 7u, &ostate) == WPU_RES_OK,
          "owner stats absent");
    CHECK(ostate.owner_id == 7u && ostate.present == 0u &&
              ostate.handles == 0u && ostate.used_bytes == 0u &&
              ostate.max_bytes == def.max_owner_bytes &&
              ostate.max_handles == def.max_owner_handles,
          "absent owner zero counters plus limits");
    CHECK(wpu_res_owner_stats(&st, 0u, &ostate) == WPU_RES_ERR_PARAM,
          "owner stats rejects owner 0");

    CHECK(wpu_res_alloc(&st, 7u, 32u, 0xABCu, &h) == WPU_RES_OK,
          "default alloc");
    CHECK(h != 0u && WPU_RES_HANDLE_SLOT(h) == 0u &&
              WPU_RES_HANDLE_EPOCH(h) == 1u &&
              WPU_RES_HANDLE_GENERATION(h) == 1u,
          "handle packing initial epoch/gen/slot");
    CHECK(st.slots[0].kind_tag == 0xABCu && st.slots[0].size == 32u &&
              st.slots[0].owner_id == 7u && st.slots[0].active == 1u,
          "slot metadata");
    CHECK(wpu_res_owner_stats(&st, 7u, &ostate) == WPU_RES_OK &&
              ostate.present == 1u && ostate.handles == 1u &&
              ostate.used_bytes == 32u,
          "owner stats after alloc");
    CHECK(wpu_res_free(&st, 7u, h) == WPU_RES_OK, "default free");
    CHECK(st.slots[0].active == 0u && st.slots[0].size == 0u &&
              st.slots[0].offset == 0u && st.slots[0].owner_id == 0u &&
              st.slots[0].kind_tag == 0u && st.slots[0].generation == 1u,
          "free clears slot except generation");
    CHECK(pool_is_hygienic(&st), "hygiene after default free");
    CHECK(wpu_res_owner_stats(&st, 7u, &ostate) == WPU_RES_OK &&
              ostate.present == 0u,
          "last free releases owner record");

    /* Config ceiling lower than the backing buffer: bytes above pool cap
     * are scrubbed and remain unused/zero. */
    cfg = def;
    cfg.max_pool_bytes = 256u;
    cfg.max_owner_bytes = 256u;
    cfg.max_alloc_bytes = 256u;
    memset(pool, 0x5A, sizeof pool);
    CHECK(wpu_res_store_init(&st, pool, sizeof pool, &cfg) == WPU_RES_OK,
          "init with pool cap below backing");
    CHECK(st.pool_cap_bytes == 256u && st.pool_bytes == 512u,
          "usable pool cap is min(backing, cfg max)");
    CHECK(all_zero(pool, sizeof pool), "init scrubs backing above cap");
    h = 0xCAFEBABEu;
    CHECK(wpu_res_alloc(&st, 1u, 256u, 1u, &h) == WPU_RES_OK,
          "alloc fills usable pool cap");
    CHECK(h != 0u, "full-cap alloc returns handle");
    CHECK(wpu_res_free(&st, 1u, h) == WPU_RES_OK, "free full-cap handle");
    CHECK(wpu_res_reset_all(&st) == WPU_RES_OK, "reset with cap");
    CHECK(all_zero(pool, sizeof pool), "reset scrubs full backing pool");

    /* Invalid store/pool/config combinations fail closed with PARAM. */
    CHECK(wpu_res_store_init(NULL, pool, sizeof pool, NULL) ==
              WPU_RES_ERR_PARAM,
          "init NULL store");
    expect_init_param(&st, NULL, sizeof pool, NULL, "init NULL pool");
    expect_init_param(&st, pool, 0u, NULL, "init zero pool bytes");
    expect_init_param(&st, pool, 7u, NULL, "init unaligned pool length");
    expect_init_param(&st, pool, (size_t)WPU_RES_MAX_POOL_BYTES + 8u, NULL,
                      "init pool above hard max");
    expect_init_param(&st, pool + 1, sizeof(pool) - 8u, NULL,
                      "init misaligned pool");
    misaligned_store =
        (wpu_res_store_t *)(void *)(misaligned_storage + 1);
    CHECK(wpu_res_store_init(misaligned_store, pool, sizeof pool, NULL) ==
              WPU_RES_ERR_PARAM,
          "init misaligned store");

    cfg = def;
    cfg.max_handles = 0u;
    expect_bad_cfg(&st, pool, sizeof pool, &cfg, "cfg handles zero");
    cfg = def;
    cfg.max_handles = WPU_RES_MAX_HANDLES + 1u;
    expect_bad_cfg(&st, pool, sizeof pool, &cfg, "cfg handles above hard max");
    cfg = def;
    cfg.max_owners = 0u;
    expect_bad_cfg(&st, pool, sizeof pool, &cfg, "cfg owners zero");
    cfg = def;
    cfg.max_owners = WPU_RES_MAX_OWNERS + 1u;
    expect_bad_cfg(&st, pool, sizeof pool, &cfg, "cfg owners above hard max");
    cfg = def;
    cfg.max_pool_bytes = 0u;
    expect_bad_cfg(&st, pool, sizeof pool, &cfg, "cfg max pool zero");
    cfg = def;
    cfg.max_pool_bytes = WPU_RES_MAX_POOL_BYTES + 1u;
    expect_bad_cfg(&st, pool, sizeof pool, &cfg, "cfg max pool above hard max");
    cfg = def;
    cfg.max_owner_bytes = 0u;
    expect_bad_cfg(&st, pool, sizeof pool, &cfg, "cfg owner bytes zero");
    cfg = def;
    cfg.max_owner_bytes = WPU_RES_MAX_POOL_BYTES + 1u;
    expect_bad_cfg(&st, pool, sizeof pool, &cfg,
                   "cfg owner bytes above hard max");
    cfg = def;
    cfg.max_owner_handles = 0u;
    expect_bad_cfg(&st, pool, sizeof pool, &cfg, "cfg owner handles zero");
    cfg = def;
    cfg.max_owner_handles = cfg.max_handles + 1u;
    expect_bad_cfg(&st, pool, sizeof pool, &cfg,
                   "cfg owner handles above max handles");
    cfg = def;
    cfg.max_alloc_bytes = 0u;
    expect_bad_cfg(&st, pool, sizeof pool, &cfg, "cfg max alloc zero");
    cfg = def;
    cfg.max_alloc_bytes = WPU_RES_MAX_POOL_BYTES + 1u;
    expect_bad_cfg(&st, pool, sizeof pool, &cfg,
                   "cfg max alloc above hard max");
}

static void test_quotas_and_param(void)
{
    static _Alignas(8) uint8_t pool[256];
    static wpu_res_store_t st;
    wpu_res_config_t cfg;
    wpu_res_config_t def = default_cfg();
    wpu_res_stats_t stats;
    wpu_res_owner_stats_t ostate;
    uint32_t h1 = 0u;
    uint32_t h2 = 0u;
    uint32_t out;
    uint32_t rh = 0u;
    uint32_t rb = 0u;

    memset(&st, 0, sizeof st);
    out = 0xDEADBEEFu;
    CHECK(wpu_res_alloc(&st, 1u, 8u, 0u, &out) == WPU_RES_ERR_PARAM &&
              out == 0xDEADBEEFu,
          "alloc rejects uninitialized store");
    CHECK(wpu_res_write(&st, 1u, 1u, 0u, (const uint8_t *)"x", 1u) ==
              WPU_RES_ERR_PARAM,
          "write rejects uninitialized store");
    CHECK(wpu_res_reset_all(NULL) == WPU_RES_ERR_PARAM,
          "reset NULL store");
    CHECK(wpu_res_stats(NULL, &stats) == WPU_RES_ERR_PARAM,
          "stats NULL store");
    CHECK(wpu_res_stats(&st, NULL) == WPU_RES_ERR_PARAM,
          "stats NULL out");
    CHECK(wpu_res_owner_stats(NULL, 1u, &ostate) == WPU_RES_ERR_PARAM,
          "owner stats NULL store");
    CHECK(wpu_res_owner_stats(&st, 1u, NULL) == WPU_RES_ERR_PARAM,
          "owner stats NULL out");
    CHECK(wpu_res_reap_owner(NULL, 1u, &rh, &rb) == WPU_RES_ERR_PARAM,
          "reap NULL store");
    CHECK(wpu_res_reap_owner(&st, 0u, &rh, &rb) == WPU_RES_ERR_PARAM,
          "reap owner 0");
    CHECK(wpu_res_cancel_owner(NULL, 1u) == WPU_RES_ERR_PARAM,
          "cancel owner NULL store");
    CHECK(wpu_res_cancel_owner(&st, 0u) == WPU_RES_ERR_PARAM,
          "cancel owner 0");

    /* Config A: configurable small ceilings. */
    cfg = def;
    cfg.max_handles = 4u;
    cfg.max_owners = 2u;
    cfg.max_pool_bytes = 256u;
    cfg.max_owner_bytes = 128u;
    cfg.max_owner_handles = 2u;
    cfg.max_alloc_bytes = 64u;
    init_ok(&st, pool, sizeof pool, &cfg);

    out = 0xDEADBEEFu;
    CHECK(wpu_res_alloc(NULL, 1u, 8u, 0u, &out) == WPU_RES_ERR_PARAM &&
              out == 0xDEADBEEFu,
          "alloc NULL store");
    CHECK(wpu_res_alloc(&st, 0u, 8u, 0u, &out) == WPU_RES_ERR_PARAM &&
              out == 0xDEADBEEFu,
          "alloc owner 0");
    CHECK(wpu_res_alloc(&st, 1u, 0u, 0u, &out) == WPU_RES_ERR_PARAM &&
              out == 0xDEADBEEFu,
          "alloc size 0");
    CHECK(wpu_res_alloc(&st, 1u, 8u, 0u, NULL) == WPU_RES_ERR_PARAM,
          "alloc NULL handle out");
    CHECK(wpu_res_alloc(&st, 1u, 65u, 0u, &out) == WPU_RES_ERR_TOO_BIG &&
              out == 0xDEADBEEFu,
          "alloc above max single object");
    CHECK(wpu_res_alloc(&st, 1u, 129u, 0u, &out) == WPU_RES_ERR_TOO_BIG &&
              out == 0xDEADBEEFu,
          "alloc above max owner bytes TOO_BIG");
    CHECK(wpu_res_alloc(&st, 1u, 257u, 0u, &out) == WPU_RES_ERR_TOO_BIG &&
              out == 0xDEADBEEFu,
          "alloc above pool cap TOO_BIG");
#if SIZE_MAX > UINT32_MAX
    CHECK(wpu_res_alloc(&st, 1u, (size_t)UINT32_MAX + 1u, 0u, &out) ==
                  WPU_RES_ERR_TOO_BIG &&
              out == 0xDEADBEEFu,
          "alloc size above uint32 TOO_BIG");
#endif
    CHECK(wpu_res_alloc(&st, 1u, SIZE_MAX, 0u, &out) == WPU_RES_ERR_TOO_BIG &&
              out == 0xDEADBEEFu,
          "alloc SIZE_MAX TOO_BIG");
    CHECK(wpu_res_alloc(&st, 1u, 128u, 0u, &out) == WPU_RES_ERR_TOO_BIG,
          "alloc owner ceiling TOO_BIG before quota");
    CHECK(wpu_res_alloc(&st, 1u, 64u, 0u, &out) == WPU_RES_OK,
          "alloc at single/owner ceiling succeeds");
    h1 = out;
    CHECK(wpu_res_free(&st, 1u, h1) == WPU_RES_OK, "cleanup h1");
    CHECK(pool_is_hygienic(&st), "hygiene after quota params");

    /* Distinct single-object TOO_BIG, per-owner TOO_BIG, pool TOO_BIG. */
    cfg = def;
    cfg.max_handles = 4u;
    cfg.max_owners = 2u;
    cfg.max_pool_bytes = 256u;
    cfg.max_owner_bytes = 64u;
    cfg.max_owner_handles = 4u;
    cfg.max_alloc_bytes = 128u;
    init_ok(&st, pool, sizeof pool, &cfg);
    out = 7u;
    CHECK(wpu_res_alloc(&st, 1u, 65u, 0u, &out) == WPU_RES_ERR_TOO_BIG &&
              out == 7u,
          "single object fits alloc but exceeds owner max TOO_BIG");
    cfg.max_pool_bytes = 128u;
    cfg.max_owner_bytes = 256u;
    cfg.max_alloc_bytes = 256u;
    init_ok(&st, pool, sizeof pool, &cfg);
    out = 8u;
    CHECK(wpu_res_alloc(&st, 1u, 129u, 0u, &out) == WPU_RES_ERR_TOO_BIG &&
              out == 8u,
          "single object fits alloc/owner but exceeds pool max TOO_BIG");
    CHECK(wpu_res_alloc(&st, 1u, 128u, 0u, &out) == WPU_RES_OK,
          "alloc at pool cap succeeds");
    CHECK(wpu_res_free(&st, 1u, out) == WPU_RES_OK, "free 128");

    /* Per-owner handle quota FULL. */
    cfg = def;
    cfg.max_handles = 4u;
    cfg.max_owners = 2u;
    cfg.max_pool_bytes = 256u;
    cfg.max_owner_bytes = 128u;
    cfg.max_owner_handles = 2u;
    cfg.max_alloc_bytes = 64u;
    init_ok(&st, pool, sizeof pool, &cfg);
    h1 = 0u;
    h2 = 0u;
    CHECK(wpu_res_alloc(&st, 1u, 16u, 0u, &h1) == WPU_RES_OK,
          "owner handle quota h1");
    CHECK(wpu_res_alloc(&st, 1u, 16u, 0u, &h2) == WPU_RES_OK,
          "owner handle quota h2");
    out = 0x99u;
    CHECK(wpu_res_alloc(&st, 1u, 16u, 0u, &out) == WPU_RES_ERR_FULL &&
              out == 0x99u,
          "per-owner handle quota exhausted FULL");
    CHECK(wpu_res_free(&st, 1u, h1) == WPU_RES_OK, "free h1 for owner quota");
    CHECK(wpu_res_alloc(&st, 1u, 16u, 0u, &out) == WPU_RES_OK,
          "owner handle quota freed");
    CHECK(wpu_res_free(&st, 1u, h2) == WPU_RES_OK, "free h2");
    CHECK(wpu_res_free(&st, 1u, out) == WPU_RES_OK, "free h3");
    CHECK(pool_is_hygienic(&st), "hygiene after owner handle quota");

    /* Per-owner byte quota FULL (request fits single/all ceilings). */
    cfg = def;
    cfg.max_handles = 4u;
    cfg.max_owners = 2u;
    cfg.max_pool_bytes = 256u;
    cfg.max_owner_bytes = 100u;
    cfg.max_owner_handles = 4u;
    cfg.max_alloc_bytes = 100u;
    init_ok(&st, pool, sizeof pool, &cfg);
    h1 = 0u;
    h2 = 0u;
    CHECK(wpu_res_alloc(&st, 1u, 60u, 0u, &h1) == WPU_RES_OK,
          "owner byte quota 60");
    CHECK(wpu_res_alloc(&st, 1u, 40u, 0u, &h2) == WPU_RES_OK,
          "owner byte quota 40");
    out = 0x55u;
    CHECK(wpu_res_alloc(&st, 1u, 1u, 0u, &out) == WPU_RES_ERR_FULL &&
              out == 0x55u,
          "per-owner byte quota FULL");
    CHECK(wpu_res_free(&st, 1u, h1) == WPU_RES_OK &&
              wpu_res_free(&st, 1u, h2) == WPU_RES_OK,
          "free owner byte quota handles");
    CHECK(wpu_res_alloc(&st, 1u, 100u, 0u, &h1) == WPU_RES_OK,
          "full owner ceiling single alloc");
    out = 0x66u;
    CHECK(wpu_res_alloc(&st, 1u, 1u, 0u, &out) == WPU_RES_ERR_FULL,
          "owner ceiling +1 FULL");
    CHECK(wpu_res_free(&st, 1u, h1) == WPU_RES_OK, "free owner ceiling");

    /* Global pool byte quota FULL. */
    cfg = def;
    cfg.max_handles = 4u;
    cfg.max_owners = 2u;
    cfg.max_pool_bytes = 128u;
    cfg.max_owner_bytes = 128u;
    cfg.max_owner_handles = 4u;
    cfg.max_alloc_bytes = 128u;
    init_ok(&st, pool, sizeof pool, &cfg);
    h1 = 0u;
    h2 = 0u;
    CHECK(wpu_res_alloc(&st, 1u, 64u, 0u, &h1) == WPU_RES_OK,
          "pool quota 64 owner1");
    CHECK(wpu_res_alloc(&st, 2u, 32u, 0u, &h2) == WPU_RES_OK,
          "pool quota 32 owner2");
    out = 0x44u;
    CHECK(wpu_res_alloc(&st, 1u, 40u, 0u, &out) == WPU_RES_ERR_FULL &&
              out == 0x44u,
          "global pool byte quota FULL");
    CHECK(wpu_res_free(&st, 1u, h1) == WPU_RES_OK, "free pool quota 64");
    h1 = 0u;
    CHECK(wpu_res_alloc(&st, 1u, 64u, 0u, &h1) == WPU_RES_OK,
          "pool quota 64 after free");
    CHECK(wpu_res_alloc(&st, 1u, 32u, 0u, &out) == WPU_RES_OK,
          "pool quota fills exactly 128");
    h2 = 0u;
    out = 0x33u;
    CHECK(wpu_res_alloc(&st, 1u, 1u, 0u, &out) == WPU_RES_ERR_FULL,
          "global pool exact-full FULL");
    CHECK(wpu_res_stats(&st, &stats) == WPU_RES_OK &&
              stats.used_bytes == 128u && stats.active_handles == 3u &&
              stats.free_bytes == 0u,
          "stats exact full pool");
    CHECK(wpu_res_reset_all(&st) == WPU_RES_OK, "reset pool quota");
    CHECK(pool_is_hygienic(&st), "hygiene after pool quota reset");

    /* Global handle quota FULL. */
    cfg = def;
    cfg.max_handles = 3u;
    cfg.max_owners = 2u;
    cfg.max_pool_bytes = 128u;
    cfg.max_owner_bytes = 128u;
    cfg.max_owner_handles = 3u;
    cfg.max_alloc_bytes = 32u;
    init_ok(&st, pool, sizeof pool, &cfg);
    h1 = 0u;
    h2 = 0u;
    out = 0u;
    CHECK(wpu_res_alloc(&st, 1u, 8u, 0u, &h1) == WPU_RES_OK &&
              wpu_res_alloc(&st, 1u, 8u, 0u, &h2) == WPU_RES_OK &&
              wpu_res_alloc(&st, 2u, 8u, 0u, &out) == WPU_RES_OK,
          "fill global handle quota");
    {
        uint32_t out2 = 0x77u;

        CHECK(wpu_res_alloc(&st, 2u, 8u, 0u, &out2) == WPU_RES_ERR_FULL &&
                  out2 == 0x77u,
              "global handle quota FULL");
    }
    CHECK(wpu_res_free(&st, 1u, h1) == WPU_RES_OK, "free global handle");
    CHECK(wpu_res_alloc(&st, 2u, 8u, 0u, &h1) == WPU_RES_OK,
          "global handle reused");
    CHECK(wpu_res_reset_all(&st) == WPU_RES_OK, "reset handles quota");

    /* Max owners quota FULL and owner-record release. */
    cfg = def;
    cfg.max_handles = 4u;
    cfg.max_owners = 2u;
    cfg.max_pool_bytes = 128u;
    cfg.max_owner_bytes = 128u;
    cfg.max_owner_handles = 4u;
    cfg.max_alloc_bytes = 32u;
    init_ok(&st, pool, sizeof pool, &cfg);
    h1 = 0u;
    h2 = 0u;
    CHECK(wpu_res_alloc(&st, 1u, 8u, 0u, &h1) == WPU_RES_OK &&
              wpu_res_alloc(&st, 2u, 8u, 0u, &h2) == WPU_RES_OK,
          "fill max owners");
    out = 0x22u;
    CHECK(wpu_res_alloc(&st, 3u, 8u, 0u, &out) == WPU_RES_ERR_FULL &&
              out == 0x22u,
          "max owners FULL");
    CHECK(wpu_res_owner_stats(&st, 3u, &ostate) == WPU_RES_OK &&
              ostate.present == 0u,
          "failed new owner leaves no owner record");
    CHECK(wpu_res_free(&st, 1u, h1) == WPU_RES_OK, "free owner1 last handle");
    CHECK(wpu_res_alloc(&st, 3u, 8u, 0u, &h1) == WPU_RES_OK,
          "owner record released on last free");
    CHECK(wpu_res_reap_owner(&st, 3u, &rh, &rb) == WPU_RES_OK &&
              rh == 1u && rb == 8u,
          "reap owner3 outputs");
    CHECK(wpu_res_alloc(&st, 1u, 8u, 0u, &h1) == WPU_RES_OK,
          "owner record released on reap");
    CHECK(wpu_res_reap_owner(&st, 1u, NULL, &rb) == WPU_RES_ERR_PARAM &&
              wpu_res_reap_owner(&st, 1u, &rh, NULL) == WPU_RES_ERR_PARAM,
          "reap NULL output pointers");
    CHECK(wpu_res_owner_stats(&st, 3u, &ostate) == WPU_RES_OK &&
              ostate.present == 0u,
          "reap clears owner record");
    CHECK(wpu_res_owner_stats(&st, 1u, &ostate) == WPU_RES_OK &&
              ostate.present == 1u,
          "reused owner slot tracks new owner");
    CHECK(pool_is_hygienic(&st), "hygiene after owner quota tests");
}

static void test_handle_identity_and_wrap(void)
{
    static _Alignas(8) uint8_t pool[1024];
    static wpu_res_store_t st;
    wpu_res_config_t cfg;
    wpu_res_config_t def = default_cfg();
    wpu_res_stats_t stats;
    uint32_t h = 0u;
    uint32_t h2 = 0u;
    uint32_t h3 = 0u;
    uint32_t slot;
    uint32_t wraps_before;
    uint32_t epoch;
    uint32_t bad;
    uint8_t pat[32];
    uint8_t dst[32];
    uint8_t evil[32];
    const uint8_t *pp = NULL;
    size_t plen = 0u;

    cfg = def;
    cfg.max_handles = 4u;
    cfg.max_owners = 2u;
    cfg.max_pool_bytes = 512u;
    cfg.max_owner_bytes = 128u;
    cfg.max_owner_handles = 4u;
    cfg.max_alloc_bytes = 128u;
    init_ok(&st, pool, sizeof pool, &cfg);
    CHECK(all_zero(pool, sizeof pool), "identity init scrub full backing");

    CHECK(wpu_res_alloc(&st, 1u, 32u, 0x1234u, &h) == WPU_RES_OK,
          "alloc identity h");
    CHECK(h != WPU_RES_HANDLE_INVALID &&
              WPU_RES_HANDLE_SLOT(h) == 0u &&
              WPU_RES_HANDLE_EPOCH(h) == 1u &&
              WPU_RES_HANDLE_GENERATION(h) == 1u,
          "identity initial handle fields");
    fill_pattern(pat, sizeof pat, 0x11u);
    CHECK(wpu_res_write(&st, 1u, h, 0u, pat, sizeof pat) == WPU_RES_OK,
          "write h pattern");
    CHECK(wpu_res_peek_ro(&st, 1u, h, &pp, &plen) == WPU_RES_OK &&
              plen == sizeof pat && pp != NULL &&
              memcmp(pp, pat, sizeof pat) == 0,
          "peek h pattern");
    CHECK(wpu_res_free(&st, 1u, h) == WPU_RES_OK, "free h");
    CHECK(all_zero(pool, sizeof pool), "free scrubs full backing");

    memset(dst, 0xEE, sizeof dst);
    memset(evil, 0x7F, sizeof evil);
    CHECK(wpu_res_read(&st, 1u, h, 0u, dst, sizeof dst) == WPU_RES_ERR_STALE &&
              dst[0] == 0xEEu && dst[sizeof dst - 1u] == 0xEEu,
          "stale read after free");
    CHECK(wpu_res_write(&st, 1u, h, 0u, evil, sizeof evil) ==
              WPU_RES_ERR_STALE,
          "stale write after free");
    CHECK(all_zero(pool, sizeof pool), "stale write changes nothing");
    pp = (const uint8_t *)(uintptr_t)1u;
    plen = 99u;
    CHECK(wpu_res_peek_ro(&st, 1u, h, &pp, &plen) == WPU_RES_ERR_STALE &&
              pp == NULL && plen == 0u,
          "stale peek after free");
    CHECK(wpu_res_free(&st, 1u, h) == WPU_RES_ERR_STALE,
          "double free stale");
    CHECK(wpu_res_begin_op(&st, 1u, h) == WPU_RES_ERR_STALE,
          "stale begin_op");
    CHECK(wpu_res_end_op(&st, 1u, h) == WPU_RES_ERR_STALE,
          "stale end_op");
    CHECK(wpu_res_cancel_op(&st, 1u, h) == WPU_RES_ERR_STALE,
          "stale cancel_op");

    CHECK(wpu_res_alloc(&st, 1u, 32u, 2u, &h2) == WPU_RES_OK,
          "alloc h2 reuses slot");
    CHECK(WPU_RES_HANDLE_SLOT(h2) == 0u &&
              WPU_RES_HANDLE_GENERATION(h2) == 2u &&
              WPU_RES_HANDLE_EPOCH(h2) == 1u,
          "slot reuse increments generation");
    CHECK(h2 != h, "new generation handle differs");
    CHECK(wpu_res_read(&st, 1u, h, 0u, dst, sizeof pat) == WPU_RES_ERR_STALE,
          "old handle stale after slot reuse");
    CHECK(wpu_res_write(&st, 1u, h2, 0u, pat, sizeof pat) == WPU_RES_OK,
          "write reused handle");
    memset(dst, 0u, sizeof dst);
    CHECK(wpu_res_read(&st, 1u, h2, 0u, dst, sizeof pat) == WPU_RES_OK &&
              memcmp(dst, pat, sizeof pat) == 0,
          "read reused handle");
    CHECK(wpu_res_free(&st, 1u, h2) == WPU_RES_OK, "free h2");

    /* Forced generation wrap: 0xFFFE -> 0xFFFF -> 1, never 0. */
    h = 0u;
    CHECK(wpu_res_alloc(&st, 1u, 16u, 3u, &h) == WPU_RES_OK,
          "alloc for wrap test");
    CHECK(wpu_res_free(&st, 1u, h) == WPU_RES_OK, "free for wrap test");
    slot = WPU_RES_HANDLE_SLOT(h);
    st.slots[slot].generation = (uint16_t)(WPU_RES_GEN_MASK - 1u);
    wraps_before = st.generation_wraps;
    h2 = 0u;
    CHECK(wpu_res_alloc(&st, 1u, 16u, 3u, &h2) == WPU_RES_OK,
          "alloc at generation max-1");
    CHECK(WPU_RES_HANDLE_SLOT(h2) == slot &&
              WPU_RES_HANDLE_GENERATION(h2) == WPU_RES_GEN_MASK &&
              st.slots[slot].generation == (uint16_t)WPU_RES_GEN_MASK,
          "generation reaches max without wrap");
    CHECK(wpu_res_write(&st, 1u, h2, 0u, pat, 16u) == WPU_RES_OK &&
              wpu_res_read(&st, 1u, h2, 0u, dst, 16u) == WPU_RES_OK,
          "max-generation handle works");
    CHECK(wpu_res_free(&st, 1u, h2) == WPU_RES_OK, "free max generation");
    h = 0u;
    CHECK(wpu_res_alloc(&st, 1u, 16u, 3u, &h) == WPU_RES_OK,
          "alloc after forced generation max");
    CHECK(WPU_RES_HANDLE_SLOT(h) == slot &&
              WPU_RES_HANDLE_GENERATION(h) == 1u &&
              st.slots[slot].generation == 1u,
          "generation wrap skips zero");
    CHECK(st.generation_wraps == wraps_before + 1u,
          "generation wrap counted");
    CHECK(wpu_res_read(&st, 1u, h2, 0u, dst, 1u) == WPU_RES_ERR_STALE,
          "pre-wrap generation handle stale");
    CHECK(wpu_res_write(&st, 1u, h, 0u, pat, 16u) == WPU_RES_OK &&
              wpu_res_read(&st, 1u, h, 0u, dst, 16u) == WPU_RES_OK,
          "wrapped generation handle valid");
    CHECK(wpu_res_free(&st, 1u, h) == WPU_RES_OK, "free wrapped handle");

    /* Forced epoch wrap through reset_all: 0xFFF -> 1, never 0. */
    st.epoch = WPU_RES_EPOCH_MASK;
    h3 = 0u;
    CHECK(wpu_res_alloc(&st, 1u, 8u, 4u, &h3) == WPU_RES_OK,
          "alloc at forced epoch max");
    CHECK(WPU_RES_HANDLE_EPOCH(h3) == WPU_RES_EPOCH_MASK,
          "handle carries forced epoch max");
    CHECK(wpu_res_reset_all(&st) == WPU_RES_OK, "reset at forced epoch max");
    CHECK(st.epoch == 1u && st.epoch_wraps == 1u,
          "epoch wrap skips zero and counts");
    CHECK(all_zero(pool, sizeof pool), "reset scrubs backing pool");
    CHECK(wpu_res_read(&st, 1u, h3, 0u, dst, 8u) == WPU_RES_ERR_STALE,
          "pre-wrap epoch handle stale");
    CHECK(wpu_res_stats(&st, &stats) == WPU_RES_OK &&
              stats.epoch == 1u && stats.active_handles == 0u &&
              stats.active_owners == 0u && stats.active_ops == 0u &&
              stats.used_bytes == 0u && stats.total_resets >= 1u &&
              stats.epoch_wraps == 1u,
          "stats after epoch wrap reset");

    /* Normal reset_all increments epoch and invalidates handles. */
    h = 0u;
    CHECK(wpu_res_alloc(&st, 1u, 16u, 5u, &h) == WPU_RES_OK,
          "alloc before normal reset");
    epoch = st.epoch;
    CHECK(wpu_res_reset_all(&st) == WPU_RES_OK &&
              st.epoch == epoch + 1u,
          "reset increments epoch");
    CHECK(wpu_res_read(&st, 1u, h, 0u, dst, 4u) == WPU_RES_ERR_STALE,
          "handle stale after reset_all");
    CHECK(wpu_res_reset_all(&st) == WPU_RES_OK &&
              st.epoch == epoch + 2u,
          "second reset increments epoch");

    /* Tampered handles fail STALE; handle 0 is PARAM. */
    CHECK(wpu_res_alloc(&st, 1u, 16u, 6u, &h) == WPU_RES_OK,
          "alloc for tamper test");
    bad = h ^ (1u << WPU_RES_EPOCH_SHIFT);
    CHECK(wpu_res_read(&st, 1u, bad, 0u, dst, 1u) == WPU_RES_ERR_STALE,
          "tampered handle epoch stale");
    bad = h ^ (1u << WPU_RES_GEN_SHIFT);
    CHECK(wpu_res_write(&st, 1u, bad, 0u, pat, 1u) == WPU_RES_ERR_STALE,
          "tampered handle generation stale");
    bad = WPU_RES_HANDLE_MAKE(WPU_RES_HANDLE_EPOCH(h),
                              WPU_RES_HANDLE_GENERATION(h),
                              cfg.max_handles);
    CHECK(wpu_res_free(&st, 1u, bad) == WPU_RES_ERR_STALE,
          "out-of-config slot stale");
    bad = WPU_RES_HANDLE_MAKE(WPU_RES_HANDLE_EPOCH(h),
                              WPU_RES_HANDLE_GENERATION(h), 1u);
    CHECK(wpu_res_read(&st, 1u, bad, 0u, dst, 1u) == WPU_RES_ERR_STALE,
          "inactive slot handle stale");
    CHECK(wpu_res_read(&st, 1u, 0u, 0u, dst, 1u) == WPU_RES_ERR_PARAM &&
              wpu_res_write(&st, 1u, 0u, 0u, pat, 1u) ==
                  WPU_RES_ERR_PARAM &&
              wpu_res_free(&st, 1u, 0u) == WPU_RES_ERR_PARAM &&
              wpu_res_begin_op(&st, 1u, 0u) == WPU_RES_ERR_PARAM &&
              wpu_res_end_op(&st, 1u, 0u) == WPU_RES_ERR_PARAM &&
              wpu_res_cancel_op(&st, 1u, 0u) == WPU_RES_ERR_PARAM,
          "handle 0 rejected PARAM");
    CHECK(wpu_res_reset_all(&st) == WPU_RES_OK, "cleanup reset");
    CHECK(pool_is_hygienic(&st), "hygiene after handle tests");
}

static void test_cross_owner_and_cancel(void)
{
    static _Alignas(8) uint8_t pool[256];
    static wpu_res_store_t st;
    wpu_res_config_t cfg;
    wpu_res_config_t def = default_cfg();
    wpu_res_stats_t stats;
    wpu_res_owner_stats_t ostate;
    uint32_t h1 = 0u;
    uint32_t h2 = 0u;
    uint32_t h3 = 0u;
    uint32_t rh = 0u;
    uint32_t rb = 0u;
    uint8_t p1[32];
    uint8_t p2[32];
    uint8_t p3[16];
    uint8_t bad[32];
    uint8_t dst[32];
    uint8_t snap[256];
    const uint8_t *pp = NULL;
    size_t plen = 0u;

    cfg = def;
    cfg.max_handles = 4u;
    cfg.max_owners = 3u;
    cfg.max_pool_bytes = 256u;
    cfg.max_owner_bytes = 128u;
    cfg.max_owner_handles = 2u;
    cfg.max_alloc_bytes = 64u;
    init_ok(&st, pool, sizeof pool, &cfg);
    fill_pattern(p1, sizeof p1, 0x31u);
    fill_pattern(p2, sizeof p2, 0x52u);
    fill_pattern(p3, sizeof p3, 0x73u);
    memset(bad, 0x7F, sizeof bad);

    CHECK(wpu_res_alloc(&st, 1u, 32u, 1u, &h1) == WPU_RES_OK &&
              wpu_res_alloc(&st, 2u, 32u, 2u, &h2) == WPU_RES_OK,
          "alloc cross-owner handles");
    CHECK(wpu_res_write(&st, 1u, h1, 0u, p1, sizeof p1) == WPU_RES_OK &&
              wpu_res_write(&st, 2u, h2, 0u, p2, sizeof p2) == WPU_RES_OK,
          "write owner patterns");
    memcpy(snap, pool, sizeof snap);

    memset(dst, 0xEE, sizeof dst);
    CHECK(wpu_res_read(&st, 2u, h1, 0u, dst, sizeof dst) ==
                  WPU_RES_ERR_OWNER &&
              dst[0] == 0xEEu && dst[sizeof dst - 1u] == 0xEEu,
          "wrong owner read fails OWNER and leaves dst");
    CHECK(wpu_res_write(&st, 2u, h1, 0u, bad, sizeof bad) ==
              WPU_RES_ERR_OWNER,
          "wrong owner write fails OWNER");
    CHECK(memcmp(pool, snap, sizeof snap) == 0,
          "wrong owner write leaves pool untouched");
    pp = (const uint8_t *)(uintptr_t)1u;
    plen = 99u;
    CHECK(wpu_res_peek_ro(&st, 2u, h1, &pp, &plen) == WPU_RES_ERR_OWNER &&
              pp == NULL && plen == 0u,
          "wrong owner peek fails OWNER");
    CHECK(wpu_res_free(&st, 2u, h1) == WPU_RES_ERR_OWNER,
          "wrong owner free fails OWNER");
    CHECK(memcmp(pool, snap, sizeof snap) == 0,
          "wrong owner free leaves pool untouched");
    CHECK(wpu_res_begin_op(&st, 2u, h1) == WPU_RES_ERR_OWNER &&
              wpu_res_end_op(&st, 2u, h1) == WPU_RES_ERR_OWNER &&
              wpu_res_cancel_op(&st, 2u, h1) == WPU_RES_ERR_OWNER,
          "wrong owner op calls fail OWNER");
    memset(dst, 0u, sizeof dst);
    CHECK(wpu_res_read(&st, 1u, h1, 0u, dst, sizeof dst) == WPU_RES_OK &&
              memcmp(dst, p1, sizeof p1) == 0,
          "victim data intact after wrong-owner attempts");
    CHECK(wpu_res_owner_stats(&st, 3u, &ostate) == WPU_RES_OK &&
              ostate.present == 0u,
          "wrong owner has no state");
    CHECK(wpu_res_cancel_owner(&st, 3u) == WPU_RES_ERR_OWNER,
          "cancel_owner wrong/absent owner fails OWNER");
    rh = 0xFFFFu;
    rb = 0xFFFFu;
    CHECK(wpu_res_reap_owner(&st, 3u, &rh, &rb) == WPU_RES_OK &&
              rh == 0u && rb == 0u,
          "reap wrong/absent owner is isolated no-op");
    CHECK(memcmp(pool, snap, sizeof snap) == 0,
          "wrong-owner reap leaves pool untouched");

    /* Cancellation is owner-scoped: owner2 cancel cannot cancel owner1. */
    CHECK(wpu_res_begin_op(&st, 1u, h1) == WPU_RES_OK &&
              wpu_res_begin_op(&st, 2u, h2) == WPU_RES_OK,
          "begin ops per owner");
    CHECK(wpu_res_cancel_owner(&st, 2u) == WPU_RES_OK,
          "cancel owner2 active op");
    memset(dst, 0xEE, sizeof dst);
    CHECK(wpu_res_read(&st, 2u, h2, 0u, dst, sizeof dst) ==
                  WPU_RES_ERR_CANCELLED &&
              dst[0] == 0xEEu,
          "owner2 read cancelled");
    CHECK(wpu_res_write(&st, 2u, h2, 0u, bad, sizeof bad) ==
              WPU_RES_ERR_CANCELLED,
          "owner2 write cancelled");
    CHECK(wpu_res_read(&st, 1u, h1, 0u, dst, sizeof dst) == WPU_RES_OK &&
              memcmp(dst, p1, sizeof p1) == 0,
          "owner1 op unaffected by owner2 cancel");
    CHECK(wpu_res_stats(&st, &stats) == WPU_RES_OK &&
              stats.active_ops == 2u && stats.cancelled_ops == 1u &&
              stats.total_cancels == 1u,
          "stats active/cancelled ops");
    CHECK(wpu_res_owner_stats(&st, 1u, &ostate) == WPU_RES_OK &&
              ostate.active_ops == 1u && ostate.cancelled_ops == 0u,
          "owner1 op stats");
    CHECK(wpu_res_owner_stats(&st, 2u, &ostate) == WPU_RES_OK &&
              ostate.active_ops == 1u && ostate.cancelled_ops == 1u,
          "owner2 cancelled op stats");
    CHECK(wpu_res_end_op(&st, 2u, h2) == WPU_RES_ERR_CANCELLED,
          "end_op reports cancelled");
    memset(dst, 0u, sizeof dst);
    CHECK(wpu_res_read(&st, 2u, h2, 0u, dst, sizeof dst) == WPU_RES_OK &&
              memcmp(dst, p2, sizeof p2) == 0,
          "end_op clears owner2 cancellation");
    CHECK(wpu_res_end_op(&st, 1u, h1) == WPU_RES_OK,
          "owner1 op ends normally");

    /* Per-handle op cancel, idempotence, clears and errors. */
    CHECK(wpu_res_begin_op(&st, 1u, h1) == WPU_RES_OK,
          "begin h1 op");
    CHECK(wpu_res_begin_op(&st, 1u, h1) == WPU_RES_ERR_BUSY,
          "nested begin_op BUSY");
    CHECK(wpu_res_cancel_op(&st, 1u, h1) == WPU_RES_OK,
          "cancel_op h1");
    CHECK(wpu_res_cancel_op(&st, 1u, h1) == WPU_RES_OK,
          "cancel_op idempotent");
    CHECK(wpu_res_stats(&st, &stats) == WPU_RES_OK &&
              stats.cancelled_ops == 1u && stats.total_cancels == 2u,
          "cancel_op not double-counted");
    memcpy(snap, pool, sizeof snap);
    memset(dst, 0xEE, sizeof dst);
    CHECK(wpu_res_read(&st, 1u, h1, 0u, dst, sizeof dst) ==
                  WPU_RES_ERR_CANCELLED &&
              dst[0] == 0xEEu,
          "cancelled op read refused");
    CHECK(wpu_res_write(&st, 1u, h1, 0u, bad, sizeof bad) ==
              WPU_RES_ERR_CANCELLED,
          "cancelled op write refused");
    CHECK(memcmp(pool, snap, sizeof snap) == 0,
          "cancelled op write leaves pool untouched");
    pp = (const uint8_t *)(uintptr_t)1u;
    plen = 99u;
    CHECK(wpu_res_peek_ro(&st, 1u, h1, &pp, &plen) ==
                  WPU_RES_ERR_CANCELLED &&
              pp == NULL && plen == 0u,
          "cancelled op peek refused");
    CHECK(wpu_res_begin_op(&st, 1u, h1) == WPU_RES_ERR_BUSY,
          "begin_op while cancelled op active BUSY");
    CHECK(wpu_res_end_op(&st, 1u, h1) == WPU_RES_ERR_CANCELLED,
          "end_op returns CANCELLED and clears");
    CHECK(wpu_res_end_op(&st, 1u, h1) == WPU_RES_ERR_BAD_STATE &&
              wpu_res_cancel_op(&st, 1u, h1) == WPU_RES_ERR_BAD_STATE,
          "end/cancel op without active op BAD_STATE");
    CHECK(wpu_res_read(&st, 1u, h1, 0u, dst, sizeof dst) == WPU_RES_OK &&
              memcmp(dst, p1, sizeof p1) == 0,
          "read restored after cancellation clear");
    CHECK(wpu_res_stats(&st, &stats) == WPU_RES_OK &&
              stats.active_ops == 0u && stats.cancelled_ops == 0u,
          "ops stats cleared");

    /* Cross-owner cancel_op on an active op is rejected OWNER and does
     * not cancel the victim. */
    CHECK(wpu_res_begin_op(&st, 1u, h1) == WPU_RES_OK,
          "begin h1 for wrong-owner cancel_op");
    CHECK(wpu_res_cancel_op(&st, 2u, h1) == WPU_RES_ERR_OWNER,
          "wrong owner cancel_op OWNER");
    CHECK(wpu_res_read(&st, 1u, h1, 0u, dst, sizeof dst) == WPU_RES_OK,
          "wrong owner cancel_op leaves op uncancelled");
    CHECK(wpu_res_end_op(&st, 1u, h1) == WPU_RES_OK,
          "end h1 after wrong cancel_op");

    /* cancel_owner marks all active ops and is idempotent. */
    CHECK(wpu_res_begin_op(&st, 1u, h1) == WPU_RES_OK,
          "begin h1 for cancel_owner");
    CHECK(wpu_res_cancel_owner(&st, 1u) == WPU_RES_OK &&
              wpu_res_cancel_owner(&st, 1u) == WPU_RES_OK,
          "cancel_owner idempotent");
    CHECK(wpu_res_read(&st, 1u, h1, 0u, dst, 1u) ==
              WPU_RES_ERR_CANCELLED,
          "cancel_owner cancels h1");
    CHECK(wpu_res_end_op(&st, 1u, h1) == WPU_RES_ERR_CANCELLED,
          "end h1 after cancel_owner");
    CHECK(pool_is_hygienic(&st), "hygiene after cancellation tests");

    /* Free during an active (uncancelled) op aborts it and invalidates. */
    CHECK(wpu_res_free(&st, 1u, h1) == WPU_RES_OK, "free h1 cleanup");
    CHECK(wpu_res_alloc(&st, 1u, 16u, 3u, &h3) == WPU_RES_OK,
          "alloc h3 free-during-op");
    CHECK(wpu_res_write(&st, 1u, h3, 0u, p3, sizeof p3) == WPU_RES_OK,
          "write h3");
    CHECK(wpu_res_begin_op(&st, 1u, h3) == WPU_RES_OK,
          "begin h3 op");
    CHECK(wpu_res_free(&st, 1u, h3) == WPU_RES_OK,
          "free during active op succeeds");
    CHECK(wpu_res_read(&st, 1u, h3, 0u, dst, 1u) == WPU_RES_ERR_STALE &&
              wpu_res_end_op(&st, 1u, h3) == WPU_RES_ERR_STALE,
          "handle stale after free during op");
    CHECK(wpu_res_stats(&st, &stats) == WPU_RES_OK &&
              stats.active_ops == 0u && stats.cancelled_ops == 0u,
          "op state cleaned by free");
    CHECK(!contains_pattern(pool, sizeof pool, p3, sizeof p3),
          "free-during-op scrubs payload");
    CHECK(wpu_res_owner_stats(&st, 1u, &ostate) == WPU_RES_OK &&
              ostate.present == 0u,
          "free-during-op releases empty owner");

    /* Reap during an active (uncancelled) op aborts it and invalidates. */
    CHECK(wpu_res_alloc(&st, 1u, 16u, 4u, &h3) == WPU_RES_OK,
          "alloc h3 reap-during-op");
    CHECK(wpu_res_write(&st, 1u, h3, 0u, p3, sizeof p3) == WPU_RES_OK,
          "write h3 reap");
    CHECK(wpu_res_begin_op(&st, 1u, h3) == WPU_RES_OK,
          "begin h3 reap op");
    rh = 0u;
    rb = 0u;
    CHECK(wpu_res_reap_owner(&st, 1u, &rh, &rb) == WPU_RES_OK &&
              rh == 1u && rb == sizeof p3,
          "reap during active op reclaims");
    CHECK(wpu_res_read(&st, 1u, h3, 0u, dst, 1u) == WPU_RES_ERR_STALE &&
              wpu_res_end_op(&st, 1u, h3) == WPU_RES_ERR_STALE,
          "handle stale after reap during op");
    CHECK(wpu_res_stats(&st, &stats) == WPU_RES_OK &&
              stats.active_ops == 0u && stats.cancelled_ops == 0u,
          "op state cleaned by reap");
    CHECK(!contains_pattern(pool, sizeof pool, p3, sizeof p3),
          "reap-during-op scrubs payload");

    /* Final reap of owner2 clears the whole pool and all handles. */
    rh = 0u;
    rb = 0u;
    CHECK(wpu_res_reap_owner(&st, 2u, &rh, &rb) == WPU_RES_OK &&
              rh == 1u && rb == sizeof p2,
          "reap owner2");
    CHECK(wpu_res_read(&st, 2u, h2, 0u, dst, 1u) == WPU_RES_ERR_STALE,
          "owner2 handle stale after reap");
    CHECK(all_zero(pool, sizeof pool), "all reaped payload bytes scrubbed");
    CHECK(wpu_res_owner_stats(&st, 2u, &ostate) == WPU_RES_OK &&
              ostate.present == 0u,
          "owner2 record released");
    CHECK(pool_is_hygienic(&st), "hygiene after cross-owner tests");
}

static void test_bounds_and_overflow(void)
{
    static _Alignas(8) uint8_t pool[256];
    static wpu_res_store_t st;
    wpu_res_config_t cfg;
    wpu_res_config_t def = default_cfg();
    uint32_t h = 0u;
    uint8_t src[64];
    uint8_t dst[64];
    uint8_t snap[256];
    uint8_t chk[64];
    const uint8_t *pp = NULL;
    size_t plen = 0u;

    cfg = def;
    cfg.max_handles = 4u;
    cfg.max_owners = 2u;
    cfg.max_pool_bytes = 128u;
    cfg.max_owner_bytes = 128u;
    cfg.max_owner_handles = 4u;
    cfg.max_alloc_bytes = 128u;
    init_ok(&st, pool, sizeof pool, &cfg);
    CHECK(wpu_res_alloc(&st, 1u, 64u, 9u, &h) == WPU_RES_OK,
          "alloc bounds handle");
    fill_pattern(src, sizeof src, 0x19u);
    CHECK(wpu_res_write(&st, 1u, h, 0u, src, sizeof src) == WPU_RES_OK,
          "write full handle");
    memset(dst, 0u, sizeof dst);
    CHECK(wpu_res_read(&st, 1u, h, 0u, dst, sizeof dst) == WPU_RES_OK &&
              memcmp(dst, src, sizeof src) == 0,
          "read full handle");
    CHECK(wpu_res_peek_ro(&st, 1u, h, &pp, &plen) == WPU_RES_OK &&
              plen == sizeof src &&
              pp == pool + st.slots[WPU_RES_HANDLE_SLOT(h)].offset &&
              memcmp(pp, src, sizeof src) == 0,
          "peek_ro returns live slice");

    /* Null argument behavior. */
    CHECK(wpu_res_write(NULL, 1u, h, 0u, src, 1u) == WPU_RES_ERR_PARAM &&
              wpu_res_write(&st, 0u, h, 0u, src, 1u) ==
                  WPU_RES_ERR_PARAM &&
              wpu_res_write(&st, 1u, h, 0u, NULL, 1u) ==
                  WPU_RES_ERR_PARAM &&
              wpu_res_write(&st, 1u, h, 0u, NULL, 0u) ==
                  WPU_RES_ERR_PARAM,
          "write NULL/zero args PARAM");
    CHECK(wpu_res_read(NULL, 1u, h, 0u, dst, 1u) == WPU_RES_ERR_PARAM &&
              wpu_res_read(&st, 0u, h, 0u, dst, 1u) ==
                  WPU_RES_ERR_PARAM &&
              wpu_res_read(&st, 1u, h, 0u, NULL, 1u) ==
                  WPU_RES_ERR_PARAM &&
              wpu_res_read(&st, 1u, h, 0u, NULL, 0u) ==
                  WPU_RES_ERR_PARAM,
          "read NULL/zero args PARAM");
    pp = (const uint8_t *)(uintptr_t)1u;
    plen = 99u;
    CHECK(wpu_res_peek_ro(NULL, 1u, h, &pp, &plen) ==
                  WPU_RES_ERR_PARAM &&
              pp == NULL && plen == 0u,
          "peek NULL store PARAM and clears outputs");
    CHECK(wpu_res_peek_ro(&st, 0u, h, &pp, &plen) ==
                  WPU_RES_ERR_PARAM &&
              pp == NULL && plen == 0u,
          "peek owner0 PARAM");
    CHECK(wpu_res_peek_ro(&st, 1u, h, NULL, &plen) ==
                  WPU_RES_ERR_PARAM &&
              plen == 0u,
          "peek NULL ptr PARAM clears len");
    pp = (const uint8_t *)(uintptr_t)1u;
    CHECK(wpu_res_peek_ro(&st, 1u, h, &pp, NULL) ==
                  WPU_RES_ERR_PARAM &&
              pp == NULL,
          "peek NULL len PARAM clears ptr");
    CHECK(wpu_res_free(NULL, 1u, h) == WPU_RES_ERR_PARAM &&
              wpu_res_free(&st, 0u, h) == WPU_RES_ERR_PARAM &&
              wpu_res_begin_op(NULL, 1u, h) == WPU_RES_ERR_PARAM &&
              wpu_res_begin_op(&st, 0u, h) == WPU_RES_ERR_PARAM &&
              wpu_res_end_op(NULL, 1u, h) == WPU_RES_ERR_PARAM &&
              wpu_res_end_op(&st, 0u, h) == WPU_RES_ERR_PARAM &&
              wpu_res_cancel_op(NULL, 1u, h) == WPU_RES_ERR_PARAM &&
              wpu_res_cancel_op(&st, 0u, h) == WPU_RES_ERR_PARAM,
          "free/op NULL and owner0 PARAM");

    /* Slice writes/reads and exact boundary behavior. */
    fill_pattern(src, 5u, 0x77u);
    CHECK(wpu_res_write(&st, 1u, h, 7u, src, 5u) == WPU_RES_OK,
          "write interior slice");
    memset(dst, 0u, sizeof dst);
    CHECK(wpu_res_read(&st, 1u, h, 7u, dst, 5u) == WPU_RES_OK &&
              memcmp(dst, src, 5u) == 0,
          "read interior slice");
    CHECK(wpu_res_read(&st, 1u, h, 0u, chk, sizeof chk) == WPU_RES_OK,
          "read full after slice write");
    CHECK(wpu_res_peek_ro(&st, 1u, h, &pp, &plen) == WPU_RES_OK &&
              plen == sizeof chk && pp != NULL &&
              memcmp(chk, pp, sizeof chk) == 0,
          "full read matches live peek slice after slice write");
    CHECK(wpu_res_write(&st, 1u, h, 64u, src, 0u) == WPU_RES_OK &&
              wpu_res_read(&st, 1u, h, 64u, dst, 0u) == WPU_RES_OK,
          "zero length at exact end OK");
    CHECK(wpu_res_write(&st, 1u, h, 63u, src, 1u) == WPU_RES_OK &&
              wpu_res_read(&st, 1u, h, 63u, dst, 1u) == WPU_RES_OK &&
              dst[0] == src[0],
          "last byte slice OK");

    memcpy(snap, pool, sizeof snap);
    memset(dst, 0xEE, sizeof dst);
    CHECK(wpu_res_read(&st, 1u, h, 64u, dst, 1u) == WPU_RES_ERR_RANGE &&
              wpu_res_write(&st, 1u, h, 64u, src, 1u) ==
                  WPU_RES_ERR_RANGE,
          "off==size len1 RANGE");
    CHECK(wpu_res_read(&st, 1u, h, 65u, dst, 0u) == WPU_RES_ERR_RANGE &&
              wpu_res_write(&st, 1u, h, 65u, src, 0u) ==
                  WPU_RES_ERR_RANGE,
          "off>size len0 RANGE");
    CHECK(wpu_res_read(&st, 1u, h, SIZE_MAX, dst, 0u) ==
                  WPU_RES_ERR_RANGE &&
              wpu_res_write(&st, 1u, h, SIZE_MAX, src, 0u) ==
                  WPU_RES_ERR_RANGE,
          "SIZE_MAX off len0 RANGE");
    CHECK(wpu_res_read(&st, 1u, h, SIZE_MAX, dst, 1u) ==
                  WPU_RES_ERR_RANGE &&
              wpu_res_write(&st, 1u, h, SIZE_MAX, src, 1u) ==
                  WPU_RES_ERR_RANGE,
          "SIZE_MAX off len1 RANGE");
    CHECK(wpu_res_read(&st, 1u, h, SIZE_MAX - 7u, dst, 16u) ==
                  WPU_RES_ERR_RANGE &&
              wpu_res_write(&st, 1u, h, SIZE_MAX - 7u, src, 16u) ==
                  WPU_RES_ERR_RANGE,
          "off+len wrap SIZE_MAX RANGE");
    CHECK(wpu_res_read(&st, 1u, h, 1u, dst, SIZE_MAX) ==
                  WPU_RES_ERR_RANGE &&
              wpu_res_write(&st, 1u, h, 1u, src, SIZE_MAX) ==
                  WPU_RES_ERR_RANGE,
          "len SIZE_MAX RANGE");
    CHECK(wpu_res_read(&st, 1u, h, 0u, dst, (size_t)UINT32_MAX) ==
                  WPU_RES_ERR_RANGE &&
              wpu_res_write(&st, 1u, h, 0u, src, (size_t)UINT32_MAX) ==
                  WPU_RES_ERR_RANGE,
          "len UINT32_MAX RANGE");
    CHECK(wpu_res_read(&st, 1u, h, (size_t)UINT32_MAX - 3u, dst, 16u) ==
                  WPU_RES_ERR_RANGE &&
              wpu_res_write(&st, 1u, h, (size_t)UINT32_MAX - 3u, src,
                            16u) == WPU_RES_ERR_RANGE,
          "uint32 offset+len wrap RANGE");
    CHECK(dst[0] == 0xEEu && dst[sizeof dst - 1u] == 0xEEu,
          "range errors leave dst untouched");
    CHECK(memcmp(pool, snap, sizeof snap) == 0,
          "range errors leave pool untouched");
    CHECK(all_zero(pool + 128u, sizeof pool - 128u),
          "bytes above pool cap stay zero");
    CHECK(pool_is_hygienic(&st), "hygiene after bounds/overflow tests");
}

static void test_scrub_compaction_and_cycles(void)
{
    static _Alignas(8) uint8_t pool[512];
    static wpu_res_store_t st;
    wpu_res_config_t cfg;
    wpu_res_config_t def = default_cfg();
    wpu_res_stats_t stats;
    wpu_res_owner_stats_t ostate;
    uint32_t a = 0u;
    uint32_t b = 0u;
    uint32_t c = 0u;
    uint32_t d = 0u;
    uint32_t e = 0u;
    uint32_t f = 0u;
    uint32_t g = 0u;
    uint32_t rh = 0u;
    uint32_t rb = 0u;
    uint8_t pa[100];
    uint8_t pb[150];
    uint8_t pc[100];
    uint8_t pd[312];
    uint8_t pe[100];
    uint8_t pf[120];
    uint8_t pg[80];
    uint8_t rd[512];
    int cyc;

    cfg = def;
    cfg.max_handles = 4u;
    cfg.max_owners = 2u;
    cfg.max_pool_bytes = 512u;
    cfg.max_owner_bytes = 512u;
    cfg.max_owner_handles = 4u;
    cfg.max_alloc_bytes = 512u;
    init_ok(&st, pool, sizeof pool, &cfg);
    fill_pattern(pa, sizeof pa, 0x11u);
    fill_pattern(pb, sizeof pb, 0x22u);
    fill_pattern(pc, sizeof pc, 0x33u);
    fill_pattern(pd, sizeof pd, 0x44u);
    fill_pattern(pe, sizeof pe, 0x55u);
    fill_pattern(pf, sizeof pf, 0x66u);
    fill_pattern(pg, sizeof pg, 0x77u);

    CHECK(wpu_res_alloc(&st, 1u, sizeof pa, 1u, &a) == WPU_RES_OK &&
              wpu_res_alloc(&st, 1u, sizeof pb, 2u, &b) == WPU_RES_OK &&
              wpu_res_alloc(&st, 1u, sizeof pc, 3u, &c) == WPU_RES_OK,
          "alloc A/B/C");
    CHECK(wpu_res_write(&st, 1u, a, 0u, pa, sizeof pa) == WPU_RES_OK &&
              wpu_res_write(&st, 1u, b, 0u, pb, sizeof pb) == WPU_RES_OK &&
              wpu_res_write(&st, 1u, c, 0u, pc, sizeof pc) == WPU_RES_OK,
          "write A/B/C");
    CHECK(st.used_bytes == 350u && pool_is_hygienic(&st),
          "initial packing used=350");

    /* Free middle object: compaction moves C down and scrubs all holes. */
    CHECK(wpu_res_free(&st, 1u, b) == WPU_RES_OK, "free middle B");
    CHECK(st.used_bytes == 200u && pool_is_hygienic(&st),
          "compaction used=200 after freeing middle");
    CHECK(all_zero(pool + 200u, sizeof pool - 200u),
          "vacated tail scrubbed after compaction");
    CHECK(!contains_pattern(pool, sizeof pool, pb, sizeof pb),
          "freed middle payload pattern absent from pool");
    memset(rd, 0u, sizeof rd);
    CHECK(wpu_res_read(&st, 1u, a, 0u, rd, sizeof pa) == WPU_RES_OK &&
              memcmp(rd, pa, sizeof pa) == 0 &&
              wpu_res_read(&st, 1u, c, 0u, rd, sizeof pc) == WPU_RES_OK &&
              memcmp(rd, pc, sizeof pc) == 0,
          "live A/C data preserved through compaction");
    CHECK(wpu_res_alloc(&st, 1u, sizeof pd, 4u, &d) == WPU_RES_OK &&
              st.used_bytes == 512u,
          "full-cap 312 alloc succeeds after compaction");
    CHECK(wpu_res_write(&st, 1u, d, 0u, pd, sizeof pd) == WPU_RES_OK &&
              pool_is_hygienic(&st),
          "write D and hygiene");
    CHECK(wpu_res_free(&st, 1u, d) == WPU_RES_OK &&
              wpu_res_free(&st, 1u, a) == WPU_RES_OK &&
              wpu_res_free(&st, 1u, c) == WPU_RES_OK,
          "free D/A/C");
    CHECK(all_zero(pool, sizeof pool) && st.used_bytes == 0u,
          "pool fully zero after all frees");

    /* Partial reap preserves other owner's live bytes, scrubs victim. */
    CHECK(wpu_res_alloc(&st, 1u, sizeof pe, 5u, &e) == WPU_RES_OK &&
              wpu_res_alloc(&st, 2u, sizeof pf, 6u, &f) == WPU_RES_OK &&
              wpu_res_alloc(&st, 1u, sizeof pg, 7u, &g) == WPU_RES_OK,
          "alloc E/F/G owners");
    CHECK(wpu_res_write(&st, 1u, e, 0u, pe, sizeof pe) == WPU_RES_OK &&
              wpu_res_write(&st, 2u, f, 0u, pf, sizeof pf) == WPU_RES_OK &&
              wpu_res_write(&st, 1u, g, 0u, pg, sizeof pg) == WPU_RES_OK,
          "write E/F/G");
    CHECK(wpu_res_reap_owner(&st, 1u, &rh, &rb) == WPU_RES_OK &&
              rh == 2u && rb == sizeof pe + sizeof pg,
          "partial reap owner1 counts");
    CHECK(st.used_bytes == sizeof pf && pool_is_hygienic(&st),
          "partial reap compacts owner2 live payload");
    CHECK(!contains_pattern(pool, sizeof pool, pe, sizeof pe) &&
              !contains_pattern(pool, sizeof pool, pg, sizeof pg),
          "reaped owner patterns absent");
    CHECK(all_zero(pool + sizeof pf, sizeof pool - sizeof pf),
          "tail zero after partial reap");
    memset(rd, 0u, sizeof rd);
    CHECK(wpu_res_read(&st, 2u, f, 0u, rd, sizeof pf) == WPU_RES_OK &&
              memcmp(rd, pf, sizeof pf) == 0,
          "other owner payload intact after reap");
    CHECK(wpu_res_owner_stats(&st, 1u, &ostate) == WPU_RES_OK &&
              ostate.present == 0u,
          "reaped owner absent");
    CHECK(wpu_res_owner_stats(&st, 2u, &ostate) == WPU_RES_OK &&
              ostate.present == 1u && ostate.handles == 1u &&
              ostate.used_bytes == sizeof pf,
          "surviving owner stats");
    CHECK(wpu_res_reap_owner(&st, 2u, &rh, &rb) == WPU_RES_OK &&
              rh == 1u && rb == sizeof pf,
          "reap owner2");
    CHECK(all_zero(pool, sizeof pool) && pool_is_hygienic(&st),
          "pool fully zero after all reap");

    /* reset_all scrubs all live payloads and invalidates handles. */
    CHECK(wpu_res_alloc(&st, 1u, sizeof pe, 1u, &e) == WPU_RES_OK &&
              wpu_res_alloc(&st, 2u, sizeof pf, 2u, &f) == WPU_RES_OK,
          "alloc before reset_all scrub");
    CHECK(wpu_res_write(&st, 1u, e, 0u, pe, sizeof pe) == WPU_RES_OK &&
              wpu_res_write(&st, 2u, f, 0u, pf, sizeof pf) == WPU_RES_OK,
          "write before reset_all scrub");
    CHECK(wpu_res_reset_all(&st) == WPU_RES_OK, "reset_all scrub");
    CHECK(all_zero(pool, sizeof pool), "reset_all volatile-scrubs full pool");
    CHECK(wpu_res_read(&st, 1u, e, 0u, rd, 1u) == WPU_RES_ERR_STALE &&
              wpu_res_read(&st, 2u, f, 0u, rd, 1u) == WPU_RES_ERR_STALE,
          "reset_all invalidates handles");
    CHECK(wpu_res_stats(&st, &stats) == WPU_RES_OK &&
              stats.used_bytes == 0u && stats.active_handles == 0u &&
              stats.active_owners == 0u && stats.free_bytes == 512u,
          "stats after reset_all");
    CHECK(pool_is_hygienic(&st), "hygiene after reset_all");

    /* Deterministic repeated compaction cycles: alloc-size-fragmentation
     * pattern recovers full 512 B capacity every cycle (>=500 ops). */
    for (cyc = 0; cyc < 100; cyc++) {
        CHECK(wpu_res_alloc(&st, 1u, 100u, 1u, &a) == WPU_RES_OK,
              "cycle alloc A");
        CHECK(wpu_res_alloc(&st, 1u, 150u, 2u, &b) == WPU_RES_OK,
              "cycle alloc B");
        CHECK(wpu_res_alloc(&st, 1u, 100u, 3u, &c) == WPU_RES_OK,
              "cycle alloc C");
        CHECK(wpu_res_write(&st, 1u, a, 0u, pa, sizeof pa) == WPU_RES_OK &&
                  wpu_res_write(&st, 1u, b, 0u, pb, sizeof pb) ==
                      WPU_RES_OK &&
                  wpu_res_write(&st, 1u, c, 0u, pc, sizeof pc) ==
                      WPU_RES_OK,
              "cycle write A/B/C");
        CHECK(wpu_res_free(&st, 1u, a) == WPU_RES_OK &&
                  wpu_res_free(&st, 1u, c) == WPU_RES_OK,
              "cycle free outer A/C");
        CHECK(st.used_bytes == 150u && pool_is_hygienic(&st),
              "cycle compaction leaves B");
        CHECK(wpu_res_alloc(&st, 1u, 362u, 4u, &d) == WPU_RES_OK &&
                  st.used_bytes == 512u,
              "cycle alloc 362 reclaims full pool");
        CHECK(wpu_res_write(&st, 1u, d, 0u, pd, sizeof pd) == WPU_RES_OK,
              "cycle write D");
        CHECK(wpu_res_free(&st, 1u, b) == WPU_RES_OK &&
                  wpu_res_free(&st, 1u, d) == WPU_RES_OK,
              "cycle free B/D");
        CHECK(st.used_bytes == 0u && all_zero(pool, sizeof pool) &&
                  pool_is_hygienic(&st),
              "cycle full recovery + zero pool");
    }
}

typedef struct {
    int live;
    uint32_t handle;
    uint32_t owner;
    size_t size;
    uint8_t data[256];
} shadow_rec_t;

static uint32_t rng_next(uint32_t *state)
{
    *state = *state * 1664525u + 1013904223u;
    return *state;
}

static shadow_rec_t *pick_live_rec(shadow_rec_t *recs, uint32_t *state)
{
    uint32_t live_n = 0u;
    uint32_t i;
    uint32_t pick;

    for (i = 0u; i < WPU_RES_MAX_HANDLES; i++) {
        if (recs[i].live)
            live_n++;
    }
    if (live_n == 0u)
        return NULL;
    pick = rng_next(state) % live_n;
    for (i = 0u; i < WPU_RES_MAX_HANDLES; i++) {
        if (recs[i].live) {
            if (pick == 0u)
                return &recs[i];
            pick--;
        }
    }
    return NULL;
}

static shadow_rec_t *find_free_rec(shadow_rec_t *recs)
{
    uint32_t i;

    for (i = 0u; i < WPU_RES_MAX_HANDLES; i++) {
        if (!recs[i].live)
            return &recs[i];
    }
    return NULL;
}

static void stress_one_op(wpu_res_store_t *st, shadow_rec_t *recs,
                          uint32_t *state, unsigned *ops)
{
    uint32_t op = rng_next(state) % 100u;
    wpu_res_stats_t stats;
    wpu_res_owner_stats_t ostate;

    if (op < 30u) {
        uint32_t owner = 1u + (rng_next(state) % 4u);
        size_t size = 1u + (size_t)(rng_next(state) % 180u);
        uint32_t kind = rng_next(state);
        uint32_t out = 0xFFFFFFFFu;
        wpu_res_status_t rc =
            wpu_res_alloc(st, owner, size, kind, &out);
        shadow_rec_t *rec = find_free_rec(recs);

        (*ops)++;
        if (rc == WPU_RES_OK) {
            CHECK(out != 0u && rec != NULL, "stress alloc returns handle/record");
            if (rec != NULL) {
                rec->live = 1;
                rec->handle = out;
                rec->owner = owner;
                rec->size = size;
                fill_pattern(rec->data, size, (uint8_t)(rng_next(state) & 0xFFu));
                CHECK(wpu_res_write(st, owner, out, 0u, rec->data, size) ==
                          WPU_RES_OK,
                      "stress alloc initial write");
            }
        } else {
            CHECK(rc == WPU_RES_ERR_FULL && out == 0xFFFFFFFFu,
                  "stress alloc only FULL and output untouched");
        }
    } else if (op < 55u) {
        shadow_rec_t *rec = pick_live_rec(recs, state);

        if (rec != NULL) {
            uint8_t tmp = 0xEEu;

            (*ops)++;
            CHECK(wpu_res_free(st, rec->owner, rec->handle) ==
                      WPU_RES_OK,
                  "stress free OK");
            CHECK(wpu_res_read(st, rec->owner, rec->handle, 0u, &tmp,
                               1u) == WPU_RES_ERR_STALE &&
                      wpu_res_free(st, rec->owner, rec->handle) ==
                          WPU_RES_ERR_STALE,
                  "stress freed handle stale");
            rec->live = 0;
        }
    } else if (op < 68u) {
        shadow_rec_t *rec = pick_live_rec(recs, state);

        if (rec != NULL) {
            uint32_t span = (uint32_t)rec->size;
            size_t off = (size_t)(rng_next(state) % span);
            size_t len = 1u + (size_t)(rng_next(state) %
                                       (uint32_t)(rec->size - off));
            uint8_t wbuf[256];
            uint8_t rbuf[256];
            const uint8_t *pp = NULL;
            size_t plen = 0u;

            (*ops)++;
            fill_pattern(wbuf, len, (uint8_t)(rng_next(state) & 0xFFu));
            CHECK(wpu_res_write(st, rec->owner, rec->handle, off, wbuf,
                                len) == WPU_RES_OK,
                  "stress slice write");
            memcpy(rec->data + off, wbuf, len);
            memset(rbuf, 0xEE, sizeof rbuf);
            CHECK(wpu_res_read(st, rec->owner, rec->handle, off, rbuf,
                               len) == WPU_RES_OK &&
                      memcmp(rbuf, rec->data + off, len) == 0,
                  "stress slice readback");
            CHECK(wpu_res_peek_ro(st, rec->owner, rec->handle, &pp,
                                  &plen) == WPU_RES_OK &&
                      plen == rec->size &&
                      memcmp(pp, rec->data, rec->size) == 0,
                  "stress peek readback");
        }
    } else if (op < 78u) {
        shadow_rec_t *rec = pick_live_rec(recs, state);

        if (rec != NULL) {
            uint8_t dst = 0xEEu;
            uint8_t evil = 0x7Fu;
            uint8_t snap = rec->data[0];
            const uint8_t *pp = NULL;
            size_t plen = 0u;
            uint32_t which = rng_next(state) % 2u;

            (*ops)++;
            CHECK(wpu_res_begin_op(st, rec->owner, rec->handle) ==
                      WPU_RES_OK,
                  "stress begin op");
            CHECK(wpu_res_begin_op(st, rec->owner, rec->handle) ==
                      WPU_RES_ERR_BUSY,
                  "stress nested begin op BUSY");
            if (which == 0u) {
                CHECK(wpu_res_cancel_op(st, rec->owner, rec->handle) ==
                          WPU_RES_OK,
                      "stress cancel_op");
            } else {
                CHECK(wpu_res_cancel_owner(st, rec->owner) ==
                          WPU_RES_OK,
                      "stress cancel_owner");
            }
            CHECK(wpu_res_read(st, rec->owner, rec->handle, 0u, &dst,
                               1u) == WPU_RES_ERR_CANCELLED &&
                      dst == 0xEEu,
                  "stress cancelled read refused");
            CHECK(wpu_res_write(st, rec->owner, rec->handle, 0u, &evil,
                                1u) == WPU_RES_ERR_CANCELLED,
                  "stress cancelled write refused");
            CHECK(wpu_res_peek_ro(st, rec->owner, rec->handle, &pp,
                                  &plen) == WPU_RES_ERR_CANCELLED &&
                      pp == NULL && plen == 0u,
                  "stress cancelled peek refused");
            CHECK(wpu_res_end_op(st, rec->owner, rec->handle) ==
                      WPU_RES_ERR_CANCELLED,
                  "stress end_op cancelled");
            dst = 0u;
            CHECK(wpu_res_read(st, rec->owner, rec->handle, 0u, &dst,
                               1u) == WPU_RES_OK &&
                      dst == snap,
                  "stress end_op clears cancel");
        }
    } else if (op < 88u) {
        uint32_t owner = 1u + (rng_next(state) % 4u);
        uint32_t exp_h = 0u;
        uint32_t exp_b = 0u;
        uint32_t rh = 0xFFFFu;
        uint32_t rb = 0xFFFFu;
        uint32_t i;

        (*ops)++;
        for (i = 0u; i < WPU_RES_MAX_HANDLES; i++) {
            if (recs[i].live && recs[i].owner == owner) {
                exp_h++;
                exp_b += (uint32_t)recs[i].size;
            }
        }
        CHECK(wpu_res_reap_owner(st, owner, &rh, &rb) == WPU_RES_OK &&
                  rh == exp_h && rb == exp_b,
              "stress reap counts");
        for (i = 0u; i < WPU_RES_MAX_HANDLES; i++) {
            if (recs[i].live && recs[i].owner == owner) {
                uint8_t tmp = 0xEEu;

                CHECK(wpu_res_read(st, owner, recs[i].handle, 0u, &tmp,
                                   1u) == WPU_RES_ERR_STALE,
                      "stress reaped handle stale");
                recs[i].live = 0;
            }
        }
        CHECK(wpu_res_owner_stats(st, owner, &ostate) == WPU_RES_OK &&
                  ostate.present == 0u && ostate.handles == 0u &&
                  ostate.used_bytes == 0u,
              "stress reaped owner stats");
    } else if (op < 92u) {
        uint32_t exp_handles = 0u;
        uint32_t exp_bytes = 0u;
        uint32_t exp_owners = 0u;
        uint32_t i;
        uint32_t owner;

        (*ops)++;
        for (owner = 1u; owner <= 4u; owner++) {
            uint32_t hcount = 0u;
            uint32_t bcount = 0u;

            for (i = 0u; i < WPU_RES_MAX_HANDLES; i++) {
                if (recs[i].live && recs[i].owner == owner) {
                    hcount++;
                    bcount += (uint32_t)recs[i].size;
                }
            }
            if (hcount > 0u)
                exp_owners++;
            exp_handles += hcount;
            exp_bytes += bcount;
            CHECK(wpu_res_owner_stats(st, owner, &ostate) == WPU_RES_OK &&
                      ostate.present == (hcount > 0u ? 1u : 0u) &&
                      ostate.handles == hcount &&
                      ostate.used_bytes == bcount,
                  "stress owner stats match shadow");
        }
        CHECK(wpu_res_stats(st, &stats) == WPU_RES_OK &&
                  stats.active_handles == exp_handles &&
                  stats.used_bytes == exp_bytes &&
                  stats.active_owners == exp_owners,
              "stress global stats match shadow");
        for (i = 0u; i < WPU_RES_MAX_HANDLES; i++) {
            if (recs[i].live) {
                uint8_t rbuf[256];

                memset(rbuf, 0u, sizeof rbuf);
                CHECK(wpu_res_read(st, recs[i].owner, recs[i].handle, 0u,
                                   rbuf, recs[i].size) == WPU_RES_OK &&
                          memcmp(rbuf, recs[i].data, recs[i].size) == 0,
                      "stress datum survives recycling");
            }
        }
    } else if (op < 94u) {
        uint32_t i;

        (*ops)++;
        CHECK(wpu_res_reset_all(st) == WPU_RES_OK,
              "stress reset_all OK");
        for (i = 0u; i < WPU_RES_MAX_HANDLES; i++)
            recs[i].live = 0;
        CHECK(wpu_res_stats(st, &stats) == WPU_RES_OK &&
                  stats.used_bytes == 0u &&
                  stats.active_handles == 0u &&
                  stats.active_owners == 0u &&
                  stats.active_ops == 0u &&
                  stats.cancelled_ops == 0u,
              "stress reset_all clears stats");
    } else {
        shadow_rec_t *rec = pick_live_rec(recs, state);

        if (rec != NULL) {
            uint8_t tmp[8];
            size_t bad_off = rec->size + 1u + (size_t)(rng_next(state) % 500u);

            (*ops)++;
            memset(tmp, 0xEE, sizeof tmp);
            CHECK(wpu_res_read(st, rec->owner, rec->handle, bad_off, tmp,
                               sizeof tmp) == WPU_RES_ERR_RANGE &&
                      tmp[0] == 0xEEu,
                  "stress random range read refused");
            CHECK(wpu_res_write(st, rec->owner, rec->handle, bad_off, tmp,
                                sizeof tmp) == WPU_RES_ERR_RANGE,
                  "stress random range write refused");
        }
    }
}

static void test_randomized_stress(void)
{
    static _Alignas(8) uint8_t pool[2048];
    static wpu_res_store_t st;
    wpu_res_config_t cfg;
    wpu_res_config_t def = default_cfg();
    static shadow_rec_t recs[WPU_RES_MAX_HANDLES];
    wpu_res_stats_t stats;
    uint32_t state = 0xA2C0FFEEu;
    unsigned ops = 0u;
    unsigned iter;
    uint32_t owner;
    uint32_t full_h[8];
    uint32_t i;

    memset(recs, 0, sizeof recs);
    cfg = def;
    cfg.max_handles = 16u;
    cfg.max_owners = 4u;
    cfg.max_pool_bytes = 2048u;
    cfg.max_owner_bytes = 1024u;
    cfg.max_owner_handles = 8u;
    cfg.max_alloc_bytes = 256u;
    init_ok(&st, pool, sizeof pool, &cfg);

    for (iter = 0u; iter < 800u; iter++) {
        stress_one_op(&st, recs, &state, &ops);
        CHECK(pool_is_hygienic(&st), "stress pool hygiene after operation");
    }
    CHECK(ops >= 500u, "stress executed >=500 operations");

    for (i = 0u; i < WPU_RES_MAX_HANDLES; i++) {
        if (recs[i].live) {
            uint8_t rbuf[256];

            CHECK(wpu_res_read(&st, recs[i].owner, recs[i].handle, 0u,
                               rbuf, recs[i].size) == WPU_RES_OK &&
                      memcmp(rbuf, recs[i].data, recs[i].size) == 0,
                  "stress final live data intact");
        }
    }

    for (owner = 1u; owner <= 4u; owner++) {
        uint32_t exp_h = 0u;
        uint32_t exp_b = 0u;
        uint32_t rh = 0u;
        uint32_t rb = 0u;

        for (i = 0u; i < WPU_RES_MAX_HANDLES; i++) {
            if (recs[i].live && recs[i].owner == owner) {
                exp_h++;
                exp_b += (uint32_t)recs[i].size;
            }
        }
        CHECK(wpu_res_reap_owner(&st, owner, &rh, &rb) == WPU_RES_OK &&
                  rh == exp_h && rb == exp_b,
              "stress final reap owner counts");
        for (i = 0u; i < WPU_RES_MAX_HANDLES; i++) {
            if (recs[i].live && recs[i].owner == owner) {
                uint8_t tmp = 0u;

                CHECK(wpu_res_read(&st, owner, recs[i].handle, 0u, &tmp,
                                   1u) == WPU_RES_ERR_STALE,
                      "stress final reap stale");
                recs[i].live = 0;
            }
        }
    }
    CHECK(wpu_res_stats(&st, &stats) == WPU_RES_OK &&
              stats.used_bytes == 0u && stats.active_handles == 0u &&
              stats.active_owners == 0u && stats.active_ops == 0u &&
              stats.cancelled_ops == 0u,
          "stress final stats empty");
    CHECK(all_zero(pool, sizeof pool) && pool_is_hygienic(&st),
          "stress final full recovery and zero scrub");

    /* Prove 100% capacity recovery after stress: fill the entire 2048 B
     * pool with 4x256 B for two owners, then drain and repeat. */
    for (i = 0u; i < 8u; i++) {
        uint32_t h = 0u;

        owner = (i < 4u) ? 1u : 2u;
        CHECK(wpu_res_alloc(&st, owner, 256u, 0xAAu, &h) == WPU_RES_OK,
              "post-stress full-pool alloc");
        full_h[i] = h;
    }
    CHECK(wpu_res_stats(&st, &stats) == WPU_RES_OK &&
              stats.used_bytes == 2048u && stats.free_bytes == 0u &&
              stats.active_handles == 8u,
          "post-stress full pool exact");
    for (i = 0u; i < 8u; i++) {
        owner = (i < 4u) ? 1u : 2u;
        CHECK(wpu_res_free(&st, owner, full_h[i]) == WPU_RES_OK,
              "post-stress full-pool free");
    }
    CHECK(all_zero(pool, sizeof pool) && pool_is_hygienic(&st),
          "post-stress full-pool drain zeroes pool");
}

int main(void)
{
    test_init_and_defaults();
    test_quotas_and_param();
    test_handle_identity_and_wrap();
    test_cross_owner_and_cancel();
    test_bounds_and_overflow();
    test_scrub_compaction_and_cycles();
    test_randomized_stress();
    printf("test_wpu_res_store: %u checks, %u failures\n", checks, failures);
    return failures == 0u ? 0 : 1;
}
