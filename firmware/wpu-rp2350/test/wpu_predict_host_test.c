/* A2-1657 HOST test: predictive offload end-to-end workload.
 * Three modes over the same streamed blocks must be bit-identical:
 * (a) 65C02 software baseline, (b) reactive WPU (observer off,
 * demand-miss compute), (c) predictive WPU (observer hints + worker
 * pump ahead of demand). Plus coherency negatives: mid-stream
 * mutation, stale queued job, bank-switch/$C073 invalidation,
 * MMIO-reset invalidation, outside-watch write non-invalidation,
 * mispredicted stride, queue-full backpressure, bounds. */
#include <stdio.h>
#include <string.h>
#include "wpu_predict.h"
#include "wpu_mmio.h"

static int checks, fails;
static void check(int cond, const char *what)
{
    ++checks;
    if (!cond) { ++fails; printf("FAIL: %s\n", what); }
}

#define MEM_PER_BANK 4096
#define NBANKS 2
#define BLK 256
#define NBLOCK 8
#define WATCH_BASE 0x400

static uint8_t mem[MEM_PER_BANK * NBANKS];

static void fill_mem(void)
{
    unsigned i;
    for (i = 0; i < sizeof mem; ++i) {
        unsigned bank = i / MEM_PER_BANK, off = i % MEM_PER_BANK;
        mem[i] = (uint8_t)(off * (bank ? 17 : 31) + (bank ? 99 : 7) + (off >> 4));
    }
}

static int digest_eq(const wpu_pred_digest_t *a, const wpu_pred_digest_t *b)
{
    return a->crc32_local == b->crc32_local && a->fnv1a == b->fnv1a &&
           a->mul32 == b->mul32;
}

static void agg_xor(wpu_pred_digest_t *agg, const wpu_pred_digest_t *d)
{
    agg->crc32_local ^= d->crc32_local;
    agg->fnv1a ^= d->fnv1a;
    agg->mul32 ^= d->mul32;
}

/* modes: 0 software, 1 reactive, 2 predictive. Returns aggregate. */
static wpu_pred_digest_t run_workload(int mode, wpu_predict_t *svc_out)
{
    wpu_pred_digest_t agg = {0, 0, 0}, d;
    unsigned k;
    wpu_predict_t svc;
    memset(&svc, 0, sizeof svc);
    if (mode != 0) {
        wpu_predict_init(&svc, mem, MEM_PER_BANK);
        wpu_predict_watch(&svc, WATCH_BASE, NBLOCK * BLK);
        wpu_predict_observer(&svc, mode == 2);
    }
    for (k = 0; k < NBLOCK; ++k) {
        uint16_t addr = (uint16_t)(WATCH_BASE + k * BLK);
        if (mode == 0) {
            wpu_pred_digest_sw(mem + addr, BLK, &d);
        } else {
            /* guest streams block reads; pump worker ahead of demand */
            wpu_predict_observe(&svc, addr, 0, 0);
            wpu_predict_pump(&svc, WPU_PRED_QUEUE_DEPTH);
            check(wpu_predict_digest(&svc, addr, BLK, 0, &d) >= 0, "demand ok");
        }
        agg_xor(&agg, &d);
    }
    if (svc_out) *svc_out = svc;
    return agg;
}

static void fresh_svc(wpu_predict_t *svc)
{
    wpu_predict_init(svc, mem, MEM_PER_BANK);
    wpu_predict_watch(svc, WATCH_BASE, NBLOCK * BLK);
}

int main(void)
{
    wpu_predict_t svc;
    wpu_pred_digest_t agg_sw, agg_re, agg_pr, d, want;
    unsigned k;

    fill_mem();

    agg_sw = run_workload(0, NULL);
    agg_re = run_workload(1, &svc);
    check(digest_eq(&agg_sw, &agg_re), "software == reactive aggregate");
    check(svc.stats.misses == NBLOCK && svc.stats.hits == 0, "reactive: all miss");
    check(svc.stats.hints_emitted == 0, "reactive: no hints (observer off)");

    agg_pr = run_workload(2, &svc);
    check(digest_eq(&agg_sw, &agg_pr), "software == predictive aggregate");
    check(svc.stats.hits == 5, "predictive: 5 of 8 blocks hit");
    check(svc.stats.misses == 3, "predictive: first 3 blocks miss (detector warm-up)");
    check(svc.stats.hints_emitted == 5, "predictive: 5 hints emitted");
    printf("predict_workload: hits=%u misses=%u hints=%u dropped_full=%u "
           "invalidations=%u discarded=%u mispredicts=%u reactive=%u\n",
           svc.stats.hits, svc.stats.misses, svc.stats.hints_emitted,
           svc.stats.hints_dropped_full, svc.stats.invalidations,
           svc.stats.discarded, svc.stats.mispredicts, svc.stats.reactive_computes);

    /* digest matches software reference for a single block */
    fresh_svc(&svc);
    wpu_pred_digest_sw(mem + WATCH_BASE, BLK, &want);
    check(wpu_predict_digest(&svc, WATCH_BASE, BLK, 0, &d) == 0 &&
          digest_eq(&d, &want), "demand miss == sw digest");

    /* --- mid-stream mutation invalidates; stale entry never served --- */
    fresh_svc(&svc);
    check(wpu_predict_enqueue(&svc, WATCH_BASE, BLK, 0) == 0, "enqueue ok");
    check(wpu_predict_pump(&svc, 8) == 1, "pump runs job");
    check(wpu_predict_digest(&svc, WATCH_BASE, BLK, 0, &d) == 1, "hit before mutation");
    { wpu_pred_digest_t before = d;
      mem[WATCH_BASE + 10] ^= 0xFF; /* guest writes the watched block */
      check(wpu_predict_observe(&svc, (uint16_t)(WATCH_BASE + 10), 1, 0) == 0, "observe write");
      check(svc.stats.invalidations >= 1, "watched write invalidates");
      wpu_pred_digest_sw(mem + WATCH_BASE, BLK, &want);
      check(wpu_predict_digest(&svc, WATCH_BASE, BLK, 0, &d) == 0, "miss after mutation (not stale hit)");
      check(digest_eq(&d, &want), "post-mutation digest == sw(new bytes)");
      check(!digest_eq(&d, &before), "post-mutation digest differs from stale");
      mem[WATCH_BASE + 10] ^= 0xFF; /* restore for later tests */
    }

    /* --- stale queued job discarded at pump, never cached --- */
    fresh_svc(&svc);
    check(wpu_predict_enqueue(&svc, WATCH_BASE, BLK, 0) == 0, "enqueue stale candidate");
    mem[WATCH_BASE + 3] ^= 0x5A;
    wpu_predict_observe(&svc, (uint16_t)(WATCH_BASE + 3), 1, 0); /* invalidates */
    check(wpu_predict_pump(&svc, 8) == 0, "stale job not run");
    check(svc.stats.discarded >= 1, "stale job counted discarded");
    wpu_pred_digest_sw(mem + WATCH_BASE, BLK, &want);
    check(wpu_predict_digest(&svc, WATCH_BASE, BLK, 0, &d) == 0 &&
          digest_eq(&d, &want), "demand recomputes new bytes");
    mem[WATCH_BASE + 3] ^= 0x5A;

    /* --- write outside watched range does not invalidate --- */
    fresh_svc(&svc);
    wpu_predict_enqueue(&svc, WATCH_BASE, BLK, 0);
    wpu_predict_pump(&svc, 8);
    wpu_predict_observe(&svc, 0x0100, 1, 0); /* outside watch */
    check(svc.stats.invalidations == 0, "outside-watch write: no invalidation");
    check(wpu_predict_digest(&svc, WATCH_BASE, BLK, 0, &d) == 1, "still hits after outside write");

    /* --- bank switch invalidates (explicit API and $C073 write) --- */
    fresh_svc(&svc);
    wpu_predict_enqueue(&svc, WATCH_BASE, BLK, 0);
    wpu_predict_pump(&svc, 8);
    check(wpu_predict_bank_switch(&svc, 1) == 0, "bank switch ok");
    wpu_pred_digest_sw(mem + MEM_PER_BANK + WATCH_BASE, BLK, &want);
    check(wpu_predict_digest(&svc, WATCH_BASE, BLK, 1, &d) == 0 &&
          digest_eq(&d, &want), "bank1 demand misses, == sw(bank1)");
    fresh_svc(&svc);
    wpu_predict_enqueue(&svc, WATCH_BASE, BLK, 0);
    wpu_predict_pump(&svc, 8);
    check(wpu_predict_observe(&svc, WPU_PRED_C073_ADDR, 1, 1) == 0, "$C073 write observed");
    check(svc.stats.invalidations >= 1, "$C073 invalidates");
    check(wpu_predict_digest(&svc, WATCH_BASE, BLK, 0, &d) == 0, "no stale bank0 hit after $C073");
    check(wpu_predict_bank_switch(&svc, 4) == -1, "bank 4 rejected");

    /* --- MMIO reset invalidates speculative work --- */
    { wpu_mmio_t m;
      fresh_svc(&svc);
      wpu_predict_enqueue(&svc, WATCH_BASE, BLK, 0);
      wpu_predict_pump(&svc, 8);
      check(wpu_predict_digest(&svc, WATCH_BASE, BLK, 0, &d) == 1,
            "hit before mmio reset");
      memset(&m, 0, sizeof m);
      wpu_mmio_attach_predict(&m, &svc);
      wpu_mmio_reset(&m);
      check(m.predict == &svc, "predict ptr survives mmio reset");
      check(svc.stats.invalidations >= 1, "mmio reset invalidates");
      check(wpu_predict_digest(&svc, WATCH_BASE, BLK, 0, &d) == 0,
            "miss after mmio reset");
      /* NULL predict (existing suites' configuration) unaffected */
      memset(&m, 0, sizeof m);
      wpu_mmio_reset(&m);
      check(wpu_mmio_read(&m, WPU_MMIO_REG_ID) == WPU_ID_VALUE,
            "mmio reset ok with NULL predict");
    }

    /* --- mispredicted stride: pattern break, zero corruption --- */
    fresh_svc(&svc);
    wpu_predict_observe(&svc, WATCH_BASE, 0, 0);
    wpu_predict_observe(&svc, WATCH_BASE + BLK, 0, 0);
    wpu_predict_observe(&svc, WATCH_BASE + 2 * BLK, 0, 0); /* hint for blk3 */
    wpu_predict_observe(&svc, WATCH_BASE + 8 * BLK, 0, 0);  /* stride breaks */
    check(svc.stats.mispredicts >= 1, "stride break counted mispredict");
    wpu_predict_pump(&svc, 8);
    wpu_pred_digest_sw(mem + WATCH_BASE + 8 * BLK, BLK, &want);
    check(wpu_predict_digest(&svc, (uint16_t)(WATCH_BASE + 8 * BLK), BLK, 0, &d) >= 0 &&
          digest_eq(&d, &want), "mispredicted stream demand still correct");

    /* --- queue-full backpressure: hints dropped, never block/corrupt --- */
    fresh_svc(&svc);
    wpu_predict_watch(&svc, WATCH_BASE, 0x1000);
    for (k = 0; k < 20; ++k)
        wpu_predict_observe(&svc, (uint16_t)(WATCH_BASE + k * BLK), 0, 0);
    check(svc.stats.hints_dropped_full > 0, "queue full drops hints");
    check(wpu_predict_queued(&svc) == WPU_PRED_QUEUE_DEPTH, "queue capped at depth");
    wpu_pred_digest_sw(mem + WATCH_BASE, BLK, &want);
    check(wpu_predict_digest(&svc, WATCH_BASE, BLK, 0, &d) >= 0 &&
          digest_eq(&d, &want), "demand correct after backpressure");
    check(wpu_predict_pump(&svc, 8) == WPU_PRED_QUEUE_DEPTH, "drain queue after backpressure");

    /* --- bounds / malformed --- */
    fresh_svc(&svc);
    check(wpu_predict_digest(&svc, WATCH_BASE, 0, 0, &d) == -1, "len 0 rejected");
    check(wpu_predict_digest(&svc, (uint16_t)(MEM_PER_BANK - 8), 16, 0, &d) == -1, "overrun rejected");
    check(wpu_predict_digest(&svc, WATCH_BASE, BLK, 4, &d) == -1, "bank 4 rejected");
    check(wpu_predict_digest(&svc, WATCH_BASE, BLK, 0, NULL) == -1, "NULL out rejected");
    check(wpu_predict_enqueue(&svc, WATCH_BASE, 0, 0) == -1, "enqueue len0 rejected");
    check(wpu_predict_observe(&svc, WATCH_BASE, 0, 4) == -1, "observe bank4 rejected");
    check(wpu_predict_digest(NULL, WATCH_BASE, BLK, 0, &d) == -1, "NULL svc rejected");

    printf("wpu_predict_host_test: %d checks, %d fails\n", checks, fails);
    return fails != 0;
}
