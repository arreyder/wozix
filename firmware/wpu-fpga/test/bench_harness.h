/*
 * bench_harness.h — shared //e-lite host harness for the A2FPGA matched
 * A/B benchmarks (bulkio A2-1652, streaming reducer A2-1656).
 *
 * Provides: the deterministic 65C02 mini assembler with label fixups; the
 * //e-lite bus (Main/Aux RAM via RAMRD/RAMWRT, LC RAM $E000-$FFFF, the
 * $C000-$C005 switches, the $C011/$C013/$C014/$C018 status reads, and the
 * card window $C0C0-$C0CF dispatched to the plug-in bh_dev_t); the
 * vrEmu6502 run loop where a BUSY device steals the cycle; the A2-1596
 * deterministic fixture prologue; loader/halt scaffolding; and full-image
 * snapshots. Each including TU gets its own static copy.
 */
#ifndef BENCH_HARNESS_H
#define BENCH_HARNESS_H

#include <stdint.h>
#include <string.h>

#include "a2fpga_bulkio.h" /* window + switch constants, bus typedef */
#include "vrEmu6502.h"

/* The A2-1596 deterministic fixture prologue: vrEmu6502 never initializes
 * flags/SP, so every run sets I/D/C and SP=$FD itself before its body. */
static const uint8_t PROLOGUE[6] = {
    0x78,       /* SEI  */
    0xD8,       /* CLD  */
    0x18,       /* CLC  */
    0xA2, 0xFD, /* LDX #$FD */
    0x9A        /* TXS  */
};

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

/* Device hook: the bench-specific device (bulkio, streaming reducer, ...)
 * plugs its window access and its cycle engine in here. */
typedef struct bh_dev {
    int (*win_read)(struct bh_dev *d, uint8_t off, uint8_t *out);
    int (*win_write)(struct bh_dev *d, uint8_t off, uint8_t val);
    /* Second window at $C0D0-$C0DF (the A2Pico2/WPU slot-5 window used
     * by the A2-1665 end-to-end bench); NULL for single-window devices. */
    int (*win2_read)(struct bh_dev *d, uint8_t off, uint8_t *out);
    int (*win2_write)(struct bh_dev *d, uint8_t off, uint8_t val);
    int (*busy)(struct bh_dev *d);
    void (*tick)(struct bh_dev *d);
    void *ctx;
} bh_dev_t;

typedef struct {
    uint8_t main_ram[65536];
    uint8_t aux_ram[65536];
    uint8_t lc_hi[0x2000]; /* $E000-$FFFF LC RAM */
    uint8_t ramrd;
    uint8_t ramwrt;
    uint8_t store80;
    a2f_bulkio_bus_t bus;
    const bh_dev_t *dev;
    VrEmu6502 *cpu;
    int halted;
    uint64_t cpu_ticks;
    uint64_t engine_ticks;
    uint32_t bad_access;
    uint32_t store80_on_during_data;
    /* Optional CPU-tap for observers (A2-1665): called for every CPU bus
     * cycle with addr/data and is_write, before the model sees it. */
    void (*tap)(void *h, uint16_t addr, uint8_t data, int is_write);
} bench_t;

static bench_t B;

/* Set once by the including benchmark before its first mem_init(). */
static const bh_dev_t *bh_default_dev;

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
/* Bus + run loop                                                      */
/* ------------------------------------------------------------------ */

static uint8_t bus_read(void *ctx, uint16_t addr)
{
    bench_t *h = (bench_t *)ctx;
    if (addr >= A2F_BULKIO_BASE && addr < A2F_BULKIO_BASE + A2F_BULKIO_REGS) {
        uint8_t v = 0u;
        if (h->dev != NULL && h->dev->win_read != NULL) {
            if (h->dev->win_read((struct bh_dev *)h->dev,
                                 (uint8_t)(addr - A2F_BULKIO_BASE), &v) != 0) {
                h->bad_access++;
            }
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
    if (addr >= 0xC0D0u && addr <= 0xC0DFu) {
        uint8_t v = 0u;
        if (h->dev != NULL && h->dev->win2_read != NULL) {
            if (h->dev->win2_read((struct bh_dev *)h->dev,
                                  (uint8_t)(addr - 0xC0D0u), &v) != 0) {
                h->bad_access++;
            }
        }
        return v;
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
        if (h->dev != NULL && h->dev->win_write != NULL) {
            if (h->dev->win_write((struct bh_dev *)h->dev,
                                  (uint8_t)(addr - A2F_BULKIO_BASE), v) != 0) {
                h->bad_access++;
            }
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
    if (addr >= 0xC0D0u && addr <= 0xC0DFu) {
        if (h->dev != NULL && h->dev->win2_write != NULL) {
            if (h->dev->win2_write((struct bh_dev *)h->dev,
                                   (uint8_t)(addr - 0xC0D0u), v) != 0) {
                h->bad_access++;
            }
        }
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
    uint8_t v;
    (void)isDbg;
    v = bus_read(&B, addr);
    if (B.tap != NULL) {
        B.tap(&B, addr, v, 0);
    }
    return v;
}

static void vbus_write(uint16_t addr, uint8_t v)
{
    if (B.tap != NULL) {
        B.tap(&B, addr, v, 1);
    }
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
    B.dev = bh_default_dev;
    B.store80 = 1u; /* hostile but legal: the engine clears and restores */
}

__attribute__((unused)) static void loader_init(uint16_t entry)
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
        if (with_engine && B.dev != NULL && B.dev->busy != NULL &&
            B.dev->busy((struct bh_dev *)B.dev)) {
            B.dev->tick((struct bh_dev *)B.dev);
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
__attribute__((unused)) static uint64_t run_image_instcycles(const uint8_t *code, uint16_t load,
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

__attribute__((unused)) static void snapshot_ram(void)
{
    memcpy(snap_main, B.main_ram, sizeof(snap_main));
    memcpy(snap_aux, B.aux_ram, sizeof(snap_aux));
}

/* Compare the full Main+Aux images except the $0100-$01FF stack page:
 * the two sides' JSR/return-address scratch differs by construction and
 * the model's operand window starts at $0200 anyway. */
__attribute__((unused)) static int ram_matches(void)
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

#endif /* BENCH_HARNESS_H */
