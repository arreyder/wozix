/*
 * a2fpga_reducer.c — deterministic model of the A2FPGA Proactive
 * Streaming Reducer (configurable 1/2/4 lanes). See
 * include/a2fpga_reducer.h and
 * docs/architecture/a2fpga-streaming-reducer-spec.md.
 */
#include "a2fpga_reducer.h"

#include <string.h>

#include "a2fpga_trace.h" /* a2f_crc32 */

/* ------------------------------------------------------------------ */
/* Helpers                                                             */
/* ------------------------------------------------------------------ */

static uint8_t op_valid(uint8_t op)
{
    return (op < A2F_RDC_OP__MAX) ? 1u : 0u;
}

static uint8_t is_hash_op(uint8_t op)
{
    return (op == A2F_RDC_OP_CRC32 || op == A2F_RDC_OP_FNV1A ||
            op == A2F_RDC_OP_ADLER32 || op == A2F_RDC_OP_LANES) ? 1u : 0u;
}

/* A2-1688: one configurable streaming lane step.  `st` is the running
 * 32-bit lane state; CRC32's state is the final (post-xor) form, Adler's
 * is A | B<<16. */
static uint32_t lane_init_state(uint32_t seed, uint8_t mode)
{
    return (mode == A2F_RDC_LANE_CRC32) ? (seed ^ 0xFFFFFFFFu) : seed;
}

static uint32_t lane_step(uint32_t st, uint8_t mode, uint8_t b)
{
    switch (mode) {
    case A2F_RDC_LANE_CRC32:
        return a2f_crc32(st, &b, 1u);
    case A2F_RDC_LANE_ADLER32: {
        uint32_t a = st & 0xFFFFu;
        uint32_t bb = (st >> 16) & 0xFFFFu;
        a = (a + (uint32_t)b) % 65521u;
        bb = (bb + a) % 65521u;
        return a | (bb << 16);
    }
    case A2F_RDC_LANE_XOR32:
        return st ^ (uint32_t)b;
    case A2F_RDC_LANE_FNV1A32:
        return (st ^ (uint32_t)b) * 16777619u;
    default:
        return st;
    }
}

static uint8_t lane_mode_cost(uint8_t mode)
{
    switch (mode) {
    case A2F_RDC_LANE_CRC32:   return A2F_RDC_LANE_COST_HASH;
    case A2F_RDC_LANE_ADLER32: return A2F_RDC_LANE_COST_ADLER;
    case A2F_RDC_LANE_XOR32:   return A2F_RDC_LANE_COST_SUM;
    case A2F_RDC_LANE_FNV1A32: return A2F_RDC_LANE_COST_HASH;
    default:                   return 0u;
    }
}

uint32_t a2f_reducer_lanecfg_byte_cycles(uint8_t lane_cfg, uint8_t lanes)
{
    uint8_t c0 = lane_mode_cost(A2F_RDC_LANECFG0(lane_cfg));
    uint8_t c1 = lane_mode_cost(A2F_RDC_LANECFG1(lane_cfg));
    uint8_t cost = (c0 > c1) ? c0 : c1;
    uint32_t per;
    if (cost == 0u) {
        cost = A2F_RDC_LANE_COST_SUM;
    }
    if (lanes == 0u) {
        lanes = 1u;
    }
    per = ((uint32_t)cost + (uint32_t)lanes - 1u) / (uint32_t)lanes;
    return (per < 1u) ? 1u : per;
}

uint8_t a2f_reducer_lane_cost(uint8_t op)
{
    switch (op) {
    case A2F_RDC_OP_HIST:   return A2F_RDC_LANE_COST_HIST;
    case A2F_RDC_OP_MINMAX: return A2F_RDC_LANE_COST_MINMAX;
    case A2F_RDC_OP_MATCH:  return A2F_RDC_LANE_COST_MATCH;
    case A2F_RDC_OP_ADLER32: return A2F_RDC_LANE_COST_ADLER;
    case A2F_RDC_OP_LANES:  return A2F_RDC_LANE_COST_ADLER;
    default:                return A2F_RDC_LANE_COST_SUM;
    }
}

uint8_t a2f_reducer_active_lanes(const a2f_reducer_t *r)
{
    static const uint8_t cfg[3] = { 1u, 2u, 4u };
    uint8_t lanes;
    if (r == NULL || r->lanes_cfg > 2u) {
        return 1u;
    }
    lanes = cfg[r->lanes_cfg];
    if (is_hash_op(r->op)) {
        return 1u; /* CRC/FNV are serial dependencies: lane 0 only */
    }
    return lanes;
}

uint32_t a2f_reducer_byte_cycles(uint8_t op, uint8_t lanes)
{
    uint32_t cost = a2f_reducer_lane_cost(op);
    uint32_t per;
    if (lanes == 0u) {
        lanes = 1u;
    }
    per = (cost + (uint32_t)lanes - 1u) / (uint32_t)lanes; /* ceil */
    return (per < 1u) ? 1u : per;
}

int a2f_reducer_enabled(int present, int no_offload)
{
    return (present && !no_offload) ? 1 : 0;
}

uint32_t a2f_reducer_lut_for_lanes(unsigned lanes)
{
    if (lanes == 0u) {
        return 0u;
    }
    return A2F_BUDGET_REDUCER_BASE_LUT +
           (uint32_t)lanes * A2F_BUDGET_REDUCER_LANE_LUT;
}

uint32_t a2f_reducer_ff_for_lanes(unsigned lanes)
{
    if (lanes == 0u) {
        return 0u;
    }
    return A2F_BUDGET_REDUCER_BASE_FF +
           (uint32_t)lanes * A2F_BUDGET_REDUCER_LANE_FF;
}

int a2f_reducer_budget_check(uint32_t fabric_lut, uint32_t video_lut,
                             uint32_t mb_lut, uint32_t with_bulkio,
                             unsigned reducer_lanes)
{
    a2f_budget_plan_t plan;
    memset(&plan, 0, sizeof(plan));
    plan.fabric_lut = fabric_lut;
    plan.video_lut = video_lut;
    plan.mockingboard_lut = mb_lut;
    plan.capture_lut = 0u;
    plan.bulkio_lut = with_bulkio ? A2F_BUDGET_BULKIO_LUT : 0u;
    plan.bulkio_ff = with_bulkio ? A2F_BUDGET_BULKIO_FF : 0u;
    plan.reducer_lut = a2f_reducer_lut_for_lanes(reducer_lanes);
    plan.reducer_ff = a2f_reducer_ff_for_lanes(reducer_lanes);
    return a2f_budget_plan_check(&plan);
}

/* ------------------------------------------------------------------ */
/* Init / reset                                                        */
/* ------------------------------------------------------------------ */

int a2f_reducer_init(a2f_reducer_t *r, const a2f_bulkio_bus_t *bus)
{
    if (r == NULL || bus == NULL || bus->read == NULL || bus->write == NULL) {
        return -1;
    }
    memset(r, 0, sizeof(*r));
    r->bus = bus;
    r->st = A2F_RDC_PH_IDLE;
    memset(r->mask, 0xFF, sizeof(r->mask));
    r->crc_seed = 0xFFFFFFFFu; /* fresh digest */
    r->lane_cfg = 0u;
    r->lane1_seed = 0xFFFFFFFFu;
    r->lane1_hash = 0u;
    return 0;
}

int a2f_reducer_busy(const a2f_reducer_t *r)
{
    return (r != NULL && (r->status & A2F_RDC_ST_BUSY) != 0u) ? 1 : 0;
}

/* ------------------------------------------------------------------ */
/* Descriptor / validation                                             */
/* ------------------------------------------------------------------ */

static uint16_t space_hi(uint8_t space)
{
    return (space == 2u || space == 3u) ? 0xDFFFu : A2F_BULKIO_RAM_HI;
}

static void complete_with_error(a2f_reducer_t *r, uint8_t err)
{
    r->status &= (uint8_t)~A2F_RDC_ST_BUSY;
    r->status |= A2F_RDC_PH_DONE | A2F_RDC_ST_ERR;
    r->errcode = err;
    r->st = A2F_RDC_PH_IDLE;
    r->planned_cycles = 0u;
    if (r->ctrl & A2F_RDC_CTRL_IRQ_EN) {
        r->status |= A2F_RDC_ST_IRQ;
    }
}

static void start_command(a2f_reducer_t *r)
{
    uint8_t lc = (uint8_t)((r->ctrl & A2F_RDC_CTRL_LC_EN) != 0u);
    uint8_t aux = (uint8_t)((r->ctrl & A2F_RDC_CTRL_SRC_AUX) != 0u);
    uint8_t lanes_ok = (r->lanes_cfg <= 2u) ? 1u : 0u;
    uint16_t avail;
    uint8_t i;

    /* Preserve the user's config registers; clear run state only. */
    r->status = 0u;
    r->errcode = A2F_RDC_ERR_NONE;
    r->moved = 0u;
    r->cycles = 0u;
    r->planned_cycles = 0u;
    r->pos = 0u;
    r->aborted = 0u;
    r->cur_ramrd = 0u;
    r->saved_ramrd = 0u;
    r->saved_store80 = 0u;
    r->saved_lcbnk2 = 0u;
    r->save_idx = 0u;
    r->window_len = 0u;
    memset(r->window, 0, sizeof(r->window));
    memset(r->hist, 0, sizeof(r->hist));
    memset(r->sum, 0, sizeof(r->sum));
    memset(r->min_b, 0, sizeof(r->min_b));
    memset(r->max_b, 0, sizeof(r->max_b));
    memset(r->min_idx, 0, sizeof(r->min_idx));
    memset(r->max_idx, 0, sizeof(r->max_idx));
    memset(r->match, 0, sizeof(r->match));
    memset(r->hash, 0, sizeof(r->hash));
    memset(r->min_seen, 0, sizeof(r->min_seen));
    memset(r->max_seen, 0, sizeof(r->max_seen));
    r->total_sum = 0u;
    r->total_min = 0u;
    r->total_max = 0u;
    r->total_minidx = 0u;
    r->total_maxidx = 0u;
    r->total_match = 0u;

    if (!op_valid(r->op)) {
        complete_with_error(r, A2F_RDC_ERR_OP);
        return;
    }
    if (!lanes_ok) {
        complete_with_error(r, A2F_RDC_ERR_LANES);
        return;
    }
    if (r->op == A2F_RDC_OP_MATCH &&
        (r->patlen < 1u || r->patlen > 4u)) {
        complete_with_error(r, A2F_RDC_ERR_GEOM);
        return;
    }
    if (r->len == 0u) {
        complete_with_error(r, A2F_RDC_ERR_LEN);
        return;
    }
    if (aux && lc) {
        complete_with_error(r, A2F_RDC_ERR_LC);
        return;
    }
    if (lc) {
        if (r->src < 0xD000u || r->src > 0xDFFFu) {
            complete_with_error(r, A2F_RDC_ERR_LC);
            return;
        }
    } else if (r->src >= 0xD000u && r->src <= 0xDFFFu) {
        /* an LC address without the LC_EN interlock is an LC misuse */
        complete_with_error(r, A2F_RDC_ERR_LC);
        return;
    } else if (r->src < A2F_BULKIO_RAM_LO || r->src > A2F_BULKIO_RAM_HI) {
        complete_with_error(r, A2F_RDC_ERR_RANGE);
        return;
    }
    r->src_space = lc ? 3u : (aux ? 1u : 0u);
    r->eff = r->len;
    avail = (uint16_t)(space_hi(r->src_space) - r->src + 1u);
    if (r->eff > avail) {
        r->eff = avail;
        r->status |= A2F_RDC_ST_CLAMP;
    }
    if (r->eff == 0u) {
        complete_with_error(r, A2F_RDC_ERR_RANGE);
        return;
    }

    /* Reset the hash seed for the serial ops.  The CRC_SEED register holds
     * the pre-final-xor running state (default 0xFFFFFFFF = fresh);
     * a2f_crc32's seed argument is that state xored with 0xFFFFFFFF. */
    if (r->op == A2F_RDC_OP_CRC32) {
        r->hash[0] = r->crc_seed ^ 0xFFFFFFFFu;
    } else if (r->op == A2F_RDC_OP_FNV1A) {
        r->hash[0] = 0x811C9DC5u;
    } else if (r->op == A2F_RDC_OP_ADLER32) {
        r->hash[0] = r->crc_seed; /* A | B<<16 (1 = fresh) */
    } else if (r->op == A2F_RDC_OP_LANES) {
        r->hash[0] = lane_init_state(r->crc_seed,
                                     A2F_RDC_LANECFG0(r->lane_cfg));
        r->lane1_hash = lane_init_state(r->lane1_seed,
                                        A2F_RDC_LANECFG1(r->lane_cfg));
    }
    /* Unused lanes stay zero (the merge reads only active lanes). */

    r->status |= A2F_RDC_ST_BUSY;
    r->st = A2F_RDC_PH_PRE;
    r->pre = A2F_RDC_T_CMD;
    (void)i;
}

/* ------------------------------------------------------------------ */
/* Byte processing                                                     */
/* ------------------------------------------------------------------ */

static uint8_t masked_match(const uint8_t *window, const uint8_t *pat,
                            const uint8_t *mask, uint8_t patlen)
{
    uint8_t k;
    for (k = 0u; k < patlen; k++) {
        /* window[3] is the newest byte; pattern byte k sits at
         * window[4 - patlen + k]. */
        uint8_t w = window[4u - (size_t)patlen + k];
        if ((uint8_t)(w & mask[k]) != (uint8_t)(pat[k] & mask[k])) {
            return 0u;
        }
    }
    return 1u;
}

static void rdc_byte(a2f_reducer_t *r, uint8_t b)
{
    uint8_t lanes = a2f_reducer_active_lanes(r);
    uint8_t lane = (uint8_t)(r->pos % lanes);
    uint32_t idx = r->pos;

    r->pos++;
    r->moved++;

    switch (r->op) {
    case A2F_RDC_OP_HIST:
        if (r->hist[lane][b] < 0xFFFFu) {
            r->hist[lane][b]++;
        }
        break;
    case A2F_RDC_OP_SUM32:
        r->sum[lane] += b;
        break;
    case A2F_RDC_OP_MINMAX:
        if (!r->min_seen[lane] || b < r->min_b[lane]) {
            r->min_seen[lane] = 1u;
            r->min_b[lane] = b;
            r->min_idx[lane] = idx;
        }
        if (!r->max_seen[lane] || b > r->max_b[lane]) {
            r->max_seen[lane] = 1u;
            r->max_b[lane] = b;
            r->max_idx[lane] = idx;
        }
        break;
    case A2F_RDC_OP_MATCH:
        r->window[0] = r->window[1];
        r->window[1] = r->window[2];
        r->window[2] = r->window[3];
        r->window[3] = b;
        if (r->window_len < 4u) {
            r->window_len++;
        }
        if (r->pos >= r->patlen &&
            masked_match(r->window, r->pat, r->mask, r->patlen)) {
            uint32_t start = r->pos - r->patlen;
            r->match[start % lanes]++;
        }
        break;
    case A2F_RDC_OP_CRC32:
        r->hash[0] = a2f_crc32(r->hash[0], &b, 1u);
        break;
    case A2F_RDC_OP_FNV1A:
        r->hash[0] = (r->hash[0] ^ b) * 16777619u;
        break;
    case A2F_RDC_OP_ADLER32:
        r->hash[0] = lane_step(r->hash[0], A2F_RDC_LANE_ADLER32, b);
        break;
    case A2F_RDC_OP_LANES:
        r->hash[0] = lane_step(r->hash[0], A2F_RDC_LANECFG0(r->lane_cfg), b);
        r->lane1_hash = lane_step(r->lane1_hash,
                                  A2F_RDC_LANECFG1(r->lane_cfg), b);
        break;
    default:
        break;
    }
}

static void merge_totals(a2f_reducer_t *r)
{
    uint8_t lanes = a2f_reducer_active_lanes(r);
    uint8_t lane;
    uint8_t have_min = 0u;
    uint8_t have_max = 0u;

    r->total_sum = 0u;
    r->total_match = 0u;
    for (lane = 0u; lane < lanes; lane++) {
        r->total_sum += r->sum[lane];
        r->total_match += r->match[lane];
        if (r->min_seen[lane]) {
            if (!have_min || r->min_b[lane] < r->total_min ||
                (r->min_b[lane] == r->total_min &&
                 r->min_idx[lane] < r->total_minidx)) {
                r->total_min = r->min_b[lane];
                r->total_minidx = r->min_idx[lane];
                have_min = 1u;
            }
        }
        if (r->max_seen[lane]) {
            if (!have_max || r->max_b[lane] > r->total_max ||
                (r->max_b[lane] == r->total_max &&
                 r->max_idx[lane] < r->total_maxidx)) {
                r->total_max = r->max_b[lane];
                r->total_maxidx = r->max_idx[lane];
                have_max = 1u;
            }
        }
    }
}

/* ------------------------------------------------------------------ */
/* Cycle plan + state machine                                          */
/* ------------------------------------------------------------------ */

static uint32_t plan_cycles(const a2f_reducer_t *r)
{
    uint32_t c;
    uint8_t lanes = a2f_reducer_active_lanes(r);
    uint32_t per = (r->op == A2F_RDC_OP_LANES)
        ? a2f_reducer_lanecfg_byte_cycles(r->lane_cfg, lanes)
        : a2f_reducer_byte_cycles(r->op, lanes);
    uint32_t remaining = r->eff;
    uint32_t pos = 0u;
    int lc = (r->src_space == 2u || r->src_space == 3u);

    c = A2F_RDC_T_CMD + A2F_RDC_T_STATUS_SAVE + 1u; /* pre + save + 80STORE */
    if (lc) {
        c += 1u; /* RDLCBNK2 status read */
    }
    /* One RAMRD switch when the incoming state is not the stream space. */
    if (!lc && (uint8_t)(r->src_space == 1u) != r->saved_ramrd) {
        c += A2F_RDC_T_SWITCH;
    }
    while (remaining > 0u) {
        uint32_t b = (remaining > A2F_RDC_BURST_BYTES) ? A2F_RDC_BURST_BYTES
                                                       : remaining;
        c += A2F_RDC_T_BURST + b * per;
        remaining -= b;
    }
    (void)pos;
    /* Restore. */
    if (!lc && (uint8_t)(r->src_space == 1u) != r->saved_ramrd) {
        c += A2F_RDC_T_SWITCH;
    }
    if (r->saved_store80) {
        c += A2F_RDC_T_SWITCH;
    }
    c += A2F_RDC_T_DONE;
    return c;
}

uint32_t a2f_reducer_predict(const a2f_reducer_t *r)
{
    return (r != NULL) ? r->planned_cycles : 0u;
}

static void switch_write(const a2f_reducer_t *r, uint16_t addr)
{
    r->bus->write(r->bus->ctx, addr, 0u);
}

static uint8_t status_read(const a2f_reducer_t *r, uint16_t addr)
{
    return r->bus->read(r->bus->ctx, addr);
}

int a2f_reducer_cycle(a2f_reducer_t *r)
{
    if (r == NULL) {
        return 0;
    }
    if ((r->status & A2F_RDC_ST_BUSY) == 0u) {
        return 0;
    }
    if (r->st == A2F_RDC_PH_RESTORE) {
        int need = (r->cur_ramrd != r->saved_ramrd) || r->saved_store80;
        if (!need) {
            r->st = A2F_RDC_PH_DONE;
            r->done_left = A2F_RDC_T_DONE;
        }
    }
    r->cycles++;

    switch (r->st) {
    case A2F_RDC_PH_PRE:
        if (r->pre > 0u) {
            r->pre--;
        }
        if (r->pre == 0u) {
            r->st = A2F_RDC_PH_SAVE;
            r->save_idx = 0u;
        }
        break;

    case A2F_RDC_PH_SAVE: {
        /* 0: RDRAMRD, 1: RD80STORE, 2 (LC): RDLCBNK2 */
        int lc = (r->src_space == 2u || r->src_space == 3u);
        if (r->save_idx == 0u) {
            uint8_t v = status_read(r, A2F_BULKIO_SW_RDRAMRD);
            r->saved_ramrd = (uint8_t)((v & 0x80u) ? 1u : 0u);
            r->cur_ramrd = r->saved_ramrd;
        } else if (r->save_idx == 1u) {
            uint8_t v = status_read(r, A2F_BULKIO_SW_RD80STORE);
            r->saved_store80 = (uint8_t)((v & 0x80u) ? 1u : 0u);
        } else {
            uint8_t v = status_read(r, A2F_BULKIO_SW_RDLCBNK2);
            r->saved_lcbnk2 = (uint8_t)((v & 0x80u) ? 1u : 0u);
            /* LC bank 1 is the only bank the model exposes here; a bank
             * mismatch is refused before any byte is read. */
            if (r->saved_lcbnk2 != 0u) {
                complete_with_error(r, A2F_RDC_ERR_LC);
                return 1;
            }
        }
        r->save_idx++;
        if (r->save_idx >= (uint8_t)(lc ? 3u : 2u)) {
            r->st = A2F_RDC_PH_CLEAR80;
        }
        break;
    }

    case A2F_RDC_PH_CLEAR80:
        switch_write(r, A2F_BULKIO_SW_80STORE_OFF);
        r->planned_cycles = plan_cycles(r);
        if (r->src_space != 2u && r->src_space != 3u &&
            (uint8_t)(r->src_space == 1u) != r->cur_ramrd) {
            r->st = A2F_RDC_PH_SWITCH;
        } else if (r->aborted || r->eff == 0u) {
            r->st = A2F_RDC_PH_RESTORE;
        } else {
            r->st = A2F_RDC_PH_BURST;
            r->burst_left = A2F_RDC_T_BURST;
        }
        break;

    case A2F_RDC_PH_SWITCH:
        switch_write(r, (r->src_space == 1u) ? A2F_BULKIO_SW_RAMRD_ON
                                             : A2F_BULKIO_SW_RAMRD_OFF);
        r->cur_ramrd = (uint8_t)(r->src_space == 1u);
        if (r->aborted || r->eff == 0u) {
            r->st = A2F_RDC_PH_RESTORE;
        } else {
            r->st = A2F_RDC_PH_BURST;
            r->burst_left = A2F_RDC_T_BURST;
        }
        break;

    case A2F_RDC_PH_BURST: {
        uint32_t remaining = (uint32_t)r->eff - r->pos;
        uint32_t b = (remaining > A2F_RDC_BURST_BYTES) ? A2F_RDC_BURST_BYTES
                                                       : remaining;
        if (r->burst_left > 0u) {
            r->burst_left--;
        }
        if (r->burst_left == 0u) {
            r->burst_reads = (uint16_t)b;
            r->burst_idle = 0u;
            r->st = A2F_RDC_PH_READ;
        }
        break;
    }

    case A2F_RDC_PH_READ: {
        uint32_t per = a2f_reducer_byte_cycles(
            r->op, a2f_reducer_active_lanes(r));
        if (r->burst_idle > 0u) {
            r->burst_idle--; /* lane stage still busy with the last byte */
        } else if (r->burst_reads > 0u) {
            uint16_t addr;
            if (r->src_space == 2u || r->src_space == 3u) {
                addr = (uint16_t)(r->src + r->pos);
            } else {
                addr = (uint16_t)(r->src + r->pos);
            }
            rdc_byte(r, r->bus->read(r->bus->ctx, addr));
            r->burst_reads--;
            r->burst_idle = (uint16_t)(per - 1u);
        }
        if (r->burst_reads == 0u && r->burst_idle == 0u) {
            if (r->pos >= r->eff) {
                r->st = A2F_RDC_PH_RESTORE;
            } else {
                r->st = A2F_RDC_PH_BURST;
                r->burst_left = A2F_RDC_T_BURST;
            }
        }
        break;
    }

    case A2F_RDC_PH_RESTORE:
        if (r->cur_ramrd != r->saved_ramrd) {
            switch_write(r, r->saved_ramrd ? A2F_BULKIO_SW_RAMRD_ON
                                           : A2F_BULKIO_SW_RAMRD_OFF);
            r->cur_ramrd = r->saved_ramrd;
        } else if (r->saved_store80) {
            switch_write(r, A2F_BULKIO_SW_80STORE_ON);
            r->saved_store80 = 0u;
        }
        break;

    case A2F_RDC_PH_DONE:
        if (r->done_left > 0u) {
            r->done_left--;
        }
        if (r->done_left == 0u) {
            merge_totals(r);
            r->last_cycles = r->cycles;
            r->status = (uint8_t)(r->status & (uint8_t)~A2F_RDC_ST_BUSY);
            r->status |= A2F_RDC_ST_DONE;
            if (r->aborted) {
                r->status |= A2F_RDC_ST_ABORTED;
            }
            if (r->ctrl & A2F_RDC_CTRL_IRQ_EN) {
                r->status |= A2F_RDC_ST_IRQ;
            }
            r->st = A2F_RDC_PH_IDLE;
            return 0;
        }
        break;

    default:
        r->st = A2F_RDC_PH_DONE;
        r->done_left = 0u;
        break;
    }
    return (r->status & A2F_RDC_ST_BUSY) ? 1 : 0;
}

uint32_t a2f_reducer_run(a2f_reducer_t *r)
{
    uint32_t guard = 0u;
    if (r == NULL) {
        return 0u;
    }
    while ((r->status & A2F_RDC_ST_BUSY) != 0u) {
        a2f_reducer_cycle(r);
        if (++guard > 0x4000000u) {
            break;
        }
    }
    return r->cycles;
}

/* ------------------------------------------------------------------ */
/* Indexed register file                                               */
/* ------------------------------------------------------------------ */

static uint8_t rd32(const uint32_t *v, uint8_t idx, uint8_t base)
{
    return (uint8_t)((*v >> (8u * (idx - base))) & 0xFFu);
}

static void rdc_reg_write(a2f_reducer_t *r, uint8_t idx, uint8_t v)
{
    if (idx == A2F_RDC_REG_IRQ_ACK) {
        if (v & 1u) {
            r->status = (uint8_t)(r->status & (uint8_t)~A2F_RDC_ST_IRQ);
        }
        return;
    }
    if (r->status & A2F_RDC_ST_BUSY) {
        if (idx == A2F_RDC_REG_CTRL && (v & A2F_RDC_CTRL_ABORT)) {
            r->aborted = 1u;
            r->st = A2F_RDC_PH_RESTORE;
        }
        return; /* descriptor locked while BUSY */
    }
    if (idx >= A2F_RDC_REG_CRC_SEED && idx <= A2F_RDC_REG_CRC_SEED_3) {
        uint8_t k = (uint8_t)(idx - A2F_RDC_REG_CRC_SEED);
        r->crc_seed = (r->crc_seed & ~(0xFFu << (8u * k))) |
                      ((uint32_t)v << (8u * k));
        return;
    }
    if (idx >= A2F_RDC_REG_LANE1_SEED && idx <= A2F_RDC_REG_LANE1_SEED_3) {
        uint8_t k = (uint8_t)(idx - A2F_RDC_REG_LANE1_SEED);
        r->lane1_seed = (r->lane1_seed & ~(0xFFu << (8u * k))) |
                        ((uint32_t)v << (8u * k));
        return;
    }
    if (idx == A2F_RDC_REG_LANECFG) {
        r->lane_cfg = v;
        return;
    }
    if (idx == A2F_RDC_REG_ID || idx == A2F_RDC_REG_VER ||
        idx == A2F_RDC_REG_CAPS || idx == A2F_RDC_REG_STATUS ||
        idx == A2F_RDC_REG_ERRCODE || idx == A2F_RDC_REG_MOVED_LO ||
        idx == A2F_RDC_REG_MOVED_HI || idx >= A2F_RDC_REG_LANE_SUM) {
        return; /* read-only */
    }
    switch (idx) {
    case A2F_RDC_REG_CTRL:
        r->ctrl = (uint8_t)(v & 0x1Fu);
        if (v & A2F_RDC_CTRL_START) {
            start_command(r);
        }
        break;
    case A2F_RDC_REG_OP:
        r->op = v;
        break;
    case A2F_RDC_REG_LANES:
        r->lanes_cfg = v;
        break;
    case A2F_RDC_REG_SRC_LO:
        r->src = (uint16_t)((r->src & 0xFF00u) | v);
        break;
    case A2F_RDC_REG_SRC_HI:
        r->src = (uint16_t)((r->src & 0x00FFu) | ((uint16_t)v << 8));
        break;
    case A2F_RDC_REG_LEN_LO:
        r->len = (uint16_t)((r->len & 0xFF00u) | v);
        break;
    case A2F_RDC_REG_LEN_HI:
        r->len = (uint16_t)((r->len & 0x00FFu) | ((uint16_t)v << 8));
        break;
    case A2F_RDC_REG_PATLEN:
        r->patlen = v;
        break;
    case A2F_RDC_REG_PAT0: r->pat[0] = v; break;
    case A2F_RDC_REG_PAT1: r->pat[1] = v; break;
    case A2F_RDC_REG_PAT2: r->pat[2] = v; break;
    case A2F_RDC_REG_PAT3: r->pat[3] = v; break;
    case A2F_RDC_REG_MASK0: r->mask[0] = v; break;
    case A2F_RDC_REG_MASK1: r->mask[1] = v; break;
    case A2F_RDC_REG_MASK2: r->mask[2] = v; break;
    case A2F_RDC_REG_MASK3: r->mask[3] = v; break;
    case A2F_RDC_REG_LANE_SEL:
        r->lane_sel = (uint8_t)(v & 0x03u);
        break;
    case A2F_RDC_REG_HIST_IDX:
        r->hist_idx = v;
        break;
    default:
        break;
    }
}

static uint8_t rdc_lane_idx(const a2f_reducer_t *r)
{
    uint8_t active = a2f_reducer_active_lanes(r);
    uint8_t sel = r->lane_sel;
    if (active == 0u) {
        active = 1u;
    }
    if (sel >= active) {
        sel = 0u;
    }
    return sel;
}

static void rdc_reg_read(const a2f_reducer_t *r, uint8_t idx, uint8_t *out)
{
    uint8_t lane = rdc_lane_idx(r);
    static const uint8_t caps = A2F_RDC_CAP_HIST | A2F_RDC_CAP_SUM32 |
                                A2F_RDC_CAP_MINMAX | A2F_RDC_CAP_MATCH |
                                A2F_RDC_CAP_CRC32 | A2F_RDC_CAP_FNV1A |
                                A2F_RDC_CAP_SEED | A2F_RDC_CAP_LANES;

    if (idx == A2F_RDC_REG_ID) {
        *out = A2F_RDC_ID;
    } else if (idx == A2F_RDC_REG_VER) {
        *out = A2F_RDC_VER;
    } else if (idx == A2F_RDC_REG_CAPS) {
        *out = caps;
    } else if (idx == A2F_RDC_REG_CAPS2) {
        *out = A2F_RDC_CAP2_ALL;
    } else if (idx == A2F_RDC_REG_STATUS) {
        uint8_t active = a2f_reducer_active_lanes(r);
        uint8_t code = (active == 4u) ? 2u : (active == 2u ? 1u : 0u);
        *out = (uint8_t)(r->status | (uint8_t)(code << 4));
    } else if (idx == A2F_RDC_REG_ERRCODE) {
        *out = r->errcode;
    } else if (idx == A2F_RDC_REG_MOVED_LO) {
        *out = (uint8_t)(r->moved & 0xFFu);
    } else if (idx == A2F_RDC_REG_MOVED_HI) {
        *out = (uint8_t)(r->moved >> 8);
    } else if (idx >= A2F_RDC_REG_CRC_SEED && idx <= A2F_RDC_REG_CRC_SEED_3) {
        *out = rd32(&r->crc_seed, idx, A2F_RDC_REG_CRC_SEED);
    } else if (idx >= A2F_RDC_REG_LANE1_SEED && idx <= A2F_RDC_REG_LANE1_SEED_3) {
        *out = rd32(&r->lane1_seed, idx, A2F_RDC_REG_LANE1_SEED);
    } else if (idx >= A2F_RDC_REG_LANE1_HASH && idx <= A2F_RDC_REG_LANE1_HASH_3) {
        *out = rd32(&r->lane1_hash, idx, A2F_RDC_REG_LANE1_HASH);
    } else if (idx == A2F_RDC_REG_HIST_LO) {
        *out = (uint8_t)(r->hist[lane][r->hist_idx] & 0xFFu);
    } else if (idx == A2F_RDC_REG_HIST_HI) {
        *out = (uint8_t)(r->hist[lane][r->hist_idx] >> 8);
    } else if (idx >= A2F_RDC_REG_LANE_SUM && idx < A2F_RDC_REG_LANE_MIN) {
        *out = rd32(&r->sum[lane], idx, A2F_RDC_REG_LANE_SUM);
    } else if (idx == A2F_RDC_REG_LANE_MIN) {
        *out = r->min_b[lane];
    } else if (idx == A2F_RDC_REG_LANE_MAX) {
        *out = r->max_b[lane];
    } else if (idx >= A2F_RDC_REG_LANE_MINIDX &&
               idx < A2F_RDC_REG_LANE_MAXIDX) {
        *out = rd32(&r->min_idx[lane], idx, A2F_RDC_REG_LANE_MINIDX);
    } else if (idx >= A2F_RDC_REG_LANE_MAXIDX &&
               idx < A2F_RDC_REG_LANE_MATCH) {
        *out = rd32(&r->max_idx[lane], idx, A2F_RDC_REG_LANE_MAXIDX);
    } else if (idx >= A2F_RDC_REG_LANE_MATCH &&
               idx < A2F_RDC_REG_LANE_HASH) {
        *out = rd32(&r->match[lane], idx, A2F_RDC_REG_LANE_MATCH);
    } else if (idx >= A2F_RDC_REG_LANE_HASH &&
               idx < A2F_RDC_REG_TOTAL_SUM) {
        *out = rd32(&r->hash[0], idx, A2F_RDC_REG_LANE_HASH);
    } else if (idx >= A2F_RDC_REG_TOTAL_SUM &&
               idx < A2F_RDC_REG_TOTAL_MIN) {
        *out = rd32(&r->total_sum, idx, A2F_RDC_REG_TOTAL_SUM);
    } else if (idx == A2F_RDC_REG_TOTAL_MIN) {
        *out = r->total_min;
    } else if (idx == A2F_RDC_REG_TOTAL_MAX) {
        *out = r->total_max;
    } else if (idx >= A2F_RDC_REG_TOTAL_MINIDX &&
               idx < A2F_RDC_REG_TOTAL_MAXIDX) {
        *out = rd32(&r->total_minidx, idx, A2F_RDC_REG_TOTAL_MINIDX);
    } else if (idx >= A2F_RDC_REG_TOTAL_MAXIDX &&
               idx < A2F_RDC_REG_TOTAL_MATCH) {
        *out = rd32(&r->total_maxidx, idx, A2F_RDC_REG_TOTAL_MAXIDX);
    } else if (idx >= A2F_RDC_REG_TOTAL_MATCH &&
               idx <= A2F_RDC_REG_TOTAL_MATCH + 3u) {
        *out = rd32(&r->total_match, idx, A2F_RDC_REG_TOTAL_MATCH);
    } else {
        *out = 0u;
    }
}

/* ------------------------------------------------------------------ */
/* Side port                                                           */
/* ------------------------------------------------------------------ */

int a2f_reducer_port_write(a2f_reducer_t *r, uint8_t ext_off, uint8_t v)
{
    if (r == NULL) {
        return -1;
    }
    if (ext_off == A2F_RDC_EXT_IDX) {
        r->ext_idx = (uint8_t)(v & A2F_RDC_IDX_MASK);
        r->ext_auto = (uint8_t)((v & A2F_RDC_IDX_AUTO) ? 1u : 0u);
    } else if (ext_off == A2F_RDC_EXT_DATA) {
        rdc_reg_write(r, r->ext_idx, v);
        if (r->ext_auto) {
            r->ext_idx = (uint8_t)((r->ext_idx + 1u) & A2F_RDC_IDX_MASK);
        }
    } else {
        return 0; /* reserved / status: writes ignored */
    }
    return 0;
}

int a2f_reducer_port_read(a2f_reducer_t *r, uint8_t ext_off,
                          uint8_t *out)
{
    if (r == NULL || out == NULL) {
        return -1;
    }
    if (ext_off == A2F_RDC_EXT_IDX) {
        *out = A2F_RDC_ID;
    } else if (ext_off == A2F_RDC_EXT_DATA) {
        rdc_reg_read(r, r->ext_idx, out);
        if (r->ext_auto) {
            r->ext_idx = (uint8_t)((r->ext_idx + 1u) & A2F_RDC_IDX_MASK);
        }
    } else if (ext_off == A2F_RDC_EXT_STAT) {
        *out = r->status;
    } else {
        *out = 0u;
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* Software oracles                                                    */
/* ------------------------------------------------------------------ */

static uint8_t sw_match(const uint8_t *buf, uint16_t len, uint32_t p,
                        const uint8_t *pat, const uint8_t *mask,
                        uint8_t patlen)
{
    uint8_t k;
    if (p + (uint32_t)patlen > (uint32_t)len) {
        return 0u;
    }
    for (k = 0u; k < patlen; k++) {
        uint8_t b = buf[p + k];
        if ((uint8_t)(b & mask[k]) != (uint8_t)(pat[k] & mask[k])) {
            return 0u;
        }
    }
    return 1u;
}

void a2f_reducer_sw_lane_run(uint8_t op, const uint8_t *buf, uint16_t len,
                             uint8_t lane, uint8_t lanes,
                             const uint8_t pat[4], const uint8_t mask[4],
                             uint8_t patlen, a2f_reducer_result_t *out)
{
    uint32_t p;
    uint8_t have_min = 0u;
    uint8_t have_max = 0u;

    memset(out, 0, sizeof(*out));
    if (lanes == 0u) {
        lanes = 1u;
    }
    if (op == A2F_RDC_OP_CRC32) {
        out->crc = 0u;
    } else if (op == A2F_RDC_OP_FNV1A) {
        out->fnv = 0x811C9DC5u;
    } else if (op == A2F_RDC_OP_ADLER32) {
        out->adler = 1u; /* A = 1, B = 0 */
    }
    for (p = 0u; p < (uint32_t)len; p++) {
        if ((uint8_t)(p % lanes) != lane) {
            continue;
        }
        {
            uint8_t b = buf[p];
            switch (op) {
            case A2F_RDC_OP_HIST:
                if (out->hist[b] < 0xFFFFu) {
                    out->hist[b]++;
                }
                break;
            case A2F_RDC_OP_SUM32:
                out->sum += b;
                break;
            case A2F_RDC_OP_MINMAX:
                if (!have_min || b < out->min) {
                    out->min = b;
                    out->min_idx = p;
                    have_min = 1u;
                }
                if (!have_max || b > out->max) {
                    out->max = b;
                    out->max_idx = p;
                    have_max = 1u;
                }
                break;
            case A2F_RDC_OP_MATCH:
                if (sw_match(buf, len, p, pat, mask, patlen)) {
                    out->match++;
                }
                break;
            case A2F_RDC_OP_CRC32:
                out->crc = a2f_crc32(out->crc, &b, 1u);
                break;
            case A2F_RDC_OP_FNV1A:
                out->fnv = (out->fnv ^ b) * 16777619u;
                break;
            case A2F_RDC_OP_ADLER32:
                out->adler = lane_step(out->adler, A2F_RDC_LANE_ADLER32, b);
                break;
            default:
                break;
            }
        }
    }
}

void a2f_reducer_sw_lanes_run(uint8_t lane_cfg, const uint8_t *buf,
                              uint16_t len, uint32_t seed0, uint32_t seed1,
                              uint32_t *out0, uint32_t *out1)
{
    uint8_t m0 = A2F_RDC_LANECFG0(lane_cfg);
    uint8_t m1 = A2F_RDC_LANECFG1(lane_cfg);
    uint32_t s0 = lane_init_state(seed0, m0);
    uint32_t s1 = lane_init_state(seed1, m1);
    uint32_t p;

    for (p = 0u; p < (uint32_t)len; p++) {
        s0 = lane_step(s0, m0, buf[p]);
        s1 = lane_step(s1, m1, buf[p]);
    }
    if (out0 != 0) {
        *out0 = s0;
    }
    if (out1 != 0) {
        *out1 = s1;
    }
}

void a2f_reducer_sw_run(uint8_t op, const uint8_t *buf, uint16_t len,
                        const uint8_t pat[4], const uint8_t mask[4],
                        uint8_t patlen, a2f_reducer_result_t *out)
{
    /* The whole-stream result is the single-lane oracle over the stream. */
    a2f_reducer_sw_lane_run(op, buf, len, 0u, 1u, pat, mask, patlen, out);
}
