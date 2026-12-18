/*
 * bench_wpu_e2e_ab.c — end-to-end predictive-offload workload replay
 * (A2-1665, GitHub #21): a native 65C02 workload (scan a 1 KiB buffer
 * for matches, then checksum it) on vrEmu6502 in three modes:
 *
 *   (a) pure software CRC32                (WOZIX_NO_OFFLOAD=1 path)
 *   (b) reactive MMIO offload              (explicit submit + feed + poll)
 *   (c) end-to-end predictive offload      (A2FPGA observer -> RP2350
 *       worker precompute -> the guest consumes the verified coherent
 *       digest through the same MMIO window)
 *
 * The A2FPGA observer side is the real firmware/wpu-fpga capture core:
 * the CPU tap converts every watched bus cycle into an a2f_event_t and
 * pushes it into an a2f_capture ring, which is drained live into the
 * wpu_e2e_bridge (RP2350 worker). Hazards (watched write, $C073 bank
 * switch, 60 Hz-style IRQ preemption) must force recomputes and never a
 * stale serve (`serve_mismatches == 0`).
 *
 * The 65C02 program shapes and the tap filter are adapted from the
 * A2-1661 test (firmware/wpu-rp2350/test/wpu_emu65_snoop_test.c) so the
 * two suites agree on the guest ABI.
 */
#define VR_EMU_6502_STATIC
#include "vendor/vrEmu6502/src/vrEmu6502.h"

#include <stdio.h>
#include <string.h>

#include "a2fpga_capture.h"
#include "wpu_e2e_bridge.h"

#define DATA 0x4000
#define DATALEN 1024
#define BLK 512
#define MMIO_BASE 0xC0D0u /* A2Pico2 slot-5 window */

static int check_fails;
static int check_count;

#define CHECK(cond, msg)                                                  \
    do {                                                                  \
        check_count++;                                                    \
        if (!(cond)) {                                                    \
            check_fails++;                                                \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));        \
        }                                                                 \
    } while (0)

/* ------------------------------------------------------------------ */
/* Harness                                                             */
/* ------------------------------------------------------------------ */

static uint8_t flat[2 * 65536];
static uint8_t cur_bank;
static wpu_e2e_bridge_t br;
static wpu_mmio_t mmio_s;
static VrEmu6502 *cpu;
static uint32_t sim_cycles;
static int tap_on;
static int irq_pending;
static uint32_t irq_period; /* 0 = no ticks */
static uint32_t irq_next;
static uint32_t irq_clear_at;

static a2f_event_t ring[8192];
static a2f_capture_t cap;
static uint32_t tap_last_cycle;

static int tapped(uint16_t a)
{
    return (a >= DATA && a < DATA + 0x800) || a == WPU_PRED_C073_ADDR ||
           (a >= 0xC0D0 && a <= 0xC0DF) || a >= 0xFFFE;
}

static void tap_event(uint16_t addr, uint8_t data, int is_write)
{
    uint8_t flags = 0u;
    if (tap_on && tapped(addr)) {
        if (is_write) {
            flags |= A2F_FLAG_WRITE;
        }
        if (irq_pending) {
            flags |= A2F_FLAG_IRQ;
        }
        a2f_capture_push(&cap, sim_cycles, addr, data, flags);
        tap_last_cycle = sim_cycles;
    }
}

/* Drain the observer ring into the worker and pump a few jobs: the
 * bystander RP2350 runs while the guest is busy. */
static void observer_idle(void)
{
    if (a2f_capture_count(&cap) > 0u) {
        wpu_e2e_bridge_drain(&br, &cap);
        a2f_capture_init(&cap, ring, sizeof(ring) / sizeof(ring[0]), NULL);
    }
    wpu_e2e_bridge_worker(&br, 4u);
}

static uint8_t emu_read(uint16_t addr, bool isDbg)
{
    uint8_t v;
    if (addr >= MMIO_BASE && addr <= MMIO_BASE + WPU_WINDOW_LEN - 1u) {
        v = wpu_mmio_read(&mmio_s, addr - MMIO_BASE);
    } else if (addr < 0x1000 || addr >= 0xC000) {
        v = flat[addr];
    } else {
        v = flat[(size_t)cur_bank * 65536 + addr];
    }
    if (!isDbg) {
        tap_event(addr, v, 0);
    }
    return v;
}

static void mmio_write(uint8_t off, uint8_t val)
{
    /* E2E demand op (10): the guest asks for the chained CRC of a range;
     * the bridge serves each block from the coherent predictor cache or
     * recomputes. The result lands in R0..R3 and STATUS.READY. */
    if (off == WPU_REG_CTRL && (val & WPU_CTRL_START) &&
        (val & 0x0Fu) == 0x0Au) {
        uint16_t addr = (uint16_t)(mmio_s.regs[WPU_REG_A0] |
                                   ((uint16_t)mmio_s.regs[WPU_REG_A0 + 1] << 8));
        uint16_t len = (uint16_t)(mmio_s.regs[WPU_REG_B0] |
                                  ((uint16_t)mmio_s.regs[WPU_REG_B0 + 1] << 8));
        uint32_t crc = 0u; /* fresh digest: 0 = zlib combine convention */
        uint32_t off2 = 0u;
        uint8_t any_hit = 0u;
        while (off2 < len) {
            uint32_t n = len - off2;
            wpu_pred_digest_t d;
            uint8_t served = 0u;
            if (n > BLK) {
                n = BLK;
            }
            if (wpu_e2e_bridge_demand(&br, (uint16_t)(addr + off2),
                                      (uint16_t)n, cur_bank, &d,
                                      &served) < 0) {
                break;
            }
            crc = wpu_snoop_crc32_combine(crc, d.crc32_local, n);
            any_hit |= served;
            off2 += n;
        }
        mmio_s.regs[WPU_REG_R0] = (uint8_t)(crc & 0xFFu);
        mmio_s.regs[WPU_REG_R0 + 1] = (uint8_t)((crc >> 8) & 0xFFu);
        mmio_s.regs[WPU_REG_R0 + 2] = (uint8_t)((crc >> 16) & 0xFFu);
        mmio_s.regs[WPU_REG_R0 + 3] = (uint8_t)((crc >> 24) & 0xFFu);
        mmio_s.regs[WPU_REG_STATUS] = WPU_STATUS_READY;
        mmio_s.regs[WPU_REG_CTRL] = (uint8_t)(0x0Au | (any_hit ? 0x40u : 0u));
        (void)wpu_e2e_bridge_worker(&br, 8u);
        return;
    }
    wpu_mmio_write(&mmio_s, off, val);
}

static void emu_write(uint16_t addr, uint8_t val)
{
    tap_event(addr, val, 1);
    if (addr >= MMIO_BASE && addr <= MMIO_BASE + WPU_WINDOW_LEN - 1u) {
        mmio_write((uint8_t)(addr - MMIO_BASE), val);
        return;
    }
    if (addr == WPU_PRED_C073_ADDR) {
        cur_bank = (uint8_t)(val & 1u);
        return;
    }
    if (addr < 0x1000 || addr >= 0xC000) {
        flat[addr] = val;
    } else {
        flat[(size_t)cur_bank * 65536 + addr] = val;
    }
}

/* --- tiny assembler emitter (same shape as the A2-1661 suite) --- */
static uint8_t *ep;
static uint16_t here(void) { return (uint16_t)(ep - flat); }
static void eb(uint8_t v) { *ep++ = v; }
static void ew(uint16_t v) { eb((uint8_t)v); eb((uint8_t)(v >> 8)); }
static void emit_branch_to(uint8_t op, uint16_t target)
{
    uint16_t oa;
    eb(op);
    oa = here();
    eb((uint8_t)(target - (oa + 1)));
}
static int emit_branch(uint8_t op)
{
    int s;
    eb(op);
    s = (int)(ep - flat);
    eb(0);
    return s;
}
static void patch_branch(int slot)
{
    flat[slot] = (uint8_t)(here() - (slot + 1));
}
static void lda_imm(uint8_t v) { eb(0xA9); eb(v); }
static void lda_zp(uint8_t a) { eb(0xA5); eb(a); }
static void sta_zp(uint8_t a) { eb(0x85); eb(a); }
static void sta_abs(uint16_t a) { eb(0x8D); ew(a); }
static void emit_init(uint16_t buf, unsigned count)
{
    lda_imm((uint8_t)buf);
    sta_zp(0x30);
    lda_imm((uint8_t)(buf >> 8));
    sta_zp(0x31);
    lda_imm((uint8_t)count);
    sta_zp(0x24);
    lda_imm((uint8_t)(count >> 8));
    sta_zp(0x25);
    eb(0xA0);
    eb(0x00); /* LDY #$00 */
}
static void emit_scan(void)
{
    uint16_t loop = here();
    int s;
    eb(0xB1);
    eb(0x30); /* LDA ($30),Y */
    eb(0xC9);
    eb(0x5A); /* CMP #$5A (match count) */
    {
        int sm = emit_branch(0xD0);
        eb(0xE6);
        eb(0x26);
        patch_branch(sm);
    }
    eb(0xE6);
    eb(0x30); /* INC $30 */
    s = emit_branch(0xD0);
    eb(0xE6);
    eb(0x31);
    patch_branch(s);
    eb(0xC6);
    eb(0x24);
    eb(0xA5);
    eb(0x24);
    eb(0xC9);
    eb(0xFF);
    {
        int s2 = emit_branch(0xD0);
        eb(0xC6);
        eb(0x25);
        patch_branch(s2);
    }
    eb(0xA5);
    eb(0x24);
    eb(0x05);
    eb(0x25);
    emit_branch_to(0xD0, loop);
}
static uint16_t emit_halt(void)
{
    uint16_t h = here();
    eb(0x4C);
    ew(h);
    return h;
}

/* Demand op: A0/A1 = addr, B0/B1 = len, CTRL = START|10, poll READY,
 * copy R0..R3 to $0300. */
static void emit_demand(uint16_t addr, uint16_t len)
{
    lda_imm(0x0A);
    sta_abs(MMIO_BASE + WPU_REG_CTRL);
    lda_imm((uint8_t)addr);
    sta_abs(MMIO_BASE + WPU_REG_A0);
    lda_imm((uint8_t)(addr >> 8));
    sta_abs(MMIO_BASE + WPU_REG_A0 + 1);
    lda_imm((uint8_t)len);
    sta_abs(MMIO_BASE + WPU_REG_B0);
    lda_imm((uint8_t)(len >> 8));
    sta_abs(MMIO_BASE + WPU_REG_B0 + 1);
    lda_imm(0x8A);
    sta_abs(MMIO_BASE + WPU_REG_CTRL); /* START | 10 */
    {
        uint16_t poll = here();
        int s;
        eb(0xAD);
        ew(MMIO_BASE + WPU_REG_STATUS);
        eb(0x29);
        eb(0x80); /* AND #$80 */
        s = emit_branch(0xF0); /* BEQ poll */
        flat[s] = (uint8_t)(poll - (s + 1));
    }
    {
        unsigned k;
        for (k = 0u; k < 4u; k++) {
            eb(0xAD);
            ew((uint16_t)(MMIO_BASE + WPU_REG_R0 + k));
            sta_abs((uint16_t)(0x0300u + k));
        }
    }
}

/* --- programs --- */

/* (a) pure software bitwise CRC32 of DATALEN bytes -> $0300. */
static uint16_t build_sw_crc(void)
{
    uint16_t loop, bitloop;
    int br;
    unsigned k;
    ep = flat + 0x800;
    lda_imm(0x00);
    sta_zp(0x26); /* match counter */
    lda_imm(0xFF);
    sta_zp(0x23);
    sta_zp(0x22);
    sta_zp(0x21);
    sta_zp(0x20);
    emit_init(DATA, DATALEN);
    loop = here();
    eb(0xB1);
    eb(0x30); /* LDA ($30),Y */
    eb(0xC9);
    eb(0x5A); /* CMP #$5A */
    {
        int sm = emit_branch(0xD0);
        eb(0xE6);
        eb(0x26);
        patch_branch(sm);
    }
    eb(0x45);
    eb(0x20); /* EOR $20 */
    sta_zp(0x20);
    eb(0xA2);
    eb(0x08); /* LDX #8 */
    bitloop = here();
    eb(0x46);
    eb(0x23);
    eb(0x66);
    eb(0x22);
    eb(0x66);
    eb(0x21);
    eb(0x66);
    eb(0x20);
    br = emit_branch(0x90); /* BCC cont */
    eb(0xA5);
    eb(0x20);
    eb(0x49);
    eb(0x20);
    sta_zp(0x20);
    eb(0xA5);
    eb(0x21);
    eb(0x49);
    eb(0x83);
    sta_zp(0x21);
    eb(0xA5);
    eb(0x22);
    eb(0x49);
    eb(0xB8);
    sta_zp(0x22);
    eb(0xA5);
    eb(0x23);
    eb(0x49);
    eb(0xED);
    sta_zp(0x23);
    patch_branch(br);
    eb(0xCA);
    emit_branch_to(0xD0, bitloop);
    eb(0xE6);
    eb(0x30);
    br = emit_branch(0xD0);
    eb(0xE6);
    eb(0x31);
    patch_branch(br);
    eb(0xC6);
    eb(0x24);
    eb(0xA5);
    eb(0x24);
    eb(0xC9);
    eb(0xFF);
    {
        int s2 = emit_branch(0xD0);
        eb(0xC6);
        eb(0x25);
        patch_branch(s2);
    }
    eb(0xA5);
    eb(0x24);
    eb(0x05);
    eb(0x25);
    emit_branch_to(0xD0, loop);
    for (k = 0u; k < 4u; k++) {
        eb(0xA5);
        eb((uint8_t)(0x20 + k));
        eb(0x49);
        eb(0xFF);
        sta_abs((uint16_t)(0x0300u + k));
    }
    lda_zp(0x26);
    sta_abs(0x0200u); /* match count */
    return emit_halt();
}

/* (b) reactive MMIO feed: CRC32-INIT, one FEED per byte, CRC-FINAL. */
static uint16_t build_reactive(void)
{
    uint16_t loop;
    int br;
    unsigned k;
    ep = flat + 0x800;
    lda_imm(0x00);
    sta_zp(0x26);
    lda_imm((uint8_t)(0x80 | 4));
    sta_abs(MMIO_BASE + WPU_REG_CTRL); /* CRC32-INIT */
    emit_init(DATA, DATALEN);
    loop = here();
    eb(0xB1);
    eb(0x30);
    sta_abs(MMIO_BASE + WPU_REG_FEED); /* FEED */
    eb(0xC9);
    eb(0x5A); /* CMP #$5A */
    {
        int sm = emit_branch(0xD0);
        eb(0xE6);
        eb(0x26);
        patch_branch(sm);
    }
    eb(0xE6);
    eb(0x30);
    br = emit_branch(0xD0);
    eb(0xE6);
    eb(0x31);
    patch_branch(br);
    eb(0xC6);
    eb(0x24);
    eb(0xA5);
    eb(0x24);
    eb(0xC9);
    eb(0xFF);
    {
        int s2 = emit_branch(0xD0);
        eb(0xC6);
        eb(0x25);
        patch_branch(s2);
    }
    eb(0xA5);
    eb(0x24);
    eb(0x05);
    eb(0x25);
    emit_branch_to(0xD0, loop);
    lda_imm((uint8_t)(0x80 | 5));
    sta_abs(MMIO_BASE + WPU_REG_CTRL); /* CRC-FINAL */
    for (k = 0u; k < 4u; k++) {
        eb(0xAD);
        ew((uint16_t)(MMIO_BASE + WPU_REG_R0 + k));
        sta_abs((uint16_t)(0x0300u + k));
    }
    lda_zp(0x26);
    sta_abs(0x0200u);
    return emit_halt();
}

/* (c) predictive: scan the buffer (observer watches), then demand the
 * chained CRC through the MMIO window. */
static uint16_t build_predict(void)
{
    ep = flat + 0x800;
    lda_imm(0x00);
    sta_zp(0x26);
    emit_init(DATA, DATALEN);
    emit_scan();
    emit_demand(DATA, DATALEN);
    lda_zp(0x26);
    sta_abs(0x0200u);
    return emit_halt();
}

/* (c-hazard) scan, overwrite one watched byte, demand: the demand must
 * recompute (never serve the pre-write digest). */
static uint16_t build_predict_write(void)
{
    ep = flat + 0x800;
    lda_imm(0x00);
    sta_zp(0x26);
    emit_init(DATA, DATALEN);
    emit_scan();
    lda_imm(0x5A);
    sta_abs(DATA + 42u);
    emit_demand(DATA, DATALEN);
    lda_zp(0x26);
    sta_abs(0x0200u);
    return emit_halt();
}

/* (c-bank) scan bank 0, switch to bank 1, scan bank 1, demand bank 1. */
static uint16_t build_predict_bank(void)
{
    ep = flat + 0x800;
    lda_imm(0x00);
    sta_zp(0x26);
    lda_imm(0u);
    sta_abs(WPU_PRED_C073_ADDR);
    emit_init(DATA, DATALEN);
    emit_scan();
    lda_imm(1u);
    sta_abs(WPU_PRED_C073_ADDR);
    lda_imm(0x00);
    sta_zp(0x26);
    emit_init(DATA, DATALEN);
    emit_scan();
    emit_demand(DATA, DATALEN);
    lda_zp(0x26);
    sta_abs(0x0200u);
    return emit_halt();
}

/* (c-irq) scan with CLI and a handler at $0900 that RTIs; the harness
 * raises the IRQ line periodically so vector fetches interleave. */
static uint16_t build_predict_irq(void)
{
    uint8_t *save;
    ep = flat + 0x800;
    eb(0x58); /* CLI */
    lda_imm(0x00);
    sta_zp(0x26);
    emit_init(DATA, DATALEN);
    emit_scan();
    emit_demand(DATA, DATALEN);
    lda_zp(0x26);
    sta_abs(0x0200u);
    {
        uint16_t h = emit_halt();
        save = ep;
        ep = flat + 0x900; /* handler: INC $10 / RTI */
        eb(0xE6);
        eb(0x10);
        eb(0x40);
        ep = save;
        return h;
    }
}

/* --- run control --- */
static void fill_data(void)
{
    unsigned i;
    for (i = 0u; i < DATALEN; i++) {
        flat[DATA + i] = (uint8_t)(i * 31 + 7 + (i >> 4));
    }
    for (i = 0u; i < DATALEN; i++) {
        flat[65536 + DATA + i] = (uint8_t)(i * 17 + 99 + (i >> 3));
    }
}

static void fresh(void)
{
    fill_data();
    cur_bank = 0u;
    sim_cycles = 0u;
    irq_pending = 0;
    irq_period = 0u;
    irq_next = 0u;
    irq_clear_at = 0u;
    flat[0x10] = 0u;
    flat[0x0300] = flat[0x0301] = flat[0x0302] = flat[0x0303] = 0u;
    flat[0xFFFC] = 0x00;
    flat[0xFFFD] = 0x08;
    flat[0xFFFE] = 0x00;
    flat[0xFFFF] = 0x09;
    memset(&mmio_s, 0, sizeof(mmio_s));
    wpu_mmio_reset(&mmio_s);
    CHECK(wpu_e2e_bridge_init(&br, flat, 0x10000u, DATA, 0x800u) == 0,
          "bridge init");
    wpu_e2e_bridge_set_block(&br, BLK);
    a2f_capture_init(&cap, ring, sizeof(ring) / sizeof(ring[0]), NULL);
    tap_last_cycle = 0u;
}

static uint32_t run_until(uint16_t halt, uint32_t budget)
{
    uint32_t cycles = 0;
    if (cpu != NULL) {
        vrEmu6502Destroy(cpu);
    }
    cpu = vrEmu6502New(CPU_W65C02, emu_read, emu_write);
    vrEmu6502Reset(cpu);
    vrEmu6502SetPC(cpu, 0x0800);
    sim_cycles = 0u;
    tap_on = 1;
    while (cycles < budget) {
        if (vrEmu6502GetPC(cpu) == halt) {
            break;
        }
        if (irq_period != 0u && cycles >= irq_next) {
            *vrEmu6502Int(cpu) = IntRequested;
            irq_pending = 1;
            irq_next = cycles + irq_period;
            irq_clear_at = cycles + 200u; /* device ack window */
        }
        cycles += vrEmu6502InstCycle(cpu);
        sim_cycles = cycles;
        if (irq_pending && cycles >= irq_clear_at) {
            *vrEmu6502Int(cpu) = IntCleared;
            irq_pending = 0;
        }
        observer_idle();
    }
    tap_on = 0;
    return cycles;
}

static uint32_t crc32_host(const uint8_t *p, unsigned len)
{
    uint32_t crc = 0xFFFFFFFFu; /* standard CRC-32 init */
    unsigned i;
    for (i = 0u; i < len; i++) {
        uint8_t k;
        crc ^= p[i];
        for (k = 0u; k < 8u; k++) {
            crc = (crc >> 1) ^ (0xEDB88320u & (uint32_t)(0u - (crc & 1u)));
        }
    }
    return crc ^ 0xFFFFFFFFu;
}

static uint32_t result(void)
{
    return (uint32_t)flat[0x0300] | ((uint32_t)flat[0x0301] << 8) |
           ((uint32_t)flat[0x0302] << 16) | ((uint32_t)flat[0x0303] << 24);
}

typedef struct {
    const char *name;
    uint32_t sw;
    uint32_t reactive;
    uint32_t predict;
    uint32_t predict_write;
    uint32_t predict_bank;
    uint32_t predict_irq;
    uint32_t crc;
    uint32_t hits;
    uint32_t misses;
    uint32_t stale;
    uint32_t seq;
    uint32_t banks;
    uint32_t irqs;
    uint32_t matches;
} row_t;

static void run_modes(row_t *r)
{
    uint32_t ref;
    uint16_t halt;

    fresh();
    ref = crc32_host(flat + DATA, DATALEN);
    {
        unsigned i;
        r->matches = 0u;
        for (i = 0u; i < DATALEN; i++) {
            if (flat[DATA + i] == 0x5Au) {
                r->matches++;
            }
        }
    }

    /* (a) software */
    fresh();
    halt = build_sw_crc();
    r->sw = run_until(halt, 4000000u);
    r->crc = result();
    CHECK(r->crc == ref, "mode a: SW CRC == host reference");
    CHECK(flat[0x0200] == (uint8_t)r->matches, "mode a: match count");
    CHECK(br.stats.serve_mismatches == 0u, "mode a: no serve mismatch");
    r->stale += br.stats.serve_mismatches;

    /* (b) reactive */
    fresh();
    halt = build_reactive();
    r->reactive = run_until(halt, 4000000u);
    CHECK(result() == ref, "mode b: reactive CRC == reference");
    CHECK(flat[0x0200] == (uint8_t)r->matches, "mode b: match count");
    CHECK(br.stats.serve_mismatches == 0u, "mode b: no serve mismatch");
    r->stale += br.stats.serve_mismatches;

    /* (c) predictive (observer precompute + coherent demand) */
    fresh();
    halt = build_predict();
    r->predict = run_until(halt, 4000000u);
    observer_idle();
    CHECK(result() == ref, "mode c: predictive CRC == reference");
    CHECK(flat[0x0200] == (uint8_t)r->matches, "mode c: match count");
    CHECK(br.stats.serves_hit >= 1u, "mode c: at least one precomputed hit");
    CHECK(br.stats.serve_mismatches == 0u, "mode c: no serve mismatch");
    CHECK(br.snoop.stats.seq_classified > 0u, "mode c: SEQ observed");
    r->hits += br.stats.serves_hit;
    r->misses += br.stats.serves_miss;
    r->stale += br.stats.serve_mismatches;
    r->seq += br.snoop.stats.seq_classified;

    /* (c) write hazard */
    fresh();
    halt = build_predict_write();
    r->predict_write = run_until(halt, 4000000u);
    observer_idle();
    {
        uint32_t want = crc32_host(flat + DATA, DATALEN);
        CHECK(result() == want, "hazard write: CRC == post-write reference");
        CHECK(flat[0x0200] == (uint8_t)r->matches,
              "hazard write: match count");
        CHECK(br.stats.writes_watched >= 1u, "hazard write: write observed");
        CHECK(br.stats.serves_miss >= 1u, "hazard write: demand recomputed");
        CHECK(br.stats.serve_mismatches == 0u,
              "hazard write: 0 stale serves");
        r->hits += br.stats.serves_hit;
        r->misses += br.stats.serves_miss;
        r->stale += br.stats.serve_mismatches;
    }

    /* (c) $C073 bank-switch hazard */
    fresh();
    halt = build_predict_bank();
    r->predict_bank = run_until(halt, 4000000u);
    observer_idle();
    {
        uint32_t want = crc32_host(flat + 65536 + DATA, DATALEN);
        CHECK(result() == want, "hazard bank: CRC == bank1 reference");
        CHECK(flat[0x0200] == (uint8_t)r->matches,
              "hazard bank: match count");
        CHECK(br.stats.bank_switches >= 2u, "hazard bank: $C073 observed");
        CHECK(br.stats.serve_mismatches == 0u, "hazard bank: 0 stale serves");
        r->hits += br.stats.serves_hit;
        r->misses += br.stats.serves_miss;
        r->stale += br.stats.serve_mismatches;
        r->banks += br.stats.bank_switches;
    }

    /* (c) IRQ preemption */
    fresh();
    irq_period = 8000u;
    irq_next = 8000u;
    halt = build_predict_irq();
    r->predict_irq = run_until(halt, 4000000u);
    observer_idle();
    CHECK(flat[0x10] >= 1u, "hazard irq: handler ran");
    CHECK(br.stats.irq_boundaries >= 1u, "hazard irq: boundary observed");
    CHECK(result() == ref, "hazard irq: CRC == reference");
    CHECK(flat[0x0200] == (uint8_t)r->matches, "hazard irq: match count");
    CHECK(br.stats.serve_mismatches == 0u, "hazard irq: 0 stale serves");
    r->hits += br.stats.serves_hit;
    r->misses += br.stats.serves_miss;
    r->stale += br.stats.serve_mismatches;
    r->irqs += br.stats.irq_boundaries;

    /* WOZIX override: the caller selects software before any MMIO. */
    CHECK(wpu_e2e_offload_enabled("1", NULL) == 0,
          "WOZIX_NO_OFFLOAD=1 selects software");
    CHECK(wpu_e2e_offload_enabled(NULL, "0") == 0,
          "WOZIX_OFFLOAD=0 selects software");
}

int main(int argc, char **argv)
{
    row_t r;
    int json = 0;
    int i;

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--json") == 0) {
            json = 1;
        }
    }
    memset(&r, 0, sizeof(r));
    r.name = "scan+crc";
    run_modes(&r);

    if (json) {
        printf("{\n  \"tool\": \"bench_wpu_e2e_ab\",\n  \"row\": {\n"
               "    \"name\": \"%s\", \"sw_cycles\": %lu, \"reactive_cycles\": %lu,\n"
               "    \"predict_cycles\": %lu, \"predict_write_cycles\": %lu,\n"
               "    \"predict_bank_cycles\": %lu, \"predict_irq_cycles\": %lu,\n"
               "    \"crc32\": %lu,\n"
               "    \"speedup_reactive\": %.3f,\n"
               "    \"speedup_predict\": %.3f,\n"
               "    \"serve_hits\": %lu, \"serve_misses\": %lu,\n"
               "    \"stale_serves\": %lu, \"seq_classified\": %lu,\n"
               "    \"bank_switches\": %lu, \"irq_boundaries\": %lu\n  }\n}\n",
               r.name, (unsigned long)r.sw, (unsigned long)r.reactive,
               (unsigned long)r.predict, (unsigned long)r.predict_write,
               (unsigned long)r.predict_bank, (unsigned long)r.predict_irq,
               (unsigned long)r.crc,
               (double)r.sw / (double)r.reactive,
               (double)r.sw / (double)r.predict,
               (unsigned long)r.hits, (unsigned long)r.misses,
               (unsigned long)r.stale, (unsigned long)r.seq,
               (unsigned long)r.banks, (unsigned long)r.irqs);
    } else {
        printf("mode                          cycles   speedup\n");
        printf("a  software CRC32 (SW)       %7lu    1.000x\n",
               (unsigned long)r.sw);
        printf("b  reactive MMIO feed        %7lu    %.3fx\n",
               (unsigned long)r.reactive,
               (double)r.sw / (double)r.reactive);
        printf("c  predictive (observer)     %7lu    %.3fx\n",
               (unsigned long)r.predict,
               (double)r.sw / (double)r.predict);
        printf("c  + write hazard            %7lu\n",
               (unsigned long)r.predict_write);
        printf("c  + $C073 bank hazard       %7lu\n",
               (unsigned long)r.predict_bank);
        printf("c  + IRQ preemption          %7lu\n",
               (unsigned long)r.predict_irq);
        printf("crc32=%08lX hits=%lu misses=%lu stale=%lu seq=%lu "
               "banks=%lu irqs=%lu\n",
               (unsigned long)r.crc, (unsigned long)r.hits,
               (unsigned long)r.misses, (unsigned long)r.stale,
               (unsigned long)r.seq, (unsigned long)r.banks,
               (unsigned long)r.irqs);
    }

    if (cpu != NULL) {
        vrEmu6502Destroy(cpu);
        cpu = NULL;
    }
    printf("wpu_e2e_bench: %d checks, %d failures\n", check_count,
           check_fails);
    return (check_fails == 0) ? 0 : 1;
}
