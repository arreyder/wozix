/*
 * gen_rtl_vectors.c — golden RTL vectors from the executable models.
 *
 *   gen_rtl_vectors [--out FILE]        generate (default: stdout)
 *   gen_rtl_vectors --check FILE        replay and verify a vector file
 *
 * The generator scripts the A2-1652 bulkio and A2-1656 reducer models
 * through scenario cases and emits a deterministic text file:
 *
 *   CASE <name> KIND <bulkio|reducer>
 *   SWITCH ramrd=<> store80=<> lc_bank2=<>
 *   MEM <m|a|l> <addr> <bytes...>     initial memory
 *   W <addr> <byte>                   stimulus bus write
 *   E <addr> <byte>                   expected bus readback
 *   R <KEY> <val>                     expected model state
 *
 * The --check mode replays every W/E line through the models and verifies
 * every R line (including a full RAM FNV-1a hash so stray writes fail),
 * and recomputes each reducer stream result with the independent software
 * oracle from the recorded OPDESC. Lives in test/ because it links the
 * models; the RTL testbench reuses the same file as stimulus.
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "a2fpga_bulkio.h"
#include "a2fpga_reducer.h"

/* ------------------------------------------------------------------ */
/* Harness                                                             */
/* ------------------------------------------------------------------ */

typedef struct {
    uint8_t main_ram[65536];
    uint8_t aux_ram[65536];
    uint8_t lc1[0x1000];
    uint8_t ramrd;
    uint8_t ramwrt;
    uint8_t store80;
    uint8_t lc_bank2;
    a2f_bulkio_t b;
    a2f_reducer_t r;
    a2f_bulkio_bus_t bus;
} vh_t;

static vh_t V;

static uint8_t vh_read(void *ctx, uint16_t addr)
{
    vh_t *h = (vh_t *)ctx;
    if (addr >= A2F_BULKIO_BASE && addr < A2F_BULKIO_BASE + A2F_BULKIO_REGS) {
        uint8_t off = (uint8_t)(addr - A2F_BULKIO_BASE);
        uint8_t v = 0u;
        if (off >= A2F_RDC_EXT_IDX) {
            a2f_reducer_port_read(&h->r, off, &v);
        } else {
            a2f_bulkio_read(&h->b, off, &v);
        }
        return v;
    }
    if (addr == A2F_BULKIO_SW_RDRAMRD) {
        return (uint8_t)(h->ramrd ? 0x80u : 0u);
    }
    if (addr == A2F_BULKIO_SW_RDRAMWRT) {
        return (uint8_t)(h->ramwrt ? 0x80u : 0u);
    }
    if (addr == A2F_BULKIO_SW_RD80STORE) {
        return (uint8_t)(h->store80 ? 0x80u : 0u);
    }
    if (addr == A2F_BULKIO_SW_RDLCBNK2) {
        return (uint8_t)(h->lc_bank2 ? 0x80u : 0u);
    }
    if (addr >= 0xC000u && addr <= 0xC0FFu) {
        return 0u;
    }
    if (addr >= 0xD000u && addr <= 0xDFFFu) {
        return h->lc1[addr - 0xD000u];
    }
    return h->ramrd ? h->aux_ram[addr] : h->main_ram[addr];
}

static void vh_write(void *ctx, uint16_t addr, uint8_t v)
{
    vh_t *h = (vh_t *)ctx;
    if (addr >= A2F_BULKIO_BASE && addr < A2F_BULKIO_BASE + A2F_BULKIO_REGS) {
        uint8_t off = (uint8_t)(addr - A2F_BULKIO_BASE);
        if (off >= A2F_RDC_EXT_IDX) {
            a2f_reducer_port_write(&h->r, off, v);
        } else {
            a2f_bulkio_write(&h->b, off, v);
        }
        return;
    }
    if (addr == A2F_BULKIO_SW_80STORE_OFF) {
        h->store80 = 0u;
        return;
    }
    if (addr == A2F_BULKIO_SW_80STORE_ON) {
        h->store80 = 1u;
        return;
    }
    if (addr == A2F_BULKIO_SW_RAMRD_OFF || addr == A2F_BULKIO_SW_RAMRD_ON) {
        h->ramrd = (uint8_t)(addr == A2F_BULKIO_SW_RAMRD_ON);
        return;
    }
    if (addr == A2F_BULKIO_SW_RAMWRT_OFF || addr == A2F_BULKIO_SW_RAMWRT_ON) {
        h->ramwrt = (uint8_t)(addr == A2F_BULKIO_SW_RAMWRT_ON);
        return;
    }
    if (addr >= 0xC000u && addr <= 0xC0FFu) {
        return;
    }
    if (addr >= 0xD000u && addr <= 0xDFFFu) {
        h->lc1[addr - 0xD000u] = v;
        return;
    }
    if (h->ramwrt) {
        h->aux_ram[addr] = v;
    } else {
        h->main_ram[addr] = v;
    }
}

static void vh_advance(vh_t *h)
{
    if ((h->b.status & A2F_BULK_ST_BUSY) != 0u) {
        a2f_bulkio_run(&h->b);
    }
    if (a2f_reducer_busy(&h->r)) {
        a2f_reducer_run(&h->r);
    }
}

static void vh_reset(vh_t *h)
{
    uint32_t i;
    memset(h, 0, sizeof(*h));
    for (i = 0u; i < 65536u; i++) {
        h->main_ram[i] = (uint8_t)(0x5Au + (uint8_t)(i * 7u) +
                                   (uint8_t)(i >> 8));
        h->aux_ram[i] = (uint8_t)(h->main_ram[i] ^ 0xA5u);
    }
    for (i = 0u; i < 0x1000u; i++) {
        h->lc1[i] = (uint8_t)(0x11u + (uint8_t)i);
    }
    h->bus.ctx = h;
    h->bus.read = vh_read;
    h->bus.write = vh_write;
    a2f_bulkio_init(&h->b, &h->bus);
    a2f_reducer_init(&h->r, &h->bus);
}

static uint32_t vh_ramhash(const vh_t *h)
{
    uint32_t hash = 0x811C9DC5u;
    uint32_t i;
    for (i = 0u; i < 65536u; i++) {
        hash = (hash ^ h->main_ram[i]) * 16777619u;
        hash = (hash ^ h->aux_ram[i]) * 16777619u;
    }
    for (i = 0u; i < 0x1000u; i++) {
        hash = (hash ^ h->lc1[i]) * 16777619u;
    }
    return hash;
}

/* ------------------------------------------------------------------ */
/* Output buffer                                                       */
/* ------------------------------------------------------------------ */

static char OB[1 << 20];
static size_t OL;

static void out(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    if (OL < sizeof(OB)) {
        int n = vsnprintf(OB + OL, sizeof(OB) - OL, fmt, ap);
        if (n > 0) {
            OL += (size_t)n;
        }
    }
    va_end(ap);
}

/* ------------------------------------------------------------------ */
/* Emitting helpers (apply + emit)                                     */
/* ------------------------------------------------------------------ */

static void e_switch(void)
{
    out("SWITCH ramrd=%u store80=%u lc_bank2=%u\n", V.ramrd, V.store80,
        V.lc_bank2);
}

static void e_mem(char space, uint16_t addr, const uint8_t *bytes, uint16_t n)
{
    uint16_t i;
    for (i = 0u; i < n; i++) {
        if ((i % 16u) == 0u) {
            out("MEM %c %04X", space, (uint16_t)(addr + i));
        }
        out(" %02X", bytes[i]);
        if ((i % 16u) == 15u || i + 1u == n) {
            out("\n");
        }
    }
}

static void e_w(uint16_t addr, uint8_t v)
{
    out("W %04X %02X\n", addr, v);
    V.bus.write(&V, addr, v);
}

static uint8_t e_e(uint16_t addr)
{
    uint8_t v = V.bus.read(&V, addr);
    out("E %04X %02X\n", addr, v);
    return v;
}

static void e_c(uint32_t cycles)
{
    out("C %lu\n", (unsigned long)cycles);
    while (cycles > 0u) {
        if ((V.b.status & A2F_BULK_ST_BUSY) != 0u) {
            a2f_bulkio_cycle(&V.b);
        } else if (a2f_reducer_busy(&V.r)) {
            a2f_reducer_cycle(&V.r);
        }
        cycles--;
    }
}

static void e_r(const char *key, uint32_t val)
{
    out("R %s %08lX\n", key, (unsigned long)val);
}

static void e_case(const char *name, const char *kind)
{
    out("CASE %s\n", name);
    out("KIND %s\n", kind);
}

static void e_bulk_r_state(void)
{
    e_r("MOVED", V.b.moved);
    e_r("STATUS", V.b.status);
    e_r("ERRCODE", V.b.errcode);
    e_r("RAMRD", V.ramrd);
    e_r("STORE80", V.store80);
    e_r("RAMHASH", vh_ramhash(&V));
    out("END\n");
}

static void e_rdc_r_state(uint32_t result, const char *opdesc,
                          uint32_t sworacle)
{
    e_r("MOVED", V.r.moved);
    e_r("STATUS", V.r.status);
    e_r("ERRCODE", V.r.errcode);
    e_r("RAMRD", V.ramrd);
    e_r("STORE80", V.store80);
    e_r("RAMHASH", vh_ramhash(&V));
    e_r("RESULT", result);
    if (opdesc != NULL) {
        out("R OPDESC %s\n", opdesc);
        e_r("SWORACLE", sworacle);
    }
    out("END\n");
}

/* reducer port write + emit */
static void e_port_w(uint8_t idx, uint8_t val)
{
    e_w((uint16_t)(A2F_BULKIO_BASE + A2F_RDC_EXT_IDX), idx);
    e_w((uint16_t)(A2F_BULKIO_BASE + A2F_RDC_EXT_DATA), val);
}

static void vh_stream(vh_t *h, uint16_t addr, uint16_t len)
{
    uint16_t i;
    for (i = 0u; i < len; i++) {
        h->main_ram[addr + i] = (uint8_t)(0x41u + (uint8_t)(i % 17u));
        if ((i % 11u) == 3u) {
            h->main_ram[addr + i] = 0x0Au;
        }
    }
}

static const uint8_t PAT2[4] = { 'A', 'B', 0u, 0u };
static const uint8_t MASKX[4] = { 0xFFu, 0xFFu, 0xFFu, 0xFFu };

/* ------------------------------------------------------------------ */
/* Scenarios                                                           */
/* ------------------------------------------------------------------ */

static void sc_bulk_probe(void)
{
    e_case("bulk_probe", "bulkio");
    e_switch();
    e_e((uint16_t)(A2F_BULKIO_BASE + A2F_BULK_REG_SRC_LO));
    e_e((uint16_t)(A2F_BULKIO_BASE + A2F_BULK_REG_SRC_HI));
    e_e((uint16_t)(A2F_BULKIO_BASE + A2F_BULK_REG_DST_LO));
    e_bulk_r_state();
}

static void sc_bulk_copy(uint16_t src, uint16_t dst, uint16_t len,
                         uint8_t dst_aux, const char *name, uint8_t hostile)
{
    uint16_t i;
    e_case(name, "bulkio");
    V.ramrd = hostile ? 1u : 0u;
    V.store80 = hostile ? 1u : 0u;
    e_switch();
    {
        uint8_t bytes[256];
        for (i = 0u; i < len && i < 256u; i++) {
            bytes[i] = V.main_ram[src + i];
        }
        e_mem('m', src, bytes, (uint16_t)((len < 256u) ? len : 256u));
    }
    e_w((uint16_t)(A2F_BULKIO_BASE + A2F_BULK_REG_SRC_LO), (uint8_t)src);
    e_w((uint16_t)(A2F_BULKIO_BASE + A2F_BULK_REG_SRC_HI), (uint8_t)(src >> 8));
    e_w((uint16_t)(A2F_BULKIO_BASE + A2F_BULK_REG_DST_LO), (uint8_t)dst);
    e_w((uint16_t)(A2F_BULKIO_BASE + A2F_BULK_REG_DST_HI), (uint8_t)(dst >> 8));
    e_w((uint16_t)(A2F_BULKIO_BASE + A2F_BULK_REG_LEN_LO), (uint8_t)len);
    e_w((uint16_t)(A2F_BULKIO_BASE + A2F_BULK_REG_LEN_HI),
        (uint8_t)(len >> 8));
    e_w((uint16_t)(A2F_BULKIO_BASE + A2F_BULK_REG_MODE),
        (uint8_t)(A2F_BULK_OP_COPY | (dst_aux ? A2F_BULK_DST_AUX : 0u)));
    e_w((uint16_t)(A2F_BULKIO_BASE + A2F_BULK_REG_CTRL), 0u);
    e_w((uint16_t)(A2F_BULKIO_BASE + A2F_BULK_REG_CTRL),
        A2F_BULK_CTRL_START);
    vh_advance(&V);
    e_e((uint16_t)(A2F_BULKIO_BASE + A2F_BULK_REG_CTRL));
    e_e((uint16_t)(A2F_BULKIO_BASE + A2F_BULK_REG_DST_HI)); /* MOVED_LO */
    e_e((uint16_t)(A2F_BULKIO_BASE + A2F_BULK_REG_LEN_LO)); /* MOVED_HI */
    e_bulk_r_state();
}

static void sc_bulk_fill(void)
{
    e_case("bulk_fill_aux", "bulkio");
    e_switch();
    e_w((uint16_t)(A2F_BULKIO_BASE + A2F_BULK_REG_DST_LO), 0x00u);
    e_w((uint16_t)(A2F_BULKIO_BASE + A2F_BULK_REG_DST_HI), 0x40u);
    e_w((uint16_t)(A2F_BULKIO_BASE + A2F_BULK_REG_LEN_LO), 0x40u);
    e_w((uint16_t)(A2F_BULKIO_BASE + A2F_BULK_REG_LEN_HI), 0x00u);
    e_w((uint16_t)(A2F_BULKIO_BASE + A2F_BULK_REG_PAT), 0x20u);
    e_w((uint16_t)(A2F_BULKIO_BASE + A2F_BULK_REG_MODE),
        A2F_BULK_OP_FILL | A2F_BULK_DST_AUX);
    e_w((uint16_t)(A2F_BULKIO_BASE + A2F_BULK_REG_CTRL),
        A2F_BULK_CTRL_START);
    vh_advance(&V);
    e_e((uint16_t)(A2F_BULKIO_BASE + A2F_BULK_REG_CTRL));
    e_bulk_r_state();
}

static void sc_bulk_scroll(void)
{
    e_case("bulk_scroll_p1", "bulkio");
    e_switch();
    e_w((uint16_t)(A2F_BULKIO_BASE + A2F_BULK_REG_PAT), 0xA0u);
    e_w((uint16_t)(A2F_BULKIO_BASE + A2F_BULK_REG_MODE),
        A2F_BULK_OP_SCROLL);
    e_w((uint16_t)(A2F_BULKIO_BASE + A2F_BULK_REG_ROW), 0x17u);
    e_w((uint16_t)(A2F_BULKIO_BASE + A2F_BULK_REG_STRIDE), 0x28u);
    e_w((uint16_t)(A2F_BULKIO_BASE + A2F_BULK_REG_CTRL),
        A2F_BULK_CTRL_START);
    vh_advance(&V);
    e_e((uint16_t)(A2F_BULKIO_BASE + A2F_BULK_REG_CTRL));
    e_bulk_r_state();
}

static void sc_bulk_refusal(void)
{
    e_case("bulk_refusal_range", "bulkio");
    e_switch();
    /* no MEM: the RAM hash proves the refusal wrote nothing */
    e_w((uint16_t)(A2F_BULKIO_BASE + A2F_BULK_REG_SRC_LO), 0x00u);
    e_w((uint16_t)(A2F_BULKIO_BASE + A2F_BULK_REG_SRC_HI), 0xC0u);
    e_w((uint16_t)(A2F_BULKIO_BASE + A2F_BULK_REG_DST_LO), 0x00u);
    e_w((uint16_t)(A2F_BULKIO_BASE + A2F_BULK_REG_DST_HI), 0x40u);
    e_w((uint16_t)(A2F_BULKIO_BASE + A2F_BULK_REG_LEN_LO), 0x10u);
    e_w((uint16_t)(A2F_BULKIO_BASE + A2F_BULK_REG_LEN_HI), 0x00u);
    e_w((uint16_t)(A2F_BULKIO_BASE + A2F_BULK_REG_MODE), A2F_BULK_OP_COPY);
    e_w((uint16_t)(A2F_BULKIO_BASE + A2F_BULK_REG_CTRL),
        A2F_BULK_CTRL_START);
    vh_advance(&V);
    e_e((uint16_t)(A2F_BULKIO_BASE + A2F_BULK_REG_CTRL));
    e_e((uint16_t)(A2F_BULKIO_BASE + A2F_BULK_REG_LEN_HI)); /* ERRCODE */
    e_bulk_r_state();
}

static void sc_bulk_irq(void)
{
    e_case("bulk_irq_done", "bulkio");
    e_switch();
    e_w((uint16_t)(A2F_BULKIO_BASE + A2F_BULK_REG_SRC_LO), 0x00u);
    e_w((uint16_t)(A2F_BULKIO_BASE + A2F_BULK_REG_SRC_HI), 0x40u);
    e_w((uint16_t)(A2F_BULKIO_BASE + A2F_BULK_REG_DST_LO), 0x00u);
    e_w((uint16_t)(A2F_BULKIO_BASE + A2F_BULK_REG_DST_HI), 0x20u);
    e_w((uint16_t)(A2F_BULKIO_BASE + A2F_BULK_REG_LEN_LO), 0x40u);
    e_w((uint16_t)(A2F_BULKIO_BASE + A2F_BULK_REG_LEN_HI), 0x00u);
    e_w((uint16_t)(A2F_BULKIO_BASE + A2F_BULK_REG_MODE),
        A2F_BULK_OP_COPY | A2F_BULK_DST_AUX);
    e_w((uint16_t)(A2F_BULKIO_BASE + A2F_BULK_REG_CTRL),
        A2F_BULK_CTRL_IRQ_EN);
    e_w((uint16_t)(A2F_BULKIO_BASE + A2F_BULK_REG_CTRL),
        A2F_BULK_CTRL_IRQ_EN | A2F_BULK_CTRL_START);
    vh_advance(&V);
    e_e((uint16_t)(A2F_BULKIO_BASE + A2F_BULK_REG_CTRL));
    e_bulk_r_state();
}

static void sc_bulk_abort(void)
{
    e_case("bulk_abort", "bulkio");
    e_switch();
    e_w((uint16_t)(A2F_BULKIO_BASE + A2F_BULK_REG_SRC_LO), 0x00u);
    e_w((uint16_t)(A2F_BULKIO_BASE + A2F_BULK_REG_SRC_HI), 0x40u);
    e_w((uint16_t)(A2F_BULKIO_BASE + A2F_BULK_REG_DST_LO), 0x00u);
    e_w((uint16_t)(A2F_BULKIO_BASE + A2F_BULK_REG_DST_HI), 0x20u);
    e_w((uint16_t)(A2F_BULKIO_BASE + A2F_BULK_REG_LEN_LO), 0x00u);
    e_w((uint16_t)(A2F_BULKIO_BASE + A2F_BULK_REG_LEN_HI), 0x10u); /* 4096 */
    e_w((uint16_t)(A2F_BULKIO_BASE + A2F_BULK_REG_MODE),
        A2F_BULK_OP_COPY | A2F_BULK_DST_AUX);
    e_w((uint16_t)(A2F_BULKIO_BASE + A2F_BULK_REG_CTRL),
        A2F_BULK_CTRL_START);
    /* the model processes cycles only when told to; run a few then ABORT */
    e_c(300u);
    e_w((uint16_t)(A2F_BULKIO_BASE + A2F_BULK_REG_CTRL),
        A2F_BULK_CTRL_ABORT);
    vh_advance(&V);
    e_e((uint16_t)(A2F_BULKIO_BASE + A2F_BULK_REG_CTRL));
    e_bulk_r_state();
}

static void sc_rdc_stream(uint8_t op, uint8_t lanes, uint16_t len,
                          const char *name)
{
    uint16_t addr = 0x4000u;
    uint8_t lm = (uint8_t)((lanes == 1u) ? A2F_RDC_LANES_1
                                         : (lanes == 2u ? A2F_RDC_LANES_2
                                                        : A2F_RDC_LANES_4));
    uint32_t result = 0u;
    uint32_t sworacle = 0u;
    a2f_reducer_result_t oracle;
    char opdesc[64];

    e_case(name, "reducer");
    V.ramrd = 1u;
    V.store80 = 1u; /* hostile incoming state for every reducer case */
    e_switch();
    vh_stream(&V, addr, len);
    {
        static uint8_t bytes[4096];
        uint16_t i;
        for (i = 0u; i < len; i++) {
            bytes[i] = V.main_ram[addr + i];
        }
        e_mem('m', addr, bytes, len);
    }
    e_port_w(A2F_RDC_REG_OP, op);
    e_port_w(A2F_RDC_REG_LANES, lm);
    e_port_w(A2F_RDC_REG_SRC_LO, (uint8_t)addr);
    e_port_w(A2F_RDC_REG_SRC_HI, (uint8_t)(addr >> 8));
    e_port_w(A2F_RDC_REG_LEN_LO, (uint8_t)len);
    e_port_w(A2F_RDC_REG_LEN_HI, (uint8_t)(len >> 8));
    if (op == A2F_RDC_OP_MATCH) {
        e_port_w(A2F_RDC_REG_PATLEN, 2u);
        e_port_w(A2F_RDC_REG_PAT0, PAT2[0]);
        e_port_w(A2F_RDC_REG_PAT1, PAT2[1]);
        e_port_w(A2F_RDC_REG_MASK0, MASKX[0]);
        e_port_w(A2F_RDC_REG_MASK1, MASKX[1]);
    }
    e_port_w(A2F_RDC_REG_CTRL, 0u);
    e_port_w(A2F_RDC_REG_CTRL, A2F_RDC_CTRL_START);
    vh_advance(&V);
    /* readback: STATUS through the port, then the op total via auto-inc */
    e_w((uint16_t)(A2F_BULKIO_BASE + A2F_RDC_EXT_IDX), A2F_RDC_REG_STATUS);
    e_e((uint16_t)(A2F_BULKIO_BASE + A2F_RDC_EXT_DATA));
    if (op == A2F_RDC_OP_SUM32) {
        uint8_t k;
        e_w((uint16_t)(A2F_BULKIO_BASE + A2F_RDC_EXT_IDX),
            (uint8_t)(A2F_RDC_REG_TOTAL_SUM | A2F_RDC_IDX_AUTO));
        for (k = 0u; k < 4u; k++) {
            e_e((uint16_t)(A2F_BULKIO_BASE + A2F_RDC_EXT_DATA));
        }
        result = V.r.total_sum;
    } else if (op == A2F_RDC_OP_MATCH) {
        uint8_t k;
        e_w((uint16_t)(A2F_BULKIO_BASE + A2F_RDC_EXT_IDX),
            (uint8_t)(A2F_RDC_REG_TOTAL_MATCH | A2F_RDC_IDX_AUTO));
        for (k = 0u; k < 4u; k++) {
            e_e((uint16_t)(A2F_BULKIO_BASE + A2F_RDC_EXT_DATA));
        }
        result = V.r.total_match;
    } else if (op == A2F_RDC_OP_MINMAX) {
        e_w((uint16_t)(A2F_BULKIO_BASE + A2F_RDC_EXT_IDX),
            A2F_RDC_REG_TOTAL_MIN);
        e_e((uint16_t)(A2F_BULKIO_BASE + A2F_RDC_EXT_DATA));
        e_e((uint16_t)(A2F_BULKIO_BASE + A2F_RDC_EXT_DATA));
        result = ((uint32_t)V.r.total_min << 8) | V.r.total_max;
    } else {
        uint8_t k;
        e_w((uint16_t)(A2F_BULKIO_BASE + A2F_RDC_EXT_IDX),
            (uint8_t)(A2F_RDC_REG_LANE_HASH | A2F_RDC_IDX_AUTO));
        for (k = 0u; k < 4u; k++) {
            e_e((uint16_t)(A2F_BULKIO_BASE + A2F_RDC_EXT_DATA));
        }
        result = V.r.hash[0];
    }
    /* SW oracle from the same stream */
    a2f_reducer_sw_run(op, &V.main_ram[addr], len, PAT2, MASKX, 2u, &oracle);
    if (op == A2F_RDC_OP_SUM32) {
        sworacle = oracle.sum;
    } else if (op == A2F_RDC_OP_MATCH) {
        sworacle = oracle.match;
    } else if (op == A2F_RDC_OP_MINMAX) {
        sworacle = ((uint32_t)oracle.min << 8) | oracle.max;
    } else if (op == A2F_RDC_OP_CRC32) {
        sworacle = oracle.crc;
    } else {
        sworacle = oracle.fnv;
    }
    snprintf(opdesc, sizeof(opdesc),
             "%u %04X %04X %02X%02X %02X%02X %u 0 00",
             op, addr, len, PAT2[0], PAT2[1], MASKX[0], MASKX[1], 2u);
    e_rdc_r_state(result, opdesc, sworacle);
}

static void sc_rdc_hist(void)
{
    uint16_t addr = 0x4000u;
    uint16_t len = 256u;
    uint16_t bin = 0x41u;
    uint32_t result = 0u;
    uint32_t sworacle = 0u;
    a2f_reducer_result_t oracle;
    uint8_t lane;

    e_case("rdc_hist_bin", "reducer");
    V.ramrd = 1u;
    V.store80 = 1u;
    e_switch();
    vh_stream(&V, addr, len);
    {
        static uint8_t bytes[256];
        uint16_t i;
        for (i = 0u; i < len; i++) {
            bytes[i] = V.main_ram[addr + i];
        }
        e_mem('m', addr, bytes, len);
    }
    e_port_w(A2F_RDC_REG_OP, A2F_RDC_OP_HIST);
    e_port_w(A2F_RDC_REG_LANES, A2F_RDC_LANES_4);
    e_port_w(A2F_RDC_REG_SRC_LO, (uint8_t)addr);
    e_port_w(A2F_RDC_REG_SRC_HI, (uint8_t)(addr >> 8));
    e_port_w(A2F_RDC_REG_LEN_LO, (uint8_t)len);
    e_port_w(A2F_RDC_REG_LEN_HI, (uint8_t)(len >> 8));
    e_port_w(A2F_RDC_REG_HIST_IDX, bin);
    e_port_w(A2F_RDC_REG_CTRL, 0u);
    e_port_w(A2F_RDC_REG_CTRL, A2F_RDC_CTRL_START);
    vh_advance(&V);
    for (lane = 0u; lane < 4u; lane++) {
        uint8_t lo;
        uint8_t hi;
        e_port_w(A2F_RDC_REG_LANE_SEL, lane);
        e_port_w(A2F_RDC_REG_HIST_IDX, bin);
        e_w((uint16_t)(A2F_BULKIO_BASE + A2F_RDC_EXT_IDX),
            A2F_RDC_REG_HIST_LO);
        lo = e_e((uint16_t)(A2F_BULKIO_BASE + A2F_RDC_EXT_DATA));
        e_w((uint16_t)(A2F_BULKIO_BASE + A2F_RDC_EXT_IDX),
            A2F_RDC_REG_HIST_HI);
        hi = e_e((uint16_t)(A2F_BULKIO_BASE + A2F_RDC_EXT_DATA));
        result += (uint32_t)lo | ((uint32_t)hi << 8);
    }
    a2f_reducer_sw_run(A2F_RDC_OP_HIST, &V.main_ram[addr], len, PAT2, MASKX,
                       2u, &oracle);
    sworacle = oracle.hist[bin];
    e_rdc_r_state(result, "0 4000 0100 4142 FFFF 2 0 41", sworacle);
}

static void sc_rdc_probe(void)
{
    e_case("rdc_probe", "reducer");
    e_switch();
    e_e((uint16_t)(A2F_BULKIO_BASE + A2F_RDC_EXT_IDX));
    e_w((uint16_t)(A2F_BULKIO_BASE + A2F_RDC_EXT_IDX), A2F_RDC_REG_CAPS);
    e_e((uint16_t)(A2F_BULKIO_BASE + A2F_RDC_EXT_DATA));
    e_rdc_r_state(0u, NULL, 0u);
}

static void sc_rdc_lc_refused(void)
{
    e_case("rdc_lc_bank2_refused", "reducer");
    V.lc_bank2 = 1u; /* live bank 2: the model exposes only bank 1 */
    e_switch();
    e_port_w(A2F_RDC_REG_OP, A2F_RDC_OP_SUM32);
    e_port_w(A2F_RDC_REG_SRC_LO, 0x00u);
    e_port_w(A2F_RDC_REG_SRC_HI, 0xD2u);
    e_port_w(A2F_RDC_REG_LEN_LO, 0x10u);
    e_port_w(A2F_RDC_REG_LEN_HI, 0x00u);
    e_port_w(A2F_RDC_REG_CTRL, A2F_RDC_CTRL_LC_EN);
    e_port_w(A2F_RDC_REG_CTRL, A2F_RDC_CTRL_LC_EN | A2F_RDC_CTRL_START);
    vh_advance(&V);
    e_w((uint16_t)(A2F_BULKIO_BASE + A2F_RDC_EXT_IDX), A2F_RDC_REG_STATUS);
    e_e((uint16_t)(A2F_BULKIO_BASE + A2F_RDC_EXT_DATA));
    e_rdc_r_state(0u, NULL, 0u);
}

static void sc_rdc_abort(void)
{
    e_case("rdc_abort", "reducer");
    e_switch();
    vh_stream(&V, 0x4000u, 256u);
    {
        static uint8_t bytes[256];
        uint16_t i;
        for (i = 0u; i < 256u; i++) {
            bytes[i] = V.main_ram[0x4000u + i];
        }
        e_mem('m', 0x4000u, bytes, 256u);
    }
    e_port_w(A2F_RDC_REG_OP, A2F_RDC_OP_HIST);
    e_port_w(A2F_RDC_REG_LANES, A2F_RDC_LANES_1);
    e_port_w(A2F_RDC_REG_SRC_LO, 0x00u);
    e_port_w(A2F_RDC_REG_SRC_HI, 0x40u);
    e_port_w(A2F_RDC_REG_LEN_LO, 0x00u);
    e_port_w(A2F_RDC_REG_LEN_HI, 0x01u);
    e_port_w(A2F_RDC_REG_CTRL, A2F_RDC_CTRL_START);
    e_c(200u);
    e_port_w(A2F_RDC_REG_CTRL, A2F_RDC_CTRL_ABORT);
    vh_advance(&V);
    e_w((uint16_t)(A2F_BULKIO_BASE + A2F_RDC_EXT_IDX), A2F_RDC_REG_STATUS);
    e_e((uint16_t)(A2F_BULKIO_BASE + A2F_RDC_EXT_DATA));
    e_rdc_r_state(0u, NULL, 0u);
}

static void generate(void)
{
    out("# A2FPGA RTL golden vectors v1\n");
    out("# generated by test/gen_rtl_vectors.c from the A2-1652/A2-1656 models\n");

    vh_reset(&V);
    sc_bulk_probe();
    vh_reset(&V);
    sc_bulk_copy(0x4000u, 0x2000u, 300u, 1u, "bulk_copy_main_aux", 0u);
    vh_reset(&V);
    sc_bulk_copy(0x4000u, 0x2000u, 64u, 1u, "bulk_copy_hostile", 1u);
    vh_reset(&V);
    sc_bulk_fill();
    vh_reset(&V);
    sc_bulk_scroll();
    vh_reset(&V);
    sc_bulk_refusal();
    vh_reset(&V);
    sc_bulk_irq();
    vh_reset(&V);
    sc_bulk_abort();

    vh_reset(&V);
    sc_rdc_probe();
    vh_reset(&V);
    sc_rdc_stream(A2F_RDC_OP_SUM32, 1u, 256u, "rdc_sum32_lane1");
    vh_reset(&V);
    sc_rdc_stream(A2F_RDC_OP_SUM32, 2u, 256u, "rdc_sum32_lane2");
    vh_reset(&V);
    sc_rdc_stream(A2F_RDC_OP_SUM32, 4u, 256u, "rdc_sum32_lane4");
    vh_reset(&V);
    sc_rdc_stream(A2F_RDC_OP_MINMAX, 2u, 256u, "rdc_minmax_lane2");
    vh_reset(&V);
    sc_rdc_stream(A2F_RDC_OP_MATCH, 4u, 256u, "rdc_match_lane4");
    vh_reset(&V);
    sc_rdc_stream(A2F_RDC_OP_CRC32, 1u, 256u, "rdc_crc32_lane1");
    vh_reset(&V);
    sc_rdc_stream(A2F_RDC_OP_FNV1A, 1u, 256u, "rdc_fnv1a_lane1");
    vh_reset(&V);
    sc_rdc_hist();
    vh_reset(&V);
    sc_rdc_lc_refused();
    vh_reset(&V);
    sc_rdc_abort();
}

/* ------------------------------------------------------------------ */
/* Checker                                                             */
/* ------------------------------------------------------------------ */

static int check_failures;
static int check_cases;

static void fail(const char *case_name, const char *what, uint32_t got,
                 uint32_t want)
{
    check_failures++;
    printf("FAIL %s: %s got %08lX want %08lX\n", case_name, what,
           (unsigned long)got, (unsigned long)want);
}

static void replay_case(char lines[][160], int nlines, const char *name)
{
    int i;
    int advanced = 0;
    char kind[16] = "";
    char opdesc[96] = "";
    unsigned long sworacle = 0u;
    unsigned long result = 0u;
    int have_sworacle = 0;

    check_cases++;
    vh_reset(&V);
    for (i = 0; i < nlines; i++) {
        if (strncmp(lines[i], "KIND ", 5) == 0) {
            size_t n = 0u;
            const char *p = lines[i] + 5;
            while (p[n] != '\0' && p[n] != '\n' && p[n] != '\r' &&
                   n + 1u < sizeof(kind)) {
                kind[n] = p[n];
                n++;
            }
            kind[n] = '\0';
        } else if (strncmp(lines[i], "SWITCH ", 7) == 0) {
            char *p = strstr(lines[i], "ramrd=");
            if (p != NULL) {
                V.ramrd = (uint8_t)atoi(p + 6);
            }
            p = strstr(lines[i], "store80=");
            if (p != NULL) {
                V.store80 = (uint8_t)atoi(p + 8);
            }
            p = strstr(lines[i], "lc_bank2=");
            if (p != NULL) {
                V.lc_bank2 = (uint8_t)atoi(p + 9);
            }
        } else if (strncmp(lines[i], "MEM ", 4) == 0) {
            char space = lines[i][4];
            char *p = lines[i] + 6;
            unsigned addr = (unsigned)strtoul(p, &p, 16);
            while (*p != '\0' && *p != '\n') {
                unsigned v;
                while (*p == ' ') {
                    p++;
                }
                if (*p == '\0' || *p == '\n') {
                    break;
                }
                v = (unsigned)strtoul(p, &p, 16);
                if (space == 'm' && addr < 65536u) {
                    V.main_ram[addr] = (uint8_t)v;
                } else if (space == 'a' && addr < 65536u) {
                    V.aux_ram[addr] = (uint8_t)v;
                } else if (space == 'l' && addr < 0x1000u) {
                    V.lc1[addr] = (uint8_t)v;
                }
                addr++;
            }
        } else if (strncmp(lines[i], "W ", 2) == 0) {
            unsigned addr;
            unsigned v;
            char *p = lines[i] + 2;
            addr = (unsigned)strtoul(p, &p, 16);
            v = (unsigned)strtoul(p, &p, 16);
            V.bus.write(&V, (uint16_t)addr, (uint8_t)v);
        } else if (strncmp(lines[i], "C ", 2) == 0) {
            unsigned long n = strtoul(lines[i] + 2, NULL, 10);
            while (n > 0u) {
                if ((V.b.status & A2F_BULK_ST_BUSY) != 0u) {
                    a2f_bulkio_cycle(&V.b);
                } else if (a2f_reducer_busy(&V.r)) {
                    a2f_reducer_cycle(&V.r);
                }
                n--;
            }
        } else if (strncmp(lines[i], "E ", 2) == 0) {
            unsigned addr;
            unsigned want;
            char *p = lines[i] + 2;
            uint8_t got;
            if (!advanced) {
                vh_advance(&V);
                advanced = 1;
            }
            addr = (unsigned)strtoul(p, &p, 16);
            want = (unsigned)strtoul(p, &p, 16);
            got = V.bus.read(&V, (uint16_t)addr);
            if (got != (uint8_t)want) {
                fail(name, "readback", got, want);
            }
        } else if (strncmp(lines[i], "R ", 2) == 0) {
            char key[24];
            char val[96];
            unsigned long got = 0u;
            unsigned long want;
            if (sscanf(lines[i] + 2, "%23s %95[^\n]", key, val) < 2) {
                continue;
            }
            want = strtoul(val, NULL, 16);
            if (strcmp(key, "MOVED") == 0) {
                got = (strcmp(kind, "bulkio") == 0) ? V.b.moved : V.r.moved;
            } else if (strcmp(key, "STATUS") == 0) {
                got = (strcmp(kind, "bulkio") == 0) ? V.b.status : V.r.status;
            } else if (strcmp(key, "ERRCODE") == 0) {
                got = (strcmp(kind, "bulkio") == 0) ? V.b.errcode
                                                    : V.r.errcode;
            } else if (strcmp(key, "RAMRD") == 0) {
                got = V.ramrd;
            } else if (strcmp(key, "STORE80") == 0) {
                got = V.store80;
            } else if (strcmp(key, "RAMHASH") == 0) {
                got = vh_ramhash(&V);
            } else if (strcmp(key, "RESULT") == 0) {
                result = want;
                got = want; /* pinned against SWORACLE below */
            } else if (strcmp(key, "SWORACLE") == 0) {
                sworacle = want;
                have_sworacle = 1;
                got = want; /* recomputed from OPDESC below */
            } else if (strcmp(key, "OPDESC") == 0) {
                snprintf(opdesc, sizeof(opdesc), "%s", val);
                continue;
            } else {
                continue;
            }
            if (got != want) {
                fail(name, key, (uint32_t)got, (uint32_t)want);
            }
        }
    }
    /* Independent SW-oracle check for reducer stream cases. */
    if (have_sworacle && opdesc[0] != '\0') {
        unsigned op;
        unsigned addr;
        unsigned len;
        unsigned pat;
        unsigned mask;
        unsigned patlen;
        unsigned space;
        unsigned bin;
        a2f_reducer_result_t oracle;
        uint32_t recomputed = 0u;
        uint8_t patb[4];
        uint8_t maskb[4];
        if (sscanf(opdesc, "%u %x %x %x %x %u %u %x", &op, &addr, &len,
                   &pat, &mask, &patlen, &space, &bin) == 8) {
            patb[0] = (uint8_t)(pat >> 8);
            patb[1] = (uint8_t)pat;
            patb[2] = 0u;
            patb[3] = 0u;
            maskb[0] = (uint8_t)(mask >> 8);
            maskb[1] = (uint8_t)mask;
            maskb[2] = 0xFFu;
            maskb[3] = 0xFFu;
            if (space == 0u) {
                a2f_reducer_sw_run((uint8_t)op, &V.main_ram[addr],
                                   (uint16_t)len, patb, maskb,
                                   (uint8_t)patlen, &oracle);
                if (op == 0u) {
                    recomputed = oracle.hist[bin];
                } else if (op == 1u) {
                    recomputed = oracle.sum;
                } else if (op == 2u) {
                    recomputed = ((uint32_t)oracle.min << 8) | oracle.max;
                } else if (op == 3u) {
                    recomputed = oracle.match;
                } else if (op == 4u) {
                    recomputed = oracle.crc;
                } else {
                    recomputed = oracle.fnv;
                }
                if (recomputed != (uint32_t)sworacle) {
                    fail(name, "SWORACLE", recomputed, (uint32_t)sworacle);
                }
                if (recomputed != (uint32_t)result) {
                    fail(name, "RESULT-vs-oracle", recomputed,
                         (uint32_t)result);
                }
            }
        }
    }
}

static int check_file(const char *path)
{
    static char lines[512][160];
    char case_name[64];
    int nlines = 0;
    int in_case = 0;
    FILE *f = fopen(path, "r");
    char buf[128];

    if (f == NULL) {
        fprintf(stderr, "check: cannot open %s\n", path);
        return 1;
    }
    while (fgets(buf, sizeof(buf), f) != NULL) {
        if (strncmp(buf, "CASE ", 5) == 0) {
            if (in_case) {
                replay_case(lines, nlines, case_name);
                nlines = 0;
            }
            {
                char *p = buf + 5;
                size_t n = 0u;
                while (p[n] != '\0' && p[n] != '\n' && p[n] != '\r' &&
                       n + 1u < sizeof(case_name)) {
                    case_name[n] = p[n];
                    n++;
                }
                case_name[n] = '\0';
            }
            in_case = 1;
        } else if (strncmp(buf, "END", 3) == 0) {
            if (in_case) {
                if (nlines < 512) {
                    snprintf(lines[nlines], sizeof(lines[0]), "%s", buf);
                    nlines++;
                }
                replay_case(lines, nlines, case_name);
                nlines = 0;
                in_case = 0;
            }
        } else if (in_case && nlines < 512) {
            snprintf(lines[nlines], sizeof(lines[0]), "%s", buf);
            nlines++;
        }
    }
    fclose(f);
    printf("vectors: %d cases, %d failures\n", check_cases, check_failures);
    return (check_failures == 0) ? 0 : 1;
}

/* ------------------------------------------------------------------ */
/* main                                                                */
/* ------------------------------------------------------------------ */

int main(int argc, char **argv)
{
    int i;
    const char *out_path = NULL;
    const char *check_path = NULL;

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--out") == 0 && i + 1 < argc) {
            out_path = argv[++i];
        } else if (strcmp(argv[i], "--check") == 0 && i + 1 < argc) {
            check_path = argv[++i];
        }
    }
    if (check_path != NULL) {
        return check_file(check_path);
    }
    generate();
    if (out_path != NULL) {
        FILE *f = fopen(out_path, "w");
        if (f == NULL) {
            fprintf(stderr, "cannot write %s\n", out_path);
            return 1;
        }
        fwrite(OB, 1u, OL, f);
        fclose(f);
        fprintf(stderr, "wrote %s (%lu bytes)\n", out_path,
                (unsigned long)OL);
    } else {
        fwrite(OB, 1u, OL, stdout);
    }
    return 0;
}
