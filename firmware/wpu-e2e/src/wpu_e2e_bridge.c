/*
 * wpu_e2e_bridge.c — A2FPGA observer -> RP2350 predictive worker bridge.
 * See include/wpu_e2e_bridge.h for the hint/coherence contract.
 */
#include "wpu_e2e_bridge.h"

#include <string.h>

static int streq(const char *a, const char *b)
{
    if (a == NULL || b == NULL) {
        return 0;
    }
    while (*a != '\0' && *a == *b) {
        a++;
        b++;
    }
    return (*a == *b) ? 1 : 0;
}

int wpu_e2e_offload_enabled(const char *no_offload, const char *offload)
{
    if (streq(no_offload, "1") || streq(offload, "0")) {
        return 0;
    }
    return 1;
}

int wpu_e2e_bridge_init(wpu_e2e_bridge_t *b, const uint8_t *mem, size_t mem_len,
                        uint16_t watch_base, uint16_t watch_len)
{
    if (b == NULL || mem == NULL || mem_len < WPU_E2E_BANK_SIZE) {
        return -1;
    }
    memset(b, 0, sizeof(*b));
    b->mem = mem;
    b->mem_len = mem_len;
    wpu_predict_init(&b->pred, mem, mem_len);
    wpu_predict_watch(&b->pred, watch_base, watch_len);
    wpu_predict_observer(&b->pred, 1);
    wpu_snoop_init(&b->snoop, &b->pred, WPU_E2E_DEFAULT_BLOCK);
    wpu_mmio_reset(&b->mmio);
    wpu_mmio_attach_predict(&b->mmio, &b->pred);
    b->bank = b->pred.bank;
    return 0;
}

void wpu_e2e_bridge_set_block(wpu_e2e_bridge_t *b, uint16_t block_len)
{
    if (b != NULL) {
        b->snoop.block_len = block_len ? block_len : WPU_E2E_DEFAULT_BLOCK;
    }
}

uint32_t wpu_e2e_generation(const wpu_e2e_bridge_t *b)
{
    return (b != NULL) ? b->pred.epoch : 0u;
}

void wpu_e2e_bridge_invalidate(wpu_e2e_bridge_t *b, wpu_pred_inv_reason_t why)
{
    if (b == NULL) {
        return;
    }
    wpu_predict_invalidate_all(&b->pred, why);
    b->stats.invalidations++;
    b->last_hint.valid = 0u;
}

/* One classified hint accepted into the worker queue. */
static void note_hint(wpu_e2e_bridge_t *b, uint16_t addr, uint16_t len,
                      uint8_t kind)
{
    wpu_e2e_hint_t h;
    h.generation = b->pred.epoch;
    h.bank = b->bank;
    h.addr = addr;
    h.len = len;
    h.kind = kind;
    h.valid = 1u;
    b->last_hint = h;
    b->stats.hints_emitted++;
}

int wpu_e2e_bridge_trace(wpu_e2e_bridge_t *b, const a2f_event_t *rec)
{
    wpu_snoop_event_t ev;
    uint8_t rw;
    int cls;

    if (b == NULL || rec == NULL) {
        return -1;
    }
    if (rec->flags & A2F_FLAG_MARKER) {
        return WPU_SNOOP_NONE; /* capture markers are not bus cycles */
    }
    b->cycle += rec->delta_cycles;
    b->stats.events++;

    rw = (uint8_t)((rec->flags & A2F_FLAG_WRITE) ? 1u : 0u);
    memset(&ev, 0, sizeof(ev));
    ev.addr = rec->address;
    ev.rw = rw;
    ev.data = rec->data;
    ev.cycle = b->cycle;

    /* IRQ coherence boundary: the vector fetch (or the IRQ flag) resets
     * the speculation epoch. */
    if ((rec->flags & A2F_FLAG_IRQ) ||
        (rec->address >= WPU_SNOOP_IRQ_LO)) {
        ev.addr = WPU_SNOOP_IRQ_LO;
        ev.rw = 0u;
        ev.bank = b->bank;
        b->stats.irq_boundaries++;
        cls = wpu_snoop_feed(&b->snoop, &ev);
        if (cls == WPU_SNOOP_IRQ) {
            b->stats.invalidations++;
            b->last_hint.valid = 0u;
        }
        return cls;
    }

    if (ev.addr == WPU_PRED_C073_ADDR && rw) {
        b->bank = (uint8_t)(ev.data & (WPU_PRED_MAX_BANKS - 1u));
        b->stats.bank_switches++;
    }
    ev.bank = b->bank;

    /* Writes inside the watched range invalidate through the predictor;
     * the bridge only counts them for telemetry. */
    if (rw && ev.addr >= b->pred.watch_base &&
        ev.addr < (uint16_t)(b->pred.watch_base + b->pred.watch_len)) {
        b->stats.writes_watched++;
    }
    cls = wpu_snoop_feed(&b->snoop, &ev);
    if (cls == WPU_SNOOP_SEQ_BLOCK) {
        note_hint(b, ev.addr, b->snoop.block_len, WPU_E2E_HINT_SEQ);
    } else if (cls == WPU_SNOOP_STRIDED) {
        uint16_t step = (b->snoop.last_stride > 0)
                            ? (uint16_t)b->snoop.last_stride
                            : (uint16_t)1u;
        note_hint(b, ev.addr, step, WPU_E2E_HINT_STRIDED);
    } else if (cls == WPU_SNOOP_WRITE || cls == WPU_SNOOP_BANK ||
               cls == WPU_SNOOP_IRQ) {
        b->stats.invalidations++; /* epoch bump already applied by snoop */
        b->last_hint.valid = 0u;
    }
    if (b->pred.stats.hints_dropped_full > 0u) {
        b->stats.hints_refused = b->pred.stats.hints_dropped_full;
    }
    return cls;
}

unsigned wpu_e2e_bridge_drain(wpu_e2e_bridge_t *b, const a2f_capture_t *cap)
{
    size_t n;
    size_t i;
    unsigned used = 0u;

    if (b == NULL || cap == NULL) {
        return 0u;
    }
    n = a2f_capture_count(cap);
    for (i = 0u; i < n; i++) {
        a2f_event_t ev;
        if (a2f_capture_get(cap, i, &ev) == 0) {
            if (wpu_e2e_bridge_trace(b, &ev) >= 0) {
                used++;
            }
        }
    }
    return used;
}

unsigned wpu_e2e_bridge_worker(wpu_e2e_bridge_t *b, unsigned max_jobs)
{
    unsigned ran;
    if (b == NULL) {
        return 0u;
    }
    ran = wpu_predict_pump(&b->pred, max_jobs);
    b->stats.worker_jobs += ran;
    return ran;
}

/* Recompute a digest from current memory (the coherence oracle). */
static void bridge_sw_digest(const wpu_e2e_bridge_t *b, uint16_t addr,
                             uint16_t len, uint8_t bank,
                             wpu_pred_digest_t *out)
{
    const uint8_t *p = b->mem + (size_t)bank * b->mem_len + addr;
    wpu_pred_digest_sw(p, len, out);
}

int wpu_e2e_bridge_demand(wpu_e2e_bridge_t *b, uint16_t addr, uint16_t len,
                          uint8_t bank, wpu_pred_digest_t *out,
                          uint8_t *served_from_cache)
{
    wpu_pred_digest_t current;
    int r;

    if (b == NULL || out == NULL || len == 0u || bank >= WPU_PRED_MAX_BANKS) {
        return -1;
    }
    b->stats.demands++;
    r = wpu_predict_digest(&b->pred, addr, len, bank, out);
    if (r < 0) {
        return -1;
    }
    /* Stale-serve detector: whatever we hand out must equal a digest of
     * the current memory (0 mismatches is the coherence proof). */
    bridge_sw_digest(b, addr, len, bank, &current);
    if (out->crc32_local != current.crc32_local ||
        out->fnv1a != current.fnv1a || out->mul32 != current.mul32) {
        b->stats.serve_mismatches++;
    }
    b->last_serve = *out;
    b->last_serve_hit = (uint8_t)((r == 1) ? 1u : 0u);
    if (r == 1) {
        b->stats.serves_hit++;
    } else {
        b->stats.serves_miss++;
    }
    if (served_from_cache != NULL) {
        *served_from_cache = (uint8_t)((r == 1) ? 1u : 0u);
    }
    return r;
}

int wpu_e2e_bridge_crc32(wpu_e2e_bridge_t *b, uint16_t addr, uint16_t len,
                         uint8_t bank, uint32_t *crc_io)
{
    uint16_t block = WPU_E2E_DEFAULT_BLOCK;
    uint32_t offset = 0u;

    if (b == NULL || crc_io == NULL || len == 0u ||
        bank >= WPU_PRED_MAX_BANKS) {
        return -1;
    }
    if (b->snoop.block_len >= WPU_SNOOP_COMBINE_MIN_BYTES) {
        block = b->snoop.block_len;
    }
    while (offset < len) {
        uint32_t n = len - offset;
        if (n > block) {
            n = block;
        }
        if (wpu_snoop_stream_crc32(&b->snoop, (uint16_t)(addr + offset),
                                   (uint16_t)n, bank, crc_io) != 0) {
            return -1;
        }
        offset += n;
    }
    return 0;
}
