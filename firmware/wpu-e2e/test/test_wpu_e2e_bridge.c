/*
 * HOST unit + hazard tests for the A2FPGA observer -> RP2350 predictive
 * worker bridge (A2-1665). Proves the hint/coherence contract:
 *   - a2f_event_t records classify into hints (SEQ/STRIDED) with a
 *     generation+bank tag;
 *   - writes inside the watched window, $C073 bank switches and IRQ
 *     vector fetches invalidate (epoch bump) and clear the last hint;
 *   - every demand result equals a digest of the CURRENT memory
 *     (serve_mismatches == 0), hits are served from the coherent cache,
 *     and hazards force misses instead of stale serves;
 *   - the WOZIX override and the adaptive combine policy behave.
 */
#include <stdio.h>
#include <string.h>

#include "wpu_e2e_bridge.h"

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

#define BANKS 4u
static uint8_t mem[BANKS * 0x10000];
static wpu_e2e_bridge_t br;

static void fill(void)
{
    unsigned i;
    for (i = 0u; i < sizeof(mem); i++) {
        mem[i] = (uint8_t)(0x41u + (uint8_t)(i % 23u));
    }
}

static void fresh(uint16_t base, uint16_t len)
{
    memset(&br, 0, sizeof(br));
    fill();
    CHECK(wpu_e2e_bridge_init(&br, mem, 0x10000u, base, len) == 0,
          "bridge init");
}

/* One read event into the watch window. */
static void rd(uint16_t addr, uint32_t delta)
{
    a2f_event_t ev;
    memset(&ev, 0, sizeof(ev));
    ev.delta_cycles = delta;
    ev.address = addr;
    ev.data = mem[addr];
    ev.flags = 0;
    wpu_e2e_bridge_trace(&br, &ev);
}

static void wr(uint16_t addr, uint8_t v)
{
    a2f_event_t ev;
    memset(&ev, 0, sizeof(ev));
    ev.address = addr;
    ev.data = v;
    ev.flags = A2F_FLAG_WRITE;
    wpu_e2e_bridge_trace(&br, &ev);
    mem[addr] = v;
}

static void irq_fetch(void)
{
    a2f_event_t ev;
    memset(&ev, 0, sizeof(ev));
    ev.address = 0xFFFEu;
    ev.flags = A2F_FLAG_IRQ;
    wpu_e2e_bridge_trace(&br, &ev);
}

/* Sequential scan of `n` bytes from `base` (stride 1, enough to
 * classify after 32 sustained reads). */
static void scan(uint16_t base, uint16_t n)
{
    uint16_t i;
    for (i = 0u; i < n; i++) {
        rd((uint16_t)(base + i), 4u);
    }
}

static int digest_eq(const wpu_pred_digest_t *a, const wpu_pred_digest_t *b)
{
    return a->crc32_local == b->crc32_local && a->fnv1a == b->fnv1a &&
           a->mul32 == b->mul32;
}

static void test_policy(void)
{
    CHECK(wpu_e2e_offload_enabled(NULL, NULL) == 1, "no env -> offload on");
    CHECK(wpu_e2e_offload_enabled("1", NULL) == 0, "NO_OFFLOAD=1 disables");
    CHECK(wpu_e2e_offload_enabled(NULL, "0") == 0, "OFFLOAD=0 disables");
    CHECK(wpu_e2e_offload_enabled("01", "yes") == 1,
          "non-exact values do not disable");
    CHECK(wpu_e2e_offload_enabled("", "") == 1, "empty values do not disable");
}

static void test_classify_and_hints(void)
{
    fresh(0x4000u, 0x2000u);
    scan(0x4000u, 700u);
    CHECK(br.stats.events >= 700u, "observer records counted");
    CHECK(br.snoop.stats.seq_classified > 0u, "SEQ_BLOCK classified");
    CHECK(br.stats.hints_emitted > 0u, "hints emitted");
    CHECK(br.last_hint.valid == 1u, "last hint valid");
    CHECK(br.last_hint.generation == wpu_e2e_generation(&br),
          "hint generation == current epoch");
    CHECK(br.last_hint.bank == 0u, "hint bank tracked");
    CHECK(br.last_hint.kind == WPU_E2E_HINT_SEQ, "hint kind SEQ");
    CHECK(br.cycle == 700u * 4u, "observer clock from deltas");

    /* marker records are not bus cycles */
    {
        a2f_event_t ev;
        uint32_t ev_before = br.stats.events;
        memset(&ev, 0, sizeof(ev));
        ev.flags = A2F_FLAG_MARKER;
        ev.data = A2F_MARKER_TRIGGER;
        CHECK(wpu_e2e_bridge_trace(&br, &ev) == WPU_SNOOP_NONE,
              "marker classified none");
        CHECK(br.stats.events == ev_before, "marker not counted as a cycle");
    }

    /* strided scan classifies too */
    fresh(0x4000u, 0x2000u);
    {
        uint16_t a;
        for (a = 0x4000u; a < 0x4100u; a = (uint16_t)(a + 4u)) {
            rd(a, 1u);
        }
    }
    CHECK(br.snoop.stats.strided_classified > 0u, "STRIDED classified");
}

static void test_coherence_hazards(void)
{
    uint8_t served = 0u;
    wpu_pred_digest_t d;

    /* The classifier speculates the NEXT block: scanning block 0
     * enqueues block 0x4200, which the worker precomputes. */
    fresh(0x4000u, 0x2000u);
    scan(0x4000u, 1200u);
    wpu_e2e_bridge_worker(&br, 8u);
    CHECK(wpu_e2e_bridge_demand(&br, 0x4200u, 512u, 0u, &d, &served) == 1,
          "precomputed next block served from cache");
    CHECK(served == 1u, "served flag set");
    {
        wpu_pred_digest_t want;
        wpu_pred_digest_sw(mem + 0x4200u, 512u, &want);
        CHECK(digest_eq(&d, &want), "served digest == current memory");
    }
    CHECK(br.stats.serve_mismatches == 0u, "no serve mismatch (hit)");
    CHECK(br.stats.serves_hit == 1u && br.stats.serves_miss == 0u,
          "hit accounting");

    /* Write hazard: invalidate, demand must recompute (miss) and match
     * the NEW bytes; the pre-invalidation digest must not be served. */
    {
        wpu_pred_digest_t old = d;
        uint32_t gen_before = wpu_e2e_generation(&br);
        wr(0x4201u, (uint8_t)(mem[0x4201u] ^ 0xFFu));
        CHECK(wpu_e2e_generation(&br) != gen_before, "write bumps epoch");
        CHECK(br.last_hint.valid == 0u, "write clears the last hint");
        served = 9u;
        CHECK(wpu_e2e_bridge_demand(&br, 0x4200u, 512u, 0u, &d, &served) == 0,
              "post-write demand misses");
        CHECK(served == 0u, "miss flagged as recompute");
        {
            wpu_pred_digest_t want;
            wpu_pred_digest_sw(mem + 0x4200u, 512u, &want);
            CHECK(digest_eq(&d, &want), "post-write digest == new memory");
        }
        CHECK(!digest_eq(&d, &old), "stale digest was not served");
        CHECK(br.stats.serve_mismatches == 0u, "no serve mismatch (hazard)");
    }

    /* $C073 bank switch hazard: bank 1 demand must not see bank 0 data. */
    {
        a2f_event_t ev;
        memset(&ev, 0, sizeof(ev));
        ev.address = WPU_PRED_C073_ADDR;
        ev.data = 1u;
        ev.flags = A2F_FLAG_WRITE;
        wpu_e2e_bridge_trace(&br, &ev);
        CHECK(br.bank == 1u, "bank tracked from $C073");
        CHECK(br.stats.bank_switches == 1u, "bank switch counted");
        CHECK(br.stats.invalidations >= 1u, "bank switch invalidated");
        CHECK(wpu_e2e_bridge_demand(&br, 0x4200u, 512u, 1u, &d, NULL) >= 0,
              "bank1 demand ok");
        {
            wpu_pred_digest_t want;
            wpu_pred_digest_sw(mem + 0x10000u + 0x4200u, 512u, &want);
            CHECK(digest_eq(&d, &want), "bank1 digest == bank1 memory");
        }
    }

    /* IRQ vector fetch hazard: boundary invalidation + generation bump. */
    {
        uint32_t gen_before;
        fresh(0x4000u, 0x2000u);
        scan(0x4000u, 1200u);
        wpu_e2e_bridge_worker(&br, 8u);
        gen_before = wpu_e2e_generation(&br);
        irq_fetch();
        CHECK(br.stats.irq_boundaries >= 1u, "IRQ boundary counted");
        CHECK(wpu_e2e_generation(&br) != gen_before, "IRQ bumps epoch");
        CHECK(wpu_e2e_bridge_demand(&br, 0x4200u, 512u, 0u, &d, &served) == 0,
              "post-IRQ demand recomputes");
        CHECK(br.stats.serve_mismatches == 0u, "no serve mismatch (IRQ)");
    }
}

static void test_capture_drain(void)
{
    static a2f_event_t ring[256];
    a2f_capture_t cap;
    a2f_filter_t filter;
    uint16_t i;
    unsigned used;

    memset(&filter, 0, sizeof(filter));
    CHECK(a2f_capture_init(&cap, ring, 256u, &filter) == 0, "capture init");
    for (i = 0u; i < 64u; i++) {
        a2f_event_t ev;
        memset(&ev, 0, sizeof(ev));
        ev.delta_cycles = 1u;
        ev.address = (uint16_t)(0x4000u + i);
        ev.data = mem[0x4000u + i];
        CHECK(a2f_capture_push(&cap, i, ev.address, ev.data, ev.flags) != -1,
              "capture push");
    }
    fresh(0x4000u, 0x2000u);
    used = wpu_e2e_bridge_drain(&br, &cap);
    CHECK(used == 64u, "drain consumed all records");
    CHECK(br.stats.events == 64u, "drain counted events");
    CHECK(br.cycle == 63u, "drain advanced the observer clock");
}

static void test_crc_chained_and_policy(void)
{
    uint32_t crc = 0u;
    uint32_t ref;
    uint16_t addr = 0x4000u;
    uint16_t len = 1536u; /* three 512-byte blocks */

    fresh(addr, 0x2000u);
    scan(addr, len);
    wpu_e2e_bridge_worker(&br, 8u);
    CHECK(wpu_e2e_bridge_crc32(&br, addr, len, 0u, &crc) == 0,
          "chained crc32 runs");
    ref = wpu_sw_crc32_update(0xFFFFFFFFu, mem + addr, len) ^ 0xFFFFFFFFu;
    CHECK(crc == ref, "chained crc32 == whole-buffer reference");
    CHECK(br.snoop.stats.policy_combine >= 1u, "combine policy used");
    CHECK(br.snoop.stats.chain_hits >= 1u, "at least one block served");
    CHECK(br.stats.serve_mismatches == 0u, "no serve mismatch (crc)");

    /* Hazard mid-chain: corrupt block 2, invalidate, re-chain. */
    wr((uint16_t)(addr + 1024u), (uint8_t)(mem[addr + 1024u] ^ 0x5Au));
    crc = 0u;
    CHECK(wpu_e2e_bridge_crc32(&br, addr, len, 0u, &crc) == 0,
          "chained crc32 after hazard");
    ref = wpu_sw_crc32_update(0xFFFFFFFFu, mem + addr, len) ^ 0xFFFFFFFFu;
    CHECK(crc == ref, "post-hazard crc32 == reference");
    CHECK(br.stats.serve_mismatches == 0u, "no serve mismatch (crc hazard)");

    /* Small blocks use the reactive path (bit-identical). */
    {
        uint16_t small = 128u;
        crc = 0u;
        CHECK(wpu_e2e_bridge_crc32(&br, addr, small, 0u, &crc) == 0,
              "small reactive crc runs");
        ref = wpu_sw_crc32_update(0xFFFFFFFFu, mem + addr, small) ^ 0xFFFFFFFFu;
        CHECK(crc == ref, "reactive small-block crc == reference");
    }
}

/* A2-1685: multi-window 4 KiB prefetch. Scanning window N makes the
 * classifier speculate window N+1; the chained CRC32 demand for N+1 is
 * then served from the precomputed digest and the running value equals
 * a one-shot CRC of the whole prefix. */
static void test_multiwindow_prefetch(void)
{
    const uint16_t base = 0x2000u;
    const uint16_t win = 4096u;
    const unsigned nwin = 8u; /* 32 KiB */
    uint32_t crc = 0u;
    uint32_t ref;
    uint16_t w;
    uint32_t hits0;

    fresh(base, (uint16_t)(nwin * win));
    wpu_e2e_bridge_set_block(&br, win);
    hits0 = br.snoop.stats.chain_hits;
    for (w = 0u; w < nwin; w++) {
        uint16_t wa = (uint16_t)(base + w * win);
        scan(wa, win); /* the application's scan drives speculation */
        (void)wpu_e2e_bridge_worker(&br, 8u);
        CHECK(wpu_e2e_bridge_crc32(&br, wa, win, 0u, &crc) == 0,
              "mw window chained crc");
        ref = wpu_sw_crc32_update(0xFFFFFFFFu, mem + base,
                                  (uint16_t)((w + 1u) * win)) ^ 0xFFFFFFFFu;
        CHECK(crc == ref, "mw running crc == prefix reference");
    }
    CHECK(br.snoop.stats.chain_hits > hits0, "mw window served from prefetch");
    CHECK(br.snoop.stats.chain_hits - hits0 >= nwin - 1u,
          "every window after the first is served from prefetch");
    CHECK(br.stats.serve_mismatches == 0u, "no stale serve (multiwindow)");
    ref = wpu_sw_crc32_update(0xFFFFFFFFu, mem + base,
                              (uint16_t)(nwin * win)) ^ 0xFFFFFFFFu;
    CHECK(crc == ref, "mw final crc == one-shot");
}

static void test_backpressure(void)
{
    /* A long scan over many blocks without pumping fills the 8-deep
     * worker queue; hints are dropped, never stale. */
    fresh(0x4000u, 0x4000u);
    scan(0x4000u, 16000u);
    CHECK(br.pred.stats.hints_dropped_full > 0u,
          "queue backpressure observed");
    CHECK(br.stats.serve_mismatches == 0u, "no serve mismatch (backpressure)");
}

static void test_bad_args(void)
{
    CHECK(wpu_e2e_bridge_init(NULL, mem, 0x10000u, 0u, 0u) == -1,
          "NULL bridge rejected");
    CHECK(wpu_e2e_bridge_init(&br, NULL, 0x10000u, 0u, 0u) == -1,
          "NULL memory rejected");
    CHECK(wpu_e2e_bridge_trace(NULL, NULL) == -1, "NULL trace rejected");
    CHECK(wpu_e2e_bridge_demand(&br, 0x4000u, 0u, 0u, NULL, NULL) == -1,
          "bad demand rejected");
    CHECK(wpu_e2e_bridge_crc32(&br, 0x4000u, 0u, 0u, NULL) == -1,
          "bad crc rejected");
}

int main(void)
{
    test_policy();
    test_classify_and_hints();
    test_coherence_hazards();
    test_capture_drain();
    test_crc_chained_and_policy();
    test_multiwindow_prefetch();
    test_backpressure();
    test_bad_args();
    printf("wpu_e2e_bridge: %d checks, %d failures\n", checks, fails);
    if (fails == 0) {
        printf("PASS\n");
        return 0;
    }
    printf("FAIL\n");
    return 1;
}
