/*
 * bench_bulkio_ab.c — matched cycle-accurate A/B benchmark:
 *   65C02 software (the real kernel `bulkio.s` copy loop shape, a
 *   canonical memset, and the //e 80-column scroll)  vs  the A2FPGA
 *   bulk-I/O engine model (MMIO setup + status poll + engine cycles).
 *
 * The 65C02 side runs on the vendored vrEmu6502 core -- the same core
 * tools/a2emu65 uses -- wired to a //e-lite bus (Main/Aux RAM via
 * RAMRD/RAMWRT, LC RAM at $D000-$FFFF, the $C000-$C005 switches, and
 * the model's slot-4 window at $C0C0-$C0CF). The engine side runs the
 * model in lockstep: while the engine is BUSY it owns the bus cycle and
 * the CPU is stretched -- the conservative "grant per cycle" model.
 *
 * Both sides start from the same byte pattern and the full Main+Aux
 * images must match bit for bit. The table reports measured wall cycles
 * for each side, the engine-only cost, the MMIO setup/poll CPU cost, the
 * speedup and the affine break-even size.
 *
 * Deterministic: no time, no allocation, same output for the same
 * arguments. `--json` prints the machine-readable table (the runner
 * diffs two runs); `--a2emu65 PATH` cross-checks the software copy
 * cycles against the external tool.
 */
/* mkstemp()/write() for the optional a2emu65 image */
#define _POSIX_C_SOURCE 200809L

#include "a2fpga_bulkio.h" /* the bulkio engine this bench measures */
#include "bench_harness.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* ------------------------------------------------------------------ */
/* 65C02 routines                                                      */
/* ------------------------------------------------------------------ */

enum {
    L_SKIP = 0, L_WRITE, L_START, L_LOAD, L_STORE, L_DONE,
    L_MROW, L_MBYTE, L_FA, L_FILLDONE, L_FILLBYTE, L_POLL,
    L_COPY40, L_FILL40, L_STORE_F
};

/* The kernel's `copy` from os/maux/direct/bulkio.s, same instructions and
 * addressing modes: Y = length 1..255, `pages` extra 256-byte pieces,
 * X selects the direction (X=2: read PROC[2] in Main, write PROC[0] to
 * Aux; X=0: read PROC[0] in Aux, write PROC[2] to Main), IRQs enabled
 * inside the copy exactly like the kernel. */
static int emit_copy(asmt *a, uint16_t base, uint16_t proc, uint16_t pages,
                     uint16_t first, uint16_t mode)
{
    a_init(a);
    a_imm(a, 0xC0, 0x00);
    a_branch(a, 0xD0, L_SKIP, base);
    a_abs(a, 0xCE, pages); /* DEC abs */
    a_branch(a, 0x30, L_DONE, base);
    a_lbl(a, L_SKIP, base);
    a_raw(a, 0x98);
    a_imm(a, 0x49, 0xFF);
    a_raw(a, 0x1A);
    a_abs(a, 0x8D, first);
    a_abs(a, 0xBD, proc);            /* LDA PROC,X */
    a_raw(a, 0x38);
    a_abs(a, 0xED, first); /* SBC abs */
    a_absl(a, 0x8D, L_LOAD, 1, base);
    a_abs(a, 0xBD, (uint16_t)(proc + 1u));
    a_imm(a, 0xE9, 0x00);
    a_absl(a, 0x8D, L_LOAD, 2, base);
    a_raw(a, 0x8A);
    a_imm(a, 0x49, 0x02);
    a_raw(a, 0xAA);
    a_abs(a, 0xBD, proc);
    a_raw(a, 0x38);
    a_abs(a, 0xED, first); /* SBC abs */
    a_absl(a, 0x8D, L_STORE, 1, base);
    a_abs(a, 0xBD, (uint16_t)(proc + 1u));
    a_imm(a, 0xE9, 0x00);
    a_absl(a, 0x8D, L_STORE, 2, base);
    a_imm(a, 0xE0, 0x00);
    a_branch(a, 0xF0, L_WRITE, base);
    a_imm(a, 0xA9, 0x80);
    a_abs(a, 0x8D, mode);
    a_abs(a, 0x8D, 0xC003u);
    a_branch(a, 0x80, L_START, base);
    a_lbl(a, L_WRITE, base);
    a_imm(a, 0xA9, 0x40);
    a_abs(a, 0x8D, mode);
    a_abs(a, 0x8D, 0xC005u);
    a_lbl(a, L_START, base);
    a_abs(a, 0xAE, first); /* LDX abs */
    a_raw(a, 0x58); /* CLI */
    a_lbl(a, L_LOAD, base);
    a_raw(a, 0xBD); /* LDA $FFFF,X, self-patched */
    a_raw(a, 0xFF);
    a_raw(a, 0xFF);
    a_lbl(a, L_STORE, base);
    a_raw(a, 0x9D); /* STA $FFFF,X, self-patched */
    a_raw(a, 0xFF);
    a_raw(a, 0xFF);
    a_raw(a, 0xE8);
    a_branch(a, 0xD0, L_LOAD, base);
    a_absl(a, 0xEE, L_LOAD, 2, base);  /* INC load+2 */
    a_absl(a, 0xEE, L_STORE, 2, base); /* INC store+2 */
    a_abs(a, 0xCE, pages); /* DEC abs */
    a_branch(a, 0x10, L_LOAD, base);
    a_raw(a, 0x78); /* SEI */
    a_abs(a, 0x8D, 0xC002u);
    a_abs(a, 0x8D, 0xC004u);
    a_abs(a, 0x9C, mode);
    a_lbl(a, L_DONE, base);
    a_raw(a, 0x60);
    return a_finish(a);
}

/* Canonical memset in the same kernel shape: Y = 1..255, `pages` extra
 * 256-byte pieces, PROC = destination pointer, A = fill byte. The caller
 * selects the destination space (RAMWRT) before entry and the routine
 * restores Main on exit. */
static int emit_fill(asmt *a, uint16_t base, uint16_t proc, uint16_t pages,
                     uint16_t first, uint8_t pat)
{
    a_init(a);
    a_imm(a, 0xC0, 0x00);
    a_branch(a, 0xD0, L_FILLBYTE, base);
    a_abs(a, 0xCE, pages); /* DEC abs */
    a_branch(a, 0x30, L_FILLDONE, base);
    a_lbl(a, L_FILLBYTE, base);
    a_imm(a, 0xE0, 0x00);            /* CPX #0 */
    a_branch(a, 0xF0, L_MBYTE, base); /* BEQ : main */
    a_abs(a, 0x8D, 0xC005u);         /* STA $C005: write Aux */
    a_lbl(a, L_MBYTE, base);
    a_raw(a, 0x98);
    a_imm(a, 0x49, 0xFF);
    a_raw(a, 0x1A);
    a_abs(a, 0x8D, first);
    a_abs(a, 0xAD, proc);            /* LDA PROC */
    a_raw(a, 0x38);
    a_abs(a, 0xED, first); /* SBC abs */
    a_absl(a, 0x8D, L_STORE, 1, base);
    a_abs(a, 0xAD, (uint16_t)(proc + 1u));
    a_imm(a, 0xE9, 0x00);
    a_absl(a, 0x8D, L_STORE, 2, base);
    a_imm(a, 0xA9, pat);
    a_abs(a, 0xAE, first); /* LDX abs */
    a_lbl(a, L_STORE, base);
    a_raw(a, 0x9D); /* STA $FFFF,X */
    a_raw(a, 0xFF);
    a_raw(a, 0xFF);
    a_raw(a, 0xE8);
    a_branch(a, 0xD0, L_STORE, base);
    a_absl(a, 0xEE, L_STORE, 2, base);
    a_abs(a, 0xCE, pages); /* DEC abs */
    a_branch(a, 0x10, L_STORE, base);
    a_lbl(a, L_FILLDONE, base);
    a_abs(a, 0x8D, 0xC004u); /* restore Main mapping */
    a_raw(a, 0x60);
    return a_finish(a);
}

/* //e 80-column scroll: 23 rows moved from row+1 to row in Main and Aux
 * (the $80-block/$28-row text geometry), then the last row filled with
 * PAT in both banks. The row table is written by the harness. The 40-byte
 * copy/fill loops are subroutines so one patched operand pair serves both
 * banks (the JSR/RTS pairs stay inside one mapping each). */
static int emit_scroll(asmt *a, uint16_t base, uint16_t rowtab,
                       uint16_t pat_cell)
{
    a_init(a);
    a_imm(a, 0xA2, 0x00); /* LDX #0 */
    a_lbl(a, L_MROW, base);
    a_abs(a, 0xBD, (uint16_t)(rowtab + 2u)); /* LDA rowtab+2,X */
    a_absl(a, 0x8D, L_LOAD, 1, base);
    a_abs(a, 0xBD, (uint16_t)(rowtab + 3u));
    a_absl(a, 0x8D, L_LOAD, 2, base);
    a_abs(a, 0xBD, rowtab);
    a_absl(a, 0x8D, L_STORE, 1, base);
    a_abs(a, 0xBD, (uint16_t)(rowtab + 1u));
    a_absl(a, 0x8D, L_STORE, 2, base);
    a_abs(a, 0x8D, 0xC002u); /* Main read */
    a_abs(a, 0x8D, 0xC004u); /* Main write */
    a_absl(a, 0x20, L_COPY40, 0, base); /* JSR copy40 */
    a_abs(a, 0x8D, 0xC003u); /* Aux read */
    a_abs(a, 0x8D, 0xC005u); /* Aux write */
    a_absl(a, 0x20, L_COPY40, 0, base);
    a_raw(a, 0xE8);
    a_raw(a, 0xE8);
    a_imm(a, 0xE0, (uint8_t)(23u * 2u));
    a_branch(a, 0xD0, L_MROW, base);
    /* last row: X is 46, so rowtab,X is row 23's entry. Patch both the
     * copy loop's operand pair and the fill loop's own pair (A keeps the
     * low and then the high byte between the two STA writes). */
    a_abs(a, 0xBD, rowtab);
    a_absl(a, 0x8D, L_STORE, 1, base);
    a_absl(a, 0x8D, L_STORE_F, 1, base);
    a_abs(a, 0xBD, (uint16_t)(rowtab + 1u));
    a_absl(a, 0x8D, L_STORE, 2, base);
    a_absl(a, 0x8D, L_STORE_F, 2, base);
    a_abs(a, 0xAD, pat_cell); /* LDA PAT */
    a_abs(a, 0x8D, 0xC002u);
    a_abs(a, 0x8D, 0xC004u);
    a_absl(a, 0x20, L_FILL40, 0, base);
    a_abs(a, 0x8D, 0xC003u);
    a_abs(a, 0x8D, 0xC005u);
    a_absl(a, 0x20, L_FILL40, 0, base);
    a_abs(a, 0x8D, 0xC002u);
    a_abs(a, 0x8D, 0xC004u);
    a_raw(a, 0x60);
    /* copy40: 40 bytes load -> store through the patched operands */
    a_lbl(a, L_COPY40, base);
    a_imm(a, 0xA0, 39u);
    a_lbl(a, L_MBYTE, base);
    a_lbl(a, L_LOAD, base);
    a_raw(a, 0xB9); /* LDA $FFFF,Y */
    a_raw(a, 0xFF);
    a_raw(a, 0xFF);
    a_lbl(a, L_STORE, base);
    a_raw(a, 0x99); /* STA $FFFF,Y */
    a_raw(a, 0xFF);
    a_raw(a, 0xFF);
    a_raw(a, 0x88);
    a_branch(a, 0x10, L_MBYTE, base);
    a_raw(a, 0x60);
    /* fill40: 40 bytes of A */
    a_lbl(a, L_FILL40, base);
    a_imm(a, 0xA0, 39u);
    a_lbl(a, L_FA, base);
    a_lbl(a, L_STORE_F, base);
    a_raw(a, 0x99); /* STA $FFFF,Y, own patched pair */
    a_raw(a, 0xFF);
    a_raw(a, 0xFF);
    a_raw(a, 0x88);
    a_branch(a, 0x10, L_FA, base);
    a_raw(a, 0x60);
    return a_finish(a);
}

/* HW-path driver: program the window from the LC cells, START, poll the
 * BUSY bit from $C0C0 only (LC fetches are immune to RAMRD/RAMWRT), and
 * return. */
static int emit_driver(asmt *a, uint16_t base)
{
    a_init(a);
    a_abs(a, 0xAD, CELL_SRC);
    a_abs(a, 0x8D, A2F_BULKIO_BASE + A2F_BULK_REG_SRC_LO);
    a_abs(a, 0xAD, (uint16_t)(CELL_SRC + 1u));
    a_abs(a, 0x8D, A2F_BULKIO_BASE + A2F_BULK_REG_SRC_HI);
    a_abs(a, 0xAD, CELL_DST);
    a_abs(a, 0x8D, A2F_BULKIO_BASE + A2F_BULK_REG_DST_LO);
    a_abs(a, 0xAD, (uint16_t)(CELL_DST + 1u));
    a_abs(a, 0x8D, A2F_BULKIO_BASE + A2F_BULK_REG_DST_HI);
    a_abs(a, 0xAD, CELL_LEN);
    a_abs(a, 0x8D, A2F_BULKIO_BASE + A2F_BULK_REG_LEN_LO);
    a_abs(a, 0xAD, (uint16_t)(CELL_LEN + 1u));
    a_abs(a, 0x8D, A2F_BULKIO_BASE + A2F_BULK_REG_LEN_HI);
    a_abs(a, 0xAD, CELL_PAT);
    a_abs(a, 0x8D, A2F_BULKIO_BASE + A2F_BULK_REG_PAT);
    a_abs(a, 0xAD, CELL_MODEOP);
    a_abs(a, 0x8D, A2F_BULKIO_BASE + A2F_BULK_REG_MODE);
    a_abs(a, 0xAD, CELL_CTRL);
    a_imm(a, 0x09, A2F_BULK_CTRL_START);
    a_abs(a, 0x8D, A2F_BULKIO_BASE + A2F_BULK_REG_CTRL);
    a_lbl(a, L_POLL, base);
    a_abs(a, 0xAD, A2F_BULKIO_BASE + A2F_BULK_REG_CTRL);
    a_imm(a, 0x29, A2F_BULK_ST_BUSY);
    a_branch(a, 0xD0, L_POLL, base);
    a_raw(a, 0x60);
    return a_finish(a);
}


/* ------------------------------------------------------------------ */
/* bulkio device binding                                               */
/* ------------------------------------------------------------------ */

static a2f_bulkio_t g_bulk;

static int bwin_read(bh_dev_t *d, uint8_t off, uint8_t *out)
{
    return a2f_bulkio_read((a2f_bulkio_t *)d->ctx, off, out);
}

static int bwin_write(bh_dev_t *d, uint8_t off, uint8_t val)
{
    return a2f_bulkio_write((a2f_bulkio_t *)d->ctx, off, val);
}

static int bbusy(bh_dev_t *d)
{
    a2f_bulkio_t *b = (a2f_bulkio_t *)d->ctx;
    return (b->status & A2F_BULK_ST_BUSY) != 0u ? 1 : 0;
}

static void btick(bh_dev_t *d)
{
    a2f_bulkio_cycle((a2f_bulkio_t *)d->ctx);
}

static bh_dev_t g_bulk_dev = {
    .win_read = bwin_read,
    .win_write = bwin_write,
    .busy = bbusy,
    .tick = btick,
    .ctx = &g_bulk,
    .snoop = 0
};

static void bench_mem_init(void)
{
    mem_init();
    a2f_bulkio_init(&g_bulk, &B.bus);
    g_bulk_dev.ctx = &g_bulk;
}

static void run_copy_case(uint16_t src, uint16_t dst, uint16_t n, int dir_aux,
                          result_t *r)
{
    asmt as;
    uint16_t base;
    size_t i;

    memset(r, 0, sizeof(*r));

    /* --- software: kernel-shape copy at $E200 --- */
    base = (uint16_t)(LC_BASE + OFF_COPY);
    if (emit_copy(&as, base, CELL_PROC, CELL_PAGES, CELL_FIRST,
                  CELL_MODE) != 0) {
        return;
    }
    bench_mem_init();
    memcpy(&B.lc_hi[OFF_COPY], as.buf, as.len);
    if (!dir_aux) {
        B.lc_hi[CELL_PROC - LC_BASE + 0u] = (uint8_t)(dst & 0xFFu);
        B.lc_hi[CELL_PROC - LC_BASE + 1u] = (uint8_t)(dst >> 8);
        B.lc_hi[CELL_PROC - LC_BASE + 2u] = (uint8_t)(src & 0xFFu);
        B.lc_hi[CELL_PROC - LC_BASE + 3u] = (uint8_t)(src >> 8);
    } else {
        B.lc_hi[CELL_PROC - LC_BASE + 0u] = (uint8_t)(src & 0xFFu);
        B.lc_hi[CELL_PROC - LC_BASE + 1u] = (uint8_t)(src >> 8);
        B.lc_hi[CELL_PROC - LC_BASE + 2u] = (uint8_t)(dst & 0xFFu);
        B.lc_hi[CELL_PROC - LC_BASE + 3u] = (uint8_t)(dst >> 8);
    }
    B.lc_hi[CELL_PAGES - LC_BASE] = (uint8_t)(n >> 8);
    cpu_init(base);
    loader_init_regs((uint8_t)(n & 0xFFu), (uint8_t)(dir_aux ? 0 : 2), base);
    r->sw_cycles = run_to_halt(0);
    cpu_free();
    snapshot_ram();

    /* --- hardware: driver + engine --- */
    base = (uint16_t)(LC_BASE + OFF_DRIVER);
    if (emit_driver(&as, base) != 0) {
        return;
    }
    bench_mem_init();
    memcpy(&B.lc_hi[OFF_DRIVER], as.buf, as.len);
    B.lc_hi[CELL_SRC - LC_BASE] = (uint8_t)(src & 0xFFu);
    B.lc_hi[CELL_SRC - LC_BASE + 1u] = (uint8_t)(src >> 8);
    B.lc_hi[CELL_DST - LC_BASE] = (uint8_t)(dst & 0xFFu);
    B.lc_hi[CELL_DST - LC_BASE + 1u] = (uint8_t)(dst >> 8);
    B.lc_hi[CELL_LEN - LC_BASE] = (uint8_t)(n & 0xFFu);
    B.lc_hi[CELL_LEN - LC_BASE + 1u] = (uint8_t)(n >> 8);
    B.lc_hi[CELL_MODEOP - LC_BASE] =
        (uint8_t)(A2F_BULK_OP_COPY |
                  (dir_aux ? A2F_BULK_SRC_AUX : A2F_BULK_DST_AUX));
    B.lc_hi[CELL_CTRL - LC_BASE] = 0u;
    cpu_init(base);
    r->hw_wall = run_to_halt(1);
    r->hw_cpu = B.cpu_ticks;
    r->hw_engine = B.engine_ticks;
    r->err = (g_bulk.status & A2F_BULK_ST_ERR) ? 1 : 0;
    r->eff = g_bulk.moved;
    cpu_free();
    r->ok = ram_matches();
    (void)i;
}

static void run_fill_case(uint16_t dst, uint16_t n, int aux, uint8_t pat,
                          result_t *r)
{
    asmt as;
    uint16_t base;

    memset(r, 0, sizeof(*r));

    /* --- software memset at $E300 --- */
    base = (uint16_t)(LC_BASE + OFF_FILL);
    if (emit_fill(&as, base, CELL_PROC, CELL_PAGES, CELL_FIRST, pat) != 0) {
        return;
    }
    bench_mem_init();
    memcpy(&B.lc_hi[OFF_FILL], as.buf, as.len);
    B.lc_hi[CELL_PROC - LC_BASE] = (uint8_t)(dst & 0xFFu);
    B.lc_hi[CELL_PROC - LC_BASE + 1u] = (uint8_t)(dst >> 8);
    B.lc_hi[CELL_PAGES - LC_BASE] = (uint8_t)(n >> 8);
    cpu_init(base);
    loader_init_regs((uint8_t)(n & 0xFFu), (uint8_t)(aux ? 2 : 0), base);
    r->sw_cycles = run_to_halt(0);
    cpu_free();
    snapshot_ram();

    /* --- hardware fill --- */
    base = (uint16_t)(LC_BASE + OFF_DRIVER);
    if (emit_driver(&as, base) != 0) {
        return;
    }
    bench_mem_init();
    memcpy(&B.lc_hi[OFF_DRIVER], as.buf, as.len);
    B.lc_hi[CELL_DST - LC_BASE] = (uint8_t)(dst & 0xFFu);
    B.lc_hi[CELL_DST - LC_BASE + 1u] = (uint8_t)(dst >> 8);
    B.lc_hi[CELL_LEN - LC_BASE] = (uint8_t)(n & 0xFFu);
    B.lc_hi[CELL_LEN - LC_BASE + 1u] = (uint8_t)(n >> 8);
    B.lc_hi[CELL_PAT - LC_BASE] = pat;
    B.lc_hi[CELL_MODEOP - LC_BASE] =
        (uint8_t)(A2F_BULK_OP_FILL | (aux ? A2F_BULK_DST_AUX : 0u));
    B.lc_hi[CELL_CTRL - LC_BASE] = 0u;
    cpu_init(base);
    r->hw_wall = run_to_halt(1);
    r->hw_cpu = B.cpu_ticks;
    r->hw_engine = B.engine_ticks;
    r->err = (g_bulk.status & A2F_BULK_ST_ERR) ? 1 : 0;
    r->eff = g_bulk.moved;
    cpu_free();
    r->ok = ram_matches();
}

static void run_scroll_case(uint16_t page, result_t *r)
{
    asmt as;
    uint16_t base;
    uint8_t row;

    memset(r, 0, sizeof(*r));

    /* --- software scroll at $E400 --- */
    base = (uint16_t)(LC_BASE + OFF_SCROLL);
    if (emit_scroll(&as, base, (uint16_t)(LC_BASE + OFF_ROWTAB),
                    CELL_PAT) != 0) {
        return;
    }
    bench_mem_init();
    for (row = 0u; row < 24u; row++) {
        uint16_t addr = a2f_bulkio_text_addr(page, row, 0u);
        B.lc_hi[OFF_ROWTAB + row * 2u] = (uint8_t)(addr & 0xFFu);
        B.lc_hi[OFF_ROWTAB + row * 2u + 1u] = (uint8_t)(addr >> 8);
    }
    B.lc_hi[CELL_PAT - LC_BASE] = 0xA0u;
    memcpy(&B.lc_hi[OFF_SCROLL], as.buf, as.len);
    cpu_init(base);
    loader_init_regs(0u, 0u, base);
    r->sw_cycles = run_to_halt(0);
    cpu_free();
    snapshot_ram();

    /* --- hardware scroll --- */
    base = (uint16_t)(LC_BASE + OFF_DRIVER);
    if (emit_driver(&as, base) != 0) {
        return;
    }
    bench_mem_init();
    B.lc_hi[CELL_PAT - LC_BASE] = 0xA0u;
    B.lc_hi[CELL_MODEOP - LC_BASE] =
        (uint8_t)(A2F_BULK_OP_SCROLL |
                  (page == A2F_BULKIO_SCROLL_PAGE2 ? A2F_BULK_MODE_PAGE2
                                                   : 0u));
    memcpy(&B.lc_hi[OFF_DRIVER], as.buf, as.len);
    cpu_init(base);
    r->hw_wall = run_to_halt(1);
    r->hw_cpu = B.cpu_ticks;
    r->hw_engine = B.engine_ticks;
    r->err = (g_bulk.status & A2F_BULK_ST_ERR) ? 1 : 0;
    r->eff = g_bulk.moved;
    cpu_free();
    r->ok = ram_matches();
}

/* ------------------------------------------------------------------ */
/* a2emu65 cross-check (optional)                                      */
/* ------------------------------------------------------------------ */

/* Build the $3000 blob a2emu65 and the in-process cross-check both run:
 * kernel-shape copy at $3000, loader at $3200, halt at $3210. */
static int build_copy_image(uint16_t n, int dir_aux, uint8_t image[0x400])
{
    asmt as;
    uint16_t base = 0x3000u;
    uint16_t proc = 0x3100u;
    uint16_t pages = 0x3104u;
    uint16_t first = 0x3105u;
    uint16_t mode = 0x3106u;

    if (emit_copy(&as, base, proc, pages, first, mode) != 0) {
        return -1;
    }
    memset(image, 0, 0x400u);
    memcpy(image, as.buf, as.len);
    image[proc - base + 0u] = 0x00; /* PROC[0] = $2000 (Aux side) */
    image[proc - base + 1u] = 0x20;
    image[proc - base + 2u] = 0x00; /* PROC[2] = $4000 (Main side) */
    image[proc - base + 3u] = 0x40;
    image[pages - base] = (uint8_t)(n >> 8);
    {
        uint8_t *q = image + 0x0200u; /* loader at $3200 */
        memcpy(q, PROLOGUE, sizeof(PROLOGUE));
        q[6] = 0xA0;
        q[7] = (uint8_t)(n & 0xFFu);
        q[8] = 0xA2;
        q[9] = (uint8_t)(dir_aux ? 0x00 : 0x02);
        q[10] = 0x20;
        q[11] = (uint8_t)(base & 0xFFu);
        q[12] = (uint8_t)(base >> 8);
        q[13] = 0x4C;
        q[14] = 0x10u; /* halt at $3210 */
        q[15] = 0x32u;
        image[0x0210u] = 0x4C;
        image[0x0211u] = 0x10u;
        image[0x0212u] = 0x32u;
    }
    return 0;
}

static int run_a2emu65_copy(const char *tool, uint16_t n, int dir_aux,
                            uint64_t *cycles_out)
{
    uint8_t image[0x400];
    char bin_path[] = "/tmp/a2b-XXXXXX";
    char prof_path[80];
    char cmd[512];
    int fd;
    FILE *f;
    char buf[65536];
    size_t got;
    const char *p;

    if (build_copy_image(n, dir_aux, image) != 0) {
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
    uint64_t sw;
    uint64_t hw;
    uint64_t hw_cpu;
    uint64_t hw_eng;
    int ok;
} row_t;

static row_t rows[64];
static int nrows;

static void add_row(const char *op, unsigned n, const result_t *r)
{
    if (nrows < 64) {
        rows[nrows].op = op;
        rows[nrows].n = n;
        rows[nrows].sw = r->sw_cycles;
        rows[nrows].hw = r->hw_wall;
        rows[nrows].hw_cpu = r->hw_cpu;
        rows[nrows].hw_eng = r->hw_engine;
        rows[nrows].ok = r->ok && !r->err;
        nrows++;
    }
}

static int class_bounds(const char *op, int *first, int *last)
{
    int i;
    *first = -1;
    *last = -1;
    for (i = 0; i < nrows; i++) {
        if (strcmp(rows[i].op, op) == 0) {
            if (*first < 0) {
                *first = i;
            }
            *last = i;
        }
    }
    return (*first >= 0 && *last > *first && rows[*last].n != rows[*first].n)
               ? 1
               : 0;
}

static void affine(const char *op, int use_hw, double *slope, double *fixed)
{
    int first;
    int last;
    uint64_t t1;
    uint64_t t2;
    int n1;
    int n2;

    if (!class_bounds(op, &first, &last)) {
        *slope = 0.0;
        *fixed = 0.0;
        return;
    }
    t1 = use_hw ? rows[first].hw : rows[first].sw;
    t2 = use_hw ? rows[last].hw : rows[last].sw;
    n1 = (int)rows[first].n;
    n2 = (int)rows[last].n;
    *slope = (double)((int64_t)t2 - (int64_t)t1) / (double)(n2 - n1);
    *fixed = (double)t1 - *slope * (double)n1;
}

static void print_break_even(const char *op)
{
    double s_sw;
    double f_sw;
    double s_hw;
    double f_hw;
    double be;

    affine(op, 0, &s_sw, &f_sw);
    affine(op, 1, &s_hw, &f_hw);
    if (s_sw <= s_hw) {
        printf("break-even %-10s: never (software slope %.2f <= engine %.2f)\n",
               op, s_sw, s_hw);
        return;
    }
    be = (f_hw - f_sw) / (s_sw - s_hw);
    if (be <= 0.0) {
        printf("break-even %-10s: every size wins (N* = %.1f B <= 0: the "
               "engine's fixed cost is already lower; sw %.2f cyc/B + %.1f, "
               "engine %.2f cyc/B + %.1f)\n",
               op, be, s_sw, f_sw, s_hw, f_hw);
    } else {
        printf("break-even %-10s: N* = %.1f B  (sw %.2f cyc/B + %.1f, "
               "engine %.2f cyc/B + %.1f)\n",
               op, be, s_sw, f_sw, s_hw, f_hw);
    }
}

int main(int argc, char **argv)
{
    int json = 0;
    const char *a2emu65 = NULL;
    int i;
    unsigned k;
    static const unsigned copy_sizes[] = { 16u, 64u, 120u, 256u, 512u,
                                           1024u, 4096u };
    static const unsigned fill_sizes[] = { 64u, 256u, 1024u };

    bh_default_dev = &g_bulk_dev;
    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--json") == 0) {
            json = 1;
        } else if (strcmp(argv[i], "--a2emu65") == 0 && i + 1 < argc) {
            a2emu65 = argv[++i];
        }
    }

    for (k = 0u; k < sizeof(copy_sizes) / sizeof(copy_sizes[0]); k++) {
        result_t r;
        run_copy_case(0x4000u, 0x2000u, (uint16_t)copy_sizes[k], 0, &r);
        add_row("copy", copy_sizes[k], &r);
    }
    for (k = 0u; k < 3u; k++) {
        result_t r;
        run_copy_case(0x4000u, 0x2000u, (uint16_t)copy_sizes[k], 1, &r);
        add_row("copy-rev", copy_sizes[k], &r);
    }
    for (k = 0u; k < sizeof(fill_sizes) / sizeof(fill_sizes[0]); k++) {
        result_t r;
        run_fill_case(0x4000u, (uint16_t)fill_sizes[k], 0, 0x20u, &r);
        add_row("fill", fill_sizes[k], &r);
    }
    {
        result_t r;
        run_fill_case(0x4000u, 256u, 1, 0x20u, &r);
        add_row("fill-aux", 256u, &r);
    }
    {
        result_t r;
        run_scroll_case(A2F_BULKIO_SCROLL_PAGE1, &r);
        add_row("scroll80", 1920u, &r);
        run_scroll_case(A2F_BULKIO_SCROLL_PAGE2, &r);
        add_row("scroll80", 1920u, &r);
    }

    if (json) {
        printf("{\n  \"tool\": \"bench_bulkio_ab\",\n  \"rows\": [\n");
        for (i = 0; i < nrows; i++) {
            printf("    {\"op\": \"%s\", \"n\": %u, \"sw_cycles\": %llu, "
                   "\"hw_wall\": %llu, \"hw_cpu\": %llu, \"hw_engine\": %llu, "
                   "\"ok\": %s}%s\n",
                   rows[i].op, rows[i].n,
                   (unsigned long long)rows[i].sw,
                   (unsigned long long)rows[i].hw,
                   (unsigned long long)rows[i].hw_cpu,
                   (unsigned long long)rows[i].hw_eng,
                   rows[i].ok ? "true" : "false",
                   (i + 1 < nrows) ? "," : "");
        }
        printf("  ],\n  \"break_even\": {\n");
        {
            double s_sw, f_sw, s_hw, f_hw, be;
            affine("copy", 0, &s_sw, &f_sw);
            affine("copy", 1, &s_hw, &f_hw);
            be = (s_sw > s_hw) ? (f_hw - f_sw) / (s_sw - s_hw) : -1.0;
            printf("    \"copy\": {\"sw_slope\": %.4f, \"sw_fixed\": %.2f, "
                   "\"hw_slope\": %.4f, \"hw_fixed\": %.2f, "
                   "\"n_star\": %.2f},\n",
                   s_sw, f_sw, s_hw, f_hw, be);
        }
        {
            double s_sw, f_sw, s_hw, f_hw, be;
            affine("fill", 0, &s_sw, &f_sw);
            affine("fill", 1, &s_hw, &f_hw);
            be = (s_sw > s_hw) ? (f_hw - f_sw) / (s_sw - s_hw) : -1.0;
            printf("    \"fill\": {\"sw_slope\": %.4f, \"sw_fixed\": %.2f, "
                   "\"hw_slope\": %.4f, \"hw_fixed\": %.2f, "
                   "\"n_star\": %.2f}\n",
                   s_sw, f_sw, s_hw, f_hw, be);
        }
        printf("  }\n}\n");
    } else {
        printf("op             n     sw_cyc   hw_wall   hw_cpu  hw_eng  "
               "speedup  eq\n");
        for (i = 0; i < nrows; i++) {
            printf("%-12s %5u %9llu %9llu %8llu %7llu %8.2fx  %s\n",
                   rows[i].op, rows[i].n,
                   (unsigned long long)rows[i].sw,
                   (unsigned long long)rows[i].hw,
                   (unsigned long long)rows[i].hw_cpu,
                   (unsigned long long)rows[i].hw_eng,
                   rows[i].hw ? (double)rows[i].sw / (double)rows[i].hw : 0.0,
                   rows[i].ok ? "yes" : "NO");
        }
        print_break_even("copy");
        print_break_even("fill");
    }

    for (i = 0; i < nrows; i++) {
        if (!rows[i].ok) {
            fprintf(stderr, "equivalence failure: %s n=%u\n", rows[i].op,
                    rows[i].n);
            return 1;
        }
    }

    if (a2emu65 != NULL) {
        uint64_t ext = 0u;
        if (run_a2emu65_copy(a2emu65, 256u, 0, &ext) == 0) {
            /* Re-run the very same image in-process with the same
             * InstCycle accounting: the two tools must agree exactly. */
            uint64_t inproc;
            uint8_t image[0x400];
            bench_mem_init();
            if (build_copy_image(256u, 0, image) != 0) {
                fprintf(stderr, "cross-check image build failed\n");
                return 1;
            }
            inproc = run_image_instcycles(image, 0x3000u, 0x320u, 0x3200u, 0x3210u);
            if (!json) {
                printf("a2emu65 cross-check: 256 B Main->Aux same image, "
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
