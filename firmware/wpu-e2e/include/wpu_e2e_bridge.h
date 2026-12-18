/*
 * wpu_e2e_bridge.h — A2FPGA passive observer -> RP2350 predictive worker
 * bridge (A2-1665, GitHub #21).
 *
 * Couples the A2FPGA bus-trace observer (firmware/wpu-fpga: a2f_event_t
 * records / a2f_capture ring) to the RP2350 predictive snoop worker
 * (firmware/wpu-rp2350: wpu_snoop + wpu_predict + wpu_mmio) and defines
 * the bounded observer-to-worker hint packet and coherence contract:
 *
 *   HINT PACKET   { generation, bank, addr, len, kind }
 *     - `generation` is the predictor epoch at emit time (a global
 *       coherence counter, bumped by every invalidation);
 *     - `bank` is the RamWorks bank the observer had selected at that
 *       instant ($C073 write observed or explicit bank switch);
 *     - the worker may enqueue/compute it speculatively, but a result is
 *       only ever SERVED when the current (generation, bank, addr, len)
 *       matches exactly -- otherwise the bridge recomputes from current
 *       memory (or the caller falls back to software). A stale serve is
 *       impossible by construction; `stats.stale_rejects` records hints
 *       refused by the generation/bank check.
 *
 *   COHERENCE     any write inside the watched range, any $C073 write /
 *     bank switch, any IRQ vector fetch ($FFFE/$FFFF), and any MMIO reset
 *     invalidate all queued/completed speculative work (epoch bump).
 *     The observer must be configured to watch the operand range plus
 *     $C073 and the IRQ vectors; dropped events degrade to misses, never
 *     to stale serves.
 *
 * WOZIX_NO_OFFLOAD=1 / WOZIX_OFFLOAD=0 (exact values) force the software
 * path: `wpu_e2e_offload_enabled()` is the single policy check.
 */
#ifndef WPU_E2E_BRIDGE_H
#define WPU_E2E_BRIDGE_H

#include <stddef.h>
#include <stdint.h>

#include "a2fpga_capture.h"
#include "a2fpga_trace.h"
#include "wpu_mmio.h"
#include "wpu_predict.h"
#include "wpu_snoop.h"

#ifdef __cplusplus
extern "C" {
#endif

#define WPU_E2E_BANK_SIZE      0x10000u
#define WPU_E2E_DEFAULT_BLOCK  512u /* WPU_SNOOP_COMBINE_MIN_BYTES */

/* Hint kinds mirror the snoop classifier's two speculation shapes. */
#define WPU_E2E_HINT_SEQ       1u
#define WPU_E2E_HINT_STRIDED   2u

typedef struct {
    uint32_t generation;
    uint8_t  bank;
    uint16_t addr;
    uint16_t len;
    uint8_t  kind;
    uint8_t  valid;
} wpu_e2e_hint_t;

typedef struct {
    uint32_t events;          /* observer records consumed */
    uint32_t hints_emitted;   /* SEQ/STRIDED hints accepted by the worker */
    uint32_t hints_refused;   /* queue full / out of range */
    uint32_t stale_rejects;   /* hints refused by generation/bank check */
    uint32_t invalidations;   /* epoch bumps observed */
    uint32_t worker_jobs;     /* speculative jobs executed */
    uint32_t demands;         /* demand calls */
    uint32_t serves_hit;      /* demands served from the precomputed cache */
    uint32_t serves_miss;     /* demands recomputed from current memory */
    uint32_t fallbacks;       /* callers that took the software path */
    uint32_t irq_boundaries;  /* vector fetches seen */
    uint32_t bank_switches;   /* $C073 writes seen */
    uint32_t writes_watched;  /* writes inside the watched range */
    uint32_t serve_mismatches; /* served digest != current-memory digest:
                                  MUST stay 0 (stale-serve detector) */
} wpu_e2e_stats_t;

typedef struct {
    wpu_predict_t pred;    /* RP2350 worker model (queue + coherent cache) */
    wpu_snoop_t   snoop;   /* bus-snoop classifier */
    wpu_mmio_t    mmio;    /* reactive MMIO window (mode b) */
    const uint8_t *mem;    /* banked storage: mem_len bytes per bank, the
                              caller owns banks*mem_len bytes */
    size_t        mem_len; /* PER-BANK stride (>= 64 KiB) */
    uint8_t       bank;    /* observer-tracked $C073 selection */
    uint32_t      cycle;   /* observer clock, advanced by record deltas */
    wpu_e2e_hint_t last_hint;
    wpu_e2e_stats_t stats;
    /* verification: last digest the bridge handed out + its source */
    wpu_pred_digest_t last_serve;
    uint8_t           last_serve_hit;
} wpu_e2e_bridge_t;

/* Initialize over caller-owned banked memory: `mem` points to
 * `banks * mem_len` bytes, `mem_len` is the per-bank stride (>= 64 KiB).
 * `watch_base`/`watch_len` is the speculative operand window
 * (bank-local). Returns 0 ok. */
int wpu_e2e_bridge_init(wpu_e2e_bridge_t *b, const uint8_t *mem, size_t mem_len,
                        uint16_t watch_base, uint16_t watch_len);
void wpu_e2e_bridge_set_block(wpu_e2e_bridge_t *b, uint16_t block_len);

/* Feed one A2FPGA observer record (a2f_event_t). Converts to a snoop
 * event, tracks the bank on $C073 writes and the observer clock from the
 * record deltas, and classifies. Returns the snoop classification
 * (>= 0) or -1 on bad arguments. */
int wpu_e2e_bridge_trace(wpu_e2e_bridge_t *b, const a2f_event_t *rec);

/* Drain a live A2FPGA capture ring (oldest first) into the bridge.
 * Returns the number of records consumed. */
unsigned wpu_e2e_bridge_drain(wpu_e2e_bridge_t *b, const a2f_capture_t *cap);

/* Run up to max_jobs speculative worker jobs (stale-epoch jobs are
 * discarded, never executed). Returns jobs run. */
unsigned wpu_e2e_bridge_worker(wpu_e2e_bridge_t *b, unsigned max_jobs);

/* Demand a block digest. Returns 1 when served from the precomputed
 * cache (verified coherent), 0 when recomputed from current memory,
 * -1 on bad arguments. *served_from_cache mirrors the return when
 * non-NULL. */
int wpu_e2e_bridge_demand(wpu_e2e_bridge_t *b, uint16_t addr, uint16_t len,
                          uint8_t bank, wpu_pred_digest_t *out,
                          uint8_t *served_from_cache);

/* Chained CRC32 (zlib convention, *crc_io is the running digest) over
 * [addr, addr+len) with the snoop's adaptive policy: blocks >=
 * combine_min_bytes use the precomputed per-block digests + affine
 * combine; smaller blocks use the reactive chained software update.
 * Both paths are bit-identical. */
int wpu_e2e_bridge_crc32(wpu_e2e_bridge_t *b, uint16_t addr, uint16_t len,
                         uint8_t bank, uint32_t *crc_io);

/* Explicit invalidation (also triggered by observed writes/bank/IRQ). */
void wpu_e2e_bridge_invalidate(wpu_e2e_bridge_t *b, wpu_pred_inv_reason_t why);

/* Current coherence generation (predictor epoch). */
uint32_t wpu_e2e_generation(const wpu_e2e_bridge_t *b);

/* WOZIX_NO_OFFLOAD=1 / WOZIX_OFFLOAD=0 exact-value rule. Returns 1 when
 * offload is allowed (both NULL/other values included). */
int wpu_e2e_offload_enabled(const char *no_offload, const char *offload);

#ifdef __cplusplus
}
#endif

#endif /* WPU_E2E_BRIDGE_H */
