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
static uint16_t g_len = DATALEN; /* swept at runtime */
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
    return (a >= DATA && a < DATA + g_len) || a == WPU_PRED_C073_ADDR ||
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
/* Strided record scan: one byte every `step` (the observer classifies
 * STRIDED and speculates single elements, so block demands mostly miss). */
static void emit_scan_strided(uint8_t step)
{
    uint16_t loop = here();
    int s;
    eb(0xB1);
    eb(0x30); /* LDA ($30),Y */
    eb(0xC9);
    eb(0x5A);
    {
        int sm = emit_branch(0xD0);
        eb(0xE6);
        eb(0x26);
        patch_branch(sm);
    }
    eb(0x18); /* CLC */
    lda_zp(0x30);
    eb(0x69);
    eb(step); /* ADC #step */
    sta_zp(0x30);
    lda_zp(0x31);
    eb(0x69);
    eb(0x00);
    sta_zp(0x31);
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
    (void)s;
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
    emit_init(DATA, (unsigned)g_len);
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
    emit_init(DATA, (unsigned)g_len);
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
    emit_init(DATA, (unsigned)g_len);
    emit_scan();
    emit_demand(DATA, (uint16_t)g_len);
    lda_zp(0x26);
    sta_abs(0x0200u);
    return emit_halt();
}

/* (c-strided) strided record scan then demand the whole-buffer CRC. */
static uint16_t build_predict_strided(void)
{
    ep = flat + 0x800;
    lda_imm(0x00);
    sta_zp(0x26);
    /* counter = len/8 records */
    lda_imm((uint8_t)((uint16_t)(g_len / 8u) & 0xFFu));
    sta_zp(0x24);
    lda_imm((uint8_t)((uint16_t)(g_len / 8u) >> 8));
    sta_zp(0x25);
    lda_imm((uint8_t)DATA);
    sta_zp(0x30);
    lda_imm((uint8_t)(DATA >> 8));
    sta_zp(0x31);
    eb(0xA0);
    eb(0x00);
    emit_scan_strided(8u);
    emit_demand(DATA, (uint16_t)g_len);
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
    emit_init(DATA, (unsigned)g_len);
    emit_scan();
    lda_imm(0x5A);
    sta_abs(DATA + 42u);
    emit_demand(DATA, (uint16_t)g_len);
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
    emit_init(DATA, (unsigned)g_len);
    emit_scan();
    lda_imm(1u);
    sta_abs(WPU_PRED_C073_ADDR);
    lda_imm(0x00);
    sta_zp(0x26);
    emit_init(DATA, (unsigned)g_len);
    emit_scan();
    emit_demand(DATA, (uint16_t)g_len);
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
    emit_init(DATA, (unsigned)g_len);
    emit_scan();
    emit_demand(DATA, (uint16_t)g_len);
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
    for (i = 0u; i < (unsigned)g_len; i++) {
        flat[DATA + i] = (uint8_t)(i * 31 + 7 + (i >> 4));
    }
    for (i = 0u; i < (unsigned)g_len; i++) {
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
    CHECK(wpu_e2e_bridge_init(&br, flat, 0x10000u, DATA, g_len) == 0,
          "bridge init");
    wpu_e2e_bridge_set_block(&br, BLK);
    a2f_capture_init(&cap, ring, sizeof(ring) / sizeof(ring[0]), NULL);
    tap_last_cycle = 0u;
}

static uint32_t run_until(uint16_t halt, uint32_t budget)
{
    uint32_t cycles = 0;
    unsigned obs_div = 0u;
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
        if ((obs_div++ & 7u) == 0u) {
            observer_idle();
        }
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
    unsigned size;
    uint32_t sw;
    uint32_t reactive;
    uint32_t predict;
    uint32_t strided;
    uint32_t hazard;
    uint32_t hits;
    uint32_t misses;
    uint32_t stale;
    uint32_t strided_hits;
    uint32_t seq;
    uint32_t matches;
    uint32_t strided_matches;
    uint32_t crc;
    int ok;
} row_t;

static int run_row(row_t *r, unsigned size)
{
    uint32_t ref;
    uint32_t want;
    uint16_t halt;
    uint32_t budget = 2000000u + 700u * (uint32_t)size;
    unsigned i;

    g_len = (uint16_t)size;
    r->size = size;
    r->ok = 1;

    fresh();
    ref = crc32_host(flat + DATA, size);
    r->matches = 0u;
    r->strided_matches = 0u;
    for (i = 0u; i < size; i++) {
        if (flat[DATA + i] == 0x5Au) {
            r->matches++;
        }
    }
    for (i = 0u; i * 8u < size; i++) {
        if (flat[DATA + i * 8u] == 0x5Au) {
            r->strided_matches++;
        }
    }

    /* (a) software */
    fresh();
    halt = build_sw_crc();
    r->sw = run_until(halt, budget);
    r->crc = result();
    if (r->crc != ref || flat[0x0200] != (uint8_t)r->matches) {
        printf("FAIL size %u: mode a mismatch\n", size);
        r->ok = 0;
    }
    r->stale += br.stats.serve_mismatches;

    /* (b) reactive */
    fresh();
    halt = build_reactive();
    r->reactive = run_until(halt, budget);
    if (result() != ref || flat[0x0200] != (uint8_t)r->matches) {
        printf("FAIL size %u: mode b mismatch\n", size);
        r->ok = 0;
    }
    r->stale += br.stats.serve_mismatches;

    /* (c) predictive sequential */
    fresh();
    halt = build_predict();
    r->predict = run_until(halt, budget);
    observer_idle();
    if (result() != ref || flat[0x0200] != (uint8_t)r->matches) {
        printf("FAIL size %u: mode c mismatch\n", size);
        r->ok = 0;
    }
    r->hits += br.stats.serves_hit;
    r->misses += br.stats.serves_miss;
    r->stale += br.stats.serve_mismatches;
    r->seq += br.snoop.stats.seq_classified;

    /* (c) predictive strided record scan (stride 8) */
    fresh();
    halt = build_predict_strided();
    r->strided = run_until(halt, budget);
    observer_idle();
    if (result() != ref ||
        flat[0x0200] != (uint8_t)r->strided_matches) {
        printf("FAIL size %u: strided mode mismatch\n", size);
        r->ok = 0;
    }
    r->hits += br.stats.serves_hit;
    r->misses += br.stats.serves_miss;
    r->stale += br.stats.serve_mismatches;
    r->strided_hits += br.snoop.stats.strided_classified;

    /* (c) mixed read/write hazard */
    fresh();
    halt = build_predict_write();
    r->hazard = run_until(halt, budget);
    observer_idle();
    want = crc32_host(flat + DATA, size);
    if (result() != want || flat[0x0200] != (uint8_t)r->matches) {
        printf("FAIL size %u: hazard mode mismatch\n", size);
        r->ok = 0;
    }
    if (br.stats.writes_watched == 0u || br.stats.serves_miss == 0u) {
        printf("FAIL size %u: hazard not exercised\n", size);
        r->ok = 0;
    }
    r->hits += br.stats.serves_hit;
    r->misses += br.stats.serves_miss;
    r->stale += br.stats.serve_mismatches;

    return r->ok;
}

/* Bank-switch + IRQ hazards once at 1 KiB (the A2-1665 scenarios). */
static int run_extra_hazards(row_t *r)
{
    uint16_t halt;
    uint32_t ref;
    int ok = 1;

    g_len = 1024u;
    fresh();
    ref = crc32_host(flat + DATA, 1024u);
    halt = build_predict_bank();
    (void)run_until(halt, 3000000u);
    observer_idle();
    if (result() != crc32_host(flat + 65536 + DATA, 1024u) ||
        br.stats.bank_switches < 2u) {
        printf("FAIL bank hazard\n");
        ok = 0;
    }
    r->stale += br.stats.serve_mismatches;

    fresh();
    irq_period = 8000u;
    irq_next = 8000u;
    halt = build_predict_irq();
    (void)run_until(halt, 3000000u);
    observer_idle();
    if (result() != ref || flat[0x10] == 0u ||
        br.stats.irq_boundaries == 0u) {
        printf("FAIL irq hazard\n");
        ok = 0;
    }
    r->stale += br.stats.serve_mismatches;

    CHECK(wpu_e2e_offload_enabled("1", NULL) == 0,
          "WOZIX_NO_OFFLOAD=1 selects software");
    CHECK(wpu_e2e_offload_enabled(NULL, "0") == 0,
          "WOZIX_OFFLOAD=0 selects software");
    return ok;
}

static void print_break_even(const row_t *rows, int n)
{
    double s_sw, f_sw, s_re, f_re, s_pr, f_pr;
    if (n < 2) {
        return;
    }
    s_sw = (double)(rows[n - 1].sw - rows[0].sw) /
           (double)(rows[n - 1].size - rows[0].size);
    f_sw = (double)rows[0].sw - s_sw * (double)rows[0].size;
    s_re = (double)(rows[n - 1].reactive - rows[0].reactive) /
           (double)(rows[n - 1].size - rows[0].size);
    f_re = (double)rows[0].reactive - s_re * (double)rows[0].size;
    s_pr = (double)(rows[n - 1].predict - rows[0].predict) /
           (double)(rows[n - 1].size - rows[0].size);
    f_pr = (double)rows[0].predict - s_pr * (double)rows[0].size;
    printf("slopes (cycles/byte + fixed): sw %.2f+%.0f, reactive %.2f+%.0f, "
           "predictive %.2f+%.0f\n",
           s_sw, f_sw, s_re, f_re, s_pr, f_pr);
    if (s_sw > s_pr) {
        printf("N* predictive vs software: %.1f B\n",
               (f_pr - f_sw) / (s_sw - s_pr));
    }
    if (s_re > s_pr) {
        printf("N* predictive vs reactive: %.1f B\n",
               (f_pr - f_re) / (s_re - s_pr));
    }
}

int main(int argc, char **argv)
{
    static const unsigned sizes[] = { 256u, 512u, 1024u, 4096u, 16384u };
    static row_t rows[8];
    int nrows = 0;
    int json = 0;
    int i;
    size_t k;

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--json") == 0) {
            json = 1;
        }
    }

    for (k = 0u; k < sizeof(sizes) / sizeof(sizes[0]); k++) {
        run_row(&rows[nrows], sizes[k]);
        nrows++;
    }
    run_extra_hazards(&rows[0]);

    if (json) {
        printf("{\n  \"tool\": \"bench_wpu_e2e_ab\",\n  \"rows\": [\n");
        for (i = 0; i < nrows; i++) {
            printf("    {\"size\": %u, \"sw_cycles\": %lu, "
                   "\"reactive_cycles\": %lu, \"predict_cycles\": %lu, "
                   "\"strided_cycles\": %lu, \"hazard_cycles\": %lu, "
                   "\"hits\": %lu, \"misses\": %lu, \"stale\": %lu, "
                   "\"strided_classified\": %lu, \"seq_classified\": %lu, "
                   "\"crc32\": %lu}%s\n",
                   rows[i].size, (unsigned long)rows[i].sw,
                   (unsigned long)rows[i].reactive,
                   (unsigned long)rows[i].predict,
                   (unsigned long)rows[i].strided,
                   (unsigned long)rows[i].hazard,
                   (unsigned long)rows[i].hits,
                   (unsigned long)rows[i].misses,
                   (unsigned long)rows[i].stale,
                   (unsigned long)rows[i].strided_hits,
                   (unsigned long)rows[i].seq,
                   (unsigned long)rows[i].crc,
                   (i + 1 < nrows) ? "," : "");
        }
        printf("  ],\n  \"stale_total\": %lu,\n  \"checks\": %d,\n"
               "  \"failures\": %d\n}\n",
               (unsigned long)(rows[0].stale + rows[1].stale +
                               rows[2].stale + rows[3].stale + rows[4].stale),
               check_count, check_fails);
    } else {
        printf("size      sw_cyc   react_cyc  pred_cyc  strid_cyc  haz_cyc  "
               "hits  miss  strided  speedup_pred\n");
        for (i = 0; i < nrows; i++) {
            printf("%6u %9lu %10lu %9lu %10lu %8lu %5lu %5lu %8lu %9.3fx\n",
                   rows[i].size, (unsigned long)rows[i].sw,
                   (unsigned long)rows[i].reactive,
                   (unsigned long)rows[i].predict,
                   (unsigned long)rows[i].strided,
                   (unsigned long)rows[i].hazard,
                   (unsigned long)rows[i].hits,
                   (unsigned long)rows[i].misses,
                   (unsigned long)rows[i].strided_hits,
                   (double)rows[i].sw / (double)rows[i].predict);
        }
        printf("stale_total=%lu\n",
               (unsigned long)(rows[0].stale + rows[1].stale +
                               rows[2].stale + rows[3].stale + rows[4].stale));
        print_break_even(rows, nrows);
    }

    if (cpu != NULL) {
        vrEmu6502Destroy(cpu);
        cpu = NULL;
    }
    printf("wpu_e2e_bench: %d checks, %d failures\n", check_count,
           check_fails);
    return (check_fails == 0 && rows[0].stale == 0) ? 0 : 1;
}
