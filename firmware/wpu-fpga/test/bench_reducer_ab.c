/*
 * bench_reducer_ab.c -- matched 65C02-vs-A2FPGA streaming-reducer A/B
 * benchmark (A2-1656).  The case engine lives in bench_reducer_cases.h;
 * this TU adds the reporting table, the break-even fits and the optional
 * a2emu65 cross-check.
 */
#include "bench_reducer_cases.h"

/* ------------------------------------------------------------------ */
/* a2emu65 cross-check (optional)                                      */
/* ------------------------------------------------------------------ */

/* The CRC routine has no data-dependent branches, so its cycle count is
 * comparable on any RAM contents. Blob: routine at $3000 with local cells,
 * loader at $3200, halt at $3210. */
static int build_crc_image(uint16_t n, uint8_t image[0x400])
{
    asmt as;
    uint16_t base = 0x3000u;
    uint16_t proc = 0x3100u;
    uint16_t pages = 0x3104u;
    uint16_t first = 0x3105u;
    uint16_t crc = 0x3108u;

    if (emit_crc32(&as, base, proc, pages, first, crc) != 0) {
        return -1;
    }
    memset(image, 0, 0x400u);
    memcpy(image, as.buf, as.len);
    image[proc - base + 0u] = 0x00; /* $4000 stream */
    image[proc - base + 1u] = 0x40;
    image[pages - base] = (uint8_t)(n >> 8);
    {
        uint8_t *q = image + 0x0200u;
        memcpy(q, PROLOGUE, sizeof(PROLOGUE));
        q[6] = 0xA0;
        q[7] = (uint8_t)(n & 0xFFu);
        q[8] = 0xA2;
        q[9] = 0x00;
        q[10] = 0x20;
        q[11] = (uint8_t)(base & 0xFFu);
        q[12] = (uint8_t)(base >> 8);
        q[13] = 0x4C;
        q[14] = 0x10u;
        q[15] = 0x32u;
        image[0x0210u] = 0x4C;
        image[0x0211u] = 0x10u;
        image[0x0212u] = 0x32u;
    }
    return 0;
}

static int run_a2emu65_crc(const char *tool, uint16_t n, uint64_t *cycles_out)
{
    uint8_t image[0x400];
    char bin_path[] = "/tmp/a2r-XXXXXX";
    char prof_path[80];
    char cmd[512];
    int fd;
    FILE *f;
    char buf[65536];
    size_t got;
    const char *p;

    if (build_crc_image(n, image) != 0) {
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

int main(int argc, char **argv)
{
    static const unsigned sizes[] = { 64u, 256u, 1024u, 4096u };
    static const unsigned lane_cfgs[] = { 1u, 2u, 4u };
    static const int ops[] = { OP_SUM, OP_FREQ, OP_LINES, OP_MINMAX, OP_CRC };
    int json = 0;
    const char *a2emu65 = NULL;
    int i;
    size_t o;
    size_t s;
    size_t l;

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--json") == 0) {
            json = 1;
        } else if (strcmp(argv[i], "--a2emu65") == 0 && i + 1 < argc) {
            a2emu65 = argv[++i];
        }
    }
    bh_default_dev = &g_rdc_dev;

    for (o = 0u; o < sizeof(ops) / sizeof(ops[0]); o++) {
        for (s = 0u; s < sizeof(sizes) / sizeof(sizes[0]); s++) {
            rres_t swr;
            uint64_t sw;
            load_stream((uint16_t)sizes[s]);
            sw = run_sw_case(ops[o], (uint16_t)sizes[s], &swr);
            for (l = 0u; l < sizeof(lane_cfgs) / sizeof(lane_cfgs[0]); l++) {
                uint64_t hw3[3];
                rres_t hwr;
                int err = 0;
                run_hw_case(ops[o], rdc_lanes_cfg(lane_cfgs[l]),
                            (uint16_t)sizes[s], &hw3[0], &hw3[1], &hw3[2],
                            &hwr, &err);
                add_row(op_name(ops[o]), sizes[s], lane_cfgs[l], sw, hw3, &swr,
                        &hwr, ops[o], err);
            }
        }
    }

    if (json) {
        printf("{\n  \"tool\": \"bench_reducer_ab\",\n  \"rows\": [\n");
        for (i = 0; i < nrows; i++) {
            printf("    {\"op\": \"%s\", \"n\": %u, \"lanes\": %u, "
                   "\"sw_cycles\": %llu, \"hw_wall\": %llu, \"hw_cpu\": %llu, "
                   "\"hw_engine\": %llu, \"ok\": %s}%s\n",
                   rows[i].op, rows[i].n, rows[i].lanes,
                   (unsigned long long)rows[i].sw,
                   (unsigned long long)rows[i].hw,
                   (unsigned long long)rows[i].hw_cpu,
                   (unsigned long long)rows[i].hw_eng,
                   rows[i].ok ? "true" : "false",
                   (i + 1 < nrows) ? "," : "");
        }
        printf("  ]\n}\n");
    } else {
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
    }

    for (i = 0; i < nrows; i++) {
        if (!rows[i].ok) {
            fprintf(stderr, "equivalence failure: %s n=%u lanes=%u\n",
                    rows[i].op, rows[i].n, rows[i].lanes);
            return 1;
        }
    }

    if (a2emu65 != NULL) {
        uint64_t ext = 0u;
        if (run_a2emu65_crc(a2emu65, 256u, &ext) == 0) {
            uint64_t inproc;
            uint8_t image[0x400];
            build_crc_image(256u, image);
            mem_init();
            inproc = run_image_instcycles(image, 0x3000u, 0x320u, 0x3200u,
                                          0x3210u);
            if (!json) {
                printf("a2emu65 cross-check: crc32 256 B same image, "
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
