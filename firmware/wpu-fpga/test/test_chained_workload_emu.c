/*
 * test_chained_workload_emu.c -- A2-3703 EMU 65C02 guest runner
 * (vendored vrEmu6502 //e-lite + proactive C card model).
 *
 * Runs the real SDK bare-metal guest (test/chained_workload_guest.c)
 * for each mode of the matched 512 B-block streaming workload:
 *   0 16 KiB clean, 1 64 KiB clean, 2 16,447 B clean (32 x 512 + 63),
 *   3 bank switch mid-block 5, 4 bank switch between blocks,
 *   5 hole/out-of-order, 6 duplicate, 7 post-commit overwrite,
 *   8/9/10 fill-only matched baselines (no SDK).
 *
 * Every clean run is checked byte-for-byte against an independent C
 * oracle (cumulative CRC32, sum/xor/nl/zero/hi, TOTAL, EPOCH, WRITTEN,
 * dirty bitmap) and reports CPU cycles plus engine drain ticks.  Negative
 * runs verify fail-closed refusal and a zeroed snapshot.
 *
 * Output lines are consumed by test/chained_workload_report.py.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bench_proactive_cases.h"
#include "a2fpga_proactive_sdk.h"

/* bench_reducer_cases.h owns CELL_CRC/CELL_MODE/CELL_SUM for its own LC
 * fixture; these are the guest result cells at $0300. */
#undef CELL_CRC
#undef CELL_MODE
#undef CELL_SUM

#define GUEST_BASE 0x1000u
#define GUEST_MAX  0x3000u
#define MODE_CELL  0x03F0u

#define CELL_CRC        0x0300u
#define CELL_VIA        0x0304u
#define CELL_PRESENT    0x0305u
#define CELL_SNAP_RC    0x0306u
#define CELL_CONT_RC    0x0307u
#define CELL_STATUS     0x0308u
#define CELL_ERRCODE    0x0309u
#define CELL_BANK_RC    0x030Au
#define CELL_DIRTY_OR   0x030Bu
#define CELL_MODE       0x030Cu
#define CELL_TOTAL      0x030Du
#define CELL_SUM        0x0311u
#define CELL_XOR        0x0315u
#define CELL_NL         0x0316u
#define CELL_ZERO       0x031Au
#define CELL_HI         0x031Eu
#define CELL_EPOCH      0x0322u
#define CELL_WRITTEN    0x0323u
#define CELL_WINDOWS    0x0324u
#define CELL_FAULT_ST   0x0326u
#define CELL_FAULT_ERR  0x0327u
#define CELL_FAULT_LATCH 0x0328u
#define CELL_DIRTY0     0x0329u
#define CELL_CONT_RC2   0x032Au
#define CELL_BANK_RC2   0x032Bu

#define WIN_BASE 0x4000u
#define BLK      512u

static uint32_t ref_tab[256];
static int checks;
static int fails;

static void check(int cond, const char *what, int mode)
{
    checks++;
    if (!cond) {
        fails++;
        fprintf(stderr, "FAIL mode=%d: %s\n", mode, what);
    }
}

static uint8_t pattern_byte(uint32_t block, uint32_t off)
{
    return (uint8_t)((block * 11u + 3u) + off * 37u);
}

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

static uint32_t c32(uint16_t addr)
{
    return (uint32_t)B.main_ram[addr] |
           ((uint32_t)B.main_ram[addr + 1u] << 8) |
           ((uint32_t)B.main_ram[addr + 2u] << 16) |
           ((uint32_t)B.main_ram[addr + 3u] << 24);
}

static int8_t cs8(uint16_t addr)
{
    return (int8_t)B.main_ram[addr];
}

static int guest_run(const char *path, int mode, uint64_t *cycles,
                     uint64_t *engine)
{
    static uint8_t image[GUEST_MAX];
    FILE *f;
    size_t got;
    uint64_t guard;
    const uint64_t limit = 60000000u;

    f = fopen(path, "rb");
    if (f == NULL) {
        fprintf(stderr, "chained-emu: cannot open %s\n", path);
        return 1;
    }
    got = fread(image, 1u, sizeof(image), f);
    fclose(f);
    if (got == 0u || got > 0x2F00u) {
        fprintf(stderr, "chained-emu: bad image size %zu\n", got);
        return 1;
    }
    pro_mem_init();
    memcpy(&B.main_ram[GUEST_BASE], image, got);
    B.main_ram[0x3FFE] = 0xC0u;
    B.main_ram[MODE_CELL] = (uint8_t)mode;

    B.cpu = vrEmu6502New(CPU_W65C02, vbus_read, vbus_write);
    B.cpu_ticks = 0u;
    B.engine_ticks = 0u;
    vrEmu6502SetPC(B.cpu, GUEST_BASE);
    guard = 0u;
    while (guard < limit) {
        uint16_t before;
        guard++;
        if (B.dev != NULL && B.dev->busy != NULL &&
            B.dev->busy((struct bh_dev *)B.dev)) {
            B.dev->tick((struct bh_dev *)B.dev);
            B.engine_ticks++;
            continue;
        }
        before = vrEmu6502GetPC(B.cpu);
        if (B.main_ram[before] == 0x4Cu &&
            B.main_ram[before + 1u] == (uint8_t)(before & 0xFFu) &&
            B.main_ram[before + 2u] == (uint8_t)(before >> 8)) {
            break;
        }
        vrEmu6502Tick(B.cpu);
        B.cpu_ticks++;
    }
    if (guard >= limit) {
        fprintf(stderr, "chained-emu: guard expired mode=%d\n", mode);
        vrEmu6502Destroy(B.cpu);
        B.cpu = NULL;
        return 1;
    }
    vrEmu6502Destroy(B.cpu);
    B.cpu = NULL;
    *cycles = B.cpu_ticks;
    *engine = B.engine_ticks;
    return 0;
}

static void ref_clean(uint32_t full, uint32_t tail, uint32_t *crc_out,
                      uint32_t *sum_out, uint8_t *xor_out, uint32_t *nl_out,
                      uint32_t *zero_out, uint32_t *hi_out,
                      uint32_t *total_out, uint32_t *windows_out,
                      uint32_t *lastlen_out)
{
    uint32_t state = 0xFFFFFFFFu;
    uint32_t sum = 0u, nl = 0u, zero = 0u, hi = 0u, total = 0u;
    uint8_t xor8 = 0u;
    uint32_t windows = full + (tail != 0u ? 1u : 0u);
    uint32_t w;
    uint32_t i;

    for (w = 0u; w < windows; w++) {
        uint32_t len = (w < full) ? BLK : tail;
        for (i = 0u; i < len; i++) {
            uint8_t v = pattern_byte(w, i);
            state = (state >> 8) ^ ref_tab[(state ^ v) & 0xFFu];
            sum += v;
            xor8 ^= v;
            if (v == 0x0Au) {
                nl++;
            }
            if (v == 0x00u) {
                zero++;
            }
            if ((v & 0x80u) != 0u) {
                hi++;
            }
            total++;
        }
    }
    *crc_out = state ^ 0xFFFFFFFFu;
    *sum_out = sum;
    *xor_out = xor8;
    *nl_out = nl;
    *zero_out = zero;
    *hi_out = hi;
    *total_out = total;
    *windows_out = windows;
    *lastlen_out = (tail != 0u) ? tail : BLK;
}

static int check_fill(const char *path, int mode, const char *name,
                      uint32_t full, uint32_t tail)
{
    uint64_t cycles = 0u, engine = 0u;
    uint32_t windows = full + (tail != 0u ? 1u : 0u);
    uint32_t last_block = (tail != 0u) ? full : (full - 1u);
    uint32_t last_len = (tail != 0u) ? tail : BLK;
    uint32_t i;

    if (guest_run(path, mode, &cycles, &engine) != 0) {
        return 1;
    }
    check(B.main_ram[CELL_MODE] == (uint8_t)mode, "mode cell", mode);
    check(B.main_ram[CELL_WINDOWS] == (uint8_t)windows, "windows cell",
          mode);
    check(engine == 0u, "fill-only should not drain engine", mode);
    for (i = 0u; i < last_len; i++) {
        if (B.main_ram[WIN_BASE + i] != pattern_byte(last_block, i)) {
            check(0, "fill-only final buffer pattern", mode);
            break;
        }
    }
    printf("EMU_GUEST mode=%d name=%s category=fill bytes=%u windows=%u "
           "cpu_cycles=%llu engine_ticks=%llu\n",
           mode, name, windows * BLK - (BLK - last_len),
           (unsigned)windows, (unsigned long long)cycles,
           (unsigned long long)engine);
    return 0;
}

static int check_clean(const char *path, int mode, const char *name,
                       uint32_t full, uint32_t tail)
{
    uint64_t cycles = 0u, engine = 0u;
    uint32_t crc_exp, sum_exp, nl_exp, zero_exp, hi_exp, total_exp;
    uint32_t windows_exp, lastlen_exp;
    uint8_t xor_exp;
    uint32_t crc;
    uint32_t total;
    uint32_t sum;
    uint32_t nl;
    uint32_t zero;
    uint32_t hi;
    uint8_t xor8;
    uint8_t dirty0;
    uint8_t dirty_or;
    uint32_t last_block = (tail != 0u) ? full : (full - 1u);
    uint32_t last_len = (tail != 0u) ? tail : BLK;
    uint32_t i;

    if (guest_run(path, mode, &cycles, &engine) != 0) {
        return 1;
    }
    crc = c32(CELL_CRC);
    total = c32(CELL_TOTAL);
    sum = c32(CELL_SUM);
    nl = c32(CELL_NL);
    zero = c32(CELL_ZERO);
    hi = c32(CELL_HI);
    xor8 = B.main_ram[CELL_XOR];
    dirty0 = B.main_ram[CELL_DIRTY0];
    dirty_or = B.main_ram[CELL_DIRTY_OR];
    ref_clean(full, tail, &crc_exp, &sum_exp, &xor_exp, &nl_exp, &zero_exp,
              &hi_exp, &total_exp, &windows_exp, &lastlen_exp);
    check(cs8(CELL_SNAP_RC) == 0, "snapshot rc OK", mode);
    check(B.main_ram[CELL_VIA] == 1u, "via_hw == 1", mode);
    check(B.main_ram[CELL_PRESENT] == 1u, "card present", mode);
    check(cs8(CELL_CONT_RC) == 0, "last arm_continue OK", mode);
    check(B.main_ram[CELL_MODE] == (uint8_t)mode, "mode cell", mode);
    check(B.main_ram[CELL_WINDOWS] == (uint8_t)windows_exp,
          "windows cell", mode);
    check(crc == crc_exp, "cumulative CRC32", mode);
    check(total == total_exp, "TOTAL", mode);
    check(sum == sum_exp, "SUM", mode);
    check(xor8 == xor_exp, "XOR", mode);
    check(nl == nl_exp, "NL", mode);
    check(zero == zero_exp, "ZERO", mode);
    check(hi == hi_exp, "HI", mode);
    check(B.main_ram[CELL_EPOCH] == (uint8_t)windows_exp, "EPOCH", mode);
    check(B.main_ram[CELL_WRITTEN] == (uint8_t)(lastlen_exp & 0xFFu),
          "WRITTEN low", mode);
    if (lastlen_exp == BLK) {
        check(dirty0 == 0xFFu, "dirty[0] 0xFF for 512 B", mode);
        check(dirty_or == 0xFFu, "dirty OR 0xFF for 512 B", mode);
    } else {
        check(dirty0 == 0x01u, "dirty[0] 0x01 for 63 B tail", mode);
        check(dirty_or == 0x01u, "dirty OR 0x01 for 63 B tail", mode);
    }
    check((B.main_ram[CELL_STATUS] & (A2F_PRO_ST_ARMED |
                                      A2F_PRO_ST_VALID |
                                      A2F_PRO_ST_READY)) ==
              (A2F_PRO_ST_ARMED | A2F_PRO_ST_VALID | A2F_PRO_ST_READY),
          "clean status ARMED|VALID|READY", mode);
    check((B.main_ram[CELL_STATUS] & A2F_PRO_ST_ERR) == 0u,
          "clean status no ERR", mode);
    check(B.main_ram[CELL_ERRCODE] == A2F_PRO_ERR_NONE,
          "clean errcode NONE", mode);
    check(engine > 0u, "engine drained writes", mode);
    for (i = 0u; i < last_len; i++) {
        if (B.main_ram[WIN_BASE + i] != pattern_byte(last_block, i)) {
            check(0, "final buffer pattern", mode);
            break;
        }
    }
    printf("EMU_GUEST mode=%d name=%s category=clean bytes=%u windows=%u "
           "cpu_cycles=%llu engine_ticks=%llu crc=%08x expect=%08x "
           "total=%u sum=%u xor=%02x nl=%u zero=%u hi=%u epoch=%u "
           "written=%u dirty0=%02x\n",
           mode, name, total_exp, (unsigned)windows_exp,
           (unsigned long long)cycles, (unsigned long long)engine,
           crc, crc_exp, total, sum, xor8, nl, zero, hi,
           (unsigned)B.main_ram[CELL_EPOCH],
           (unsigned)B.main_ram[CELL_WRITTEN], dirty0);
    return 0;
}

static int check_negative(const char *path, int mode, const char *name,
                          uint8_t want_fault_err)
{
    uint64_t cycles = 0u, engine = 0u;
    uint8_t st;
    uint8_t fst;
    uint8_t ferr;
    uint8_t flat;

    if (guest_run(path, mode, &cycles, &engine) != 0) {
        return 1;
    }
    st = B.main_ram[CELL_STATUS];
    fst = B.main_ram[CELL_FAULT_ST];
    ferr = B.main_ram[CELL_FAULT_ERR];
    flat = B.main_ram[CELL_FAULT_LATCH];
    /* immediate fault after the injected deviation */
    check((fst & A2F_PRO_ST_VALID) == 0u, "fault clears VALID", mode);
    check((fst & A2F_PRO_ST_READY) == 0u, "fault clears READY", mode);
    check((fst & (A2F_PRO_ST_ERR | A2F_PRO_ST_OVERFLOW |
                  A2F_PRO_ST_STALE)) != 0u, "fault status set", mode);
    check(ferr == want_fault_err, "immediate fault errcode", mode);
    check(flat == 0u, "fault clears LATCH", mode);
    /* ARM_CONTINUE refusal + snapshot fail-closed */
    check(cs8(CELL_CONT_RC) == A2F_PRO_SDK_INVALID,
          "ARM_CONTINUE refused INVALID", mode);
    check(cs8(CELL_SNAP_RC) == A2F_PRO_SDK_INVALID,
          "snapshot refused INVALID", mode);
    check(B.main_ram[CELL_VIA] == 0u, "snapshot via_hw 0", mode);
    check(c32(CELL_CRC) == 0u, "snapshot CRC zeroed", mode);
    check(B.main_ram[CELL_DIRTY0] == 0u, "snapshot dirty0 zeroed", mode);
    check(B.main_ram[CELL_DIRTY_OR] == 0u, "snapshot dirty all zeroed",
          mode);
    check((st & A2F_PRO_ST_ERR) != 0u, "final status ERR", mode);
    check((st & A2F_PRO_ST_VALID) == 0u, "final status no VALID", mode);
    check((st & A2F_PRO_ST_ARMED) == 0u, "final status no ARMED", mode);
    check(B.main_ram[CELL_ERRCODE] == A2F_PRO_ERR_CONT,
          "final errcode ERR_CONT", mode);
    if (mode == 3 || mode == 4) {
        check(cs8(CELL_BANK_RC) == 0, "bank switch accepted", mode);
        check(cs8(CELL_CONT_RC2) == A2F_PRO_SDK_INVALID,
              "bank-mismatch continuation refused", mode);
        check(cs8(CELL_BANK_RC2) == 0, "bank restore accepted", mode);
    }
    printf("EMU_GUEST mode=%d name=%s category=negative cpu_cycles=%llu "
           "engine_ticks=%llu fault_st=%02x fault_err=%u fault_latch=%u "
           "cont_rc=%d snap_rc=%d via=%u crc=%08x status=%02x errcode=%u\n",
           mode, name, (unsigned long long)cycles,
           (unsigned long long)engine, fst, ferr, flat,
           (int)cs8(CELL_CONT_RC), (int)cs8(CELL_SNAP_RC),
           (unsigned)B.main_ram[CELL_VIA], c32(CELL_CRC), st,
           (unsigned)B.main_ram[CELL_ERRCODE]);
    return 0;
}

static int check_micro(const char *path)
{
    uint64_t cyc_a = 0u, eng_a = 0u;
    uint64_t cyc_b = 0u, eng_b = 0u;
    uint64_t delta;

    if (guest_run(path, 12, &cyc_a, &eng_a) != 0) {
        return 1;
    }
    check(B.main_ram[CELL_MODE] == 12u, "micro12 mode", 12);
    check(B.main_ram[CELL_WINDOWS] == 64u, "micro12 windows", 12);
    check(B.main_ram[CELL_PRESENT] == 1u, "micro12 present", 12);
    check(cs8(CELL_CONT_RC) == 0, "micro12 cont OK", 12);
    check(B.main_ram[CELL_ERRCODE] == A2F_PRO_ERR_NONE,
          "micro12 errcode NONE", 12);
    check(eng_a > 0u, "micro12 engine ticks", 12);
    printf("EMU_GUEST mode=12 name=micro-arm-cont category=micro "
           "cpu_cycles=%llu engine_ticks=%llu windows=64\n",
           (unsigned long long)cyc_a, (unsigned long long)eng_a);

    if (guest_run(path, 13, &cyc_b, &eng_b) != 0) {
        return 1;
    }
    check(B.main_ram[CELL_MODE] == 13u, "micro13 mode", 13);
    check(B.main_ram[CELL_WINDOWS] == 64u, "micro13 windows", 13);
    check(B.main_ram[CELL_PRESENT] == 1u, "micro13 present", 13);
    check(cs8(CELL_CONT_RC) == 0, "micro13 cont OK", 13);
    check(B.main_ram[CELL_ERRCODE] == A2F_PRO_ERR_NONE,
          "micro13 errcode NONE", 13);
    printf("EMU_GUEST mode=13 name=micro-no-cont category=micro "
           "cpu_cycles=%llu engine_ticks=%llu windows=64\n",
           (unsigned long long)cyc_b, (unsigned long long)eng_b);

    if (cyc_a <= cyc_b) {
        check(0, "micro ARM_CONTINUE delta positive", 12);
        return 0;
    }
    delta = cyc_a - cyc_b;
    printf("EMU_GUEST_MICRO per_arm_continue_cycles=%.2f delta=%llu "
           "calls=63\n", (double)delta / 63.0,
           (unsigned long long)delta);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc != 2) {
        fprintf(stderr, "usage: %s GUEST.bin\n", argv[0]);
        return 2;
    }
    ref_tab_init();
    if (check_clean(argv[1], 0, "chain-16k", 32u, 0u) != 0 ||
        check_clean(argv[1], 1, "chain-64k", 128u, 0u) != 0 ||
        check_clean(argv[1], 2, "chain-16447", 32u, 63u) != 0 ||
        check_fill(argv[1], 8, "null-16k", 32u, 0u) != 0 ||
        check_fill(argv[1], 9, "null-64k", 128u, 0u) != 0 ||
        check_fill(argv[1], 10, "null-16447", 32u, 63u) != 0 ||
        check_negative(argv[1], 3, "bank-mid-block5",
                       A2F_PRO_ERR_BANK) != 0 ||
        check_negative(argv[1], 4, "bank-between-blocks",
                       A2F_PRO_ERR_BANK) != 0 ||
        check_negative(argv[1], 5, "hole",
                       A2F_PRO_ERR_SEQ) != 0 ||
        check_negative(argv[1], 6, "duplicate",
                       A2F_PRO_ERR_SEQ) != 0 ||
        check_negative(argv[1], 7, "post-commit-overwrite",
                       A2F_PRO_ERR_OVER) != 0 ||
        check_micro(argv[1]) != 0) {
        fprintf(stderr, "chained-workload-emu: run failure\n");
        return 1;
    }
    printf("chained-workload-emu: %d checks, %d failures\n", checks, fails);
    if (fails != 0) {
        return 1;
    }
    printf("chained-workload-emu: PASS\n");
    return 0;
}
