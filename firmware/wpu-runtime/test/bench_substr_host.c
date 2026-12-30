/* HOST benchmark helper for A2-3803 3-way substring-count demo.
 * Provides JSON rows for wpu-vm (dynamic module via runtime host model) and
 * native-rp2350 (benchmark-only WPU_RT_BENCH_NATIVE=1 C reference), plus
 * controls and an honest fuel-limit probe. Native-65c02 rows are produced by
 * test/bench_substr_3way.py using the pinned LLVM-MOS toolchain + a2emu65. */
#define _POSIX_C_SOURCE 200809L
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "wpu_mod.h"
#include "wpu_rt_host.h"
#include "wpu_substr_mod.h"
#include "wpu_substr_native.h"

#define INPUT_MAX 65536u

static uint64_t now_ns(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
        return 0u;
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static int hex_val(char ch)
{
    if (ch >= '0' && ch <= '9') return ch - '0';
    if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
    if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
    return -1;
}

static int parse_literal(const char *hex, uint8_t *lit, uint32_t *len)
{
    size_t n = strlen(hex);
    if (n == 0u || (n & 1u) != 0u || n / 2u > WPU_SUBSTR_MAX_LITERAL)
        return -1;
    for (size_t i = 0u; i < n / 2u; i++) {
        int hi = hex_val(hex[2u * i]);
        int lo = hex_val(hex[2u * i + 1u]);
        if (hi < 0 || lo < 0)
            return -1;
        lit[i] = (uint8_t)((hi << 4) | lo);
    }
    *len = (uint32_t)(n / 2u);
    return 0;
}

static int read_file(const char *path, uint8_t *buf, size_t cap, size_t *len)
{
    FILE *f = fopen(path, "rb");
    if (f == NULL)
        return -1;
    size_t n = fread(buf, 1, cap, f);
    if (ferror(f)) {
        fclose(f);
        return -1;
    }
    if (n == cap && fgetc(f) != EOF) {
        fclose(f);
        return -1;
    }
    fclose(f);
    *len = n;
    return 0;
}

static int write_file(const char *path, const uint8_t *buf, size_t len)
{
    FILE *f = fopen(path, "wb");
    if (f == NULL)
        return -1;
    size_t w = fwrite(buf, 1, len, f);
    int rc = fclose(f);
    return (w == len && rc == 0) ? 0 : -1;
}

static void print_hex(const uint8_t *buf, size_t n)
{
    for (size_t i = 0u; i < n; i++)
        printf("%02x", buf[i]);
}

static uint8_t g_arena[WPU_SUBSTR_MEM_CEILING];
static uint8_t g_image[WPU_SUBSTR_MOD_MAX];
static uint8_t g_input[INPUT_MAX];

typedef struct {
    int rc;
    uint32_t result;
    uint32_t out_len;
    uint8_t out[4];
    uint64_t steps;
    uint32_t fuel_used;
    uint32_t chunks;
} vm_run_t;

static void vm_stream_once(const uint8_t *image, size_t image_len,
                           const uint8_t *data, size_t n, size_t chunk,
                           uint32_t max_out, vm_run_t *res)
{
    wpu_rt_host_t ctx;
    memset(res, 0, sizeof(*res));
    wpu_rt_host_init(&ctx, g_arena, sizeof(g_arena));
    int rc = wpu_rt_host_load(&ctx, image, image_len);
    if (rc == 0)
        rc = wpu_rt_host_exec_begin(&ctx, WPU_SUBSTR_MODULE_ID, max_out);
    size_t off = 0u;
    while (rc == 0 && off < n) {
        size_t sz = n - off;
        if (sz > chunk)
            sz = chunk;
        rc = wpu_rt_host_exec_chunk(&ctx, data + off, sz);
        off += sz;
    }
    if (rc == 0)
        rc = wpu_rt_host_exec_end(&ctx);
    res->rc = rc;
    if (rc == 0) {
        res->result = ctx.result;
        res->out_len = ctx.out_len;
        memcpy(res->out, ctx.out_buf, sizeof(res->out));
        res->steps = ctx.session_steps;
        res->fuel_used = WPU_SUBSTR_FUEL_BUDGET - ctx.fuel_left;
        res->chunks = ctx.chunk_count;
    }
}

static int cmd_build_module(const char *lit_hex, const char *out_path)
{
    uint8_t lit[WPU_SUBSTR_MAX_LITERAL];
    uint32_t L = 0u;
    if (parse_literal(lit_hex, lit, &L) != 0) {
        fprintf(stderr, "bad literal\n");
        return 2;
    }
    uint16_t len = wpu_substr_build(lit, L, g_image, sizeof(g_image));
    if (len == 0u) {
        fprintf(stderr, "build failed\n");
        return 2;
    }
    int rc = wpu_verify(g_image, len);
    if (rc != WPU_OK) {
        fprintf(stderr, "verify failed rc=%d\n", rc);
        return 2;
    }
    if (write_file(out_path, g_image, len) != 0) {
        fprintf(stderr, "write failed\n");
        return 2;
    }
    wpu_header_t hdr;
    const uint8_t *code = NULL;
    if (wpu_parse_header(g_image, len, &hdr, &code) != WPU_OK)
        return 2;
    printf("{\"module_id\":\"0x%08lx\",\"image_bytes\":%u,\"code_len\":%lu,"
           "\"code_crc32\":\"0x%08lx\",\"captured_bytes\":%lu,"
           "\"mem_ceiling\":%lu,\"stack_ceiling\":%lu,\"fuel_budget\":%lu,"
           "\"caps\":\"0x%08lx\",\"import_count\":%lu,\"verify_rc\":%d,"
           "\"load_chunks\":%u,\"module_path\":\"%s\"}\n",
           (unsigned long)hdr.module_id, (unsigned)len,
           (unsigned long)hdr.code_len, (unsigned long)hdr.code_crc32,
           (unsigned long)(len - (64u + hdr.code_len)),
           (unsigned long)hdr.mem_ceiling, (unsigned long)hdr.stack_ceiling,
           (unsigned long)hdr.fuel_budget, (unsigned long)hdr.caps,
           (unsigned long)hdr.import_count, rc,
           (unsigned)((len + 4095u) / 4096u), out_path);
    (void)code;
    return 0;
}

static int cmd_run_vm(const char *lit_hex, const char *module_path,
                      const char *input_path, size_t chunk, int reps,
                      uint32_t max_out)
{
    uint8_t lit[WPU_SUBSTR_MAX_LITERAL];
    uint32_t L = 0u;
    size_t image_len = 0u, n = 0u;
    if (parse_literal(lit_hex, lit, &L) != 0 || reps < 1 ||
        chunk < 1u || chunk > WPU_RT_MAX_STREAM_CHUNK_BYTES ||
        max_out > 4u)
        return 2;
    if (read_file(module_path, g_image, sizeof(g_image), &image_len) != 0)
        return 2;
    if (read_file(input_path, g_input, sizeof(g_input), &n) != 0)
        return 2;
    int vrc = wpu_verify(g_image, image_len);
    if (vrc != WPU_OK) {
        fprintf(stderr, "module verify failed %d\n", vrc);
        return 2;
    }
    wpu_header_t hdr;
    if (wpu_parse_header(g_image, image_len, &hdr, NULL) != WPU_OK)
        return 2;

    uint64_t load_ns[64], exec_ns[64], steps[64];
    uint32_t fuel_used[64];
    uint32_t result = 0u, chunks = 0u, out_len = 0u;
    uint8_t out[4] = {0, 0, 0, 0};
    if (reps > 64)
        reps = 64;
    for (int r = 0; r < reps; r++) {
        wpu_rt_host_t ctx;
        uint64_t t0 = now_ns();
        wpu_rt_host_init(&ctx, g_arena, sizeof(g_arena));
        int rc = wpu_rt_host_load(&ctx, g_image, image_len);
        load_ns[r] = now_ns() - t0;
        if (rc != 0) {
            fprintf(stderr, "load failed rc=%d\n", rc);
            return 2;
        }
        t0 = now_ns();
        rc = wpu_rt_host_exec_begin(&ctx, WPU_SUBSTR_MODULE_ID, max_out);
        size_t off = 0u;
        while (rc == 0 && off < n) {
            size_t sz = n - off;
            if (sz > chunk)
                sz = chunk;
            rc = wpu_rt_host_exec_chunk(&ctx, g_input + off, sz);
            off += sz;
        }
        if (rc == 0)
            rc = wpu_rt_host_exec_end(&ctx);
        exec_ns[r] = now_ns() - t0;
        if (rc != 0) {
            fprintf(stderr, "exec failed rc=%d err=%u detail=%u\n", rc,
                    ctx.last_err, ctx.last_detail);
            return 2;
        }
        if (r == 0) {
            result = ctx.result;
            chunks = ctx.chunk_count;
            out_len = ctx.out_len;
            memcpy(out, ctx.out_buf, sizeof(out));
        } else if (ctx.result != result || ctx.out_len != out_len ||
                   memcmp(out, ctx.out_buf, (size_t)(out_len < sizeof(out) ? out_len : sizeof(out))) != 0 || out_len > sizeof(out)) {
            fprintf(stderr, "non-deterministic VM result\n");
            return 2;
        }
        steps[r] = ctx.session_steps;
        fuel_used[r] = WPU_SUBSTR_FUEL_BUDGET - ctx.fuel_left;
    }
    printf("{\"variant\":\"wpu-vm\",\"literal_hex\":\"%s\","
           "\"input_bytes\":%zu,\"chunk\":%zu,\"max_out\":%u,\"reps\":%d,"
           "\"module_bytes\":%zu,\"code_len\":%lu,\"load_chunks\":%u,"
           "\"load_ns\":[",
           lit_hex, n, chunk, max_out, reps, image_len,
           (unsigned long)hdr.code_len,
           (unsigned)((image_len + 4095u) / 4096u));
    for (int r = 0; r < reps; r++)
        printf("%s%llu", r ? "," : "", (unsigned long long)load_ns[r]);
    printf("],\"exec_ns\":[");
    for (int r = 0; r < reps; r++)
        printf("%s%llu", r ? "," : "", (unsigned long long)exec_ns[r]);
    printf("],\"steps\":[");
    for (int r = 0; r < reps; r++)
        printf("%s%llu", r ? "," : "", (unsigned long long)steps[r]);
    printf("],\"fuel_used\":[");
    for (int r = 0; r < reps; r++)
        printf("%s%u", r ? "," : "", fuel_used[r]);
    printf("],\"result\":%u,\"out_len\":%u,\"out_hex\":\"", result, out_len);
    print_hex(out, out_len < sizeof(out) ? out_len : sizeof(out));
    printf("\",\"chunks\":%u,\"verify_rc\":%d}\n", chunks, vrc);
    return 0;
}

static int cmd_run_native(const char *lit_hex, const char *input_path,
                          size_t chunk, int reps, uint32_t max_out)
{
    uint8_t lit[WPU_SUBSTR_MAX_LITERAL];
    uint32_t L = 0u;
    size_t n = 0u;
    if (parse_literal(lit_hex, lit, &L) != 0 || reps < 1 || chunk < 1u ||
        chunk > WPU_RT_MAX_STREAM_CHUNK_BYTES ||
        max_out > 4u)
        return 2;
    if (read_file(input_path, g_input, sizeof(g_input), &n) != 0)
        return 2;
    if (reps > 64)
        reps = 64;
    uint64_t exec_ns[64];
    uint32_t result = 0u, chunks = 0u, out_len = 0u;
    uint8_t out[4] = {0, 0, 0, 0};
    for (int r = 0; r < reps; r++) {
        wpu_substr_native_t s;
        uint64_t t0 = now_ns();
        if (wpu_substr_native_begin(&s, lit, L) != 0)
            return 2;
        uint32_t cc = 0u;
        size_t off = 0u;
        while (off < n) {
            size_t sz = n - off;
            if (sz > chunk)
                sz = chunk;
            wpu_substr_native_chunk(&s, g_input + off, sz);
            off += sz;
            cc++;
        }
        uint8_t nout[4] = {0, 0, 0, 0};
        uint32_t nr = wpu_substr_native_end(&s, nout, max_out);
        exec_ns[r] = now_ns() - t0;
        if (r == 0) {
            result = nr;
            out_len = max_out;
            memcpy(out, nout, sizeof(out));
            chunks = cc;
        } else if (nr != result || memcmp(out, nout, sizeof(out)) != 0) {
            fprintf(stderr, "non-deterministic native result\n");
            return 2;
        }
    }
    printf("{\"variant\":\"native-rp2350\",\"literal_hex\":\"%s\","
           "\"input_bytes\":%zu,\"chunk\":%zu,\"max_out\":%u,\"reps\":%d,"
           "\"module_bytes\":0,\"code_len\":0,\"load_chunks\":0,"
           "\"load_ns\":[",
           lit_hex, n, chunk, max_out, reps);
    for (int r = 0; r < reps; r++)
        printf("%s0", r ? "," : "");
    printf("],\"exec_ns\":[");
    for (int r = 0; r < reps; r++)
        printf("%s%llu", r ? "," : "", (unsigned long long)exec_ns[r]);
    printf("],\"steps\":[],\"fuel_used\":[],\"result\":%u,"
           "\"out_len\":%u,\"out_hex\":\"",
           result, out_len);
    print_hex(out, out_len < sizeof(out) ? out_len : sizeof(out));
    printf("\",\"chunks\":%u,\"verify_rc\":0,"
           "\"load_note\":\"compile-time embedded\"}\n", chunks);
    return 0;
}

static int cmd_controls(const char *lit_hex, const char *input_path)
{
    uint8_t lit[WPU_SUBSTR_MAX_LITERAL];
    uint32_t L = 0u;
    size_t n = 0u;
    if (parse_literal(lit_hex, lit, &L) != 0)
        return 2;
    if (read_file(input_path, g_input, sizeof(g_input), &n) != 0)
        return 2;
    wpu_substr_native_t s;
    uint8_t nout[4] = {0};
    if (wpu_substr_native_begin(&s, lit, L) != 0)
        return 2;
    size_t off = 0u;
    while (off < n) {
        size_t sz = n - off;
        if (sz > 512u)
            sz = 512u;
        wpu_substr_native_chunk(&s, g_input + off, sz);
        off += sz;
    }
    uint32_t nr = wpu_substr_native_end(&s, nout, 4u);

    wpu_rt_probe_model_t stock, old, rt, nooff;
    memset(&stock, 0, sizeof(stock));
    stock.offload_enabled = 1;
    old = stock;
    old.id0 = 0x57u; old.id1 = 0x50u; old.slot = 1u; old.caps = 0x1fu;
    rt = old;
    rt.caps = WPU_S1F_CAPS_RUNTIME;
    nooff = rt;
    nooff.offload_enabled = 0;
    int rs = wpu_rt_probe_route(&stock);
    int ro = wpu_rt_probe_route(&old);
    int rr = wpu_rt_probe_route(&rt);
    int rn = wpu_rt_probe_route(&nooff);
    printf("{\"controls\":true,\"literal_hex\":\"%s\",\"input_bytes\":%zu,"
           "\"info_signature\":\"0x%08lx\",\"info_abi_version\":\"0x%08lx\","
           "\"info_caps_runtime\":\"0x%02x\",\"info_values\":[",
           lit_hex, n,
           (unsigned long)wpu_rt_host_info(WPU_RT_INFO_SIGNATURE),
           (unsigned long)wpu_rt_host_info(WPU_RT_INFO_ABI_VERSION),
           (unsigned)WPU_S1F_CAPS_RUNTIME);
    for (uint32_t sel = 0u; sel < WPU_RT_INFO_SELECTOR_COUNT; sel++)
        printf("%s%lu", sel ? "," : "",
               (unsigned long)wpu_rt_host_info(sel));
    printf("],"
           "\"stock_route\":\"%s\",\"stock_writes\":%u,\"stock_leases\":%u,"
           "\"legacy_412f79da_caps\":\"0x%02x\","
           "\"legacy_412f79da_route\":\"%s\","
           "\"legacy_412f79da_writes\":%u,\"legacy_412f79da_leases\":%u,"
           "\"runtime_route\":\"%s\",\"runtime_probe_writes\":%u,"
           "\"no_offload_route\":\"%s\",\"no_offload_writes\":%u,"
           "\"no_offload_native_result\":%u,\"no_offload_out_hex\":\"",
           rs == WPU_RT_ROUTE_RUNTIME ? "RUNTIME" : "SW",
           stock.register_writes, stock.lease_creates,
           (unsigned)0x1fu,
           ro == WPU_RT_ROUTE_RUNTIME ? "RUNTIME" : "SW",
           old.register_writes, old.lease_creates,
           rr == WPU_RT_ROUTE_RUNTIME ? "RUNTIME" : "SW",
           rt.register_writes,
           rn == WPU_RT_ROUTE_RUNTIME ? "RUNTIME" : "SW",
           nooff.register_writes, nr);
    print_hex(nout, 4u);
    printf("\"}\n");
    return 0;
}

static int cmd_fuel_limit(const char *lit_hex, const char *input_path,
                          size_t chunk, uint32_t max_out)
{
    uint8_t lit[WPU_SUBSTR_MAX_LITERAL];
    uint32_t L = 0u;
    size_t n = 0u;
    if (parse_literal(lit_hex, lit, &L) != 0 || chunk < 1u ||
        chunk > WPU_RT_MAX_STREAM_CHUNK_BYTES || max_out > 4u)
        return 2;
    if (read_file(input_path, g_input, sizeof(g_input), &n) != 0)
        return 2;
    uint16_t image_len = wpu_substr_build(lit, L, g_image, sizeof(g_image));
    if (image_len == 0u || wpu_verify(g_image, image_len) != WPU_OK)
        return 2;
    vm_run_t full;
    vm_stream_once(g_image, image_len, g_input, n, chunk, max_out, &full);
    size_t max_ok = 0u;
    uint32_t max_fuel = 0u;
    uint64_t max_steps = 0u;
    uint32_t max_result = 0u;
    uint64_t next_steps = 0u;
    int next_rc = 0;
    next_rc = full.rc;
    if (full.rc == 0) {
        max_ok = n;
        max_fuel = full.fuel_used;
        max_steps = full.steps;
        max_result = full.result;
    } else {
        /* Binary search exact prefix lengths: fuel consumption is monotone
         * in input length for this streaming scanner. */
        size_t lo = 0u, hi = n; /* lo known OK, hi known FUEL */
        while (lo + 1u < hi) {
            size_t mid = lo + (hi - lo) / 2u;
            vm_run_t r;
            vm_stream_once(g_image, image_len, g_input, mid, chunk, max_out, &r);
            if (r.rc == 0) {
                lo = mid;
                max_fuel = r.fuel_used;
                max_steps = r.steps;
                max_result = r.result;
            } else {
                hi = mid;
            }
        }
        max_ok = lo;
        {
            vm_run_t r;
            vm_stream_once(g_image, image_len, g_input, max_ok + 1u, chunk,
                           max_out, &r);
            next_rc = r.rc;
            next_steps = r.steps;
        }
    }
    printf("{\"fuel_limit\":true,\"literal_hex\":\"%s\",\"input_bytes\":%zu,"
           "\"chunk\":%zu,\"max_out\":%u,\"full_ok\":%s,"
           "\"full_rc\":%d,\"full_fuel_used\":%u,\"full_steps\":%llu,"
           "\"max_complete_bytes\":%zu,\"max_complete_result\":%u,"
           "\"max_complete_fuel_used\":%u,\"max_complete_steps\":%llu,"
           "\"next_byte_rc\":%d,\"next_byte_steps\":%llu,"
           "\"fuel_budget\":%u}\n",
           lit_hex, n, chunk, max_out, full.rc == 0 ? "true" : "false",
           full.rc, full.fuel_used, (unsigned long long)full.steps,
           max_ok, max_result, max_fuel, (unsigned long long)max_steps,
           next_rc, (unsigned long long)next_steps,
           (unsigned)WPU_SUBSTR_FUEL_BUDGET);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr,
                "usage: bench_substr_host build-module <hex> <out.wpu>\n"
                "       bench_substr_host run-vm <hex> <module> <input> <chunk> <reps> [max_out]\n"
                "       bench_substr_host run-native <hex> <input> <chunk> <reps> [max_out]\n"
                "       bench_substr_host controls <hex> <input>\n"
                "       bench_substr_host fuel-limit <hex> <input> <chunk> [max_out]\n");
        return 2;
    }
    if (strcmp(argv[1], "build-module") == 0 && argc == 4)
        return cmd_build_module(argv[2], argv[3]);
    if (strcmp(argv[1], "run-vm") == 0 && (argc == 7 || argc == 8)) {
        uint32_t max_out = (argc == 8) ? (uint32_t)strtoul(argv[7], NULL, 10) : 4u;
        return cmd_run_vm(argv[2], argv[3], argv[4],
                          (size_t)strtoul(argv[5], NULL, 10),
                          (int)strtol(argv[6], NULL, 10), max_out);
    }
    if (strcmp(argv[1], "run-native") == 0 && (argc == 6 || argc == 7)) {
        uint32_t max_out = (argc == 7) ? (uint32_t)strtoul(argv[6], NULL, 10) : 4u;
        return cmd_run_native(argv[2], argv[3],
                              (size_t)strtoul(argv[4], NULL, 10),
                              (int)strtol(argv[5], NULL, 10), max_out);
    }
    if (strcmp(argv[1], "controls") == 0 && argc == 4)
        return cmd_controls(argv[2], argv[3]);
    if (strcmp(argv[1], "fuel-limit") == 0 && (argc == 5 || argc == 6)) {
        uint32_t max_out = (argc == 6) ? (uint32_t)strtoul(argv[5], NULL, 10) : 4u;
        return cmd_fuel_limit(argv[2], argv[3],
                              (size_t)strtoul(argv[4], NULL, 10), max_out);
    }
    fprintf(stderr, "bad arguments\n");
    return 2;
}
