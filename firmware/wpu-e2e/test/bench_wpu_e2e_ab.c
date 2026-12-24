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
#define _POSIX_C_SOURCE 200809L
#define VR_EMU_6502_STATIC
#include "vendor/vrEmu6502/src/vrEmu6502.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "a2fpga_capture.h"
#include "wpu_e2e_bridge.h"

#define DATA 0x4000
#define DATALEN 1024
static uint16_t g_len = DATALEN; /* swept at runtime */
#define BLK 512
#define MW_WIN 4096u /* multi-window prefetch window (A2-1685) */
static uint16_t g_blk = 512u;   /* snoop block/window length at runtime */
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
    if (off == WPU_MMIO_REG_CTRL && (val & WPU_CTRL_START) &&
        ((val & 0x0Fu) == 0x0Au || (val & 0x0Fu) == 0x0Bu)) {
        uint16_t addr = (uint16_t)(mmio_s.regs[WPU_MMIO_REG_A0] |
                                   ((uint16_t)mmio_s.regs[WPU_MMIO_REG_A0 + 1] << 8));
        uint16_t len = (uint16_t)(mmio_s.regs[WPU_MMIO_REG_B0] |
                                  ((uint16_t)mmio_s.regs[WPU_MMIO_REG_B0 + 1] << 8));
        uint32_t crc = 0u; /* fresh digest: 0 = zlib combine convention */
        uint32_t off2 = 0u;
        uint8_t any_hit = 0u;
        uint16_t chunk = br.snoop.block_len;
        if ((val & 0x0Fu) == 0x0Bu) {
            /* seeded/running demand: the guest wrote the running digest
             * to R0..R3 before the strobe (A2-1685). */
            crc = (uint32_t)mmio_s.regs[WPU_MMIO_REG_R0] |
                  ((uint32_t)mmio_s.regs[WPU_MMIO_REG_R0 + 1] << 8) |
                  ((uint32_t)mmio_s.regs[WPU_MMIO_REG_R0 + 2] << 16) |
                  ((uint32_t)mmio_s.regs[WPU_MMIO_REG_R0 + 3] << 24);
        }
        if (chunk == 0u) {
            chunk = BLK;
        }
        while (off2 < len) {
            uint32_t n = len - off2;
            wpu_pred_digest_t d;
            uint8_t served = 0u;
            if (n > chunk) {
                n = chunk;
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
        mmio_s.regs[WPU_MMIO_REG_R0] = (uint8_t)(crc & 0xFFu);
        mmio_s.regs[WPU_MMIO_REG_R0 + 1] = (uint8_t)((crc >> 8) & 0xFFu);
        mmio_s.regs[WPU_MMIO_REG_R0 + 2] = (uint8_t)((crc >> 16) & 0xFFu);
        mmio_s.regs[WPU_MMIO_REG_R0 + 3] = (uint8_t)((crc >> 24) & 0xFFu);
        mmio_s.regs[WPU_MMIO_REG_STATUS] = WPU_STATUS_READY;
        mmio_s.regs[WPU_MMIO_REG_CTRL] =
            (uint8_t)((val & 0x0Fu) | (any_hit ? 0x40u : 0u));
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
    sta_abs(MMIO_BASE + WPU_MMIO_REG_CTRL);
    lda_imm((uint8_t)addr);
    sta_abs(MMIO_BASE + WPU_MMIO_REG_A0);
    lda_imm((uint8_t)(addr >> 8));
    sta_abs(MMIO_BASE + WPU_MMIO_REG_A0 + 1);
    lda_imm((uint8_t)len);
    sta_abs(MMIO_BASE + WPU_MMIO_REG_B0);
    lda_imm((uint8_t)(len >> 8));
    sta_abs(MMIO_BASE + WPU_MMIO_REG_B0 + 1);
    lda_imm(0x8A);
    sta_abs(MMIO_BASE + WPU_MMIO_REG_CTRL); /* START | 10 */
    {
        uint16_t poll = here();
        int s;
        eb(0xAD);
        ew(MMIO_BASE + WPU_MMIO_REG_STATUS);
        eb(0x29);
        eb(0x80); /* AND #$80 */
        s = emit_branch(0xF0); /* BEQ poll */
        flat[s] = (uint8_t)(poll - (s + 1));
    }
    {
        unsigned k;
        for (k = 0u; k < 4u; k++) {
            eb(0xAD);
            ew((uint16_t)(MMIO_BASE + WPU_MMIO_REG_R0 + k));
            sta_abs((uint16_t)(0x0300u + k));
        }
    }
}

/* Seeded demand op (11): like emit_demand but the running digest in
 * ZP $20..$23 is written to R0..R3 first, and the result is copied back
 * to both $0300..$0303 and the running digest (multi-window chaining). */
static void emit_demand_seeded(uint16_t addr, uint16_t len)
{
    unsigned k;
    lda_imm(0x0B);
    sta_abs(MMIO_BASE + WPU_MMIO_REG_CTRL);
    lda_imm((uint8_t)addr);
    sta_abs(MMIO_BASE + WPU_MMIO_REG_A0);
    lda_imm((uint8_t)(addr >> 8));
    sta_abs(MMIO_BASE + WPU_MMIO_REG_A0 + 1);
    lda_imm((uint8_t)len);
    sta_abs(MMIO_BASE + WPU_MMIO_REG_B0);
    lda_imm((uint8_t)(len >> 8));
    sta_abs(MMIO_BASE + WPU_MMIO_REG_B0 + 1);
    for (k = 0u; k < 4u; k++) {
        lda_zp((uint8_t)(0x20u + k));
        sta_abs((uint16_t)(MMIO_BASE + WPU_MMIO_REG_R0 + k));
    }
    lda_imm(0x8B);
    sta_abs(MMIO_BASE + WPU_MMIO_REG_CTRL); /* START | 11 */
    {
        uint16_t poll = here();
        int s;
        eb(0xAD);
        ew(MMIO_BASE + WPU_MMIO_REG_STATUS);
        eb(0x29);
        eb(0x80); /* AND #$80 */
        s = emit_branch(0xF0); /* BEQ poll */
        flat[s] = (uint8_t)(poll - (s + 1));
    }
    for (k = 0u; k < 4u; k++) {
        eb(0xAD);
        ew((uint16_t)(MMIO_BASE + WPU_MMIO_REG_R0 + k));
        sta_abs((uint16_t)(0x0300u + k));
        eb(0xAD);
        ew((uint16_t)(MMIO_BASE + WPU_MMIO_REG_R0 + k));
        sta_zp((uint8_t)(0x20u + k));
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
    sta_abs(MMIO_BASE + WPU_MMIO_REG_CTRL); /* CRC32-INIT */
    emit_init(DATA, (unsigned)g_len);
    loop = here();
    eb(0xB1);
    eb(0x30);
    sta_abs(MMIO_BASE + WPU_MMIO_REG_FEED); /* FEED */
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
    sta_abs(MMIO_BASE + WPU_MMIO_REG_CTRL); /* CRC-FINAL */
    for (k = 0u; k < 4u; k++) {
        eb(0xAD);
        ew((uint16_t)(MMIO_BASE + WPU_MMIO_REG_R0 + k));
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

/* (c-mw) multi-window predictive prefetch: for each 4 KiB window the
 * guest scans it (drives the observer, which speculates the NEXT
 * window) and then demands that window's running digest with op 11,
 * chaining ZP $20..$23. Unrolled per window at build time. */
static uint16_t build_predict_mw(void)
{
    unsigned w;
    unsigned nwin = (unsigned)g_len / MW_WIN;
    unsigned k;

    if (nwin == 0u) {
        nwin = 1u;
    }
    ep = flat + 0x800;
    lda_imm(0x00);
    sta_zp(0x26);
    for (k = 0u; k < 4u; k++) { /* running digest = 0 (fresh) */
        lda_imm(0x00);
        sta_zp((uint8_t)(0x20u + k));
    }
    for (w = 0u; w < nwin; w++) {
        uint16_t wa = (uint16_t)(DATA + w * MW_WIN);
        emit_init(wa, MW_WIN);
        emit_scan();
        emit_demand_seeded(wa, MW_WIN);
    }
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
    wpu_e2e_bridge_set_block(&br, g_blk);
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
    g_blk = BLK;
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
    g_blk = BLK;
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

/* --- multi-window (A2-1685) --- */

typedef struct {
    unsigned size;
    uint32_t sw;
    uint32_t mw;
    uint32_t crc;
    uint32_t oracle_crc;
    uint32_t hits;
    uint32_t misses;
    uint32_t stale;
    uint32_t matches;
    int ok;
} mw_row_t;

static int run_mw_row(mw_row_t *r, unsigned size)
{
    uint32_t ref;
    wpu_pred_digest_t d;
    uint16_t halt;
    uint32_t budget = 2000000u + 900u * (uint32_t)size;
    unsigned i;

    r->size = size;
    r->hits = r->misses = r->stale = 0u;
    r->ok = 1;

    g_len = (uint16_t)size;
    g_blk = BLK;
    fresh();
    ref = crc32_host(flat + DATA, size);
    wpu_pred_digest_sw(flat + DATA, size, &d);
    r->oracle_crc = d.crc32_local;
    r->matches = 0u;
    for (i = 0u; i < size; i++) {
        if (flat[DATA + i] == 0x5Au) {
            r->matches++;
        }
    }

    /* (a) software whole-buffer CRC32 (the 65C02 math baseline) */
    fresh();
    halt = build_sw_crc();
    r->sw = run_until(halt, budget);
    if (result() != ref || flat[0x0200] != (uint8_t)r->matches) {
        printf("FAIL mw size %u: software baseline mismatch\n", size);
        r->ok = 0;
    }

    /* (b) multi-window predictive prefetch: 4 KiB windows, seeded
     * running digest chained by the guest, exact oracle compare */
    g_blk = MW_WIN;
    fresh();
    halt = build_predict_mw();
    r->mw = run_until(halt, budget);
    observer_idle();
    r->crc = result();
    if (r->crc != ref || r->crc != d.crc32_local ||
        flat[0x0200] != (uint8_t)r->matches) {
        printf("FAIL mw size %u: multi-window mismatch\n", size);
        r->ok = 0;
    }
    r->hits = br.stats.serves_hit;
    r->misses = br.stats.serves_miss;
    r->stale = br.stats.serve_mismatches;
    if (r->stale != 0u) {
        printf("FAIL mw size %u: stale serve\n", size);
        r->ok = 0;
    }
    return r->ok;
}

/* a2emu65 cross-check: the same software CRC image on both engines.
 * The image is flat $0800..$4000+size (program + data); a2emu65's
 * break-before-halt accounting is the same as run_until's here (verified
 * empirically: both count 406,223 for the 1 KiB software CRC). */
static int run_a2emu65_sw(const char *tool, unsigned size, uint64_t *a2_cyc,
                          uint64_t *vr_cyc, uint32_t *crc_out)
{
    uint8_t image[0x10000];
    char bin_path[] = "/tmp/a2e2e-XXXXXX";
    char prof_path[80];
    char cmd[512];
    uint16_t halt;
    uint32_t budget = 2000000u + 900u * (uint32_t)size;
    unsigned total;
    size_t img_len;
    int fd;
    FILE *f;
    char buf[4096];
    size_t got;
    const char *p;

    g_len = (uint16_t)size;
    g_blk = BLK;
    fresh();
    halt = build_sw_crc();
    total = (unsigned)(0x4000u + size - 0x800u);
    img_len = (size_t)(halt + 3u - 0x800u);
    if (total > sizeof(image) || img_len > total) {
        return -1;
    }
    memcpy(image, flat + 0x800, total);

    /* in-process count on a pristine image: run_until over the same flat */
    *vr_cyc = (uint64_t)run_until(halt, budget);
    *crc_out = result();

    fd = mkstemp(bin_path);
    if (fd < 0) {
        return -1;
    }
    if (write(fd, image, total) != (long)total) {
        close(fd);
        remove(bin_path);
        return -1;
    }
    close(fd);
    snprintf(prof_path, sizeof(prof_path), "%s.json", bin_path);
    snprintf(cmd, sizeof(cmd),
             "%s --load main:0x0800:%s --pc 0x0800 --halt-pc 0x%04X "
             "--max-cycles %u --profile %s >/dev/null 2>&1",
             tool, bin_path, halt, budget, prof_path);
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
    *a2_cyc = strtoull(p + 9, NULL, 10);
    return 0;
}

static int a2emu65_state; /* 0 not requested, 1 ok, -1 unusable */
static uint64_t a2emu65_cycles;
static uint64_t a2emu65_vr_cycles;
static uint32_t a2emu65_crc;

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
    static const unsigned mw_sizes[] = { 4096u, 8192u, 16384u, 32768u };
    static row_t rows[8];
    static mw_row_t mw_rows[8];
    int nrows = 0;
    int nmw = 0;
    int json = 0;
    const char *a2emu65 = NULL;
    int i;
    size_t k;

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--json") == 0) {
            json = 1;
        } else if (strcmp(argv[i], "--a2emu65") == 0 && i + 1 < argc) {
            a2emu65 = argv[++i];
        }
    }

    for (k = 0u; k < sizeof(sizes) / sizeof(sizes[0]); k++) {
        run_row(&rows[nrows], sizes[k]);
        nrows++;
    }
    run_extra_hazards(&rows[0]);
    for (k = 0u; k < sizeof(mw_sizes) / sizeof(mw_sizes[0]); k++) {
        run_mw_row(&mw_rows[nmw], mw_sizes[k]);
        nmw++;
    }
    if (a2emu65 != NULL) {
        /* the cross-check seeds its own bridge, so restore the suite
         * counters: only a real mismatch is counted as a failure */
        int saved_count = check_count;
        int saved_fails = check_fails;
        a2emu65_state = (run_a2emu65_sw(a2emu65, 1024u, &a2emu65_cycles,
                                        &a2emu65_vr_cycles,
                                        &a2emu65_crc) == 0)
                            ? 1
                            : -1;
        check_count = saved_count;
        check_fails = saved_fails;
        if (a2emu65_state == 1 && a2emu65_cycles != a2emu65_vr_cycles) {
            check_fails++;
        }
    }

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
        printf("  ],\n  \"mw_rows\": [\n");
        for (i = 0; i < nmw; i++) {
            printf("    {\"size\": %u, \"sw_cycles\": %lu, "
                   "\"mw_cycles\": %lu, \"speedup\": %.4f, "
                   "\"hits\": %lu, \"misses\": %lu, \"stale\": %lu, "
                   "\"crc32\": %lu, \"oracle_crc32\": %lu}%s\n",
                   mw_rows[i].size, (unsigned long)mw_rows[i].sw,
                   (unsigned long)mw_rows[i].mw,
                   (double)mw_rows[i].sw / (double)mw_rows[i].mw,
                   (unsigned long)mw_rows[i].hits,
                   (unsigned long)mw_rows[i].misses,
                   (unsigned long)mw_rows[i].stale,
                   (unsigned long)mw_rows[i].crc,
                   (unsigned long)mw_rows[i].oracle_crc,
                   (i + 1 < nmw) ? "," : "");
        }
        printf("  ],\n");
        if (a2emu65_state == 1) {
            printf("  \"a2emu65\": {\"vr_cycles\": %llu, "
                   "\"a2_cycles\": %llu, \"exact\": %s},\n",
                   (unsigned long long)a2emu65_vr_cycles,
                   (unsigned long long)a2emu65_cycles,
                   (a2emu65_cycles == a2emu65_vr_cycles) ? "true" : "false");
        }
        printf("  \"stale_total\": %lu,\n  \"checks\": %d,\n"
               "  \"failures\": %d\n}\n",
               (unsigned long)(rows[0].stale + rows[1].stale +
                               rows[2].stale + rows[3].stale + rows[4].stale +
                               mw_rows[0].stale + mw_rows[1].stale +
                               mw_rows[2].stale + mw_rows[3].stale),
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
                               rows[2].stale + rows[3].stale + rows[4].stale +
                               mw_rows[0].stale + mw_rows[1].stale +
                               mw_rows[2].stale + mw_rows[3].stale));
        printf("\nmw table (4 KiB predictive windows, seeded chain, "
               "exact wpu_pred_digest_sw oracle)\n");
        printf("size      sw_cyc    mw_cyc  speedup  hits  miss  stale  "
               "crc_oracle\n");
        for (i = 0; i < nmw; i++) {
            printf("%6u %9lu %9lu %8.3fx %5lu %5lu %6lu  %s\n",
                   mw_rows[i].size, (unsigned long)mw_rows[i].sw,
                   (unsigned long)mw_rows[i].mw,
                   (double)mw_rows[i].sw / (double)mw_rows[i].mw,
                   (unsigned long)mw_rows[i].hits,
                   (unsigned long)mw_rows[i].misses,
                   (unsigned long)mw_rows[i].stale,
                   (mw_rows[i].crc == mw_rows[i].oracle_crc) ? "match"
                                                            : "MISMATCH");
        }
        if (a2emu65_state == 1) {
            printf("a2emu65 cross-check: software crc32 1024 B, "
                   "vrEmu6502 %llu vs a2emu65 %llu -> %s\n",
                   (unsigned long long)a2emu65_vr_cycles,
                   (unsigned long long)a2emu65_cycles,
                   (a2emu65_cycles == a2emu65_vr_cycles) ? "exact"
                                                         : "MISMATCH");
        } else if (a2emu65_state == -1) {
            printf("a2emu65 cross-check: skipped (tool unusable)\n");
        }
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
