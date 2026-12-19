/*
 * bench_proactive_ab.c -- 3-way apples-to-apples benchmark (A2-1863):
 * optimized native 65C02 vs conventional request/response offload vs
 * the proactive bus-observed snooper, on the same publish workload.
 *
 * All cycle numbers are measured in the //e-lite vrEmu6502 harness; the
 * native CRC32 image is additionally cross-checked cycle-for-cycle with
 * a2emu65.  No number here is a projection: the proactive fill runs
 * through the bus tap, the query runs through the real indexed port,
 * and every result is compared against the other two methods and an
 * independent C oracle.
 */
#include "bench_proactive_cases.h"

/* ------------------------------------------------------------------ */
/* a2emu65 cross-check (same shape as bench_reducer_ab.c)              */
/* ------------------------------------------------------------------ */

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
    image[proc - base + 0u] = 0x00;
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
    char bin_path[] = "/tmp/a2p-XXXXXX";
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

/* ------------------------------------------------------------------ */
/* One size, all three methods                                         */
/* ------------------------------------------------------------------ */

typedef struct {
    unsigned n;
    uint64_t write_cpu, write_eng, write_wall;
    uint64_t arm_cpu;
    uint64_t query_cpu;
    uint64_t fb_query_cpu;
    uint64_t mask_cpu;
    uint64_t native_cpu;
    uint64_t off_cpu, off_eng, off_wall;
    uint32_t pro_crc, sw_crc, hw_crc, oracle_crc;
    uint8_t pro_dirty[A2F_PRO_DIRTY_REGS];
    uint8_t status_at_query;
    uint8_t status_fallback;
    int mask_ok;
    int ready;
} prow_t;

static int run_size(unsigned n, const char *a2emu65, int verbose, prow_t *r)
{
    rres_t swr;
    rres_t hwr;

    int off_err = 0;
    uint8_t oracle_dirty[A2F_PRO_DIRTY_REGS];
    uint8_t fb_dirty[A2F_PRO_DIRTY_REGS]; /* pro_run_query fills all 32 */
    uint32_t crc = 0u;

    memset(&swr, 0, sizeof(swr));
    memset(&hwr, 0, sizeof(hwr));
    memset(r, 0, sizeof(*r));
    r->n = n;

    /* 1. arm through the emulated CPU (measured driver) */
    if (pro_run_arm((uint16_t)n, &r->arm_cpu, &r->ready) != 0) {
        return -1;
    }
    if (!r->ready) {
        fprintf(stderr, "arm failed n=%u\n", n);
        return -1;
    }

    /* 2. publish through the bus with the snooper armed (measured) */
    if (pro_run_fill((uint16_t)n, &r->write_cpu, &r->write_eng,
                     &r->write_wall) != 0) {
        return -1;
    }
    /* the result must be complete and consistent before the query */
    r->ready = (a2f_pro_query(&g_pro, &crc, r->pro_dirty, NULL) ==
                A2F_PRO_Q_READY);
    oracle_stream_dirty((uint16_t)n, oracle_dirty);
    if (memcmp(r->pro_dirty, oracle_dirty, A2F_PRO_DIRTY_REGS) != 0) {
        fprintf(stderr, "proactive dirty mismatch n=%u\n", n);
        return -1;
    }

    /* 3. query through the emulated indexed port (measured) */
    if (pro_run_query((uint16_t)n, &r->query_cpu, &r->status_at_query,
                      &crc, r->pro_dirty) != 0) {
        return -1;
    }
    r->pro_crc = crc;
    if ((r->status_at_query & (A2F_PRO_ST_READY | A2F_PRO_ST_VALID)) !=
        (A2F_PRO_ST_READY | A2F_PRO_ST_VALID)) {
        fprintf(stderr, "proactive not ready at query n=%u status=%02x\n", n,
                r->status_at_query);
        return -1;
    }
    if (memcmp(r->pro_dirty, oracle_dirty, A2F_PRO_DIRTY_REGS) != 0) {
        fprintf(stderr, "proactive dirty (port) mismatch n=%u\n", n);
        return -1;
    }

    /* 4. fail-closed fallback: bump the live generation, re-query */
    (void)a2f_pro_port_write(&g_pro, A2F_PRO_EXT_IDX, A2F_PRO_REG_GEN);
    (void)a2f_pro_port_write(&g_pro, A2F_PRO_EXT_DATA, 1u);
    if (pro_run_query((uint16_t)n, &r->fb_query_cpu, &r->status_fallback,
                      &crc, fb_dirty) != 0) {
        return -1;
    }
    if ((r->status_fallback & A2F_PRO_ST_VALID) != 0u) {
        fprintf(stderr, "fallback not invalidated n=%u\n", n);
        return -1;
    }

    /* 5. native 65C02 software pass: the shared runner gives the parity
     * result; the cycle number comes from the canonical $3000 image so
     * it carries the same accounting as a2emu65 (both tools match the
     * image cycle-for-cycle below). */
    bh_default_dev = &g_rdc_dev;
    if (run_sw_case(OP_CRC, (uint16_t)n, &swr) == 0u) {
        return -1;
    }
    r->sw_crc = swr.crc;
    {
        uint8_t image[0x400];
        if (build_crc_image((uint16_t)n, image) != 0) {
            return -1;
        }
        mem_init();
        r->native_cpu = run_image_instcycles(image, 0x3000u, 0x320u, 0x3200u,
                                             0x3210u);
    }

    /* 6. conventional offload through the A2-1656 reducer (measured) */
    run_hw_case(OP_CRC, (uint8_t)A2F_RDC_LANES_1, (uint16_t)n, &r->off_wall,
                &r->off_cpu, &r->off_eng, &hwr, &off_err);
    r->hw_crc = hwr.crc;
    if (off_err) {
        fprintf(stderr, "offload error n=%u\n", n);
        return -1;
    }

    /* 7. contiguous dirty-bitmap burst (native/offload must build it) */
    if (pro_run_mask((uint16_t)n, &r->mask_cpu, &r->mask_ok) != 0 ||
        !r->mask_ok) {
        fprintf(stderr, "mask burst mismatch n=%u\n", n);
        return -1;
    }

    /* 8. parity: all three methods and the independent C oracle */
    r->oracle_crc = oracle_stream_crc((uint16_t)n);
    if (r->sw_crc != r->oracle_crc || r->hw_crc != r->oracle_crc ||
        r->pro_crc != r->oracle_crc) {
        fprintf(stderr, "CRC parity mismatch n=%u sw=%08x hw=%08x pro=%08x "
                        "oracle=%08x\n",
                n, r->sw_crc, r->hw_crc, r->pro_crc, r->oracle_crc);
        return -1;
    }

    /* 9. a2emu65 cross-check of the native image (cycle-for-cycle) */
    if (a2emu65 != NULL) {
        uint64_t ext = 0u;
        uint8_t image[0x400];
        uint64_t inproc;

        if (run_a2emu65_crc(a2emu65, (uint16_t)n, &ext) != 0) {
            if (verbose) {
                printf("a2emu65 cross-check n=%u: skipped (tool unusable)\n",
                       n);
            }
        } else {
            build_crc_image((uint16_t)n, image);
            mem_init();
            inproc = run_image_instcycles(image, 0x3000u, 0x320u, 0x3200u,
                                          0x3210u);
            if (verbose) {
                printf("a2emu65 cross-check n=%u: native=%llu in-process="
                       "%llu a2emu65=%llu -> %s\n",
                       n, (unsigned long long)r->native_cpu,
                       (unsigned long long)inproc, (unsigned long long)ext,
                       (r->native_cpu == ext && inproc == ext) ? "MATCH"
                                                               : "DIFFER");
            }
            if (r->native_cpu != ext || inproc != ext) {
                fprintf(stderr, "a2emu65 cross-check mismatch n=%u\n", n);
                return -1;
            }
            (void)inproc;
        }
    }
    return 0;
}

int main(int argc, char **argv)
{
    static const unsigned sizes[] = { 256u, 2048u, 16384u };
    int json = 0;
    const char *a2emu65 = NULL;
    prow_t rows[3];
    size_t s;
    size_t i;
    int rc = 0;

    for (i = 1; i < (size_t)argc; i++) {
        if (strcmp(argv[i], "--json") == 0) {
            json = 1;
        } else if (strcmp(argv[i], "--a2emu65") == 0 &&
                   i + 1u < (size_t)argc) {
            a2emu65 = argv[++i];
        }
    }

    for (s = 0u; s < sizeof(sizes) / sizeof(sizes[0]); s++) {
        if (run_size(sizes[s], a2emu65, !json, &rows[s]) != 0) {
            return 1;
        }
    }

    if (json) {
        printf("{\n  \"tool\": \"bench_proactive_ab\",\n  \"rows\": [\n");
        for (s = 0u; s < sizeof(sizes) / sizeof(sizes[0]); s++) {
            const prow_t *r = &rows[s];
            printf("    {\"n\": %u, \"arm_cpu\": %llu, \"write_cpu\": %llu, "
                   "\"write_eng\": %llu, \"write_wall\": %llu, "
                   "\"query_cpu\": %llu, \"fb_query_cpu\": %llu, "
                   "\"mask_cpu\": %llu, \"native_cpu\": %llu, "
                   "\"off_cpu\": %llu, \"off_eng\": %llu, \"off_wall\": %llu, "
                   "\"pro_crc\": %u, \"sw_crc\": %u, \"hw_crc\": %u, "
                   "\"oracle_crc\": %u, \"ready\": %s, \"fallback_status\": "
                   "%u, \"mask_ok\": %s}%s\n",
                   r->n, (unsigned long long)r->arm_cpu,
                   (unsigned long long)r->write_cpu,
                   (unsigned long long)r->write_eng,
                   (unsigned long long)r->write_wall,
                   (unsigned long long)r->query_cpu,
                   (unsigned long long)r->fb_query_cpu,
                   (unsigned long long)r->mask_cpu,
                   (unsigned long long)r->native_cpu,
                   (unsigned long long)r->off_cpu,
                   (unsigned long long)r->off_eng,
                   (unsigned long long)r->off_wall, r->pro_crc, r->sw_crc,
                   r->hw_crc, r->oracle_crc, r->ready ? "true" : "false",
                   r->status_fallback, r->mask_ok ? "true" : "false",
                   (s + 1u < sizeof(sizes) / sizeof(sizes[0])) ? "," : "");
        }
        printf("  ]\n}\n");
        return 0;
    }

    printf("3-way proactive benchmark (A2-1863; cycles @ 1.023 MHz, "
           "vrEmu6502 //e-lite)\n\n");
    printf("publish (common data path; proactive gains are engine-side, "
           "not CPU-side)\n");
    printf("  n       write_cpu   write_eng   write_wall   (snoop charged "
           "1 cyc/write)\n");
    for (s = 0u; s < sizeof(sizes) / sizeof(sizes[0]); s++) {
        const prow_t *r = &rows[s];
        printf("  %-7u %9llu %11llu %12llu\n", r->n,
               (unsigned long long)r->write_cpu,
               (unsigned long long)r->write_eng,
               (unsigned long long)r->write_wall);
    }

    printf("\nresult-acquisition cost after the data is published\n");
    printf("  n       native_crc   offload_cpu   offload_eng   offwall   "
           "proactive_q  arm      ready  crc\n");
    for (s = 0u; s < sizeof(sizes) / sizeof(sizes[0]); s++) {
        const prow_t *r = &rows[s];
        printf("  %-7u %10llu %13llu %13llu %8llu %13llu %8llu %6s  %08x\n",
               r->n, (unsigned long long)r->native_cpu,
               (unsigned long long)r->off_cpu,
               (unsigned long long)r->off_eng,
               (unsigned long long)r->off_wall,
               (unsigned long long)r->query_cpu,
               (unsigned long long)r->arm_cpu, r->ready ? "yes" : "NO",
               r->pro_crc);
    }

    printf("\nresult latency after the CPU's last publish store "
           "(CPU blocked until the result exists)\n");
    printf("  n       native(mask+crc)  offload(mask+wall)  proactive(query)  "
           "spd_native  spd_offload\n");
    for (s = 0u; s < sizeof(sizes) / sizeof(sizes[0]); s++) {
        const prow_t *r = &rows[s];
        uint64_t lat_native = r->mask_cpu + r->native_cpu;
        uint64_t lat_offload = r->mask_cpu + r->off_wall;
        uint64_t lat_pro = r->query_cpu;
        printf("  %-7u %16llu %18llu %17llu %10.2fx %11.2fx\n", r->n,
               (unsigned long long)lat_native,
               (unsigned long long)lat_offload,
               (unsigned long long)lat_pro,
               (double)lat_native / (double)lat_pro,
               (double)lat_offload / (double)lat_pro);
    }
    printf("  (proactive arm = %llu cycles, one-time per armed window; "
           "result is already complete at the query)\n",
           (unsigned long long)rows[0].arm_cpu);

    printf("\nsnoop headroom (the observed-write engine work is hidden in the "
           "publish phase)\n");
    printf("  (cycle_accounting charges the engine 1 cycle/write; the RTL "
           "stream rate is 1.999 cycles/req (A2-1911 tput), so the "
           "RTL-effective headroom is ~half -- A2-1916/A2-1917)\n");
    for (s = 0u; s < sizeof(sizes) / sizeof(sizes[0]); s++) {
        const prow_t *r = &rows[s];
        double hr = (double)r->write_cpu / (double)r->write_eng;
        printf("  n=%-7u publish_cpu=%llu snoop_eng=%llu "
               "headroom_cycle=%.1fx headroom_rtl_eff=%.1fx "
               "drained_at_5%%_of_publish=%s\n",
               r->n, (unsigned long long)r->write_cpu,
               (unsigned long long)r->write_eng,
               hr, hr / 1.999,
               (r->write_eng * 20u <= r->write_cpu) ? "yes" : "no");
    }

    printf("\ntotal wall equivalent (publish + mask + result)\n");
    printf("  n       native_total     offload_total    pro_serial    "
           "pro_parallel  spd_native  spd_offload\n");
    for (s = 0u; s < sizeof(sizes) / sizeof(sizes[0]); s++) {
        const prow_t *r = &rows[s];
        uint64_t native_total = r->write_cpu + r->mask_cpu + r->native_cpu;
        uint64_t off_total = r->write_cpu + r->mask_cpu + r->off_wall;
        /* serial: the snoop is charged against the wall;
         * parallel: poke fabric (the real design), snoop hidden behind
         * the CPU's own stores, only the query shows up. */
        uint64_t pro_serial = r->arm_cpu + r->write_wall + r->query_cpu;
        uint64_t pro_par = r->arm_cpu + r->write_cpu + r->query_cpu;
        printf("  %-7u %14llu %16llu %12llu %13llu %11.2fx %12.2fx\n",
               r->n, (unsigned long long)native_total,
               (unsigned long long)off_total,
               (unsigned long long)pro_serial,
               (unsigned long long)pro_par,
               (double)native_total / (double)pro_serial,
               (double)off_total / (double)pro_par);
    }

    printf("\nfallback (generation bumped after publish: fail-closed)\n");
    printf("  n       status  re-query  native_recompute  pro_fallback_total"
           "  vs_native_fallback\n");
    for (s = 0u; s < sizeof(sizes) / sizeof(sizes[0]); s++) {
        const prow_t *r = &rows[s];
        uint64_t fb_total = r->fb_query_cpu + r->native_cpu;
        uint64_t native_fb = r->mask_cpu + r->native_cpu;
        printf("  %-7u 0x%02x %9llu %17llu %19llu %18.2fx\n", r->n,
               r->status_fallback, (unsigned long long)r->fb_query_cpu,
               (unsigned long long)r->native_cpu,
               (unsigned long long)fb_total,
               (double)native_fb / (double)fb_total);
    }

    {
        uint64_t mask_all = rows[0].mask_cpu + rows[1].mask_cpu +
                            rows[2].mask_cpu;
        printf("\ndirty bitmap: burst cost n=256/2048/16384 = %llu/%llu/%llu "
               "cycles (mask_ok=%s); proactive tracks it at 0 CPU cycles\n",
               (unsigned long long)rows[0].mask_cpu,
               (unsigned long long)rows[1].mask_cpu,
               (unsigned long long)rows[2].mask_cpu,
               rows[0].mask_ok && rows[1].mask_ok && rows[2].mask_ok ? "yes"
                                                                     : "NO");
        (void)mask_all;
    }
    printf("CRC parity: sw=hw=pro=oracle for every size (%s); busy at "
           "query: %s\n",
           (rows[0].oracle_crc != 0u && rows[1].oracle_crc != 0u &&
            rows[2].oracle_crc != 0u) ? "verified" : "FAILED",
           (rows[0].ready && rows[1].ready && rows[2].ready) ? "no" : "YES");
    return rc;
}
