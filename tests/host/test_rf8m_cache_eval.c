/* test_rf8m_cache_eval.c - A2-4072 HOST unit + fault-injection tests (GH #81 Slice 1). */
#define RF_EVAL_NO_MAIN 1
#include "../../tools/rf8m_cache_eval.c"

#include <stdio.h>
#include <stdlib.h>

static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); } } while (0)

static rf_cache_t *mk(rf_policy_t p, uint32_t budget, uint32_t rw)
{
    rf_cache_t *c = malloc(sizeof *c);
    rf_cfg_t cfg = {p, budget, rw, 0, 0};
    if (!c) { printf("FAIL oom\n"); exit(2); }
    rf_init(c, &cfg);
    return c;
}

static void ev(rf_cache_t *c, uint8_t op, uint16_t ino, uint16_t z, uint16_t nz)
{
    rf_event_t e = {op, 0, ino, z, nz};
    rf_event(c, &e);
}

/* read zone with RW disabled so every read reaches the RamFactor path */
static void test_stale_matrix(void)
{
    static const uint8_t ops[4] = {EV_WRITE, EV_TRUNC, EV_UNLINK, EV_RENAME};
    int i;
    for (i = 0; i < 4; ++i) {
        rf_cache_t *c = mk(POL_COMBINED, 2048, 0);
        ev(c, EV_READ, 7, 500, 1);
        ev(c, EV_EXEC, 8, 600, 10);
        CHECK(rf_valid_entries(c) == 2);
        ev(c, EV_READ, 7, 500, 1);
        CHECK(c->st.hits == 1);
        ev(c, ops[i], 7, 500, 1);
        ev(c, ops[i], 8, 600, 10);
        CHECK(rf_valid_entries(c) == 0);         /* invalidated immediately */
        ev(c, EV_READ, 7, 500, 1);              /* unlink+recreate / refill  */
        ev(c, EV_EXEC, 8, 600, 10);
        ev(c, EV_READ, 7, 500, 1);
        ev(c, EV_EXEC, 8, 600, 10);
        CHECK(c->st.stale_reads == 0);
        CHECK(c->st.hits == 3);
        free(c);
    }
}

static void test_media_osupdate(void)
{
    rf_cache_t *c = mk(POL_COMBINED, 2048, 64);
    ev(c, EV_EXEC, 10, 100, 30);
    ev(c, EV_MEDIA, 0, 0, 0);
    CHECK(rf_valid_entries(c) == 0 && c->rw_n == 0);
    ev(c, EV_EXEC, 10, 100, 30);
    ev(c, EV_OSUPDATE, 0, 0, 0);
    CHECK(rf_valid_entries(c) == 0);
    ev(c, EV_EXEC, 10, 100, 30);
    CHECK(c->st.hits == 0 && c->st.stale_reads == 0);
    free(c);
}

/* negative controls: the oracle must detect stale reads when both layers are off,
 * and validation alone must still catch them when eager invalidation is skipped */
static void test_negative_controls(void)
{
    rf_cache_t *c = mk(POL_BLOCK, 2048, 0);
    c->cfg.no_invalidate = 1;
    c->cfg.no_validate = 1;
    ev(c, EV_READ, 7, 500, 1);
    ev(c, EV_WRITE, 7, 500, 1);
    ev(c, EV_READ, 7, 500, 1);
    CHECK(c->st.stale_reads == 1);
    rf_init(c, &(rf_cfg_t){POL_BLOCK, 2048, 0, 1, 0});
    ev(c, EV_READ, 7, 500, 1);
    ev(c, EV_WRITE, 7, 500, 1);
    ev(c, EV_READ, 7, 500, 1);
    CHECK(c->st.stale_reads == 0 && c->st.hits == 0 && c->st.invalidations == 1);
    free(c);
}

static void test_interrupted_fill(void)
{
    rf_cache_t *c = mk(POL_BLOCK, 2048, 0);
    uint8_t *sram = calloc(1, RF_META_BYTES);
    int idx = rf_begin_fill(c, RF_KIND_BLOCK, 7, 500, 1);
    CHECK(idx >= 0);
    CHECK(rf_lookup_block(c, 7, 500) == 0);      /* filling entry never served */
    c->zone_idx[500] = idx;                      /* even if indexed, still refused */
    CHECK(rf_lookup_block(c, 7, 500) == 0);
    rf_persist(c, sram, 0xABCD);                 /* crash mid-fill persists filling=1 */
    CHECK(rf_boot(c, sram, 0xABCD, 1) == RF_BOOT_DROP_CORRUPT);
    CHECK(rf_valid_entries(c) == 0 && c->st.hits == 0);
    free(sram);
    free(c);
}

static void test_boot_contract(void)
{
    rf_cache_t *c = mk(POL_COMBINED, 2048, 0);
    uint8_t *sram = calloc(1, RF_META_BYTES), *copy = malloc(RF_META_BYTES);
    size_t len, i;
    int trial, served = 0;
    ev(c, EV_READ, 7, 500, 1);
    ev(c, EV_EXEC, 10, 100, 30);
    len = rf_persist(c, sram, 0x1234);
    memcpy(copy, sram, RF_META_BYTES);
    CHECK(rf_boot(c, sram, 0x1234, 0) == RF_BOOT_DROP_DEFAULT);   /* default drop */
    CHECK(rf_valid_entries(c) == 0);
    CHECK(rf_boot(c, sram, 0x9999, 1) == RF_BOOT_DROP_CORRUPT);   /* wrong image  */
    CHECK(rf_boot(c, sram, 0x1234, 1) == RF_BOOT_RESTORED);       /* opt-in ok    */
    CHECK(rf_valid_entries(c) == 2 && rf_lookup_block(c, 7, 500) == 1);
    CHECK(c->ring == 64u);                                       /* past restored end */
    /* battery loss: SRAM zeroed */
    memset(sram, 0, RF_META_BYTES);
    CHECK(rf_boot(c, sram, 0x1234, 1) == RF_BOOT_DROP_CORRUPT && rf_valid_entries(c) == 0);
    /* every single-bit flip in header+table fails closed */
    for (i = 0; i < len * 8; ++i) {
        memcpy(sram, copy, RF_META_BYTES);
        sram[i / 8] ^= (uint8_t)(1u << (i % 8));
        if (rf_boot(c, sram, 0x1234, 1) != RF_BOOT_DROP_CORRUPT || rf_valid_entries(c))
            served++;
    }
    CHECK(served == 0);
    /* random SRAM corruption (deterministic LCG): 0 false restores */
    {
        uint32_t s = 0xC0FFEEu;
        served = 0;
        for (trial = 0; trial < 2000; ++trial) {
            memcpy(sram, copy, RF_META_BYTES);
            for (i = 0; i < 4; ++i) {
                s = s * 1103515245u + 12345u;
                sram[(s >> 8) % len] ^= (uint8_t)(1u + (s >> 24) % 255u);
            }
            if (rf_boot(c, sram, 0x1234, 1) == RF_BOOT_RESTORED)
                served++;
        }
        CHECK(served == 0);
    }
    /* valid header but SD changed since persist -> fail closed */
    memcpy(sram, copy, RF_META_BYTES);
    c->inode_gen[7]++;
    CHECK(rf_boot(c, sram, 0x1234, 1) == RF_BOOT_DROP_CORRUPT);
    c->inode_gen[7]--;
    /* forged record with good CRC pointing at guard block / alias block */
    {
        uint8_t *t = sram + 16;
        uint32_t n = get32(sram + 8);
        put32(t + 16, 0);
        put32(sram + 12, rf_crc32(sram + 16, n * 20u));
        CHECK(rf_boot(c, sram, 0x1234, 1) == RF_BOOT_DROP_CORRUPT);
        put32(t + 16, 16384);
        put32(sram + 12, rf_crc32(sram + 16, n * 20u));
        CHECK(rf_boot(c, sram, 0x1234, 1) == RF_BOOT_DROP_CORRUPT);
    }
    /* RF-01: forged valid-CRC records with wrapping uint32 zone/nz fields */
    {
        static const uint32_t bad_zone[2] = {0xFFFFFFFFu, 0x80000000u};
        static const uint32_t bad_nz[2] = {1u, 0x80000001u};
        uint8_t *t = sram + 16;
        uint32_t n = get32(sram + 8);
        int k;
        for (k = 0; k < 2; ++k) {
            memcpy(sram, copy, RF_META_BYTES);
            put32(t + 4, bad_zone[k]);
            put32(t + 8, bad_nz[k]);
            put32(sram + 12, rf_crc32(sram + 16, n * 20u));
            CHECK(rf_boot(c, sram, 0x1234, 1) == RF_BOOT_DROP_CORRUPT);
            CHECK(rf_valid_entries(c) == 0);
        }
    }
    free(copy);
    free(sram);
    free(c);
}

/* RF-02: even a zero-length event at zone == RF_MAX_ZONES must be ignored */
static void test_event_bounds(void)
{
    rf_cache_t *c = mk(POL_COMBINED, 2048, 64);
    uint32_t before = c->st.total_cycles;

    ev(c, EV_WRITE, 7, (uint16_t)RF_MAX_ZONES, 0);
    CHECK(c->inode_gen[7] == 0 && c->st.total_cycles == before);
    ev(c, EV_READ, 7, (uint16_t)RF_MAX_ZONES, 0);
    rf_finish(c);
    CHECK(c->rw_n == 0 && c->st.total_cycles == before);
    /* highest in-range zone remains accepted */
    ev(c, EV_WRITE, 7, (uint16_t)(RF_MAX_ZONES - 1u), 1);
    CHECK(c->inode_gen[7] == 1);
    free(c);
}

static void test_hw_guard(void)
{
    rf_cache_t *c;
    uint32_t i;
    CHECK(rf_hw_check(16384, 1, 0) == RF_E_RANGE);
    CHECK(rf_hw_check(0x800000u, 1, 0) == RF_E_RANGE);
    CHECK(rf_hw_check(16383, 2, 0) == RF_E_RANGE);
    CHECK(rf_hw_check(0xFFFFFFFFu, 2, 1) == RF_E_RANGE);
    CHECK(rf_hw_check(0, 1, 1) == RF_E_GUARD);
    CHECK(rf_hw_check(1, 1, 1) == RF_E_GUARD);
    CHECK(rf_hw_check(2, 1, 1) == RF_OK);
    CHECK(rf_hw_check(16383, 1, 1) == RF_OK);
    /* full-budget ring churn: every entry stays in [2, 16384) */
    c = mk(POL_BLOCK, RF_USABLE_BLOCKS + 99u, 0);
    CHECK(c->cfg.budget_blocks == RF_USABLE_BLOCKS);
    for (i = 0; i < 3u * RF_MAX_ZONES; ++i)
        ev(c, EV_READ, 3, (uint16_t)(i % RF_MAX_ZONES), 1);
    for (i = 0; i < c->nent; ++i)
        if (c->ent[i].valid)
            CHECK(c->ent[i].base >= RF_GUARD_BLOCKS && c->ent[i].base + c->ent[i].nblk <= RF_TOTAL_BLOCKS);
    CHECK(c->st.hw_rejects == 0);
    free(c);
}

static void test_policies_and_matrix(void)
{
    static const uint32_t budgets[4] = {512u, 2048u, 8192u, RF_USABLE_BLOCKS};
    int b, p, wl;
    rf_stats_t s;
    for (b = 0; b < 4; ++b)
        for (p = 0; p < POL_COUNT; ++p)
            for (wl = 0; wl < WL_COUNT; ++wl) {
                rf_cfg_t cfg = {(rf_policy_t)p, budgets[b], RF_RW_ZONES_DEF, 0, 0};
                rf_run(&cfg, wl, &s);
                CHECK(s.stale_reads == 0 && s.hw_rejects == 0);
                if (p == POL_DISABLED)
                    CHECK(s.hits == 0 && s.fill_cycles == 0 && s.avoided_smartport_reads == 0);
                if (p == POL_EXEC)
                    CHECK(s.saved_process_banks == s.hits);
                if (p == POL_BLOCK)
                    CHECK(s.saved_process_banks == 0);
            }
    /* exec-only with a 64 KiB RamWorks: resident sh never pays a RamFactor copy */
    {
        rf_cfg_t cfg = {POL_EXEC, 512, RF_RW_ZONES_DEF, 0, 0}, c0 = {POL_DISABLED, 512, RF_RW_ZONES_DEF, 0, 0};
        rf_stats_t s0;
        rf_run(&cfg, WL_SPAWN, &s);
        rf_run(&c0, WL_SPAWN, &s0);
        CHECK(s.hits == 0 && s.total_cycles <= s0.total_cycles + 60u * CYC_RF_WRITE_512);
    }
    /* exec-only shell spawn: 1 cold miss then 19 hits */
    {
        rf_cfg_t cfg = {POL_EXEC, 512, 0, 0, 0};   /* no RamWorks: pure RF path */
        rf_run(&cfg, WL_SPAWN, &s);
        CHECK(s.misses == 1 && s.hits == 19 && s.interactive_ops == 20);
        CHECK(s.tail_max == 60u * CYC_SP_READ_512 + 60u * CYC_RF_WRITE_512);
    }
    /* determinism */
    {
        rf_cfg_t cfg = {POL_COMBINED, 2048, RF_RW_ZONES_DEF, 0, 0};
        rf_stats_t s2;
        rf_run(&cfg, WL_CONCURRENT, &s);
        rf_run(&cfg, WL_CONCURRENT, &s2);
        CHECK(memcmp(&s, &s2, sizeof s) == 0);
    }
    CHECK(rf_crc32((const uint8_t *)"123456789", 9) == 0xCBF43926u);
}

int main(void)
{
    test_stale_matrix();
    test_media_osupdate();
    test_negative_controls();
    test_interrupted_fill();
    test_boot_contract();
    test_event_bounds();
    test_hw_guard();
    test_policies_and_matrix();
    printf("%s %d/%d checks\n", fails ? "FAIL" : "PASS", checks - fails, checks);
    return fails ? 1 : 0;
}
