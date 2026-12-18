/* A2-1659 HOST test: bus-snoop trace consumer + service classifier
 * feeding wpu_predict. Realistic sequential/strided/MMIO traces,
 * chained CRC32 combine equivalence, and adversarial traces
 * (write-after-read, IRQ/bank interleavings, random noise) proving
 * zero stale serves and bounded speculative waste. */
#include <stdio.h>
#include <string.h>
#include "wpu_snoop.h"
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
static uint32_t rng_state;
static uint8_t rnd8(void)
{
    uint32_t x = rng_state;
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    rng_state = x;
    return (uint8_t)(x >> 24);
}
static uint16_t rnd16(void) { return (uint16_t)((rnd8() << 8) | rnd8()); }

static void fill_mem(void)
{
    unsigned i;
    for (i = 0; i < sizeof mem; ++i) {
        unsigned bank = i / MEM_PER_BANK, off = i % MEM_PER_BANK;
        mem[i] = (uint8_t)(off * (bank ? 17 : 31) + (bank ? 99 : 7) + (off >> 4));
    }
}

static int ev_feed(wpu_snoop_t *sn, uint16_t addr, int rw, uint8_t data, uint8_t bank, uint32_t cycle)
{
    wpu_snoop_event_t ev;
    ev.addr = addr; ev.rw = rw ? 1 : 0; ev.data = data; ev.bank = bank; ev.cycle = cycle;
    return wpu_snoop_feed(sn, &ev);
}

static void fresh(wpu_snoop_t *sn, wpu_predict_t *pred)
{
    wpu_predict_init(pred, mem, MEM_PER_BANK);
    wpu_predict_watch(pred, WATCH_BASE, NBLOCK * BLK);
    wpu_snoop_init(sn, pred, BLK);
}

static int digest_eq(const wpu_pred_digest_t *a, const wpu_pred_digest_t *b)
{
    return a->crc32_local == b->crc32_local && a->fnv1a == b->fnv1a && a->mul32 == b->mul32;
}

/* demand block k (bank 0) and compare to software on current mem */
static int demand_ok(wpu_predict_t *pred, unsigned k, int expect_hit)
{
    wpu_pred_digest_t d, want;
    int r = wpu_predict_digest(pred, (uint16_t)(WATCH_BASE + k * BLK), BLK, 0, &d);
    wpu_pred_digest_sw(mem + WATCH_BASE + k * BLK, BLK, &want);
    if (!digest_eq(&d, &want)) return 0;
    if (expect_hit >= 0 && r != expect_hit) return 0;
    return 1;
}

/* Feed a byte-granular sequential read trace for blocks [from,to),
 * pumping after each block (worker runs while guest reads next). */
static void trace_seq(wpu_snoop_t *sn, wpu_predict_t *pred, unsigned from, unsigned to, uint32_t *cyc)
{
    unsigned k, i;
    for (k = from; k < to; ++k) {
        for (i = 0; i < BLK; ++i)
            ev_feed(sn, (uint16_t)(WATCH_BASE + k * BLK + i), 0, 0, 0, (*cyc) += 4);
        wpu_predict_pump(pred, WPU_PRED_QUEUE_DEPTH);
    }
}

int main(void)
{
    wpu_snoop_t sn;
    wpu_predict_t pred;
    wpu_pred_digest_t d, want;
    unsigned k;
    uint32_t cyc;

    fill_mem();
    rng_state = 0x1659;

    /* --- CRC32 combine equivalence (chained predictor primitive) --- */
    {
        static const char *a1 = "The quick brown fox ";
        static const char *a2 = "jumps over the lazy dog";
        uint32_t crc_a = wpu_sw_crc32_update(0xFFFFFFFFu, (const uint8_t *)a1, (unsigned)strlen(a1)) ^ 0xFFFFFFFFu;
        uint32_t crc_b = wpu_sw_crc32_update(0xFFFFFFFFu, (const uint8_t *)a2, (unsigned)strlen(a2)) ^ 0xFFFFFFFFu;
        uint32_t joined = wpu_snoop_crc32_combine(crc_a, crc_b, (uint32_t)strlen(a2));
        uint32_t whole = wpu_sw_crc32_update(0xFFFFFFFFu, (const uint8_t *)"The quick brown fox jumps over the lazy dog", 43) ^ 0xFFFFFFFFu;
        uint32_t chained = wpu_sw_crc32_update(crc_a ^ 0xFFFFFFFFu, (const uint8_t *)a2, (unsigned)strlen(a2)) ^ 0xFFFFFFFFu;
        check(joined == whole, "crc combine == whole-string crc");
        check(joined == chained, "crc combine == chained update");
        check(wpu_snoop_crc32_combine(crc_a, 0, 0) == crc_a, "combine len0 identity-ish");
    }

    /* --- realistic sequential trace: stream CRC + block demands --- */
    fresh(&sn, &pred);
    cyc = 1000;
    { uint32_t crc = 0, crc_sw = 0;
      /* software chained baseline */
      crc_sw = wpu_sw_crc32_update(0xFFFFFFFFu, mem + WATCH_BASE, NBLOCK * BLK) ^ 0xFFFFFFFFu;
      for (k = 0; k < NBLOCK; ++k) {
          unsigned i;
          for (i = 0; i < BLK; ++i)
              ev_feed(&sn, (uint16_t)(WATCH_BASE + k * BLK + i), 0, 0, 0, (cyc += 4));
          wpu_predict_pump(&pred, WPU_PRED_QUEUE_DEPTH);
          check(wpu_snoop_stream_crc32(&sn, (uint16_t)(WATCH_BASE + k * BLK), BLK, 0, &crc) == 0,
                "stream crc op ok");
      }
      check(crc == crc_sw, "chained crc via snoop == software");
    }
    check(sn.stats.policy_reactive == NBLOCK && sn.stats.policy_combine == 0,
          "adaptive policy: 256B blocks below 512B threshold use reactive path");
    check(sn.stats.seq_classified > 0, "SEQ_BLOCK classified");
    check(pred.stats.hits == 0 && pred.stats.misses == 0,
          "sequential trace: stream_crc32 below threshold bypasses predictor");
    check(sn.stats.chain_hits == 0, "sequential trace: no combine-path chain hits at 256B");
    printf("snoop_seq: hits=%u misses=%u chain_hits=%u chain_misses=%u seq=%u strided=%u bursts=%u irq=%u\n",
           pred.stats.hits, pred.stats.misses, sn.stats.chain_hits, sn.stats.chain_misses,
           sn.stats.seq_classified, sn.stats.strided_classified, sn.stats.bursts, sn.stats.irq_boundaries);
    for (k = 0; k < NBLOCK; ++k)
        check(demand_ok(&pred, k, k == 0 ? 0 : 1), "seq trace demand == sw (blk0 miss, rest hit)");

    /* --- strided table scan trace --- */
    fresh(&sn, &pred);
    cyc = 5000;
    { unsigned i;
      for (i = 0; i < 40; ++i) {
          ev_feed(&sn, (uint16_t)(WATCH_BASE + i * 16), 0, 0, 0, (cyc += 6));
          if (i % 8 == 7) wpu_predict_pump(&pred, WPU_PRED_QUEUE_DEPTH);
      } }
    check(sn.stats.strided_classified > 0, "STRIDED classified");
    wpu_pred_digest_sw(mem + WATCH_BASE + 40 * 16, 16, &want);
    check(wpu_predict_digest(&pred, (uint16_t)(WATCH_BASE + 40 * 16), 16, 0, &d) >= 0 &&
          digest_eq(&d, &want), "strided next-element demand == sw");

    /* --- write-after-read hazard: no stale serve --- */
    fresh(&sn, &pred);
    cyc = 9000;
    trace_seq(&sn, &pred, 0, 3, &cyc);
    check(demand_ok(&pred, 2, 1), "hazard setup: block2 hit");
    mem[WATCH_BASE + 2 * BLK + 42] ^= 0xA5;
    ev_feed(&sn, (uint16_t)(WATCH_BASE + 2 * BLK + 42), 1, mem[WATCH_BASE + 2 * BLK + 42], 0, (cyc += 4));
    check(demand_ok(&pred, 2, 0), "write-after-read: miss, new digest");
    mem[WATCH_BASE + 2 * BLK + 42] ^= 0xA5; /* restore bytes; demand recomputes anyway */
    ev_feed(&sn, (uint16_t)(WATCH_BASE + 2 * BLK + 42), 1, mem[WATCH_BASE + 2 * BLK + 42], 0, (cyc += 4));

    /* --- IRQ vector fetch boundary --- */
    fresh(&sn, &pred);
    cyc = 12000;
    trace_seq(&sn, &pred, 0, 3, &cyc);
    check(demand_ok(&pred, 2, 1), "irq setup: hit");
    check(ev_feed(&sn, 0xFFFE, 0, 0, 0, (cyc += 4)) == WPU_SNOOP_IRQ, "IRQ fetch classified");
    check(ev_feed(&sn, 0xFFFF, 0, 0, 0, (cyc += 4)) == WPU_SNOOP_IRQ, "IRQ fetch hi classified");
    check(sn.stats.irq_boundaries == 2, "irq boundaries counted");
    check(demand_ok(&pred, 2, 0), "post-IRQ demand misses (epoch bumped)");
    check(pred.stats.invalidations >= 1, "IRQ invalidated predictor");

    /* --- bank switch interleave via $C073 event --- */
    fresh(&sn, &pred);
    cyc = 15000;
    trace_seq(&sn, &pred, 0, 3, &cyc);
    check(demand_ok(&pred, 2, 1), "bank setup: hit bank0");
    check(ev_feed(&sn, WPU_PRED_C073_ADDR, 1, 1, 0, (cyc += 4)) == WPU_SNOOP_BANK, "$C073 classified BANK");
    { int r = wpu_predict_digest(&pred, (uint16_t)(WATCH_BASE + 2 * BLK), BLK, 1, &d);
      wpu_pred_digest_sw(mem + MEM_PER_BANK + WATCH_BASE + 2 * BLK, BLK, &want);
      check(r == 0 && digest_eq(&d, &want), "bank1 demand == sw(bank1), no stale bank0"); }
    check(wpu_predict_digest(&pred, (uint16_t)(WATCH_BASE + 2 * BLK), BLK, 0, &d) == 0,
          "bank0 entry unservable after switch");

    /* --- MMIO burst --- */
    fresh(&sn, &pred);
    cyc = 20000;
    { unsigned i;
      for (i = 0; i < 8; ++i)
          check(ev_feed(&sn, (uint16_t)(0xC010 + (i % 16)), 0, 0, 0, (cyc += 4)) == WPU_SNOOP_MMIO,
                "mmio classified");
    }
    check(sn.stats.bursts >= 1, "MMIO burst detected");
    check(sn.stats.mmio_accesses == 8, "mmio accesses counted");
    check(demand_ok(&pred, 0, 0), "demand correct/miss after burst");

    /* --- adversarial random noise: zero stale serves, bounded waste --- */
    fresh(&sn, &pred);
    cyc = 30000;
    { unsigned i, stale = 0, maxq = 0;
      rng_state = 0xADBE;
      for (i = 0; i < 3000; ++i) {
          uint16_t addr = rnd16();
          uint8_t bank = (uint8_t)(rnd8() & 1);
          int rw = (rnd8() % 3 == 0);
          uint8_t data = rnd8();
          cyc += (1 + (rnd8() % 7));
          ev_feed(&sn, addr, rw, data, bank, cyc);
          if (rw && bank == 0 && addr < MEM_PER_BANK && addr >= WATCH_BASE && addr < WATCH_BASE + NBLOCK * BLK) {
              /* apply the write to the memory model, then demand the
               * touched block: must equal software on current bytes */
              unsigned bk = (addr - WATCH_BASE) / BLK;
              mem[addr] = data;
              ev_feed(&sn, addr, 1, data, bank, (cyc += 4)); /* snoop already saw write; re-feed is a second write event, still invalidating */
              if (!demand_ok(&pred, bk, -1)) stale++;
          }
          if (wpu_predict_queued(&pred) > maxq) maxq = wpu_predict_queued(&pred);
          if (i % 97 == 0) wpu_predict_pump(&pred, 4);
      }
      wpu_predict_pump(&pred, WPU_PRED_QUEUE_DEPTH);
      check(stale == 0, "noise: zero stale/wrong serves after watched writes");
      check(maxq <= WPU_PRED_QUEUE_DEPTH, "noise: queue depth bounded");
      for (k = 0; k < NBLOCK; ++k)
          check(demand_ok(&pred, k, -1), "noise: final demands == sw");
      printf("snoop_noise: events=%u hits=%u misses=%u discarded=%u dropped_full=%u invalidations=%u bursts=%u irq=%u maxq=%u\n",
             sn.stats.events, pred.stats.hits, pred.stats.misses, pred.stats.discarded,
             pred.stats.hints_dropped_full, pred.stats.invalidations, sn.stats.bursts,
             sn.stats.irq_boundaries, maxq);
      check(pred.stats.discarded + pred.stats.hints_dropped_full <= sn.stats.events,
            "noise: speculative waste bounded by event count");
    }

    /* --- bounds --- */
    fresh(&sn, &pred);
    { wpu_snoop_event_t ev; ev.addr = WATCH_BASE; ev.rw = 0; ev.data = 0; ev.bank = 4; ev.cycle = 1;
      check(wpu_snoop_feed(&sn, &ev) == -1, "bank>=4 rejected");
      check(wpu_snoop_feed(NULL, &ev) == -1, "NULL snoop rejected");
      check(wpu_snoop_feed(&sn, NULL) == -1, "NULL event rejected");
      check(sn.stats.events == 0, "rejected feeds change no state");
    }
    /* adaptive policy: large blocks use combine; threshold configurable */
    { uint32_t crc_big = 0, crc_sw_big;
      uint16_t bigaddr[4];
      unsigned bi;
      crc_sw_big = wpu_sw_crc32_update(0xFFFFFFFFu, mem + WATCH_BASE, 2048) ^ 0xFFFFFFFFu;
      for (bi = 0; bi < 4; ++bi) bigaddr[bi] = (uint16_t)(WATCH_BASE + bi * 512);
      /* mem after noise phase is the current bytes; sw computed above
       * on the same bytes, so equality must hold via combine */
      for (bi = 0; bi < 4; ++bi)
          check(wpu_snoop_stream_crc32(&sn, bigaddr[bi], 512, 0, &crc_big) == 0, "large block stream ok");
      check(crc_big == crc_sw_big, "combine path (512B blocks) == sw chained");
      check(sn.stats.policy_combine == 4, "adaptive policy: >=512B blocks use combine");
      /* lower the threshold: 256B blocks now take combine, same result */
      wpu_snoop_set_combine_min(&sn, 128);
      { uint32_t c2 = 0;
        unsigned kk;
        for (kk = 0; kk < NBLOCK; ++kk)
            wpu_snoop_stream_crc32(&sn, (uint16_t)(WATCH_BASE + kk * BLK), BLK, 0, &c2);
        check(c2 == crc_sw_big, "threshold=128: 256B combine == sw chained");
        check(sn.stats.policy_combine == 4 + NBLOCK, "policy counters track path switch");
      }
      wpu_snoop_set_combine_min(&sn, WPU_SNOOP_COMBINE_MIN_BYTES);
    }
    { uint32_t crc = 0;
      check(wpu_snoop_stream_crc32(&sn, WATCH_BASE, 0, 0, &crc) == -1, "stream crc len0 rejected");
      check(wpu_snoop_stream_crc32(&sn, WATCH_BASE, BLK, 4, &crc) == -1, "stream crc bank4 rejected");
      check(wpu_snoop_stream_crc32(&sn, WATCH_BASE, BLK, 0, NULL) == -1, "stream crc NULL rejected");
    }

    printf("wpu_snoop_host_test: %d checks, %d fails\n", checks, fails);
    return fails != 0;
}
