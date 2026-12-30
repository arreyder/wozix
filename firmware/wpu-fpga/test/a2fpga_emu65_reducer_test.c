/*
 * a2fpga_emu65_reducer_test.c — A2-1679: deterministic vrEmu6502
 * cycle-accurate A/B *test* for the A2FPGA Proactive Streaming Reducer.
 *
 * The case engine is bench_reducer_cases.h (shared with
 * bench_reducer_ab.c): the same vrEmu6502 //e-lite harness, the same
 * deterministic 65C02 software routines (sum32, byte frequency / hist,
 * linecount / scan, minmax, byte-table CRC32) and the same reducer MMIO
 * driver.  This test is the gate form of the benchmark: for every op,
 * payload (64/512/4096 B) and lane count (1/2/4) it requires the hardware
 * and software results to be bit-for-bit equal, and prints the cycle table
 * plus the break-even fit the spec records.
 */
#include <stdio.h>
#include <string.h>

#include "bench_reducer_cases.h"

static const unsigned SIZES[] = { 64u, 512u, 4096u };
static const unsigned LANES[] = { 1u, 2u, 4u };
static const int OPS[] = { OP_SUM, OP_FREQ, OP_LINES, OP_MINMAX, OP_CRC };


/* ------------------------------------------------------------------ */
/* A2-1683: multi-window seeded CRC32 streaming                        */
/* ------------------------------------------------------------------ */

static int multi_failures;

static void test_crc_multi_window(void)
{
    static const struct {
        uint16_t total;
        uint16_t window;
        uint32_t zlib;
    } cases[] = {
        { 8192u, 4096u, 0xF8D456F3u },
        { 8192u, 2048u, 0xF8D456F3u },
        { 8192u, 2731u, 0xF8D456F3u }, /* unaligned tail */
        { 16384u, 4096u, 0x7865CBEFu },
    };
    size_t c;

    bh_default_dev = &g_rdc_dev;
    printf("\nmulti-window seeded CRC32 (A2-1683):\n");
    printf("total  window  windows  sw_cyc   hw_wall  hw_cpu  hw_eng  "
           "speedup  eq\n");
    for (c = 0u; c < sizeof(cases) / sizeof(cases[0]); c++) {
        rres_t swr;
        uint64_t sw = run_sw_case(OP_CRC, cases[c].total, &swr);
        uint64_t hw3[3];
        uint32_t hw_crc = 0u;
        int err = 0;
        int ok;
        run_hw_crc_multi(cases[c].total, cases[c].window, &hw3[0], &hw3[1],
                         &hw3[2], &hw_crc, &err);
        ok = !err && hw_crc == swr.crc && hw_crc == cases[c].zlib;
        if (!ok) {
            multi_failures++;
        }
        printf("%5u %7u %8u %8llu %9llu %7llu %7llu %7.2fx  %s\n",
               cases[c].total, cases[c].window,
               (unsigned)((cases[c].total + cases[c].window - 1u) /
                          cases[c].window),
               (unsigned long long)sw, (unsigned long long)hw3[0],
               (unsigned long long)hw3[1], (unsigned long long)hw3[2],
               hw3[0] ? (double)sw / (double)hw3[0] : 0.0,
               ok ? "yes" : "NO");
    }
}


/* ------------------------------------------------------------------ */
/* A2-1688: configurable-lane ADLER32 / dual CRC32+ADLER32 A/B          */
/* ------------------------------------------------------------------ */

static int lane_failures;

static void test_lanes_ab(void)
{
    static const struct {
        uint16_t n;
        uint32_t crc;
        uint32_t adler;
    } cases[] = {
        { 4096u, 0x994D9B11u, 0x1C22F73Du },
        { 8192u, 0xF8D456F3u, 0xE010EE88u },
    };
    size_t c;

    bh_default_dev = &g_rdc_dev;
    printf("\nconfigurable lanes (A2-1688):\n");
    printf("op          n     sw_cyc   hw_wall  hw_cpu  hw_eng  speedup  eq\n");
    for (c = 0u; c < sizeof(cases) / sizeof(cases[0]); c++) {
        rres_t swr;
        uint64_t sw = run_sw_case(OP_ADLER, cases[c].n, &swr);
        uint64_t hw3[3];
        rres_t hwr;
        int err = 0;
        int ok;
        run_hw_case(OP_ADLER, A2F_RDC_LANES_1, cases[c].n, &hw3[0], &hw3[1],
                    &hw3[2], &hwr, &err);
        ok = !err && hwr.adler == swr.adler && hwr.adler == cases[c].adler;
        if (!ok) {
            lane_failures++;
        }
        printf("%-10s %5u %8llu %9llu %7llu %7llu %7.2fx  %s\n", "adler32",
               cases[c].n, (unsigned long long)sw,
               (unsigned long long)hw3[0], (unsigned long long)hw3[1],
               (unsigned long long)hw3[2],
               hw3[0] ? (double)sw / (double)hw3[0] : 0.0,
               ok ? "yes" : "NO");
    }
    for (c = 0u; c < sizeof(cases) / sizeof(cases[0]); c++) {
        rres_t cr;
        rres_t ar;
        uint64_t sw_c = run_sw_case(OP_CRC, cases[c].n, &cr);
        uint64_t sw_a = run_sw_case(OP_ADLER, cases[c].n, &ar);
        uint64_t sw = sw_c + sw_a; /* two 65C02 passes */
        uint64_t hw3[3];
        uint32_t hw_crc = 0u;
        uint32_t hw_adler = 0u;
        int err = 0;
        int ok;
        run_hw_lanes(A2F_RDC_LANECFG(A2F_RDC_LANE_CRC32,
                                     A2F_RDC_LANE_ADLER32),
                     cases[c].n, &hw3[0], &hw3[1], &hw3[2], &hw_crc, &hw_adler,
                     &err);
        ok = !err && hw_crc == cr.crc && hw_adler == ar.adler &&
             hw_crc == cases[c].crc && hw_adler == cases[c].adler;
        if (!ok) {
            lane_failures++;
        }
        printf("%-10s %5u %8llu %9llu %7llu %7llu %7.2fx  %s\n",
               "dual c+a", cases[c].n, (unsigned long long)sw,
               (unsigned long long)hw3[0], (unsigned long long)hw3[1],
               (unsigned long long)hw3[2],
               hw3[0] ? (double)sw / (double)hw3[0] : 0.0,
               ok ? "yes" : "NO");
    }
}

int main(void)
{
    int failures = 0;
    int i;
    size_t o, s, l;

    bh_default_dev = &g_rdc_dev;

    for (o = 0u; o < sizeof(OPS) / sizeof(OPS[0]); o++) {
        for (s = 0u; s < sizeof(SIZES) / sizeof(SIZES[0]); s++) {
            rres_t swr;
            uint64_t sw;
            load_stream((uint16_t)SIZES[s]);
            sw = run_sw_case(OPS[o], (uint16_t)SIZES[s], &swr);
            if (sw == 0u) {
                fprintf(stderr, "sw case failed: %s n=%u\n",
                        op_name(OPS[o]), SIZES[s]);
                return 1;
            }
            for (l = 0u; l < sizeof(LANES) / sizeof(LANES[0]); l++) {
                uint64_t hw3[3];
                rres_t hwr;
                int err = 0;
                run_hw_case(OPS[o], rdc_lanes_cfg(LANES[l]),
                            (uint16_t)SIZES[s], &hw3[0], &hw3[1], &hw3[2],
                            &hwr, &err);
                add_row(op_name(OPS[o]), SIZES[s], LANES[l], sw, hw3, &swr,
                        &hwr, OPS[o], err);
            }
        }
    }

    printf("op         n     lanes   sw_cyc   hw_wall  hw_cpu  hw_eng  "
           "speedup  eq\n");
    for (i = 0; i < nrows; i++) {
        printf("%-10s %5u %5u %9llu %9llu %7llu %7llu %7.2fx  %s\n",
               rows[i].op, rows[i].n, rows[i].lanes,
               (unsigned long long)rows[i].sw,
               (unsigned long long)rows[i].hw,
               (unsigned long long)rows[i].hw_cpu,
               (unsigned long long)rows[i].hw_eng,
               rows[i].hw ? (double)rows[i].sw / (double)rows[i].hw : 0.0,
               rows[i].ok ? "yes" : "NO");
        if (!rows[i].ok) {
            failures++;
        }
    }

    print_break_even("sum32", 1u);
    print_break_even("sum32", 4u);
    print_break_even("freq", 1u);
    print_break_even("freq", 4u);
    print_break_even("linecount", 1u);
    print_break_even("linecount", 4u);
    print_break_even("minmax", 1u);
    print_break_even("minmax", 4u);
    print_break_even("crc32", 1u);

    test_crc_multi_window();
    failures += multi_failures;
    test_lanes_ab();
    failures += lane_failures;

    if (failures != 0) {
        fprintf(stderr, "a2fpga_emu65_reducer_test: FAIL (%d/%d rows)\n",
                failures, nrows);
        return 1;
    }
    printf("a2fpga_emu65_reducer_test: PASS (%d rows, %d sizes, %d lanes; "
           "multi-window CRC32 vs zlib)\n",
           nrows, (int)(sizeof(SIZES) / sizeof(SIZES[0])),
           (int)(sizeof(LANES) / sizeof(LANES[0])));
    return 0;
}
