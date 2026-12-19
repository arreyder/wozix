/*
 * a2fpga_bulkio.c — deterministic model of the A2FPGA slot-4 bulk-I/O /
 * DMA engine. See include/a2fpga_bulkio.h and
 * docs/architecture/a2fpga-bulkio-spec.md. No dynamic allocation, no
 * host-dependent behavior: every cycle count comes from the named grid
 * and every byte path is exercised through the caller's bus callbacks.
 */
#include "a2fpga_bulkio.h"

#include <string.h>

/* ------------------------------------------------------------------ */
/* Helpers                                                             */
/* ------------------------------------------------------------------ */

static uint16_t text_addr(uint16_t base, uint8_t row, uint8_t c)
{
    return (uint16_t)(base + (uint16_t)(row & 7u) * 0x0080u +
                      (uint16_t)(row >> 3) * A2F_BULKIO_SCROLL_ROW_STRIDE +
                      c);
}

uint16_t a2f_bulkio_text_addr(uint16_t base, uint8_t row, uint8_t c)
{
    return text_addr(base, row, c);
}

static int is_lc_space(uint8_t sp)
{
    return sp == 2u || sp == 3u;
}

static int is_aux_space(uint8_t sp)
{
    return sp == 1u;
}

static uint8_t ram_bit_of_space(uint8_t sp)
{
    return is_aux_space(sp) ? 1u : 0u;
}

/* One bus write for the engine's switch choreography. */
static void switch_write(const a2f_bulkio_t *b, uint16_t addr)
{
    b->bus->write(b->bus->ctx, addr, 0u);
}

static uint8_t status_read(const a2f_bulkio_t *b, uint16_t addr)
{
    return b->bus->read(b->bus->ctx, addr);
}

/* ------------------------------------------------------------------ */
/* Init / reset                                                        */
/* ------------------------------------------------------------------ */

int a2f_bulkio_init(a2f_bulkio_t *b, const a2f_bulkio_bus_t *bus)
{
    if (b == NULL || bus == NULL || bus->read == NULL || bus->write == NULL) {
        return -1;
    }
    memset(b, 0, sizeof(*b));
    b->bus = bus;
    b->st = A2F_BULKIO_ST_IDLE;
    return 0;
}

/* ------------------------------------------------------------------ */
/* Transfer plan                                                       */
/* ------------------------------------------------------------------ */

typedef struct {
    int      rd;
    uint8_t  rd_space;
    uint16_t rd_addr;
    int      wr;
    uint8_t  wr_space;
    uint16_t wr_addr;
} bulk_op_t;

/* Derive byte operation `i` of the validated command. */
static void op_derive(const a2f_bulkio_t *b, uint32_t i, bulk_op_t *op)
{
    op->rd = 0;
    op->wr = 0;
    op->rd_space = 0u;
    op->wr_space = 0u;
    op->rd_addr = 0u;
    op->wr_addr = 0u;

    if (b->cls == A2F_BULK_OP_COPY) {
        uint32_t j = i;
        if (b->reverse) {
            j = (uint32_t)b->eff - 1u - i;
        }
        op->rd = 1;
        op->rd_space = b->src_space;
        op->rd_addr = (uint16_t)(b->src + j);
        op->wr = 1;
        op->wr_space = b->dst_space;
        op->wr_addr = (uint16_t)(b->dst + j);
        return;
    }
    if (b->cls == A2F_BULK_OP_FILL) {
        op->wr = 1;
        op->wr_space = b->dst_space;
        op->wr_addr = (uint16_t)(b->dst + i);
        return;
    }
    /* scroll: interleaved Main/Aux //e text geometry */
    {
        uint16_t base = (b->mode & A2F_BULK_MODE_PAGE2)
                            ? A2F_BULKIO_SCROLL_PAGE2
                            : A2F_BULKIO_SCROLL_PAGE1;
        uint32_t move_ops = (uint32_t)(A2F_BULKIO_SCROLL_ROWS - 1u) *
                            A2F_BULKIO_SCROLL_ROW_BYTES * 2u;
        uint32_t row;
        uint32_t rem;
        uint8_t bank;
        uint8_t c;
        if (i < move_ops) {
            row = i / (A2F_BULKIO_SCROLL_ROW_BYTES * 2u);
            rem = i % (A2F_BULKIO_SCROLL_ROW_BYTES * 2u);
        } else {
            row = A2F_BULKIO_SCROLL_ROWS - 1u;
            rem = i - move_ops;
        }
        bank = (rem >= A2F_BULKIO_SCROLL_ROW_BYTES) ? 1u : 0u;
        c = (uint8_t)(rem % A2F_BULKIO_SCROLL_ROW_BYTES);
        op->wr = 1;
        op->wr_space = bank;
        op->wr_addr = text_addr(base, (uint8_t)row, c);
        if (i < move_ops) {
            op->rd = 1;
            op->rd_space = bank;
            op->rd_addr = text_addr(base, (uint8_t)(row + 1u), c);
        }
    }
}

/* Exact engine cycle count for the current validated command. Mirrors
 * the cycle() state machine action for action; the tests assert that the
 * executed total equals this prediction. */
static uint32_t plan_cycles(const a2f_bulkio_t *b)
{
    uint32_t c = A2F_BULKIO_T_CMD + A2F_BULKIO_T_STATUS_SAVE + 1u;
    uint8_t cur_rd = b->saved_ramrd;
    uint8_t cur_wr = b->saved_ramwrt;
    uint32_t i;

    if (is_lc_space(b->src_space) || is_lc_space(b->dst_space)) {
        c += 1u; /* RDRLCBNK2 status read */
    }
    for (i = 0u; i < b->op_total; i++) {
        bulk_op_t op;
        if (i % A2F_BULKIO_BURST_BYTES == 0u) {
            c += A2F_BULKIO_T_BURST;
        }
        op_derive(b, i, &op);
        if (op.rd) {
            if (!is_lc_space(op.rd_space)) {
                uint8_t want = ram_bit_of_space(op.rd_space);
                if (want != cur_rd) {
                    c += A2F_BULKIO_T_SWITCH;
                    cur_rd = want;
                }
            }
            c += A2F_BULKIO_T_READ;
        }
        if (op.wr) {
            if (!is_lc_space(op.wr_space)) {
                uint8_t want = ram_bit_of_space(op.wr_space);
                if (want != cur_wr) {
                    c += A2F_BULKIO_T_SWITCH;
                    cur_wr = want;
                }
            }
            c += (b->cls == A2F_BULK_OP_FILL) ? A2F_BULKIO_T_FILL
                                              : A2F_BULKIO_T_WRITE;
        }
    }
    if (cur_rd != b->saved_ramrd) {
        c += A2F_BULKIO_T_SWITCH;
    }
    if (cur_wr != b->saved_ramwrt) {
        c += A2F_BULKIO_T_SWITCH;
    }
    if (b->saved_store80) {
        c += A2F_BULKIO_T_SWITCH;
    }
    c += A2F_BULKIO_T_DONE;
    return c;
}

uint32_t a2f_bulkio_predict(const a2f_bulkio_t *b)
{
    return (b != NULL) ? b->planned_cycles : 0u;
}

/* ------------------------------------------------------------------ */
/* START validation                                                    */
/* ------------------------------------------------------------------ */

/* Resolve an operand to a space. Returns 0xFF and sets *err on failure. */
static uint8_t resolve_operand(uint8_t aux_bit, uint8_t lc_bit,
                               uint8_t lc_bank2, uint8_t lc_en,
                               uint16_t addr, uint8_t *err)
{
    if (aux_bit && lc_bit) {
        *err = A2F_BULK_ERR_MODE;
        return 0xFFu;
    }
    if (lc_bit) {
        if (!lc_en) {
            *err = A2F_BULK_ERR_LC;
            return 0xFFu;
        }
        if (addr < 0xD000u || addr > 0xDFFFu) {
            *err = A2F_BULK_ERR_LC;
            return 0xFFu;
        }
        return lc_bank2 ? 3u : 2u;
    }
    if (addr < A2F_BULKIO_RAM_LO || addr > A2F_BULKIO_RAM_HI) {
        *err = A2F_BULK_ERR_RANGE;
        return 0xFFu;
    }
    return aux_bit ? 1u : 0u;
}

static uint16_t space_hi(uint8_t sp)
{
    return is_lc_space(sp) ? 0xDFFFu : A2F_BULKIO_RAM_HI;
}

/* Refuse the command: DONE|ERR visible immediately, no bytes moved, no
 * switch touched, BUSY cleared. Any CLAMP/OVL evidence already set
 * stays set. */
static void complete_with_error(a2f_bulkio_t *b, uint8_t err)
{
    b->status &= (uint8_t)~A2F_BULK_ST_BUSY;
    b->status |= A2F_BULK_ST_DONE | A2F_BULK_ST_ERR;
    b->errcode = err;
    b->st = A2F_BULKIO_ST_IDLE;
    b->eff = 0u;
    b->op_total = 0u;
    b->planned_cycles = 0u;
    if (b->ctrl & A2F_BULK_CTRL_IRQ_EN) {
        b->status |= A2F_BULK_ST_IRQ;
    }
}

static void start_command(a2f_bulkio_t *b)
{
    uint8_t op = (uint8_t)(b->mode & A2F_BULK_OP_MASK);
    uint8_t err = A2F_BULK_ERR_NONE;
    uint16_t eff;

    b->status = 0u;
    b->errcode = A2F_BULK_ERR_NONE;
    b->moved = 0u;
    b->cycles = 0u;
    b->aborted = 0u;
    b->op_index = 0u;
    b->cur_ramrd = 0u;
    b->cur_ramwrt = 0u;
    b->saved_ramrd = 0u;
    b->saved_ramwrt = 0u;
    b->saved_store80 = 0u;
    b->saved_lcbnk2 = 0u;
    b->eff = 0u;
    b->op_total = 0u;
    b->planned_cycles = 0u;
    b->reverse = 0u;
    b->have_val = 0u;

    if (op == 3u) {
        complete_with_error(b, A2F_BULK_ERR_MODE);
        return;
    }
    if (op != A2F_BULK_OP_SCROLL && (b->mode & A2F_BULK_MODE_PAGE2)) {
        complete_with_error(b, A2F_BULK_ERR_MODE);
        return;
    }
    b->cls = op;

    if (op == A2F_BULK_OP_SCROLL) {
        uint8_t row = b->row;
        uint8_t stride = b->stride;
        if ((b->mode & (A2F_BULK_SRC_LC | A2F_BULK_DST_LC)) != 0u) {
            complete_with_error(b, A2F_BULK_ERR_MODE);
            return;
        }
        if (!(row == 0u || row == A2F_BULKIO_SCROLL_ROWS - 1u)) {
            complete_with_error(b, A2F_BULK_ERR_GEOM);
            return;
        }
        if (!(stride == 0u || stride == A2F_BULKIO_SCROLL_ROW_BYTES)) {
            complete_with_error(b, A2F_BULK_ERR_GEOM);
            return;
        }
        b->src_space = 0u;
        b->dst_space = 1u;
        eff = (uint16_t)(A2F_BULKIO_SCROLL_ROWS *
                         A2F_BULKIO_SCROLL_ROW_BYTES * 2u);
        b->eff = eff;
        b->op_total = eff;
    } else {
        uint8_t src_space;
        uint8_t dst_space;
        uint16_t avail;

        if (b->len == 0u) {
            complete_with_error(b, A2F_BULK_ERR_LEN);
            return;
        }
        eff = b->len;
        src_space = (op == A2F_BULK_OP_FILL)
                        ? 0u /* the source is don't-care for a fill */
                        : resolve_operand(
                              (uint8_t)((b->mode & A2F_BULK_SRC_AUX) != 0u),
                              (uint8_t)((b->mode & A2F_BULK_SRC_LC) != 0u),
                              (uint8_t)((b->mode & A2F_BULK_LC_BANK2) != 0u),
                              (uint8_t)((b->ctrl & A2F_BULK_CTRL_LC_EN) != 0u),
                              b->src, &err);
        if (err != A2F_BULK_ERR_NONE) {
            complete_with_error(b, err);
            return;
        }
        dst_space = resolve_operand((uint8_t)((b->mode & A2F_BULK_DST_AUX) != 0u),
                                    (uint8_t)((b->mode & A2F_BULK_DST_LC) != 0u),
                                    (uint8_t)((b->mode & A2F_BULK_LC_BANK2) != 0u),
                                    (uint8_t)((b->ctrl & A2F_BULK_CTRL_LC_EN) != 0u),
                                    b->dst, &err);
        if (err != A2F_BULK_ERR_NONE) {
            complete_with_error(b, err);
            return;
        }
        if (op == A2F_BULK_OP_COPY) {
            avail = (uint16_t)(space_hi(src_space) - b->src + 1u);
            if (eff > avail) {
                eff = avail;
            }
        }
        avail = (uint16_t)(space_hi(dst_space) - b->dst + 1u);
        if (eff > avail) {
            eff = avail;
        }
        if (eff == 0u) {
            complete_with_error(b, A2F_BULK_ERR_RANGE);
            return;
        }
        if (eff < b->len) {
            b->status |= A2F_BULK_ST_CLAMP;
        }
        if (op == A2F_BULK_OP_COPY && src_space == dst_space) {
            uint16_t s_hi = (uint16_t)(b->src + eff - 1u);
            uint16_t d_hi = (uint16_t)(b->dst + eff - 1u);
            if (b->src <= d_hi && b->dst <= s_hi) {
                if (!(b->ctrl & A2F_BULK_CTRL_OVL_SAFE)) {
                    b->status |= A2F_BULK_ST_OVL;
                    complete_with_error(b, A2F_BULK_ERR_OVL);
                    return;
                }
                if (b->dst > b->src) {
                    b->reverse = 1u;
                }
            }
        }
        b->src_space = src_space;
        b->dst_space = dst_space;
        b->eff = eff;
        b->op_total = eff;
    }

    b->status |= A2F_BULK_ST_BUSY;
    b->st = A2F_BULKIO_ST_PRE;
    b->pre = A2F_BULKIO_T_CMD;
    b->save_idx = 0u;
}

/* ------------------------------------------------------------------ */
/* Register access                                                     */
/* ------------------------------------------------------------------ */

int a2f_bulkio_write(a2f_bulkio_t *b, uint8_t reg, uint8_t value)
{
    if (b == NULL || reg >= A2F_BULKIO_REGS) {
        return -1;
    }
    if (reg >= A2F_BULK_REG_RESV0) {
        return 0; /* reserved: ignored */
    }
    if (reg == A2F_BULK_REG_IRQ_ACK) {
        if (value & 1u) {
            b->status = (uint8_t)(b->status & (uint8_t)~A2F_BULK_ST_IRQ);
        }
        return 0;
    }
    if (b->status & A2F_BULK_ST_BUSY) {
        if (reg == A2F_BULK_REG_CTRL && (value & A2F_BULK_CTRL_ABORT)) {
            b->aborted = 1u;
            b->st = A2F_BULKIO_ST_RESTORE;
        }
        return 0; /* the descriptor is locked while BUSY */
    }
    switch (reg) {
    case A2F_BULK_REG_CTRL:
        b->ctrl = (uint8_t)(value & (uint8_t)~A2F_BULK_CTRL_RSVD);
        if (value & A2F_BULK_CTRL_START) {
            start_command(b);
        }
        break;
    case A2F_BULK_REG_SRC_LO:
        b->src = (uint16_t)((b->src & 0xFF00u) | value);
        break;
    case A2F_BULK_REG_SRC_HI:
        b->src = (uint16_t)((b->src & 0x00FFu) | ((uint16_t)value << 8));
        break;
    case A2F_BULK_REG_DST_LO:
        b->dst = (uint16_t)((b->dst & 0xFF00u) | value);
        break;
    case A2F_BULK_REG_DST_HI:
        b->dst = (uint16_t)((b->dst & 0x00FFu) | ((uint16_t)value << 8));
        break;
    case A2F_BULK_REG_LEN_LO:
        b->len = (uint16_t)((b->len & 0xFF00u) | value);
        break;
    case A2F_BULK_REG_LEN_HI:
        b->len = (uint16_t)((b->len & 0x00FFu) | ((uint16_t)value << 8));
        break;
    case A2F_BULK_REG_PAT:
        b->pat = value;
        break;
    case A2F_BULK_REG_MODE:
        b->mode = value;
        break;
    case A2F_BULK_REG_ROW:
        b->row = value;
        break;
    case A2F_BULK_REG_STRIDE:
        b->stride = value;
        break;
    default:
        break;
    }
    return 0;
}

int a2f_bulkio_read(const a2f_bulkio_t *b, uint8_t reg, uint8_t *out)
{
    if (b == NULL || out == NULL || reg >= A2F_BULKIO_REGS) {
        return -1;
    }
    switch (reg) {
    case A2F_BULK_REG_CTRL:
        *out = b->status;
        break;
    case A2F_BULK_REG_SRC_LO:
        *out = A2F_BULKIO_ID;
        break;
    case A2F_BULK_REG_SRC_HI:
        *out = A2F_BULKIO_VER;
        break;
    case A2F_BULK_REG_DST_LO:
        *out = A2F_BULKIO_CAP_ALL;
        break;
    case A2F_BULK_REG_DST_HI:
        *out = (uint8_t)(b->moved & 0xFFu);
        break;
    case A2F_BULK_REG_LEN_LO:
        *out = (uint8_t)(b->moved >> 8);
        break;
    case A2F_BULK_REG_LEN_HI:
        *out = b->errcode;
        break;
    case A2F_BULK_REG_MODE:
        *out = b->mode;
        break;
    case A2F_BULK_REG_ROW:
        *out = b->row;
        break;
    case A2F_BULK_REG_STRIDE:
        *out = b->stride;
        break;
    case A2F_BULK_REG_IRQ_ACK:
        *out = (uint8_t)((b->status & A2F_BULK_ST_IRQ) ? 1u : 0u);
        break;
    default:
        *out = 0u;
        break;
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* Engine cycle state machine                                          */
/* ------------------------------------------------------------------ */

/* Choose the next state for the current op (one action per cycle). */
static void begin_op(a2f_bulkio_t *b)
{
    bulk_op_t op;
    op_derive(b, b->op_index, &op);
    if (op.rd) {
        if (!is_lc_space(op.rd_space) &&
            ram_bit_of_space(op.rd_space) != (uint8_t)b->cur_ramrd) {
            b->st = A2F_BULKIO_ST_SW_R;
        } else {
            b->st = A2F_BULKIO_ST_READ;
        }
    } else if (!is_lc_space(op.wr_space) &&
               ram_bit_of_space(op.wr_space) != (uint8_t)b->cur_ramwrt) {
        b->st = A2F_BULKIO_ST_SW_W;
    } else {
        b->st = A2F_BULKIO_ST_WRITE;
    }
}

static int restore_pending(const a2f_bulkio_t *b)
{
    return (b->cur_ramrd != b->saved_ramrd) ||
           (b->cur_ramwrt != b->saved_ramwrt) || b->saved_store80;
}

int a2f_bulkio_cycle(a2f_bulkio_t *b)
{
    if (b == NULL) {
        return 0;
    }
    if ((b->status & A2F_BULK_ST_BUSY) == 0u) {
        return 0;
    }
    /* State transitions that carry no bus action do not consume a
     * cycle -- the plan counts actions, not jumps. */
    if (b->st == A2F_BULKIO_ST_RESTORE && !restore_pending(b)) {
        b->st = A2F_BULKIO_ST_DONE;
        b->done_left = A2F_BULKIO_T_DONE;
    }
    b->cycles++;

    switch (b->st) {
    case A2F_BULKIO_ST_PRE:
        if (b->pre > 0u) {
            b->pre--;
        }
        if (b->pre == 0u) {
            b->st = A2F_BULKIO_ST_SAVE;
            b->save_idx = 0u;
        }
        break;

    case A2F_BULKIO_ST_SAVE: {
        static const uint16_t regs[4] = {
            A2F_BULKIO_SW_RDRAMRD, A2F_BULKIO_SW_RDRAMWRT,
            A2F_BULKIO_SW_RD80STORE, A2F_BULKIO_SW_RDLCBNK2
        };
        int lc = is_lc_space(b->src_space) || is_lc_space(b->dst_space);
        uint8_t v = status_read(b, regs[b->save_idx]);
        if (b->save_idx == 0u) {
            b->saved_ramrd = (uint8_t)((v & 0x80u) ? 1u : 0u);
            b->cur_ramrd = b->saved_ramrd;
        } else if (b->save_idx == 1u) {
            b->saved_ramwrt = (uint8_t)((v & 0x80u) ? 1u : 0u);
            b->cur_ramwrt = b->saved_ramwrt;
        } else if (b->save_idx == 2u) {
            b->saved_store80 = (uint8_t)((v & 0x80u) ? 1u : 0u);
        } else {
            b->saved_lcbnk2 = (uint8_t)((v & 0x80u) ? 1u : 0u);
            if (lc) {
                uint8_t want = (b->mode & A2F_BULK_LC_BANK2) ? 1u : 0u;
                if (want != b->saved_lcbnk2) {
                    complete_with_error(b, A2F_BULK_ERR_LC);
                    return 1;
                }
            }
        }
        b->save_idx++;
        if (b->save_idx >= (uint8_t)(lc ? 4u : 3u)) {
            b->st = A2F_BULKIO_ST_CLEAR80;
        }
        break;
    }

    case A2F_BULKIO_ST_CLEAR80:
        switch_write(b, A2F_BULKIO_SW_80STORE_OFF);
        if (b->aborted || b->op_total == 0u) {
            b->st = A2F_BULKIO_ST_RESTORE;
        } else {
            b->planned_cycles = plan_cycles(b);
            b->st = A2F_BULKIO_ST_BURST;
            b->burst_left = A2F_BULKIO_T_BURST;
        }
        break;

    case A2F_BULKIO_ST_BURST:
        if (b->burst_left > 0u) {
            b->burst_left--;
        }
        if (b->burst_left == 0u) {
            begin_op(b);
        }
        break;

    case A2F_BULKIO_ST_SW_R: {
        bulk_op_t op;
        op_derive(b, b->op_index, &op);
        if (is_aux_space(op.rd_space)) {
            switch_write(b, A2F_BULKIO_SW_RAMRD_ON);
            b->cur_ramrd = 1u;
        } else {
            switch_write(b, A2F_BULKIO_SW_RAMRD_OFF);
            b->cur_ramrd = 0u;
        }
        b->st = A2F_BULKIO_ST_READ;
        break;
    }

    case A2F_BULKIO_ST_READ: {
        bulk_op_t op;
        op_derive(b, b->op_index, &op);
        b->pending_val = b->bus->read(b->bus->ctx, op.rd_addr);
        b->have_val = 1u;
        if (!is_lc_space(op.wr_space) &&
            ram_bit_of_space(op.wr_space) != (uint8_t)b->cur_ramwrt) {
            b->st = A2F_BULKIO_ST_SW_W;
        } else {
            b->st = A2F_BULKIO_ST_WRITE;
        }
        break;
    }

    case A2F_BULKIO_ST_SW_W: {
        bulk_op_t op;
        op_derive(b, b->op_index, &op);
        if (is_aux_space(op.wr_space)) {
            switch_write(b, A2F_BULKIO_SW_RAMWRT_ON);
            b->cur_ramwrt = 1u;
        } else {
            switch_write(b, A2F_BULKIO_SW_RAMWRT_OFF);
            b->cur_ramwrt = 0u;
        }
        b->st = A2F_BULKIO_ST_WRITE;
        break;
    }

    case A2F_BULKIO_ST_WRITE: {
        bulk_op_t op;
        uint8_t v;
        op_derive(b, b->op_index, &op);
        v = op.rd ? b->pending_val : b->pat;
        b->bus->write(b->bus->ctx, op.wr_addr, v);
        b->moved++;
        b->have_val = 0u;
        b->op_index++;
        if (b->aborted || b->op_index >= b->op_total) {
            b->st = A2F_BULKIO_ST_RESTORE;
        } else if (b->op_index % A2F_BULKIO_BURST_BYTES == 0u) {
            b->st = A2F_BULKIO_ST_BURST;
            b->burst_left = A2F_BULKIO_T_BURST;
        } else {
            begin_op(b);
        }
        break;
    }

    case A2F_BULKIO_ST_RESTORE:
        if (b->cur_ramrd != b->saved_ramrd) {
            switch_write(b, b->saved_ramrd ? A2F_BULKIO_SW_RAMRD_ON
                                           : A2F_BULKIO_SW_RAMRD_OFF);
            b->cur_ramrd = b->saved_ramrd;
        } else if (b->cur_ramwrt != b->saved_ramwrt) {
            switch_write(b, b->saved_ramwrt ? A2F_BULKIO_SW_RAMWRT_ON
                                            : A2F_BULKIO_SW_RAMWRT_OFF);
            b->cur_ramwrt = b->saved_ramwrt;
        } else if (b->saved_store80) {
            switch_write(b, A2F_BULKIO_SW_80STORE_ON);
            b->saved_store80 = 0u; /* restored once */
        }
        break;

    case A2F_BULKIO_ST_DONE:
        if (b->done_left > 0u) {
            b->done_left--;
        }
        if (b->done_left == 0u) {
            b->last_cycles = b->cycles;
            b->status = (uint8_t)(b->status & (uint8_t)~A2F_BULK_ST_BUSY);
            b->status |= A2F_BULK_ST_DONE;
            if (b->aborted) {
                b->status |= A2F_BULK_ST_ABORTED;
            }
            if (b->ctrl & A2F_BULK_CTRL_IRQ_EN) {
                b->status |= A2F_BULK_ST_IRQ;
            }
            b->st = A2F_BULKIO_ST_IDLE;
            return 0;
        }
        break;

    default:
        b->st = A2F_BULKIO_ST_DONE;
        b->done_left = 0u;
        break;
    }
    return (b->status & A2F_BULK_ST_BUSY) ? 1 : 0;
}

uint32_t a2f_bulkio_run(a2f_bulkio_t *b)
{
    uint32_t guard = 0u;
    if (b == NULL) {
        return 0u;
    }
    while ((b->status & A2F_BULK_ST_BUSY) != 0u) {
        a2f_bulkio_cycle(b);
        if (++guard > 0x2000000u) {
            break; /* 32 Mi cycles: cannot happen with 64 KiB commands */
        }
    }
    return b->cycles;
}

/* ------------------------------------------------------------------ */
/* Discovery / policy                                                  */
/* ------------------------------------------------------------------ */

int a2f_bulkio_enabled(int present, int no_offload)
{
    return (present && !no_offload) ? 1 : 0;
}

int a2f_bulkio_wait_region_ok(uint16_t lo, uint16_t hi)
{
    return (hi >= lo && lo >= 0xD000u) ? 1 : 0;
}

int a2f_budget_plan_check(const a2f_budget_plan_t *plan)
{
    uint32_t total;
    if (plan == NULL || plan->fabric_lut == 0u) {
        return 0;
    }
    total = plan->video_lut + plan->mockingboard_lut + plan->capture_lut +
            plan->bulkio_lut + plan->reducer_lut;
    return (total <= plan->fabric_lut) ? 1 : 0;
}

/* ------------------------------------------------------------------ */
/* Software fallback oracle                                            */
/* ------------------------------------------------------------------ */

static uint8_t *space_ptr(uint8_t space, uint8_t *main_ram, uint8_t *aux_ram,
                          uint8_t *lc1, uint8_t *lc2)
{
    switch (space) {
    case 0u: return main_ram;
    case 1u: return aux_ram;
    case 2u: return lc1;
    case 3u: return lc2;
    default: return NULL;
    }
}

static uint16_t space_base(uint8_t space)
{
    return is_lc_space(space) ? 0xD000u : 0x0000u;
}

size_t a2f_bulkio_sw_copy(uint8_t *main_ram, uint8_t *aux_ram,
                          uint8_t *lc1, uint8_t *lc2,
                          uint16_t src, uint8_t src_aux, uint8_t src_lc,
                          uint16_t dst, uint8_t dst_aux, uint8_t dst_lc,
                          uint16_t len, uint8_t lc_bank2, uint8_t ovl_safe)
{
    uint8_t ssp = src_lc ? (lc_bank2 ? 3u : 2u) : (src_aux ? 1u : 0u);
    uint8_t dsp = dst_lc ? (lc_bank2 ? 3u : 2u) : (dst_aux ? 1u : 0u);
    uint8_t *sp = space_ptr(ssp, main_ram, aux_ram, lc1, lc2);
    uint8_t *dp = space_ptr(dsp, main_ram, aux_ram, lc1, lc2);
    uint16_t sbase = space_base(ssp);
    uint16_t dbase = space_base(dsp);
    uint16_t hi;
    size_t i;

    if (sp == NULL || dp == NULL) {
        return 0u;
    }
    hi = space_hi(ssp);
    if (len > (uint16_t)(hi - src + 1u)) {
        len = (uint16_t)(hi - src + 1u);
    }
    hi = space_hi(dsp);
    if (len > (uint16_t)(hi - dst + 1u)) {
        len = (uint16_t)(hi - dst + 1u);
    }
    if (len == 0u) {
        return 0u;
    }
    if (sp == dp && ovl_safe && dst > src &&
        dst <= (uint16_t)(src + len - 1u)) {
        for (i = len; i > 0u; i--) {
            dp[(size_t)(dbase ? dst - dbase : dst) + i - 1u] =
                sp[(size_t)(sbase ? src - sbase : src) + i - 1u];
        }
    } else {
        for (i = 0u; i < len; i++) {
            dp[(size_t)(dbase ? dst - dbase : dst) + i] =
                sp[(size_t)(sbase ? src - sbase : src) + i];
        }
    }
    return len;
}

size_t a2f_bulkio_sw_fill(uint8_t *main_ram, uint8_t *aux_ram,
                          uint8_t *lc1, uint8_t *lc2,
                          uint16_t dst, uint8_t dst_aux, uint8_t dst_lc,
                          uint16_t len, uint8_t lc_bank2, uint8_t pat)
{
    uint8_t space = dst_lc ? (lc_bank2 ? 3u : 2u) : (dst_aux ? 1u : 0u);
    uint8_t *dp = space_ptr(space, main_ram, aux_ram, lc1, lc2);
    uint16_t dbase = space_base(space);
    uint16_t hi;
    size_t i;

    if (dp == NULL) {
        return 0u;
    }
    hi = space_hi(space);
    if (len > (uint16_t)(hi - dst + 1u)) {
        len = (uint16_t)(hi - dst + 1u);
    }
    for (i = 0u; i < len; i++) {
        dp[(size_t)(dbase ? dst - dbase : dst) + i] = pat;
    }
    return len;
}

size_t a2f_bulkio_sw_scroll(uint8_t *main_ram, uint8_t *aux_ram,
                            uint16_t base, uint8_t pat)
{
    uint8_t *banks[2];
    uint8_t row;
    uint8_t c;
    size_t moved = 0u;

    if (main_ram == NULL || aux_ram == NULL) {
        return 0u;
    }
    if (base != A2F_BULKIO_SCROLL_PAGE1 && base != A2F_BULKIO_SCROLL_PAGE2) {
        return 0u;
    }
    banks[0] = main_ram;
    banks[1] = aux_ram;

    for (row = 0u; row < A2F_BULKIO_SCROLL_ROWS - 1u; row++) {
        for (c = 0u; c < A2F_BULKIO_SCROLL_ROW_BYTES; c++) {
            uint16_t s = text_addr(base, (uint8_t)(row + 1u), c);
            uint16_t d = text_addr(base, row, c);
            banks[0][d] = banks[0][s];
            banks[1][d] = banks[1][s];
            moved += 2u;
        }
    }
    for (c = 0u; c < A2F_BULKIO_SCROLL_ROW_BYTES; c++) {
        uint16_t d = text_addr(base, A2F_BULKIO_SCROLL_ROWS - 1u, c);
        banks[0][d] = pat;
        banks[1][d] = pat;
        moved += 2u;
    }
    return moved;
}
