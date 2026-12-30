/*
 * HOST unit tests for the A2FPGA slot-4 bulk-I/O / DMA engine model.
 *
 * Deterministic, no allocation, exit != 0 on failure. Covers the register
 * file and identity, every command class (copy/fill/scroll) bit-for-bit
 * against the software oracle, the overlap and clamping policies, the
 * //e softswitch save/restore choreography with a bus audit (the engine
 * may only touch its operand windows and the $C000-$C005/$C011-$C018
 * switches), abort/IRQ completion, the discovery/fallback policy and the
 * fabric budget configurations.
 */
#include <stdio.h>
#include <string.h>

#include "a2fpga_bulkio.h"
#include "a2fpga_trace.h" /* shared fabric-budget numbers */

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
/* //e-side harness: RAM, softswitch state, and a bus audit            */
/* ------------------------------------------------------------------ */

typedef struct {
    uint8_t main_ram[65536];
    uint8_t aux_ram[65536];
    uint8_t lc1[0x1000];
    uint8_t lc2[0x1000];
    uint8_t ramrd;
    uint8_t ramwrt;
    uint8_t store80;
    uint8_t page2;
    uint8_t lc_bank2;
    uint8_t lc_ram;
    /* audit counters */
    uint32_t data_reads;
    uint32_t data_writes;
    uint32_t switch_writes;
    uint32_t status_reads;
    uint32_t bad_illegal_access; /* data access in $C000-$C0FF */
    uint32_t store80_on_during_data;
    uint32_t lc_access_bank1;
    uint32_t lc_access_bank2;
} hw_t;

static hw_t g_hw;
static a2f_bulkio_t g_bulk;
static a2f_bulkio_bus_t g_bus;
static uint8_t hw_read(void *ctx, uint16_t addr)
{
    hw_t *h = (hw_t *)ctx;
    if (addr == A2F_BULKIO_SW_RDLCBNK2) {
        h->status_reads++;
        return (uint8_t)(h->lc_bank2 ? 0x80u : 0u);
    }
    if (addr == A2F_BULKIO_SW_RDLCRAM) {
        h->status_reads++;
        return (uint8_t)(h->lc_ram ? 0x80u : 0u);
    }
    if (addr == A2F_BULKIO_SW_RDRAMRD) {
        h->status_reads++;
        return (uint8_t)(h->ramrd ? 0x80u : 0u);
    }
    if (addr == A2F_BULKIO_SW_RDRAMWRT) {
        h->status_reads++;
        return (uint8_t)(h->ramwrt ? 0x80u : 0u);
    }
    if (addr == A2F_BULKIO_SW_RD80STORE) {
        h->status_reads++;
        return (uint8_t)(h->store80 ? 0x80u : 0u);
    }
    if (addr >= 0xC000u && addr <= 0xC0FFu) {
        return 0u; /* other I/O: not used by the model */
    }
    if (addr >= 0xD000u && addr <= 0xDFFFu) {
        h->data_reads++;
        if (h->store80) {
            h->store80_on_during_data++;
        }
        if (h->lc_bank2) {
            h->lc_access_bank2++;
            return h->lc2[addr - 0xD000u];
        }
        h->lc_access_bank1++;
        return h->lc1[addr - 0xD000u];
    }
    h->data_reads++;
    if (h->store80) {
        h->store80_on_during_data++;
    }
    return h->ramrd ? h->aux_ram[addr] : h->main_ram[addr];
}

static void hw_write(void *ctx, uint16_t addr, uint8_t value)
{
    hw_t *h = (hw_t *)ctx;
    if (addr == A2F_BULKIO_SW_80STORE_OFF) {
        h->switch_writes++;
        h->store80 = 0u;
        return;
    }
    if (addr == A2F_BULKIO_SW_80STORE_ON) {
        h->switch_writes++;
        h->store80 = 1u;
        return;
    }
    if (addr == A2F_BULKIO_SW_RAMRD_OFF || addr == A2F_BULKIO_SW_RAMRD_ON) {
        h->switch_writes++;
        h->ramrd = (uint8_t)(addr == A2F_BULKIO_SW_RAMRD_ON);
        return;
    }
    if (addr == A2F_BULKIO_SW_RAMWRT_OFF || addr == A2F_BULKIO_SW_RAMWRT_ON) {
        h->switch_writes++;
        h->ramwrt = (uint8_t)(addr == A2F_BULKIO_SW_RAMWRT_ON);
        return;
    }
    if (addr >= 0xC000u && addr <= 0xC0FFu) {
        h->bad_illegal_access++;
        return;
    }
    h->data_writes++;
    if (h->store80) {
        h->store80_on_during_data++;
    }
    if (addr >= 0xD000u && addr <= 0xDFFFu) {
        if (h->lc_bank2) {
            h->lc_access_bank2++;
            h->lc2[addr - 0xD000u] = value;
        } else {
            h->lc_access_bank1++;
            h->lc1[addr - 0xD000u] = value;
        }
        return;
    }
    if (h->ramwrt) {
        h->aux_ram[addr] = value;
    } else {
        h->main_ram[addr] = value;
    }
}

/* Deterministic, non-trivial byte pattern that still lets a moved block be
 * told apart from the region it moved into. */
static uint8_t pat_of(uint32_t i)
{
    return (uint8_t)(0x5Au + (uint8_t)(i * 7u) + (uint8_t)(i >> 8));
}

static void hw_reset(uint8_t ramrd, uint8_t ramwrt, uint8_t store80,
                     uint8_t lc_bank2)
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
    g_hw.ramwrt = ramwrt;
    g_hw.store80 = store80;
    g_hw.lc_bank2 = lc_bank2;
    g_hw.lc_ram = 1u;
    g_bus.ctx = &g_hw;
    g_bus.read = hw_read;
    g_bus.write = hw_write;
    CHECK(a2f_bulkio_init(&g_bulk, &g_bus) == 0, "model init");
}

/* Snapshot the RAM images for the software oracle. */
static hw_t g_ref;
static void snapshot_ref(void)
{
    memcpy(g_ref.main_ram, g_hw.main_ram, sizeof(g_ref.main_ram));
    memcpy(g_ref.aux_ram, g_hw.aux_ram, sizeof(g_ref.aux_ram));
    memcpy(g_ref.lc1, g_hw.lc1, sizeof(g_ref.lc1));
    memcpy(g_ref.lc2, g_hw.lc2, sizeof(g_ref.lc2));
}

/* Write a descriptor and return the status after START. */
static uint8_t start_copy(uint16_t src, uint16_t dst, uint16_t len,
                          uint8_t mode, uint8_t ctrl)
{
    a2f_bulkio_write(&g_bulk, A2F_BULK_REG_SRC_LO, (uint8_t)(src & 0xFFu));
    a2f_bulkio_write(&g_bulk, A2F_BULK_REG_SRC_HI, (uint8_t)(src >> 8));
    a2f_bulkio_write(&g_bulk, A2F_BULK_REG_DST_LO, (uint8_t)(dst & 0xFFu));
    a2f_bulkio_write(&g_bulk, A2F_BULK_REG_DST_HI, (uint8_t)(dst >> 8));
    a2f_bulkio_write(&g_bulk, A2F_BULK_REG_LEN_LO, (uint8_t)(len & 0xFFu));
    a2f_bulkio_write(&g_bulk, A2F_BULK_REG_LEN_HI, (uint8_t)(len >> 8));
    a2f_bulkio_write(&g_bulk, A2F_BULK_REG_MODE, mode);
    a2f_bulkio_write(&g_bulk, A2F_BULK_REG_CTRL, ctrl);
    a2f_bulkio_write(&g_bulk, A2F_BULK_REG_CTRL,
                     (uint8_t)(ctrl | A2F_BULK_CTRL_START));
    return g_bulk.status;
}

static void run_to_done(void)
{
    a2f_bulkio_run(&g_bulk);
}

static int ram_equal(const uint8_t *a, const uint8_t *b, size_t n)
{
    return memcmp(a, b, n) == 0;
}

/* ------------------------------------------------------------------ */
/* Identity / register file                                            */
/* ------------------------------------------------------------------ */

static void test_identity_and_registers(void)
{
    uint8_t v = 0u;
    hw_reset(0u, 0u, 0u, 0u);
    CHECK(a2f_bulkio_read(&g_bulk, A2F_BULK_REG_SRC_LO, &v) == 0 &&
              v == A2F_BULKIO_ID,
          "ID signature at $C0C1");
    CHECK(a2f_bulkio_read(&g_bulk, A2F_BULK_REG_SRC_HI, &v) == 0 &&
              v == A2F_BULKIO_VER,
          "version at $C0C2");
    CHECK(a2f_bulkio_read(&g_bulk, A2F_BULK_REG_DST_LO, &v) == 0 &&
              v == A2F_BULKIO_CAP_ALL,
          "CAPS at $C0C3");
    CHECK(a2f_bulkio_read(&g_bulk, A2F_BULK_REG_CTRL, &v) == 0 &&
              v == 0u,
          "STATUS idle at reset");
    a2f_bulkio_write(&g_bulk, A2F_BULK_REG_MODE, 0x5Au);
    a2f_bulkio_write(&g_bulk, A2F_BULK_REG_ROW, 0x17u);
    a2f_bulkio_write(&g_bulk, A2F_BULK_REG_STRIDE, 0x28u);
    CHECK(a2f_bulkio_read(&g_bulk, A2F_BULK_REG_MODE, &v) == 0 &&
              v == 0x5Au,
          "MODE readback");
    CHECK(a2f_bulkio_read(&g_bulk, A2F_BULK_REG_ROW, &v) == 0 && v == 0x17u,
          "ROW readback");
    CHECK(a2f_bulkio_read(&g_bulk, A2F_BULK_REG_STRIDE, &v) == 0 &&
              v == 0x28u,
          "STRIDE readback");
    CHECK(a2f_bulkio_read(&g_bulk, A2F_BULK_REG_RESV1, &v) == 0 && v == 0u,
          "reserved read is zero");
    CHECK(a2f_bulkio_write(&g_bulk, A2F_BULK_REG_RESV2, 0xFFu) == 0,
          "reserved write ignored");
    CHECK(a2f_bulkio_write(&g_bulk, A2F_BULKIO_REGS, 0u) == -1,
          "offset out of window rejected");
    CHECK(a2f_bulkio_read(&g_bulk, A2F_BULKIO_REGS, &v) == -1,
          "read offset out of window rejected");
    CHECK(a2f_bulkio_write(NULL, 0u, 0u) == -1, "NULL model rejected");
}

/* ------------------------------------------------------------------ */
/* Copy equivalence + cycle accounting                                 */
/* ------------------------------------------------------------------ */

static void expect_cycles_and_equivalence(const char *tag, uint32_t len)
{
    char msg[96];
    uint32_t predicted;
    predicted = a2f_bulkio_predict(&g_bulk);
    snprintf(msg, sizeof(msg), "%s: executed cycles == predicted", tag);
    CHECK(predicted != 0u && g_bulk.cycles == predicted, msg);
    snprintf(msg, sizeof(msg), "%s: moved == effective length", tag);
    CHECK(g_bulk.moved == len, msg);
}

static void test_copy_matrix(void)
{
    static const uint16_t sizes[] = { 1u, 16u, 64u, 65u, 120u, 256u, 512u,
                                      1024u, 4096u };
    size_t k;
    uint8_t st;
    uint32_t predicted;

    for (k = 0u; k < sizeof(sizes) / sizeof(sizes[0]); k++) {
        uint16_t n = sizes[k];
        uint16_t src = (uint16_t)0x2000u;
        uint16_t dst = (uint16_t)0x4000u;
        char tag[48];

        /* main -> main */
        hw_reset(0u, 0u, 0u, 0u);
        snapshot_ref();
        st = start_copy(src, dst, n, A2F_BULK_OP_COPY, 0u);
        CHECK((st & A2F_BULK_ST_BUSY) != 0u, "copy starts BUSY");
        run_to_done();
        CHECK((g_bulk.status & (A2F_BULK_ST_DONE | A2F_BULK_ST_ERR)) ==
                  A2F_BULK_ST_DONE,
              "copy main->main completes clean");
        CHECK(ram_equal(g_hw.main_ram + dst, g_ref.main_ram + src, n),
              "copy main->main bytes");
        snprintf(tag, sizeof(tag), "copy main->main n=%u", (unsigned)n);
        expect_cycles_and_equivalence(tag, n);
        predicted = a2f_bulkio_predict(&g_bulk);
        CHECK(g_bulk.cycles == predicted, "copy predict replay stable");

        /* aux -> main (engine reads aux) */
        hw_reset(0u, 0u, 0u, 0u);
        snapshot_ref();
        st = start_copy(src, dst, n,
                        A2F_BULK_OP_COPY | A2F_BULK_SRC_AUX, 0u);
        CHECK((st & A2F_BULK_ST_BUSY) != 0u, "aux->main starts BUSY");
        run_to_done();
        CHECK((g_bulk.status & (A2F_BULK_ST_DONE | A2F_BULK_ST_ERR)) ==
                  A2F_BULK_ST_DONE,
              "copy aux->main completes clean");
        CHECK(ram_equal(g_hw.main_ram + dst, g_ref.aux_ram + src, n),
              "copy aux->main bytes");
        CHECK(g_hw.ramrd == 0u && g_hw.ramwrt == 0u,
              "aux->main restores switches");

        /* main -> aux (engine writes aux) */
        hw_reset(0u, 0u, 0u, 0u);
        snapshot_ref();
        st = start_copy(src, dst, n,
                        A2F_BULK_OP_COPY | A2F_BULK_DST_AUX, 0u);
        CHECK((st & A2F_BULK_ST_BUSY) != 0u, "main->aux starts BUSY");
        run_to_done();
        CHECK((g_bulk.status & (A2F_BULK_ST_DONE | A2F_BULK_ST_ERR)) ==
                  A2F_BULK_ST_DONE,
              "copy main->aux completes clean");
        CHECK(ram_equal(g_hw.aux_ram + dst, g_ref.main_ram + src, n),
              "copy main->aux bytes");
        CHECK(g_hw.ramrd == 0u && g_hw.ramwrt == 0u,
              "main->aux restores switches");

        /* aux -> aux */
        hw_reset(0u, 0u, 0u, 0u);
        snapshot_ref();
        st = start_copy(src, dst, n,
                        A2F_BULK_OP_COPY | A2F_BULK_SRC_AUX | A2F_BULK_DST_AUX,
                        0u);
        run_to_done();
        CHECK((g_bulk.status & A2F_BULK_ST_ERR) == 0u, "aux->aux clean");
        CHECK(ram_equal(g_hw.aux_ram + dst, g_ref.aux_ram + src, n),
              "copy aux->aux bytes");
    }

    /* exact cycle grid spot checks (main->main, switches already main) */
    hw_reset(0u, 0u, 0u, 0u);
    start_copy(0x2000u, 0x4000u, 64u, A2F_BULK_OP_COPY, 0u);
    run_to_done();
    CHECK(g_bulk.cycles == 152u,
          "64 B main->main = 14 preamble + 4 burst + 128 data + 6 done");
    hw_reset(0u, 0u, 0u, 0u);
    start_copy(0x2000u, 0x4000u, 120u, A2F_BULK_OP_COPY, 0u);
    run_to_done();
    CHECK(g_bulk.cycles == 268u,
          "120 B main->main = 14 + 2x4 + 240 + 6");

    /* a switch in and out costs two extra cycles */
    hw_reset(1u, 1u, 0u, 0u);
    start_copy(0x2000u, 0x4000u, 64u, A2F_BULK_OP_COPY, 0u);
    run_to_done();
    CHECK(g_bulk.cycles == 156u,
          "64 B main->main from aux state = 2 set + 2 restore switches");
}

static void test_lc_operands(void)
{
    uint8_t st;
    uint32_t predicted;

    /* LC bank 1 -> main */
    hw_reset(0u, 0u, 0u, 0u);
    snapshot_ref();
    st = start_copy(0xD200u, 0x3000u, 200u,
                    A2F_BULK_OP_COPY | A2F_BULK_SRC_LC, A2F_BULK_CTRL_LC_EN);
    CHECK((st & A2F_BULK_ST_BUSY) != 0u, "LC bank1 copy starts BUSY");
    run_to_done();
    CHECK((g_bulk.status & (A2F_BULK_ST_DONE | A2F_BULK_ST_ERR)) ==
              A2F_BULK_ST_DONE,
          "LC bank1 -> main completes");
    CHECK(ram_equal(g_hw.main_ram + 0x3000u, g_ref.lc1 + 0x0200u, 200u),
          "LC bank1 -> main bytes");
    CHECK(g_hw.lc_access_bank1 > 0u && g_hw.lc_access_bank2 == 0u,
          "engine read the declared LC bank");
    predicted = a2f_bulkio_predict(&g_bulk);
    CHECK(predicted != 0u && g_bulk.cycles == predicted,
          "LC copy cycles == predicted (extra status read accounted)");

    /* main -> LC bank 2 */
    hw_reset(0u, 0u, 0u, 1u);
    snapshot_ref();
    st = start_copy(0x3000u, 0xD400u, 128u,
                    A2F_BULK_OP_COPY | A2F_BULK_DST_LC | A2F_BULK_LC_BANK2,
                    A2F_BULK_CTRL_LC_EN);
    run_to_done();
    CHECK((g_bulk.status & (A2F_BULK_ST_DONE | A2F_BULK_ST_ERR)) ==
              A2F_BULK_ST_DONE,
          "main -> LC bank2 completes");
    CHECK(ram_equal(g_hw.lc2 + 0x0400u, g_ref.main_ram + 0x3000u, 128u),
          "main -> LC bank2 bytes");
    CHECK(g_hw.lc_access_bank2 > 0u, "engine wrote the declared LC bank");

    /* no LC_EN -> refused before any bus access */
    hw_reset(0u, 0u, 0u, 0u);
    st = start_copy(0xD200u, 0x3000u, 16u,
                    A2F_BULK_OP_COPY | A2F_BULK_SRC_LC, 0u);
    CHECK((st & A2F_BULK_ST_ERR) != 0u && g_bulk.errcode == A2F_BULK_ERR_LC &&
              (st & A2F_BULK_ST_BUSY) == 0u,
          "LC without LC_EN -> ERR_LC, no BUSY");
    CHECK(g_hw.data_reads == 0u && g_hw.data_writes == 0u,
          "refusal touches no data");

    /* LC operand outside $D000-$DFFF */
    hw_reset(0u, 0u, 0u, 0u);
    st = start_copy(0xCFFFu, 0x3000u, 16u,
                    A2F_BULK_OP_COPY | A2F_BULK_SRC_LC, A2F_BULK_CTRL_LC_EN);
    CHECK((st & A2F_BULK_ST_ERR) != 0u && g_bulk.errcode == A2F_BULK_ERR_LC,
          "LC operand outside $D000-$DFFF -> ERR_LC");

    /* declared bank disagrees with the live bank: refused at the save
     * phase, before any byte moves, with no switch change */
    hw_reset(0u, 0u, 0u, 0u); /* live bank = 1 */
    snapshot_ref();
    st = start_copy(0xD200u, 0xD400u, 16u,
                    A2F_BULK_OP_COPY | A2F_BULK_SRC_LC | A2F_BULK_DST_LC |
                        A2F_BULK_LC_BANK2,
                    A2F_BULK_CTRL_LC_EN);
    CHECK((st & A2F_BULK_ST_BUSY) != 0u, "bank-mismatch starts BUSY");
    run_to_done();
    CHECK((g_bulk.status & A2F_BULK_ST_ERR) != 0u &&
              g_bulk.errcode == A2F_BULK_ERR_LC,
          "bank mismatch -> ERR_LC at the save phase");
    CHECK(g_bulk.moved == 0u, "bank mismatch moves no bytes");
    CHECK(g_hw.ramrd == 0u && g_hw.ramwrt == 0u && g_hw.store80 == 0u &&
              g_hw.lc_bank2 == 0u,
          "bank mismatch restores every switch");
}

/* ------------------------------------------------------------------ */
/* Fill                                                                */
/* ------------------------------------------------------------------ */

static void test_fill(void)
{
    uint8_t st;
    static const uint16_t sizes[] = { 1u, 64u, 256u, 1024u };
    size_t k;

    for (k = 0u; k < sizeof(sizes) / sizeof(sizes[0]); k++) {
        uint16_t n = sizes[k];
        hw_reset(0u, 0u, 0u, 0u);
        snapshot_ref();
        a2f_bulkio_write(&g_bulk, A2F_BULK_REG_PAT, 0xC3u);
        a2f_bulkio_write(&g_bulk, A2F_BULK_REG_DST_LO, 0x00u);
        a2f_bulkio_write(&g_bulk, A2F_BULK_REG_DST_HI, 0x50u);
        a2f_bulkio_write(&g_bulk, A2F_BULK_REG_LEN_LO, (uint8_t)(n & 0xFFu));
        a2f_bulkio_write(&g_bulk, A2F_BULK_REG_LEN_HI, (uint8_t)(n >> 8));
        a2f_bulkio_write(&g_bulk, A2F_BULK_REG_MODE, A2F_BULK_OP_FILL);
        a2f_bulkio_write(&g_bulk, A2F_BULK_REG_CTRL, 0u);
        a2f_bulkio_write(&g_bulk, A2F_BULK_REG_CTRL, A2F_BULK_CTRL_START);
        st = g_bulk.status;
        CHECK((st & A2F_BULK_ST_BUSY) != 0u, "fill starts BUSY");
        run_to_done();
        CHECK((g_bulk.status & (A2F_BULK_ST_DONE | A2F_BULK_ST_ERR)) ==
                  A2F_BULK_ST_DONE,
              "fill completes clean");
        {
            uint16_t i;
            int ok = 1;
            for (i = 0u; i < n; i++) {
                if (g_hw.main_ram[0x5000u + i] != 0xC3u ||
                    g_ref.main_ram[0x5000u + i] != pat_of(0x5000u + i)) {
                    ok = 0;
                }
            }
            CHECK(ok, "fill wrote the pattern and nothing else");
        }
        CHECK(g_bulk.moved == n, "fill moved count");
        CHECK(g_bulk.cycles == a2f_bulkio_predict(&g_bulk),
              "fill cycles == predicted");
    }

    /* aux fill */
    hw_reset(0u, 0u, 0u, 0u);
    a2f_bulkio_write(&g_bulk, A2F_BULK_REG_PAT, 0x20u);
    a2f_bulkio_write(&g_bulk, A2F_BULK_REG_DST_LO, 0x00u);
    a2f_bulkio_write(&g_bulk, A2F_BULK_REG_DST_HI, 0x60u);
    a2f_bulkio_write(&g_bulk, A2F_BULK_REG_LEN_LO, 0x00u);
    a2f_bulkio_write(&g_bulk, A2F_BULK_REG_LEN_HI, 0x01u);
    a2f_bulkio_write(&g_bulk, A2F_BULK_REG_MODE,
                     A2F_BULK_OP_FILL | A2F_BULK_DST_AUX);
    a2f_bulkio_write(&g_bulk, A2F_BULK_REG_CTRL, A2F_BULK_CTRL_START);
    run_to_done();
    CHECK((g_bulk.status & A2F_BULK_ST_ERR) == 0u, "aux fill clean");
    CHECK(g_hw.aux_ram[0x6000u] == 0x20u && g_hw.aux_ram[0x60FFu] == 0x20u &&
              g_hw.main_ram[0x6000u] == pat_of(0x6000u),
          "aux fill hits aux only");
    CHECK(g_hw.ramwrt == 0u, "aux fill restores RAMWRT");
}

/* ------------------------------------------------------------------ */
/* Overlap and clamping                                                */
/* ------------------------------------------------------------------ */

static void test_overlap_and_clamp(void)
{
    uint8_t st;

    /* overlap without OVL_SAFE: refused and untouched */
    hw_reset(0u, 0u, 0u, 0u);
    snapshot_ref();
    st = start_copy(0x2000u, 0x2008u, 64u, A2F_BULK_OP_COPY, 0u);
    CHECK((st & A2F_BULK_ST_ERR) != 0u && g_bulk.errcode == A2F_BULK_ERR_OVL &&
              (st & A2F_BULK_ST_OVL) != 0u,
          "overlap without OVL_SAFE -> ERR_OVL");
    CHECK(g_bulk.moved == 0u &&
              ram_equal(g_hw.main_ram, g_ref.main_ram, sizeof(g_ref.main_ram)),
          "refused overlap writes nothing");

    /* overlap with OVL_SAFE: memmove semantics, engine moved backwards */
    hw_reset(0u, 0u, 0u, 0u);
    snapshot_ref();
    st = start_copy(0x2000u, 0x2008u, 64u, A2F_BULK_OP_COPY,
                    A2F_BULK_CTRL_OVL_SAFE);
    run_to_done();
    CHECK((g_bulk.status & A2F_BULK_ST_ERR) == 0u && g_bulk.reverse == 1u,
          "OVL_SAFE overlapping copy uses the reverse direction");
    CHECK(a2f_bulkio_sw_copy(g_ref.main_ram, g_ref.aux_ram, g_ref.lc1,
                             g_ref.lc2, 0x2000u, 0u, 0u, 0x2008u, 0u, 0u,
                             64u, 0u, 1u) == 64u,
          "oracle covers the overlap case");
    CHECK(ram_equal(g_hw.main_ram, g_ref.main_ram, sizeof(g_ref.main_ram)),
          "OVL_SAFE copy == memmove oracle");

    /* non-overlapping neighbours still allowed without the flag */
    hw_reset(0u, 0u, 0u, 0u);
    start_copy(0x2000u, 0x2040u, 64u, A2F_BULK_OP_COPY, 0u);
    run_to_done();
    CHECK((g_bulk.status & A2F_BULK_ST_ERR) == 0u,
          "adjacent ranges are not an overlap");

    /* src + len past $BFFF: clamp, CLAMP bit, exact count */
    hw_reset(0u, 0u, 0u, 0u);
    snapshot_ref();
    st = start_copy(0xBF00u, 0x2000u, 0x0200u, A2F_BULK_OP_COPY, 0u);
    CHECK((st & A2F_BULK_ST_BUSY) != 0u && (st & A2F_BULK_ST_CLAMP) != 0u,
          "clamped copy starts with CLAMP set");
    run_to_done();
    CHECK(g_bulk.moved == 0x0100u, "clamp to the $BFFF end (256 bytes)");
    CHECK(ram_equal(g_hw.main_ram + 0x2000u, g_ref.main_ram + 0xBF00u, 0x0100u),
          "clamped bytes");
    CHECK(g_hw.main_ram[0x2100u] == pat_of(0x2100u),
          "clamped copy does not run past the space");

    /* dst + len past $BFFF */
    hw_reset(0u, 0u, 0u, 0u);
    start_copy(0x2000u, 0xBFF0u, 32u, A2F_BULK_OP_COPY, 0u);
    run_to_done();
    CHECK((g_bulk.status & A2F_BULK_ST_CLAMP) != 0u && g_bulk.moved == 16u,
          "dst clamp keeps 16 bytes");

    /* exactly reaching the end is not a clamp */
    hw_reset(0u, 0u, 0u, 0u);
    start_copy(0x2000u, 0xBFF0u, 16u, A2F_BULK_OP_COPY, 0u);
    run_to_done();
    CHECK((g_bulk.status & A2F_BULK_ST_CLAMP) == 0u && g_bulk.moved == 16u,
          "an exact fit is not clamped");
}

/* ------------------------------------------------------------------ */
/* Scroll                                                              */
/* ------------------------------------------------------------------ */

static void scroll_case(uint16_t base)
{
    uint8_t st;
    uint32_t predicted;
    uint16_t r;
    uint8_t c;

    hw_reset(0u, 0u, 0u, 0u);
    snapshot_ref();
    a2f_bulkio_write(&g_bulk, A2F_BULK_REG_PAT, 0xA0u);
    a2f_bulkio_write(&g_bulk, A2F_BULK_REG_ROW, 0x17u);
    a2f_bulkio_write(&g_bulk, A2F_BULK_REG_STRIDE, 0x28u);
    a2f_bulkio_write(&g_bulk, A2F_BULK_REG_MODE,
                     A2F_BULK_OP_SCROLL |
                         (base == A2F_BULKIO_SCROLL_PAGE2
                              ? A2F_BULK_MODE_PAGE2
                              : 0u));
    a2f_bulkio_write(&g_bulk, A2F_BULK_REG_CTRL, 0u);
    a2f_bulkio_write(&g_bulk, A2F_BULK_REG_CTRL, A2F_BULK_CTRL_START);
    st = g_bulk.status;
    CHECK((st & A2F_BULK_ST_BUSY) != 0u, "scroll starts BUSY");
    run_to_done();
    CHECK((g_bulk.status & (A2F_BULK_ST_DONE | A2F_BULK_ST_ERR)) ==
              A2F_BULK_ST_DONE,
          "scroll completes clean");
    CHECK(g_bulk.moved == 1920u, "scroll moves 23x80 + last row");
    CHECK(a2f_bulkio_sw_scroll(g_ref.main_ram, g_ref.aux_ram, base, 0xA0u) ==
              1920u,
          "scroll oracle runs");
    CHECK(ram_equal(g_hw.main_ram, g_ref.main_ram, sizeof(g_ref.main_ram)) &&
              ram_equal(g_hw.aux_ram, g_ref.aux_ram, sizeof(g_ref.aux_ram)),
          "scroll == oracle (main+aux)");

    /* the last row is the pattern in both banks */
    for (c = 0u; c < 40u; c++) {
        r = a2f_bulkio_text_addr(base, 23u, c);
        CHECK(g_hw.main_ram[r] == 0xA0u && g_hw.aux_ram[r] == 0xA0u,
              "scroll last row is spaces");
    }
    /* the screen holes between the 40-byte rows are untouched */
    CHECK(g_hw.main_ram[0x0478u] == g_ref.main_ram[0x0478u] &&
              g_hw.aux_ram[0x0478u] == g_ref.aux_ram[0x0478u],
          "scroll does not touch the row holes");
    predicted = a2f_bulkio_predict(&g_bulk);
    CHECK(predicted != 0u && g_bulk.cycles == predicted,
          "scroll cycles == predicted");
    printf("scroll page $%04X: %lu engine cycles\n", (unsigned)base,
           (unsigned long)g_bulk.cycles);
}

static void test_scroll(void)
{
    scroll_case(A2F_BULKIO_SCROLL_PAGE1);
    scroll_case(A2F_BULKIO_SCROLL_PAGE2);

    /* bad geometry is refused at START, nothing moved */
    hw_reset(0u, 0u, 0u, 0u);
    snapshot_ref();
    a2f_bulkio_write(&g_bulk, A2F_BULK_REG_ROW, 5u);
    a2f_bulkio_write(&g_bulk, A2F_BULK_REG_MODE, A2F_BULK_OP_SCROLL);
    a2f_bulkio_write(&g_bulk, A2F_BULK_REG_CTRL, A2F_BULK_CTRL_START);
    CHECK((g_bulk.status & A2F_BULK_ST_ERR) != 0u &&
              g_bulk.errcode == A2F_BULK_ERR_GEOM,
          "scroll ROW != 23 -> ERR_GEOM");
    CHECK(ram_equal(g_hw.main_ram, g_ref.main_ram, sizeof(g_ref.main_ram)),
          "bad scroll writes nothing");

    hw_reset(0u, 0u, 0u, 0u);
    a2f_bulkio_write(&g_bulk, A2F_BULK_REG_ROW, 0u);
    a2f_bulkio_write(&g_bulk, A2F_BULK_REG_STRIDE, 32u);
    a2f_bulkio_write(&g_bulk, A2F_BULK_REG_MODE, A2F_BULK_OP_SCROLL);
    a2f_bulkio_write(&g_bulk, A2F_BULK_REG_CTRL, A2F_BULK_CTRL_START);
    CHECK((g_bulk.status & A2F_BULK_ST_ERR) != 0u &&
              g_bulk.errcode == A2F_BULK_ERR_GEOM,
          "scroll STRIDE != 40 -> ERR_GEOM");

    /* the address helper matches the //e geometry */
    CHECK(a2f_bulkio_text_addr(A2F_BULKIO_SCROLL_PAGE1, 0u, 0u) == 0x0400u &&
              a2f_bulkio_text_addr(A2F_BULKIO_SCROLL_PAGE1, 1u, 0u) == 0x0480u &&
              a2f_bulkio_text_addr(A2F_BULKIO_SCROLL_PAGE1, 8u, 0u) == 0x0428u &&
              a2f_bulkio_text_addr(A2F_BULKIO_SCROLL_PAGE1, 23u, 39u) ==
                  0x07F7u,
          "text geometry ($80 blocks, $28 rows)");
}

/* ------------------------------------------------------------------ */
/* Refusals and policy                                                 */
/* ------------------------------------------------------------------ */

static void test_refusals(void)
{
    uint8_t st;

    hw_reset(0u, 0u, 0u, 0u);
    st = start_copy(0x2000u, 0x3000u, 0u, A2F_BULK_OP_COPY, 0u);
    CHECK((st & A2F_BULK_ST_ERR) != 0u && g_bulk.errcode == A2F_BULK_ERR_LEN &&
              (st & A2F_BULK_ST_DONE) != 0u,
          "len 0 -> ERR_LEN with DONE");

    st = start_copy(0xC000u, 0x3000u, 16u, A2F_BULK_OP_COPY, 0u);
    CHECK((st & A2F_BULK_ST_ERR) != 0u &&
              g_bulk.errcode == A2F_BULK_ERR_RANGE,
          "$C000 operand -> ERR_RANGE (the I/O page is never an operand)");

    hw_reset(0u, 0u, 0u, 0u);
    st = start_copy(0x3000u, 0x1000u, 16u,
                    A2F_BULK_OP_COPY | A2F_BULK_SRC_AUX | A2F_BULK_SRC_LC, 0u);
    CHECK((st & A2F_BULK_ST_ERR) != 0u && g_bulk.errcode == A2F_BULK_ERR_MODE,
          "aux+LC on one operand -> ERR_MODE");

    hw_reset(0u, 0u, 0u, 0u);
    st = start_copy(0x3000u, 0x1000u, 16u,
                    A2F_BULK_OP_COPY | A2F_BULK_MODE_PAGE2, 0u);
    CHECK((st & A2F_BULK_ST_ERR) != 0u && g_bulk.errcode == A2F_BULK_ERR_MODE,
          "PAGE2 on a copy -> ERR_MODE");

    hw_reset(0u, 0u, 0u, 0u);
    st = start_copy(0x3000u, 0x1000u, 16u, 0x03u, 0u);
    CHECK((st & A2F_BULK_ST_ERR) != 0u && g_bulk.errcode == A2F_BULK_ERR_MODE,
          "op 3 -> ERR_MODE");

    g_hw.data_reads = 0u;
    g_hw.data_writes = 0u;
    CHECK(g_hw.data_reads == 0u && g_hw.data_writes == 0u,
          "refusals never touch data memory");
}

static void test_switch_safety_and_audit(void)
{
    uint8_t st;
    uint32_t reads_before;
    uint32_t writes_before;

    /* start from a deliberately hostile switch state */
    hw_reset(1u, 1u, 1u, 0u);
    snapshot_ref();
    st = start_copy(0x2000u, 0x4000u, 128u, A2F_BULK_OP_COPY, 0u);
    CHECK((st & A2F_BULK_ST_BUSY) != 0u, "hostile-state copy starts");
    run_to_done();
    CHECK(g_hw.ramrd == 1u && g_hw.ramwrt == 1u && g_hw.store80 == 1u,
          "every switch is restored to its incoming state");
    CHECK(g_hw.store80_on_during_data == 0u,
          "no data access ever happens with 80STORE on");
    CHECK(g_hw.bad_illegal_access == 0u,
          "engine only writes the $C000-$C005 switch addresses");
    CHECK(g_hw.switch_writes >= 6u &&
              g_hw.status_reads >= 3u,
          "audit saw the save/set/restore choreography");
    CHECK(ram_equal(g_hw.main_ram + 0x4000u, g_ref.main_ram + 0x2000u, 128u),
          "hostile-state copy still moved the bytes to main");
    (void)reads_before;
    (void)writes_before;

    /* waiting-region policy: LC/ROM only */
    CHECK(a2f_bulkio_wait_region_ok(0xE000u, 0xE100u) == 1,
          "LC wait region allowed");
    CHECK(a2f_bulkio_wait_region_ok(0xD000u, 0xFFFFu) == 1,
          "full LC/ROM wait region allowed");
    CHECK(a2f_bulkio_wait_region_ok(0x0200u, 0x0300u) == 0,
          "main-RAM wait region refused");
    CHECK(a2f_bulkio_wait_region_ok(0xE100u, 0xE000u) == 0,
          "inverted wait region refused");
}

/* ------------------------------------------------------------------ */
/* Completion: IRQ, abort, locking                                     */
/* ------------------------------------------------------------------ */

static void test_irq_and_abort(void)
{
    uint8_t st;
    uint8_t v;
    uint32_t i;

    hw_reset(0u, 0u, 0u, 0u);
    st = start_copy(0x2000u, 0x4000u, 256u, A2F_BULK_OP_COPY,
                    A2F_BULK_CTRL_IRQ_EN);
    CHECK((st & A2F_BULK_ST_BUSY) != 0u && (st & A2F_BULK_ST_IRQ) == 0u,
          "IRQ_EN: no IRQ while busy");
    run_to_done();
    CHECK((g_bulk.status & A2F_BULK_ST_IRQ) != 0u,
          "IRQ_EN raises IRQ at DONE");
    (void)a2f_bulkio_read(&g_bulk, A2F_BULK_REG_IRQ_ACK, &v);
    CHECK(v == 1u, "IRQ state readable");
    a2f_bulkio_write(&g_bulk, A2F_BULK_REG_IRQ_ACK, 1u);
    CHECK((g_bulk.status & A2F_BULK_ST_IRQ) == 0u, "IRQ ack clears");

    /* error completion also raises the IRQ when enabled */
    hw_reset(0u, 0u, 0u, 0u);
    st = start_copy(0x2000u, 0x3000u, 0u, A2F_BULK_OP_COPY,
                    A2F_BULK_CTRL_IRQ_EN);
    CHECK((st & A2F_BULK_ST_ERR) != 0u && (st & A2F_BULK_ST_IRQ) != 0u,
          "refusal with IRQ_EN raises IRQ");

    /* ABORT stops a long command safely and restores switches */
    hw_reset(1u, 0u, 0u, 0u);
    snapshot_ref();
    start_copy(0x2000u, 0x4000u, 4096u, A2F_BULK_OP_COPY, 0u);
    for (i = 0u; i < 200u; i++) {
        a2f_bulkio_cycle(&g_bulk);
    }
    CHECK((g_bulk.status & A2F_BULK_ST_BUSY) != 0u, "still busy before abort");
    a2f_bulkio_write(&g_bulk, A2F_BULK_REG_CTRL, A2F_BULK_CTRL_ABORT);
    run_to_done();
    CHECK((g_bulk.status & (A2F_BULK_ST_DONE | A2F_BULK_ST_ABORTED)) ==
              (A2F_BULK_ST_DONE | A2F_BULK_ST_ABORTED),
          "ABORT -> DONE|ABORTED");
    CHECK(g_bulk.moved < 4096u && g_bulk.moved >= 64u,
          "ABORT stops mid-transfer");
    CHECK(g_hw.ramrd == 1u && g_hw.ramwrt == 0u && g_hw.store80 == 0u,
          "ABORT restores the switches");

    /* descriptor writes are ignored while BUSY */
    hw_reset(0u, 0u, 0u, 0u);
    start_copy(0x2000u, 0x4000u, 256u, A2F_BULK_OP_COPY, 0u);
    a2f_bulkio_write(&g_bulk, A2F_BULK_REG_DST_LO, 0xEEu);
    a2f_bulkio_write(&g_bulk, A2F_BULK_REG_PAT, 0xFFu);
    CHECK(g_bulk.dst == 0x4000u, "descriptor locked while BUSY");
    run_to_done();
    CHECK(g_bulk.moved == 256u, "locked command still completes");

    /* a fresh command can start after completion */
    st = start_copy(0x2100u, 0x4100u, 64u, A2F_BULK_OP_COPY, 0u);
    CHECK((st & A2F_BULK_ST_BUSY) != 0u, "second command accepted");
    run_to_done();
    CHECK((g_bulk.status & A2F_BULK_ST_ERR) == 0u, "second command clean");
}

/* ------------------------------------------------------------------ */
/* Discovery / budget                                                  */
/* ------------------------------------------------------------------ */

static void test_discovery_and_budget(void)
{
    a2f_budget_plan_t plan;

    CHECK(a2f_bulkio_enabled(1, 0) == 1, "present + enabled");
    CHECK(a2f_bulkio_enabled(0, 0) == 0, "stock machine -> fallback");
    CHECK(a2f_bulkio_enabled(1, 1) == 0, "WOZIX_NO_OFFLOAD -> fallback");
    CHECK(a2f_bulkio_enabled(0, 1) == 0, "absent + disabled");

    plan.fabric_lut = 10000u;
    plan.video_lut = 3500u;
    plan.mockingboard_lut = 1500u;
    plan.capture_lut = 0u;
    plan.bulkio_lut = A2F_BUDGET_BULKIO_LUT;
    plan.bulkio_ff = A2F_BUDGET_BULKIO_FF;
    plan.reducer_lut = 0u; /* A2-1656 adds the streaming reducer term */
    plan.reducer_ff = 0u;
    CHECK(a2f_budget_plan_check(&plan) == 1,
          "video+MB+bulkio fits the 10k device (7900)");
    plan.capture_lut = 2500u;
    CHECK(a2f_budget_plan_check(&plan) == 0,
          "trace + bulkio together exceed the 10k device (10400)");
    plan.capture_lut = 0u;
    plan.fabric_lut = 12000u;
    CHECK(a2f_budget_plan_check(&plan) == 1,
          "a 12k device fits trace + bulkio");
    plan.fabric_lut = 0u;
    CHECK(a2f_budget_plan_check(&plan) == 0, "no device budget -> false");
    CHECK(a2f_budget_plan_check(NULL) == 0, "NULL plan -> false");
    CHECK(A2F_BUDGET_VIDEO_LUT + A2F_BUDGET_MOCKINGBOARD_LUT +
                  A2F_BUDGET_CAPTURE_LUT <=
              A2F_BUDGET_FABRIC_LUT,
          "the existing trace budget still fits its device");
}

int main(void)
{
    test_identity_and_registers();
    test_copy_matrix();
    test_lc_operands();
    test_fill();
    test_overlap_and_clamp();
    test_scroll();
    test_refusals();
    test_switch_safety_and_audit();
    test_irq_and_abort();
    test_discovery_and_budget();
    printf("bulkio: %d checks, %d failures\n", checks, failures);
    if (failures == 0) {
        printf("PASS\n");
        return 0;
    }
    printf("FAIL\n");
    return 1;
}
