/*
 * chained_workload_guest.c -- A2-3703 bare-metal 65C02 guest driver for
 * the real SDK chained passive workload (LLVM-MOS, flat $1000, vrEmu6502).
 *
 * Mode cell $03F0 selects:
 *   0  16 KiB   = 32 x 512 B same-buffer chain (hardware snapshot check)
 *   1  64 KiB   = 128 x 512 B same-buffer chain
 *   2  16,447 B = 32 x 512 B + 63 B odd tail
 *   3  bank switch mid-block 5 (then ARM_CONTINUE + snapshot fail closed)
 *   4  bank switch between block 5 commit and ARM_CONTINUE for block 6
 *   5  hole / out-of-order write inside block 5
 *   6  duplicate write inside block 5
 *   7  post-commit overwrite after block 5
 *   8  fill-only null 16 KiB (no SDK / no snoop)
 *   9  fill-only null 64 KiB
 *   10 fill-only null 16,447 B
 *
 * Results are stored at fixed cells $0300..$0329; the host runner compares
 * them with an independent oracle and reads the cycle counters.
 */
#include "a2fpga_proactive.h"
#include "a2fpga_proactive_sdk.h"

#define WIN_BASE 0x4000u
#define WIN_LEN  512u

#define MODE_CELL 0x03F0u

#define CELL_CRC        0x0300u /* 4 */
#define CELL_VIA        0x0304u
#define CELL_PRESENT    0x0305u
#define CELL_SNAP_RC    0x0306u
#define CELL_CONT_RC    0x0307u
#define CELL_STATUS     0x0308u
#define CELL_ERRCODE    0x0309u
#define CELL_BANK_RC    0x030Au
#define CELL_DIRTY_OR   0x030Bu
#define CELL_MODE       0x030Cu
#define CELL_TOTAL      0x030Du /* 4 */
#define CELL_SUM        0x0311u /* 4 */
#define CELL_XOR        0x0315u
#define CELL_NL         0x0316u /* 4 */
#define CELL_ZERO       0x031Au /* 4 */
#define CELL_HI         0x031Eu /* 4 */
#define CELL_EPOCH      0x0322u
#define CELL_WRITTEN    0x0323u
#define CELL_WINDOWS    0x0324u
#define CELL_FAULT_ST   0x0326u
#define CELL_FAULT_ERR  0x0327u
#define CELL_FAULT_LATCH 0x0328u
#define CELL_DIRTY0     0x0329u
#define CELL_CONT_RC2   0x032Au
#define CELL_BANK_RC2   0x032Bu

static uint8_t sdk_read(void *ctx, uint16_t addr)
{
    (void)ctx;
    return *(volatile uint8_t *)addr;
}

static void sdk_write(void *ctx, uint16_t addr, uint8_t v)
{
    (void)ctx;
    *(volatile uint8_t *)addr = v;
}

static void store8(uint16_t addr, uint8_t v)
{
    *(volatile uint8_t *)addr = v;
}

static void store32(uint16_t addr, uint32_t v)
{
    store8(addr, (uint8_t)(v & 0xFFu));
    store8((uint16_t)(addr + 1u), (uint8_t)((v >> 8) & 0xFFu));
    store8((uint16_t)(addr + 2u), (uint8_t)((v >> 16) & 0xFFu));
    store8((uint16_t)(addr + 3u), (uint8_t)((v >> 24) & 0xFFu));
}

static uint8_t raw_reg(uint8_t idx)
{
    sdk_write((void *)0, (uint16_t)(0xC0CCu), idx);
    return sdk_read((void *)0, (uint16_t)(0xC0CDu));
}

static uint32_t raw_reg32(uint8_t idx)
{
    uint32_t v = 0u;
    uint8_t k;
    for (k = 0u; k < 4u; k++) {
        v |= (uint32_t)raw_reg((uint8_t)(idx + k)) << (8u * k);
    }
    return v;
}

static void publish_block(uint16_t base, uint32_t block, uint16_t len)
{
    uint8_t v = (uint8_t)(3u + (uint8_t)(block * 11u));
    uint16_t o;
    for (o = 0u; o < len; o++) {
        *(volatile uint8_t *)(base + o) = v;
        v = (uint8_t)(v + 37u);
    }
}

static uint8_t dirty_or(const uint8_t dirty[A2F_PRO_SDK_DIRTY_REGS])
{
    uint8_t k;
    uint8_t v = 0u;
    for (k = 0u; k < A2F_PRO_SDK_DIRTY_REGS; k++) {
        v |= dirty[k];
    }
    return v;
}

static void record_snapshot(const uint32_t crc, uint8_t via,
                            const uint8_t dirty[A2F_PRO_SDK_DIRTY_REGS],
                            int rc)
{
    store32(CELL_CRC, crc);
    store8(CELL_VIA, via);
    store8(CELL_SNAP_RC, (uint8_t)(int8_t)rc);
    store8(CELL_DIRTY0, dirty[0]);
    store8(CELL_DIRTY_OR, dirty_or(dirty));
}

/* Clean chain for modes 0, 1, 2. */
static void run_clean(a2f_sdk_io_t *io_ptr, uint32_t full, uint16_t tail,
                      uint16_t mode)
{
    a2f_pro_sdk_t s;
    uint32_t crc = 0u;
    uint8_t dirty[A2F_PRO_SDK_DIRTY_REGS];
    uint8_t via = 0u;
    uint16_t last_len = WIN_LEN;
    uint32_t total = 0u;
    uint32_t w;
    uint32_t windows = full + (tail != 0u ? 1u : 0u);
    int rc;
    int cont_rc = A2F_PRO_SDK_OK;
    uint16_t done = 0u;
    uint32_t i;

    for (i = 0u; i < A2F_PRO_SDK_DIRTY_REGS; i++) {
        dirty[i] = 0u;
    }
    (void)a2f_pro_sdk_probe(&s, io_ptr);
    store8(CELL_PRESENT, s.present ? 1u : 0u);
    rc = a2fpga_proactive_arm(&s, WIN_BASE, WIN_LEN);
    if (rc == A2F_PRO_SDK_OK) {
        for (w = 0u; w < windows; w++) {
            uint16_t len = (w < full) ? WIN_LEN : tail;
            if (w != 0u) {
                cont_rc = a2fpga_proactive_arm_continue(
                    &s, WIN_BASE, len);
                if (cont_rc != A2F_PRO_SDK_OK) {
                    break;
                }
            }
            publish_block(WIN_BASE, w, len);
            last_len = len;
            done++;
        }
        if (done == (uint16_t)windows) {
            rc = a2fpga_proactive_snapshot(
                &s, (const uint8_t *)WIN_BASE, last_len, &crc, dirty, &via);
        } else {
            rc = cont_rc;
        }
    }
    record_snapshot(crc, via, dirty, rc);
    store8(CELL_CONT_RC, (uint8_t)(int8_t)cont_rc);
    store8(CELL_WINDOWS, (uint8_t)done);
    store8(CELL_MODE, (uint8_t)mode);
    store8(CELL_STATUS, raw_reg(A2F_PRO_REG_STATUS));
    store8(CELL_ERRCODE, raw_reg(A2F_PRO_REG_ERRCODE));
    (void)a2f_pro_sdk_total(&s, &total);
    store32(CELL_TOTAL, total);
    store32(CELL_SUM, raw_reg32(A2F_PRO_REG_SUM0));
    store8(CELL_XOR, raw_reg(A2F_PRO_REG_XOR));
    store32(CELL_NL, raw_reg32(A2F_PRO_REG_NL0));
    store32(CELL_ZERO, raw_reg32(A2F_PRO_REG_ZERO0));
    store32(CELL_HI, raw_reg32(A2F_PRO_REG_HI0));
    store8(CELL_EPOCH, raw_reg(A2F_PRO_REG_EPOCH));
    {
        uint16_t wr = (uint16_t)raw_reg(A2F_PRO_REG_WRITTEN0) |
                      ((uint16_t)raw_reg(A2F_PRO_REG_WRITTEN1) << 8);
        store8(CELL_WRITTEN, (uint8_t)(wr & 0xFFu));
    }
}

/* Micro-control pair (modes 12, 13): identical probe + 1-byte ARM and
 * 64 store iterations; mode 12 issues 63 ARM_CONTINUE calls (one per
 * new 1-byte window at the same address), mode 13 stores the remaining
 * 63 bytes just outside the armed 1-byte window.  The cycle delta is
 * the measured per-call ARM_CONTINUE control cost. */
static void run_micro(a2f_sdk_io_t *io_ptr, uint16_t mode)
{
    a2f_pro_sdk_t s;
    uint16_t w;
    uint16_t done = 1u;
    uint8_t v = 0x03u;
    int cont_rc = A2F_PRO_SDK_OK;

    (void)a2f_pro_sdk_probe(&s, io_ptr);
    store8(CELL_PRESENT, s.present ? 1u : 0u);
    (void)a2fpga_proactive_arm(&s, WIN_BASE, 1u);
    store8(WIN_BASE, v);
    v = (uint8_t)(v + 37u);
    for (w = 1u; w < 64u; w++) {
        if (mode == 12u) {
            cont_rc = a2fpga_proactive_arm_continue(&s, WIN_BASE, 1u);
            if (cont_rc != A2F_PRO_SDK_OK) {
                break;
            }
            store8(WIN_BASE, v);
        } else {
            store8((uint16_t)(WIN_BASE + w), v);
        }
        v = (uint8_t)(v + 37u);
        done++;
    }
    store8(CELL_MODE, (uint8_t)mode);
    store8(CELL_WINDOWS, (uint8_t)done);
    store8(CELL_CONT_RC, (uint8_t)(int8_t)cont_rc);
    store8(CELL_ERRCODE, raw_reg(A2F_PRO_REG_ERRCODE));
}

/* Fill-only baseline (modes 8, 9, 10): same C store loop, no SDK. */
static void run_fill_only(uint32_t full, uint16_t tail, uint16_t mode)
{
    uint32_t windows = full + (tail != 0u ? 1u : 0u);
    uint32_t w;
    for (w = 0u; w < windows; w++) {
        uint16_t len = (w < full) ? WIN_LEN : tail;
        publish_block(WIN_BASE, w, len);
    }
    store8(CELL_MODE, (uint8_t)mode);
    store8(CELL_WINDOWS, (uint8_t)windows);
}

/* Clean prefix: arm + 5 complete 512 B blocks (blocks 0..4). */
static void clean_prefix(a2f_pro_sdk_t *s, a2f_sdk_io_t *io_ptr)
{
    uint32_t b;
    (void)a2f_pro_sdk_probe(s, io_ptr);
    store8(CELL_PRESENT, s->present ? 1u : 0u);
    (void)a2fpga_proactive_arm(s, WIN_BASE, WIN_LEN);
    for (b = 0u; b < 5u; b++) {
        if (b != 0u) {
            (void)a2fpga_proactive_arm_continue(s, WIN_BASE, WIN_LEN);
        }
        publish_block(WIN_BASE, b, WIN_LEN);
    }
}

static void capture_fault(void)
{
    store8(CELL_FAULT_ST, raw_reg(A2F_PRO_REG_STATUS));
    store8(CELL_FAULT_ERR, raw_reg(A2F_PRO_REG_ERRCODE));
    store8(CELL_FAULT_LATCH, raw_reg(A2F_PRO_REG_LATCH));
}

static void finish_negative(a2f_pro_sdk_t *s, int cont_rc)
{
    uint32_t crc = 0u;
    uint8_t dirty[A2F_PRO_SDK_DIRTY_REGS];
    uint8_t via = 0u;
    uint16_t i;
    int rc;

    for (i = 0u; i < A2F_PRO_SDK_DIRTY_REGS; i++) {
        dirty[i] = 1u; /* poison so fail-closed zeroing is observable */
    }
    /* Any refusal after chain started must return INVALID and zero/zero. */
    rc = a2fpga_proactive_snapshot(
        s, (const uint8_t *)WIN_BASE, s->len, &crc, dirty, &via);
    record_snapshot(crc, via, dirty, rc);
    store8(CELL_CONT_RC, (uint8_t)(int8_t)cont_rc);
    store8(CELL_STATUS, raw_reg(A2F_PRO_REG_STATUS));
    store8(CELL_ERRCODE, raw_reg(A2F_PRO_REG_ERRCODE));
    store8(CELL_EPOCH, raw_reg(A2F_PRO_REG_EPOCH));
}

static void fill_partial_tail(uint16_t from, uint16_t to, uint32_t block)
{
    uint16_t o;
    for (o = from; o < to; o++) {
        *(volatile uint8_t *)(WIN_BASE + o) =
            (uint8_t)((3u + (uint8_t)(block * 11u)) + (uint8_t)(o * 37u));
    }
}

int run(void)
{
    a2f_sdk_io_t io;
    uint16_t mode;
    uint16_t k;

    io.ctx = (void *)0;
    io.read = sdk_read;
    io.write = sdk_write;
    io.getenv = 0;

    for (k = 0u; k < 0x2Cu; k++) {
        store8((uint16_t)(0x0300u + k), 0u);
    }
    mode = (uint16_t)*(volatile uint8_t *)MODE_CELL;
    store8(CELL_MODE, (uint8_t)mode);

    switch (mode) {
    case 0u:
        run_clean(&io, 32u, 0u, mode);
        break;
    case 1u:
        run_clean(&io, 128u, 0u, mode);
        break;
    case 2u:
        run_clean(&io, 32u, 63u, mode);
        break;
    case 3u: {
        a2f_pro_sdk_t s;
        int bank_rc;
        int cont1;
        int bank_rc2;
        int cont2;
        clean_prefix(&s, &io);
        (void)a2fpga_proactive_arm_continue(&s, WIN_BASE, WIN_LEN);
        fill_partial_tail(0u, 100u, 5u);
        bank_rc = a2fpga_proactive_bank(&s, 1u);
        capture_fault();
        fill_partial_tail(100u, WIN_LEN, 5u);
        /* Still in Bank 1: refused with ERR_BANK. */
        cont1 = a2fpga_proactive_arm_continue(&s, WIN_BASE, WIN_LEN);
        /* Restore the pinned main bank: sticky fault still refuses
         * (ERR_CONT). */
        bank_rc2 = a2fpga_proactive_bank(&s, A2F_PRO_BANK_MAIN);
        cont2 = a2fpga_proactive_arm_continue(&s, WIN_BASE, WIN_LEN);
        store8(CELL_BANK_RC, (uint8_t)(int8_t)bank_rc);
        store8(CELL_BANK_RC2, (uint8_t)(int8_t)bank_rc2);
        store8(CELL_CONT_RC2, (uint8_t)(int8_t)cont1);
        finish_negative(&s, cont2);
        break;
    }
    case 4u: {
        a2f_pro_sdk_t s;
        int bank_rc;
        int cont1;
        int bank_rc2;
        int cont2;
        clean_prefix(&s, &io);
        bank_rc = a2fpga_proactive_bank(&s, 1u);
        capture_fault();
        cont1 = a2fpga_proactive_arm_continue(&s, WIN_BASE, WIN_LEN);
        bank_rc2 = a2fpga_proactive_bank(&s, A2F_PRO_BANK_MAIN);
        cont2 = a2fpga_proactive_arm_continue(&s, WIN_BASE, WIN_LEN);
        store8(CELL_BANK_RC, (uint8_t)(int8_t)bank_rc);
        store8(CELL_BANK_RC2, (uint8_t)(int8_t)bank_rc2);
        store8(CELL_CONT_RC2, (uint8_t)(int8_t)cont1);
        finish_negative(&s, cont2);
        break;
    }
    case 5u: {
        a2f_pro_sdk_t s;
        int cont_rc;
        clean_prefix(&s, &io);
        (void)a2fpga_proactive_arm_continue(&s, WIN_BASE, WIN_LEN);
        fill_partial_tail(0u, 3u, 5u);
        /* skip offset 3 -> write offset 4: hole/out-of-order */
        fill_partial_tail(4u, 5u, 5u);
        capture_fault();
        cont_rc = a2fpga_proactive_arm_continue(&s, WIN_BASE, WIN_LEN);
        finish_negative(&s, cont_rc);
        break;
    }
    case 6u: {
        a2f_pro_sdk_t s;
        int cont_rc;
        clean_prefix(&s, &io);
        (void)a2fpga_proactive_arm_continue(&s, WIN_BASE, WIN_LEN);
        fill_partial_tail(0u, 1u, 5u);
        store8(WIN_BASE, 0x99u); /* duplicate offset 0 */
        capture_fault();
        cont_rc = a2fpga_proactive_arm_continue(&s, WIN_BASE, WIN_LEN);
        finish_negative(&s, cont_rc);
        break;
    }
    case 7u: {
        a2f_pro_sdk_t s;
        int cont_rc;
        clean_prefix(&s, &io);
        (void)a2fpga_proactive_arm_continue(&s, WIN_BASE, WIN_LEN);
        publish_block(WIN_BASE, 5u, WIN_LEN);
        /* post-commit overwrite before ARM_CONTINUE */
        store8(WIN_BASE, 0xEEu);
        capture_fault();
        cont_rc = a2fpga_proactive_arm_continue(&s, WIN_BASE, WIN_LEN);
        finish_negative(&s, cont_rc);
        break;
    }
    case 8u:
        run_fill_only(32u, 0u, mode);
        break;
    case 9u:
        run_fill_only(128u, 0u, mode);
        break;
    case 10u:
        run_fill_only(32u, 63u, mode);
        break;
    case 12u:
    case 13u:
        run_micro(&io, mode);
        break;
    default:
        store8(CELL_MODE, 0xFFu);
        break;
    }
    return 0;
}
