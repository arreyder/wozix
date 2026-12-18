/*
 * bench_reducer_ab.c — matched cycle-accurate A/B for the A2FPGA
 * Proactive Streaming Reducer (A2-1656).
 *
 *   65C02 software: 32-bit sum, byte-frequency count (MATCH patlen 1),
 *   line count (MATCH '\n'), min/max, and a byte-table CRC32 over a
 *   stream in Main RAM -- hand-assembled, run on the vendored vrEmu6502.
 *
 *   FPGA reducer: a real 65C02 driver programs the indexed side-port
 *   ($C0CC/$C0CD), polls STATUS through the port, and bursts the result
 *   back; the model engine streams the same window with 1/2/4 lanes.
 *
 * Both sides must produce bit-identical results (each also checked
 * against the C oracle); the table reports wall cycles, speedup and the
 * affine break-even per op and lane configuration. Deterministic, and
 * `--a2emu65 PATH` cross-checks a software case against the tool.
 */
#define _POSIX_C_SOURCE 200809L

#include "bench_harness.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "a2fpga_reducer.h"

/* ------------------------------------------------------------------ */
/* Reducer bench cells                                                 */
/* ------------------------------------------------------------------ */

#define CELL_SUM   0xE7A0u /* 4 bytes */
#define CELL_CNT   0xE7A4u /* 4 */
#define CELL_MIN   0xE7A8u
#define CELL_MAX   0xE7A9u
#define CELL_CRC   0xE7AAu /* 4 */

#define DP_OP      0xE7B0u
#define DP_LANES   0xE7B1u
#define DP_PATLEN  0xE7B2u
#define DP_PAT     0xE7B3u /* 4 */
#define DP_CTRL    0xE7B7u
#define DP_RDIDX   0xE7B8u
#define DP_RDN     0xE7B9u
#define DP_OUT     0xE7BAu /* 8 */

#define CRC_T0 0x0C00u
#define CRC_T1 0x0D00u
#define CRC_T2 0x0E00u
#define CRC_T3 0x0F00u

/* ------------------------------------------------------------------ */
/* Reducer device binding                                              */
/* ------------------------------------------------------------------ */

static a2f_reducer_t g_rdc;

static int rwin_read(bh_dev_t *d, uint8_t off, uint8_t *out)
{
    if (off >= A2F_RDC_EXT_IDX) {
        return a2f_reducer_port_read((a2f_reducer_t *)d->ctx, off, out);
    }
    *out = 0u;
    return 0;
}

static int rwin_write(bh_dev_t *d, uint8_t off, uint8_t val)
{
    if (off >= A2F_RDC_EXT_IDX) {
        return a2f_reducer_port_write((a2f_reducer_t *)d->ctx, off, val);
    }
    return 0;
}

static int rbusy(bh_dev_t *d)
{
    return a2f_reducer_busy((a2f_reducer_t *)d->ctx);
}

static void rtick(bh_dev_t *d)
{
    a2f_reducer_cycle((a2f_reducer_t *)d->ctx);
}

static bh_dev_t g_rdc_dev = { rwin_read, rwin_write, NULL, NULL, rbusy, rtick, &g_rdc };

static void bench_mem_init(void)
{
    mem_init();
    a2f_reducer_init(&g_rdc, &B.bus);
    g_rdc_dev.ctx = &g_rdc;
}

/* ------------------------------------------------------------------ */
/* 65C02 software routines (shared prologue + page loop shape)         */
/* ------------------------------------------------------------------ */

enum {
    L_SKIP = 0, L_DONE, L_LOOP, L_LOAD, L_NEXT, L_SK1, L_SK2, L_POLL,
    L_RD, L_FIN
};

/* Y = first-piece length (1..255), `pages` extra 256-byte pieces,
 * PROC = source pointer. Patches `load+1/+2` from PROC - first. */
static void emit_prologue(asmt *a, uint16_t base, uint16_t proc,
                          uint16_t pages, uint16_t first)
{
    a_imm(a, 0xC0, 0x00);
    a_branch(a, 0xD0, L_SKIP, base);
    a_abs(a, 0xCE, pages);
    a_branch(a, 0x30, L_DONE, base);
    a_lbl(a, L_SKIP, base);
    a_raw(a, 0x98); /* TYA */
    a_imm(a, 0x49, 0xFF);
    a_raw(a, 0x1A); /* INC A */
    a_abs(a, 0x8D, first);
    a_abs(a, 0xAD, proc);
    a_raw(a, 0x38);
    a_abs(a, 0xED, first); /* SBC abs */
    a_absl(a, 0x8D, L_LOAD, 1, base);
    a_abs(a, 0xAD, (uint16_t)(proc + 1u));
    a_imm(a, 0xE9, 0x00);
    a_absl(a, 0x8D, L_LOAD, 2, base);
}

static void emit_epilogue(asmt *a, uint16_t base, uint16_t pages,
                          int with_rts)
{
    a_raw(a, 0xE8); /* INX */
    a_branch(a, 0xD0, L_LOOP, base);
    a_absl(a, 0xEE, L_LOAD, 2, base); /* INC load+2 */
    a_abs(a, 0xCE, pages);
    a_branch(a, 0x10, L_LOOP, base);
    a_lbl(a, L_DONE, base);
    if (with_rts) {
        a_raw(a, 0x60);
    }
}

static int emit_sum32(asmt *a, uint16_t base, uint16_t proc, uint16_t pages,
                      uint16_t first, uint16_t sum)
{
    a_init(a);
    emit_prologue(a, base, proc, pages, first);
    a_imm(a, 0xA9, 0x00);
    a_abs(a, 0x8D, sum);
    a_abs(a, 0x8D, (uint16_t)(sum + 1u));
    a_abs(a, 0x8D, (uint16_t)(sum + 2u));
    a_abs(a, 0x8D, (uint16_t)(sum + 3u));
    a_abs(a, 0xAE, first); /* LDX abs */
    a_lbl(a, L_LOOP, base);
    a_lbl(a, L_LOAD, base);
    a_raw(a, 0xBD); /* LDA $FFFF,X */
    a_raw(a, 0xFF);
    a_raw(a, 0xFF);
    a_raw(a, 0x18); /* CLC */
    a_abs(a, 0x6D, sum); /* ADC abs */
    a_abs(a, 0x8D, sum);
    a_branch(a, 0x90, L_NEXT, base); /* BCC */
    a_abs(a, 0xEE, (uint16_t)(sum + 1u));
    a_branch(a, 0xD0, L_NEXT, base);
    a_abs(a, 0xEE, (uint16_t)(sum + 2u));
    a_branch(a, 0xD0, L_NEXT, base);
    a_abs(a, 0xEE, (uint16_t)(sum + 3u));
    a_lbl(a, L_NEXT, base);
    emit_epilogue(a, base, pages, 1);
    return a_finish(a);
}

/* Count bytes equal to CELL_PAT (frequency / MATCH patlen 1). */
static int emit_freq(asmt *a, uint16_t base, uint16_t proc, uint16_t pages,
                     uint16_t first, uint16_t cnt, uint16_t pat)
{
    a_init(a);
    emit_prologue(a, base, proc, pages, first);
    a_imm(a, 0xA9, 0x00);
    a_abs(a, 0x8D, cnt);
    a_abs(a, 0x8D, (uint16_t)(cnt + 1u));
    a_abs(a, 0x8D, (uint16_t)(cnt + 2u));
    a_abs(a, 0x8D, (uint16_t)(cnt + 3u));
    a_abs(a, 0xAE, first);
    a_lbl(a, L_LOOP, base);
    a_lbl(a, L_LOAD, base);
    a_raw(a, 0xBD);
    a_raw(a, 0xFF);
    a_raw(a, 0xFF);
    a_abs(a, 0xCD, pat); /* CMP abs */
    a_branch(a, 0xD0, L_NEXT, base);
    a_abs(a, 0xEE, cnt);
    a_branch(a, 0xD0, L_NEXT, base);
    a_abs(a, 0xEE, (uint16_t)(cnt + 1u));
    a_branch(a, 0xD0, L_NEXT, base);
    a_abs(a, 0xEE, (uint16_t)(cnt + 2u));
    a_branch(a, 0xD0, L_NEXT, base);
    a_abs(a, 0xEE, (uint16_t)(cnt + 3u));
    a_lbl(a, L_NEXT, base);
    emit_epilogue(a, base, pages, 1);
    return a_finish(a);
}

static int emit_minmax(asmt *a, uint16_t base, uint16_t proc, uint16_t pages,
                       uint16_t first, uint16_t min_c, uint16_t max_c)
{
    a_init(a);
    emit_prologue(a, base, proc, pages, first);
    a_imm(a, 0xA9, 0xFF);
    a_abs(a, 0x8D, min_c);
    a_imm(a, 0xA9, 0x00);
    a_abs(a, 0x8D, max_c);
    a_abs(a, 0xAE, first);
    a_lbl(a, L_LOOP, base);
    a_lbl(a, L_LOAD, base);
    a_raw(a, 0xBD);
    a_raw(a, 0xFF);
    a_raw(a, 0xFF);
    a_abs(a, 0xCD, min_c);        /* CMP min */
    a_branch(a, 0xB0, L_SK1, base); /* BCS sk1 */
    a_abs(a, 0x8D, min_c);        /* STA min */
    a_lbl(a, L_SK1, base);
    a_abs(a, 0xCD, max_c);
    a_branch(a, 0x90, L_SK2, base); /* BCC sk2 */
    a_abs(a, 0x8D, max_c);
    a_lbl(a, L_SK2, base);
    emit_epilogue(a, base, pages, 1);
    return a_finish(a);
}

/* Byte-table CRC32 (table at CRC_T0..T3, generated by the harness). */
static int emit_crc32(asmt *a, uint16_t base, uint16_t proc, uint16_t pages,
                      uint16_t first, uint16_t crc)
{
    a_init(a);
    emit_prologue(a, base, proc, pages, first);
    a_imm(a, 0xA9, 0xFF);
    a_abs(a, 0x8D, crc);
    a_abs(a, 0x8D, (uint16_t)(crc + 1u));
    a_abs(a, 0x8D, (uint16_t)(crc + 2u));
    a_abs(a, 0x8D, (uint16_t)(crc + 3u));
    a_abs(a, 0xAE, first);
    a_lbl(a, L_LOOP, base);
    a_lbl(a, L_LOAD, base);
    a_raw(a, 0xBD); /* LDA $FFFF,X */
    a_raw(a, 0xFF);
    a_raw(a, 0xFF);
    a_abs(a, 0x4D, crc); /* EOR abs */
    a_raw(a, 0xA8);      /* TAY */
    a_abs(a, 0xB9, CRC_T0); /* LDA abs,Y */
    a_abs(a, 0x4D, (uint16_t)(crc + 1u));
    a_abs(a, 0x8D, crc);
    a_abs(a, 0xB9, CRC_T1);
    a_abs(a, 0x4D, (uint16_t)(crc + 2u));
    a_abs(a, 0x8D, (uint16_t)(crc + 1u));
    a_abs(a, 0xB9, CRC_T2);
    a_abs(a, 0x4D, (uint16_t)(crc + 3u));
    a_abs(a, 0x8D, (uint16_t)(crc + 2u));
    a_abs(a, 0xB9, CRC_T3);
    a_abs(a, 0x8D, (uint16_t)(crc + 3u));
    emit_epilogue(a, base, pages, 0);
    /* final xor */
    a_abs(a, 0xAD, crc);
    a_imm(a, 0x49, 0xFF);
    a_abs(a, 0x8D, crc);
    a_abs(a, 0xAD, (uint16_t)(crc + 1u));
    a_imm(a, 0x49, 0xFF);
    a_abs(a, 0x8D, (uint16_t)(crc + 1u));
    a_abs(a, 0xAD, (uint16_t)(crc + 2u));
    a_imm(a, 0x49, 0xFF);
    a_abs(a, 0x8D, (uint16_t)(crc + 2u));
    a_abs(a, 0xAD, (uint16_t)(crc + 3u));
    a_imm(a, 0x49, 0xFF);
    a_abs(a, 0x8D, (uint16_t)(crc + 3u));
    a_raw(a, 0x60);
    return a_finish(a);
}

/* ------------------------------------------------------------------ */
/* Reducer MMIO driver                                                 */
/* ------------------------------------------------------------------ */

static void emit_port_pair(asmt *a, uint8_t idx, uint16_t cell)
{
    a_imm(a, 0xA9, idx);
    a_abs(a, 0x8D, A2F_BULKIO_BASE + A2F_RDC_EXT_IDX);
    a_abs(a, 0xAD, cell);
    a_abs(a, 0x8D, A2F_BULKIO_BASE + A2F_RDC_EXT_DATA);
}

/* Program the descriptor from the DP_* cells, START, poll STATUS through
 * the port, then burst-read DP_RDN bytes from DP_RDIDX into DP_OUT. */
static int emit_rdc_driver(asmt *a, uint16_t base, int with_pattern)
{
    a_init(a);
    emit_port_pair(a, A2F_RDC_REG_OP, DP_OP);
    emit_port_pair(a, A2F_RDC_REG_LANES, DP_LANES);
    emit_port_pair(a, A2F_RDC_REG_SRC_LO, CELL_SRC);
    emit_port_pair(a, A2F_RDC_REG_SRC_HI, (uint16_t)(CELL_SRC + 1u));
    emit_port_pair(a, A2F_RDC_REG_LEN_LO, CELL_LEN);
    emit_port_pair(a, A2F_RDC_REG_LEN_HI, (uint16_t)(CELL_LEN + 1u));
    if (with_pattern) {
        emit_port_pair(a, A2F_RDC_REG_PATLEN, DP_PATLEN);
        emit_port_pair(a, A2F_RDC_REG_PAT0, DP_PAT);
    }
    /* CTRL | START */
    a_imm(a, 0xA9, A2F_RDC_REG_CTRL);
    a_abs(a, 0x8D, A2F_BULKIO_BASE + A2F_RDC_EXT_IDX);
    a_abs(a, 0xAD, DP_CTRL);
    a_imm(a, 0x09, A2F_RDC_CTRL_START);
    a_abs(a, 0x8D, A2F_BULKIO_BASE + A2F_RDC_EXT_DATA);
    /* poll BUSY through the indexed port */
    a_lbl(a, L_POLL, base);
    a_imm(a, 0xA9, A2F_RDC_REG_STATUS);
    a_abs(a, 0x8D, A2F_BULKIO_BASE + A2F_RDC_EXT_IDX);
    a_abs(a, 0xAD, A2F_BULKIO_BASE + A2F_RDC_EXT_DATA);
    a_imm(a, 0x29, A2F_RDC_ST_BUSY);
    a_branch(a, 0xD0, L_POLL, base);
    /* burst readback with auto-increment */
    a_abs(a, 0xAD, DP_RDIDX);
    a_imm(a, 0x09, A2F_RDC_IDX_AUTO);
    a_abs(a, 0x8D, A2F_BULKIO_BASE + A2F_RDC_EXT_IDX);
    a_imm(a, 0xA0, 0x00); /* LDY #0 */
    a_lbl(a, L_RD, base);
    a_abs(a, 0xAD, A2F_BULKIO_BASE + A2F_RDC_EXT_DATA);
    a_abs(a, 0x99, DP_OUT); /* STA abs,Y */
    a_raw(a, 0xC8);         /* INY */
    a_abs(a, 0xCC, DP_RDN); /* CPY abs */
    a_branch(a, 0xD0, L_RD, base);
    a_raw(a, 0x60);
    return a_finish(a);
}

/* ------------------------------------------------------------------ */
/* Software CRC32 table (reflected 0xEDB88320)                         */
/* ------------------------------------------------------------------ */

static void crc_table_init(void)
{
    uint32_t b;
    for (b = 0u; b < 256u; b++) {
        uint32_t c = b;
        int k;
        for (k = 0; k < 8; k++) {
            c = (c & 1u) ? (c >> 1) ^ 0xEDB88320u : (c >> 1);
        }
        B.main_ram[CRC_T0 + b] = (uint8_t)(c & 0xFFu);
        B.main_ram[CRC_T1 + b] = (uint8_t)((c >> 8) & 0xFFu);
        B.main_ram[CRC_T2 + b] = (uint8_t)((c >> 16) & 0xFFu);
        B.main_ram[CRC_T3 + b] = (uint8_t)((c >> 24) & 0xFFu);
    }
}

/* ------------------------------------------------------------------ */
/* Streams and results                                                 */
/* ------------------------------------------------------------------ */

#define STREAM_ADDR 0x4000u
#define STREAM_PAT  0x61u /* 'a' occurs in the stream */

static uint8_t stream_byte(uint32_t i)
{
    static const uint8_t pat[16] = {
        'a', 'b', '\n', 'a', 'a', 'a', 'x', '\n',
        'a', 'b', 'a', 'b', '\n', 'z', 'q', '\n'
    };
    return pat[i % 16u];
}

static void load_stream(uint16_t len)
{
    uint16_t i;
    for (i = 0u; i < len; i++) {
        B.main_ram[STREAM_ADDR + i] = stream_byte(i);
    }
}

typedef struct {
    uint32_t sum;
    uint32_t cnt;
    uint8_t  min;
    uint8_t  max;
    uint32_t crc;
} rres_t;

static uint32_t cell32(uint16_t addr)
{
    return (uint32_t)B.lc_hi[addr - LC_BASE] |
           ((uint32_t)B.lc_hi[addr - LC_BASE + 1u] << 8) |
           ((uint32_t)B.lc_hi[addr - LC_BASE + 2u] << 16) |
           ((uint32_t)B.lc_hi[addr - LC_BASE + 3u] << 24);
}

/* op ids for the bench */
enum { OP_SUM = 0, OP_FREQ, OP_LINES, OP_MINMAX, OP_CRC };

static const char *op_name(int op)
{
    switch (op) {
    case OP_SUM:    return "sum32";
    case OP_FREQ:   return "freq";
    case OP_LINES:  return "linecount";
    case OP_MINMAX: return "minmax";
    case OP_CRC:    return "crc32";
    default:        return "?";
    }
}

static uint8_t rdc_op_of(int op)
{
    switch (op) {
    case OP_SUM:    return A2F_RDC_OP_SUM32;
    case OP_FREQ:   return A2F_RDC_OP_MATCH;
    case OP_LINES:  return A2F_RDC_OP_MATCH;
    case OP_MINMAX: return A2F_RDC_OP_MINMAX;
    case OP_CRC:    return A2F_RDC_OP_CRC32;
    default:        return A2F_RDC_OP_SUM32;
    }
}

static uint8_t pat_of_op(int op)
{
    return (op == OP_LINES) ? (uint8_t)'\n' : STREAM_PAT;
}

/* Run one software case; returns the measured cycles and fills `out`. */
static uint64_t run_sw_case(int op, uint16_t len, rres_t *out)
{
    asmt as;
    uint16_t base = (uint16_t)(LC_BASE + OFF_COPY);
    uint16_t pages = (uint16_t)(len >> 8);

    switch (op) {
    case OP_SUM:
        if (emit_sum32(&as, base, CELL_PROC, CELL_PAGES, CELL_FIRST,
                       CELL_SUM) != 0) {
            return 0u;
        }
        break;
    case OP_FREQ:
    case OP_LINES:
        if (emit_freq(&as, base, CELL_PROC, CELL_PAGES, CELL_FIRST,
                      CELL_CNT, CELL_PAT) != 0) {
            return 0u;
        }
        break;
    case OP_MINMAX:
        if (emit_minmax(&as, base, CELL_PROC, CELL_PAGES, CELL_FIRST,
                        CELL_MIN, CELL_MAX) != 0) {
            return 0u;
        }
        break;
    case OP_CRC:
    default:
        if (emit_crc32(&as, base, CELL_PROC, CELL_PAGES, CELL_FIRST,
                       CELL_CRC) != 0) {
            return 0u;
        }
        break;
    }

    bench_mem_init();
    load_stream(len);
    crc_table_init();
    memcpy(&B.lc_hi[OFF_COPY], as.buf, as.len);
    B.lc_hi[CELL_PROC - LC_BASE] = (uint8_t)(STREAM_ADDR & 0xFFu);
    B.lc_hi[CELL_PROC - LC_BASE + 1u] = (uint8_t)(STREAM_ADDR >> 8);
    B.lc_hi[CELL_PAGES - LC_BASE] = (uint8_t)pages;
    B.lc_hi[CELL_PAT - LC_BASE] = pat_of_op(op);
    cpu_init(base);
    loader_init_regs((uint8_t)(len & 0xFFu), 0u, base);
    {
        uint64_t c = run_to_halt(0);
        cpu_free();
        memset(out, 0, sizeof(*out));
        out->sum = cell32(CELL_SUM);
        out->cnt = cell32(CELL_CNT);
        out->crc = cell32(CELL_CRC);
        out->min = B.lc_hi[CELL_MIN - LC_BASE];
        out->max = B.lc_hi[CELL_MAX - LC_BASE];
        return c;
    }
}

/* Run one hardware case; returns wall/cpu/engine cycles. */
static void run_hw_case(int op, uint8_t lanes, uint16_t len, uint64_t *wall,
                        uint64_t *cpu, uint64_t *eng, rres_t *out, int *err)
{
    asmt as;
    uint16_t base = (uint16_t)(LC_BASE + OFF_DRIVER);
    int with_pattern = (op == OP_FREQ || op == OP_LINES);
    uint8_t rdidx;
    uint8_t rdn;

    if (emit_rdc_driver(&as, base, with_pattern) != 0) {
        *wall = *cpu = *eng = 0u;
        return;
    }
    if (op == OP_SUM) {
        rdidx = A2F_RDC_REG_TOTAL_SUM;
        rdn = 4u;
    } else if (op == OP_FREQ || op == OP_LINES) {
        rdidx = A2F_RDC_REG_TOTAL_MATCH;
        rdn = 4u;
    } else if (op == OP_MINMAX) {
        rdidx = A2F_RDC_REG_TOTAL_MIN;
        rdn = 2u;
    } else {
        rdidx = A2F_RDC_REG_LANE_HASH;
        rdn = 4u;
    }

    bench_mem_init();
    load_stream(len);
    memcpy(&B.lc_hi[OFF_DRIVER], as.buf, as.len);
    B.lc_hi[CELL_SRC - LC_BASE] = (uint8_t)(STREAM_ADDR & 0xFFu);
    B.lc_hi[CELL_SRC - LC_BASE + 1u] = (uint8_t)(STREAM_ADDR >> 8);
    B.lc_hi[CELL_LEN - LC_BASE] = (uint8_t)(len & 0xFFu);
    B.lc_hi[CELL_LEN - LC_BASE + 1u] = (uint8_t)(len >> 8);
    B.lc_hi[DP_OP - LC_BASE] = rdc_op_of(op);
    B.lc_hi[DP_LANES - LC_BASE] = lanes;
    B.lc_hi[DP_PATLEN - LC_BASE] = (uint8_t)(with_pattern ? 1u : 0u);
    B.lc_hi[DP_PAT - LC_BASE] = pat_of_op(op);
    B.lc_hi[DP_CTRL - LC_BASE] = 0u;
    B.lc_hi[DP_RDIDX - LC_BASE] = rdidx;
    B.lc_hi[DP_RDN - LC_BASE] = rdn;
    memset(&B.lc_hi[DP_OUT - LC_BASE], 0, 8u);
    cpu_init(base);
    loader_init_regs(0u, 0u, base);
    *wall = run_to_halt(1);
    *cpu = B.cpu_ticks;
    *eng = B.engine_ticks;
    cpu_free();

    memset(out, 0, sizeof(*out));
    out->sum = (uint32_t)B.lc_hi[DP_OUT - LC_BASE] |
               ((uint32_t)B.lc_hi[DP_OUT - LC_BASE + 1u] << 8) |
               ((uint32_t)B.lc_hi[DP_OUT - LC_BASE + 2u] << 16) |
               ((uint32_t)B.lc_hi[DP_OUT - LC_BASE + 3u] << 24);
    out->cnt = out->sum;
    out->min = B.lc_hi[DP_OUT - LC_BASE];
    out->max = B.lc_hi[DP_OUT - LC_BASE + 1u];
    out->crc = out->sum;
    *err = (g_rdc.status & A2F_RDC_ST_ERR) ? 1 : 0;
}

static int results_equal(int op, const rres_t *a, const rres_t *b)
{
    switch (op) {
    case OP_SUM:    return a->sum == b->sum;
    case OP_FREQ:
    case OP_LINES:  return a->cnt == b->cnt;
    case OP_MINMAX: return a->min == b->min && a->max == b->max;
    case OP_CRC:    return a->crc == b->crc;
    default:        return 0;
    }
}

/* ------------------------------------------------------------------ */
/* a2emu65 cross-check (optional)                                      */
/* ------------------------------------------------------------------ */

/* The CRC routine has no data-dependent branches, so its cycle count is
 * comparable on any RAM contents. Blob: routine at $3000 with local cells,
 * loader at $3200, halt at $3210. */
static int build_crc_image(uint16_t n, uint8_t image[0x400])
{
    asmt as;
    uint16_t base = 0x3000u;
    uint16_t proc = 0x3100u;
    uint16_t pages = 0x3104u;
    uint16_t first = 0x3105u;
    uint16_t crc = 0x3108u;

    if (emit_crc32(&as, base, proc, pages, first, crc) != 0) {
        return -1;
    }
    memset(image, 0, 0x400u);
    memcpy(image, as.buf, as.len);
    image[proc - base + 0u] = 0x00; /* $4000 stream */
    image[proc - base + 1u] = 0x40;
    image[pages - base] = (uint8_t)(n >> 8);
    {
        uint8_t *q = image + 0x0200u;
        memcpy(q, PROLOGUE, sizeof(PROLOGUE));
        q[6] = 0xA0;
        q[7] = (uint8_t)(n & 0xFFu);
        q[8] = 0xA2;
        q[9] = 0x00;
        q[10] = 0x20;
        q[11] = (uint8_t)(base & 0xFFu);
        q[12] = (uint8_t)(base >> 8);
        q[13] = 0x4C;
        q[14] = 0x10u;
        q[15] = 0x32u;
        image[0x0210u] = 0x4C;
        image[0x0211u] = 0x10u;
        image[0x0212u] = 0x32u;
    }
    return 0;
}

static int run_a2emu65_crc(const char *tool, uint16_t n, uint64_t *cycles_out)
{
    uint8_t image[0x400];
    char bin_path[] = "/tmp/a2r-XXXXXX";
    char prof_path[80];
    char cmd[512];
    int fd;
    FILE *f;
    char buf[65536];
    size_t got;
    const char *p;

    if (build_crc_image(n, image) != 0) {
        return -1;
    }
    fd = mkstemp(bin_path);
    if (fd < 0) {
        return -1;
    }
    if (write(fd, image, 0x320u) != 0x320) {
        close(fd);
        remove(bin_path);
        return -1;
    }
    close(fd);
    snprintf(prof_path, sizeof(prof_path), "%s.json", bin_path);
    snprintf(cmd, sizeof(cmd),
             "%s --load main:0x3000:%s --pc 0x3200 --halt-pc 0x3210 "
             "--max-cycles 20000000 --profile %s >/dev/null 2>&1",
             tool, bin_path, prof_path);
    if (system(cmd) != 0) {
        remove(bin_path);
        remove(prof_path);
        return -1;
    }
    f = fopen(prof_path, "r");
    if (f == NULL) {
        remove(bin_path);
        return -1;
    }
    got = fread(buf, 1u, sizeof(buf) - 1u, f);
    fclose(f);
    buf[got] = '\0';
    remove(bin_path);
    remove(prof_path);
    p = strstr(buf, "\"cycles\":");
    if (p == NULL) {
        return -1;
    }
    *cycles_out = strtoull(p + 9, NULL, 10);
    return 0;
}

/* ------------------------------------------------------------------ */
/* Reporting                                                           */
/* ------------------------------------------------------------------ */

typedef struct {
    const char *op;
    unsigned n;
    unsigned lanes;
    uint64_t sw;
    uint64_t hw;
    uint64_t hw_cpu;
    uint64_t hw_eng;
    int ok;
} row_t;

static row_t rows[256];
static int nrows;

static void add_row(const char *op, unsigned n, unsigned lanes, uint64_t sw,
                    const uint64_t *hw3, const rres_t *swr,
                    const rres_t *hwr, int id, int err)
{
    if (nrows >= 256) {
        return;
    }
    rows[nrows].op = op;
    rows[nrows].n = n;
    rows[nrows].lanes = lanes;
    rows[nrows].sw = sw;
    rows[nrows].hw = hw3[0];
    rows[nrows].hw_cpu = hw3[1];
    rows[nrows].hw_eng = hw3[2];
    rows[nrows].ok = results_equal(id, swr, hwr) && !err;
    nrows++;
}

static void fit(const char *op, unsigned lanes, int use_hw, double *out_slope,
                double *out_fixed)
{
    int first = -1;
    int last = -1;
    int i;
    for (i = 0; i < nrows; i++) {
        if (strcmp(rows[i].op, op) == 0 && rows[i].lanes == lanes) {
            if (first < 0) {
                first = i;
            }
            last = i;
        }
    }
    if (first < 0 || last <= first) {
        *out_slope = 0.0;
        *out_fixed = 0.0;
        return;
    }
    {
        double t1 = (double)(use_hw ? rows[first].hw : rows[first].sw);
        double t2 = (double)(use_hw ? rows[last].hw : rows[last].sw);
        double n1 = (double)rows[first].n;
        double n2 = (double)rows[last].n;
        *out_slope = (t2 - t1) / (n2 - n1);
        *out_fixed = t1 - *out_slope * n1;
    }
}

static void print_break_even(const char *op, unsigned lanes)
{
    double s_sw, f_sw, s_hw, f_hw, be;
    fit(op, 1u, 0, &s_sw, &f_sw);
    fit(op, lanes, 1, &s_hw, &f_hw);
    if (s_sw <= s_hw) {
        printf("N* %-9s lanes=%u: never (sw %.2f <= hw %.2f cyc/B)\n", op,
               lanes, s_sw, s_hw);
        return;
    }
    be = (f_hw - f_sw) / (s_sw - s_hw);
    printf("N* %-9s lanes=%u: %6.1f B  (sw %.2f cyc/B + %.0f, hw %.2f + "
           "%.0f)\n",
           op, lanes, be, s_sw, f_sw, s_hw, f_hw);
}

static uint8_t rdc_lanes_cfg(unsigned lanes)
{
    return (lanes == 1u) ? A2F_RDC_LANES_1
                         : (lanes == 2u ? A2F_RDC_LANES_2
                                        : A2F_RDC_LANES_4);
}

int main(int argc, char **argv)
{
    static const unsigned sizes[] = { 64u, 256u, 1024u, 4096u };
    static const unsigned lane_cfgs[] = { 1u, 2u, 4u };
    static const int ops[] = { OP_SUM, OP_FREQ, OP_LINES, OP_MINMAX, OP_CRC };
    int json = 0;
    const char *a2emu65 = NULL;
    int i;
    size_t o;
    size_t s;
    size_t l;

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--json") == 0) {
            json = 1;
        } else if (strcmp(argv[i], "--a2emu65") == 0 && i + 1 < argc) {
            a2emu65 = argv[++i];
        }
    }
    bh_default_dev = &g_rdc_dev;

    for (o = 0u; o < sizeof(ops) / sizeof(ops[0]); o++) {
        for (s = 0u; s < sizeof(sizes) / sizeof(sizes[0]); s++) {
            rres_t swr;
            uint64_t sw;
            load_stream((uint16_t)sizes[s]);
            sw = run_sw_case(ops[o], (uint16_t)sizes[s], &swr);
            for (l = 0u; l < sizeof(lane_cfgs) / sizeof(lane_cfgs[0]); l++) {
                uint64_t hw3[3];
                rres_t hwr;
                int err = 0;
                run_hw_case(ops[o], rdc_lanes_cfg(lane_cfgs[l]),
                            (uint16_t)sizes[s], &hw3[0], &hw3[1], &hw3[2],
                            &hwr, &err);
                add_row(op_name(ops[o]), sizes[s], lane_cfgs[l], sw, hw3, &swr,
                        &hwr, ops[o], err);
            }
        }
    }

    if (json) {
        printf("{\n  \"tool\": \"bench_reducer_ab\",\n  \"rows\": [\n");
        for (i = 0; i < nrows; i++) {
            printf("    {\"op\": \"%s\", \"n\": %u, \"lanes\": %u, "
                   "\"sw_cycles\": %llu, \"hw_wall\": %llu, \"hw_cpu\": %llu, "
                   "\"hw_engine\": %llu, \"ok\": %s}%s\n",
                   rows[i].op, rows[i].n, rows[i].lanes,
                   (unsigned long long)rows[i].sw,
                   (unsigned long long)rows[i].hw,
                   (unsigned long long)rows[i].hw_cpu,
                   (unsigned long long)rows[i].hw_eng,
                   rows[i].ok ? "true" : "false",
                   (i + 1 < nrows) ? "," : "");
        }
        printf("  ]\n}\n");
    } else {
        printf("op         n     lanes   sw_cyc   hw_wall  hw_cpu  hw_eng  "
               "speedup  eq\n");
        for (i = 0; i < nrows; i++) {
            printf("%-10s %5u %5u %9llu %9llu %7llu %7llu %7.2fx  %s\n",
                   rows[i].op, rows[i].n, rows[i].lanes,
                   (unsigned long long)rows[i].sw,
                   (unsigned long long)rows[i].hw,
                   (unsigned long long)rows[i].hw_cpu,
                   (unsigned long long)rows[i].hw_eng,
                   rows[i].hw ? (double)rows[i].sw / (double)rows[i].hw : 0.0,
                   rows[i].ok ? "yes" : "NO");
        }
        print_break_even("sum32", 1u);
        print_break_even("sum32", 4u);
        print_break_even("freq", 1u);
        print_break_even("freq", 4u);
        print_break_even("linecount", 1u);
        print_break_even("linecount", 4u);
        print_break_even("minmax", 1u);
        print_break_even("minmax", 4u);
        print_break_even("crc32", 1u);
    }

    for (i = 0; i < nrows; i++) {
        if (!rows[i].ok) {
            fprintf(stderr, "equivalence failure: %s n=%u lanes=%u\n",
                    rows[i].op, rows[i].n, rows[i].lanes);
            return 1;
        }
    }

    if (a2emu65 != NULL) {
        uint64_t ext = 0u;
        if (run_a2emu65_crc(a2emu65, 256u, &ext) == 0) {
            uint64_t inproc;
            uint8_t image[0x400];
            build_crc_image(256u, image);
            mem_init();
            inproc = run_image_instcycles(image, 0x3000u, 0x320u, 0x3200u,
                                          0x3210u);
            if (!json) {
                printf("a2emu65 cross-check: crc32 256 B same image, "
                       "in-process %llu vs a2emu65 %llu -> %s\n",
                       (unsigned long long)inproc,
                       (unsigned long long)ext,
                       inproc == ext ? "MATCH" : "DIFFER");
            }
            if (inproc != ext) {
                fprintf(stderr, "a2emu65 cross-check mismatch\n");
                return 1;
            }
        } else if (!json) {
            printf("a2emu65 cross-check: skipped (tool unusable)\n");
        }
    }
    return 0;
}
