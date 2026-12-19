/* A2-1659: bus-snoop trace consumer + service classifier.
 * See wpu_snoop.h for the filtering contract and taxonomy. */
#include "wpu_snoop.h"
#include "wpu_mmio.h" /* wpu_sw_crc32_update (software reference) */
#include <string.h>

static int is_irq_addr(uint16_t a) { return a >= WPU_SNOOP_IRQ_LO; } /* ..0xFFFF by type */
static int is_mmio_addr(uint16_t a) { return a >= WPU_SNOOP_MMIO_LO && a <= WPU_SNOOP_MMIO_HI; }

static void reset_pattern(wpu_snoop_t *s)
{
    s->stride_conf = 0;
    s->last_stride = 0;
    s->last_read_valid = 0;
    s->last_enqueued_valid = 0;
}

void wpu_snoop_init(wpu_snoop_t *s, wpu_predict_t *pred, uint16_t block_len)
{
    if (!s) return;
    memset(s, 0, sizeof *s);
    s->pred = pred;
    s->block_len = block_len ? block_len : 256;
    s->combine_min_bytes = WPU_SNOOP_COMBINE_MIN_BYTES;
}

void wpu_snoop_set_combine_min(wpu_snoop_t *s, uint32_t bytes)
{
    if (s) s->combine_min_bytes = bytes;
}

/* --- crc32 combine (GF(2) operator square, zlib algorithm) --- */
static uint32_t gf2_times(const uint32_t *mat, uint32_t vec)
{
    uint32_t sum = 0;
    unsigned i = 0;
    while (vec) {
        if (vec & 1u) sum ^= mat[i];
        vec >>= 1;
        ++i;
    }
    return sum;
}
static void gf2_square(uint32_t *square, const uint32_t *mat)
{
    unsigned n;
    for (n = 0; n < 32; ++n) square[n] = gf2_times(mat, mat[n]);
}
/* Advance two registers by len zero bytes sharing one operator
 * exponentiation (no final xor). */
static void crc_advance_zeros2(uint32_t *v1, uint32_t *v2, uint32_t len)
{
    uint32_t op[32], nxt[32];
    unsigned n;
    for (n = 0; n < 32; ++n) {
        uint32_t x = 1u << n;
        unsigned k;
        for (k = 0; k < 8; ++k)
            x = (x & 1u) ? ((x >> 1) ^ 0xEDB88320u) : (x >> 1);
        op[n] = x;
    }
    while (len) {
        if (len & 1u) {
            *v1 = gf2_times(op, *v1);
            *v2 = gf2_times(op, *v2);
        }
        len >>= 1;
        if (len) {
            gf2_square(nxt, op);
            memcpy(op, nxt, sizeof op);
        }
    }
}

uint32_t wpu_snoop_crc32_combine(uint32_t crc1, uint32_t crc2, uint32_t len2)
{
    /* Byte update is affine in the register for fixed input bytes:
     * adv_b(r) = A^len(r) ^ adv_b(0), and crc2's register is
     * adv_b(0xFFFFFFFF). Eliminate adv_b(0) between the two. */
    uint32_t r1 = crc1 ^ 0xFFFFFFFFu;
    uint32_t r2 = crc2 ^ 0xFFFFFFFFu;
    uint32_t a1 = r1, a2 = 0xFFFFFFFFu;
    crc_advance_zeros2(&a1, &a2, len2);
    return (a1 ^ r2 ^ a2) ^ 0xFFFFFFFFu;
}

static int feed_mmio(wpu_snoop_t *s, const wpu_snoop_event_t *ev)
{
    s->stats.mmio_accesses++;
    if (!s->burst_count || ev->cycle - s->burst_start_cycle > WPU_SNOOP_BURST_WINDOW) {
        s->burst_start_cycle = ev->cycle;
        s->burst_count = 1;
        s->burst_active = 0;
    } else {
        s->burst_count++;
    }
    if (s->burst_count >= WPU_SNOOP_BURST_N && !s->burst_active) {
        s->burst_active = 1;
        s->stats.bursts++;
        reset_pattern(s); /* service burst breaks any stream pattern */
    }
    return WPU_SNOOP_MMIO;
}

static void maybe_enqueue_seq(wpu_snoop_t *s, uint16_t addr, uint8_t bank)
{
    uint16_t base = s->pred ? s->pred->watch_base : 0;
    uint32_t off, next;
    if (addr < base) return;
    off = (uint32_t)(addr - base);
    next = (uint32_t)base + (off / s->block_len + 1u) * s->block_len;
    if (next > 0xFFFFu) return;
    if (s->last_enqueued_valid && s->last_enqueued == (uint16_t)next && bank == s->last_read_bank) return;
    if (wpu_predict_enqueue(s->pred, (uint16_t)next, s->block_len, bank) == 0) {
        s->last_enqueued = (uint16_t)next;
        s->last_enqueued_valid = 1;
    }
}

static void maybe_enqueue_strided(wpu_snoop_t *s, uint16_t addr, uint8_t bank)
{
    uint32_t next;
    if (s->last_stride <= 0 || s->last_stride > WPU_PRED_MAX_HINT_LEN) return;
    next = (uint32_t)addr + (uint32_t)s->last_stride;
    if (next > 0xFFFFu) return;
    if (s->last_enqueued_valid && s->last_enqueued == (uint16_t)next) return;
    if (wpu_predict_enqueue(s->pred, (uint16_t)next, (uint16_t)s->last_stride, bank) == 0) {
        s->last_enqueued = (uint16_t)next;
        s->last_enqueued_valid = 1;
    }
}

int wpu_snoop_feed(wpu_snoop_t *s, const wpu_snoop_event_t *ev)
{
    int32_t stride;
    if (!s || !ev || !s->pred || ev->bank >= WPU_PRED_MAX_BANKS) return -1;
    s->stats.events++;

    if (is_irq_addr(ev->addr)) {
        s->stats.irq_boundaries++;
        wpu_predict_invalidate_all(s->pred, WPU_PRED_INV_IRQ);
        reset_pattern(s);
        return WPU_SNOOP_IRQ;
    }
    if (ev->addr == WPU_PRED_C073_ADDR && ev->rw) {
        uint8_t nb = (uint8_t)(ev->data & (WPU_PRED_MAX_BANKS - 1));
        s->stats.writes++;
        wpu_predict_observe(s->pred, ev->addr, 1, nb);
        reset_pattern(s);
        return WPU_SNOOP_BANK;
    }
    if (is_mmio_addr(ev->addr)) {
        if (ev->rw) s->stats.writes++; else s->stats.reads++;
        return feed_mmio(s, ev);
    }
    if (ev->rw) {
        s->stats.writes++;
        wpu_predict_observe(s->pred, ev->addr, 1, ev->bank);
        return WPU_SNOOP_WRITE;
    }
    /* plain read: pattern classification, no predict_observe forward
     * (the classifier is the detector for this layer; see header) */
    s->stats.reads++;
    if (s->last_read_valid && s->last_read_bank == ev->bank) {
        stride = (int32_t)ev->addr - (int32_t)s->last_read_addr;
        if (stride != 0 && stride == s->last_stride) {
            if (s->stride_conf < 0xFFFFFFFFu) s->stride_conf++;
        } else {
            s->last_stride = stride;
            s->stride_conf = 0;
            s->last_enqueued_valid = 0;
        }
    } else {
        s->last_stride = 0;
        s->stride_conf = 0;
        s->last_enqueued_valid = 0;
    }
    s->last_read_addr = ev->addr;
    s->last_read_bank = ev->bank;
    s->last_read_valid = 1;

    if (s->last_stride == 1 && s->stride_conf >= WPU_SNOOP_SEQ_MIN) {
        s->stats.seq_classified++;
        maybe_enqueue_seq(s, ev->addr, ev->bank);
        return WPU_SNOOP_SEQ_BLOCK;
    }
    if (s->last_stride >= 2 && s->stride_conf >= WPU_SNOOP_STRIDE_MIN) {
        s->stats.strided_classified++;
        maybe_enqueue_strided(s, ev->addr, ev->bank);
        return WPU_SNOOP_STRIDED;
    }
    return WPU_SNOOP_NONE;
}

int wpu_snoop_stream_crc32(wpu_snoop_t *s, uint16_t addr, uint16_t len,
                           uint8_t bank, uint32_t *crc_io)
{
    wpu_pred_digest_t d;
    int r;
    if (!s || !s->pred || !crc_io || bank >= WPU_PRED_MAX_BANKS || len == 0) return -1;
    if (len < s->combine_min_bytes) {
        /* reactive path: direct chained update over the block bytes */
        const uint8_t *p;
        if (!s->pred->mem || (uint32_t)addr + len > s->pred->mem_len) return -1;
        p = s->pred->mem + (size_t)bank * s->pred->mem_len + addr;
        *crc_io = wpu_sw_crc32_update(*crc_io ^ 0xFFFFFFFFu, p, len) ^ 0xFFFFFFFFu;
        s->stats.policy_reactive++;
        return 0;
    }
    s->stats.policy_combine++;
    r = wpu_predict_digest(s->pred, addr, len, bank, &d);
    if (r < 0) return -1;
    if (r == 1) {
        s->stats.chain_hits++;
    } else {
        s->stats.chain_misses++;
    }
    *crc_io = wpu_snoop_crc32_combine(*crc_io, d.crc32_local, len);
    return 0;
}
