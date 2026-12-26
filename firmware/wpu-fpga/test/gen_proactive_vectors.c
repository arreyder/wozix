/*
 * gen_proactive_vectors.c -- A2-1868 (GitHub #19 Phase 2) golden-vector
 * generator for rtl/a2fpga_proactive.v.
 *
 * The stimulus is produced by replaying deterministic sequences through
 * the C contract (src/a2fpga_proactive.c), emitting one 36-bit record
 * per model call.  The RTL testbench reads the same records and drives
 * the module cycle-for-cycle; expected values are written as separate
 * $readmemh files, one line per case.
 *
 * Record format (9 hex digits): [35:32] op, [31:16] a, [15:8] b, [7:0] c
 *   0 idle           1 port write  a=ext_off, c=value
 *   2 bus write      a=addr, c=data
 *   3 snoop_adv      (a2f_pro_cycle)
 *   4 port read      a=ext_off, c=expected rdata
 *   5 case end       a=case id (0-based)
 *   7 end of file    a=number of cases
 *
 * Usage:
 *   gen_proactive_vectors --out-dir DIR       generate the vector set
 *   gen_proactive_vectors --check DIR         replay and verify DIR
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "a2fpga_proactive.h"

#define OP_IDLE   0u
#define OP_PORTW  1u
#define OP_BUSW   2u
#define OP_ADV    3u
#define OP_PORTR  4u
#define OP_CASE   5u
#define OP_END    7u

#define MAX_CASES 96

/* ------------------------------------------------------------------ */
/* Snapshot of the contract's externally visible state                 */
/* ------------------------------------------------------------------ */

typedef struct {
    uint32_t crc;
    uint8_t  status;
    uint8_t  errcode;
    uint8_t  fifo;
    uint8_t  gen_lat;
    uint8_t  id_lat;
    uint16_t base;
    uint16_t len;
    uint32_t moved, hits, range, drops;
    uint8_t  dirty[A2F_PRO_DIRTY_REGS];
} snap_t;

static uint8_t wire_status(const a2f_proactive_t *p)
{
    uint8_t st = (uint8_t)(p->status & (uint8_t)~(A2F_PRO_ST_READY |
                                                  A2F_PRO_ST_BUSY));
    if (p->status & A2F_PRO_ST_VALID) {
        if (p->fifo_len != 0u) {
            st |= A2F_PRO_ST_BUSY;
        } else if (p->latched) {
            st |= A2F_PRO_ST_READY;
        }
    }
    return st;
}

static void snapshot(const a2f_proactive_t *p, snap_t *s)
{
    memcpy(s->dirty, p->dirty, sizeof(s->dirty));
    s->crc = p->crc_state ^ 0xFFFFFFFFu;
    s->status = wire_status(p);
    s->errcode = p->errcode;
    s->fifo = p->fifo_len;
    s->gen_lat = p->gen_lat;
    s->id_lat = p->id_lat;
    s->base = p->base;
    s->len = p->len;
    s->moved = p->moved;
    s->hits = p->hits;
    s->range = p->range;
    s->drops = p->drops;
}

/* ------------------------------------------------------------------ */
/* Generation                                                          */
/* ------------------------------------------------------------------ */

static a2f_proactive_t M;
static FILE *stim_f;
static FILE *exp_crc_f, *exp_status_f, *exp_errcode_f, *exp_dirty_f;
static FILE *exp_moved_f, *exp_hits_f, *exp_range_f, *exp_drops_f;
static FILE *exp_fifo_f, *exp_gen_f, *exp_id_f, *exp_base_f, *exp_len_f;
static unsigned nstim;
static int ncase;
static int gen_fail;

static void emit(uint32_t op, uint32_t a, uint32_t b, uint32_t c)
{
    unsigned long long w = ((unsigned long long)op << 32) |
                           ((unsigned long long)(a & 0xFFFFu) << 16) |
                           ((unsigned long long)(b & 0xFFu) << 8) |
                           (unsigned long long)(c & 0xFFu);
    fprintf(stim_f, "%09llx\n", w);
    nstim++;
}

static void g_portw(uint8_t ext_off, uint8_t v)
{
    (void)a2f_pro_port_write(&M, ext_off, v);
    emit(OP_PORTW, ext_off, 0u, v);
}

static void g_portr(uint8_t ext_off)
{
    uint8_t v = 0u;
    (void)a2f_pro_port_read(&M, ext_off, &v);
    emit(OP_PORTR, ext_off, 0u, v);
}

static void g_busw(uint16_t addr, uint8_t d)
{
    (void)a2f_pro_bus_write(&M, addr, d, A2F_PRO_FLAG_WRITE);
    emit(OP_BUSW, addr, 0u, d);
}

static void g_adv(void)
{
    (void)a2f_pro_cycle(&M);
    emit(OP_ADV, 0u, 0u, 0u);
}

static void g_idle(void)
{
    emit(OP_IDLE, 0u, 0u, 0u);
}

/* register access through the side-port */
static void wreg(uint8_t idx, uint8_t v)
{
    g_portw(A2F_PRO_EXT_IDX, idx);
    g_portw(A2F_PRO_EXT_DATA, v);
}

static void rreg(uint8_t idx)
{
    g_portw(A2F_PRO_EXT_IDX, idx);
    g_portr(A2F_PRO_EXT_DATA);
}

static void arm(uint16_t base, uint16_t len, uint8_t gen, uint8_t id)
{
    wreg(A2F_PRO_REG_BASE_LO, (uint8_t)(base & 0xFFu));
    wreg(A2F_PRO_REG_BASE_HI, (uint8_t)(base >> 8));
    wreg(A2F_PRO_REG_LEN_LO, (uint8_t)(len & 0xFFu));
    wreg(A2F_PRO_REG_LEN_HI, (uint8_t)(len >> 8));
    wreg(A2F_PRO_REG_GEN, gen);
    wreg(A2F_PRO_REG_IDTAG, id);
    wreg(A2F_PRO_REG_CTRL, A2F_PRO_CTRL_ARM);
}

static void set_seed(uint32_t seed)
{
    int k;
    for (k = 0; k < 4; k++) {
        wreg((uint8_t)(A2F_PRO_REG_SEED0 + k),
             (uint8_t)((seed >> (8 * k)) & 0xFFu));
    }
}

/* Full port-side observation of the result registers (also part of the
 * stimulus, so the RTL's read mux and auto-increment are checked). */
static void read_result_registers(void)
{
    uint8_t b;
    rreg(A2F_PRO_REG_STATUS);
    rreg(A2F_PRO_REG_CRC0);
    rreg(A2F_PRO_REG_CRC1);
    rreg(A2F_PRO_REG_CRC2);
    rreg(A2F_PRO_REG_CRC3);
    for (b = 0u; b < A2F_PRO_DIRTY_REGS; b++) {
        rreg((uint8_t)(A2F_PRO_REG_DIRTY0 + b));
    }
    rreg(A2F_PRO_REG_MOVED0);
    rreg(A2F_PRO_REG_MOVED1);
    rreg(A2F_PRO_REG_MOVED2);
    rreg(A2F_PRO_REG_MOVED3);
    rreg(A2F_PRO_REG_DROPS0);
    rreg(A2F_PRO_REG_RANGE0);
    rreg(A2F_PRO_REG_HITS0);
    rreg(A2F_PRO_REG_FIFO);
    /* A2-1911 sequential-publication state */
    rreg(A2F_PRO_REG_BANK);
    rreg(A2F_PRO_REG_WRITTEN0);
    rreg(A2F_PRO_REG_WRITTEN1);
    rreg(A2F_PRO_REG_LATCH);
    rreg(A2F_PRO_REG_EPOCH);
    /* A2-3586/3689 multi-reducer, cumulative total and capability regs */
    for (b = 0u; b < 4u; b++) rreg((uint8_t)(A2F_PRO_REG_SUM0 + b));
    rreg(A2F_PRO_REG_XOR);
    for (b = 0u; b < 4u; b++) rreg((uint8_t)(A2F_PRO_REG_NL0 + b));
    for (b = 0u; b < 4u; b++) rreg((uint8_t)(A2F_PRO_REG_ZERO0 + b));
    for (b = 0u; b < 4u; b++) rreg((uint8_t)(A2F_PRO_REG_HI0 + b));
    for (b = 0u; b < 4u; b++) rreg((uint8_t)(A2F_PRO_REG_TOTAL0 + b));
    rreg(A2F_PRO_REG_CAPS2);
    /* gh#52 speculative line-index register map */
    rreg(A2F_PRO_REG_LINE_CAPS);
    rreg(A2F_PRO_REG_LINE_FLAGS);
    rreg(A2F_PRO_REG_LINE_COUNT);
    for (b = 0u; b < A2F_PRO_LINE_CAP; b++) {
        rreg((uint8_t)(A2F_PRO_REG_LINE_LO0 + b));
    }
    rreg(A2F_PRO_REG_LINE_HI0);
    rreg(A2F_PRO_REG_LINE_HI1);
}

static void check_query(const char *what)
{
    uint32_t crc = 0u;
    uint8_t dirty[A2F_PRO_DIRTY_REGS];
    uint8_t reason = 0u;
    int q = a2f_pro_query(&M, &crc, dirty, &reason);
    snap_t s;

    snapshot(&M, &s);
    if (q == A2F_PRO_Q_READY) {
        if (crc != s.crc || memcmp(dirty, s.dirty, sizeof(dirty)) != 0 ||
            !(s.status & A2F_PRO_ST_READY)) {
            fprintf(stderr, "check_query(%s): READY inconsistent\n", what);
            gen_fail = 1;
        }
    } else if (q == A2F_PRO_Q_BUSY) {
        if (!(s.status & A2F_PRO_ST_BUSY)) {
            fprintf(stderr, "check_query(%s): BUSY inconsistent\n", what);
            gen_fail = 1;
        }
    } else if (q == A2F_PRO_Q_INVALID) {
        if (s.status & A2F_PRO_ST_VALID) {
            fprintf(stderr, "check_query(%s): INVALID while VALID\n", what);
            gen_fail = 1;
        }
    } else if (s.status & A2F_PRO_ST_ARMED) {
        /* A2-1911: an armed, drained but incomplete publication reports
         * NOTREADY on purpose (written < len). */
        if (s.fifo != 0u) {
            fprintf(stderr, "check_query(%s): NOTREADY with a queued fifo\n",
                    what);
            gen_fail = 1;
        }
    }
    (void)reason;
}

static void print_dirty(FILE *f, const uint8_t d[A2F_PRO_DIRTY_REGS])
{
    int g;
    /* MSB-first: one 64-char line loads into a 256-bit $readmemh word */
    for (g = (int)A2F_PRO_DIRTY_REGS / 4 - 1; g >= 0; g--) {
        unsigned w = ((unsigned)d[4 * g + 3] << 24) |
                     ((unsigned)d[4 * g + 2] << 16) |
                     ((unsigned)d[4 * g + 1] << 8) |
                     (unsigned)d[4 * g];
        fprintf(f, "%08x", w);
    }
    fprintf(f, "\n");
}

static void case_end(const char *name, int id)
{
    snap_t s;

    /* Uniform full register readout: every case verifies the DIRTY and
     * counter registers through the port (A2-1874 removed the direct
     * dirty wire to drop the 256-way write decode). */
    read_result_registers();
    check_query(name);
    snapshot(&M, &s);
    if (id != ncase) {
        fprintf(stderr, "case_end(%s): id %d != %d\n", name, id, ncase);
        gen_fail = 1;
    }
    fprintf(exp_crc_f, "%08x\n", (unsigned)s.crc);
    fprintf(exp_status_f, "%02x\n", s.status);
    fprintf(exp_errcode_f, "%02x\n", s.errcode);
    print_dirty(exp_dirty_f, s.dirty);
    fprintf(exp_moved_f, "%08x\n", (unsigned)s.moved);
    fprintf(exp_hits_f, "%08x\n", (unsigned)s.hits);
    fprintf(exp_range_f, "%08x\n", (unsigned)s.range);
    fprintf(exp_drops_f, "%08x\n", (unsigned)s.drops);
    fprintf(exp_fifo_f, "%02x\n", s.fifo);
    fprintf(exp_gen_f, "%02x\n", s.gen_lat);
    fprintf(exp_id_f, "%02x\n", s.id_lat);
    fprintf(exp_base_f, "%04x\n", s.base);
    fprintf(exp_len_f, "%04x\n", s.len);
    emit(OP_CASE, (uint32_t)id, 0u, 0u);
    ncase++;
}

static uint8_t vec_byte(uint32_t i)
{
    return (uint8_t)(i * 7u + 3u);
}

static void case_ascending(unsigned n)
{
    char name[32];
    uint32_t i;

    snprintf(name, sizeof(name), "asc%u", n);
    arm(0x4000u, (uint16_t)n, 0u, 0u);
    for (i = 0u; i < n; i++) {
        g_busw((uint16_t)(0x4000u + i), vec_byte(i));
        g_adv();
    }
    case_end(name, ncase);
}

static void case_out_of_window(void)
{
    arm(0x4000u, 256u, 0u, 0u);
    g_busw(0x3FFFu, 0xAAu);   /* below */
    g_adv();
    g_busw(0x4100u, 0xBBu);   /* above */
    g_adv();
    g_idle();                /* a bus read is not snooped */
    g_busw(0x4000u, 0xCCu);  /* in window */
    g_adv();
    case_end("range", ncase);
}

static void case_stale_gen(void)
{
    arm(0x4000u, 256u, 7u, 9u);
    g_busw(0x4000u, 1u);
    g_adv();
    g_busw(0x4001u, 2u);
    g_adv();
    wreg(A2F_PRO_REG_GEN, 8u); /* mid-stream generation change */
    case_end("stale", ncase);
    /* re-arm with the new generation: fresh result */
    arm(0x4000u, 256u, 8u, 9u);
    g_busw(0x4002u, 3u);
    g_adv();
    case_end("stale-rearmed", ncase);
}

static void case_bad_id(void)
{
    arm(0x4000u, 256u, 0u, 4u);
    g_busw(0x4000u, 0x11u);
    g_adv();
    wreg(A2F_PRO_REG_IDTAG, 5u);
    case_end("badid", ncase);
    arm(0x4000u, 256u, 0u, 5u);
    g_busw(0x4001u, 0x22u);
    g_adv();
    case_end("badid-rearmed", ncase);
}

static void case_window_moved(void)
{
    arm(0x4000u, 256u, 0u, 0u);
    g_busw(0x4000u, 0x33u);
    g_adv();
    wreg(A2F_PRO_REG_LEN_HI, 2u); /* 256 -> 512 while armed */
    case_end("moved", ncase);
    arm(0x4000u, 512u, 0u, 0u);
    g_busw(0x40FFu, 0x44u);
    g_adv();
    case_end("moved-rearmed", ncase);
}

static void case_overflow(void)
{
    int i;
    arm(0x4000u, 256u, 0u, 0u);
    for (i = 0; i < 17; i++) {
        g_busw((uint16_t)(0x4000u + i), (uint8_t)i);
    }
    case_end("overflow", ncase);
    for (i = 0; i < 16; i++) {
        g_adv();
    }
    case_end("overflow-drained", ncase);
    arm(0x4000u, 256u, 1u, 0u);
    case_end("overflow-rearmed", ncase);
}

static void case_reorder(void)
{
    /* A2-1911: a duplicated/holed/reordered stream is a CPU pattern the
     * tap may observe but must never accept as a buffer snapshot. */
    arm(0x4000u, 4u, 0u, 0u);
    g_busw(0x4000u, 0x10u); /* expected */
    g_adv();
    g_busw(0x4002u, 0x12u); /* hole at 0x4001 -> SEQ fault */
    g_adv();
    g_busw(0x4001u, 0x11u); /* ignored after the fault */
    g_adv();
    g_busw(0x4000u, 0x11u); /* overwrite of an accepted byte: ignored */
    g_adv();
    if (M.written != 1u || M.errcode != A2F_PRO_ERR_SEQ ||
        (M.status & A2F_PRO_ST_VALID) != 0u) {
        fprintf(stderr, "reorder: model did not fault (written=%u err=%u)\n",
                (unsigned)M.written, (unsigned)M.errcode);
        gen_fail = 1;
    }
    case_end("reorder", ncase);
}

/* A2-1911: the unsupported sequences, one case each, plus the positive
 * complete publication.  Every negative must end invalid/not-ready. */
static void case_seq_contract(void)
{
    /* 1. zero writes */
    arm(0x4000u, 4u, 0u, 0u);
    case_end("seq-zero", ncase);

    /* 2. partial stream */
    arm(0x4000u, 4u, 0u, 0u);
    g_busw(0x4000u, 1u);
    g_adv();
    g_busw(0x4001u, 2u);
    g_adv();
    g_busw(0x4002u, 3u);
    g_adv();
    case_end("seq-partial", ncase);

    /* 3. duplicate + hole (total count equals len) */
    arm(0x4000u, 4u, 0u, 0u);
    g_busw(0x4000u, 1u);
    g_adv();
    g_busw(0x4001u, 2u);
    g_adv();
    g_busw(0x4001u, 3u); /* duplicate */
    g_adv();
    g_busw(0x4003u, 4u); /* hole at 0x4002 */
    g_adv();
    case_end("seq-dup-hole", ncase);

    /* 4. out-of-order */
    arm(0x4000u, 4u, 0u, 0u);
    g_busw(0x4000u, 1u);
    g_adv();
    g_busw(0x4002u, 3u);
    g_adv();
    case_end("seq-reorder", ncase);

    /* 5. post-commit overwrite */
    arm(0x4000u, 2u, 0u, 0u);
    g_busw(0x4000u, 1u);
    g_adv();
    g_busw(0x4001u, 2u);
    g_adv();
    g_busw(0x4000u, 9u);
    g_adv();
    case_end("seq-overwrite", ncase);

    /* 6. bank switch while armed / unknown bank at ARM */
    arm(0x4000u, 4u, 0u, 0u);
    g_busw(0x4000u, 1u);
    g_adv();
    wreg(A2F_PRO_REG_BANK, 1u); /* another bank: unverifiable */
    case_end("seq-bank", ncase);
    wreg(A2F_PRO_REG_BANK, A2F_PRO_BANK_MAIN);
    wreg(A2F_PRO_REG_BANK, A2F_PRO_BANK_UNKNOWN);
    arm(0x4000u, 4u, 0u, 0u);
    case_end("seq-bank-unknown", ncase);
    wreg(A2F_PRO_REG_BANK, A2F_PRO_BANK_MAIN);

    /* 7. stale / reused generation tag */
    arm(0x4000u, 2u, 7u, 0u);
    g_busw(0x4000u, 1u);
    g_adv();
    wreg(A2F_PRO_REG_GEN, 6u); /* reuse of an older tag */
    case_end("seq-stale-tag", ncase);

    /* 8. mutation interleaving a multi-byte readback */
    arm(0x4000u, 2u, 0u, 0u);
    g_busw(0x4000u, 1u);
    g_adv();
    g_busw(0x4001u, 2u);
    g_adv();
    wreg(A2F_PRO_EXT_IDX, A2F_PRO_REG_CRC0 | 0x80u);
    g_portr(A2F_PRO_EXT_DATA); /* byte 0 of the latched digest */
    g_busw(0x4000u, 9u);       /* post-commit store between bytes */
    g_adv();
    g_portr(A2F_PRO_EXT_DATA);
    g_portr(A2F_PRO_EXT_DATA);
    g_portr(A2F_PRO_EXT_DATA);
    case_end("seq-readback", ncase);

    /* positive: exact sequential publication of a small window */
    arm(0x4000u, 4u, 0u, 0u);
    g_busw(0x4000u, 0x11u);
    g_adv();
    g_busw(0x4001u, 0x22u);
    g_adv();
    g_busw(0x4002u, 0x33u);
    g_adv();
    g_busw(0x4003u, 0x44u);
    g_adv();
    if (M.written != 4u || M.latched != 1u ||
        (M.crc_state ^ 0xFFFFFFFFu) !=
            a2f_pro_crc32((const uint8_t *)"\x11\x22\x33\x44", 4u)) {
        fprintf(stderr, "seq-positive: model did not commit\n");
        gen_fail = 1;
    }
    case_end("seq-positive", ncase);

    /* a mutation after the commit must drop the latch again */
    g_busw(0x4003u, 0x55u);
    g_adv();
    if (M.latched != 0u || (M.status & A2F_PRO_ST_VALID) != 0u) {
        fprintf(stderr, "seq-post-commit: latch survived a mutation\n");
        gen_fail = 1;
    }
    case_end("seq-post-commit", ncase);
}

static void case_seed_multi(void)
{
    uint8_t part0[100], part1[200], combined[300];
    uint32_t crc0;
    int i;

    for (i = 0; i < 100; i++) {
        part0[i] = (uint8_t)(i & 0x3Fu);
    }
    for (i = 0; i < 200; i++) {
        part1[i] = (uint8_t)(0x80u + i);
    }
    arm(0x4000u, 100u, 0u, 0u);
    for (i = 0; i < 100; i++) {
        g_busw((uint16_t)(0x4000u + i), part0[i]);
        g_adv();
    }
    crc0 = M.crc_state ^ 0xFFFFFFFFu;
    if (crc0 != a2f_pro_crc32(part0, 100u)) {
        fprintf(stderr, "seed_multi: window 0 crc mismatch\n");
        gen_fail = 1;
    }
    case_end("seed-window0", ncase);
    set_seed(crc0 ^ 0xFFFFFFFFu);
    arm(0x4100u, 200u, 0u, 0u);
    for (i = 0; i < 200; i++) {
        g_busw((uint16_t)(0x4100u + i), part1[i]);
        g_adv();
    }
    memcpy(combined, part0, 100u);
    memcpy(combined + 100u, part1, 200u);
    if ((M.crc_state ^ 0xFFFFFFFFu) != a2f_pro_crc32(combined, 300u)) {
        fprintf(stderr, "seed_multi: joined crc mismatch\n");
        gen_fail = 1;
    }
    case_end("seed-window1", ncase);
}

static void case_burst_reads(void)
{
    int k;

    arm(0x4000u, 64u, 0u, 0u);
    g_busw(0x4000u, 0x42u);
    g_adv();
    /* CRC + DIRTY burst with auto-increment (one index write each) */
    g_portw(A2F_PRO_EXT_IDX, A2F_PRO_REG_CRC0 | 0x80u);
    for (k = 0; k < 8; k++) {
        g_portr(A2F_PRO_EXT_DATA);
    }
    g_portw(A2F_PRO_EXT_IDX, A2F_PRO_REG_DIRTY0 | 0x80u);
    for (k = 0; k < (int)A2F_PRO_DIRTY_REGS; k++) {
        g_portr(A2F_PRO_EXT_DATA);
    }
    case_end("burst", ncase);
}

static void case_disarm(void)
{
    arm(0x4000u, 128u, 0u, 0u);
    g_busw(0x4000u, 0x5Au);
    g_adv();
    case_end("armed", ncase);
    wreg(A2F_PRO_REG_CTRL, A2F_PRO_CTRL_DISARM);
    case_end("disarmed", ncase);
    arm(0x4000u, 128u, 0u, 0u);
    case_end("rearmed", ncase);
}

static void case_chain(void)
{
    int i;
    uint8_t ep0;

    /* Wozix pattern: 2 x 512 B into the SAME buffer */
    arm(0x4000u, 512u, 1u, 0x33u);
    for (i = 0; i < 512; i++) {
        g_busw((uint16_t)(0x4000u + i), vec_byte((uint32_t)i));
        g_adv();
    }
    if (M.total != 512u || M.latched != 1u) {
        fprintf(stderr, "chain-block1: latched=%u total=%u\n",
                (unsigned)M.latched, (unsigned)M.total);
        gen_fail = 1;
    }
    case_end("chain-block1", ncase);

    ep0 = M.epoch;
    wreg(A2F_PRO_REG_CTRL, A2F_PRO_CTRL_ARM_CONTINUE);
    for (i = 0; i < 512; i++) {
        g_busw((uint16_t)(0x4000u + i), vec_byte((uint32_t)(i + 512)));
        g_adv();
    }
    if (M.total != 1024u || M.latched != 1u ||
        M.epoch != (uint8_t)(ep0 + 1u)) {
        fprintf(stderr, "chain-block2: latched=%u total=%u epoch=%u/%u\n",
                (unsigned)M.latched, (unsigned)M.total,
                (unsigned)M.epoch, (unsigned)ep0);
        gen_fail = 1;
    }
    case_end("chain-block2", ncase);

    /* different buffer + 200 B tail */
    arm(0x4400u, 512u, 2u, 0x34u);
    for (i = 0; i < 512; i++) {
        g_busw((uint16_t)(0x4400u + i), vec_byte((uint32_t)i));
        g_adv();
    }
    case_end("chain-diff1", ncase);
    wreg(A2F_PRO_REG_BASE_LO, 0x00u);
    wreg(A2F_PRO_REG_BASE_HI, 0x48u);
    wreg(A2F_PRO_REG_LEN_LO, 200u);
    wreg(A2F_PRO_REG_LEN_HI, 0x00u);
    ep0 = M.epoch;
    wreg(A2F_PRO_REG_CTRL, A2F_PRO_CTRL_ARM_CONTINUE);
    for (i = 0; i < 200; i++) {
        g_busw((uint16_t)(0x4800u + i), vec_byte((uint32_t)(512 + i)));
        g_adv();
    }
    if (M.total != 712u || M.latched != 1u ||
        M.epoch != (uint8_t)(ep0 + 1u)) {
        fprintf(stderr, "chain-tail: latched=%u total=%u\n",
                (unsigned)M.latched, (unsigned)M.total);
        gen_fail = 1;
    }
    case_end("chain-tail", ncase);

    /* incomplete window: continuation must refuse fail-closed */
    arm(0x4000u, 16u, 0u, 0u);
    g_busw(0x4000u, 1u);
    g_adv();
    g_busw(0x4001u, 2u);
    g_adv();
    wreg(A2F_PRO_REG_CTRL, A2F_PRO_CTRL_ARM_CONTINUE);
    if (M.errcode != A2F_PRO_ERR_CONT ||
        (M.status & A2F_PRO_ST_VALID) != 0u) {
        fprintf(stderr, "chain-incomplete: not refused\n");
        gen_fail = 1;
    }
    case_end("chain-incomplete", ncase);
}

static void case_busy_ready(void)
{
    arm(0x4000u, 3u, 0u, 0u);
    g_busw(0x4000u, 1u);
    g_busw(0x4001u, 2u);
    g_busw(0x4002u, 3u);
    case_end("busy3", ncase);
    g_adv();
    case_end("busy2", ncase);
    g_adv();
    g_adv();
    case_end("ready", ncase);
}

static void case_line_index(void)
{
    static const uint16_t offsets[9] = {
        0u, 1u, 63u, 64u, 255u, 256u, 257u, 300u, 511u
    };
    int i;
    int k;

    /* positive 512 B window with offsets straddling the 256 boundary */
    arm(0x4000u, 512u, 0x41u, 0x52u);
    for (i = 0; i < 512; i++) {
        uint8_t v = (uint8_t)((i & 0x3Fu) + 0x20u);
        for (k = 0; k < 9; k++) {
            if (i == (int)offsets[k]) {
                v = 0x0Au;
            }
        }
        g_busw((uint16_t)(0x4000u + i), v);
        g_adv();
    }
    if (M.line_complete != 1u || M.line_count != 9u ||
        M.line_overflow != 0u || M.line_unsupported != 0u) {
        fprintf(stderr, "line-512: model line state mismatch\n");
        gen_fail = 1;
    }
    case_end("line-512", ncase);

    /* partial final block with a LF at the last byte */
    arm(0x4100u, 200u, 0x42u, 0x53u);
    for (i = 0; i < 200; i++) {
        uint8_t v = (i == 50 || i == 199) ? 0x0Au : 0x61u;
        g_busw((uint16_t)(0x4100u + i), v);
        g_adv();
    }
    if (M.line_complete != 1u || M.line_count != 2u) {
        fprintf(stderr, "line-partial: model line state mismatch\n");
        gen_fail = 1;
    }
    case_end("line-partial", ncase);

    /* dense overflow: count reducer exact, offsets rejected */
    arm(0x4200u, 32u, 0x43u, 0x54u);
    for (i = 0; i < 32; i++) {
        g_busw((uint16_t)(0x4200u + i), 0x0Au);
        g_adv();
    }
    if (M.line_complete != 0u || M.line_overflow != 1u ||
        M.nl_count != 32u) {
        fprintf(stderr, "line-overflow: model line state mismatch\n");
        gen_fail = 1;
    }
    case_end("line-overflow", ncase);

    /* window > 512 B: UNSUPPORTED, reducer still exact */
    arm(0x4300u, 513u, 0x44u, 0x55u);
    for (i = 0; i < 513; i++) {
        uint8_t v = (i == 0 || i == 512) ? 0x0Au : 0x20u;
        g_busw((uint16_t)(0x4300u + i), v);
        g_adv();
    }
    if (M.line_complete != 0u || M.line_unsupported != 1u ||
        M.nl_count != 2u) {
        fprintf(stderr, "line-unsupported: model line state mismatch\n");
        gen_fail = 1;
    }
    case_end("line-unsupported", ncase);
}

static int open_outputs(const char *dir)
{
    char path[512];

    snprintf(path, sizeof(path), "%s/stim.hex", dir);
    stim_f = fopen(path, "w");
    snprintf(path, sizeof(path), "%s/exp_crc.hex", dir);
    exp_crc_f = fopen(path, "w");
    snprintf(path, sizeof(path), "%s/exp_status.hex", dir);
    exp_status_f = fopen(path, "w");
    snprintf(path, sizeof(path), "%s/exp_errcode.hex", dir);
    exp_errcode_f = fopen(path, "w");
    snprintf(path, sizeof(path), "%s/exp_dirty.hex", dir);
    exp_dirty_f = fopen(path, "w");
    snprintf(path, sizeof(path), "%s/exp_moved.hex", dir);
    exp_moved_f = fopen(path, "w");
    snprintf(path, sizeof(path), "%s/exp_hits.hex", dir);
    exp_hits_f = fopen(path, "w");
    snprintf(path, sizeof(path), "%s/exp_range.hex", dir);
    exp_range_f = fopen(path, "w");
    snprintf(path, sizeof(path), "%s/exp_drops.hex", dir);
    exp_drops_f = fopen(path, "w");
    snprintf(path, sizeof(path), "%s/exp_fifo.hex", dir);
    exp_fifo_f = fopen(path, "w");
    snprintf(path, sizeof(path), "%s/exp_gen.hex", dir);
    exp_gen_f = fopen(path, "w");
    snprintf(path, sizeof(path), "%s/exp_id.hex", dir);
    exp_id_f = fopen(path, "w");
    snprintf(path, sizeof(path), "%s/exp_base.hex", dir);
    exp_base_f = fopen(path, "w");
    snprintf(path, sizeof(path), "%s/exp_len.hex", dir);
    exp_len_f = fopen(path, "w");
    if (stim_f == NULL || exp_crc_f == NULL || exp_status_f == NULL ||
        exp_errcode_f == NULL || exp_dirty_f == NULL || exp_moved_f == NULL ||
        exp_hits_f == NULL || exp_range_f == NULL || exp_drops_f == NULL ||
        exp_fifo_f == NULL || exp_gen_f == NULL || exp_id_f == NULL ||
        exp_base_f == NULL || exp_len_f == NULL) {
        fprintf(stderr, "gen_proactive_vectors: cannot write %s\n", dir);
        return 1;
    }
    return 0;
}

static void close_outputs(void)
{
    fclose(stim_f);
    fclose(exp_crc_f);
    fclose(exp_status_f);
    fclose(exp_errcode_f);
    fclose(exp_dirty_f);
    fclose(exp_moved_f);
    fclose(exp_hits_f);
    fclose(exp_range_f);
    fclose(exp_drops_f);
    fclose(exp_fifo_f);
    fclose(exp_gen_f);
    fclose(exp_id_f);
    fclose(exp_base_f);
    fclose(exp_len_f);
}

static int generate(const char *dir)
{
    nstim = 0u;
    ncase = 0;
    gen_fail = 0;
    if (open_outputs(dir) != 0) {
        return 1;
    }

    /* One power-on state, like the RTL: the tape is a single run. */
    (void)a2f_pro_init(&M, NULL);

    case_ascending(256u);
    case_ascending(2048u);
    case_ascending(16384u);
    case_out_of_window();
    case_stale_gen();
    case_bad_id();
    case_window_moved();
    case_overflow();
    case_reorder();
    case_seq_contract();
    case_seed_multi();
    case_burst_reads();
    case_disarm();
    case_chain();
    case_busy_ready();
    case_line_index();

    emit(OP_END, (uint32_t)ncase, 0u, 0u);
    close_outputs();

    printf("gen_proactive_vectors: %d cases, %u stimuli -> %s\n", ncase,
           nstim, dir);
    if (gen_fail != 0) {
        fprintf(stderr, "gen_proactive_vectors: model self-checks failed\n");
        return 1;
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* --heldout: deterministic held-out bus trace (A2-1885)               */
/* ------------------------------------------------------------------ */

/* An independent LCG, chosen so the trace shares no structure with the
 * golden cases.  A2-1911: the tape is a SEQUENTIAL publication of a
 * 3287-byte window at $4000 -- one in-window store at each consecutive
 * address, with ~20% out-of-window noise ($3Fxx/$8xxx, tracked but
 * never accepted) and five 3-write bursts that leave the snoop pipeline
 * occupancy > 1.  An event stream that skipped/repeated/reordered an
 * address would be an unsupported sequence for the contract, so the
 * held-out tape deliberately does not. */
#define A2F_PRO_HOLDOUT_EVENTS 4096u
#define A2F_PRO_HOLDOUT_LEN    3287u  /* in-window sequential stores */

static uint32_t h_lcg;

static uint32_t hrand(void)
{
    h_lcg = h_lcg * 1103515245u + 12345u;
    return h_lcg >> 8;
}

static int generate_heldout(const char *dir)
{
    unsigned i;
    unsigned inwin = 0u;
    unsigned out = 0u;
    unsigned bursts = 0u;
    unsigned off = 0u;

    nstim = 0u;
    ncase = 0;
    gen_fail = 0;
    if (open_outputs(dir) != 0) {
        return 1;
    }
    h_lcg = 0x1885u;
    (void)a2f_pro_init(&M, NULL);
    arm(0x4000u, (uint16_t)A2F_PRO_HOLDOUT_LEN, 1u, 0x85u);

    for (i = 0u; i < A2F_PRO_HOLDOUT_EVENTS; i++) {
        uint32_t r;
        if ((i % 5u) == 4u) {
            r = hrand();
            g_busw((r & 1u) ? (uint16_t)(0x3F00u + (r % 0x100u))
                            : (uint16_t)(0x8000u + (r % 0x2000u)),
                   (uint8_t)(r >> 8));
            out++;
            g_adv();
            continue;
        }
        r = hrand();
        g_busw((uint16_t)(0x4000u + off), (uint8_t)(r >> 8));
        off++;
        inwin++;
        if ((i % 700u) == 650u) {
            int k;
            bursts++;
            for (k = 0; k < 2; k++) {
                r = hrand();
                g_busw((uint16_t)(0x4000u + off), (uint8_t)(r >> 8));
                off++;
                inwin++;
            }
            g_adv();
            g_adv();
            g_adv();
        } else {
            g_adv();
        }
    }
    if (off != A2F_PRO_HOLDOUT_LEN || inwin != A2F_PRO_HOLDOUT_LEN ||
        M.written != A2F_PRO_HOLDOUT_LEN || M.latched != 1u ||
        (M.status & A2F_PRO_ST_VALID) == 0u) {
        fprintf(stderr, "gen_proactive_vectors --heldout: publication "
                        "incomplete (off=%u written=%u latched=%u)\n",
                off, (unsigned)M.written, (unsigned)M.latched);
        gen_fail = 1;
    }
    case_end("heldout", 0);
    emit(OP_END, (uint32_t)ncase, 0u, 0u);
    close_outputs();

    printf("gen_proactive_vectors --heldout: events=%u inwin=%u out=%u "
           "bursts=%u stimuli=%u -> %s\n", (unsigned)A2F_PRO_HOLDOUT_EVENTS,
           inwin, out, bursts, nstim, dir);
    if (gen_fail != 0) {
        fprintf(stderr, "gen_proactive_vectors: held-out self-checks "
                        "failed\n");
        return 1;
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* --check replay                                                      */
/* ------------------------------------------------------------------ */

typedef struct {
    uint32_t crc;
    uint32_t moved, hits, range, drops;
    uint8_t status, errcode, fifo, gen, id;
    uint16_t base, len;
    uint8_t dirty[A2F_PRO_DIRTY_REGS];
    int got;
} expect_t;

static expect_t EXP[MAX_CASES];

static int load_file(const char *dir, const char *name, FILE **out)
{
    char path[512];
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    *out = fopen(path, "r");
    if (*out == NULL) {
        fprintf(stderr, "check: cannot open %s\n", path);
        return -1;
    }
    return 0;
}

/* One 64-hex-char dirty line = 8 groups of 8 hex digits, MSB first. */
static int check_load(const char *dir, int *n_out)
{
    FILE *f;
    unsigned v;
    int n = 0;

    memset(EXP, 0, sizeof(EXP));
    if (load_file(dir, "exp_status.hex", &f) != 0) return -1;
    while (fscanf(f, "%x", &v) == 1 && n < MAX_CASES) EXP[n].status = (uint8_t)v, n++;
    fclose(f);
    *n_out = n;
    if (load_file(dir, "exp_errcode.hex", &f) != 0) return -1;
    n = 0;
    while (fscanf(f, "%x", &v) == 1 && n < MAX_CASES) EXP[n].errcode = (uint8_t)v, n++;
    fclose(f);
    if (load_file(dir, "exp_crc.hex", &f) != 0) return -1;
    n = 0;
    while (fscanf(f, "%x", &v) == 1 && n < MAX_CASES) EXP[n].crc = v, n++;
    fclose(f);
    if (load_file(dir, "exp_moved.hex", &f) != 0) return -1;
    n = 0;
    while (fscanf(f, "%x", &v) == 1 && n < MAX_CASES) EXP[n].moved = v, n++;
    fclose(f);
    if (load_file(dir, "exp_hits.hex", &f) != 0) return -1;
    n = 0;
    while (fscanf(f, "%x", &v) == 1 && n < MAX_CASES) EXP[n].hits = v, n++;
    fclose(f);
    if (load_file(dir, "exp_range.hex", &f) != 0) return -1;
    n = 0;
    while (fscanf(f, "%x", &v) == 1 && n < MAX_CASES) EXP[n].range = v, n++;
    fclose(f);
    if (load_file(dir, "exp_drops.hex", &f) != 0) return -1;
    n = 0;
    while (fscanf(f, "%x", &v) == 1 && n < MAX_CASES) EXP[n].drops = v, n++;
    fclose(f);
    if (load_file(dir, "exp_fifo.hex", &f) != 0) return -1;
    n = 0;
    while (fscanf(f, "%x", &v) == 1 && n < MAX_CASES) EXP[n].fifo = (uint8_t)v, n++;
    fclose(f);
    if (load_file(dir, "exp_gen.hex", &f) != 0) return -1;
    n = 0;
    while (fscanf(f, "%x", &v) == 1 && n < MAX_CASES) EXP[n].gen = (uint8_t)v, n++;
    fclose(f);
    if (load_file(dir, "exp_id.hex", &f) != 0) return -1;
    n = 0;
    while (fscanf(f, "%x", &v) == 1 && n < MAX_CASES) EXP[n].id = (uint8_t)v, n++;
    fclose(f);
    if (load_file(dir, "exp_base.hex", &f) != 0) return -1;
    n = 0;
    while (fscanf(f, "%x", &v) == 1 && n < MAX_CASES) EXP[n].base = (uint16_t)v, n++;
    fclose(f);
    if (load_file(dir, "exp_len.hex", &f) != 0) return -1;
    n = 0;
    while (fscanf(f, "%x", &v) == 1 && n < MAX_CASES) EXP[n].len = (uint16_t)v, n++;
    fclose(f);
    if (load_file(dir, "exp_dirty.hex", &f) != 0) return -1;
    n = 0;
    while (n < MAX_CASES) {
        unsigned g[8];
        int k;
        if (fscanf(f, "%8x%8x%8x%8x%8x%8x%8x%8x", &g[0], &g[1], &g[2],
                   &g[3], &g[4], &g[5], &g[6], &g[7]) != 8) {
            break;
        }
        for (k = 0; k < 8; k++) {
            unsigned w = g[k];
            int base_byte = 28 - 4 * k;
            EXP[n].dirty[base_byte + 3] = (uint8_t)(w >> 24);
            EXP[n].dirty[base_byte + 2] = (uint8_t)(w >> 16);
            EXP[n].dirty[base_byte + 1] = (uint8_t)(w >> 8);
            EXP[n].dirty[base_byte + 0] = (uint8_t)w;
        }
        n++;
    }
    fclose(f);
    return 0;
}

static int check(const char *dir)
{
    char path[512];
    FILE *f;
    int fails = 0;
    int total = 0;
    unsigned long long w;
    int k = 0;

    if (check_load(dir, &total) != 0) {
        return 1;
    }
    snprintf(path, sizeof(path), "%s/stim.hex", dir);
    f = fopen(path, "r");
    if (f == NULL) {
        fprintf(stderr, "check: cannot open %s\n", path);
        return 1;
    }
    (void)a2f_pro_init(&M, NULL); /* power-on: seed 0xFFFFFFFF, unarmed */
    while (fscanf(f, "%llx", &w) == 1) {
        uint32_t op = (uint32_t)(w >> 32);
        uint32_t a = (uint32_t)((w >> 16) & 0xFFFFu);
        uint32_t c = (uint32_t)(w & 0xFFu);
        switch (op) {
        case OP_IDLE:
            break;
        case OP_PORTW:
            (void)a2f_pro_port_write(&M, (uint8_t)a, (uint8_t)c);
            break;
        case OP_BUSW:
            (void)a2f_pro_bus_write(&M, (uint16_t)a, (uint8_t)c,
                                    A2F_PRO_FLAG_WRITE);
            break;
        case OP_ADV:
            (void)a2f_pro_cycle(&M);
            break;
        case OP_PORTR: {
            uint8_t v = 0u;
            (void)a2f_pro_port_read(&M, (uint8_t)a, &v);
            if (v != (uint8_t)c) {
                fprintf(stderr, "check: port read %02x -> %02x, expected "
                                "%02x\n", a, v, c);
                fails++;
            }
            break;
        }
        case OP_CASE: {
            snap_t s;
            int bad = 0;
            if (k >= MAX_CASES || k >= total) {
                fprintf(stderr, "check: more cases than expected files\n");
                fails++;
                k++;
                break;
            }
            snapshot(&M, &s);
            bad = (s.crc != EXP[k].crc) || (s.status != EXP[k].status) ||
                  (s.errcode != EXP[k].errcode) || (s.fifo != EXP[k].fifo) ||
                  (s.gen_lat != EXP[k].gen) || (s.id_lat != EXP[k].id) ||
                  (s.base != EXP[k].base) || (s.len != EXP[k].len) ||
                  (s.moved != EXP[k].moved) || (s.hits != EXP[k].hits) ||
                  (s.range != EXP[k].range) || (s.drops != EXP[k].drops) ||
                  (memcmp(s.dirty, EXP[k].dirty, sizeof(s.dirty)) != 0);
            if (bad) {
                fprintf(stderr, "check: case %d mismatch (crc %08x/%08x "
                                "status %02x/%02x)\n", k, s.crc,
                        EXP[k].crc, s.status, EXP[k].status);
                fails++;
            }
            k++;
            break;
        }
        case OP_END:
            break;
        default:
            fprintf(stderr, "check: unknown op %u\n", op);
            fails++;
            break;
        }
    }
    fclose(f);
    printf("gen_proactive_vectors --check: %d cases replayed, %d failures\n",
           k, fails);
    return fails == 0 ? 0 : 1;
}

int main(int argc, char **argv)
{
    const char *dir = "build/proactive-vectors";
    int i;

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--out-dir") == 0 && i + 1 < argc) {
            dir = argv[++i];
        } else if (strcmp(argv[i], "--check") == 0 && i + 1 < argc) {
            dir = argv[++i];
            return check(dir);
        } else if (strcmp(argv[i], "--heldout") == 0 && i + 1 < argc) {
            dir = argv[++i];
            return generate_heldout(dir);
        } else {
            fprintf(stderr, "usage: %s --out-dir DIR | --check DIR | --heldout DIR\n",
                    argv[0]);
            return 2;
        }
    }
    return generate(dir);
}
