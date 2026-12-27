/* A2-3867: validated predictive service-chain coordinator.
 * See wpu_predict_chain.h for the contract.  HOST / MODEL only: all
 * bytes are computed by the in-tree Slot-1 fast-plane register model;
 * no guest, RP2350 or bus timing is measured here. */
#if defined(WPU_GH20_PREDICT) && WPU_GH20_PREDICT

#include "wpu_predict_chain.h"

#include <string.h>

/* ------------------------------------------------------------------ */
/* Small helpers                                                       */
/* ------------------------------------------------------------------ */

static uint8_t wpc_svc_of_op(uint8_t op)
{
    switch (op) {
    case WPU_GH20_OP_CRC32:
        return WP_SVC_CRC32;
    case WPU_GH20_OP_SHA256:
        return WP_SVC_SHA256;
    case WPU_GH20_OP_COPY:
        return WP_SVC_COPY;
    default:
        return WP_SVC_NONE;
    }
}

static double wpc_exec_cycles(uint8_t svc, uint16_t size)
{
    /* Same worker-execution shape as the frozen A2-1869 cost model
     * (tools/wpu-predictor/wpu_predictor.c): CRC-32 2 cyc/B,
     * SHA-256 4 cyc/B.  The coordinator charges this time when it
     * starts an admitted ticket before the core's own start gate. */
    if (svc == WP_SVC_CRC32) {
        return 2.0 * (double)size;
    }
    if (svc == WP_SVC_SHA256) {
        return 4.0 * (double)size;
    }
    return 0.0;
}

static int16_t wpc_pool_id_for_hash(wpu_gh20_t *ctx, uint16_t hash)
{
    static const char hexd[] = "0123456789ABCDEF";
    char buf[24];
    size_t o = 0;
    const char *prefix = "a2tr-op:";
    while (*prefix != '\0') {
        buf[o++] = *prefix++;
    }
    buf[o++] = hexd[(hash >> 12) & 0xFu];
    buf[o++] = hexd[(hash >> 8) & 0xFu];
    buf[o++] = hexd[(hash >> 4) & 0xFu];
    buf[o++] = hexd[hash & 0xFu];
    buf[o] = '\0';
    return (int16_t)wp_intern(&ctx->pool, buf);
}

static wpc_content_t *wpc_find_content_hash(wpu_predict_chain_t *c,
                                            uint16_t hash)
{
    int i;
    for (i = 0; i < WPC_MAX_CONTENTS; i++) {
        if (c->contents[i].used && c->contents[i].hash == hash) {
            return &c->contents[i];
        }
    }
    return NULL;
}

static wpc_content_t *wpc_find_content_pool(wpu_predict_chain_t *c,
                                            int16_t pool_id)
{
    int i;
    if (pool_id < 0) {
        return NULL;
    }
    for (i = 0; i < WPC_MAX_CONTENTS; i++) {
        if (c->contents[i].used && c->contents[i].pool_id == pool_id) {
            return &c->contents[i];
        }
    }
    return NULL;
}

static int wpc_pending_has_key(const wpu_predict_chain_t *c,
                               const wpc_spec_result_t *sr)
{
    int i;
    for (i = 0; i < c->gh20.st.npending; i++) {
        const wp_spec *sp = &c->gh20.st.pending[i];
        if (sp->rejected) {
            continue;
        }
        if (sp->svc == sr->svc && sp->content == sr->content_pool &&
            sp->context == sr->context && sp->size > 0 &&
            (uint16_t)sp->size == sr->size) {
            return 1;
        }
    }
    return 0;
}

static int wpc_find_spec_key(const wpu_predict_chain_t *c, uint8_t svc,
                             int16_t content_pool, int16_t context,
                             uint16_t size)
{
    int i;
    for (i = 0; i < WPC_MAX_SPECS; i++) {
        const wpc_spec_result_t *sr = &c->specs[i];
        if (sr->used && sr->svc == svc && sr->content_pool == content_pool &&
            sr->context == context && sr->size == size) {
            return i;
        }
    }
    return -1;
}

static int wpc_find_spec_ticket(const wpu_predict_chain_t *c,
                                const wp_spec *sp, uint16_t hash)
{
    int i;
    for (i = 0; i < WPC_MAX_SPECS; i++) {
        const wpc_spec_result_t *sr = &c->specs[i];
        if (sr->used && sr->svc == sp->svc && sr->hash == hash &&
            sr->content_pool == sp->content && sr->context == sp->context &&
            sp->size > 0 && sr->size == (uint16_t)sp->size &&
            sr->generation == sp->generation && sr->owner == sp->owner) {
            return i;
        }
    }
    return -1;
}

static int wpc_free_spec_slot(wpu_predict_chain_t *c)
{
    int i;
    for (i = 0; i < WPC_MAX_SPECS; i++) {
        if (!c->specs[i].used) {
            return i;
        }
    }
    return -1;
}

static int wpc_find_pending(const wpu_predict_chain_t *c, uint8_t svc,
                            int16_t content_pool, uint16_t size)
{
    int i;
    for (i = 0; i < c->gh20.st.npending; i++) {
        const wp_spec *sp = &c->gh20.st.pending[i];
        if (!sp->rejected && sp->svc == svc &&
            sp->content == content_pool && sp->context == -1 &&
            sp->size > 0 && (uint16_t)sp->size == size) {
            return i;
        }
    }
    return -1;
}

/* ------------------------------------------------------------------ */
/* Real Slot-1 fast-plane service execution                            */
/* ------------------------------------------------------------------ */

static int wpc_fast_job(wpu_a2pico2_slot1_fast_t *f, uint8_t op,
                        const uint8_t *chunk, uint16_t len,
                        uint8_t *out, uint16_t *out_len)
{
    uint16_t i;
    uint16_t ol;
    unsigned guard = 0;
    uint8_t st;

    if (len > WPU_S1F_MAX_INPUT || out == NULL || out_len == NULL) {
        return -1;
    }
    for (i = 0; i < len; i++) {
        wpu_a2pico2_slot1_fast_write(f, WPU_S1F_REG_FIFO, chunk[i]);
    }
    wpu_a2pico2_slot1_fast_write(f, WPU_S1F_REG_OP, op);
    wpu_a2pico2_slot1_fast_write(f, WPU_S1F_REG_LENLO, (uint8_t)len);
    wpu_a2pico2_slot1_fast_write(f, WPU_S1F_REG_LENHI, (uint8_t)(len >> 8));
    wpu_a2pico2_slot1_fast_write(f, WPU_S1F_REG_CTRL, WPU_S1F_CTRL_START);
    st = wpu_a2pico2_slot1_fast_read(f, WPU_S1F_REG_STATUS);
    if ((st & WPU_S1F_STATUS_BUSY) == 0u ||
        (st & (WPU_S1F_STATUS_DONE | WPU_S1F_STATUS_ERR)) != 0u) {
        return -1;
    }
    while (guard++ < 100000u) {
        wpu_a2pico2_slot1_fast_poll(f);
        st = wpu_a2pico2_slot1_fast_read(f, WPU_S1F_REG_STATUS);
        if ((st & (WPU_S1F_STATUS_DONE | WPU_S1F_STATUS_ERR)) != 0u) {
            break;
        }
        (void)wpu_a2pico2_slot1_fast_worker_step(f, 64u);
        wpu_a2pico2_slot1_fast_poll(f);
        st = wpu_a2pico2_slot1_fast_read(f, WPU_S1F_REG_STATUS);
        if ((st & (WPU_S1F_STATUS_DONE | WPU_S1F_STATUS_ERR)) != 0u) {
            break;
        }
    }
    if (guard >= 100000u) {
        return -1;
    }
    st = wpu_a2pico2_slot1_fast_read(f, WPU_S1F_REG_STATUS);
    if ((st & WPU_S1F_STATUS_ERR) != 0u ||
        (st & WPU_S1F_STATUS_DONE) == 0u) {
        return -1;
    }
    ol = (uint16_t)(wpu_a2pico2_slot1_fast_read(f, 0xEu) |
                    ((uint16_t)wpu_a2pico2_slot1_fast_read(f, 0xFu) << 8));
    if (ol > WPU_S1F_MAX_OUTPUT) {
        return -1;
    }
    for (i = 0; i < ol; i++) {
        out[i] = wpu_a2pico2_slot1_fast_read(f, WPU_S1F_REG_FIFO);
    }
    *out_len = ol;
    return 0;
}

/* Run CRC32/SHA256 over `data[0..len)` through the Slot-1 streaming
 * opcodes in fixed 512-byte chunks.  INIT absorbs the first chunk (or
 * the only chunk followed by FINAL(0)), UPDATE absorbs middle chunks,
 * FINAL absorbs the last chunk and publishes the digest. */
static int wpc_stream_service(wpu_predict_chain_t *c, uint8_t svc,
                              const uint8_t *data, uint16_t len,
                              uint8_t *out, uint16_t *out_len)
{
    uint8_t init_op, upd_op, fin_op;
    uint16_t want;
    uint32_t off = 0;
    uint8_t scratch[WPC_MAX_RESULT];
    uint16_t sl = 0;
    int first = 1;

    if (svc == WP_SVC_CRC32) {
        init_op = WPU_S1F_OP_CRC32_INIT;
        upd_op = WPU_S1F_OP_CRC32_UPDATE;
        fin_op = WPU_S1F_OP_CRC32_FINAL;
        want = 4u;
    } else if (svc == WP_SVC_SHA256) {
        init_op = WPU_S1F_OP_SHA256_INIT;
        upd_op = WPU_S1F_OP_SHA256_UPDATE;
        fin_op = WPU_S1F_OP_SHA256_FINAL;
        want = 32u;
    } else {
        return WPC_ERR_UNSUPPORTED;
    }
    if (data == NULL || out == NULL || out_len == NULL) {
        return WPC_ERR_ARG;
    }
    wpu_a2pico2_slot1_fast_reset(&c->fast);
    *out_len = 0;
    if (len == 0u) {
        if (wpc_fast_job(&c->fast, init_op, data, 0u, scratch, &sl) != 0 ||
            sl != 0u) {
            return WPC_ERR_BACKEND;
        }
        if (wpc_fast_job(&c->fast, fin_op, data, 0u, out, out_len) != 0) {
            return WPC_ERR_BACKEND;
        }
        return *out_len == want ? WPC_OK : WPC_ERR_BACKEND;
    }
    while (off < (uint32_t)len) {
        uint32_t remain = (uint32_t)len - off;
        uint16_t chunk = (uint16_t)(remain > WPC_CHUNK ? WPC_CHUNK : remain);
        int last = (off + (uint32_t)chunk == (uint32_t)len);
        uint8_t op;
        uint16_t got = 0;
        uint8_t *dst = last ? out : scratch;
        uint16_t *dst_len = last ? out_len : &sl;

        if (first && last) {
            if (wpc_fast_job(&c->fast, init_op, data + off, chunk,
                             scratch, &sl) != 0 || sl != 0u) {
                return WPC_ERR_BACKEND;
            }
            if (wpc_fast_job(&c->fast, fin_op, data, 0u, out, out_len) != 0) {
                return WPC_ERR_BACKEND;
            }
            return *out_len == want ? WPC_OK : WPC_ERR_BACKEND;
        }
        if (first) {
            op = init_op;
        } else if (last) {
            op = fin_op;
        } else {
            op = upd_op;
        }
        if (wpc_fast_job(&c->fast, op, data + off, chunk,
                         dst, dst_len) != 0) {
            return WPC_ERR_BACKEND;
        }
        got = *dst_len;
        if (!last && got != 0u) {
            return WPC_ERR_BACKEND;
        }
        first = 0;
        off += chunk;
    }
    return *out_len == want ? WPC_OK : WPC_ERR_BACKEND;
}

/* ------------------------------------------------------------------ */
/* Pending-ticket sync: start on admission and prepare real bytes      */
/* ------------------------------------------------------------------ */

static void wpc_sync_pending(wpu_predict_chain_t *c)
{
    int i;

    if (c == NULL || c->gh20.st.priming) {
        return;
    }
    /* Drop prepared results whose predictor ticket disappeared (queue
     * refuse/replace or an external flush). */
    for (i = 0; i < WPC_MAX_SPECS; i++) {
        wpc_spec_result_t *sr = &c->specs[i];
        if (sr->used && !wpc_pending_has_key(c, sr)) {
            sr->used = 0;
            c->stats.wasted_prep++;
        }
    }
    for (i = 0; i < c->gh20.st.npending; i++) {
        wp_spec *sp = &c->gh20.st.pending[i];
        wpc_content_t *ct;
        uint8_t expected_owner;
        int old;
        int si;
        wpc_spec_result_t *sr;
        uint8_t result[WPC_MAX_RESULT];
        uint16_t rlen = 0;
        uint16_t want;
        int32_t live_gen;
        int rc;

        if (sp->rejected) {
            continue;
        }
        if (sp->svc != WP_SVC_CRC32 && sp->svc != WP_SVC_SHA256) {
            continue;
        }
        ct = wpc_find_content_pool(c, sp->content);
        if (ct == NULL || ct->pool_id < 0 || ct->pool_id >= WP_MAX_STR ||
            sp->size <= 0 || (uint16_t)sp->size > ct->len) {
            continue;
        }
        live_gen = (int32_t)c->gh20.st.gen[ct->pool_id];
        expected_owner = wp_owner_of(sp->svc);
        if (sp->owner != expected_owner) {
            continue; /* wrong-owner ticket never starts or publishes */
        }
        if (sp->generation != live_gen || ct->generation != live_gen) {
            continue; /* stale prediction never starts or publishes */
        }
        if (wpc_find_spec_ticket(c, sp, ct->hash) >= 0) {
            continue;
        }
        /* A stale prepared entry for the same identity key (e.g. after
         * a generation bump) is superseded only if the real backend
         * preparation below succeeds and is counted wasted then. */
        old = wpc_find_spec_key(c, sp->svc, sp->content, sp->context,
                                (uint16_t)sp->size);
        si = wpc_free_spec_slot(c);
        if (si < 0) {
            if (old < 0) {
                continue;
            }
            si = old;
        }
        want = sp->svc == WP_SVC_CRC32 ? 4u : 32u;
        rc = wpc_stream_service(c, sp->svc, ct->data,
                                (uint16_t)sp->size, result, &rlen);
        if (rc != WPC_OK || rlen != want || rlen > WPC_MAX_RESULT) {
            continue; /* failed prep never starts the ticket or wastes it */
        }
        /* Start/prepare publication happens only after the real service
         * result exists, so a failed backend run leaves sp unstarted. */
        if (!sp->has_start) {
            sp->has_start = 1;
            sp->start = c->gh20.st.t;
            sp->end = sp->start + wpc_exec_cycles(sp->svc,
                                                  (uint16_t)sp->size);
            c->stats.early_starts++;
        }
        if (old >= 0) {
            if (old != si) {
                c->specs[old].used = 0;
            }
            c->stats.wasted_prep++;
        }
        sr = &c->specs[si];
        memset(sr, 0, sizeof(*sr));
        sr->used = 1;
        sr->svc = sp->svc;
        sr->owner = sp->owner;
        sr->result_len = (uint8_t)rlen;
        sr->hash = ct->hash;
        sr->size = (uint16_t)sp->size;
        sr->content_pool = sp->content;
        sr->context = sp->context;
        sr->generation = sp->generation;
        sr->ready_at = sp->end;
        memcpy(sr->result, result, rlen);
        c->stats.prepared++;
        c->stats.prep_runs++;
        c->stats.prep_bytes += (unsigned long)sp->size;
    }
}

/* ------------------------------------------------------------------ */
/* Public API                                                          */
/* ------------------------------------------------------------------ */

void wpc_init(wpu_predict_chain_t *c)
{
    if (c == NULL) {
        return;
    }
    memset(c, 0, sizeof(*c));
    wpu_gh20_init(&c->gh20, 32, WP_EV_PINNED_LRU, WP_ADM_REFUSE);
    wpu_a2pico2_slot1_fast_reset(&c->fast);
}

int wpc_bind_content(wpu_predict_chain_t *c, uint16_t hash,
                     const uint8_t *data, uint16_t len)
{
    wpc_content_t *ct;
    int16_t pool_id;
    int i;
    int free_slot = -1;

    if (c == NULL || data == NULL || len == 0u) {
        return WPC_ERR_ARG;
    }
    pool_id = wpc_pool_id_for_hash(&c->gh20, hash);
    if (pool_id < 0) {
        return WPC_ERR_FULL;
    }
    ct = wpc_find_content_hash(c, hash);
    if (ct == NULL) {
        for (i = 0; i < WPC_MAX_CONTENTS; i++) {
            if (!c->contents[i].used) {
                free_slot = i;
                break;
            }
        }
        if (free_slot < 0) {
            return WPC_ERR_FULL;
        }
        ct = &c->contents[free_slot];
        memset(ct, 0, sizeof(*ct));
        ct->used = 1;
        ct->hash = hash;
        ct->pool_id = pool_id;
        ct->generation = (int32_t)c->gh20.st.gen[pool_id];
    } else if (ct->data != data || ct->len != len) {
        for (i = 0; i < WPC_MAX_SPECS; i++) {
            if (c->specs[i].used && c->specs[i].hash == hash) {
                c->specs[i].used = 0;
                c->stats.wasted_prep++;
            }
        }
    }
    ct->data = data;
    ct->len = len;
    wpc_sync_pending(c);
    return WPC_OK;
}

void wpc_set_prime(wpu_predict_chain_t *c, int priming)
{
    if (c == NULL) {
        return;
    }
    wpu_gh20_set_prime(&c->gh20, priming);
}

void wpc_note_bus(wpu_predict_chain_t *c, uint16_t addr, uint8_t data,
                  int is_read, unsigned delta)
{
    if (c == NULL) {
        return;
    }
    wpu_gh20_note_bus(&c->gh20, addr, data, is_read, delta);
    wpc_sync_pending(c);
}

int wpc_note_content_write(wpu_predict_chain_t *c, uint16_t hash)
{
    wpc_content_t *ct;
    int i;

    if (c == NULL) {
        return WPC_ERR_ARG;
    }
    ct = wpc_find_content_hash(c, hash);
    if (ct == NULL) {
        return WPC_ERR_NO_CONTENT;
    }
    wp_note_write(&c->gh20.st, ct->pool_id);
    ct->generation = (int32_t)c->gh20.st.gen[ct->pool_id];
    for (i = 0; i < WPC_MAX_SPECS; i++) {
        if (c->specs[i].used && c->specs[i].hash == hash) {
            c->specs[i].used = 0;
            c->stats.wasted_prep++;
        }
    }
    return WPC_OK;
}

int wpc_submit(wpu_predict_chain_t *c, uint8_t op, uint16_t role,
               uint16_t hash, uint16_t size, unsigned delta)
{
    if (c == NULL || op < WPU_GH20_OP_CRC32 || op > WPU_GH20_OP_COPY ||
        size == 0u) {
        return WPC_ERR_ARG;
    }
    if (size > 32767u) {
        return WPC_ERR_SIZE;
    }
    wpu_gh20_note_submit(&c->gh20, op, role, hash, size, delta);
    wpc_sync_pending(c);
    return WPC_OK;
}

int wpc_demand(wpu_predict_chain_t *c, uint8_t op, uint16_t role,
               uint16_t hash, uint16_t size, unsigned delta,
               uint8_t *out, uint16_t *out_len, uint8_t *served)
{
    uint8_t svc;
    wpc_content_t *ct;
    int pi = -1;
    int si = -1;
    int valid = 0;
    uint8_t result[WPC_MAX_RESULT];
    uint16_t rlen = 0;
    uint16_t want_len;
    uint8_t was_served = 0;
    int accepted;
    int rc;
    double demand_t;
    int32_t live_gen;

    if (served != NULL) {
        *served = 0;
    }
    if (out_len != NULL) {
        *out_len = 0;
    }
    if (c == NULL || out == NULL || out_len == NULL || op == 0u) {
        return WPC_ERR_ARG;
    }
    c->stats.demands++;
    svc = wpc_svc_of_op(op);
    if (svc == WP_SVC_NONE) {
        return WPC_ERR_ARG;
    }
    if (op == WPU_GH20_OP_COPY) {
        c->stats.unsupported++;
        return WPC_ERR_UNSUPPORTED;
    }
    if (size == 0u || size > 32767u) {
        c->stats.no_content++;
        return WPC_ERR_SIZE;
    }
    ct = wpc_find_content_hash(c, hash);
    if (ct == NULL) {
        c->stats.no_content++;
        return WPC_ERR_NO_CONTENT;
    }
    if (size > ct->len) {
        c->stats.no_content++;
        return WPC_ERR_SIZE;
    }
    if (ct->pool_id < 0 || ct->pool_id >= WP_MAX_STR) {
        c->stats.no_content++;
        return WPC_ERR_NO_CONTENT;
    }
    live_gen = (int32_t)c->gh20.st.gen[ct->pool_id];
    demand_t = c->gh20.st.t + (double)delta;
    want_len = svc == WP_SVC_CRC32 ? 4u : 32u;
    pi = wpc_find_pending(c, svc, ct->pool_id, size);
    si = wpc_find_spec_key(c, svc, ct->pool_id, -1, size);
    if (pi >= 0) {
        const wp_spec *sp = &c->gh20.st.pending[pi];
        if (sp->owner != wp_owner_of(svc)) {
            c->stats.owner_rejects++;
        } else if (sp->generation != live_gen ||
                   ct->generation != live_gen) {
            c->stats.stale_rejects++;
        } else if (sp->end > demand_t + 1e-9) {
            c->stats.not_ready++;
        } else if (si < 0) {
            c->stats.prep_missing++;
        } else {
            const wpc_spec_result_t *sr = &c->specs[si];
            if (sr->owner != sp->owner) {
                c->stats.owner_rejects++;
            } else if (sr->generation != live_gen) {
                c->stats.stale_rejects++;
            } else if (sr->hash != hash ||
                       sr->content_pool != sp->content ||
                       sr->context != sp->context ||
                       sr->size != (uint16_t)sp->size ||
                       sr->result_len != want_len) {
                c->stats.identity_misses++;
            } else if (sr->ready_at > demand_t + 1e-9) {
                c->stats.not_ready++;
            } else {
                valid = 1;
            }
        }
    } else {
        c->stats.identity_misses++;
    }
    if (valid) {
        wpc_spec_result_t *sr = &c->specs[si];
        rlen = sr->result_len;
        memcpy(result, sr->result, rlen);
        sr->used = 0;
        was_served = 1;
        c->stats.served++;
    } else {
        if (si >= 0) {
            c->specs[si].used = 0;
            c->stats.wasted_prep++;
        }
        rc = wpc_stream_service(c, svc, ct->data, size, result, &rlen);
        if (rc != WPC_OK) {
            return rc;
        }
        c->stats.recomputed++;
        c->stats.reactive_runs++;
        c->stats.reactive_bytes += (unsigned long)size;
    }
    if (was_served != 0) {
        /* Present the validated ticket to GH20 at the demand time this
         * coordinator used (model_time + delta), then restore the delta
         * so GH20's own readback charge is not double-counted. */
        c->gh20.st.t = demand_t;
        accepted = wpu_gh20_note_demand(&c->gh20, op, role, hash, size,
                                        delta);
        c->gh20.st.t -= (double)delta;
    } else {
        accepted = wpu_gh20_note_demand(&c->gh20, op, role, hash, size,
                                        delta);
    }
    if ((accepted != 0) != (was_served != 0)) {
        c->stats.predictor_disagreements++;
    }
    memcpy(out, result, rlen);
    *out_len = rlen;
    if (served != NULL) {
        *served = was_served;
    }
    wpc_sync_pending(c);
    return WPC_OK;
}

void wpc_flush(wpu_predict_chain_t *c)
{
    int i;
    if (c == NULL) {
        return;
    }
    for (i = 0; i < WPC_MAX_SPECS; i++) {
        if (c->specs[i].used) {
            c->specs[i].used = 0;
            c->stats.wasted_prep++;
        }
    }
    wpu_gh20_flush(&c->gh20);
}

void wpc_reset_stats(wpu_predict_chain_t *c)
{
    if (c == NULL) {
        return;
    }
    memset(&c->stats, 0, sizeof(c->stats));
}

#endif /* WPU_GH20_PREDICT */
