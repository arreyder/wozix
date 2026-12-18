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

#define VR_EMU_6502_STATIC
#include "vrEmu6502.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "a2fpga_bulkio.h"

/* The deterministic fixture prologue from test/vr6502_fixture.h: vrEmu6502
 * never initializes the flags/SP registers, so every fixture run must set
 * I/D/C and SP=$FD itself before its body (A2-1596). */
static const uint8_t PROLOGUE[6] = {
    0x78,       /* SEI  */
    0xD8,       /* CLD  */
    0x18,       /* CLC  */
    0xA2, 0xFD, /* LDX #$FD */
    0x9A        /* TXS  */
};

/* ------------------------------------------------------------------ */
/* Harness memory map                                                  */
/* ------------------------------------------------------------------ */

#define LC_BASE      0xE000u
#define OFF_DRIVER   0x0000u
#define OFF_COPY     0x0200u
#define OFF_FILL     0x0300u
#define OFF_SCROLL   0x0400u
#define OFF_ROWTAB   0x0500u
#define OFF_LOADER   0x0600u
#define OFF_HALT     0x0700u

#define CELL_PROC    0xE780u /* 4 bytes: PROC[0], PROC[2] */
#define CELL_PAGES   0xE784u
#define CELL_FIRST   0xE785u
#define CELL_MODE    0xE786u
#define CELL_PAT     0xE787u
#define CELL_SRC     0xE788u
#define CELL_DST     0xE78Au
#define CELL_LEN     0xE78Cu
#define CELL_MODEOP  0xE78Eu
#define CELL_CTRL    0xE78Fu

#define HALT_ADDR    (LC_BASE + OFF_HALT)

typedef struct {
    uint8_t main_ram[65536];
    uint8_t aux_ram[65536];
    uint8_t lc_hi[0x2000]; /* $E000-$FFFF LC RAM */
    uint8_t ramrd;
    uint8_t ramwrt;
    uint8_t store80;
    a2f_bulkio_t bulk;
    a2f_bulkio_bus_t bus;
    VrEmu6502 *cpu;
    int halted;
    uint64_t cpu_ticks;
    uint64_t engine_ticks;
    uint32_t bad_access;
    uint32_t store80_on_during_data;
} bench_t;

static bench_t B;

/* ------------------------------------------------------------------ */
/* Mini assembler (one routine per buffer, absolute labels)            */
/* ------------------------------------------------------------------ */

typedef struct {
    uint8_t buf[512];
    size_t len;
    struct fix {
        size_t pos;
        uint16_t abs_pc;
        int label;
        int off;
        int is16;
        int lo;
    } fix[64];
    int nfix;
    uint16_t label[24];
    int have[24];
} asmt;

static void a_init(asmt *a)
{
    memset(a, 0, sizeof(*a));
}

static void a_raw(asmt *a, uint8_t b)
{
    if (a->len < sizeof(a->buf)) {
        a->buf[a->len++] = b;
    }
}

static void a_imm(asmt *a, uint8_t op, uint8_t v)
{
    a_raw(a, op);
    a_raw(a, v);
}

static void a_lbl(asmt *a, int id, uint16_t base)
{
    a->label[id] = (uint16_t)(base + a->len);
    a->have[id] = 1;
}

static void a_abs(asmt *a, uint8_t op, uint16_t addr)
{
    a_raw(a, op);
    a_raw(a, (uint8_t)(addr & 0xFFu));
    a_raw(a, (uint8_t)(addr >> 8));
}

/* op label+off (absolute) */
static void a_absl(asmt *a, uint8_t op, int id, int off, uint16_t base)
{
    struct fix *f;
    a_raw(a, op);
    f = &a->fix[a->nfix++];
    f->pos = a->len;
    f->abs_pc = (uint16_t)(base + a->len);
    f->label = id;
    f->off = off;
    f->is16 = 1;
    f->lo = 1;
    a_raw(a, 0u);
    f = &a->fix[a->nfix++];
    f->pos = a->len;
    f->abs_pc = (uint16_t)(base + a->len);
    f->label = id;
    f->off = off;
    f->is16 = 1;
    f->lo = 0;
    a_raw(a, 0u);
}

static void a_branch(asmt *a, uint8_t op, int id, uint16_t base)
{
    struct fix *f;
    a_raw(a, op);
    f = &a->fix[a->nfix++];
    f->pos = a->len;
    f->abs_pc = (uint16_t)(base + (uint16_t)a->len + 1u);
    f->label = id;
    f->off = 0;
    f->is16 = 0;
    a_raw(a, 0u);
}

static int a_finish(asmt *a)
{
    int i;
    for (i = 0; i < a->nfix; i++) {
        struct fix *f = &a->fix[i];
        if (!a->have[f->label]) {
            return -1;
        }
        if (f->is16) {
            uint16_t addr = (uint16_t)(a->label[f->label] + f->off);
            a->buf[f->pos] = f->lo ? (uint8_t)(addr & 0xFFu)
                                   : (uint8_t)(addr >> 8);
        } else {
            int disp = (int)a->label[f->label] - (int)f->abs_pc;
            if (disp < -128 || disp > 127) {
                return -1;
            }
            a->buf[f->pos] = (uint8_t)(int8_t)disp;
        }
    }
    return 0;
}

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
/* Bus + run loop                                                      */
/* ------------------------------------------------------------------ */

static uint8_t bus_read(void *ctx, uint16_t addr)
{
    bench_t *h = (bench_t *)ctx;
    if (addr >= A2F_BULKIO_BASE && addr < A2F_BULKIO_BASE + A2F_BULKIO_REGS) {
        uint8_t v = 0u;
        a2f_bulkio_read(&h->bulk, (uint8_t)(addr - A2F_BULKIO_BASE), &v);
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
    if (addr >= 0xC000u && addr <= 0xC0FFu) {
        return 0u;
    }
    if (addr >= 0xE000u) {
        return h->lc_hi[addr - 0xE000u];
    }
    if (addr >= 0xD000u) {
        return 0u;
    }
    if (addr >= 0x0200u && h->store80) {
        h->store80_on_during_data++;
    }
    return h->ramrd ? h->aux_ram[addr] : h->main_ram[addr];
}

static void bus_write(void *ctx, uint16_t addr, uint8_t v)
{
    bench_t *h = (bench_t *)ctx;
    if (addr >= A2F_BULKIO_BASE && addr < A2F_BULKIO_BASE + A2F_BULKIO_REGS) {
        a2f_bulkio_write(&h->bulk, (uint8_t)(addr - A2F_BULKIO_BASE), v);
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
        h->bad_access++;
        return;
    }
    if (addr >= 0xE000u) {
        h->lc_hi[addr - 0xE000u] = v;
        return;
    }
    if (addr >= 0x0200u && h->store80) {
        h->store80_on_during_data++;
    }
    if (h->ramwrt) {
        h->aux_ram[addr] = v;
    } else {
        h->main_ram[addr] = v;
    }
}

static uint8_t vbus_read(uint16_t addr, bool isDbg)
{
    (void)isDbg;
    return bus_read(&B, addr);
}

static void vbus_write(uint16_t addr, uint8_t v)
{
    bus_write(&B, addr, v);
}

static uint8_t pat_of(uint32_t i)
{
    return (uint8_t)(0x5Au + (uint8_t)(i * 7u) + (uint8_t)(i >> 8));
}

static void mem_init(void)
{
    uint32_t i;
    memset(&B, 0, sizeof(B));
    for (i = 0u; i < 65536u; i++) {
        B.main_ram[i] = pat_of(i);
        B.aux_ram[i] = (uint8_t)(pat_of(i) ^ 0xA5u);
    }
    B.bus.ctx = &B;
    B.bus.read = bus_read;
    B.bus.write = bus_write;
    a2f_bulkio_init(&B.bulk, &B.bus);
    B.store80 = 1u; /* hostile but legal: the engine clears and restores */
}

static void loader_init(uint16_t entry)
{
    uint8_t *p = &B.lc_hi[OFF_LOADER];
    memcpy(p, PROLOGUE, sizeof(PROLOGUE));
    p[6] = 0x20; /* JSR entry */
    p[7] = (uint8_t)(entry & 0xFFu);
    p[8] = (uint8_t)(entry >> 8);
    p[9] = 0x4C; /* JMP halt */
    p[10] = (uint8_t)(HALT_ADDR & 0xFFu);
    p[11] = (uint8_t)(HALT_ADDR >> 8);
    B.lc_hi[OFF_HALT] = 0x4C;
    B.lc_hi[OFF_HALT + 1] = (uint8_t)(HALT_ADDR & 0xFFu);
    B.lc_hi[OFF_HALT + 2] = (uint8_t)(HALT_ADDR >> 8);
}

/* LDY #len, LDX #x, JSR entry, JMP halt */
static void loader_init_regs(uint8_t lenlo, uint8_t x, uint16_t entry)
{
    uint8_t *p = &B.lc_hi[OFF_LOADER];
    memcpy(p, PROLOGUE, sizeof(PROLOGUE));
    p[6] = 0xA0;
    p[7] = lenlo;
    p[8] = 0xA2;
    p[9] = x;
    p[10] = 0x20;
    p[11] = (uint8_t)(entry & 0xFFu);
    p[12] = (uint8_t)(entry >> 8);
    p[13] = 0x4C;
    p[14] = (uint8_t)(HALT_ADDR & 0xFFu);
    p[15] = (uint8_t)(HALT_ADDR >> 8);
}

static void cpu_init(uint16_t entry)
{
    B.cpu = vrEmu6502New(CPU_W65C02, vbus_read, vbus_write);
    B.halted = 0;
    B.cpu_ticks = 0u;
    B.engine_ticks = 0u;
    loader_init(entry);
    vrEmu6502SetPC(B.cpu, (uint16_t)(LC_BASE + OFF_LOADER));
}

static void cpu_free(void)
{
    if (B.cpu != NULL) {
        vrEmu6502Destroy(B.cpu);
        B.cpu = NULL;
    }
}

static uint64_t run_to_halt(int with_engine)
{
    uint64_t guard = 0u;
    while (!B.halted && guard < 100000000u) {
        guard++;
        if (vrEmu6502GetPC(B.cpu) == HALT_ADDR) {
            B.halted = 1; /* stop before the halt loop's own instruction */
            break;
        }
        if (with_engine && (B.bulk.status & A2F_BULK_ST_BUSY) != 0u) {
            a2f_bulkio_cycle(&B.bulk);
            B.engine_ticks++;
            continue; /* the CPU is stretched by the engine's bus cycle */
        }
        vrEmu6502Tick(B.cpu);
        B.cpu_ticks++;
    }
    return B.cpu_ticks + B.engine_ticks;
}

/* The exact a2emu65 accounting: same reset prologue, same break-before-
 * halt instruction loop, vrEmu6502InstCycle per instruction. Used by the
 * cross-check so the two tools can be compared cycle for cycle. */
static uint64_t run_image_instcycles(const uint8_t *code, uint16_t load,
                                     size_t len, uint16_t pc, uint16_t halt)
{
    uint64_t cycles = 0u;
    VrEmu6502 *cpu;
    memcpy(B.main_ram + load, code, len);
    cpu = vrEmu6502New(CPU_W65C02, vbus_read, vbus_write);
    vrEmu6502Reset(cpu);
    vrEmu6502InstCycle(cpu); /* complete the reset sequence like a2emu65 */
    vrEmu6502SetPC(cpu, pc);
    while (cycles < 20000000u) {
        if (vrEmu6502GetPC(cpu) == halt) {
            break;
        }
        cycles += vrEmu6502InstCycle(cpu);
    }
    vrEmu6502Destroy(cpu);
    return cycles;
}

/* ------------------------------------------------------------------ */
/* Case runners                                                        */
/* ------------------------------------------------------------------ */

typedef struct {
    uint64_t sw_cycles;
    uint64_t hw_wall;
    uint64_t hw_cpu;
    uint64_t hw_engine;
    uint16_t eff;
    int ok;
    int err;
} result_t;

static uint8_t snap_main[65536];
static uint8_t snap_aux[65536];

static void snapshot_ram(void)
{
    memcpy(snap_main, B.main_ram, sizeof(snap_main));
    memcpy(snap_aux, B.aux_ram, sizeof(snap_aux));
}

/* Compare the full Main+Aux images except the $0100-$01FF stack page:
 * the two sides' JSR/return-address scratch differs by construction and
 * the model's operand window starts at $0200 anyway. */
static int ram_matches(void)
{
    unsigned k;
    for (k = 0u; k < 65536u; k++) {
        if (k >= 0x0100u && k <= 0x01FFu) {
            continue;
        }
        if (snap_main[k] != B.main_ram[k] || snap_aux[k] != B.aux_ram[k]) {
            return 0;
        }
    }
    return 1;
}

/* dir_aux = 0: src Main -> dst Aux; dir_aux = 1: src Aux -> dst Main. */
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
    mem_init();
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
    mem_init();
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
    r->err = (B.bulk.status & A2F_BULK_ST_ERR) ? 1 : 0;
    r->eff = B.bulk.moved;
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
    mem_init();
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
    mem_init();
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
    r->err = (B.bulk.status & A2F_BULK_ST_ERR) ? 1 : 0;
    r->eff = B.bulk.moved;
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
    mem_init();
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
    mem_init();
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
    r->err = (B.bulk.status & A2F_BULK_ST_ERR) ? 1 : 0;
    r->eff = B.bulk.moved;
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
            mem_init();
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
