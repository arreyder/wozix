/* A2-1659 (GitHub #13): proactive bus-snooped computation layer.
 *
 * A passive 65C02 bus-snoop trace consumer sits in front of the
 * A2-1657 predictor (wpu_predict). Raw trace events are per-access
 * (addr, rw, data, bank, cycle); the snoop classifier filters them
 * into predictor-relevant signals:
 *   - writes and $C073 bank switches are forwarded to the predictor
 *     (coherency snoop; bank value for $C073 comes from event data);
 *   - IRQ vector fetches ($FFFE/$FFFF, any access) are coherency
 *     boundaries: epoch bump, stride state reset, never forwarded
 *     as guest data reads;
 *   - MMIO window accesses ($C000..$C07F) are counted; bursts
 *     (>=4 within 64 cycles) classify as service bursts and break
 *     any established stream pattern;
 *   - sequential byte streams (stride 1 sustained >=32 reads)
 *     classify SEQ_BLOCK and enqueue the next aligned block;
 *   - constant-stride scans (stride >=2 sustained >=8 reads)
 *     classify STRIDED and enqueue the next scan element.
 * The predictor remains the queue/cache/coherency engine; this
 * layer only decides what is worth speculating on. Demand
 * correctness never depends on classification: misses recompute.
 *
 * Chained CRC32: wpu_snoop_stream_crc32 advances a zlib-convention
 * CRC over successive blocks, using cached per-block CRC32-local
 * digests (via wpu_predict) combined with wpu_snoop_crc32_combine
 * when available, and the software reference otherwise.
 */
#ifndef WPU_SNOOP_H
#define WPU_SNOOP_H

#include <stdint.h>
#include <stddef.h>
#include "wpu_predict.h"

#define WPU_SNOOP_MMIO_LO 0xC000u
#define WPU_SNOOP_MMIO_HI 0xC07Fu
#define WPU_SNOOP_IRQ_LO 0xFFFEu
#define WPU_SNOOP_IRQ_HI 0xFFFFu
#define WPU_SNOOP_SEQ_MIN 32u   /* sustained stride-1 reads to classify */
#define WPU_SNOOP_STRIDE_MIN 8u /* sustained strides to classify */
#define WPU_SNOOP_BURST_N 4u
#define WPU_SNOOP_BURST_WINDOW 64u /* cycles */
/* Adaptive combine policy (A2-1661): blocks shorter than this use the
 * reactive chained CRC (combine's fixed GF(2) operator cost exceeds
 * re-reading the block); blocks at/above it use affine combine over
 * the cached per-block digest. Configurable per instance. */
#ifndef WPU_SNOOP_COMBINE_MIN_BYTES
#define WPU_SNOOP_COMBINE_MIN_BYTES 512u
#endif

typedef struct {
    uint16_t addr;
    uint8_t  rw;   /* 0 = read, 1 = write */
    uint8_t  data; /* write data (for $C073: new bank in low bits) */
    uint8_t  bank;
    uint32_t cycle;
} wpu_snoop_event_t;

typedef enum {
    WPU_SNOOP_NONE = 0,
    WPU_SNOOP_SEQ_BLOCK = 1,
    WPU_SNOOP_STRIDED = 2,
    WPU_SNOOP_MMIO = 3,
    WPU_SNOOP_IRQ = 4,
    WPU_SNOOP_WRITE = 5,
    WPU_SNOOP_BANK = 6
} wpu_snoop_class_t;

typedef struct {
    uint32_t events;
    uint32_t reads;
    uint32_t writes;
    uint32_t irq_boundaries;
    uint32_t mmio_accesses;
    uint32_t bursts;             /* MMIO burst episodes detected */
    uint32_t seq_classified;     /* reads classified SEQ_BLOCK */
    uint32_t strided_classified; /* reads classified STRIDED */
    uint32_t chain_hits;         /* stream_crc32 served by cache hit */
    uint32_t chain_misses;       /* stream_crc32 recomputed */
    uint32_t policy_combine;     /* stream_crc32 ops using affine combine */
    uint32_t policy_reactive;    /* stream_crc32 ops using reactive chained CRC */
} wpu_snoop_stats_t;

typedef struct {
    wpu_predict_t *pred;
    uint16_t block_len;
    uint32_t combine_min_bytes; /* adaptive combine threshold (A2-1661) */
    /* stream pattern state (reset on bank change / IRQ / MMIO burst) */
    int32_t  last_stride;
    uint32_t stride_conf;     /* consecutive reads at last_stride */
    uint32_t last_read_addr;
    uint8_t  last_read_valid;
    uint8_t  last_read_bank;
    uint16_t last_enqueued;   /* dedupe: last block addr enqueued */
    uint8_t  last_enqueued_valid;
    /* MMIO burst window */
    uint32_t burst_start_cycle;
    uint32_t burst_count;
    uint8_t  burst_active;
    wpu_snoop_stats_t stats;
} wpu_snoop_t;

void wpu_snoop_init(wpu_snoop_t *s, wpu_predict_t *pred, uint16_t block_len);
void wpu_snoop_set_combine_min(wpu_snoop_t *s, uint32_t bytes);

/* Feed one trace event. Returns the classification (>=0) or -1 on
 * bad arguments (NULL pointers, bank >= WPU_PRED_MAX_BANKS), in
 * which case no state changes. */
int wpu_snoop_feed(wpu_snoop_t *s, const wpu_snoop_event_t *ev);

/* zlib crc32_combine: crc of concatenation from crc(a), crc(b), len(b). */
uint32_t wpu_snoop_crc32_combine(uint32_t crc1, uint32_t crc2, uint32_t len2);

/* Advance *crc_io (zlib convention) over one block, applying the
 * adaptive policy: len >= combine_min_bytes uses affine combine
 * over the predictor-cached per-block digest (hit or recompute-on-
 * miss); smaller blocks use the reactive chained software update
 * directly on the block bytes. Both paths are bit-identical.
 * Returns 0 ok, -1 malformed args. */
int wpu_snoop_stream_crc32(wpu_snoop_t *s, uint16_t addr, uint16_t len,
                           uint8_t bank, uint32_t *crc_io);

#endif
