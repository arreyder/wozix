/*
 * test_wpu_e2e_multibank.c -- RamWorks ($C073) multi-bank predictive
 * coherence for the A2-1665 observer -> RP2350 bridge (A2-1670).
 *
 * The predictor cache is bank-tagged: a cache entry is only ever served
 * when (generation, bank, addr, len) match exactly. This suite drives
 * sequential scans and watched writes across the four WPU_PRED_MAX_BANKS
 * RamWorks Aux banks (0..3; $C073 values are masked to two bits, so a
 * bank 7 write selects bank 3) and proves:
 *
 *   - a bank-B entry is never served for a bank-A demand (no bleed);
 *   - a write in one bank never corrupts another bank's demand value
 *     (each bank's memory is independent storage);
 *   - a watched write in the current bank invalidates that bank's
 *     prediction (recompute), and the recomputed value is the new one;
 *   - every served/recomputed digest equals the independent
 *     wpu_pred_digest_sw() oracle of the *current* bank memory, and
 *     stats.serve_mismatches stays 0 throughout.
 */
#include <stdio.h>
#include <string.h>

#include "a2fpga_trace.h"
#include "wpu_e2e_bridge.h"

#define BANKS 4u
#define MEM_LEN 0x10000u
#define WATCH_BASE 0x2000u
#define WATCH_LEN 0x2000u

static int checks;
static int fails;

#define CHECK(cond, msg)                                                  \
    do {                                                                  \
        checks++;                                                         \
        if (!(cond)) {                                                    \
            fails++;                                                      \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));        \
        }                                                                 \
    } while (0)

static uint8_t mem[BANKS * MEM_LEN];
static wpu_e2e_bridge_t br;

static void fill_mem(void)
{
    uint32_t bank;
    uint32_t i;
    for (bank = 0u; bank < BANKS; bank++) {
        for (i = 0u; i < MEM_LEN; i++) {
            mem[bank * MEM_LEN + i] =
                (uint8_t)(0x21u + (uint8_t)(bank * 0x37u) +
                          (uint8_t)(i * 13u) + (uint8_t)(i >> 7));
        }
    }
}

static void fresh(void)
{
    memset(&br, 0, sizeof(br));
    CHECK(wpu_e2e_bridge_init(&br, mem, MEM_LEN, WATCH_BASE, WATCH_LEN) == 0,
          "bridge init");
}

static void feed(uint16_t addr, uint8_t data, uint8_t flags)
{
    a2f_event_t ev;
    memset(&ev, 0, sizeof(ev));
    ev.delta_cycles = 4u;
    ev.address = addr;
    ev.data = data;
    ev.flags = flags;
    wpu_e2e_bridge_trace(&br, &ev);
}

static void set_bank(uint8_t bank)
{
    feed(WPU_PRED_C073_ADDR, bank, A2F_FLAG_WRITE);
}

static void scan(uint16_t addr, uint16_t len)
{
    uint16_t i;
    for (i = 0u; i < len; i++) {
        uint16_t a = (uint16_t)(addr + i);
        feed(a, mem[(size_t)br.bank * MEM_LEN + a], 0u);
    }
}

static void write_byte(uint16_t addr, uint8_t val)
{
    feed(addr, val, A2F_FLAG_WRITE);
    mem[(size_t)br.bank * MEM_LEN + addr] = val;
}

static int digest_eq(const wpu_pred_digest_t *a, const wpu_pred_digest_t *b)
{
    return a->crc32_local == b->crc32_local && a->fnv1a == b->fnv1a &&
           a->mul32 == b->mul32;
}

static wpu_pred_digest_t oracle(uint8_t bank, uint16_t addr, uint16_t len)
{
    wpu_pred_digest_t want;
    wpu_pred_digest_sw(mem + (size_t)bank * MEM_LEN + addr, len, &want);
    return want;
}

static int digest_eq_oracle(const wpu_pred_digest_t *got, uint8_t bank,
                            uint16_t addr, uint16_t len)
{
    wpu_pred_digest_t want = oracle(bank, addr, len);
    return digest_eq(got, &want);
}

static void test_bank_tagged_isolation(void)
{
    wpu_pred_digest_t a0;
    wpu_pred_digest_t b1;
    wpu_pred_digest_t got;
    uint8_t served = 9u;

    fresh();
    set_bank(0u);
    scan(WATCH_BASE, 512u); /* block 0 -> enqueue block 1 (0x2200) */
    CHECK(wpu_e2e_bridge_worker(&br, 8u) >= 1u, "bank 0 speculated");
    CHECK(wpu_e2e_bridge_demand(&br, 0x2200u, 512u, 0u, &a0, &served) == 1,
          "bank 0 block 1 served from the cache");
    CHECK(served == 1u, "bank 0 hit flag");
    CHECK(digest_eq_oracle(&a0, 0u, 0x2200u, 512u), "bank 0 digest");

    /* the same address demanded in bank 1 must NOT be the bank 0 entry,
     * even while bank 0 is selected (the cache is bank-tagged) */
    CHECK(wpu_e2e_bridge_demand(&br, 0x2200u, 512u, 1u, &b1, &served) == 0,
          "bank 1 demand does not hit the bank 0 entry");
    CHECK(digest_eq_oracle(&b1, 1u, 0x2200u, 512u), "bank 1 digest");
    CHECK(b1.crc32_local != a0.crc32_local, "bank values differ");

    set_bank(1u);
    scan(WATCH_BASE, 512u);
    CHECK(wpu_e2e_bridge_worker(&br, 8u) >= 1u, "bank 1 speculated");
    CHECK(wpu_e2e_bridge_demand(&br, 0x2200u, 512u, 1u, &got, &served) == 1,
          "bank 1 block 1 served");
    CHECK(digest_eq_oracle(&got, 1u, 0x2200u, 512u), "bank 1 served value");

    /* a watched write in bank 1 changes only bank 1's current value */
    write_byte(0x2200u, (uint8_t)(oracle(1u, 0x2200u, 1u).crc32_local ^ 0x5Au));
    CHECK(br.stats.writes_watched > 0u, "write observed");
    CHECK(wpu_e2e_bridge_demand(&br, 0x2200u, 512u, 1u, &got, &served) == 0,
          "bank 1 write invalidates its prediction");
    CHECK(digest_eq_oracle(&got, 1u, 0x2200u, 512u),
          "bank 1 recomputes the written value");
    CHECK(got.crc32_local != b1.crc32_local, "bank 1 value changed");

    CHECK(wpu_e2e_bridge_demand(&br, 0x2200u, 512u, 0u, &got, &served) == 0,
          "bank 0 unaffected by the bank 1 write (no cache)");
    CHECK(digest_eq(&got, &a0), "bank 0 value unchanged by the bank 1 write");
    CHECK(br.stats.serve_mismatches == 0u, "no stale serve in scenario 1");
    CHECK(br.stats.bank_switches == 2u, "two $C073 switches tracked");
}

static void test_cross_bank_write_isolation(void)
{
    wpu_pred_digest_t c2;
    wpu_pred_digest_t got;
    uint8_t served = 9u;

    fresh();
    set_bank(2u);
    scan(WATCH_BASE, 512u);
    (void)wpu_e2e_bridge_worker(&br, 8u);
    CHECK(wpu_e2e_bridge_demand(&br, 0x2200u, 512u, 2u, &c2, &served) == 1,
          "bank 2 block 1 served");
    CHECK(digest_eq_oracle(&c2, 2u, 0x2200u, 512u), "bank 2 digest");

    set_bank(3u);
    write_byte(0x2200u, 0x00u); /* bank 3 same address, different storage */
    CHECK(wpu_e2e_bridge_demand(&br, 0x2200u, 512u, 3u, &got, &served) == 0,
          "bank 3 demand recomputes");
    CHECK(digest_eq_oracle(&got, 3u, 0x2200u, 512u), "bank 3 digest");
    CHECK(got.crc32_local != c2.crc32_local, "bank 3 value differs");

    CHECK(wpu_e2e_bridge_demand(&br, 0x2200u, 512u, 2u, &got, &served) == 0,
          "bank 2 demand recomputes after the switch");
    CHECK(digest_eq(&got, &c2), "bank 2 value untouched by the bank 3 write");
    CHECK(br.stats.serve_mismatches == 0u, "no stale serve in scenario 2");
}

static void test_per_bank_demands(void)
{
    wpu_pred_digest_t got;
    wpu_pred_digest_t want;
    uint32_t seen[BANKS];
    uint8_t served = 9u;
    uint32_t b;
    uint32_t o;

    fresh();
    for (b = 0u; b < BANKS; b++) {
        set_bank((uint8_t)b);
        CHECK(br.bank == b, "tracked bank matches the mask");
        CHECK(wpu_e2e_bridge_demand(&br, WATCH_BASE, 256u, (uint8_t)b, &got,
                                    &served) == 0, "fresh bank demand misses");
        want = oracle((uint8_t)b, WATCH_BASE, 256u);
        CHECK(digest_eq(&got, &want), "per-bank digest matches the oracle");
        seen[b] = got.crc32_local;
    }
    for (b = 0u; b < BANKS; b++) {
        for (o = b + 1u; o < BANKS; o++) {
            CHECK(seen[b] != seen[o], "bank digests are pairwise distinct");
        }
    }
    CHECK(br.stats.serve_mismatches == 0u, "no stale serve in scenario 3");
}

static void test_bank_mask(void)
{
    wpu_pred_digest_t got;
    uint8_t served = 9u;

    fresh();
    set_bank(7u); /* $C073 is two-bit here: 7 masks to 3 */
    CHECK(br.bank == (7u & (WPU_PRED_MAX_BANKS - 1u)),
          "$C073 bank value masks into range");
    feed(WATCH_BASE, mem[(size_t)br.bank * MEM_LEN + WATCH_BASE], 0u);
    CHECK(wpu_e2e_bridge_demand(&br, WATCH_BASE, 128u, br.bank, &got,
                                &served) == 0, "masked bank demand misses");
    CHECK(digest_eq_oracle(&got, br.bank, WATCH_BASE, 128u),
          "masked bank digest matches the oracle");
    CHECK(br.stats.serve_mismatches == 0u, "no stale serve in scenario 4");
}

static void test_interleaved_banks(void)
{
    wpu_pred_digest_t got;
    uint32_t b;

    fresh();
    for (b = 0u; b < BANKS; b++) {
        set_bank((uint8_t)b);
        scan(WATCH_BASE, 512u);
        (void)wpu_e2e_bridge_worker(&br, 8u);
    }
    for (b = 0u; b < BANKS; b++) {
        uint8_t served = 9u;
        CHECK(wpu_e2e_bridge_demand(&br, 0x2200u, 512u, (uint8_t)b, &got,
                                    &served) >= 0, "interleaved demand");
        CHECK(digest_eq_oracle(&got, (uint8_t)b, 0x2200u, 512u),
              "interleaved digest matches the oracle");
    }
    CHECK(br.stats.serve_mismatches == 0u, "no stale serve in scenario 5");
}

int main(void)
{
    fill_mem();
    test_bank_tagged_isolation();
    test_cross_bank_write_isolation();
    test_per_bank_demands();
    test_bank_mask();
    test_interleaved_banks();
    printf("wpu_e2e_multibank: %d checks, %d failures\n", checks, fails);
    return fails == 0 ? 0 : 1;
}
