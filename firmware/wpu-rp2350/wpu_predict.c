/* A2-1657: bus-observer predictor + coherent precompute worker.
 * See wpu_predict.h for the protocol and coherency invariants. */
#include "wpu_predict.h"
#include "wpu_mmio.h" /* wpu_sw_crc32_update reference */
#include <string.h>

static const uint8_t *bank_ptr(const wpu_predict_t *s, uint16_t addr, uint8_t bank)
{
    return s->mem + (size_t)bank * s->mem_len + addr;
}

static int in_watch(const wpu_predict_t *s, uint16_t addr)
{
    uint32_t a = addr, b = s->watch_base;
    return s->watch_len && a >= b && a < b + s->watch_len;
}

static int bounds_ok(const wpu_predict_t *s, uint16_t addr, uint16_t len, uint8_t bank)
{
    return s && s->mem && len >= 1 && bank < WPU_PRED_MAX_BANKS &&
           (uint32_t)addr + len <= s->mem_len &&
           (size_t)(bank + 1) * s->mem_len <= (size_t)WPU_PRED_MAX_BANKS * s->mem_len;
}

void wpu_pred_digest_sw(const uint8_t *p, unsigned len, wpu_pred_digest_t *out)
{
    uint32_t w = 0;
    unsigned i;
    out->crc32_local = wpu_sw_crc32_update(0xFFFFFFFFu, p, len) ^ 0xFFFFFFFFu;
    out->fnv1a = 2166136261u;
    for (i = 0; i < len; ++i) {
        out->fnv1a ^= p[i];
        out->fnv1a *= 16777619u;
    }
    for (i = 0; i < len && i < 4; ++i) w |= (uint32_t)p[i] << (8 * i);
    out->mul32 = w * 2654435761u;
}

void wpu_predict_init(wpu_predict_t *s, const uint8_t *mem, size_t mem_len)
{
    if (!s) return;
    memset(s, 0, sizeof *s);
    s->mem = mem;
    s->mem_len = mem_len;
    s->observer_on = 1;
}

void wpu_predict_watch(wpu_predict_t *s, uint16_t base, uint16_t len)
{
    if (!s) return;
    s->watch_base = base;
    s->watch_len = len;
}

void wpu_predict_observer(wpu_predict_t *s, int on)
{
    if (!s) return;
    s->observer_on = on ? 1 : 0;
    if (!on) { s->last_read_valid = 0; s->stable_count = 0; }
}

void wpu_predict_invalidate_all(wpu_predict_t *s, wpu_pred_inv_reason_t reason)
{
    unsigned i;
    (void)reason;
    if (!s) return;
    s->epoch++;
    s->stats.invalidations++;
    for (i = 0; i < WPU_PRED_CACHE_DEPTH; ++i)
        if (s->cache[i].valid) { s->cache[i].valid = 0; s->stats.discarded++; }
    /* queued jobs keep their old epoch tags and are discarded at
     * pump/demand time (counted there), never served. */
    s->last_read_valid = 0;
    s->stable_count = 0;
}

int wpu_predict_bank_switch(wpu_predict_t *s, uint8_t new_bank)
{
    if (!s || new_bank >= WPU_PRED_MAX_BANKS) return -1;
    s->bank = new_bank;
    wpu_predict_invalidate_all(s, WPU_PRED_INV_BANK);
    return 0;
}

int wpu_predict_enqueue(wpu_predict_t *s, uint16_t addr, uint16_t len, uint8_t bank)
{
    wpu_pred_entry_t *e;
    if (!bounds_ok(s, addr, len, bank) || len > WPU_PRED_MAX_HINT_LEN) return -1;
    if (s->q_count >= WPU_PRED_QUEUE_DEPTH) {
        s->stats.hints_dropped_full++;
        return -2;
    }
    e = &s->queue[(s->q_head + s->q_count) % WPU_PRED_QUEUE_DEPTH];
    e->addr = addr; e->len = len; e->bank = bank; e->epoch = s->epoch; e->valid = 1;
    memset(&e->digest, 0, sizeof e->digest);
    s->q_count++;
    return 0;
}

unsigned wpu_predict_queued(const wpu_predict_t *s)
{
    return s ? s->q_count : 0;
}

static void cache_store(wpu_predict_t *s, const wpu_pred_entry_t *e)
{
    s->cache[s->cache_next] = *e;
    s->cache_next = (s->cache_next + 1) % WPU_PRED_CACHE_DEPTH;
}

unsigned wpu_predict_pump(wpu_predict_t *s, unsigned max_jobs)
{
    unsigned ran = 0;
    if (!s) return 0;
    while (s->q_count && ran < max_jobs) {
        wpu_pred_entry_t e = s->queue[s->q_head];
        s->q_head = (s->q_head + 1) % WPU_PRED_QUEUE_DEPTH;
        s->q_count--;
        if (!e.valid || e.epoch != s->epoch) {
            s->stats.discarded++;
            continue;
        }
        wpu_pred_digest_sw(bank_ptr(s, e.addr, e.bank), e.len, &e.digest);
        e.valid = 1;
        cache_store(s, &e);
        ran++;
    }
    return ran;
}

int wpu_predict_digest(wpu_predict_t *s, uint16_t addr, uint16_t len,
                       uint8_t bank, wpu_pred_digest_t *out)
{
    unsigned i;
    if (!s || !out || !bounds_ok(s, addr, len, bank)) return -1;
    for (i = 0; i < WPU_PRED_CACHE_DEPTH; ++i) {
        const wpu_pred_entry_t *e = &s->cache[i];
        if (e->valid && e->epoch == s->epoch && e->bank == bank &&
            e->addr == addr && e->len == len) {
            *out = e->digest;
            s->stats.hits++;
            return 1;
        }
    }
    s->stats.misses++;
    s->stats.reactive_computes++;
    wpu_pred_digest_sw(bank_ptr(s, addr, bank), len, out);
    return 0;
}

static void maybe_hint(wpu_predict_t *s)
{
    uint32_t next;
    uint16_t len;
    if (s->stable_count < 1 || s->last_stride <= 0) return;
    if ((uint32_t)s->last_stride > WPU_PRED_MAX_HINT_LEN) return;
    next = (uint32_t)s->last_read_addr + (uint32_t)s->last_stride;
    if (next > 0xFFFFu) return;
    len = (uint16_t)s->last_stride;
    if (!bounds_ok(s, (uint16_t)next, len, s->last_read_bank)) return;
    if (!in_watch(s, (uint16_t)next)) return;
    if (wpu_predict_enqueue(s, (uint16_t)next, len, s->last_read_bank) == 0)
        s->stats.hints_emitted++;
}

int wpu_predict_observe(wpu_predict_t *s, uint16_t addr, int is_write, uint8_t bank)
{
    if (!s || bank >= WPU_PRED_MAX_BANKS) return -1;
    if (is_write) {
        if (addr == WPU_PRED_C073_ADDR) {
            s->bank = bank;
            wpu_predict_invalidate_all(s, WPU_PRED_INV_BANK);
            return 0;
        }
        if (in_watch(s, addr))
            wpu_predict_invalidate_all(s, WPU_PRED_INV_WRITE);
        return 0;
    }
    s->bank = bank;
    if (!s->observer_on) return 0;
    if (s->last_read_valid && s->last_read_bank == bank) {
        int32_t stride = (int32_t)addr - (int32_t)s->last_read_addr;
        if (stride != 0 && stride == s->last_stride) {
            if (s->stable_count < 0xFFFFFFFFu) s->stable_count++;
        } else {
            if (s->stable_count >= 1 && stride != s->last_stride)
                s->stats.mispredicts++;
            s->stable_count = 0;
            s->last_stride = stride;
        }
    } else {
        s->stable_count = 0;
        s->last_stride = 0;
    }
    s->last_read_addr = addr;
    s->last_read_bank = bank;
    s->last_read_valid = 1;
    maybe_hint(s);
    return 0;
}
