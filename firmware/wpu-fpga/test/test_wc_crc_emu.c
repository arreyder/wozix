/*
 * test_wc_crc_emu.c -- A2-3786 vrEmu6502 runner for the production
 * wc -l + CRC-32 FS snoop guest and the matched native 65C02 baseline.
 *
 *   test_wc_crc_emu IMAGE.bin hw     [blocks tail]  card path
 *   test_wc_crc_emu IMAGE.bin sw     [blocks tail]  gate hides present card
 *   test_wc_crc_emu IMAGE.bin absent [blocks tail]  open-bus absent card
 *   test_wc_crc_emu IMAGE.bin native [blocks tail]  hand 65C02 fill+CRC+NL
 *
 * Guest results are checked against an independent host streaming
 * oracle (evolving 512 B pattern, CRC32, raw $0A line count, cumulative
 * bytes, window count, final-window dirty byte, magic, finish rc).
 * Native hand-assembled routine performs the same fills and table CRC32
 * plus inline $0A counting; its cycles are the software baseline.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bench_proactive_cases.h"
#include "a2fpga_proactive_fs.h"

/* ------------------------------------------------------------------ */
/* Shared pattern + independent oracle                                 */
/* ------------------------------------------------------------------ */

static uint8_t pattern_byte(uint32_t block, uint32_t off)
{
    return (uint8_t)((uint8_t)(block * 11u + 3u) +
                     (uint8_t)(off * 37u));
}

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

static void build_oracle(uint32_t blocks, uint32_t tail, uint8_t *buf,
                         uint32_t *bytes_out, uint32_t *crc_out,
                         uint32_t *lines_out)
{
    uint32_t total = 0u;
    uint32_t lines = 0u;
    uint32_t b;
    uint32_t i;
    uint32_t crc = 0xFFFFFFFFu;
    for (b = 0u; b < blocks; b++) {
        for (i = 0u; i < 512u; i++) {
            uint8_t v = pattern_byte(b, i);
            buf[total++] = v;
            if (v == 0x0Au) {
                lines++;
            }
        }
    }
    if (tail != 0u) {
        for (i = 0u; i < tail; i++) {
            uint8_t v = pattern_byte(blocks, i);
            buf[total++] = v;
            if (v == 0x0Au) {
                lines++;
            }
        }
    }
    for (i = 0u; i < total; i++) {
        crc = (crc >> 8) ^ ref_tab[(crc ^ buf[i]) & 0xFFu];
    }
    *bytes_out = total;
    *crc_out = crc ^ 0xFFFFFFFFu;
    *lines_out = lines;
}

static uint32_t expected_dirty0(uint32_t blocks, uint32_t tail)
{
    uint32_t last_len = (tail != 0u) ? tail : 512u;
    uint32_t nblk = (last_len + 63u) / 64u;
    (void)blocks;
    return (nblk >= 8u) ? 0xFFu : ((1u << nblk) - 1u);
}

/* ------------------------------------------------------------------ */
/* Passive guest runner                                                */
/* ------------------------------------------------------------------ */

#define GUEST_BASE 0x1000u
#define GUEST_MAX  0x3000u

static bh_dev_t g_absent_dev;
static int g_irq_injected;
static int g_irq_hits;
static int g_irq_want;

static void irq_tap(void *ctx, uint16_t addr, uint8_t data, int is_write)
{
    (void)ctx;
    (void)data;
    if (g_irq_want && is_write && !g_irq_injected &&
        addr == 0x4020u && B.cpu != NULL &&
        (vrEmu6502GetStatus(B.cpu) & 0x04u) == 0u) {
        *vrEmu6502Int(B.cpu) = IntRequested;
        g_irq_injected = 1;
    }
}

static int awin_read(bh_dev_t *d, uint8_t off, uint8_t *out)
{
    (void)d;
    (void)off;
    *out = 0xFFu;
    return 0;
}

static int awin_write(bh_dev_t *d, uint8_t off, uint8_t val)
{
    (void)d;
    (void)off;
    (void)val;
    return 0;
}

static int abusy(bh_dev_t *d)
{
    (void)d;
    return 0;
}

static void atick(bh_dev_t *d)
{
    (void)d;
}

static int load_image(const char *path, uint8_t *image, size_t max,
                      size_t *got_out)
{
    FILE *f = fopen(path, "rb");
    size_t got;
    if (f == NULL) {
        fprintf(stderr, "wc-crc-emu: cannot open %s\n", path);
        return 1;
    }
    got = fread(image, 1u, max, f);
    fclose(f);
    if (got == 0u || got >= max) {
        fprintf(stderr, "wc-crc-emu: bad image size %zu\n", got);
        return 1;
    }
    *got_out = got;
    return 0;
}

static int run_guest(const char *path, const char *mode, int with_card,
                     uint8_t gate, int expect_hw, int fill_only,
                     int irq_mode, uint32_t blocks, uint32_t tail)
{
    static uint8_t image[GUEST_MAX];
    static uint8_t oracle[128u * 512u + 512u];
    size_t got = 0u;
    uint64_t guard = 0u;
    const uint64_t limit = 60000000u;
    uint32_t crc, lines, exp_crc, exp_bytes, exp_lines;
    uint32_t got_bytes, exp_windows, exp_dirty;
    uint8_t via_hw, present, dirty0, magic, sw_mode, finish_rc;
    uint16_t got_windows;
    uint16_t got_blocks, got_tail;
    uint32_t expected_engine;
    int failures = 0;

    if (blocks == 0u || blocks > 128u || tail >= 512u) {
        fprintf(stderr, "wc-crc-emu: bad blocks/tail %u/%u\n", blocks, tail);
        return 1;
    }
    if (load_image(path, image, sizeof(image), &got) != 0) {
        return 1;
    }
    if (with_card) {
        pro_mem_init();
    } else {
        g_absent_dev.win_read = awin_read;
        g_absent_dev.win_write = awin_write;
        g_absent_dev.busy = abusy;
        g_absent_dev.tick = atick;
        g_absent_dev.ctx = NULL;
        g_absent_dev.snoop = NULL;
        bh_default_dev = &g_absent_dev;
        mem_init();
    }
    memcpy(&B.main_ram[GUEST_BASE], image, got);
    B.main_ram[0x3FFE] = gate;
    B.main_ram[0x0330] = (uint8_t)blocks;
    B.main_ram[0x0331] = (uint8_t)(tail & 0xFFu);
    B.main_ram[0x0332] = (uint8_t)((tail >> 8) & 0xFFu);
    B.main_ram[0x0333] = fill_only ? 1u : 0u;
    B.main_ram[0x0300] = B.main_ram[0x0301] = 0u;
    B.main_ram[0x0302] = B.main_ram[0x0303] = 0u;
    B.main_ram[0x0304] = B.main_ram[0x0305] = 0u;
    B.main_ram[0x0306] = B.main_ram[0x0307] = 0u;
    B.main_ram[0x0308] = B.main_ram[0x0309] = 0u;
    B.main_ram[0x030A] = B.main_ram[0x0316] = 0u;
    B.main_ram[0x0340] = 0u;

    B.cpu = vrEmu6502New(CPU_W65C02, vbus_read, vbus_write);
    B.cpu_ticks = 0u;
    B.engine_ticks = 0u;
    B.halted = 0;
    vrEmu6502SetPC(B.cpu, GUEST_BASE);
    g_irq_injected = 0;
    g_irq_hits = 0;
    g_irq_want = irq_mode != 0;
    if (irq_mode != 0) {
        static const uint8_t good_handler[6] = {
            0x48, 0xEE, 0x40, 0x03, 0x68, 0x40 /* PHA; INC $0340; PLA; RTI */
        };
        static const uint8_t bad_handler[6] = {
            0x48, 0xEE, 0x00, 0x40, 0x68, 0x40 /* PHA; INC $4000; PLA; RTI */
        };
        const uint8_t *code = (irq_mode == 2) ? bad_handler : good_handler;
        memcpy(&B.lc_hi[0x0800], code, 6u);
        B.lc_hi[0x1FFE] = 0x00u;
        B.lc_hi[0x1FFF] = 0xE8u;
        B.tap = irq_tap;
    } else {
        B.tap = NULL;
    }
    while (guard < limit) {
        uint16_t before;
        guard++;
        if (g_irq_want && B.cpu != NULL && g_irq_injected &&
            vrEmu6502GetPC(B.cpu) == 0xE800u &&
            *vrEmu6502Int(B.cpu) == IntRequested) {
            *vrEmu6502Int(B.cpu) = IntCleared;
            g_irq_hits++;
        }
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
    g_irq_want = 0;
    B.tap = NULL;
    if (guard >= limit) {
        fprintf(stderr, "wc-crc-emu: guard expired mode=%s blocks=%u tail=%u "
                        "pc=%04x cycles=%llu engine=%llu\n",
                mode, blocks, tail, (unsigned)vrEmu6502GetPC(B.cpu),
                (unsigned long long)B.cpu_ticks,
                (unsigned long long)B.engine_ticks);
        vrEmu6502Destroy(B.cpu);
        B.cpu = NULL;
        return 1;
    }
    vrEmu6502Destroy(B.cpu);
    B.cpu = NULL;

    crc = (uint32_t)B.main_ram[0x0300] |
          ((uint32_t)B.main_ram[0x0301] << 8) |
          ((uint32_t)B.main_ram[0x0302] << 16) |
          ((uint32_t)B.main_ram[0x0303] << 24);
    via_hw = B.main_ram[0x0304];
    present = B.main_ram[0x0305];
    got_bytes = (uint32_t)B.main_ram[0x0306] |
                ((uint32_t)B.main_ram[0x0307] << 8) |
                ((uint32_t)B.main_ram[0x0308] << 16) |
                ((uint32_t)B.main_ram[0x0309] << 24);
    dirty0 = B.main_ram[0x030A];
    got_blocks = B.main_ram[0x030B];
    got_tail = (uint16_t)(B.main_ram[0x030C] |
                          ((uint16_t)B.main_ram[0x030D] << 8));
    lines = (uint32_t)B.main_ram[0x030E] |
            ((uint32_t)B.main_ram[0x030F] << 8) |
            ((uint32_t)B.main_ram[0x0310] << 16) |
            ((uint32_t)B.main_ram[0x0311] << 24);
    got_windows = B.main_ram[0x0312];
    sw_mode = B.main_ram[0x0313];
    finish_rc = B.main_ram[0x0314];
    magic = B.main_ram[0x0316];

    if (irq_mode != 0) {
        uint8_t cell = B.main_ram[0x0340];
        if (!g_irq_injected || g_irq_hits < 1) {
            failures++;
            fprintf(stderr, "wc-crc-emu: FAIL irq not delivered "
                            "(inj=%d hits=%d)\n",
                    g_irq_injected, g_irq_hits);
        }
        build_oracle(blocks, tail, oracle, &exp_bytes, &exp_crc,
                     &exp_lines);
        exp_windows = blocks + (tail != 0u ? 1u : 0u);
        if (irq_mode == 1) {
            if (g_irq_hits != 1 || cell != 1u || via_hw != 1u ||
                present != 1u || sw_mode != 0u || finish_rc != 0u ||
                magic != 0x5Au || crc != exp_crc || lines != exp_lines ||
                got_bytes != exp_bytes || got_windows != exp_windows ||
                B.engine_ticks != exp_bytes) {
                failures++;
                fprintf(stderr, "wc-crc-emu: FAIL benign irq path "
                                "(hits=%d cell=%u via=%u present=%u sw=%u "
                                "rc=%u magic=%02x crc=%08x/%08x "
                                "lines=%lu/%lu bytes=%lu/%lu win=%u/%u "
                                "eng=%llu/%lu)\n",
                        g_irq_hits, (unsigned)cell, (unsigned)via_hw,
                        (unsigned)present, (unsigned)sw_mode,
                        (unsigned)finish_rc, (unsigned)magic, crc, exp_crc,
                        (unsigned long)lines, (unsigned long)exp_lines,
                        (unsigned long)got_bytes,
                        (unsigned long)exp_bytes, (unsigned)got_windows,
                        (unsigned)exp_windows,
                        (unsigned long long)B.engine_ticks,
                        (unsigned long)exp_bytes);
            }
        } else {
            if (g_irq_hits != 1 || cell != 0u || via_hw != 0u ||
                present != 1u || sw_mode != 0u ||
                finish_rc != (uint8_t)A2F_PRO_FS_ERR_FALLBACK ||
                magic != 0x00u || crc != 0u || lines != 0u ||
                got_bytes != 0u || got_windows != 0u || dirty0 != 0u) {
                failures++;
                fprintf(stderr, "wc-crc-emu: FAIL bad irq fail-closed path "
                                "(hits=%d cell=%u via=%u present=%u sw=%u "
                                "rc=%u magic=%02x crc=%08x lines=%lu "
                                "bytes=%lu win=%u dirty0=%02x)\n",
                        g_irq_hits, (unsigned)cell, (unsigned)via_hw,
                        (unsigned)present, (unsigned)sw_mode,
                        (unsigned)finish_rc, (unsigned)magic, crc,
                        (unsigned long)lines, (unsigned long)got_bytes,
                        (unsigned)got_windows, (unsigned)dirty0);
            }
        }
        printf("wc-crc-emu: mode=%s blocks=%u tail=%u cycles=%llu "
               "cpu=%llu engine=%llu crc=%08x lines=%lu bytes=%lu "
               "windows=%u via_hw=%u present=%u sw_mode=%u dirty0=%02x "
               "finish_rc=%u magic=%02x irq_hits=%d irq_cell=%u %s\n",
               mode, blocks, tail,
               (unsigned long long)(B.cpu_ticks + B.engine_ticks),
               (unsigned long long)B.cpu_ticks,
               (unsigned long long)B.engine_ticks,
               crc, (unsigned long)lines, (unsigned long)got_bytes,
               (unsigned)got_windows, (unsigned)via_hw, (unsigned)present,
               (unsigned)sw_mode, (unsigned)dirty0, (unsigned)finish_rc,
               (unsigned)magic, g_irq_hits, (unsigned)cell,
               failures == 0 ? "PASS" : "FAIL");
        return failures == 0 ? 0 : 1;
    }

    if (fill_only) {
        uint32_t last_block = (tail != 0u) ? blocks : (blocks - 1u);
        uint32_t last_len = (tail != 0u) ? tail : 512u;
        uint32_t i;
        if (magic != 0x5Au) {
            failures++;
            fprintf(stderr, "wc-crc-emu: FAIL fill-only magic=%02x\n",
                    (unsigned)magic);
        }
        for (i = 0u; i < last_len; i++) {
            if (B.main_ram[0x4000 + i] != pattern_byte(last_block, i)) {
                failures++;
                fprintf(stderr, "wc-crc-emu: FAIL fill-only buffer at %lu\n",
                        (unsigned long)i);
                break;
            }
        }
        printf("wc-crc-emu: mode=fill blocks=%u tail=%u cycles=%llu "
               "cpu=%llu engine=%llu crc=%08x lines=%lu bytes=%lu "
               "windows=%u via_hw=%u present=%u sw_mode=%u dirty0=%02x "
               "finish_rc=%u magic=%02x %s\n",
               blocks, tail,
               (unsigned long long)(B.cpu_ticks + B.engine_ticks),
               (unsigned long long)B.cpu_ticks,
               (unsigned long long)B.engine_ticks,
               crc, (unsigned long)lines, (unsigned long)got_bytes,
               (unsigned)got_windows, (unsigned)via_hw, (unsigned)present,
               (unsigned)sw_mode, (unsigned)dirty0, (unsigned)finish_rc,
               (unsigned)magic, failures == 0 ? "PASS" : "FAIL");
        return failures == 0 ? 0 : 1;
    }

    build_oracle(blocks, tail, oracle, &exp_bytes, &exp_crc, &exp_lines);
    exp_windows = blocks + (tail != 0u ? 1u : 0u);
    exp_dirty = expected_dirty0(blocks, tail);
    expected_engine = expect_hw ? exp_bytes : 0u;

    printf("wc-crc-emu: mode=%s blocks=%u tail=%u cycles=%llu cpu=%llu "
           "engine=%llu crc=%08x lines=%lu bytes=%lu windows=%u "
           "via_hw=%u present=%u sw_mode=%u dirty0=%02x finish_rc=%u magic=%02x ",
           mode, blocks, tail,
           (unsigned long long)(B.cpu_ticks + B.engine_ticks),
           (unsigned long long)B.cpu_ticks,
           (unsigned long long)B.engine_ticks,
           crc, (unsigned long)lines, (unsigned long)got_bytes,
           (unsigned)got_windows, (unsigned)via_hw, (unsigned)present,
           (unsigned)sw_mode, (unsigned)dirty0, (unsigned)finish_rc,
           (unsigned)magic);

    if (crc != exp_crc || lines != exp_lines || got_bytes != exp_bytes ||
        got_windows != exp_windows || got_blocks != (uint16_t)blocks ||
        got_tail != (uint16_t)tail || dirty0 != (uint8_t)exp_dirty ||
        finish_rc != 0u || magic != 0x5Au) {
        failures++;
        fprintf(stderr, "wc-crc-emu: FAIL expected crc=%08x lines=%lu "
                        "bytes=%lu windows=%u dirty0=%02x\n",
                exp_crc, (unsigned long)exp_lines,
                (unsigned long)exp_bytes, (unsigned)exp_windows,
                (unsigned)exp_dirty);
    }
    if (expect_hw) {
        if (via_hw != 1u || present != 1u || sw_mode != 0u ||
            B.engine_ticks != expected_engine) {
            failures++;
            fprintf(stderr, "wc-crc-emu: FAIL hw path (via=%u present=%u "
                            "sw=%u engine=%llu/%lu)\n",
                    (unsigned)via_hw, (unsigned)present,
                    (unsigned)sw_mode,
                    (unsigned long long)B.engine_ticks,
                    (unsigned long)expected_engine);
        }
    } else {
        if (via_hw != 0u || present != 0u || sw_mode != 1u ||
            B.engine_ticks != 0u) {
            failures++;
            fprintf(stderr, "wc-crc-emu: FAIL sw path (via=%u present=%u "
                            "sw=%u engine=%llu)\n",
                    (unsigned)via_hw, (unsigned)present,
                    (unsigned)sw_mode,
                    (unsigned long long)B.engine_ticks);
        }
    }
    printf("%s\n", failures == 0 ? "PASS" : "FAIL");
    return failures == 0 ? 0 : 1;
}

/* ------------------------------------------------------------------ */
/* Native hand-assembled 65C02 baseline: fill + table CRC + NL count   */
/* ------------------------------------------------------------------ */

#define WCL_CODE    0x3000u
#define WCL_STUB    0x3600u
#define WCL_HALT    0x3610u
#define WCL_BLOCKS  0x0410u
#define WCL_TAIL    0x0411u
#define WCL_BLKCNT  0x0412u
#define WCL_CRC     0x0414u /* 4 */
#define WCL_LINES   0x0418u /* 4 */
#define WCL_SEEDTAB 0x0500u /* 129 bytes */
#define WCL_DEST    0x4000u

enum {
    WCL_L_BLOCK = 0, WCL_L_PG1, WCL_L_PG2, WCL_L_CRC1, WCL_L_CRC2,
    WCL_L_TAILCHECK, WCL_L_TAILFILL, WCL_L_TAILCRC, WCL_L_DONE,
    WCL_L_SKIP1, WCL_L_SKIP2, WCL_L_SKIP3
};

static void emit_lines_inc(asmt *a, int skip_label)
{
    a_abs(a, 0xEE, WCL_LINES); /* INC lines */
    a_branch(a, 0xD0, skip_label, WCL_CODE);
    a_abs(a, 0xEE, (uint16_t)(WCL_LINES + 1u));
    a_lbl(a, skip_label, WCL_CODE);
}

static void emit_crc_inner_wc(asmt *a, uint16_t page, int label_loop)
{
    a_abs(a, 0xBD, page); /* LDA page,X */
    a_abs(a, 0x4D, WCL_CRC); /* EOR crc0 */
    a_raw(a, 0xA8); /* TAY */
    a_abs(a, 0xB9, CRC_T0);
    a_abs(a, 0x4D, (uint16_t)(WCL_CRC + 1u));
    a_abs(a, 0x8D, WCL_CRC);
    a_abs(a, 0xB9, CRC_T1);
    a_abs(a, 0x4D, (uint16_t)(WCL_CRC + 2u));
    a_abs(a, 0x8D, (uint16_t)(WCL_CRC + 1u));
    a_abs(a, 0xB9, CRC_T2);
    a_abs(a, 0x4D, (uint16_t)(WCL_CRC + 3u));
    a_abs(a, 0x8D, (uint16_t)(WCL_CRC + 2u));
    a_abs(a, 0xB9, CRC_T3);
    a_abs(a, 0x8D, (uint16_t)(WCL_CRC + 3u));
    a_raw(a, 0xE8); /* INX */
    a_branch(a, 0xD0, label_loop, WCL_CODE);
}

static int emit_native_wc(asmt *a)
{
    int k;
    a_init(a);
    for (k = 0; k < 4; k++) {
        a_imm(a, 0xA9, 0xFF);
        a_abs(a, 0x8D, (uint16_t)(WCL_CRC + (uint16_t)k));
    }
    a_imm(a, 0xA9, 0x00);
    for (k = 0; k < 4; k++) {
        a_abs(a, 0x8D, (uint16_t)(WCL_LINES + (uint16_t)k));
    }
    a_abs(a, 0x8D, WCL_BLKCNT);
    a_lbl(a, WCL_L_BLOCK, WCL_CODE);
    a_abs(a, 0xAC, WCL_BLKCNT);
    a_abs(a, 0xB9, WCL_SEEDTAB);
    a_imm(a, 0xA2, 0x00);
    a_lbl(a, WCL_L_PG1, WCL_CODE);
    a_abs(a, 0x9D, WCL_DEST);
    a_imm(a, 0xC9, 0x0A);
    a_branch(a, 0xD0, WCL_L_SKIP1, WCL_CODE);
    emit_lines_inc(a, WCL_L_SKIP1);
    a_raw(a, 0x18);
    a_imm(a, 0x69, 37);
    a_raw(a, 0xE8);
    a_branch(a, 0xD0, WCL_L_PG1, WCL_CODE);
    a_imm(a, 0xA2, 0x00);
    a_lbl(a, WCL_L_PG2, WCL_CODE);
    a_abs(a, 0x9D, (uint16_t)(WCL_DEST + 0x100u));
    a_imm(a, 0xC9, 0x0A);
    a_branch(a, 0xD0, WCL_L_SKIP2, WCL_CODE);
    emit_lines_inc(a, WCL_L_SKIP2);
    a_raw(a, 0x18);
    a_imm(a, 0x69, 37);
    a_raw(a, 0xE8);
    a_branch(a, 0xD0, WCL_L_PG2, WCL_CODE);
    /* CRC pass over the freshly filled window */
    a_imm(a, 0xA2, 0x00);
    a_lbl(a, WCL_L_CRC1, WCL_CODE);
    emit_crc_inner_wc(a, WCL_DEST, WCL_L_CRC1);
    a_imm(a, 0xA2, 0x00);
    a_lbl(a, WCL_L_CRC2, WCL_CODE);
    emit_crc_inner_wc(a, (uint16_t)(WCL_DEST + 0x100u), WCL_L_CRC2);
    a_abs(a, 0xEE, WCL_BLKCNT);
    a_abs(a, 0xAD, WCL_BLKCNT);
    a_abs(a, 0xCD, WCL_BLOCKS);
    a_branch(a, 0xF0, WCL_L_TAILCHECK, WCL_CODE);
    a_absl(a, 0x4C, WCL_L_BLOCK, 0, WCL_CODE);
    a_lbl(a, WCL_L_TAILCHECK, WCL_CODE);
    a_abs(a, 0xAD, WCL_TAIL);
    a_branch(a, 0xF0, WCL_L_DONE, WCL_CODE);
    a_abs(a, 0xAC, WCL_BLKCNT);
    a_abs(a, 0xB9, WCL_SEEDTAB);
    a_imm(a, 0xA2, 0x00);
    a_lbl(a, WCL_L_TAILFILL, WCL_CODE);
    a_abs(a, 0x9D, WCL_DEST);
    a_imm(a, 0xC9, 0x0A);
    a_branch(a, 0xD0, WCL_L_SKIP3, WCL_CODE);
    emit_lines_inc(a, WCL_L_SKIP3);
    a_raw(a, 0x18);
    a_imm(a, 0x69, 37);
    a_raw(a, 0xE8);
    a_abs(a, 0xEC, WCL_TAIL);
    a_branch(a, 0xD0, WCL_L_TAILFILL, WCL_CODE);
    a_imm(a, 0xA2, 0x00);
    a_lbl(a, WCL_L_TAILCRC, WCL_CODE);
    a_abs(a, 0xBD, WCL_DEST);
    a_abs(a, 0x4D, WCL_CRC);
    a_raw(a, 0xA8);
    a_abs(a, 0xB9, CRC_T0);
    a_abs(a, 0x4D, (uint16_t)(WCL_CRC + 1u));
    a_abs(a, 0x8D, WCL_CRC);
    a_abs(a, 0xB9, CRC_T1);
    a_abs(a, 0x4D, (uint16_t)(WCL_CRC + 2u));
    a_abs(a, 0x8D, (uint16_t)(WCL_CRC + 1u));
    a_abs(a, 0xB9, CRC_T2);
    a_abs(a, 0x4D, (uint16_t)(WCL_CRC + 3u));
    a_abs(a, 0x8D, (uint16_t)(WCL_CRC + 2u));
    a_abs(a, 0xB9, CRC_T3);
    a_abs(a, 0x8D, (uint16_t)(WCL_CRC + 3u));
    a_raw(a, 0xE8);
    a_abs(a, 0xEC, WCL_TAIL);
    a_branch(a, 0xD0, WCL_L_TAILCRC, WCL_CODE);
    a_lbl(a, WCL_L_DONE, WCL_CODE);
    for (k = 0; k < 4; k++) {
        a_abs(a, 0xAD, (uint16_t)(WCL_CRC + (uint16_t)k));
        a_imm(a, 0x49, 0xFF);
        a_abs(a, 0x8D, (uint16_t)(WCL_CRC + (uint16_t)k));
    }
    a_raw(a, 0x60);
    return a_finish(a);
}

static void build_native_stub(uint8_t *image, uint16_t entry)
{
    uint8_t *q = image + (WCL_STUB - WCL_CODE);
    memcpy(q, PROLOGUE, sizeof(PROLOGUE));
    q[6] = 0x20;
    q[7] = (uint8_t)(entry & 0xFFu);
    q[8] = (uint8_t)(entry >> 8);
    q[9] = 0x4C;
    q[10] = (uint8_t)(WCL_HALT & 0xFFu);
    q[11] = (uint8_t)(WCL_HALT >> 8);
    image[(WCL_HALT - WCL_CODE)] = 0x4C;
    image[(WCL_HALT - WCL_CODE) + 1u] = (uint8_t)(WCL_HALT & 0xFFu);
    image[(WCL_HALT - WCL_CODE) + 2u] = (uint8_t)(WCL_HALT >> 8);
}

static void load_native_tables(void)
{
    uint32_t b;
    uint32_t k;
    for (k = 0u; k < 129u; k++) {
        B.main_ram[WCL_SEEDTAB + k] = (uint8_t)(3u + k * 11u);
    }
    for (b = 0u; b < 256u; b++) {
        uint32_t c = b;
        int j;
        for (j = 0; j < 8; j++) {
            c = (c & 1u) ? ((c >> 1) ^ 0xEDB88320u) : (c >> 1);
        }
        B.main_ram[CRC_T0 + b] = (uint8_t)(c & 0xFFu);
        B.main_ram[CRC_T1 + b] = (uint8_t)((c >> 8) & 0xFFu);
        B.main_ram[CRC_T2 + b] = (uint8_t)((c >> 16) & 0xFFu);
        B.main_ram[CRC_T3 + b] = (uint8_t)((c >> 24) & 0xFFu);
    }
}

static int emit_null_fill_wc(asmt *a)
{
    a_init(a);
    a_imm(a, 0xA0, 0x00);
    a_lbl(a, WCL_L_BLOCK, WCL_CODE);
    a_abs(a, 0xB9, WCL_SEEDTAB);
    a_imm(a, 0xA2, 0x00);
    a_lbl(a, WCL_L_PG1, WCL_CODE);
    a_abs(a, 0x9D, WCL_DEST);
    a_raw(a, 0x18);
    a_imm(a, 0x69, 37);
    a_raw(a, 0xE8);
    a_branch(a, 0xD0, WCL_L_PG1, WCL_CODE);
    a_imm(a, 0xA2, 0x00);
    a_lbl(a, WCL_L_PG2, WCL_CODE);
    a_abs(a, 0x9D, (uint16_t)(WCL_DEST + 0x100u));
    a_raw(a, 0x18);
    a_imm(a, 0x69, 37);
    a_raw(a, 0xE8);
    a_branch(a, 0xD0, WCL_L_PG2, WCL_CODE);
    a_raw(a, 0xC8);
    a_abs(a, 0xCC, WCL_BLOCKS);
    a_branch(a, 0xD0, WCL_L_BLOCK, WCL_CODE);
    a_abs(a, 0xAD, WCL_TAIL);
    a_branch(a, 0xF0, WCL_L_DONE, WCL_CODE);
    a_abs(a, 0xB9, WCL_SEEDTAB);
    a_imm(a, 0xA2, 0x00);
    a_lbl(a, WCL_L_TAILFILL, WCL_CODE);
    a_abs(a, 0x9D, WCL_DEST);
    a_raw(a, 0x18);
    a_imm(a, 0x69, 37);
    a_raw(a, 0xE8);
    a_abs(a, 0xEC, WCL_TAIL);
    a_branch(a, 0xD0, WCL_L_TAILFILL, WCL_CODE);
    a_lbl(a, WCL_L_DONE, WCL_CODE);
    a_raw(a, 0x60);
    return a_finish(a);
}

static int run_null(uint32_t blocks, uint32_t tail)
{
    asmt as;
    uint8_t image[0x700];
    uint64_t cycles;
    int rc;
    uint32_t full_last;
    uint32_t len_last;
    uint32_t i;

    if (blocks == 0u || blocks > 128u || tail > 255u) {
        fprintf(stderr, "wc-crc-emu: null bad blocks/tail %u/%u\n",
                blocks, tail);
        return 1;
    }
    rc = emit_null_fill_wc(&as);
    if (rc != 0 || as.len > (WCL_STUB - WCL_CODE)) {
        fprintf(stderr, "wc-crc-emu: null assemble failed %d/%zu\n",
                rc, as.len);
        return 1;
    }
    memset(image, 0, sizeof(image));
    memcpy(image, as.buf, as.len);
    build_native_stub(image, WCL_CODE);
    bh_default_dev = NULL;
    mem_init();
    load_native_tables();
    B.main_ram[WCL_BLOCKS] = (uint8_t)blocks;
    B.main_ram[WCL_TAIL] = (uint8_t)tail;
    memset(&B.main_ram[WCL_DEST], 0, 512u);
    cycles = run_image_instcycles(image, WCL_CODE, 0x620u, WCL_STUB,
                                  WCL_HALT);
    full_last = (tail != 0u) ? blocks : (blocks - 1u);
    len_last = (tail != 0u) ? tail : 512u;
    printf("wc-crc-emu: mode=null blocks=%u tail=%u cycles=%llu "
           "cpu=%llu engine=0 crc=00000000 lines=0 bytes=0 windows=0 "
           "dirty0=00 finish_rc=0 magic=5a ",
           blocks, tail, (unsigned long long)cycles,
           (unsigned long long)cycles);
    if (cycles == 0xFFFFFFFFFFFFFFFFull) {
        printf("FAIL\n");
        return 1;
    }
    for (i = 0u; i < len_last; i++) {
        if (B.main_ram[WCL_DEST + i] != pattern_byte(full_last, i)) {
            fprintf(stderr, "wc-crc-emu: FAIL null buffer at %lu\n",
                    (unsigned long)i);
            printf("FAIL\n");
            return 1;
        }
    }
    printf("PASS\n");
    return 0;
}

static int run_native(uint32_t blocks, uint32_t tail)
{
    asmt as;
    uint8_t image[0x700];
    uint64_t cycles;
    uint32_t crc, lines, exp_crc, exp_bytes, exp_lines;
    uint8_t oracle[128u * 512u + 512u];
    uint32_t full_last;
    uint32_t len_last;
    uint32_t i;
    int rc;

    if (blocks == 0u || blocks > 128u || tail > 255u) {
        fprintf(stderr, "wc-crc-emu: native bad blocks/tail %u/%u\n",
                blocks, tail);
        return 1;
    }
    rc = emit_native_wc(&as);
    if (rc != 0) {
        fprintf(stderr, "wc-crc-emu: native assemble failed %d\n", rc);
        return 1;
    }
    memset(image, 0, sizeof(image));
    if (as.len > (WCL_STUB - WCL_CODE)) {
        fprintf(stderr, "wc-crc-emu: native code overflow %zu\n", as.len);
        return 1;
    }
    memcpy(image, as.buf, as.len);
    build_native_stub(image, WCL_CODE);

    bh_default_dev = NULL;
    mem_init();
    load_native_tables();
    B.main_ram[WCL_BLOCKS] = (uint8_t)blocks;
    B.main_ram[WCL_TAIL] = (uint8_t)tail;
    B.main_ram[WCL_BLKCNT] = 0u;
    B.main_ram[WCL_CRC] = 0xFFu;
    B.main_ram[WCL_CRC + 1u] = 0xFFu;
    B.main_ram[WCL_CRC + 2u] = 0xFFu;
    B.main_ram[WCL_CRC + 3u] = 0xFFu;
    memset(&B.main_ram[WCL_DEST], 0, 512u);

    cycles = run_image_instcycles(image, WCL_CODE, 0x620u, WCL_STUB,
                                  WCL_HALT);
    crc = (uint32_t)B.main_ram[WCL_CRC] |
          ((uint32_t)B.main_ram[WCL_CRC + 1u] << 8) |
          ((uint32_t)B.main_ram[WCL_CRC + 2u] << 16) |
          ((uint32_t)B.main_ram[WCL_CRC + 3u] << 24);
    lines = (uint32_t)B.main_ram[WCL_LINES] |
            ((uint32_t)B.main_ram[WCL_LINES + 1u] << 8) |
            ((uint32_t)B.main_ram[WCL_LINES + 2u] << 16) |
            ((uint32_t)B.main_ram[WCL_LINES + 3u] << 24);
    build_oracle(blocks, tail, oracle, &exp_bytes, &exp_crc, &exp_lines);

    full_last = (tail != 0u) ? blocks : (blocks - 1u);
    len_last = (tail != 0u) ? tail : 512u;
    printf("wc-crc-emu: mode=native blocks=%u tail=%u cycles=%llu "
           "cpu=%llu engine=0 crc=%08x lines=%lu bytes=%lu windows=%u "
           "dirty0=%02x finish_rc=0 magic=5a ",
           blocks, tail, (unsigned long long)cycles,
           (unsigned long long)cycles, crc, (unsigned long)lines,
           (unsigned long)exp_bytes,
           (unsigned)(blocks + (tail != 0u ? 1u : 0u)),
           (unsigned)expected_dirty0(blocks, tail));
    if (cycles == 0xFFFFFFFFFFFFFFFFull || crc != exp_crc ||
        lines != exp_lines) {
        fprintf(stderr, "wc-crc-emu: FAIL native crc=%08x/%08x "
                        "lines=%lu/%lu cycles=%llu\n",
                crc, exp_crc, (unsigned long)lines,
                (unsigned long)exp_lines,
                (unsigned long long)cycles);
        printf("FAIL\n");
        return 1;
    }
    for (i = 0u; i < len_last; i++) {
        uint8_t want = pattern_byte(full_last, i);
        if (B.main_ram[WCL_DEST + i] != want) {
            fprintf(stderr, "wc-crc-emu: FAIL native buffer at %lu\n",
                    (unsigned long)i);
            printf("FAIL\n");
            return 1;
        }
    }
    printf("PASS\n");
    return 0;
}

int main(int argc, char **argv)
{
    uint32_t blocks = 32u;
    uint32_t tail = 0u;

    if (argc < 3 || argc > 5) {
        fprintf(stderr, "usage: %s IMAGE.bin hw|sw|absent|fill|irq|irq-bad|native|null "
                        "[blocks tail]\n", argv[0]);
        return 2;
    }
    if (argc == 5) {
        blocks = (uint32_t)strtoul(argv[3], NULL, 0);
        tail = (uint32_t)strtoul(argv[4], NULL, 0);
    } else if (argc == 4) {
        blocks = (uint32_t)strtoul(argv[3], NULL, 0);
    }
    ref_tab_init();
    if (strcmp(argv[2], "hw") == 0) {
        return run_guest(argv[1], "hw", 1, 0xC0u, 1, 0, 0, blocks, tail);
    }
    if (strcmp(argv[2], "sw") == 0) {
        return run_guest(argv[1], "sw", 1, 0x00u, 0, 0, 0, blocks, tail);
    }
    if (strcmp(argv[2], "absent") == 0) {
        return run_guest(argv[1], "absent", 0, 0x00u, 0, 0, 0, blocks, tail);
    }
    if (strcmp(argv[2], "fill") == 0) {
        return run_guest(argv[1], "fill", 0, 0x00u, 0, 1, 0, blocks, tail);
    }
    if (strcmp(argv[2], "irq") == 0) {
        return run_guest(argv[1], "irq", 1, 0xC0u, 1, 0, 1, blocks, tail);
    }
    if (strcmp(argv[2], "irq-bad") == 0) {
        return run_guest(argv[1], "irq-bad", 1, 0xC0u, 0, 0, 2,
                         blocks, tail);
    }
    if (strcmp(argv[2], "native") == 0) {
        return run_native(blocks, tail);
    }
    if (strcmp(argv[2], "null") == 0) {
        return run_null(blocks, tail);
    }
    fprintf(stderr, "wc-crc-emu: mode must be hw, sw, absent, fill, irq, irq-bad, native or null\n");
    return 2;
}
