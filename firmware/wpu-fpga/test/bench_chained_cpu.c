/*
 * bench_chained_cpu.c -- A2-3703 EMU 65C02 baseline benchmarks for the
 * matched 512 B-block streaming workload (vrEmu6502 //e-lite).
 *
 * Measures the CPU side of the exact same workload the A2FPGA chained
 * passive engine snoops (same 512 B destination buffer refilled once per
 * block, same deterministic byte pattern):
 *
 *   null   65C02 store loop that fills $4000..$41FF with the pattern and
 *          does zero hashing
 *   native optimized 65C02 256-entry table CRC-32 over the 512 B buffer
 *          after every block, carrying the running state block-to-block
 *
 * Both routines are hand-assembled 65C02 images run cycle-exact on the
 * vendored vrEmu6502 core.  Results are checked against an independent C
 * CRC oracle before any number is printed.  All output is deterministic.
 *
 * Sizes: 16 KiB (32 x 512 B), 64 KiB (128 x 512 B), 16,447 B
 * (32 x 512 B + 63 B odd tail).
 */
#include <stdio.h>
#include <string.h>

#include "bench_harness.h"

#define CODE_BASE 0x3000u
#define STUB_PC   0x3200u
#define HALT_PC   0x3210u

#define CELL_BLOCKS 0x0400u
#define CELL_TAIL   0x0401u
#define CELL_BLKCNT 0x0402u
#define CELL_CRC    0x0408u /* 4 bytes */
#define SEED_TAB    0x0500u /* 129 bytes */
#define CRC_T0      0x0C00u
#define CRC_T1      0x0D00u
#define CRC_T2      0x0E00u
#define CRC_T3      0x0F00u

#define DEST_BASE   0x4000u
#define BLK         512u

enum { L_BLOCK = 0, L_PG1, L_PG2, L_CRC1, L_CRC2, L_TAILCHECK,
       L_TAILFILL, L_TAILCRC, L_DONE };

static uint8_t pattern_byte(uint32_t block, uint32_t off)
{
    return (uint8_t)((block * 11u + 3u) + off * 37u);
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

static uint32_t ref_stream_crc(uint32_t total_len)
{
    uint32_t state = 0xFFFFFFFFu;
    uint32_t full = total_len / BLK;
    uint32_t tail = total_len % BLK;
    uint32_t b;
    uint32_t o;
    for (b = 0u; b < full; b++) {
        for (o = 0u; o < BLK; o++) {
            uint8_t v = pattern_byte(b, o);
            state = (state >> 8) ^ ref_tab[(state ^ v) & 0xFFu];
        }
    }
    if (tail != 0u) {
        for (o = 0u; o < tail; o++) {
            uint8_t v = pattern_byte(full, o);
            state = (state >> 8) ^ ref_tab[(state ^ v) & 0xFFu];
        }
    }
    return state ^ 0xFFFFFFFFu;
}

/* Emit the null-store fill routine at CODE_BASE. */
static int emit_null_fill(asmt *a, uint16_t base)
{
    a_init(a);
    a_imm(a, 0xA0, 0x00); /* LDY #0 */
    a_lbl(a, L_BLOCK, base);
    a_abs(a, 0xB9, SEED_TAB); /* LDA seedtab,Y */
    a_imm(a, 0xA2, 0x00); /* LDX #0 */
    a_lbl(a, L_PG1, base);
    a_abs(a, 0x9D, DEST_BASE); /* STA $4000,X */
    a_raw(a, 0x18); /* CLC */
    a_imm(a, 0x69, 37); /* ADC #37 */
    a_raw(a, 0xE8); /* INX */
    a_branch(a, 0xD0, L_PG1, base); /* BNE pg1 */
    a_imm(a, 0xA2, 0x00); /* LDX #0 */
    a_lbl(a, L_PG2, base);
    a_abs(a, 0x9D, DEST_BASE + 0x100u); /* STA $4100,X */
    a_raw(a, 0x18);
    a_imm(a, 0x69, 37);
    a_raw(a, 0xE8);
    a_branch(a, 0xD0, L_PG2, base);
    a_raw(a, 0xC8); /* INY */
    a_abs(a, 0xCC, CELL_BLOCKS); /* CPY abs blocks */
    a_branch(a, 0xD0, L_BLOCK, base); /* BNE block */
    /* tail if any: Y is now full_blocks, use seedtab,Y */
    a_abs(a, 0xAD, CELL_TAIL); /* LDA tail */
    a_branch(a, 0xF0, L_DONE, base); /* BEQ done */
    a_abs(a, 0xB9, SEED_TAB); /* LDA seedtab,Y */
    a_imm(a, 0xA2, 0x00); /* LDX #0 */
    a_lbl(a, L_TAILFILL, base);
    a_abs(a, 0x9D, DEST_BASE); /* STA $4000,X */
    a_raw(a, 0x18);
    a_imm(a, 0x69, 37);
    a_raw(a, 0xE8);
    a_abs(a, 0xEC, CELL_TAIL); /* CPX abs tail */
    a_branch(a, 0xD0, L_TAILFILL, base);
    a_lbl(a, L_DONE, base);
    a_raw(a, 0x60); /* RTS */
    return a_finish(a);
}

/* Emit one CRC inner loop body (loads from `page` + X). */
static void emit_crc_inner(asmt *a, uint16_t base, uint16_t page, int label_loop)
{
    a_abs(a, 0xBD, page); /* LDA page,X */
    a_abs(a, 0x4D, CELL_CRC); /* EOR crc0 */
    a_raw(a, 0xA8); /* TAY */
    a_abs(a, 0xB9, CRC_T0); /* LDA T0,Y */
    a_abs(a, 0x4D, CELL_CRC + 1u); /* EOR crc1 */
    a_abs(a, 0x8D, CELL_CRC); /* STA crc0 */
    a_abs(a, 0xB9, CRC_T1);
    a_abs(a, 0x4D, CELL_CRC + 2u);
    a_abs(a, 0x8D, CELL_CRC + 1u);
    a_abs(a, 0xB9, CRC_T2);
    a_abs(a, 0x4D, CELL_CRC + 3u);
    a_abs(a, 0x8D, CELL_CRC + 2u);
    a_abs(a, 0xB9, CRC_T3);
    a_abs(a, 0x8D, CELL_CRC + 3u);
    a_raw(a, 0xE8); /* INX */
    a_branch(a, 0xD0, label_loop, base); /* BNE page loop */
}

static int emit_native_crc(asmt *a, uint16_t base)
{
    a_init(a);
    /* initial CRC state = 0xFFFFFFFF (little-endian) */
    a_imm(a, 0xA9, 0xFF);
    a_abs(a, 0x8D, CELL_CRC);
    a_abs(a, 0x8D, CELL_CRC + 1u);
    a_abs(a, 0x8D, CELL_CRC + 2u);
    a_abs(a, 0x8D, CELL_CRC + 3u);
    a_imm(a, 0xA9, 0x00);
    a_abs(a, 0x8D, CELL_BLKCNT);
    a_lbl(a, L_BLOCK, base);
    /* Refill the same $4000..$41FF buffer with this block's pattern. */
    a_abs(a, 0xAC, CELL_BLKCNT); /* LDY blkcnt */
    a_abs(a, 0xB9, SEED_TAB); /* LDA seedtab,Y */
    a_imm(a, 0xA2, 0x00);
    a_lbl(a, L_PG1, base);
    a_abs(a, 0x9D, DEST_BASE);
    a_raw(a, 0x18);
    a_imm(a, 0x69, 37);
    a_raw(a, 0xE8);
    a_branch(a, 0xD0, L_PG1, base);
    a_imm(a, 0xA2, 0x00);
    a_lbl(a, L_PG2, base);
    a_abs(a, 0x9D, DEST_BASE + 0x100u);
    a_raw(a, 0x18);
    a_imm(a, 0x69, 37);
    a_raw(a, 0xE8);
    a_branch(a, 0xD0, L_PG2, base);
    /* Table CRC over the freshly filled 512-byte block. */
    a_imm(a, 0xA2, 0x00);
    a_lbl(a, L_CRC1, base);
    emit_crc_inner(a, base, DEST_BASE, L_CRC1);
    a_imm(a, 0xA2, 0x00);
    a_lbl(a, L_CRC2, base);
    emit_crc_inner(a, base, DEST_BASE + 0x100u, L_CRC2);
    a_abs(a, 0xEE, CELL_BLKCNT); /* INC abs */
    a_abs(a, 0xAD, CELL_BLKCNT); /* LDA blkcnt */
    a_abs(a, 0xCD, CELL_BLOCKS); /* CMP abs blocks */
    a_branch(a, 0xF0, L_TAILCHECK, base); /* BEQ tailcheck */
    a_absl(a, 0x4C, L_BLOCK, 0, base); /* JMP block (long body) */
    a_lbl(a, L_TAILCHECK, base);
    /* tail loop: fill + CRC the partial last block (Y = blocks) */
    a_abs(a, 0xAD, CELL_TAIL);
    a_branch(a, 0xF0, L_DONE, base);
    a_abs(a, 0xAC, CELL_BLKCNT); /* LDY blkcnt (== full blocks) */
    a_abs(a, 0xB9, SEED_TAB); /* LDA seedtab,Y */
    a_imm(a, 0xA2, 0x00);
    a_lbl(a, L_TAILFILL, base);
    a_abs(a, 0x9D, DEST_BASE);
    a_raw(a, 0x18);
    a_imm(a, 0x69, 37);
    a_raw(a, 0xE8);
    a_abs(a, 0xEC, CELL_TAIL); /* CPX abs tail */
    a_branch(a, 0xD0, L_TAILFILL, base);
    a_imm(a, 0xA2, 0x00);
    a_lbl(a, L_TAILCRC, base);
    a_abs(a, 0xBD, DEST_BASE); /* LDA $4000,X */
    a_abs(a, 0x4D, CELL_CRC);
    a_raw(a, 0xA8);
    a_abs(a, 0xB9, CRC_T0);
    a_abs(a, 0x4D, CELL_CRC + 1u);
    a_abs(a, 0x8D, CELL_CRC);
    a_abs(a, 0xB9, CRC_T1);
    a_abs(a, 0x4D, CELL_CRC + 2u);
    a_abs(a, 0x8D, CELL_CRC + 1u);
    a_abs(a, 0xB9, CRC_T2);
    a_abs(a, 0x4D, CELL_CRC + 3u);
    a_abs(a, 0x8D, CELL_CRC + 2u);
    a_abs(a, 0xB9, CRC_T3);
    a_abs(a, 0x8D, CELL_CRC + 3u);
    a_raw(a, 0xE8);
    a_abs(a, 0xEC, CELL_TAIL);
    a_branch(a, 0xD0, L_TAILCRC, base);
    a_lbl(a, L_DONE, base);
    /* final xor 0xFFFFFFFF */
    {
        int k;
        for (k = 0; k < 4; k++) {
            a_abs(a, 0xAD, (uint16_t)(CELL_CRC + (uint16_t)k));
            a_imm(a, 0x49, 0xFF);
            a_abs(a, 0x8D, (uint16_t)(CELL_CRC + (uint16_t)k));
        }
    }
    a_raw(a, 0x60);
    return a_finish(a);
}

static void build_stub(uint8_t image[0x400], uint16_t entry)
{
    uint8_t *q = image + 0x200u;
    memcpy(q, PROLOGUE, sizeof(PROLOGUE));
    q[6] = 0x20; /* JSR entry */
    q[7] = (uint8_t)(entry & 0xFFu);
    q[8] = (uint8_t)(entry >> 8);
    q[9] = 0x4C; /* JMP HALT_PC */
    q[10] = (uint8_t)(HALT_PC & 0xFFu);
    q[11] = (uint8_t)(HALT_PC >> 8);
    image[0x210] = 0x4C;
    image[0x211] = (uint8_t)(HALT_PC & 0xFFu);
    image[0x212] = (uint8_t)(HALT_PC >> 8);
}

static void load_tables(void)
{
    uint32_t b;
    uint32_t k;
    for (k = 0u; k < 129u; k++) {
        B.main_ram[SEED_TAB + k] = (uint8_t)(3u + k * 11u);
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

static long run_case(int native, uint32_t total_len, uint64_t *cycles_out,
                     uint32_t *crc_out)
{
    asmt as;
    uint8_t image[0x400];
    uint32_t full = total_len / BLK;
    uint32_t tail = total_len % BLK;
    int rc;

    if (native) {
        rc = emit_native_crc(&as, CODE_BASE);
    } else {
        rc = emit_null_fill(&as, CODE_BASE);
    }
    if (rc != 0) {
        return -1;
    }
    memset(image, 0, sizeof(image));
    memcpy(image, as.buf, as.len);
    build_stub(image, CODE_BASE);

    bh_default_dev = NULL;
    mem_init();
    load_tables();
    B.main_ram[CELL_BLOCKS] = (uint8_t)full;
    B.main_ram[CELL_TAIL] = (uint8_t)tail;
    B.main_ram[CELL_BLKCNT] = 0u;
    B.main_ram[CELL_CRC] = 0xFFu;
    B.main_ram[CELL_CRC + 1u] = 0xFFu;
    B.main_ram[CELL_CRC + 2u] = 0xFFu;
    B.main_ram[CELL_CRC + 3u] = 0xFFu;
    memset(&B.main_ram[DEST_BASE], 0, BLK);

    *cycles_out = run_image_instcycles(image, CODE_BASE, 0x320u, STUB_PC,
                                       HALT_PC);
    if (*cycles_out == 0xFFFFFFFFFFFFFFFFull) {
        return -1;
    }
    {
        uint32_t crc = (uint32_t)B.main_ram[CELL_CRC] |
                       ((uint32_t)B.main_ram[CELL_CRC + 1u] << 8) |
                       ((uint32_t)B.main_ram[CELL_CRC + 2u] << 16) |
                       ((uint32_t)B.main_ram[CELL_CRC + 3u] << 24);
        uint32_t last_block = (tail != 0u) ? full : (full - 1u);
        uint32_t last_len = (tail != 0u) ? tail : BLK;
        uint32_t i;
        if (crc_out != NULL) {
            *crc_out = crc;
        }
        /* Verify the final buffer contains the exact expected pattern. */
        for (i = 0u; i < last_len; i++) {
            if (B.main_ram[DEST_BASE + i] != pattern_byte(last_block, i)) {
                fprintf(stderr, "bench_chained_cpu: buffer mismatch at %u "
                        "got=%02x want=%02x cycles=%llu m4000=%02x "
                        "m4100=%02x aux4000=%02x bad=%u s80=%u\n",
                        (unsigned)i, B.main_ram[DEST_BASE + i],
                        pattern_byte(last_block, i),
                        (unsigned long long)*cycles_out,
                        B.main_ram[0x4000], B.main_ram[0x4100],
                        B.aux_ram[0x4000], B.bad_access,
                        B.store80_on_during_data);
                return -1;
            }
        }
    }
    return 0;
}

int main(void)
{
    static const uint32_t sizes[3] = { 32u * BLK, 128u * BLK,
                                       32u * BLK + 63u };
    static const char *names[3] = { "16k", "64k", "16447" };
    int i;

    ref_tab_init();
    for (i = 0; i < 3; i++) {
        uint64_t null_cyc = 0u;
        uint64_t native_cyc = 0u;
        uint32_t native_crc = 0u;
        uint32_t oracle = ref_stream_crc(sizes[i]);

        if (run_case(0, sizes[i], &null_cyc, NULL) != 0 ||
            run_case(1, sizes[i], &native_cyc, &native_crc) != 0) {
            fprintf(stderr, "bench_chained_cpu: run failed\n");
            return 1;
        }
        if (native_crc != oracle) {
            fprintf(stderr, "bench_chained_cpu: crc mismatch %s "
                    "got=%08x want=%08x\n", names[i], native_crc, oracle);
            return 1;
        }
        printf("CPU_BENCH %s bytes=%u blocks=%u tail=%u "
               "null_cycles=%llu native_cycles=%llu crc=%08x\n",
               names[i], sizes[i],
               (unsigned)(sizes[i] / BLK), (unsigned)(sizes[i] % BLK),
               (unsigned long long)null_cyc,
               (unsigned long long)native_cyc, native_crc);
    }
    printf("bench_chained_cpu: PASS\n");
    return 0;
}
