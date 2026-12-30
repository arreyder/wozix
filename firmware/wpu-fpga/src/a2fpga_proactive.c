/*
 * a2fpga_proactive.c -- A2FPGA proactive bus-observed accelerator model
 * (GitHub #19, A2-1863).
 *
 * Pure C, no dynamic allocation, no bus writes.  The model is the
 * executable contract for the RTL: observed writes enter through
 * a2f_pro_bus_write(), the fabric drains them through a2f_pro_cycle()
 * one cycle per write, and a2f_pro_query() returns a consistent
 * snapshot or a fail-closed reason.  The unit suite and the 3-way
 * benchmark both drive this exact code.
 */
#include "a2fpga_proactive.h"

#include <string.h>

/* ------------------------------------------------------------------ */
/* CRC32 (IEEE 802.3, reflected) -- independent of the reducer's copy  */
/* ------------------------------------------------------------------ */

uint32_t a2f_pro_crc32_update(uint32_t state, uint8_t b)
{
    unsigned k;
    state ^= (uint32_t)b;
    for (k = 0u; k < 8u; k++) {
        state = (state & 1u) ? ((state >> 1) ^ 0xEDB88320u) : (state >> 1);
    }
    return state;
}

uint32_t a2f_pro_crc32(const uint8_t *buf, uint32_t len)
{
    uint32_t state = 0xFFFFFFFFu;
    uint32_t i;
    for (i = 0u; i < len; i++) {
        state = a2f_pro_crc32_update(state, buf[i]);
    }
    return state ^ 0xFFFFFFFFu;
}

/* ------------------------------------------------------------------ */
/* Internals                                                           */
/* ------------------------------------------------------------------ */

static void pro_clear_line_index(a2f_proactive_t *p)
{
    p->line_count = 0u;
    p->line_hi = 0u;
    p->line_overflow = 0u;
    p->line_unsupported = 0u;
    p->line_complete = 0u;
}

static void pro_sticky_fault(a2f_proactive_t *p, uint8_t bit, uint8_t err)
{
    p->status |= bit;
    p->errcode = err;
    p->status &= (uint8_t)~A2F_PRO_ST_VALID;
    p->status &= (uint8_t)~A2F_PRO_ST_READY;
    p->latched = 0u; /* a faulted engine has no committed snapshot */
    pro_clear_line_index(p); /* never expose the speculative index after a fault */
}

/* A2-1911 fail-closed sequence faults: sticky ST_ERR bit + errcode, and
 * the committed latch is dropped (a partial/duplicate/reordered stream
 * has no snapshot to read back). */
static void pro_fault_seq(a2f_proactive_t *p, uint8_t err)
{
    pro_sticky_fault(p, A2F_PRO_ST_ERR, err);
}

static void pro_fault_bank(a2f_proactive_t *p)
{
    pro_sticky_fault(p, A2F_PRO_ST_STALE, A2F_PRO_ERR_BANK);
}

static void pro_arm(a2f_proactive_t *p)
{
    uint32_t end;

    p->base = (uint16_t)((uint16_t)p->base_lo | ((uint16_t)p->base_hi << 8));
    p->len = (uint16_t)((uint16_t)p->len_lo | ((uint16_t)p->len_hi << 8));
    p->status = 0u;
    p->errcode = A2F_PRO_ERR_NONE;
    p->written = 0u;
    p->latched = 0u;
    pro_clear_line_index(p);

    if (p->len == 0u || p->len > A2F_PRO_MAX_LEN) {
        p->status = A2F_PRO_ST_ERR;
        p->errcode = A2F_PRO_ERR_LEN;
        return;
    }
    end = (uint32_t)p->base + (uint32_t)p->len - 1u;
    if (p->base < A2F_BUS_RAM_LO || end > A2F_BUS_RAM_HI) {
        p->status = A2F_PRO_ST_ERR;
        p->errcode = A2F_PRO_ERR_RANGE;
        return;
    }
    if (p->bank == A2F_PRO_BANK_UNKNOWN) {
        /* unverifiable bank identity: never accept a window we cannot
         * pin to exclusively owned main RAM */
        p->status = A2F_PRO_ST_ERR;
        p->errcode = A2F_PRO_ERR_BANK;
        return;
    }

    p->gen_lat = p->gen;
    p->id_lat = p->idtag;
    p->bank_lat = p->bank;
    p->crc_state = p->seed;
    p->sum = 0u;
    p->xor8 = 0u;
    p->nl_count = 0u;
    p->zero_count = 0u;
    p->hi_count = 0u;
    p->total = 0u; /* A2-3689: a fresh ARM starts a new chain */
    memset(p->dirty, 0, sizeof(p->dirty));
    p->fifo_head = 0u;
    p->fifo_len = 0u;
    p->moved = 0u;
    p->hits = 0u;
    p->range = 0u;
    p->drops = 0u;
    p->written = 0u;
    p->latched = 0u;
    p->epoch++; /* A2-1917: every ARM is observable to a raw reader */
    p->status = A2F_PRO_ST_ARMED | A2F_PRO_ST_VALID;
    p->line_unsupported = (p->len > A2F_PRO_LINE_MAX_LEN) ? 1u : 0u;
}

/* A2-3689: a clean committed window is the only valid continuation
 * source.  Staged next-window BASE/LEN register writes are allowed
 * while this holds (the frozen snapshot stays readable until the
 * continuation commits them); GEN/IDTAG/BANK changes still fault. */
static int pro_clean_committed(const a2f_proactive_t *p)
{
    return ((p->status & (A2F_PRO_ST_ARMED | A2F_PRO_ST_VALID)) ==
            (A2F_PRO_ST_ARMED | A2F_PRO_ST_VALID)) &&
           p->latched &&
           (p->status & (A2F_PRO_ST_OVERFLOW | A2F_PRO_ST_STALE |
                         A2F_PRO_ST_BADID | A2F_PRO_ST_ERR)) == 0u &&
           p->errcode == A2F_PRO_ERR_NONE &&
           p->fifo_len == 0u &&
           p->written == p->len;
}

static void pro_cont_fail(a2f_proactive_t *p, uint8_t err)
{
    /* Fail closed: refuse continuation, drop VALID/LATCH/ARMED and keep
     * any existing sticky fault reasons visible in STATUS. */
    p->status = (uint8_t)((p->status & (A2F_PRO_ST_OVERFLOW |
                                        A2F_PRO_ST_STALE |
                                        A2F_PRO_ST_BADID)) |
                          A2F_PRO_ST_ERR);
    p->errcode = err;
    p->latched = 0u;
    p->written = 0u;
    p->fifo_head = 0u;
    p->fifo_len = 0u;
    pro_clear_line_index(p);
}

static void pro_arm_continue(a2f_proactive_t *p)
{
    uint32_t end;
    uint16_t new_base = (uint16_t)((uint16_t)p->base_lo |
                                   ((uint16_t)p->base_hi << 8));
    uint16_t new_len = (uint16_t)((uint16_t)p->len_lo |
                                  ((uint16_t)p->len_hi << 8));

    if (p->bank != p->bank_lat || p->bank == A2F_PRO_BANK_UNKNOWN) {
        pro_cont_fail(p, A2F_PRO_ERR_BANK);
        return;
    }
    if (p->idtag != p->id_lat) {
        p->status |= A2F_PRO_ST_BADID;
        pro_cont_fail(p, A2F_PRO_ERR_CONT);
        return;
    }
    if (!pro_clean_committed(p)) {
        pro_cont_fail(p, A2F_PRO_ERR_CONT);
        return;
    }
    if (new_len == 0u || new_len > A2F_PRO_MAX_LEN) {
        pro_cont_fail(p, A2F_PRO_ERR_LEN);
        return;
    }
    end = (uint32_t)new_base + (uint32_t)new_len - 1u;
    if (new_base < A2F_BUS_RAM_LO || end > A2F_BUS_RAM_HI) {
        pro_cont_fail(p, A2F_PRO_ERR_RANGE);
        return;
    }

    p->base = new_base;
    p->len = new_len;
    p->gen_lat = p->gen;
    p->id_lat = p->idtag;
    p->bank_lat = p->bank;
    /* CRC running state, multi-reducer accumulators and cumulative byte
     * count are carried forward; per-window state restarts at offset 0. */
    memset(p->dirty, 0, sizeof(p->dirty));
    p->fifo_head = 0u;
    p->fifo_len = 0u;
    p->moved = 0u;
    p->hits = 0u;
    p->range = 0u;
    p->drops = 0u;
    p->written = 0u;
    p->latched = 0u;
    pro_clear_line_index(p);
    p->line_unsupported = (new_len > A2F_PRO_LINE_MAX_LEN) ? 1u : 0u;
    p->epoch++;
    p->status = A2F_PRO_ST_ARMED | A2F_PRO_ST_VALID;
    p->errcode = A2F_PRO_ERR_NONE;
}

static uint8_t pro_status(const a2f_proactive_t *p)
{
    uint8_t st = p->status;
    st &= (uint8_t)~A2F_PRO_ST_READY;
    if (st & A2F_PRO_ST_VALID) {
        if (p->fifo_len != 0u) {
            st |= A2F_PRO_ST_BUSY;
        } else if (p->latched) {
            st |= A2F_PRO_ST_READY;
        }
    }
    return st;
}

static uint8_t pro_reg32_byte(uint32_t v, uint8_t idx, uint8_t base)
{
    return (uint8_t)((v >> (8u * (unsigned)(idx - base))) & 0xFFu);
}

static uint32_t pro_digest(const a2f_proactive_t *p)
{
    return p->crc_state ^ 0xFFFFFFFFu;
}

static void pro_idx_bump(a2f_proactive_t *p)
{
    if ((p->reg_idx & 0x80u) != 0u) {
        p->reg_idx = (uint8_t)((p->reg_idx & 0x80u) |
                               (((unsigned)p->reg_idx + 1u) & 0x7Fu));
    }
}

static int pro_read_reg(const a2f_proactive_t *p, uint8_t idx, uint8_t *out)
{
    if (idx == A2F_PRO_REG_CAPS2) {
        *out = A2F_PRO_CAP2_CHAIN;
        return 0;
    }
    if (idx == A2F_PRO_REG_LINE_CAPS) {
        *out = A2F_PRO_LINE_CAPS;
        return 0;
    }
    if (idx == A2F_PRO_REG_LINE_FLAGS) {
        *out = (uint8_t)((p->line_overflow ? A2F_PRO_LINE_F_OVERFLOW : 0u) |
                         (p->line_unsupported ? A2F_PRO_LINE_F_UNSUPPORTED : 0u) |
                         (p->line_complete ? A2F_PRO_LINE_F_COMPLETE : 0u));
        return 0;
    }
    if (idx == A2F_PRO_REG_LINE_COUNT) {
        *out = p->line_complete ? p->line_count : 0u;
        return 0;
    }
    if (idx >= A2F_PRO_REG_LINE_LO0 && idx <= A2F_PRO_REG_LINE_LO15) {
        unsigned li = (unsigned)(idx - A2F_PRO_REG_LINE_LO0);
        *out = (p->line_complete && li < (unsigned)p->line_count)
                   ? p->line_lo[li] : 0u;
        return 0;
    }
    if (idx == A2F_PRO_REG_LINE_HI0) {
        *out = p->line_complete ? (uint8_t)(p->line_hi & 0xFFu) : 0u;
        return 0;
    }
    if (idx == A2F_PRO_REG_LINE_HI1) {
        *out = p->line_complete ? (uint8_t)((p->line_hi >> 8) & 0xFFu) : 0u;
        return 0;
    }
    if (idx >= A2F_PRO_REG_TOTAL0 && idx <= A2F_PRO_REG_TOTAL3) {
        *out = pro_reg32_byte(p->total, idx, A2F_PRO_REG_TOTAL0);
        return 0;
    }
    if (idx == A2F_PRO_REG_ID || idx == A2F_PRO_REG_VER ||
        idx == A2F_PRO_REG_CAPS || idx == A2F_PRO_REG_CTRL ||
        idx == A2F_PRO_REG_STATUS || idx == A2F_PRO_REG_ERRCODE) {
        switch (idx) {
        case A2F_PRO_REG_ID:      *out = A2F_PRO_ID; break;
        case A2F_PRO_REG_VER:     *out = A2F_PRO_VER; break;
        case A2F_PRO_REG_CAPS:
            *out = (uint8_t)(A2F_PRO_CAP_CRC32 | A2F_PRO_CAP_DIRTY |
                             A2F_PRO_CAP_TAGS | A2F_PRO_CAP_FIFO |
                             A2F_PRO_CAP_SEED | A2F_PRO_CAP_SEQ |
                             A2F_PRO_CAP_MULTIREDUCE |
                             A2F_PRO_CAP_LINE_INDEX);
            break;
        case A2F_PRO_REG_CTRL:    *out = 0u; break;
        case A2F_PRO_REG_STATUS:  *out = pro_status(p); break;
        default:                  *out = p->errcode; break;
        }
        return 0;
    }
    if (idx >= A2F_PRO_REG_CRC0 && idx <= A2F_PRO_REG_CRC3) {
        /* the frozen snapshot IS the digest: post-commit writes are
         * rejected (crc_state cannot move) and faults clear latched */
        *out = pro_reg32_byte(pro_digest(p), idx, A2F_PRO_REG_CRC0);
        return 0;
    }
    if (idx >= A2F_PRO_REG_DIRTY0 && idx <= A2F_PRO_REG_DIRTY31) {
        *out = p->dirty[idx - A2F_PRO_REG_DIRTY0];
        return 0;
    }
    if (idx >= A2F_PRO_REG_MOVED0 && idx <= A2F_PRO_REG_MOVED3) {
        *out = pro_reg32_byte(p->moved, idx, A2F_PRO_REG_MOVED0);
        return 0;
    }
    if (idx >= A2F_PRO_REG_DROPS0 && idx <= A2F_PRO_REG_DROPS3) {
        *out = pro_reg32_byte(p->drops, idx, A2F_PRO_REG_DROPS0);
        return 0;
    }
    if (idx >= A2F_PRO_REG_RANGE0 && idx <= A2F_PRO_REG_RANGE3) {
        *out = pro_reg32_byte(p->range, idx, A2F_PRO_REG_RANGE0);
        return 0;
    }
    if (idx >= A2F_PRO_REG_SEED0 && idx <= A2F_PRO_REG_SEED3) {
        *out = pro_reg32_byte(p->seed, idx, A2F_PRO_REG_SEED0);
        return 0;
    }
    if (idx >= A2F_PRO_REG_HITS0 && idx <= A2F_PRO_REG_HITS3) {
        *out = pro_reg32_byte(p->hits, idx, A2F_PRO_REG_HITS0);
        return 0;
    }
    if (idx >= A2F_PRO_REG_SUM0 && idx <= A2F_PRO_REG_SUM3) {
        *out = pro_reg32_byte(p->sum, idx, A2F_PRO_REG_SUM0);
        return 0;
    }
    if (idx == A2F_PRO_REG_XOR) {
        *out = p->xor8;
        return 0;
    }
    if (idx >= A2F_PRO_REG_NL0 && idx <= A2F_PRO_REG_NL3) {
        *out = pro_reg32_byte(p->nl_count, idx, A2F_PRO_REG_NL0);
        return 0;
    }
    if (idx >= A2F_PRO_REG_ZERO0 && idx <= A2F_PRO_REG_ZERO3) {
        *out = pro_reg32_byte(p->zero_count, idx, A2F_PRO_REG_ZERO0);
        return 0;
    }
    if (idx >= A2F_PRO_REG_HI0 && idx <= A2F_PRO_REG_HI3) {
        *out = pro_reg32_byte(p->hi_count, idx, A2F_PRO_REG_HI0);
        return 0;
    }
    switch (idx) {
    case A2F_PRO_REG_BASE_LO: *out = p->base_lo; break;
    case A2F_PRO_REG_BASE_HI: *out = p->base_hi; break;
    case A2F_PRO_REG_LEN_LO:  *out = p->len_lo; break;
    case A2F_PRO_REG_LEN_HI:  *out = p->len_hi; break;
    case A2F_PRO_REG_GEN:     *out = p->gen; break;
    case A2F_PRO_REG_IDTAG:   *out = p->idtag; break;
    case A2F_PRO_REG_GEN_LAT: *out = p->gen_lat; break;
    case A2F_PRO_REG_ID_LAT:  *out = p->id_lat; break;
    case A2F_PRO_REG_FIFO:    *out = p->fifo_len; break;
    case A2F_PRO_REG_BANK:    *out = p->bank; break;
    case A2F_PRO_REG_WRITTEN0: *out = (uint8_t)(p->written & 0xFFu); break;
    case A2F_PRO_REG_WRITTEN1: *out = (uint8_t)(p->written >> 8); break;
    case A2F_PRO_REG_LATCH:   *out = p->latched; break;
    case A2F_PRO_REG_EPOCH:   *out = p->epoch; break;
    default:                  *out = 0u; break;
    }
    return 0;
}

static void pro_write_seed(a2f_proactive_t *p, uint8_t idx, uint8_t v)
{
    unsigned sh = 8u * (unsigned)(idx - A2F_PRO_REG_SEED0);
    uint32_t mask = (uint32_t)0xFFu << sh;
    p->seed = (p->seed & ~mask) | ((uint32_t)v << sh);
}

static int pro_write_reg(a2f_proactive_t *p, uint8_t idx, uint8_t v)
{
    uint8_t armed = (uint8_t)(p->status & A2F_PRO_ST_ARMED);

    switch (idx) {
    case A2F_PRO_REG_CTRL:
        if (v & A2F_PRO_CTRL_ARM) {
            pro_arm(p);
        } else if (v & A2F_PRO_CTRL_ARM_CONTINUE) {
            pro_arm_continue(p);
        } else if (v & A2F_PRO_CTRL_DISARM) {
            p->status &= (uint8_t)~A2F_PRO_ST_ARMED;
            p->fifo_head = 0u;
            p->fifo_len = 0u;
            pro_clear_line_index(p);
        }
        return 0;
    case A2F_PRO_REG_BASE_LO:
        if (armed && v != p->base_lo) {
            p->base_lo = v;
            if (!pro_clean_committed(p)) {
                pro_sticky_fault(p, A2F_PRO_ST_STALE, A2F_PRO_ERR_MOVED);
            }
        } else {
            p->base_lo = v;
        }
        return 0;
    case A2F_PRO_REG_BASE_HI:
        if (armed && v != p->base_hi) {
            p->base_hi = v;
            if (!pro_clean_committed(p)) {
                pro_sticky_fault(p, A2F_PRO_ST_STALE, A2F_PRO_ERR_MOVED);
            }
        } else {
            p->base_hi = v;
        }
        return 0;
    case A2F_PRO_REG_LEN_LO:
        if (armed && v != p->len_lo) {
            p->len_lo = v;
            if (!pro_clean_committed(p)) {
                pro_sticky_fault(p, A2F_PRO_ST_STALE, A2F_PRO_ERR_MOVED);
            }
        } else {
            p->len_lo = v;
        }
        return 0;
    case A2F_PRO_REG_LEN_HI:
        if (armed && v != p->len_hi) {
            p->len_hi = v;
            if (!pro_clean_committed(p)) {
                pro_sticky_fault(p, A2F_PRO_ST_STALE, A2F_PRO_ERR_MOVED);
            }
        } else {
            p->len_hi = v;
        }
        return 0;
    case A2F_PRO_REG_GEN:
        p->gen = v;
        if (armed && v != p->gen_lat) {
            pro_sticky_fault(p, A2F_PRO_ST_STALE, A2F_PRO_ERR_MOVED);
        }
        return 0;
    case A2F_PRO_REG_IDTAG:
        p->idtag = v;
        if (armed && v != p->id_lat) {
            pro_sticky_fault(p, A2F_PRO_ST_BADID, A2F_PRO_ERR_MOVED);
        }
        return 0;
    case A2F_PRO_REG_BANK:
        p->bank = v;
        if (armed && v != p->bank_lat) {
            pro_fault_bank(p);
        }
        return 0;
    default:
        if (idx >= A2F_PRO_REG_SEED0 && idx <= A2F_PRO_REG_SEED3) {
            pro_write_seed(p, idx, v);
            if (armed) {
                pro_sticky_fault(p, A2F_PRO_ST_STALE, A2F_PRO_ERR_MOVED);
            }
            return 0;
        }
        break;
    }
    return 0; /* RO / unused index: ignored */
}

/* ------------------------------------------------------------------ */
/* Public API                                                          */
/* ------------------------------------------------------------------ */

int a2f_pro_init(a2f_proactive_t *p, const a2f_bus_t *bus)
{
    if (p == NULL) {
        return -1;
    }
    memset(p, 0, sizeof(*p));
    p->bus = bus;
    p->seed = 0xFFFFFFFFu;
    p->crc_state = 0xFFFFFFFFu;
    p->idtag = 0u;
    p->gen = 0u;
    p->status = 0u;
    p->errcode = A2F_PRO_ERR_NONE;
    return 0;
}

int a2f_pro_port_write(a2f_proactive_t *p, uint8_t ext_off, uint8_t v)
{
    if (p == NULL) {
        return -1;
    }
    switch (ext_off) {
    case A2F_PRO_EXT_IDX:
        p->reg_idx = v;
        return 0;
    case A2F_PRO_EXT_DATA:
        pro_write_reg(p, (uint8_t)(p->reg_idx & 0x7Fu), v);
        pro_idx_bump(p);
        return 0;
    case A2F_PRO_EXT_STAT:
        return 0; /* read-only mirror */
    default:
        return -1;
    }
}

int a2f_pro_port_read(a2f_proactive_t *p, uint8_t ext_off, uint8_t *out)
{
    if (p == NULL || out == NULL) {
        return -1;
    }
    switch (ext_off) {
    case A2F_PRO_EXT_IDX:
        *out = A2F_PRO_ID;
        return 0;
    case A2F_PRO_EXT_STAT:
        *out = pro_status(p);
        return 0;
    case A2F_PRO_EXT_DATA: {
        uint8_t idx = (uint8_t)(p->reg_idx & 0x7Fu);
        pro_read_reg(p, idx, out);
        pro_idx_bump(p);
        return 0;
    }
    default:
        return -1;
    }
}

int a2f_pro_bank(a2f_proactive_t *p, uint8_t bank)
{
    if (p == NULL) {
        return -1;
    }
    p->bank = bank;
    if ((p->status & A2F_PRO_ST_ARMED) != 0u && bank != p->bank_lat) {
        pro_fault_bank(p);
    }
    return 0;
}

int a2f_pro_bus_write(a2f_proactive_t *p, uint16_t addr, uint8_t data,
                      uint8_t flags)
{
    uint32_t off;

    if (p == NULL) {
        return A2F_PRO_EV_IGNORED;
    }
    if ((flags & A2F_PRO_FLAG_WRITE) == 0u) {
        p->ignored++;
        return A2F_PRO_EV_IGNORED;
    }
    if ((p->status & A2F_PRO_ST_ARMED) == 0u ||
        (p->status & A2F_PRO_ST_VALID) == 0u) {
        p->ignored++;
        return A2F_PRO_EV_IGNORED;
    }
    if ((uint32_t)addr < (uint32_t)p->base) {
        if (p->bank != p->bank_lat) {
            pro_fault_bank(p);
            return A2F_PRO_EV_FAULT;
        }
        p->range++;
        return A2F_PRO_EV_RANGE;
    }
    off = (uint32_t)addr - (uint32_t)p->base;
    if (off >= (uint32_t)p->len) {
        if (p->bank != p->bank_lat) {
            pro_fault_bank(p);
            return A2F_PRO_EV_FAULT;
        }
        p->range++;
        return A2F_PRO_EV_RANGE;
    }
    /* A2-1911: bank identity must be pinned and unchanged for any
     * in-window acceptance (a 16-bit address cannot identify a bank). */
    if (p->bank != p->bank_lat) {
        pro_fault_bank(p);
        return A2F_PRO_EV_FAULT;
    }
    /* exactly one write at each consecutive expected address */
    if (p->written == p->len) {
        pro_fault_seq(p, A2F_PRO_ERR_OVER);
        return A2F_PRO_EV_FAULT;
    }
    if (addr != (uint16_t)((uint32_t)p->base + (uint32_t)p->written)) {
        pro_fault_seq(p, A2F_PRO_ERR_SEQ);
        return A2F_PRO_EV_FAULT;
    }
    if (p->fifo_len >= A2F_PRO_FIFO_DEPTH) {
        /* The snoop cannot stall the CPU: the write is lost and the
         * snapshot is no longer trustworthy.  Fail closed. */
        p->drops++;
        pro_sticky_fault(p, A2F_PRO_ST_OVERFLOW, A2F_PRO_ERR_FIFO);
        return A2F_PRO_EV_DROPPED;
    }
    {
        uint8_t tail = (uint8_t)((p->fifo_head + p->fifo_len) %
                                 A2F_PRO_FIFO_DEPTH);
        p->fifo_addr[tail] = addr;
        p->fifo_data[tail] = data;
        p->fifo_len++;
        p->hits++;
        p->written++;
    }
    return A2F_PRO_EV_ACCEPTED;
}

int a2f_pro_cycle(a2f_proactive_t *p)
{
    uint16_t addr;
    uint8_t data;
    uint32_t block;

    if (p == NULL || p->fifo_len == 0u) {
        return 0;
    }
    addr = p->fifo_addr[p->fifo_head];
    data = p->fifo_data[p->fifo_head];
    p->fifo_head = (uint8_t)((p->fifo_head + 1u) % A2F_PRO_FIFO_DEPTH);
    p->fifo_len--;

    p->crc_state = a2f_pro_crc32_update(p->crc_state, data);
    /* A2-3586: same drain step, bytes already observed on the bus. */
    p->sum += (uint32_t)data;
    p->xor8 = (uint8_t)(p->xor8 ^ data);
    if (data == 0x0Au) {
        p->nl_count++;
        if (!p->line_unsupported) {
            if (p->line_count < A2F_PRO_LINE_CAP) {
                uint32_t loff = (uint32_t)addr - (uint32_t)p->base;
                p->line_lo[p->line_count] = (uint8_t)(loff & 0xFFu);
                if ((loff & 0x100u) != 0u) {
                    p->line_hi |= (uint16_t)(1u << p->line_count);
                }
                p->line_count++;
            } else {
                p->line_overflow = 1u;
            }
        }
    }
    if (data == 0u) {
        p->zero_count++;
    }
    if ((data & 0x80u) != 0u) {
        p->hi_count++;
    }
    block = ((uint32_t)addr - (uint32_t)p->base) / A2F_PRO_DIRTY_GRAIN;
    if (block < (uint32_t)(A2F_PRO_DIRTY_REGS * 8u)) {
        p->dirty[block >> 3] |= (uint8_t)(1u << (block & 7u));
    }
    p->moved++;
    p->total++; /* A2-3689: cumulative chain byte count */
    /* A2-1911: a complete, fully drained sequential publication latches
     * the committed digest for a stable multi-byte readback. */
    if ((p->status & A2F_PRO_ST_VALID) != 0u &&
        p->written == p->len && p->fifo_len == 0u && !p->latched) {
        p->latched = 1u; /* complete publication frozen */
        p->line_complete = (uint8_t)(!p->line_unsupported &&
                                     !p->line_overflow);
    }
    return 1;
}

int a2f_pro_busy(const a2f_proactive_t *p)
{
    return (p != NULL && p->fifo_len != 0u) ? 1 : 0;
}

int a2f_pro_query(const a2f_proactive_t *p, uint32_t *crc,
                  uint8_t dirty[A2F_PRO_DIRTY_REGS], uint8_t *reason)
{
    uint8_t st;
    uint32_t i;

    if (p == NULL) {
        return A2F_PRO_Q_NOTREADY;
    }
    if ((p->status & A2F_PRO_ST_ARMED) == 0u) {
        return A2F_PRO_Q_NOTREADY;
    }
    st = p->status;
    if ((st & A2F_PRO_ST_VALID) == 0u) {
        if (reason != NULL) {
            *reason = (uint8_t)(st & (A2F_PRO_ST_OVERFLOW | A2F_PRO_ST_STALE |
                                      A2F_PRO_ST_BADID | A2F_PRO_ST_ERR));
        }
        return A2F_PRO_Q_INVALID;
    }
    if (p->fifo_len != 0u) {
        if (reason != NULL) {
            *reason = A2F_PRO_ST_BUSY;
        }
        return A2F_PRO_Q_BUSY;
    }
    if (!p->latched) {
        /* a partial stream (written < len) is not a snapshot */
        if (reason != NULL) {
            *reason = 0u;
        }
        return A2F_PRO_Q_NOTREADY;
    }
    if (crc != NULL) {
        *crc = pro_digest(p); /* frozen: post-commit writes are rejected */
    }
    if (dirty != NULL) {
        for (i = 0u; i < A2F_PRO_DIRTY_REGS; i++) {
            dirty[i] = p->dirty[i];
        }
    }
    if (reason != NULL) {
        *reason = 0u;
    }
    return A2F_PRO_Q_READY;
}

int a2f_pro_query_reducers(const a2f_proactive_t *p, uint32_t *sum,
                           uint8_t *xor8, uint32_t *nl_count,
                           uint32_t *zero_count, uint32_t *hi_count)
{
    uint32_t crc;
    uint8_t dirty[A2F_PRO_DIRTY_REGS];
    int rc = a2f_pro_query(p, &crc, dirty, NULL);

    if (rc != A2F_PRO_Q_READY) {
        return rc; /* copies nothing: no guessed results */
    }
    if (sum != NULL) {
        *sum = p->sum;
    }
    if (xor8 != NULL) {
        *xor8 = p->xor8;
    }
    if (nl_count != NULL) {
        *nl_count = p->nl_count;
    }
    if (zero_count != NULL) {
        *zero_count = p->zero_count;
    }
    if (hi_count != NULL) {
        *hi_count = p->hi_count;
    }
    return A2F_PRO_Q_READY;
}

int a2f_pro_query_line_index(const a2f_proactive_t *p,
                             a2f_pro_line_index_t *out, uint8_t *reason)
{
    uint32_t crc;
    uint8_t dirty[A2F_PRO_DIRTY_REGS];
    int rc;
    unsigned i;

    rc = a2f_pro_query(p, &crc, dirty, reason);
    if (rc != A2F_PRO_Q_READY) {
        return rc; /* copies nothing: no guessed/partial offsets */
    }
    if (p->line_unsupported) {
        if (reason != NULL) {
            *reason = A2F_PRO_LINE_F_UNSUPPORTED;
        }
        return A2F_PRO_Q_UNSUPPORTED;
    }
    if (p->line_overflow) {
        if (reason != NULL) {
            *reason = A2F_PRO_LINE_F_OVERFLOW;
        }
        return A2F_PRO_Q_OVERFLOW;
    }
    if (!p->line_complete) {
        if (reason != NULL) {
            *reason = 0u;
        }
        return A2F_PRO_Q_NOTREADY; /* fail closed: never expose pending slots */
    }
    if (out != NULL) {
        out->count = p->line_count;
        for (i = 0u; i < (unsigned)p->line_count; i++) {
            out->offset[i] = (uint16_t)p->line_lo[i] |
                             (uint16_t)(((p->line_hi >> i) & 1u) << 8);
        }
    }
    if (reason != NULL) {
        *reason = 0u;
    }
    return A2F_PRO_Q_READY;
}
