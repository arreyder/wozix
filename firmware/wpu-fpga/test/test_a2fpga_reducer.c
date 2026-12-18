/*
 * HOST unit tests for the A2FPGA Proactive Streaming Reducer model.
 *
 * Covers the indexed side-port and identity, every reduction op with
 * 1/2/4 lanes against per-lane and whole-stream software oracles, the
 * Main/Aux/LC source paths, refusals, the read-only bus safety audit
 * (no data writes, 80STORE off during stream reads, exact switch
 * restore), IRQ/abort, the exact cycle grid and the 10k/12k fabric
 * budget matrix.
 */
#include <stdio.h>
#include <string.h>

#include "a2fpga_card.h" /* engine-free bus vocabulary */
#include "a2fpga_reducer.h"
#include "a2fpga_trace.h"

static int failures;
static int checks;

#define CHECK(cond, msg)                                                \
    do {                                                                \
        checks++;                                                       \
        if (!(cond)) {                                                  \
            failures++;                                                 \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));      \
        }                                                               \
    } while (0)

/* ------------------------------------------------------------------ */
/* //e harness with a bus audit                                        */
/* ------------------------------------------------------------------ */

typedef struct {
    uint8_t main_ram[65536];
    uint8_t aux_ram[65536];
    uint8_t lc1[0x1000];
    uint8_t lc2[0x1000];
    uint8_t ramrd;
    uint8_t ramwrt;
    uint8_t store80;
    uint8_t lc_bank2;
    uint32_t data_reads;
    uint32_t data_writes;
    uint32_t switch_writes;
    uint32_t status_reads;
    uint32_t store80_on_during_reads;
    uint32_t illegal_switch;
} hw_t;

static hw_t g_hw;
static a2f_reducer_t g_rdc;
static a2f_bus_t g_bus;
static uint8_t g_ctrl;

static uint8_t hw_read(void *ctx, uint16_t addr)
{
    hw_t *h = (hw_t *)ctx;
    if (addr == A2F_BUS_SW_RDRAMRD) {
        h->status_reads++;
        return (uint8_t)(h->ramrd ? 0x80u : 0u);
    }
    if (addr == A2F_BUS_SW_RDRAMWRT) {
        h->status_reads++;
        return (uint8_t)(h->ramwrt ? 0x80u : 0u);
    }
    if (addr == A2F_BUS_SW_RD80STORE) {
        h->status_reads++;
        return (uint8_t)(h->store80 ? 0x80u : 0u);
    }
    if (addr == A2F_BUS_SW_RDLCBNK2) {
        h->status_reads++;
        return (uint8_t)(h->lc_bank2 ? 0x80u : 0u);
    }
    if (addr == A2F_BUS_SW_RDLCRAM) {
        h->status_reads++;
        return 0x80u;
    }
    if (addr >= 0xC000u && addr <= 0xC0FFu) {
        return 0u;
    }
    if (addr >= 0xD000u && addr <= 0xDFFFu) {
        h->data_reads++;
        if (h->store80) {
            h->store80_on_during_reads++;
        }
        return h->lc_bank2 ? h->lc2[addr - 0xD000u]
                           : h->lc1[addr - 0xD000u];
    }
    h->data_reads++;
    if (h->store80) {
        h->store80_on_during_reads++;
    }
    return h->ramrd ? h->aux_ram[addr] : h->main_ram[addr];
}

static void hw_write(void *ctx, uint16_t addr, uint8_t v)
{
    hw_t *h = (hw_t *)ctx;
    (void)v;
    if (addr == A2F_BUS_SW_80STORE_OFF) {
        h->switch_writes++;
        h->store80 = 0u;
        return;
    }
    if (addr == A2F_BUS_SW_80STORE_ON) {
        h->switch_writes++;
        h->store80 = 1u;
        return;
    }
    if (addr == A2F_BUS_SW_RAMRD_OFF || addr == A2F_BUS_SW_RAMRD_ON) {
        h->switch_writes++;
        h->ramrd = (uint8_t)(addr == A2F_BUS_SW_RAMRD_ON);
        return;
    }
    if (addr == A2F_BUS_SW_RAMWRT_OFF || addr == A2F_BUS_SW_RAMWRT_ON) {
        h->switch_writes++;
        h->ramwrt = (uint8_t)(addr == A2F_BUS_SW_RAMWRT_ON);
        return;
    }
    if (addr >= 0xC000u && addr <= 0xC0FFu) {
        h->illegal_switch++;
        return;
    }
    h->data_writes++;
}

static uint8_t pat_of(uint32_t i)
{
    return (uint8_t)(0x5Au + (uint8_t)(i * 7u) + (uint8_t)(i >> 8));
}

static void hw_reset(uint8_t ramrd, uint8_t store80, uint8_t lc_bank2)
{
    uint32_t i;
    memset(&g_hw, 0, sizeof(g_hw));
    for (i = 0u; i < 65536u; i++) {
        g_hw.main_ram[i] = pat_of(i);
        g_hw.aux_ram[i] = (uint8_t)(pat_of(i) ^ 0xA5u);
    }
    for (i = 0u; i < 0x1000u; i++) {
        g_hw.lc1[i] = (uint8_t)(pat_of(i) | 0x01u);
        g_hw.lc2[i] = (uint8_t)(pat_of(i) & 0xFEu);
    }
    g_hw.ramrd = ramrd;
    g_hw.store80 = store80;
    g_hw.lc_bank2 = lc_bank2;
    g_bus.ctx = &g_hw;
    g_bus.read = hw_read;
    g_bus.write = hw_write;
    g_ctrl = 0u;
    CHECK(a2f_reducer_init(&g_rdc, &g_bus) == 0, "reducer init");
}

static void port_w(uint8_t idx, uint8_t v)
{
    a2f_reducer_port_write(&g_rdc, A2F_RDC_EXT_IDX, idx);
    a2f_reducer_port_write(&g_rdc, A2F_RDC_EXT_DATA, v);
}

static uint8_t port_r(uint8_t idx)
{
    uint8_t v = 0u;
    a2f_reducer_port_write(&g_rdc, A2F_RDC_EXT_IDX, idx);
    a2f_reducer_port_read(&g_rdc, A2F_RDC_EXT_DATA, &v);
    return v;
}

static uint32_t port_r32(uint8_t idx)
{
    uint32_t v = 0u;
    uint8_t k;
    a2f_reducer_port_write(&g_rdc, A2F_RDC_EXT_IDX,
                           (uint8_t)(idx | A2F_RDC_IDX_AUTO));
    for (k = 0u; k < 4u; k++) {
        uint8_t b = 0u;
        a2f_reducer_port_read(&g_rdc, A2F_RDC_EXT_DATA, &b);
        v |= (uint32_t)b << (8u * k);
    }
    return v;
}

/* Program a descriptor and press START (no run). */
static void configure(uint8_t op, uint8_t lanes, uint16_t src, uint16_t len,
                      uint8_t patlen, uint8_t ctrl)
{
    port_w(A2F_RDC_REG_OP, op);
    port_w(A2F_RDC_REG_LANES, lanes);
    port_w(A2F_RDC_REG_SRC_LO, (uint8_t)(src & 0xFFu));
    port_w(A2F_RDC_REG_SRC_HI, (uint8_t)(src >> 8));
    port_w(A2F_RDC_REG_LEN_LO, (uint8_t)(len & 0xFFu));
    port_w(A2F_RDC_REG_LEN_HI, (uint8_t)(len >> 8));
    if (op == A2F_RDC_OP_MATCH) {
        port_w(A2F_RDC_REG_PATLEN, patlen);
    }
    g_ctrl = ctrl;
    port_w(A2F_RDC_REG_CTRL, ctrl);
    port_w(A2F_RDC_REG_CTRL, (uint8_t)(ctrl | A2F_RDC_CTRL_START));
}

static void run(void)
{
    a2f_reducer_run(&g_rdc);
}

/* ------------------------------------------------------------------ */
/* Identity / port                                                     */
/* ------------------------------------------------------------------ */

static void test_identity_port(void)
{
    uint8_t v = 0u;
    hw_reset(0u, 0u, 0u);
    CHECK(a2f_reducer_port_read(&g_rdc, A2F_RDC_EXT_IDX, &v) == 0 &&
              v == A2F_RDC_ID,
          "EXT_IDX read = 0x52");
    CHECK(a2f_reducer_port_read(&g_rdc, A2F_RDC_EXT_STAT, &v) == 0 && v == 0u,
          "EXT_STAT idle");
    CHECK(a2f_reducer_port_read(&g_rdc, A2F_RDC_EXT_RESV, &v) == 0 && v == 0u,
          "reserved port reads 0");
    CHECK(port_r(A2F_RDC_REG_ID) == 0x52u, "indexed ID");
    CHECK(port_r(A2F_RDC_REG_VER) == 0x10u, "indexed VER");
    CHECK(port_r(A2F_RDC_REG_CAPS) == A2F_RDC_CAP_ALL, "indexed CAPS");
    CHECK(a2f_reducer_port_read(NULL, A2F_RDC_EXT_IDX, &v) == -1,
          "NULL model rejected");
}

/* ------------------------------------------------------------------ */
/* Per-op equivalence across lane configs                              */
/* ------------------------------------------------------------------ */

static uint8_t stream_byte(uint32_t i)
{
    /* A stream with structure for every op: newlines every 7 bytes,
     * "ab" pairs, repeats, and byte values spread over the histogram. */
    static const uint8_t pat[16] = {
        'a', 'b', '\n', 'a', 'a', 'a', 'x', '\n',
        'a', 'b', 'a', 'b', '\n', 'z', 'q', '\n'
    };
    return pat[i % 16u];
}

static void load_stream_main(uint16_t addr, uint16_t len, uint8_t kind)
{
    uint16_t i;
    for (i = 0u; i < len; i++) {
        if (kind == 0u) {
            g_hw.main_ram[addr + i] = stream_byte(i);
        } else {
            g_hw.main_ram[addr + i] = (uint8_t)(i & 0xFFu);
        }
    }
}

static uint8_t *stream_buf(uint16_t addr)
{
    return &g_hw.main_ram[addr];
}

static const uint8_t kpat[4] = { 'a', 'b', 0u, 0u };
static const uint8_t kmask_exact[4] = { 0xFFu, 0xFFu, 0xFFu, 0xFFu };
static const uint8_t kmask_wild[4] = { 0xFFu, 0x00u, 0xFFu, 0xFFu };

static void check_op_all_lanes(uint8_t op, uint16_t len, uint8_t patlen,
                               const uint8_t pat[4], const uint8_t mask[4])
{
    static const uint8_t cfgs[3] = { A2F_RDC_LANES_1, A2F_RDC_LANES_2,
                                     A2F_RDC_LANES_4 };
    uint16_t addr = 0x4000u;
    uint8_t c;

    for (c = 0u; c < 3u; c++) {
        uint8_t lanes = (uint8_t)((c == 2u) ? 4u : (c == 1u ? 2u : 1u));
        a2f_reducer_result_t whole;
        uint32_t predicted;
        uint8_t k;

        hw_reset(0u, 0u, 0u);
        load_stream_main(addr, len, 0u);
        port_w(A2F_RDC_REG_OP, op);
        port_w(A2F_RDC_REG_LANES, cfgs[c]);
        port_w(A2F_RDC_REG_SRC_LO, (uint8_t)(addr & 0xFFu));
        port_w(A2F_RDC_REG_SRC_HI, (uint8_t)(addr >> 8));
        port_w(A2F_RDC_REG_LEN_LO, (uint8_t)(len & 0xFFu));
        port_w(A2F_RDC_REG_LEN_HI, (uint8_t)(len >> 8));
        if (op == A2F_RDC_OP_MATCH) {
            port_w(A2F_RDC_REG_PATLEN, patlen);
        }
        for (k = 0u; k < patlen; k++) {
            port_w(A2F_RDC_REG_PAT0 + k, pat[k]);
        }
        for (k = 0u; k < 4u; k++) {
            port_w(A2F_RDC_REG_MASK0 + k, mask[k]);
        }
        port_w(A2F_RDC_REG_CTRL, A2F_RDC_CTRL_START);
        CHECK((g_rdc.status & A2F_RDC_ST_BUSY) != 0u, "started BUSY");
        run();
        CHECK((g_rdc.status & (A2F_RDC_ST_DONE | A2F_RDC_ST_ERR)) ==
                  A2F_RDC_ST_DONE,
              "op completes clean");
        a2f_reducer_sw_run(op, stream_buf(addr), len, pat, mask, patlen,
                           &whole);
        predicted = a2f_reducer_predict(&g_rdc);
        CHECK(predicted != 0u && g_rdc.cycles == predicted,
              "cycles == predict");
        CHECK(g_rdc.moved == len, "moved == len");

        if (op == A2F_RDC_OP_SUM32) {
            CHECK(g_rdc.total_sum == whole.sum, "SUM32 merged");
            for (k = 0u; k < lanes; k++) {
                a2f_reducer_result_t lr;
                port_w(A2F_RDC_REG_LANE_SEL, k);
                a2f_reducer_sw_lane_run(op, stream_buf(addr), len, k, lanes,
                                        pat, mask, patlen, &lr);
                CHECK(port_r32(A2F_RDC_REG_LANE_SUM) == lr.sum,
                      "SUM32 per-lane");
            }
        } else if (op == A2F_RDC_OP_MINMAX) {
            CHECK(g_rdc.total_min == whole.min &&
                      g_rdc.total_max == whole.max,
                  "MINMAX values");
            CHECK(g_rdc.total_minidx == whole.min_idx &&
                      g_rdc.total_maxidx == whole.max_idx,
                  "MINMAX first indices");
        } else if (op == A2F_RDC_OP_MATCH) {
            CHECK(g_rdc.total_match == whole.match, "MATCH total");
        } else if (op == A2F_RDC_OP_CRC32) {
            CHECK(port_r32(A2F_RDC_REG_LANE_HASH) == whole.crc,
                  "CRC32 matches the whole-stream oracle");
        } else if (op == A2F_RDC_OP_FNV1A) {
            CHECK(port_r32(A2F_RDC_REG_LANE_HASH) == whole.fnv,
                  "FNV1a matches the whole-stream oracle");
        } else if (op == A2F_RDC_OP_HIST) {
            uint32_t bin;
            uint32_t total = 0u;
            for (bin = 0u; bin < 256u; bin++) {
                uint8_t k2;
                for (k2 = 0u; k2 < lanes; k2++) {
                    a2f_reducer_result_t lr;
                    port_w(A2F_RDC_REG_LANE_SEL, k2);
                    port_w(A2F_RDC_REG_HIST_IDX, (uint8_t)bin);
                    {
                        uint16_t v = (uint16_t)port_r(A2F_RDC_REG_HIST_LO) |
                                     (uint16_t)((uint16_t)port_r(
                                                    A2F_RDC_REG_HIST_HI)
                                                << 8);
                        a2f_reducer_sw_lane_run(op, stream_buf(addr), len, k2,
                                                lanes, pat, mask, patlen, &lr);
                        CHECK(v == lr.hist[bin], "HIST bin per lane");
                        total += v;
                    }
                }
            }
            CHECK(total == len, "HIST bins sum to len");
        }
    }
}

static void test_ops_matrix(void)
{
    static const uint16_t sizes[] = { 1u, 2u, 3u, 4u, 63u, 64u, 65u, 255u,
                                      256u, 1024u };
    size_t s;

    for (s = 0u; s < sizeof(sizes) / sizeof(sizes[0]); s++) {
        uint16_t n = sizes[s];
        check_op_all_lanes(A2F_RDC_OP_SUM32, n, 1u, kpat, kmask_exact);
        check_op_all_lanes(A2F_RDC_OP_MINMAX, n, 1u, kpat, kmask_exact);
        check_op_all_lanes(A2F_RDC_OP_HIST, n, 1u, kpat, kmask_exact);
        check_op_all_lanes(A2F_RDC_OP_CRC32, n, 1u, kpat, kmask_exact);
        check_op_all_lanes(A2F_RDC_OP_FNV1A, n, 1u, kpat, kmask_exact);
    }
}

static void test_match_patterns(void)
{
    static const uint8_t p1[4] = { '\n', 0u, 0u, 0u };
    static const uint8_t p3[4] = { 'a', 'b', 'a', 0u };
    static const uint8_t p4[4] = { 'a', 'a', 'a', 'a' };

    /* 1-byte delimiter (wc -l), 2-byte, 3-byte overlapping and 4-byte
     * patterns, plus wildcard masks, at all lane configs. */
    check_op_all_lanes(A2F_RDC_OP_MATCH, 1024u, 1u, p1, kmask_exact);
    check_op_all_lanes(A2F_RDC_OP_MATCH, 1024u, 2u, kpat, kmask_exact);
    check_op_all_lanes(A2F_RDC_OP_MATCH, 1024u, 3u, p3, kmask_exact);
    check_op_all_lanes(A2F_RDC_OP_MATCH, 256u, 4u, p4, kmask_exact);
    check_op_all_lanes(A2F_RDC_OP_MATCH, 256u, 2u, kpat, kmask_wild);

    /* deterministic hand-checked cases on a small buffer */
    {
        static const uint8_t buf[8] = { 'a', 'a', 'a', 'a', 'a', 0u, 0u, 0u };
        static const uint8_t aa[4] = { 'a', 'a', 0u, 0u };
        static const uint8_t aaa[4] = { 'a', 'a', 'a', 0u };
        a2f_reducer_result_t r;
        a2f_reducer_sw_run(A2F_RDC_OP_MATCH, buf, 5u, aa, kmask_exact, 2u, &r);
        CHECK(r.match == 4u, "\"aa\" in \"aaaaa\" counts 4 (overlapping)");
        a2f_reducer_sw_run(A2F_RDC_OP_MATCH, buf, 5u, aaa, kmask_exact, 3u, &r);
        CHECK(r.match == 3u, "\"aaa\" in \"aaaaa\" counts 3");
        a2f_reducer_sw_run(A2F_RDC_OP_MATCH, buf, 5u, aa, kmask_wild, 2u, &r);
        CHECK(r.match == 4u, "wildcard on the second byte keeps the count");
    }
}

/* ------------------------------------------------------------------ */
/* Sources: Aux and LC                                                 */
/* ------------------------------------------------------------------ */

static void test_aux_lc_sources(void)
{
    a2f_reducer_result_t oracle;
    uint16_t addr = 0x2000u;
    uint16_t len = 300u;
    uint16_t i;

    /* Aux source: the engine must set RAMRD and restore it. */
    hw_reset(1u, 1u, 0u); /* incoming ramrd aux, store80 on */
    for (i = 0u; i < len; i++) {
        g_hw.aux_ram[addr + i] = stream_byte(i);
    }
    port_w(A2F_RDC_REG_OP, A2F_RDC_OP_SUM32);
    port_w(A2F_RDC_REG_LANES, A2F_RDC_LANES_2);
    port_w(A2F_RDC_REG_SRC_LO, (uint8_t)(addr & 0xFFu));
    port_w(A2F_RDC_REG_SRC_HI, (uint8_t)(addr >> 8));
    port_w(A2F_RDC_REG_LEN_LO, (uint8_t)(len & 0xFFu));
    port_w(A2F_RDC_REG_LEN_HI, (uint8_t)(len >> 8));
    port_w(A2F_RDC_REG_CTRL, A2F_RDC_CTRL_SRC_AUX);
    port_w(A2F_RDC_REG_CTRL, A2F_RDC_CTRL_SRC_AUX | A2F_RDC_CTRL_START);
    run();
    CHECK((g_rdc.status & A2F_RDC_ST_DONE) != 0u, "aux source completes");
    a2f_reducer_sw_run(A2F_RDC_OP_SUM32, &g_hw.aux_ram[addr], len, kpat,
                       kmask_exact, 1u, &oracle);
    CHECK(g_rdc.total_sum == oracle.sum, "aux source sums the aux window");
    CHECK(g_hw.ramrd == 1u && g_hw.store80 == 1u,
          "aux source restores RAMRD and 80STORE");
    CHECK(g_hw.data_writes == 0u, "reducer never writes data RAM");

    /* LC bank 1 source with LC_EN. */
    hw_reset(0u, 0u, 0u);
    port_w(A2F_RDC_REG_OP, A2F_RDC_OP_SUM32);
    port_w(A2F_RDC_REG_LANES, A2F_RDC_LANES_1);
    port_w(A2F_RDC_REG_SRC_LO, 0x20u);
    port_w(A2F_RDC_REG_SRC_HI, 0xD2u);
    port_w(A2F_RDC_REG_LEN_LO, 100u);
    port_w(A2F_RDC_REG_LEN_HI, 0u);
    port_w(A2F_RDC_REG_CTRL, A2F_RDC_CTRL_LC_EN);
    port_w(A2F_RDC_REG_CTRL, A2F_RDC_CTRL_LC_EN | A2F_RDC_CTRL_START);
    run();
    CHECK((g_rdc.status & (A2F_RDC_ST_DONE | A2F_RDC_ST_ERR)) ==
              A2F_RDC_ST_DONE,
          "LC bank1 source completes");
    a2f_reducer_sw_run(A2F_RDC_OP_SUM32, &g_hw.lc1[0x220u], 100u, kpat,
                       kmask_exact, 1u, &oracle);
    CHECK(g_rdc.total_sum == oracle.sum, "LC bank1 source bytes");
    CHECK(g_hw.switch_writes == 1u && g_hw.status_reads == 3u,
          "LC path writes only the 80STORE clear (no RAMRD switch)");

    /* Declared LC without LC_EN -> refused before any byte. */
    hw_reset(0u, 0u, 0u);
    port_w(A2F_RDC_REG_OP, A2F_RDC_OP_SUM32);
    port_w(A2F_RDC_REG_SRC_LO, 0x20u);
    port_w(A2F_RDC_REG_SRC_HI, 0xD2u);
    port_w(A2F_RDC_REG_LEN_LO, 10u);
    port_w(A2F_RDC_REG_LEN_HI, 0u);
    port_w(A2F_RDC_REG_CTRL, 0u);
    port_w(A2F_RDC_REG_CTRL, A2F_RDC_CTRL_START);
    run();
    CHECK((g_rdc.status & A2F_RDC_ST_ERR) != 0u &&
              g_rdc.errcode == A2F_RDC_ERR_LC,
          "LC without LC_EN -> ERR_LC");

    /* Bank mismatch is refused at the save phase, zero bytes read. */
    hw_reset(0u, 0u, 1u); /* live bank 2, model only exposes bank 1 */
    port_w(A2F_RDC_REG_OP, A2F_RDC_OP_SUM32);
    port_w(A2F_RDC_REG_SRC_LO, 0x20u);
    port_w(A2F_RDC_REG_SRC_HI, 0xD2u);
    port_w(A2F_RDC_REG_LEN_LO, 10u);
    port_w(A2F_RDC_REG_LEN_HI, 0u);
    port_w(A2F_RDC_REG_CTRL, A2F_RDC_CTRL_LC_EN);
    port_w(A2F_RDC_REG_CTRL, A2F_RDC_CTRL_LC_EN | A2F_RDC_CTRL_START);
    run();
    CHECK((g_rdc.status & A2F_RDC_ST_ERR) != 0u &&
              g_rdc.errcode == A2F_RDC_ERR_LC && g_rdc.moved == 0u,
          "LC bank mismatch -> ERR_LC, no bytes");
}

/* ------------------------------------------------------------------ */
/* Refusals                                                            */
/* ------------------------------------------------------------------ */

static void test_refusals(void)
{
    hw_reset(0u, 0u, 0u);
    configure((uint8_t)A2F_RDC_OP__MAX, A2F_RDC_LANES_1, 0x2000u, 16u, 1u,
              0u);
    CHECK((g_rdc.status & A2F_RDC_ST_ERR) != 0u &&
              g_rdc.errcode == A2F_RDC_ERR_OP,
          "op __MAX -> ERR_OP");

    hw_reset(0u, 0u, 0u);
    configure(A2F_RDC_OP_SUM32, 3u, 0x2000u, 16u, 1u, 0u);
    CHECK((g_rdc.status & A2F_RDC_ST_ERR) != 0u &&
              g_rdc.errcode == A2F_RDC_ERR_LANES,
          "lanes code 3 -> ERR_LANES");

    hw_reset(0u, 0u, 0u);
    configure(A2F_RDC_OP_SUM32, A2F_RDC_LANES_1, 0x2000u, 0u, 1u, 0u);
    CHECK((g_rdc.status & A2F_RDC_ST_ERR) != 0u &&
              g_rdc.errcode == A2F_RDC_ERR_LEN,
          "len 0 -> ERR_LEN");

    hw_reset(0u, 0u, 0u);
    configure(A2F_RDC_OP_MATCH, A2F_RDC_LANES_1, 0x2000u, 16u, 0u, 0u);
    CHECK((g_rdc.status & A2F_RDC_ST_ERR) != 0u &&
              g_rdc.errcode == A2F_RDC_ERR_GEOM,
          "MATCH patlen 0 -> ERR_GEOM");

    hw_reset(0u, 0u, 0u);
    configure(A2F_RDC_OP_MATCH, A2F_RDC_LANES_1, 0x2000u, 16u, 5u, 0u);
    CHECK((g_rdc.status & A2F_RDC_ST_ERR) != 0u &&
              g_rdc.errcode == A2F_RDC_ERR_GEOM,
          "MATCH patlen 5 -> ERR_GEOM");

    hw_reset(0u, 0u, 0u);
    configure(A2F_RDC_OP_SUM32, A2F_RDC_LANES_1, 0xC000u, 16u, 1u, 0u);
    CHECK((g_rdc.status & A2F_RDC_ST_ERR) != 0u &&
              g_rdc.errcode == A2F_RDC_ERR_RANGE,
          "$C000 source -> ERR_RANGE");

    hw_reset(0u, 0u, 0u);
    configure(A2F_RDC_OP_SUM32, A2F_RDC_LANES_1, 0x0100u, 16u, 1u, 0u);
    CHECK((g_rdc.status & A2F_RDC_ST_ERR) != 0u &&
              g_rdc.errcode == A2F_RDC_ERR_RANGE,
          "$0100 source (below $0200) -> ERR_RANGE");

    /* Clamp at the end of the space. */
    hw_reset(0u, 0u, 0u);
    configure(A2F_RDC_OP_SUM32, A2F_RDC_LANES_1, 0xBF00u, 0x200u, 1u, 0u);
    run();
    CHECK((g_rdc.status & A2F_RDC_ST_CLAMP) != 0u && g_rdc.moved == 0x100u,
          "clamped to $BFFF with CLAMP set");
    CHECK(g_rdc.cycles == a2f_reducer_predict(&g_rdc),
          "clamped run cycles == predict");
}

/* ------------------------------------------------------------------ */
/* Bus safety                                                          */
/* ------------------------------------------------------------------ */

static void test_bus_safety(void)
{
    uint8_t st;

    /* Hostile incoming state: RAMRD aux, 80STORE on. */
    hw_reset(1u, 1u, 0u);
    configure(A2F_RDC_OP_SUM32, A2F_RDC_LANES_4, 0x4000u, 512u, 1u, 0u);
    st = g_rdc.status;
    CHECK((st & A2F_RDC_ST_BUSY) != 0u, "hostile-state run starts");
    run();
    CHECK((g_rdc.status & A2F_RDC_ST_ERR) == 0u, "hostile-state run clean");
    CHECK(g_hw.ramrd == 1u && g_hw.store80 == 1u,
          "every switch restored to the incoming state");
    CHECK(g_hw.store80_on_during_reads == 0u,
          "no stream read ever happens with 80STORE on");
    CHECK(g_hw.data_writes == 0u, "read-only engine: no RAM writes");
    CHECK(g_hw.illegal_switch == 0u,
          "only the RAMRD/80STORE switch addresses are touched");
    CHECK(g_hw.switch_writes == 4u,
          "2 set + 2 restore writes for the hostile state");

    /* No LC switch activity even for an LC source. */
    hw_reset(0u, 0u, 0u);
    configure(A2F_RDC_OP_SUM32, A2F_RDC_LANES_1, 0xD200u, 64u, 1u,
              A2F_RDC_CTRL_LC_EN);
    run();
    CHECK(g_hw.illegal_switch == 0u, "LC source never writes LC switches");
}

/* ------------------------------------------------------------------ */
/* IRQ / abort / locking                                               */
/* ------------------------------------------------------------------ */

static void test_irq_abort(void)
{
    uint8_t v = 0u;

    hw_reset(0u, 0u, 0u);
    configure(A2F_RDC_OP_SUM32, A2F_RDC_LANES_4, 0x4000u, 1024u, 1u,
              A2F_RDC_CTRL_IRQ_EN);
    CHECK((g_rdc.status & A2F_RDC_ST_IRQ) == 0u, "no IRQ while busy");
    run();
    CHECK((g_rdc.status & A2F_RDC_ST_IRQ) != 0u, "IRQ raised at DONE");
    CHECK(a2f_reducer_port_read(&g_rdc, A2F_RDC_EXT_STAT, &v) == 0 &&
              (v & A2F_RDC_ST_IRQ) != 0u,
          "EXT_STAT mirrors IRQ");
    port_w(A2F_RDC_REG_IRQ_ACK, 1u);
    CHECK((g_rdc.status & A2F_RDC_ST_IRQ) == 0u, "IRQ ack clears");

    /* Abort mid-stream. */
    hw_reset(1u, 1u, 0u);
    configure(A2F_RDC_OP_HIST, A2F_RDC_LANES_1, 0x4000u, 4096u, 1u, 0u);
    {
        uint32_t i;
        for (i = 0u; i < 100u; i++) {
            a2f_reducer_cycle(&g_rdc);
        }
    }
    CHECK((g_rdc.status & A2F_RDC_ST_BUSY) != 0u, "still busy before abort");
    port_w(A2F_RDC_REG_CTRL, A2F_RDC_CTRL_ABORT);
    run();
    CHECK((g_rdc.status & (A2F_RDC_ST_DONE | A2F_RDC_ST_ABORTED)) ==
              (A2F_RDC_ST_DONE | A2F_RDC_ST_ABORTED),
          "ABORT -> DONE|ABORTED");
    CHECK(g_rdc.moved < 4096u, "abort stops mid-stream");
    CHECK(g_hw.ramrd == 1u && g_hw.store80 == 1u,
          "abort restores the switches");

    /* Descriptor locked while BUSY. */
    hw_reset(0u, 0u, 0u);
    configure(A2F_RDC_OP_SUM32, A2F_RDC_LANES_1, 0x4000u, 256u, 1u, 0u);
    port_w(A2F_RDC_REG_OP, A2F_RDC_OP_HIST);
    port_w(A2F_RDC_REG_LEN_LO, 0xEEu);
    CHECK(g_rdc.op == A2F_RDC_OP_SUM32 && g_rdc.len == 256u,
          "descriptor locked while BUSY");
    run();
    CHECK(g_rdc.moved == 256u, "locked command completes");
}

/* ------------------------------------------------------------------ */
/* Cycle grid + budget                                                 */
/* ------------------------------------------------------------------ */

static void test_cycles_and_budget(void)
{
    a2f_budget_plan_t plan;

    /* helpers */
    CHECK(a2f_reducer_lane_cost(A2F_RDC_OP_HIST) == 3u &&
              a2f_reducer_lane_cost(A2F_RDC_OP_SUM32) == 1u &&
              a2f_reducer_lane_cost(A2F_RDC_OP_MATCH) == 2u,
          "lane cost table");
    CHECK(a2f_reducer_byte_cycles(A2F_RDC_OP_HIST, 1u) == 3u &&
              a2f_reducer_byte_cycles(A2F_RDC_OP_HIST, 2u) == 2u &&
              a2f_reducer_byte_cycles(A2F_RDC_OP_HIST, 4u) == 1u,
          "HIST scales 3/2/1 cyc/B with 1/2/4 lanes");
    CHECK(a2f_reducer_byte_cycles(A2F_RDC_OP_MATCH, 1u) == 2u &&
              a2f_reducer_byte_cycles(A2F_RDC_OP_MATCH, 2u) == 1u,
          "MATCH scales 2/1");
    CHECK(a2f_reducer_byte_cycles(A2F_RDC_OP_SUM32, 1u) == 1u,
          "SUM32 is bus-bound at any lane count");

    /* exact cycles: SUM32 64 B main, both switches already main */
    hw_reset(0u, 0u, 0u);
    configure(A2F_RDC_OP_SUM32, A2F_RDC_LANES_1, 0x4000u, 64u, 1u, 0u);
    run();
    CHECK(g_rdc.cycles == 12u + 2u + 1u + 4u + 64u + 0u + 6u,
          "SUM32 64 B = 12+2+1 pre + 4 burst + 64 + 6");
    /* HIST 64 B, 1 lane: 3 cyc/B */
    hw_reset(0u, 0u, 0u);
    configure(A2F_RDC_OP_HIST, A2F_RDC_LANES_1, 0x4000u, 64u, 1u, 0u);
    run();
    CHECK(g_rdc.cycles == 12u + 2u + 1u + 4u + 3u * 64u + 6u,
          "HIST 64 B x1 lane = 3 cyc/B");
    /* HIST 64 B, 4 lanes: bus-bound */
    hw_reset(0u, 0u, 0u);
    configure(A2F_RDC_OP_HIST, A2F_RDC_LANES_4, 0x4000u, 64u, 1u, 0u);
    run();
    CHECK(g_rdc.cycles == 12u + 2u + 1u + 4u + 64u + 6u,
          "HIST 64 B x4 lanes = 1 cyc/B");
    /* RAMRD switch costs one cycle when the source is aux */
    hw_reset(0u, 0u, 0u);
    configure(A2F_RDC_OP_SUM32, A2F_RDC_LANES_1, 0x4000u, 64u, 1u,
              A2F_RDC_CTRL_SRC_AUX);
    run();
    CHECK(g_rdc.cycles == 12u + 2u + 1u + 1u + 4u + 64u + 1u + 6u,
          "aux source adds one RAMRD set and one restore cycle");

    /* budget matrix: the 10k reference ships up to 2 lanes with bulkio,
     * 4 lanes only without it; the 12k expansion takes 4 lanes + bulkio. */
    plan.fabric_lut = 10000u;
    plan.video_lut = 3500u;
    plan.mockingboard_lut = 1500u;
    plan.capture_lut = 0u;
    plan.bulkio_lut = A2F_BUDGET_BULKIO_LUT;
    plan.bulkio_ff = A2F_BUDGET_BULKIO_FF;
    plan.reducer_lut = a2f_reducer_lut_for_lanes(1u);
    plan.reducer_ff = a2f_reducer_ff_for_lanes(1u);
    CHECK(a2f_budget_plan_check(&plan) == 1,
          "10k: video+MB+bulkio+reducer(1) = 9350 fits");
    plan.reducer_lut = a2f_reducer_lut_for_lanes(2u);
    plan.reducer_ff = a2f_reducer_ff_for_lanes(2u);
    CHECK(a2f_budget_plan_check(&plan) == 1,
          "10k: 2 lanes = 9900 fits");
    plan.reducer_lut = a2f_reducer_lut_for_lanes(4u);
    plan.reducer_ff = a2f_reducer_ff_for_lanes(4u);
    CHECK(a2f_budget_plan_check(&plan) == 0,
          "10k: 4 lanes = 11000 does not fit");
    CHECK(a2f_reducer_budget_check(10000u, 3500u, 1500u, 0u, 4u) == 1,
          "10k without bulkio: 4 lanes = 8100 fits");
    CHECK(a2f_reducer_budget_check(12000u, 3500u, 1500u, 1u, 4u) == 1,
          "12k: bulkio + 4 lanes = 11000 fits");
    CHECK(a2f_reducer_budget_check(12000u, 3500u, 1500u, 1u, 4u) == 1 &&
              a2f_reducer_budget_check(10000u, 3500u, 1500u, 1u, 4u) == 0,
          "the lane config decides 10k vs 12k");
    plan.fabric_lut = 10000u;
    plan.capture_lut = A2F_BUDGET_CAPTURE_LUT;
    plan.reducer_lut = a2f_reducer_lut_for_lanes(1u);
    plan.reducer_ff = a2f_reducer_ff_for_lanes(1u);
    CHECK(a2f_budget_plan_check(&plan) == 0,
          "10k: trace + bulkio + reducer cannot coexist");
}

/* ------------------------------------------------------------------ */
/* A2-1683: CRC_SEED register and multi-window CRC-32                  */
/* ------------------------------------------------------------------ */

static uint32_t run_crc_window(uint16_t addr, uint16_t len, uint32_t seed)
{
    port_w(A2F_RDC_REG_OP, A2F_RDC_OP_CRC32);
    port_w(A2F_RDC_REG_LANES, A2F_RDC_LANES_1);
    port_w(A2F_RDC_REG_SRC_LO, (uint8_t)(addr & 0xFFu));
    port_w(A2F_RDC_REG_SRC_HI, (uint8_t)(addr >> 8));
    port_w(A2F_RDC_REG_LEN_LO, (uint8_t)(len & 0xFFu));
    port_w(A2F_RDC_REG_LEN_HI, (uint8_t)(len >> 8));
    port_w(A2F_RDC_REG_CRC_SEED, (uint8_t)(seed & 0xFFu));
    port_w((uint8_t)(A2F_RDC_REG_CRC_SEED + 1u),
           (uint8_t)((seed >> 8) & 0xFFu));
    port_w((uint8_t)(A2F_RDC_REG_CRC_SEED + 2u),
           (uint8_t)((seed >> 16) & 0xFFu));
    port_w((uint8_t)(A2F_RDC_REG_CRC_SEED + 3u),
           (uint8_t)((seed >> 24) & 0xFFu));
    port_w(A2F_RDC_REG_CTRL, A2F_RDC_CTRL_START);
    run();
    return port_r32(A2F_RDC_REG_LANE_HASH);
}

static void test_crc_seed(void)
{
    uint16_t addr = 0x4000u;
    uint16_t len = 1024u;
    uint32_t whole, c1, c2;

    hw_reset(0u, 0u, 0u);
    CHECK(port_r32(A2F_RDC_REG_CRC_SEED) == 0xFFFFFFFFu, "CRC_SEED default");
    port_w(A2F_RDC_REG_CRC_SEED, 0x78u);
    port_w((uint8_t)(A2F_RDC_REG_CRC_SEED + 1u), 0x56u);
    port_w((uint8_t)(A2F_RDC_REG_CRC_SEED + 2u), 0x34u);
    port_w((uint8_t)(A2F_RDC_REG_CRC_SEED + 3u), 0x12u);
    CHECK(port_r32(A2F_RDC_REG_CRC_SEED) == 0x12345678u,
          "CRC_SEED round-trip");
    CHECK((A2F_RDC_CAP_ALL & A2F_RDC_CAP_SEED) != 0u, "CAPS advertises SEED");

    hw_reset(0u, 0u, 0u);
    load_stream_main(addr, len, 0u);
    whole = run_crc_window(addr, len, 0xFFFFFFFFu);

    hw_reset(0u, 0u, 0u);
    load_stream_main(addr, len, 0u);
    c1 = run_crc_window(addr, (uint16_t)(len / 2u), 0xFFFFFFFFu);
    c2 = run_crc_window((uint16_t)(addr + len / 2u), (uint16_t)(len / 2u),
                        c1 ^ 0xFFFFFFFFu);
    CHECK(c2 == whole, "two seeded windows == one window");

    {
        a2f_reducer_result_t r;
        a2f_reducer_sw_run(A2F_RDC_OP_CRC32, stream_buf(addr),
                           (uint16_t)(len / 2u), kpat, kmask_exact, 1u, &r);
        CHECK(c1 == r.crc, "seeded first window == whole-stream oracle");
    }
}

/* ------------------------------------------------------------------ */
/* A2-1688: configurable two-lane streaming                            */
/* ------------------------------------------------------------------ */

static void write32(uint8_t idx, uint32_t v)
{
    port_w(idx, (uint8_t)(v & 0xFFu));
    port_w((uint8_t)(idx + 1u), (uint8_t)((v >> 8) & 0xFFu));
    port_w((uint8_t)(idx + 2u), (uint8_t)((v >> 16) & 0xFFu));
    port_w((uint8_t)(idx + 3u), (uint8_t)((v >> 24) & 0xFFu));
}

static void run_lanes(uint16_t addr, uint16_t len, uint8_t cfg, uint32_t s0,
                      uint32_t s1)
{
    port_w(A2F_RDC_REG_OP, A2F_RDC_OP_LANES);
    port_w(A2F_RDC_REG_LANES, A2F_RDC_LANES_1);
    port_w(A2F_RDC_REG_LANECFG, cfg);
    write32(A2F_RDC_REG_CRC_SEED, s0);
    write32(A2F_RDC_REG_LANE1_SEED, s1);
    port_w(A2F_RDC_REG_SRC_LO, (uint8_t)(addr & 0xFFu));
    port_w(A2F_RDC_REG_SRC_HI, (uint8_t)(addr >> 8));
    port_w(A2F_RDC_REG_LEN_LO, (uint8_t)(len & 0xFFu));
    port_w(A2F_RDC_REG_LEN_HI, (uint8_t)(len >> 8));
    port_w(A2F_RDC_REG_CTRL, A2F_RDC_CTRL_START);
    run();
}

static void test_lanes_config(void)
{
    uint16_t addr = 0x4000u;
    uint16_t len = 1024u;
    uint32_t exp0, exp1;
    uint8_t cfg;

    hw_reset(0u, 0u, 0u);
    CHECK(port_r(A2F_RDC_REG_CAPS2) == A2F_RDC_CAP2_ALL, "CAPS2 advertises lanes");

    cfg = A2F_RDC_LANECFG(A2F_RDC_LANE_CRC32, A2F_RDC_LANE_ADLER32);
    port_w(A2F_RDC_REG_LANECFG, cfg);
    CHECK(g_rdc.lane_cfg == cfg, "LANECFG write");
    write32(A2F_RDC_REG_LANE1_SEED, 0x12345678u);
    CHECK(port_r32(A2F_RDC_REG_LANE1_SEED) == 0x12345678u,
          "LANE1_SEED round-trip");

    /* Standalone seeded ADLER32 vs the oracle. */
    hw_reset(0u, 0u, 0u);
    load_stream_main(addr, len, 0u);
    write32(A2F_RDC_REG_CRC_SEED, 1u); /* A = 1, B = 0 */
    port_w(A2F_RDC_REG_OP, A2F_RDC_OP_ADLER32);
    port_w(A2F_RDC_REG_LANES, A2F_RDC_LANES_1);
    port_w(A2F_RDC_REG_SRC_LO, (uint8_t)(addr & 0xFFu));
    port_w(A2F_RDC_REG_SRC_HI, (uint8_t)(addr >> 8));
    port_w(A2F_RDC_REG_LEN_LO, (uint8_t)(len & 0xFFu));
    port_w(A2F_RDC_REG_LEN_HI, (uint8_t)(len >> 8));
    port_w(A2F_RDC_REG_CTRL, A2F_RDC_CTRL_START);
    run();
    CHECK((g_rdc.status & A2F_RDC_ST_ERR) == 0u, "ADLER32 completes");
    {
        a2f_reducer_result_t r;
        a2f_reducer_sw_run(A2F_RDC_OP_ADLER32, stream_buf(addr), len, kpat,
                           kmask_exact, 1u, &r);
        CHECK(port_r32(A2F_RDC_REG_LANE_HASH) == r.adler,
              "ADLER32 == whole-stream oracle");
    }

    /* Dual CRC32 + ADLER32 in one pass. */
    hw_reset(0u, 0u, 0u);
    load_stream_main(addr, len, 0u);
    run_lanes(addr, len, cfg, 0xFFFFFFFFu, 1u);
    CHECK((g_rdc.status & A2F_RDC_ST_ERR) == 0u, "dual lanes complete");
    a2f_reducer_sw_lanes_run(cfg, stream_buf(addr), len, 0xFFFFFFFFu, 1u,
                             &exp0, &exp1);
    CHECK(port_r32(A2F_RDC_REG_LANE_HASH) == exp0, "dual lane0 CRC32");
    CHECK(port_r32(A2F_RDC_REG_LANE1_HASH) == exp1, "dual lane1 ADLER32");

    /* A second pair: XOR32 + FNV1A32. */
    cfg = A2F_RDC_LANECFG(A2F_RDC_LANE_XOR32, A2F_RDC_LANE_FNV1A32);
    hw_reset(0u, 0u, 0u);
    load_stream_main(addr, len, 0u);
    run_lanes(addr, len, cfg, 0u, 0x811C9DC5u);
    CHECK((g_rdc.status & A2F_RDC_ST_ERR) == 0u, "xor/fnv lanes complete");
    a2f_reducer_sw_lanes_run(cfg, stream_buf(addr), len, 0u, 0x811C9DC5u,
                             &exp0, &exp1);
    CHECK(port_r32(A2F_RDC_REG_LANE_HASH) == exp0, "dual lane0 XOR32");
    CHECK(port_r32(A2F_RDC_REG_LANE1_HASH) == exp1, "dual lane1 FNV1A32");

    /* The lane cost model follows the slower lane. */
    CHECK(a2f_reducer_lanecfg_byte_cycles(cfg, 1u) ==
              A2F_RDC_LANE_COST_HASH,
          "XOR+FNV cost = 1");
    CHECK(a2f_reducer_lanecfg_byte_cycles(
              A2F_RDC_LANECFG(A2F_RDC_LANE_CRC32, A2F_RDC_LANE_ADLER32),
              1u) == A2F_RDC_LANE_COST_ADLER,
          "CRC+ADLER cost = 2");
}

int main(void)
{
    test_identity_port();
    test_crc_seed();
    test_lanes_config();
    test_ops_matrix();
    test_match_patterns();
    test_aux_lc_sources();
    test_refusals();
    test_bus_safety();
    test_irq_abort();
    test_cycles_and_budget();
    printf("reducer: %d checks, %d failures\n", checks, failures);
    if (failures == 0) {
        printf("PASS\n");
        return 0;
    }
    printf("FAIL\n");
    return 1;
}
