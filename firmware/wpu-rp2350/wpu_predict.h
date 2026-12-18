/* A2-1657 (GitHub #21): passive 65C02 bus observer + RP2350 predictive
 * precompute worker model. The observer watches guest bus accesses,
 * detects sequential/strided read streams, and emits bounded
 * prefetch/precompute hints (next-block digest jobs) to a small
 * worker queue. Completed jobs land in a coherent result cache.
 *
 * Coherency invariants (stale results must NEVER be served):
 *  - Every entry/job is tagged with (bank, epoch). Lookup requires an
 *    exact bank+epoch+address+length match.
 *  - A write to the watched range, a bank switch ($C073 write or
 *    wpu_predict_bank_switch), or an MMIO reset
 *    (wpu_predict_invalidate_all) bumps the epoch and drops all
 *    queued/completed speculative work. Stale jobs are discarded at
 *    pump/demand time, never executed into the cache.
 *  - Writes outside the watched range do not invalidate.
 * Predictive jobs compute an independent per-block digest (CRC32
 * local, FNV-1a, mul32 of the first word); chained streaming CRC
 * keeps using the reactive MMIO feed engines (ops 3..6). Demand
 * misses always recompute from current memory, so a misprediction
 * costs overhead only, never correctness.
 *
 * Memory model (HOST): mem is banked flat storage, mem_len bytes per
 * bank, effective index = bank*mem_len + addr (addr is a 16-bit
 * bank-local offset). On target the same offsets index the bus
 * snapshot window. Zero-malloc; all state is static-size in the
 * caller-owned struct. Does not touch wpu_mmio ops 0..9 semantics:
 * wpu_mmio optionally holds a wpu_predict_t* (NULL = disabled) whose
 * sole hook is invalidation on wpu_mmio_reset.
 */
#ifndef WPU_PREDICT_H
#define WPU_PREDICT_H

#include <stdint.h>
#include <stddef.h>

#define WPU_PRED_QUEUE_DEPTH 8
#define WPU_PRED_CACHE_DEPTH 8
#define WPU_PRED_MAX_HINT_LEN 4096
#define WPU_PRED_C073_ADDR 0xC073u
#define WPU_PRED_MAX_BANKS 4

typedef struct {
    uint32_t crc32_local; /* IEEE reflected, init ^0xFFFFFFFF in/out */
    uint32_t fnv1a;
    uint32_t mul32;       /* le32(first 4 bytes, zero-padded) * 0x9E3779B1 */
} wpu_pred_digest_t;

typedef enum {
    WPU_PRED_INV_WRITE = 1,      /* write to watched range */
    WPU_PRED_INV_BANK = 2,       /* $C073 / explicit bank switch */
    WPU_PRED_INV_RESET = 3,      /* MMIO reset */
    WPU_PRED_INV_IRQ = 4         /* IRQ vector fetch boundary (A2-1659) */
} wpu_pred_inv_reason_t;

typedef struct {
    uint32_t hits;               /* demand served from valid cache */
    uint32_t misses;             /* demand not in cache (recomputed) */
    uint32_t invalidations;      /* invalidation events */
    uint32_t discarded;          /* speculative entries/jobs dropped */
    uint32_t hints_emitted;      /* jobs enqueued from observer hints */
    uint32_t hints_dropped_full; /* hints dropped: queue full (backpressure) */
    uint32_t mispredicts;        /* established stride pattern broke */
    uint32_t reactive_computes;  /* demand-miss recomputes */
} wpu_pred_stats_t;

typedef struct {
    uint16_t addr;
    uint16_t len;
    uint8_t  bank;
    uint32_t epoch;
    uint8_t  valid;
    wpu_pred_digest_t digest;
} wpu_pred_entry_t;

typedef struct {
    const uint8_t *mem;      /* banked flat storage */
    size_t mem_len;          /* bytes per bank */
    uint16_t watch_base;     /* watched bank-local range [base, base+len) */
    uint16_t watch_len;
    uint32_t epoch;
    uint8_t  bank;           /* current bank (last observed/switch) */
    uint8_t  observer_on;
    /* stride detector */
    int32_t  last_stride;
    uint32_t stable_count;
    uint16_t last_read_addr;
    uint8_t  last_read_valid;
    uint8_t  last_read_bank;
    /* worker queue (ring) + result cache */
    wpu_pred_entry_t queue[WPU_PRED_QUEUE_DEPTH];
    unsigned q_head, q_count;
    wpu_pred_entry_t cache[WPU_PRED_CACHE_DEPTH];
    unsigned cache_next;     /* round-robin replacement */
    wpu_pred_stats_t stats;
} wpu_predict_t;

void wpu_predict_init(wpu_predict_t *s, const uint8_t *mem, size_t mem_len);
void wpu_predict_watch(wpu_predict_t *s, uint16_t base, uint16_t len);
void wpu_predict_observer(wpu_predict_t *s, int on);

/* Passive bus observation. addr is the bank-local bus address;
 * is_write!=0 for writes. A write to WPU_PRED_C073_ADDR is a bank
 * switch to `bank`. Returns 0 ok, -1 bad args. */
int wpu_predict_observe(wpu_predict_t *s, uint16_t addr, int is_write, uint8_t bank);
int wpu_predict_bank_switch(wpu_predict_t *s, uint8_t new_bank);
void wpu_predict_invalidate_all(wpu_predict_t *s, wpu_pred_inv_reason_t reason);

/* Enqueue a precompute job (observer hints use this too). 0 queued,
 * -1 bad args (out of bounds / zero len), -2 queue full. */
int wpu_predict_enqueue(wpu_predict_t *s, uint16_t addr, uint16_t len, uint8_t bank);

/* Execute up to max_jobs queued jobs (worker pump). Returns jobs run;
 * stale-epoch jobs are discarded and counted, not executed. */
unsigned wpu_predict_pump(wpu_predict_t *s, unsigned max_jobs);
unsigned wpu_predict_queued(const wpu_predict_t *s);

/* Demand one block digest. 1 = cache hit (predictive), 0 = miss and
 * recomputed from current memory into *out, -1 = malformed args. */
int wpu_predict_digest(wpu_predict_t *s, uint16_t addr, uint16_t len,
                       uint8_t bank, wpu_pred_digest_t *out);

/* Software reference for the block digest (65C02 baseline semantic). */
void wpu_pred_digest_sw(const uint8_t *p, unsigned len, wpu_pred_digest_t *out);

#endif
