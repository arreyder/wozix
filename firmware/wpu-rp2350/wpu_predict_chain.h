/* A2-3867 (P2-WPU-PREDICT-SERVICE-CHAIN): validated predictive
 * service-chain coordinator for the GH20 predictor and the Slot-1
 * fast-plane service backend.
 *
 * HOST / MODEL only.  The frozen A2-1869 predictor core and its
 * A2-1879/A2-1888 firmware port remain unchanged; this layer sits on
 * top of them:
 *
 *   1. it feeds only masked observable events (submit descriptors,
 *      watched-window bus cycles, demand readbacks and explicit
 *      content-write generations) into `wpu_gh20_t`;
 *   2. when the predictor admits a pending anticipation ticket whose
 *      content buffer is registered, it precomputes the actual service
 *      result through the real Slot-1 fast-plane register model
 *      (`wpu_a2pico2_slot1_fast.[ch]`) and only on success starts the
 *      ticket (charging the GH20 worker-execution model time) and
 *      publishes the prepared bytes;
 *   3. at demand it independently validates identity, owner,
 *      generation and readiness against the live predictor ticket
 *      and the prepared result; a valid hit returns the precomputed
 *      bytes, anything else fails closed to a fresh backend run.
 *
 * The coordinator never trusts predictor confidence for correctness:
 * a stale, wrong-owner or wrong-identity ticket always falls back,
 * and every demand result is byte-identical to a reactive backend
 * run over the current buffer (proven by the host differential
 * oracle against zlib/hashlib).
 *
 * Supported services: CRC32 (`WPU_GH20_OP_CRC32`) and SHA-256
 * (`WPU_GH20_OP_SHA256`), streamed through the Slot-1 fast plane in
 * 512-byte chunks (INIT/UPDATE/FINAL, so sizes above the 4 KiB staged
 * cap work).  COPY is explicitly refused fail-closed in this phase.
 *
 * Build with -DWPU_GH20_PREDICT=1 and link
 *   firmware/wpu-rp2350/wpu_predict_chain.c
 *   firmware/wpu-rp2350/wpu_gh20_predict.c
 *   firmware/wpu-rp2350/src/wpu_a2pico2_slot1_fast.c
 *   tools/wpu-predictor/wpu_predictor.c
 * With WPU_GH20_PREDICT=0 this is an empty translation unit.
 */
#ifndef WPU_PREDICT_CHAIN_H
#define WPU_PREDICT_CHAIN_H

#if defined(WPU_GH20_PREDICT) && WPU_GH20_PREDICT

#include <stdint.h>

#include "wpu_gh20_predict.h"
#include "wpu_a2pico2_slot1_fast.h"

/* Static bounds: caller-owned context, no heap anywhere. */
#define WPC_MAX_CONTENTS 8
#define WPC_MAX_SPECS    WP_QUEUE_DEPTH
#define WPC_MAX_RESULT   WPU_S1F_MAX_OUTPUT
#define WPC_CHUNK        512u

/* Return codes. */
#define WPC_OK              0
#define WPC_ERR_ARG        -1
#define WPC_ERR_NO_CONTENT -2
#define WPC_ERR_SIZE       -3
#define WPC_ERR_UNSUPPORTED -4
#define WPC_ERR_BACKEND    -5
#define WPC_ERR_FULL       -6

/* Registered content buffer.  The caller owns the bytes and must
 * announce every mutation with wpc_note_content_write() so the
 * predictor generation and prepared results are invalidated. */
typedef struct {
    uint8_t used;
    uint16_t hash;       /* concrete content id (submit descriptor hash) */
    uint16_t len;
    int16_t pool_id;     /* interned "a2tr-op:HHHH" id in gh20.pool */
    int32_t generation;  /* mirror of gh20.st.gen[pool_id] */
    const uint8_t *data;
} wpc_content_t;

/* Prepared result for one pending predictor ticket. */
typedef struct {
    uint8_t used;
    uint8_t svc;         /* WP_SVC_CRC32 / WP_SVC_SHA256 */
    uint8_t owner;       /* GH20 logical owner validated at demand */
    uint8_t result_len;
    uint16_t hash;
    uint16_t size;
    int16_t content_pool;
    int16_t context;
    int32_t generation;
    double ready_at;
    uint8_t result[WPC_MAX_RESULT];
} wpc_spec_result_t;

typedef struct {
    unsigned long demands;
    unsigned long prepared;       /* speculative results computed */
    unsigned long served;         /* demands answered from prepared bytes */
    unsigned long recomputed;     /* demands executed reactively */
    unsigned long wasted_prep;    /* prepared results dropped without serve */
    unsigned long stale_rejects;  /* generation mismatch at demand */
    unsigned long owner_rejects;  /* owner mismatch at demand */
    unsigned long identity_misses;/* no matching pending ticket */
    unsigned long prep_missing;   /* pending ticket with no prepared result */
    unsigned long not_ready;      /* ticket not started/ready yet */
    unsigned long unsupported;    /* unsupported service (COPY) requests */
    unsigned long no_content;     /* missing content buffer / bad size */
    unsigned long early_starts;   /* pending tickets started on admission */
    unsigned long prep_runs;      /* backend runs for preparation */
    unsigned long reactive_runs;  /* backend runs for demand fallback */
    unsigned long prep_bytes;
    unsigned long reactive_bytes;
    unsigned long predictor_disagreements; /* served != GH20 accepted */
} wpc_stats_t;

typedef struct {
    wpu_gh20_t gh20;             /* unchanged GH20 predictor port */
    wpu_a2pico2_slot1_fast_t fast; /* real Slot-1 service backend model */
    wpc_content_t contents[WPC_MAX_CONTENTS];
    wpc_spec_result_t specs[WPC_MAX_SPECS];
    wpc_stats_t stats;
} wpu_predict_chain_t;

/* Initialize in the production firmware configuration (capacity 32,
 * pinned-LRU, refuse-on-full) with a fresh fast-plane model. */
void wpc_init(wpu_predict_chain_t *c);

/* Register the bytes for a concrete content hash.  Re-registering the
 * same hash replaces data/len while keeping the current generation. */
int wpc_bind_content(wpu_predict_chain_t *c, uint16_t hash,
                     const uint8_t *data, uint16_t len);

/* Toggle the GH20 priming mode (learn only, no speculation), exactly
 * like wpu_gh20_set_prime(). */
void wpc_set_prime(wpu_predict_chain_t *c, int priming);

/* Observed bus event (forwarded to GH20) plus pending-ticket sync. */
void wpc_note_bus(wpu_predict_chain_t *c, uint16_t addr, uint8_t data,
                  int is_read, unsigned delta);

/* Announce that the bytes bound to `hash` changed.  Bumps the GH20
 * content generation and invalidates any prepared result for it. */
int wpc_note_content_write(wpu_predict_chain_t *c, uint16_t hash);

/* Masked service submission event.  Feeds GH20 and prepares/starts
 * newly admitted tickets for registered buffers; sizes above INT16_MAX
 * are rejected with WPC_ERR_SIZE before reaching the predictor. */
int wpc_submit(wpu_predict_chain_t *c, uint8_t op, uint16_t role,
               uint16_t hash, uint16_t size, unsigned delta);

/* Demand: validates the prepared result independently at
 * `model_time + delta`; returns either the precomputed bytes
 * (`*served = 1`) or a fresh reactive backend result over the current
 * buffer (`*served = 0`).  `out` must have room for WPC_MAX_RESULT
 * bytes.  Returns WPC_OK on success, or a negative code; unsupported
 * services fail closed without touching the predictor state. */
int wpc_demand(wpu_predict_chain_t *c, uint8_t op, uint16_t role,
               uint16_t hash, uint16_t size, unsigned delta,
               uint8_t *out, uint16_t *out_len, uint8_t *served);

/* Drop pending tickets/prepared results (counts them wasted). */
void wpc_flush(wpu_predict_chain_t *c);

/* Zero the coordinator statistics without touching learned state. */
void wpc_reset_stats(wpu_predict_chain_t *c);

#endif /* WPU_GH20_PREDICT */
#endif /* WPU_PREDICT_CHAIN_H */
