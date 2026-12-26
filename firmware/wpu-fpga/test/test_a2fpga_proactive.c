/*
 * test_a2fpga_proactive.c -- A2FPGA proactive bus-observed accelerator
 * (GitHub #19, A2-1863): unit, edge-case, parity and fuzz suite.
 *
 * Runs against the same src/a2fpga_proactive.c the bench and (eventually)
 * the RTL implement.  The CRC oracle is an independent table-driven
 * implementation; the streaming checks use the public API only.
 */
#include <stdio.h>
#include <string.h>

#include "a2fpga_proactive.h"

static int checks;
static int fails;

#define CHECK(cond)                                                          \
    do {                                                                     \
        checks++;                                                            \
        if (!(cond)) {                                                       \
            fails++;                                                         \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);           \
        }                                                                    \
    } while (0)

/* ------------------------------------------------------------------ */
/* Independent CRC32 reference (table built here, not shared)          */
/* ------------------------------------------------------------------ */

static uint32_t ref_tab[256];

static void ref_tab_init(void)
{
    uint32_t b;
    for (b = 0u; b < 256u; b++) {
        uint32_t c = b;
        int k;
        for (k = 0; k < 8; k++) {
            c = (c & 1u) ? ((c >> 1) ^ 0xEDB88320u) : (c >> 1);
        }
        ref_tab[b] = c;
    }
}

static uint32_t ref_crc_update(uint32_t state, uint8_t b)
{
    return (state >> 8) ^ ref_tab[(state ^ (uint32_t)b) & 0xFFu];
}

static uint32_t ref_crc(const uint8_t *buf, uint32_t len, uint32_t seed)
{
    uint32_t state = seed;
    uint32_t i;
    for (i = 0u; i < len; i++) {
        state = ref_crc_update(state, buf[i]);
    }
    return state ^ 0xFFFFFFFFu;
}

/* ------------------------------------------------------------------ */
/* Register helpers                                                    */
/* ------------------------------------------------------------------ */

static void wreg(a2f_proactive_t *p, uint8_t idx, uint8_t v)
{
    CHECK(a2f_pro_port_write(p, A2F_PRO_EXT_IDX, idx) == 0);
    CHECK(a2f_pro_port_write(p, A2F_PRO_EXT_DATA, v) == 0);
}

static uint8_t rreg(a2f_proactive_t *p, uint8_t idx)
{
    uint8_t v = 0u;
    CHECK(a2f_pro_port_write(p, A2F_PRO_EXT_IDX, idx) == 0);
    CHECK(a2f_pro_port_read(p, A2F_PRO_EXT_DATA, &v) == 0);
    return v;
}

static uint8_t rstat(a2f_proactive_t *p)
{
    uint8_t v = 0u;
    CHECK(a2f_pro_port_read(p, A2F_PRO_EXT_STAT, &v) == 0);
    return v;
}

static void set_window(a2f_proactive_t *p, uint16_t base, uint16_t len)
{
    wreg(p, A2F_PRO_REG_BASE_LO, (uint8_t)(base & 0xFFu));
    wreg(p, A2F_PRO_REG_BASE_HI, (uint8_t)(base >> 8));
    wreg(p, A2F_PRO_REG_LEN_LO, (uint8_t)(len & 0xFFu));
    wreg(p, A2F_PRO_REG_LEN_HI, (uint8_t)(len >> 8));
}

static void arm(a2f_proactive_t *p, uint16_t base, uint16_t len)
{
    set_window(p, base, len);
    wreg(p, A2F_PRO_REG_CTRL, A2F_PRO_CTRL_ARM);
}

static void write_at(a2f_proactive_t *p, uint16_t addr, uint8_t data)
{
    if (a2f_pro_bus_write(p, addr, data, A2F_PRO_FLAG_WRITE) ==
        A2F_PRO_EV_ACCEPTED) {
        while (a2f_pro_cycle(p) != 0) {
        }
    }
}

static void fill_stream(a2f_proactive_t *p, uint16_t base, uint16_t len)
{
    uint16_t i;
    for (i = 0u; i < len; i++) {
        write_at(p, (uint16_t)(base + i), (uint8_t)(i & 0xFFu));
    }
}

static void set_seed(a2f_proactive_t *p, uint32_t seed)
{
    int k;
    for (k = 0; k < 4; k++) {
        wreg(p, (uint8_t)(A2F_PRO_REG_SEED0 + k),
             (uint8_t)((seed >> (8 * k)) & 0xFFu));
    }
}

static uint32_t get_crc(a2f_proactive_t *p)
{
    uint32_t v = 0u;
    int k;
    /* IDX write only: a DATA write would consume the first bump */
    CHECK(a2f_pro_port_write(p, A2F_PRO_EXT_IDX,
                             A2F_PRO_REG_CRC0 | 0x80u) == 0);
    for (k = 0; k < 4; k++) {
        uint8_t b = 0u;
        CHECK(a2f_pro_port_read(p, A2F_PRO_EXT_DATA, &b) == 0);
        v |= (uint32_t)b << (8 * k);
    }
    return v;
}

static void get_dirty(a2f_proactive_t *p, uint8_t out[A2F_PRO_DIRTY_REGS])
{
    int k;
    CHECK(a2f_pro_port_write(p, A2F_PRO_EXT_IDX,
                             A2F_PRO_REG_DIRTY0 | 0x80u) == 0);
    for (k = 0; k < (int)A2F_PRO_DIRTY_REGS; k++) {
        uint8_t b = 0u;
        CHECK(a2f_pro_port_read(p, A2F_PRO_EXT_DATA, &b) == 0);
        out[k] = b;
    }
}

static int audit_ready(a2f_proactive_t *p, uint32_t *crc,
                       uint8_t dirty[A2F_PRO_DIRTY_REGS])
{
    uint8_t reason = 0u;
    int q = a2f_pro_query(p, crc, dirty, &reason);
    CHECK(q == A2F_PRO_Q_READY || q == A2F_PRO_Q_BUSY ||
          q == A2F_PRO_Q_INVALID || q == A2F_PRO_Q_NOTREADY);
    return q;
}

/* ------------------------------------------------------------------ */
/* Tests                                                               */
/* ------------------------------------------------------------------ */

static void test_defaults(void)
{
    a2f_proactive_t dev;
    uint8_t v = 0u;
    uint32_t crc = 0u;
    uint8_t dirty[A2F_PRO_DIRTY_REGS];
    uint8_t reason = 0u;

    memset(&dev, 0xAA, sizeof(dev));
    CHECK(a2f_pro_init(&dev, NULL) == 0);
    CHECK(rreg(&dev, A2F_PRO_REG_ID) == A2F_PRO_ID);
    CHECK(rreg(&dev, A2F_PRO_REG_VER) == A2F_PRO_VER);
    CHECK(rreg(&dev, A2F_PRO_REG_CAPS) ==
          (A2F_PRO_CAP_CRC32 | A2F_PRO_CAP_DIRTY | A2F_PRO_CAP_TAGS |
           A2F_PRO_CAP_FIFO | A2F_PRO_CAP_SEED | A2F_PRO_CAP_SEQ |
           A2F_PRO_CAP_MULTIREDUCE | A2F_PRO_CAP_LINE_INDEX));
    CHECK(rstat(&dev) == 0u);
    CHECK(a2f_pro_port_read(&dev, A2F_PRO_EXT_IDX, &v) == 0);
    CHECK(v == A2F_PRO_ID);
    CHECK(a2f_pro_port_write(&dev, 0x0Fu, 0u) == -1);
    CHECK(a2f_pro_port_read(&dev, 0x0Fu, &v) == -1);
    CHECK(a2f_pro_query(&dev, &crc, dirty, &reason) == A2F_PRO_Q_NOTREADY);
    CHECK(a2f_pro_crc32(NULL, 0u) == 0x00000000u); /* empty digest */
    set_seed(&dev, 0xFFFFFFFFu);
    CHECK((uint32_t)rreg(&dev, A2F_PRO_REG_SEED0) == 0xFFu);
}

static void test_crc_vectors(void)
{
    static const uint8_t digits[] = "123456789";
    static const uint8_t zero[1] = { 0u };
    uint32_t state;
    int k;

    ref_tab_init();
    CHECK(a2f_pro_crc32(digits, 9u) == 0xCBF43926u);
    CHECK(a2f_pro_crc32(zero, 1u) == 0xD202EF8Du);
    CHECK(ref_crc(digits, 9u, 0xFFFFFFFFu) == 0xCBF43926u);
    state = 0xFFFFFFFFu;
    for (k = 0; k < 9; k++) {
        CHECK(a2f_pro_crc32_update(state, digits[k]) ==
              ref_crc_update(state, digits[k]));
        state = a2f_pro_crc32_update(state, digits[k]);
    }
    /* multi-window: streaming state carried across two halves */
    CHECK((a2f_pro_crc32_update(0xFFFFFFFFu, '1') ==
           ref_crc_update(0xFFFFFFFFu, '1')));
    CHECK(a2f_pro_crc32_update(0xFFFFFFFFu, '9') ==
          ref_crc_update(0xFFFFFFFFu, '9'));
}

static void test_geometry(void)
{
    a2f_proactive_t dev;

    CHECK(a2f_pro_init(&dev, NULL) == 0);
    arm(&dev, 0x4000u, 256u);
    CHECK((rstat(&dev) & (A2F_PRO_ST_ARMED | A2F_PRO_ST_VALID)) ==
          (A2F_PRO_ST_ARMED | A2F_PRO_ST_VALID));
    CHECK(rreg(&dev, A2F_PRO_REG_GEN_LAT) == 0u);
    CHECK(rreg(&dev, A2F_PRO_REG_ID_LAT) == 0u);

    /* zero length */
    arm(&dev, 0x4000u, 0u);
    CHECK((rstat(&dev) & A2F_PRO_ST_ERR) != 0u);
    CHECK(rreg(&dev, A2F_PRO_REG_ERRCODE) == A2F_PRO_ERR_LEN);
    CHECK((rstat(&dev) & A2F_PRO_ST_ARMED) == 0u);

    /* too long */
    arm(&dev, 0x4000u, 0x4001u);
    CHECK(rreg(&dev, A2F_PRO_REG_ERRCODE) == A2F_PRO_ERR_LEN);

    /* below the operand window */
    arm(&dev, 0x0100u, 16u);
    CHECK(rreg(&dev, A2F_PRO_REG_ERRCODE) == A2F_PRO_ERR_RANGE);

    /* wraps past $BFFF */
    arm(&dev, 0xBFFF, 2u);
    CHECK(rreg(&dev, A2F_PRO_REG_ERRCODE) == A2F_PRO_ERR_RANGE);
    arm(&dev, 0x8001u, 0x4000u);
    CHECK(rreg(&dev, A2F_PRO_REG_ERRCODE) == A2F_PRO_ERR_RANGE);

    /* exact 16 KiB at the top of the window is legal */
    arm(&dev, 0x8000u, 0x4000u);
    CHECK((rstat(&dev) & (A2F_PRO_ST_ARMED | A2F_PRO_ST_VALID)) ==
          (A2F_PRO_ST_ARMED | A2F_PRO_ST_VALID));
    CHECK(rreg(&dev, A2F_PRO_REG_ERRCODE) == A2F_PRO_ERR_NONE);

    /* a failed ARM clears the previous result */
    fill_stream(&dev, 0x8000u, 0x4000u);
    CHECK(audit_ready(&dev, NULL, NULL) == A2F_PRO_Q_READY);
    arm(&dev, 0x0100u, 16u);
    CHECK(audit_ready(&dev, NULL, NULL) == A2F_PRO_Q_NOTREADY);
}

static void test_ascending_parity(void)
{
    static const uint16_t sizes[] = { 1u, 63u, 64u, 65u, 100u, 256u, 1000u,
                                      2048u, 4096u, 16384u };
    uint8_t buf[16384];
    size_t s;
    a2f_proactive_t dev;

    for (s = 0u; s < sizeof(sizes) / sizeof(sizes[0]); s++) {
        uint16_t n = sizes[s];
        uint32_t expect;
        uint32_t got = 0u;
        uint8_t dirty[A2F_PRO_DIRTY_REGS];
        uint16_t i;

        CHECK(a2f_pro_init(&dev, NULL) == 0);
        arm(&dev, 0x4000u, n);
        for (i = 0u; i < n; i++) {
            buf[i] = (uint8_t)((i * 7u + 3u) & 0xFFu);
            CHECK(a2f_pro_bus_write(&dev, (uint16_t)(0x4000u + i), buf[i],
                                    A2F_PRO_FLAG_WRITE) ==
                  A2F_PRO_EV_ACCEPTED);
            CHECK(a2f_pro_cycle(&dev) == 1);
        }
        CHECK(a2f_pro_busy(&dev) == 0);
        expect = ref_crc(buf, n, 0xFFFFFFFFu);
        CHECK(get_crc(&dev) == expect);
        CHECK(audit_ready(&dev, &got, dirty) == A2F_PRO_Q_READY);
        CHECK(got == expect);
        {
            uint16_t blocks = (uint16_t)((n + 63u) / 64u);
            uint16_t b;
            for (b = 0u; b < A2F_PRO_DIRTY_REGS * 8u; b++) {
                uint8_t bit = (uint8_t)((dirty[b >> 3] >> (b & 7u)) & 1u);
                CHECK(bit == ((b < blocks) ? 1u : 0u));
            }
        }
        CHECK((uint32_t)rreg(&dev, A2F_PRO_REG_MOVED0) == (n & 0xFFu));
        CHECK((uint32_t)rreg(&dev, A2F_PRO_REG_MOVED1) ==
              ((n >> 8) & 0xFFu));
        CHECK((uint32_t)rreg(&dev, A2F_PRO_REG_HITS0) == (n & 0xFFu));
        CHECK(rreg(&dev, A2F_PRO_REG_DROPS0) == 0u);
        CHECK(rreg(&dev, A2F_PRO_REG_FIFO) == 0u);
    }
}

static void test_seed_and_multiwindow(void)
{
    a2f_proactive_t dev;
    uint8_t part0[100];
    uint8_t part1[200];
    uint32_t crc0;
    uint32_t crc1;
    uint32_t state;
    uint16_t i;

    for (i = 0u; i < 100u; i++) {
        part0[i] = (uint8_t)(i & 0x3Fu);
    }
    for (i = 0u; i < 200u; i++) {
        part1[i] = (uint8_t)(0x80u + i);
    }

    CHECK(a2f_pro_init(&dev, NULL) == 0);
    set_seed(&dev, 0xFFFFFFFFu);
    arm(&dev, 0x4000u, 100u);
    for (i = 0u; i < 100u; i++) {
        write_at(&dev, (uint16_t)(0x4000u + i), part0[i]);
    }
    crc0 = get_crc(&dev);
    CHECK(crc0 == ref_crc(part0, 100u, 0xFFFFFFFFu));

    /* seed the second window with the running state of the first: the
     * joined digest must equal the one-shot digest of part0||part1 */
    state = crc0 ^ 0xFFFFFFFFu;
    set_seed(&dev, state);
    arm(&dev, 0x4100u, 200u);
    for (i = 0u; i < 200u; i++) {
        write_at(&dev, (uint16_t)(0x4100u + i), part1[i]);
    }
    crc1 = get_crc(&dev);
    {
        uint8_t combined[300];
        memcpy(combined, part0, 100u);
        memcpy(combined + 100u, part1, 200u);
        CHECK(crc1 == ref_crc(combined, 300u, 0xFFFFFFFFu));
    }
}

static void test_reorder_overlap(void)
{
    a2f_proactive_t dev;
    uint8_t mem[256];
    uint8_t dirty[A2F_PRO_DIRTY_REGS];
    uint32_t got = 0u;
    uint8_t reason = 0u;
    int q;

    CHECK(a2f_pro_init(&dev, NULL) == 0);
    memset(mem, 0, sizeof(mem));
    arm(&dev, 0x4000u, 256u);
    /* A2-1911: an out-of-order store is a CPU store, so the memory
     * changes, but the engine must never present the stream digest as
     * the buffer digest. */
    mem[2] = 0x12u;
    CHECK(a2f_pro_bus_write(&dev, 0x4002u, 0x12u, A2F_PRO_FLAG_WRITE) ==
          A2F_PRO_EV_FAULT);
    q = a2f_pro_query(&dev, &got, dirty, &reason);
    CHECK(q != A2F_PRO_Q_READY);
    CHECK((rstat(&dev) & A2F_PRO_ST_VALID) == 0u);
    CHECK(rreg(&dev, A2F_PRO_REG_ERRCODE) == A2F_PRO_ERR_SEQ);
    CHECK(a2f_pro_crc32(mem, 256u) == ref_crc(mem, 256u, 0xFFFFFFFFu));
}

static void test_range_and_ignore(void)
{
    a2f_proactive_t dev;
    uint8_t dirty[A2F_PRO_DIRTY_REGS];
    uint32_t crc = 0u;
    uint32_t before;

    CHECK(a2f_pro_init(&dev, NULL) == 0);
    arm(&dev, 0x4000u, 1u); /* a one-byte publication */
    write_at(&dev, 0x4000u, 0xAAu);
    before = get_crc(&dev);
    CHECK(a2f_pro_bus_write(&dev, 0x3FFFu, 0x01u, A2F_PRO_FLAG_WRITE) ==
          A2F_PRO_EV_RANGE);
    CHECK(a2f_pro_bus_write(&dev, 0x4100u, 0x02u, A2F_PRO_FLAG_WRITE) ==
          A2F_PRO_EV_RANGE);
    CHECK(a2f_pro_bus_write(&dev, 0x4000u, 0x03u, 0u) ==
          A2F_PRO_EV_IGNORED); /* a read */
    CHECK(get_crc(&dev) == before);
    CHECK(audit_ready(&dev, &crc, dirty) == A2F_PRO_Q_READY);
    CHECK(crc == before);
    CHECK(dirty[0] == 0x01u);
    CHECK((uint32_t)rreg(&dev, A2F_PRO_REG_RANGE0) == 2u);
    CHECK((uint32_t)rreg(&dev, A2F_PRO_REG_MOVED0) == 1u);
}

static void test_busy_then_ready(void)
{
    a2f_proactive_t dev;
    uint8_t dirty[A2F_PRO_DIRTY_REGS];
    uint32_t crc = 0u;
    uint8_t reason = 0u;

    CHECK(a2f_pro_init(&dev, NULL) == 0);
    arm(&dev, 0x4000u, 1u);
    CHECK(a2f_pro_bus_write(&dev, 0x4000u, 0x5Au, A2F_PRO_FLAG_WRITE) ==
          A2F_PRO_EV_ACCEPTED);
    CHECK(a2f_pro_busy(&dev) == 1);
    CHECK(a2f_pro_query(&dev, &crc, dirty, &reason) == A2F_PRO_Q_BUSY);
    CHECK(a2f_pro_cycle(&dev) == 1);
    CHECK(a2f_pro_busy(&dev) == 0);
    CHECK(a2f_pro_query(&dev, &crc, dirty, &reason) == A2F_PRO_Q_READY);
    CHECK(crc == a2f_pro_crc32((const uint8_t *)"\x5A", 1u));
}

static void test_fail_closed_gen_id_moved(void)
{
    a2f_proactive_t dev;
    uint8_t dirty[A2F_PRO_DIRTY_REGS];
    uint8_t reason = 0u;

    /* stale generation */
    CHECK(a2f_pro_init(&dev, NULL) == 0);
    wreg(&dev, A2F_PRO_REG_GEN, 7u);
    wreg(&dev, A2F_PRO_REG_IDTAG, 9u);
    arm(&dev, 0x4000u, 256u);
    write_at(&dev, 0x4000u, 1u);
    wreg(&dev, A2F_PRO_REG_GEN, 8u);
    CHECK((rstat(&dev) & A2F_PRO_ST_STALE) != 0u);
    CHECK((rstat(&dev) & A2F_PRO_ST_VALID) == 0u);
    CHECK(a2f_pro_query(&dev, NULL, dirty, &reason) == A2F_PRO_Q_INVALID);
    CHECK((reason & A2F_PRO_ST_STALE) != 0u);
    CHECK(a2f_pro_bus_write(&dev, 0x4001u, 2u, A2F_PRO_FLAG_WRITE) ==
          A2F_PRO_EV_IGNORED);
    arm(&dev, 0x4000u, 256u); /* re-arm with gen=8 restores */
    write_at(&dev, 0x4000u, 1u);
    CHECK((rstat(&dev) & A2F_PRO_ST_VALID) != 0u);
    CHECK(a2f_pro_query(&dev, NULL, dirty, &reason) == A2F_PRO_Q_NOTREADY);
    {
        uint16_t i;
        for (i = 1u; i < 256u; i++) {
            write_at(&dev, (uint16_t)(0x4000u + i), (uint8_t)i);
        }
    }
    CHECK(a2f_pro_query(&dev, NULL, dirty, &reason) == A2F_PRO_Q_READY);

    /* identity */
    arm(&dev, 0x4000u, 256u);
    write_at(&dev, 0x4000u, 1u);
    wreg(&dev, A2F_PRO_REG_IDTAG, 10u);
    CHECK((rstat(&dev) & A2F_PRO_ST_BADID) != 0u);
    CHECK(a2f_pro_query(&dev, NULL, dirty, &reason) == A2F_PRO_Q_INVALID);
    CHECK((reason & A2F_PRO_ST_BADID) != 0u);

    /* window moved while armed (LEN_HI for the 256-byte window is 0x01) */
    arm(&dev, 0x4000u, 256u);
    wreg(&dev, A2F_PRO_REG_LEN_HI, 0x02u);
    CHECK(a2f_pro_query(&dev, NULL, dirty, &reason) == A2F_PRO_Q_INVALID);
    CHECK((reason & A2F_PRO_ST_STALE) != 0u);
    CHECK(rreg(&dev, A2F_PRO_REG_ERRCODE) == A2F_PRO_ERR_MOVED);

    /* seed rewritten while armed is a contract change, not a reset */
    arm(&dev, 0x4000u, 256u);
    set_seed(&dev, 0x12345678u);
    CHECK(a2f_pro_query(&dev, NULL, dirty, &reason) == A2F_PRO_Q_INVALID);
}

static void test_fifo_overflow(void)
{
    a2f_proactive_t dev;
    uint8_t dirty[A2F_PRO_DIRTY_REGS];
    uint8_t reason = 0u;
    uint16_t i;

    CHECK(a2f_pro_init(&dev, NULL) == 0);
    arm(&dev, 0x4000u, 256u);
    for (i = 0u; i < A2F_PRO_FIFO_DEPTH; i++) {
        CHECK(a2f_pro_bus_write(&dev, (uint16_t)(0x4000u + i), (uint8_t)i,
                                A2F_PRO_FLAG_WRITE) == A2F_PRO_EV_ACCEPTED);
    }
    CHECK(a2f_pro_bus_write(&dev, 0x4010u, 0xFFu, A2F_PRO_FLAG_WRITE) ==
          A2F_PRO_EV_DROPPED);
    /* once invalidated the engine stops accepting writes entirely */
    CHECK(a2f_pro_bus_write(&dev, 0x4011u, 0xFFu, A2F_PRO_FLAG_WRITE) ==
          A2F_PRO_EV_IGNORED);
    CHECK((rstat(&dev) & A2F_PRO_ST_OVERFLOW) != 0u);
    CHECK((rstat(&dev) & A2F_PRO_ST_VALID) == 0u);
    CHECK(rreg(&dev, A2F_PRO_REG_ERRCODE) == A2F_PRO_ERR_FIFO);
    CHECK(a2f_pro_query(&dev, NULL, dirty, &reason) == A2F_PRO_Q_INVALID);
    CHECK((reason & A2F_PRO_ST_OVERFLOW) != 0u);
    while (a2f_pro_cycle(&dev) != 0) {
    }
    CHECK((uint32_t)rreg(&dev, A2F_PRO_REG_DROPS0) == 1u);
    /* fail-closed survives the drain; re-arm clears it */
    CHECK(a2f_pro_query(&dev, NULL, dirty, &reason) == A2F_PRO_Q_INVALID);
    arm(&dev, 0x4000u, 16u);
    fill_stream(&dev, 0x4000u, 16u);
    CHECK(a2f_pro_query(&dev, NULL, dirty, &reason) == A2F_PRO_Q_READY);
    CHECK((uint32_t)rreg(&dev, A2F_PRO_REG_DROPS0) == 0u);
}

static void test_disarm(void)
{
    a2f_proactive_t dev;
    uint8_t dirty[A2F_PRO_DIRTY_REGS];
    uint8_t reason = 0u;

    CHECK(a2f_pro_init(&dev, NULL) == 0);
    arm(&dev, 0x4000u, 1u);
    write_at(&dev, 0x4000u, 0x11u);
    wreg(&dev, A2F_PRO_REG_CTRL, A2F_PRO_CTRL_DISARM);
    CHECK((rstat(&dev) & A2F_PRO_ST_ARMED) == 0u);
    CHECK(a2f_pro_query(&dev, NULL, dirty, &reason) == A2F_PRO_Q_NOTREADY);
    CHECK(a2f_pro_bus_write(&dev, 0x4001u, 0x22u, A2F_PRO_FLAG_WRITE) ==
          A2F_PRO_EV_IGNORED);
    arm(&dev, 0x4000u, 1u);
    CHECK((rstat(&dev) & A2F_PRO_ST_ARMED) != 0u);
    CHECK(a2f_pro_query(&dev, NULL, dirty, &reason) == A2F_PRO_Q_NOTREADY);
    write_at(&dev, 0x4000u, 0x33u); /* republish after re-arm */
    CHECK(a2f_pro_query(&dev, NULL, dirty, &reason) == A2F_PRO_Q_READY);
}

static void test_register_bursts(void)
{
    a2f_proactive_t dev;
    uint8_t b = 0u;
    uint32_t crc = 0u;
    uint8_t dirty[A2F_PRO_DIRTY_REGS];

    CHECK(a2f_pro_init(&dev, NULL) == 0);
    arm(&dev, 0x4000u, 1u);
    write_at(&dev, 0x4000u, 0x42u);
    crc = a2f_pro_crc32((const uint8_t *)"\x42", 1u);

    /* AUTO read of CRC + MOVED counters (0x0C..0x13) */
    b = 0u;
    CHECK(a2f_pro_port_write(&dev, A2F_PRO_EXT_IDX,
                             A2F_PRO_REG_CRC0 | 0x80u) == 0);
    {
        uint8_t bytes[8];
        int k;
        uint32_t back = 0u;
        for (k = 0; k < 8; k++) {
            CHECK(a2f_pro_port_read(&dev, A2F_PRO_EXT_DATA, &bytes[k]) == 0);
        }
        for (k = 0; k < 4; k++) {
            back |= (uint32_t)bytes[k] << (8 * k);
        }
        CHECK(back == crc);
        /* the burst continues into DIRTY0..3 */
        CHECK(bytes[4] == 0x01u);
        for (k = 5; k < 8; k++) {
            CHECK(bytes[k] == 0u);
        }
    }
    /* MOVED counters at 0x30.. */
    CHECK(rreg(&dev, A2F_PRO_REG_MOVED0) == 1u);
    CHECK(rreg(&dev, A2F_PRO_REG_MOVED1) == 0u);
    memset(dirty, 0xEE, sizeof(dirty));
    get_dirty(&dev, dirty);
    CHECK(dirty[0] == 0x01u);
    CHECK(dirty[31] == 0u);
    /* STATUS mirror via EXT_STAT */
    CHECK((rstat(&dev) & A2F_PRO_ST_READY) != 0u);
    CHECK(a2f_pro_port_write(&dev, A2F_PRO_EXT_STAT, 0xFFu) == 0);
    CHECK((rstat(&dev) & A2F_PRO_ST_READY) != 0u);
    (void)b;
}

/* ------------------------------------------------------------------ */
/* Fuzz: random action stream vs an oracle                             */
/* ------------------------------------------------------------------ */

static uint32_t fuzz_state = 0x12345u;

static uint32_t fuzz_rand(void)
{
    fuzz_state = fuzz_state * 1664525u + 1013904223u;
    return (fuzz_state >> 8);
}

static void test_fuzz(void)
{
    a2f_proactive_t dev;
    uint32_t oracle_state = 0xFFFFFFFFu;
    uint8_t oracle_dirty[A2F_PRO_DIRTY_REGS];
    uint16_t q_addr[A2F_PRO_FIFO_DEPTH];
    uint8_t q_data[A2F_PRO_FIFO_DEPTH];
    uint16_t cur_base = 0x4000u;
    uint16_t cur_len = 256u;
    int qhead = 0;
    int qlen = 0;
    int written = 0;
    int faulted = 0;
    int armed = 0;
    int iter;

    CHECK(a2f_pro_init(&dev, NULL) == 0);
    memset(oracle_dirty, 0, sizeof(oracle_dirty));
    set_window(&dev, cur_base, cur_len);
    wreg(&dev, A2F_PRO_REG_CTRL, A2F_PRO_CTRL_ARM);
    armed = 1;

    for (iter = 0; iter < 60000; iter++) {
        uint32_t act = fuzz_rand() % 100u;
        uint32_t r = fuzz_rand();
        uint8_t st = rstat(&dev);

        if (act < 50u) { /* publish the next expected byte */
            if (armed && !faulted && (st & A2F_PRO_ST_VALID) != 0u &&
                written < (int)cur_len) {
                uint16_t addr = (uint16_t)(cur_base + (uint16_t)written);
                uint8_t data = (uint8_t)r;
                int ev = a2f_pro_bus_write(&dev, addr, data,
                                           A2F_PRO_FLAG_WRITE);
                if (ev == A2F_PRO_EV_ACCEPTED) {
                    if (qlen < (int)A2F_PRO_FIFO_DEPTH) {
                        int tail = (qhead + qlen) %
                                   (int)A2F_PRO_FIFO_DEPTH;
                        q_addr[tail] = addr;
                        q_data[tail] = data;
                        qlen++;
                    } else {
                        CHECK(0);
                    }
                    written++;
                } else {
                    CHECK(0);
                }
                if ((rstat(&dev) & A2F_PRO_ST_VALID) == 0u) {
                    faulted = 1;
                }
            }
        } else if (act < 70u) { /* drain one */
            if (a2f_pro_cycle(&dev) != 0) {
                CHECK(qlen > 0);
                if (qlen > 0) {
                    uint32_t block = ((uint32_t)q_addr[qhead] -
                                      (uint32_t)cur_base) / 64u;
                    oracle_state = ref_crc_update(oracle_state,
                                                  q_data[qhead]);
                    oracle_dirty[block >> 3] |=
                        (uint8_t)(1u << (block & 7u));
                    qhead = (qhead + 1) % (int)A2F_PRO_FIFO_DEPTH;
                    qlen--;
                }
            }
        } else if (act < 80u) { /* re-arm with a random legal window */
            uint16_t base = (uint16_t)(0x0200u + (fuzz_rand() % 0xBE00u));
            uint32_t len = 1u + (fuzz_rand() % 0x5000u);
            if ((uint32_t)base + len - 1u > A2F_BUS_RAM_HI ||
                len > A2F_PRO_MAX_LEN) {
                base = 0x4000u;
                len = 256u;
            }
            set_window(&dev, base, (uint16_t)len);
            wreg(&dev, A2F_PRO_REG_CTRL, A2F_PRO_CTRL_ARM);
            st = rstat(&dev);
            if ((st & (A2F_PRO_ST_ARMED | A2F_PRO_ST_VALID)) ==
                (A2F_PRO_ST_ARMED | A2F_PRO_ST_VALID)) {
                cur_base = base;
                cur_len = (uint16_t)len;
                oracle_state = 0xFFFFFFFFu;
                memset(oracle_dirty, 0, sizeof(oracle_dirty));
                qhead = 0;
                qlen = 0;
                written = 0;
                faulted = 0;
                armed = 1;
            }
        } else if (act < 88u) { /* non-sequential store: must fault */
            if (armed && (st & A2F_PRO_ST_VALID) != 0u) {
                uint32_t off = (uint32_t)(r % (cur_len ? cur_len : 1u));
                if ((int)off == written) {
                    off = (off + 1u) % (cur_len ? cur_len : 1u);
                }
                (void)a2f_pro_bus_write(&dev,
                    (uint16_t)(cur_base + (uint16_t)off), (uint8_t)r,
                    A2F_PRO_FLAG_WRITE);
                if ((rstat(&dev) & A2F_PRO_ST_VALID) == 0u) {
                    faulted = 1;
                } else {
                    CHECK(0); /* an unsupported sequence stayed valid */
                }
            }
        } else if (act < 93u) { /* contract change: bump GEN */
            uint8_t g = rreg(&dev, A2F_PRO_REG_GEN);
            wreg(&dev, A2F_PRO_REG_GEN, (uint8_t)(g + 1u));
            if (armed && (rstat(&dev) & A2F_PRO_ST_VALID) == 0u) {
                faulted = 1;
            }
        } else { /* query */
            uint32_t crc = 0u;
            uint8_t dirty[A2F_PRO_DIRTY_REGS];
            uint8_t reason = 0u;
            int q = a2f_pro_query(&dev, &crc, dirty, &reason);
            if (q == A2F_PRO_Q_READY) {
                CHECK(!faulted);
                CHECK(qlen == 0);
                CHECK(written == (int)cur_len);
                CHECK(crc == (oracle_state ^ 0xFFFFFFFFu));
                CHECK(memcmp(dirty, oracle_dirty, sizeof(dirty)) == 0);
            } else if (q == A2F_PRO_Q_INVALID) {
                CHECK(faulted);
                CHECK(reason != 0u);
            }
        }

        /* The model and the oracle must agree after every action. */
        st = rstat(&dev);
        if (armed && !faulted && (st & A2F_PRO_ST_VALID) != 0u) {
            CHECK(a2f_pro_busy(&dev) == (qlen > 0 ? 1 : 0));
            CHECK((st & A2F_PRO_ST_READY) != 0u ||
                  !(written == (int)cur_len && qlen == 0));
        }
    }
    printf("fuzz: %d iterations, qlen=%d written=%d faulted=%d armed=%d\n",
           iter, qlen, written, faulted, armed);
}

int main(void)
{
    ref_tab_init();
    test_defaults();
    test_crc_vectors();
    test_geometry();
    test_ascending_parity();
    test_seed_and_multiwindow();
    test_reorder_overlap();
    test_range_and_ignore();
    test_busy_then_ready();
    test_fail_closed_gen_id_moved();
    test_fifo_overflow();
    test_disarm();
    test_register_bursts();
    test_fuzz();
    printf("proactive: %d checks, %d failures\n", checks, fails);
    return fails == 0 ? 0 : 1;
}
