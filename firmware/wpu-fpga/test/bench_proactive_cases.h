/*
 * bench_proactive_cases.h -- 3-way apples-to-apples case engine
 * (GitHub #19, A2-1863).
 *
 * Same workload (stream_byte(i) published to $4000.. through real 65C02
 * stores) measured with three ways of obtaining the CRC32 + dirty
 * bitmap:
 *
 *   native    65C02 software pass              (run_sw_case, unchanged)
 *   offload   A2-1656 request/response reducer (run_hw_case, unchanged)
 *   proactive A2-1863 bus-observed snooper     (this header)
 *
 * The write phase is byte-identical for all three so the CRC results can
 * be cross-checked against each other and against an independent C
 * oracle.  The proactive fill writes through the bus tap while the model
 * is armed, so the snoop engine cycles are measured, not modelled.
 *
 * Includes bench_reducer_cases.h for the shared harness, the stream
 * fixture, the SW/HW runners and results_equal().
 */
#ifndef BENCH_PROACTIVE_CASES_H
#define BENCH_PROACTIVE_CASES_H

#include "bench_reducer_cases.h"
#include "a2fpga_proactive.h"

/* LC cells used by the proactive case images.  Layout constraints:
 * OFF_LOADER $0600 ($E600-$E60F), OFF_HALT $0700 (HALT_ADDR $E700),
 * CELL_PROC from $E780; the $E610-$E6FF band is free. */
#define PRO_PAT_ADDR   0xE680u /* 16-byte stream_byte() table */
#define PRO_MASK_ADDR  0xE620u /* 32-byte contiguous dirty bitmap */
#define PRO_QSTAT      0xE650u
#define PRO_QCRC       0xE651u /* 4 */
#define PRO_QDIRTY     0xE658u /* 32 */
#define PRO_ZP_PTR_LO  0x10u
#define PRO_ZP_PTR_HI  0x11u
#define PRO_ZP_PAGES   0x12u

/* ------------------------------------------------------------------ */
/* Proactive device binding                                            */
/* ------------------------------------------------------------------ */

static a2f_proactive_t g_pro;

static int pwin_read(bh_dev_t *d, uint8_t off, uint8_t *out)
{
    return a2f_pro_port_read((a2f_proactive_t *)d->ctx, off, out);
}

static int pwin_write(bh_dev_t *d, uint8_t off, uint8_t val)
{
    return a2f_pro_port_write((a2f_proactive_t *)d->ctx, off, val);
}

static int pbusy(bh_dev_t *d)
{
    return a2f_pro_busy((a2f_proactive_t *)d->ctx);
}

static void ptick(bh_dev_t *d)
{
    (void)a2f_pro_cycle((a2f_proactive_t *)d->ctx);
}

static void psnoop(bh_dev_t *d, uint16_t addr, uint8_t val)
{
    (void)a2f_pro_bus_write((a2f_proactive_t *)d->ctx, addr, val,
                            A2F_PRO_FLAG_WRITE);
}

static bh_dev_t g_pro_dev = {
    .win_read = pwin_read,
    .win_write = pwin_write,
    .busy = pbusy,
    .tick = ptick,
    .ctx = &g_pro,
    .snoop = psnoop
};

/* Fixture-time LC placement assertion (A2-1868): the hard-coded cell
 * bands below must miss every harness-reserved region. */
static int pro_cell_conflict(void)
{
    if (bh_lc_cell_conflict(PRO_PAT_ADDR, (uint16_t)(PRO_PAT_ADDR + 16u)) != 0) {
        return 1;
    }
    if (bh_lc_cell_conflict(PRO_MASK_ADDR,
                            (uint16_t)(PRO_MASK_ADDR + 32u)) != 0) {
        return 2;
    }
    if (bh_lc_cell_conflict(PRO_QSTAT,
                            (uint16_t)(PRO_QDIRTY + 32u)) != 0) {
        return 3;
    }
    return 0;
}

static void pro_mem_init(void)
{
    int bad = pro_cell_conflict();
    if (bad != 0) {
        fprintf(stderr, "proactive bench: LC cell conflict #%d with a "
                        "harness-reserved region\n", bad);
        abort();
    }
    bh_default_dev = &g_pro_dev;
    mem_init();
    (void)a2f_pro_init(&g_pro, &B.bus);
}

static void pro_load_pattern(void)
{
    uint8_t k;
    for (k = 0u; k < 16u; k++) {
        B.lc_hi[PRO_PAT_ADDR - LC_BASE + k] = stream_byte(k);
    }
}

/* Arm through the model's port from C (setup, not part of the measured
 * driver cost) or through the emulated 65C02 (emit_arm_driver). */
static void pro_arm_window(uint16_t base, uint16_t len, uint8_t gen,
                           uint8_t id)
{
    (void)a2f_pro_port_write(&g_pro, A2F_PRO_EXT_IDX, A2F_PRO_REG_BASE_LO);
    (void)a2f_pro_port_write(&g_pro, A2F_PRO_EXT_DATA,
                             (uint8_t)(base & 0xFFu));
    (void)a2f_pro_port_write(&g_pro, A2F_PRO_EXT_IDX, A2F_PRO_REG_BASE_HI);
    (void)a2f_pro_port_write(&g_pro, A2F_PRO_EXT_DATA, (uint8_t)(base >> 8));
    (void)a2f_pro_port_write(&g_pro, A2F_PRO_EXT_IDX, A2F_PRO_REG_LEN_LO);
    (void)a2f_pro_port_write(&g_pro, A2F_PRO_EXT_DATA,
                             (uint8_t)(len & 0xFFu));
    (void)a2f_pro_port_write(&g_pro, A2F_PRO_EXT_IDX, A2F_PRO_REG_LEN_HI);
    (void)a2f_pro_port_write(&g_pro, A2F_PRO_EXT_DATA, (uint8_t)(len >> 8));
    (void)a2f_pro_port_write(&g_pro, A2F_PRO_EXT_IDX, A2F_PRO_REG_GEN);
    (void)a2f_pro_port_write(&g_pro, A2F_PRO_EXT_DATA, gen);
    (void)a2f_pro_port_write(&g_pro, A2F_PRO_EXT_IDX, A2F_PRO_REG_IDTAG);
    (void)a2f_pro_port_write(&g_pro, A2F_PRO_EXT_DATA, id);
    (void)a2f_pro_port_write(&g_pro, A2F_PRO_EXT_IDX, A2F_PRO_REG_CTRL);
    (void)a2f_pro_port_write(&g_pro, A2F_PRO_EXT_DATA, A2F_PRO_CTRL_ARM);
}

/* ------------------------------------------------------------------ */
/* Fill emitter: publish stream_byte(i) to $4000.. through the bus      */
/* ------------------------------------------------------------------ */

static int emit_fill_stream(asmt *a, uint16_t base)
{
    a_init(a);
    a_imm(a, 0xA2, 0x00);          /* LDX #0 */
    a_imm(a, 0xA0, 0x00);          /* LDY #0 */
    a_lbl(a, L_SKIP, base);
    a_abs(a, 0xBD, PRO_PAT_ADDR);  /* LDA pat,X */
    a_imm(a, 0x91, PRO_ZP_PTR_LO); /* STA ($10),Y */
    a_raw(a, 0xE8);                /* INX */
    a_imm(a, 0xE0, 0x10);          /* CPX #16 */
    a_branch(a, 0xD0, L_DONE, base); /* BNE page_done */
    a_imm(a, 0xA2, 0x00);          /* LDX #0 */
    a_lbl(a, L_DONE, base);
    a_raw(a, 0xC8);                /* INY */
    a_branch(a, 0xD0, L_SKIP, base); /* BNE byte loop */
    a_imm(a, 0xE6, PRO_ZP_PTR_HI); /* INC $11 */
    a_imm(a, 0xC6, PRO_ZP_PAGES);  /* DEC pages */
    a_branch(a, 0xD0, L_SKIP, base); /* BNE byte loop */
    a_raw(a, 0x60);                /* RTS */
    return a_finish(a);
}

/* ------------------------------------------------------------------ */
/* Mask emitters                                                       */
/* ------------------------------------------------------------------ */

/* Contiguous publish: the CPU knows the touched range, so it writes one
 * mask byte per 8 blocks (0xFF) plus a partial tail byte. */
static int emit_mask_burst(asmt *a, uint16_t base, uint16_t nblocks)
{
    uint16_t full = (uint16_t)(nblocks / 8u);
    uint8_t rem = (uint8_t)(nblocks % 8u);

    a_init(a);
    if (full > 0u) {
        a_imm(a, 0xA0, (uint8_t)full);      /* LDY #full */
        a_lbl(a, L_SKIP, base);
        a_imm(a, 0xA9, 0xFF);               /* LDA #$FF */
        a_abs(a, 0x99, PRO_MASK_ADDR - 1u); /* STA mask-1,Y */
        a_raw(a, 0x88);                     /* DEY */
        a_branch(a, 0xD0, L_SKIP, base);    /* BNE */
    }
    if (rem != 0u) {
        a_imm(a, 0xA9, (uint8_t)((1u << rem) - 1u));
        a_abs(a, 0x8D, (uint16_t)(PRO_MASK_ADDR + full));
    }
    a_raw(a, 0x60);
    return a_finish(a);
}

/* ------------------------------------------------------------------ */
/* Port drivers (measured 65C02 cost of arm / query)                   */
/* ------------------------------------------------------------------ */

static void emit_idx_data(asmt *a, uint8_t idx, uint8_t val)
{
    a_imm(a, 0xA9, idx);
    a_abs(a, 0x8D, A2F_CARD_WINDOW_BASE + A2F_PRO_EXT_IDX);
    a_imm(a, 0xA9, val);
    a_abs(a, 0x8D, A2F_CARD_WINDOW_BASE + A2F_PRO_EXT_DATA);
}

static int emit_arm_driver(asmt *a, uint16_t wbase, uint16_t wlen,
                           uint8_t gen, uint8_t id)
{
    a_init(a);
    emit_idx_data(a, A2F_PRO_REG_BASE_LO, (uint8_t)(wbase & 0xFFu));
    emit_idx_data(a, A2F_PRO_REG_BASE_HI, (uint8_t)(wbase >> 8));
    emit_idx_data(a, A2F_PRO_REG_LEN_LO, (uint8_t)(wlen & 0xFFu));
    emit_idx_data(a, A2F_PRO_REG_LEN_HI, (uint8_t)(wlen >> 8));
    emit_idx_data(a, A2F_PRO_REG_GEN, gen);
    emit_idx_data(a, A2F_PRO_REG_IDTAG, id);
    emit_idx_data(a, A2F_PRO_REG_CTRL, A2F_PRO_CTRL_ARM);
    a_raw(a, 0x60);
    return a_finish(a);
}

static int emit_query_driver(asmt *a, uint8_t ndirty)
{
    uint8_t k;

    a_init(a);
    emit_idx_data(a, A2F_PRO_REG_STATUS, 0u); /* value ignored (RO) */
    a_abs(a, 0xAD, A2F_CARD_WINDOW_BASE + A2F_PRO_EXT_DATA);
    a_abs(a, 0x8D, PRO_QSTAT);
    a_imm(a, 0xA9, A2F_PRO_REG_CRC0 | 0x80u);
    a_abs(a, 0x8D, A2F_CARD_WINDOW_BASE + A2F_PRO_EXT_IDX);
    for (k = 0u; k < 4u; k++) {
        a_abs(a, 0xAD, A2F_CARD_WINDOW_BASE + A2F_PRO_EXT_DATA);
        a_abs(a, 0x8D, (uint16_t)(PRO_QCRC + k));
    }
    a_imm(a, 0xA9, A2F_PRO_REG_DIRTY0 | 0x80u);
    a_abs(a, 0x8D, A2F_CARD_WINDOW_BASE + A2F_PRO_EXT_IDX);
    for (k = 0u; k < ndirty; k++) {
        a_abs(a, 0xAD, A2F_CARD_WINDOW_BASE + A2F_PRO_EXT_DATA);
        a_abs(a, 0x8D, (uint16_t)(PRO_QDIRTY + k));
    }
    a_raw(a, 0x60);
    return a_finish(a);
}

/* ------------------------------------------------------------------ */
/* Case runners                                                        */
/* ------------------------------------------------------------------ */

/* Publish the stream through the bus with the snooper armed. */
static int pro_run_fill(uint16_t len, uint64_t *cpu, uint64_t *eng,
                        uint64_t *wall)
{
    asmt as;
    uint16_t base = (uint16_t)(LC_BASE + OFF_COPY);

    pro_mem_init();
    pro_load_pattern();
    B.main_ram[PRO_ZP_PTR_LO] = (uint8_t)(STREAM_ADDR & 0xFFu);
    B.main_ram[PRO_ZP_PTR_HI] = (uint8_t)(STREAM_ADDR >> 8);
    B.main_ram[PRO_ZP_PAGES] = (uint8_t)(len >> 8);
    if (emit_fill_stream(&as, base) != 0) {
        return -1;
    }
    memcpy(&B.lc_hi[OFF_COPY], as.buf, as.len);
    pro_arm_window(STREAM_ADDR, len, 0u, 0u);
    cpu_init(base);
    *wall = run_to_halt(1);
    *cpu = B.cpu_ticks;
    *eng = B.engine_ticks;
    cpu_free();
    return 0;
}

/* Arm through the emulated CPU (measured). */
static int pro_run_arm(uint16_t len, uint64_t *cycles, int *armed)
{
    asmt as;
    uint16_t base = (uint16_t)(LC_BASE + OFF_DRIVER);

    pro_mem_init();
    if (emit_arm_driver(&as, STREAM_ADDR, len, 0u, 0u) != 0) {
        return -1;
    }
    memcpy(&B.lc_hi[OFF_DRIVER], as.buf, as.len);
    cpu_init(base);
    *cycles = run_to_halt(0);
    cpu_free();
    /* A2-1911: a successful ARM is ARMED|VALID with no writes yet (a
     * query is NOTREADY until the sequential publication completes). */
    {
        uint8_t st = 0u;
        (void)a2f_pro_port_read(&g_pro, A2F_PRO_EXT_STAT, &st);
        *armed = ((st & (A2F_PRO_ST_ARMED | A2F_PRO_ST_VALID)) ==
                  (A2F_PRO_ST_ARMED | A2F_PRO_ST_VALID)) ? 1 : 0;
    }
    return 0;
}

/* Query the (already armed and filled) model through the port; returns
 * the measured CPU cycles and parses STATUS/CRC/DIRTY from the LC cells. */
static int pro_run_query(uint16_t len, uint64_t *cycles, uint8_t *status,
                         uint32_t *crc, uint8_t *dirty)
{
    asmt as;
    uint16_t base = (uint16_t)(LC_BASE + OFF_DRIVER);
    uint16_t nblocks = (uint16_t)((len + 63u) / 64u); /* 256 for 16 KiB */
    uint8_t ndirty = (uint8_t)((nblocks + 7u) / 8u);
    uint8_t k;

    if (emit_query_driver(&as, ndirty) != 0) {
        return -1;
    }
    memcpy(&B.lc_hi[OFF_DRIVER], as.buf, as.len);
    cpu_init(base);
    *cycles = run_to_halt(0);
    cpu_free();

    *status = B.lc_hi[PRO_QSTAT - LC_BASE];
    *crc = (uint32_t)B.lc_hi[PRO_QCRC - LC_BASE] |
           ((uint32_t)B.lc_hi[PRO_QCRC - LC_BASE + 1u] << 8) |
           ((uint32_t)B.lc_hi[PRO_QCRC - LC_BASE + 2u] << 16) |
           ((uint32_t)B.lc_hi[PRO_QCRC - LC_BASE + 3u] << 24);
    for (k = 0u; k < A2F_PRO_DIRTY_REGS; k++) {
        dirty[k] = (k < ndirty) ? B.lc_hi[PRO_QDIRTY - LC_BASE + k] : 0u;
    }
    return 0;
}

/* Contiguous dirty-bitmap burst cost (native/offload must build it). */
static int pro_run_mask(uint16_t len, uint64_t *cycles, int *ok)
{
    asmt as;
    uint16_t base = (uint16_t)(LC_BASE + OFF_DRIVER);
    uint16_t nblocks = (uint16_t)((len + 63u) / 64u);
    uint8_t k;

    pro_mem_init();
    for (k = 0u; k < A2F_PRO_DIRTY_REGS; k++) {
        B.lc_hi[PRO_MASK_ADDR - LC_BASE + k] = 0u;
    }
    if (emit_mask_burst(&as, base, nblocks) != 0) {
        return -1;
    }
    memcpy(&B.lc_hi[OFF_DRIVER], as.buf, as.len);
    cpu_init(base);
    *cycles = run_to_halt(0);
    cpu_free();

    *ok = 1;
    for (k = 0u; k < A2F_PRO_DIRTY_REGS; k++) {
        uint8_t expect = 0u;
        if ((uint16_t)(k * 8u) < nblocks) {
            uint16_t left = (uint16_t)(nblocks - k * 8u);
            expect = (left >= 8u) ? 0xFFu : (uint8_t)((1u << left) - 1u);
        }
        if (B.lc_hi[PRO_MASK_ADDR - LC_BASE + k] != expect) {
            *ok = 0;
        }
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* Reference oracle                                                    */
/* ------------------------------------------------------------------ */

static uint32_t oracle_stream_crc(uint16_t len)
{
    static uint8_t buf[0x4000];
    uint16_t i;
    for (i = 0u; i < len; i++) {
        buf[i] = stream_byte(i);
    }
    return a2f_pro_crc32(buf, len);
}

static void oracle_stream_dirty(uint16_t len, uint8_t *dirty)
{
    uint16_t nblocks = (uint16_t)((len + 63u) / 64u);
    uint16_t b;
    memset(dirty, 0, A2F_PRO_DIRTY_REGS);
    for (b = 0u; b < nblocks; b++) {
        dirty[b >> 3] |= (uint8_t)(1u << (b & 7u));
    }
}

#endif /* BENCH_PROACTIVE_CASES_H */
