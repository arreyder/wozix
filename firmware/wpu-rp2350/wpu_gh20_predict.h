/* A2-1879 (GitHub #20 Phase 5): GH20 chain-predictor port for the WPU
 * slot_submit path.
 *
 * Integrates the static-allocation `tools/wpu-predictor` core (pinned-LRU
 * eviction, top-K rollout, fixed-point confidence, identity/owner/
 * generation validation) behind a compile flag so the WPU firmware submit
 * path can learn service chains from passive bus traffic and anticipate
 * the next submission.  The port is host-tested against the A2-1876
 * `.a2tr` held-out captures and compared decision-for-decision with the
 * Python reference; it never performs file or heap I/O on target (the
 * caller supplies every event), and every state byte is caller-owned.
 *
 * Build with -DWPU_GH20_PREDICT=1 -Itools/wpu-predictor and link
 * tools/wpu-predictor/wpu_predictor.c (compiled with -DWP_FREESTANDING
 * for the target).  With the flag off this header/c file contribute
 * nothing (empty translation unit).
 *
 * Event protocol (mirrors the A2-1876 capture protocol):
 *   bus    -- a watched-window passive bus cycle
 *   submit -- a slot op submission descriptor: op (1 crc32, 2 sha256,
 *             3 copy), role-stable content address, concrete content hash,
 *             byte count
 *   demand -- the matching result readback, validated against the
 *             anticipation queue independent of predictor confidence
 */
#ifndef WPU_GH20_PREDICT_H
#define WPU_GH20_PREDICT_H

#if defined(WPU_GH20_PREDICT) && WPU_GH20_PREDICT

#include <stdint.h>

#include "wpu_predictor.h"

/*: op codes shared with the capture protocol */
#define WPU_GH20_OP_CRC32 1u
#define WPU_GH20_OP_SHA256 2u
#define WPU_GH20_OP_COPY 3u

typedef struct {
    wp_pool pool;          /* interned strings (caller-owned) */
    wp_state st;           /* predictor state (caller-owned) */
    double baseline;       /* summed event cycles (software baseline) */
    long demands;          /* demand events seen */
    long served;           /* demands answered from a ready anticipation */
} wpu_gh20_t;

/* capacity 16/32/64; eviction/ admission are the tool's enums */
void wpu_gh20_init(wpu_gh20_t *ctx, int capacity, wp_eviction eviction,
                   wp_admission admission);
/* priming pass: learn only (no speculation/charge), exactly like the
 * reference's prime; call set_prime(0) before the replay pass */
void wpu_gh20_set_prime(wpu_gh20_t *ctx, int priming);
void wpu_gh20_note_bus(wpu_gh20_t *ctx, uint16_t addr, uint8_t data,
                       int is_read, unsigned delta);
void wpu_gh20_note_submit(wpu_gh20_t *ctx, uint8_t op,
                          uint16_t content_addr, uint16_t hash,
                          uint16_t size, unsigned delta);
/* returns 1 when the demand was served from a ready, validated ticket */
int wpu_gh20_note_demand(wpu_gh20_t *ctx, uint8_t op,
                         uint16_t content_addr, uint16_t hash,
                         uint16_t size, unsigned delta);
void wpu_gh20_flush(wpu_gh20_t *ctx);
double wpu_gh20_guest(const wpu_gh20_t *ctx);

#endif /* WPU_GH20_PREDICT */
#endif /* WPU_GH20_PREDICT_H */
