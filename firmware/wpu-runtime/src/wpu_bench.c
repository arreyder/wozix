/*
 * wpu-bench — deterministic WPU module gas/wire budget harness (A2-1597).
 *
 * Runs the sum/xor/crc32 reference .wmod images across payload sizes
 * 64/256/1024/4096 through wpu_verify() + wpu_vm_run() and accounts the
 * WSP_SVC_MOD wire cost with an explicit frame model:
 *
 *   LOAD_BEGIN   payload 6 (module_id + total_len)     8+6+2 = 16 B
 *   LOAD_CHUNK   payload <= 250, image split in chunks 8+n+2 each
 *   LOAD_END     empty                                 8+0+2 = 10 B
 *   EXEC         payload = 8-byte header + input; a single wire frame
 *                carries at most 248 input bytes, so exec_fits marks
 *                whether in_len is protocol-legal and exec_frames is
 *                the ideal chunked count for larger sizes
 *   response     status/result frame                   8+4+2 = 14 B
 *
 * The reduction window is fixed by the reference module (mem[0..256)),
 * so results repeat across sizes; the sizes measure transport cost.
 * Payload pattern: mem[i] = i*7+1 for i < 256, zero elsewhere.
 *
 * `--smoke` runs the 64/256 sizes for all modules and prints a single
 * summary (used by `make test` / `test-asan`). `--json` emits one
 * deterministic JSON object per row. Zero dynamic allocation.
 */
#include <stdio.h>
#include <string.h>

#include "wpu_bsp.h"
#include "wpu_mod.h"
#include "wpu_refmod.h"

#define BENCH_FRAME_OVERHEAD 10u /* 8-byte header + 2-byte CRC */
#define BENCH_EXEC_IN_MAX 248u   /* WPU_PAYLOAD_MAX - exec header */
#define BENCH_LOAD_CHUNK_MAX 250u
#define BENCH_READ_MAX 248u      /* EXEC_READ data bytes per frame */
#define BENCH_OUT_MAX 4096u      /* staged output ceiling */

static const uint32_t g_sizes[5] = {64u, 256u, 512u, 1024u, 4096u};
static const uint32_t g_smoke_sizes[2] = {64u, 256u};

static uint8_t g_arena[WPU_MEM_MAX];
static uint8_t g_in[WPU_MEM_MAX];
static uint8_t g_img[WPU_REFMOD_MAX];

static void fill_window(uint32_t len)
{
    uint32_t i;
    memset(g_arena, 0, sizeof(g_arena));
    for (i = 0u; i < len; i++) {
        g_arena[i] = (uint8_t)(i * 7u + 1u);
    }
}

static void fill_input(uint32_t len)
{
    uint32_t i;
    memset(g_in, 0, sizeof(g_in));
    for (i = 0u; i < len; i++) {
        g_in[i] = (uint8_t)(i * 7u + 1u);
    }
}

static uint32_t expected_result(const wpu_refmod_t *ref, uint32_t len)
{
    uint32_t acc = 0u;
    uint32_t i;

    if (ref->host_id == WPU_HOST_CRC32) {
        return wpu_crc32(g_arena, len);
    }
    for (i = 0u; i < len; i++) {
        if (ref->host_id == WPU_HOST_XOR_FOLD) {
            acc ^= g_arena[i];
        } else {
            acc += g_arena[i];
        }
    }
    return acc;
}

static int run(int json, int smoke)
{
    const uint32_t *sizes = smoke ? g_smoke_sizes : g_sizes;
    uint32_t size_count = smoke ? 2u : 5u;
    uint32_t rows = 0u;
    size_t r;

    for (r = 0u; r < sizeof(wpu_refmods) / sizeof(wpu_refmods[0]); r++) {
        const wpu_refmod_t *ref = &wpu_refmods[r];
        uint16_t len = wpu_refmod_build(ref, g_img, sizeof(g_img));
        uint32_t expected;
        uint32_t s;

        if (len == 0u || wpu_verify(g_img, len) != WPU_OK) {
            fprintf(stderr, "wpu-bench: %s failed verification\n", ref->name);
            return 4;
        }
        fill_window(sizes[size_count - 1u]); /* large window for all rows */
        expected = 0u;

        for (s = 0u; s < size_count; s++) {
            uint32_t size = sizes[s];
            uint32_t load_chunks =
                (len + BENCH_LOAD_CHUNK_MAX - 1u) / BENCH_LOAD_CHUNK_MAX;
            uint32_t exec_fits = (size <= BENCH_EXEC_IN_MAX) ? 1u : 0u;
            uint32_t exec_frames =
                exec_fits ? 1u
                          : (size + BENCH_EXEC_IN_MAX - 1u) / BENCH_EXEC_IN_MAX;
            uint32_t load_bytes;
            uint32_t exec_bytes;
            uint32_t rsp_bytes = BENCH_FRAME_OVERHEAD + 4u;
            uint32_t wire_bytes;
            uint64_t steps;
            uint32_t fuel_used;
            wpu_vm_t vm;
            uint32_t result = 0u;
            int rc;

            /* BEGIN(6) + chunks(len) + END(0), each frame +10 overhead.
             *  -Oz of the payload is refilled up to `size` each row. */
            fill_window(size);
            expected = expected_result(ref, size);

            load_bytes = (BENCH_FRAME_OVERHEAD + 6u) +
                         (len + BENCH_FRAME_OVERHEAD * load_chunks) +
                         BENCH_FRAME_OVERHEAD;
            if (exec_fits) {
                exec_bytes = BENCH_FRAME_OVERHEAD + 8u + size;
            } else {
                exec_bytes = (BENCH_FRAME_OVERHEAD + 8u) +
                             (size + BENCH_FRAME_OVERHEAD * (exec_frames - 1u)) +
                             BENCH_FRAME_OVERHEAD;
            }
            wire_bytes = load_bytes + exec_bytes + rsp_bytes;

            memset(&vm, 0, sizeof(vm));
            rc = wpu_vm_run(g_img, len, g_arena, sizeof(g_arena), &vm, size,
                            &result);
            if (rc != WPU_OK) {
                fprintf(stderr, "wpu-bench: %s/%u exec failed (%d)\n",
                        ref->name, (unsigned)size, rc);
                return 4;
            }
            if (result != expected) {
                fprintf(stderr,
                        "wpu-bench: %s/%u result 0x%08lx != expected 0x%08lx\n",
                        ref->name, (unsigned)size, (unsigned long)result,
                        (unsigned long)expected);
                return 4;
            }
            steps = vm.steps;
            fuel_used = 100000u - vm.fuel_left;
            rows++;
            if (json) {
                printf("{\"module\":\"%s\",\"size\":%lu,\"image\":%u,"
                       "\"load_frames\":%u,\"load_bytes\":%lu,"
                       "\"exec_fits\":%u,\"exec_frames\":%u,"
                       "\"exec_bytes\":%lu,\"rsp_bytes\":%lu,"
                       "\"wire_bytes\":%lu,\"steps\":%llu,"
                       "\"fuel_used\":%u,\"result\":\"0x%08lx\"}\n",
                       ref->name, (unsigned long)size, (unsigned)len,
                       (unsigned)(load_chunks + 2u), (unsigned long)load_bytes,
                       (unsigned)exec_fits, (unsigned)exec_frames,
                       (unsigned long)exec_bytes, (unsigned long)rsp_bytes,
                       (unsigned long)wire_bytes,
                       (unsigned long long)steps, (unsigned)fuel_used,
                       (unsigned long)result);
            } else {
                printf("bench module=%s size=%lu image=%u load_frames=%u "
                       "load_bytes=%lu exec_fits=%u exec_frames=%u "
                       "exec_bytes=%lu rsp_bytes=%lu wire_bytes=%lu "
                       "steps=%llu fuel_used=%u result=0x%08lx\n",
                       ref->name, (unsigned long)size, (unsigned)len,
                       (unsigned)(load_chunks + 2u), (unsigned long)load_bytes,
                       (unsigned)exec_fits, (unsigned)exec_frames,
                       (unsigned long)exec_bytes, (unsigned long)rsp_bytes,
                       (unsigned long)wire_bytes,
                       (unsigned long long)steps, (unsigned)fuel_used,
                       (unsigned long)result);
            }
        }
    }
    if (smoke && !json) {
        printf("bench smoke: %u rows, verify+exec ok\n", (unsigned)rows);
    }
    return 0;
}

/* --- A2-1607 staged transforms (EXEC_BEGIN/CHUNK/END + EXEC_READ) ------ */

static uint32_t rle_pairs(const uint8_t *in, uint32_t n, uint8_t *out)
{
    uint32_t rp = 0u, wp = 0u;

    while (rp < n) {
        uint8_t byte = in[rp];
        uint32_t run = 1u;

        while (rp + run < n && in[rp + run] == byte && run < 255u)
            run++;
        out[wp++] = (uint8_t)run;
        out[wp++] = byte;
        rp += run;
    }
    return wp;
}

static int read_image(const char *path, uint8_t *buf, size_t cap, size_t *len)
{
    FILE *f = fopen(path, "rb");
    size_t n;

    if (f == NULL)
        return -1;
    n = fread(buf, 1, cap, f);
    (void)fclose(f);
    *len = n;
    return n == 0u ? -1 : 0;
}

/* One staged transform row: the image is executed over `in_len` staged
 * bytes with `max_out` declared, and the wire cost is accounted for the
 * real frame model (BEGIN + CHUNKs + END + response + READ frames). */
static int stream_row(int json, const char *name, const uint8_t *img,
                      uint16_t len, const uint8_t *input, uint32_t in_len,
                      uint32_t max_out, uint32_t expected_actual,
                      const uint8_t *expected_out)
{
    wpu_header_t hdr;
    const uint8_t *code = NULL;
    wpu_vm_t vm;
    uint32_t result = 0u;
    uint32_t actual, load_chunks, exec_chunks, read_frames, rsp_bytes;
    uint32_t load_bytes, exec_bytes, read_bytes, wire_bytes, overhead;
    uint64_t steps;
    uint32_t fuel_used;
    int rc;

    if (wpu_parse_header(img, len, &hdr, &code) != WPU_OK)
        return 4;
    memset(g_arena, 0, sizeof(g_arena));
    memcpy(g_arena, input, in_len);
    memset(&vm, 0, sizeof(vm));
    rc = wpu_vm_run(img, len, g_arena, sizeof(g_arena), &vm, in_len, &result);
    if (rc != WPU_OK) {
        fprintf(stderr, "wpu-bench: %s/%lu exec failed (%d)\n", name,
                (unsigned long)in_len, rc);
        return 4;
    }
    actual = (hdr.caps & WPU_CAP_OUT_LEN) != 0u ? result : max_out;
    if (actual != expected_actual) {
        fprintf(stderr, "wpu-bench: %s/%lu actual %lu != %lu\n", name,
                (unsigned long)in_len, (unsigned long)actual,
                (unsigned long)expected_actual);
        return 4;
    }
    if (expected_out != NULL && memcmp(g_arena, expected_out, actual) != 0) {
        fprintf(stderr, "wpu-bench: %s/%lu output mismatch\n", name,
                (unsigned long)in_len);
        return 4;
    }

    load_chunks = ((uint32_t)len + BENCH_LOAD_CHUNK_MAX - 1u) /
                  BENCH_LOAD_CHUNK_MAX;
    exec_chunks = (in_len + BENCH_LOAD_CHUNK_MAX - 1u) / BENCH_LOAD_CHUNK_MAX;
    read_frames = (actual + BENCH_READ_MAX - 1u) / BENCH_READ_MAX;
    load_bytes = (BENCH_FRAME_OVERHEAD + 6u) +
                 ((uint32_t)len + BENCH_FRAME_OVERHEAD * load_chunks) +
                 BENCH_FRAME_OVERHEAD;
    exec_bytes = (BENCH_FRAME_OVERHEAD + 8u) + in_len +
                 BENCH_FRAME_OVERHEAD * exec_chunks + BENCH_FRAME_OVERHEAD;
    rsp_bytes = (max_out <= BENCH_EXEC_IN_MAX)
                    ? BENCH_FRAME_OVERHEAD + 4u + actual
                    : BENCH_FRAME_OVERHEAD + 6u;
    read_bytes = (max_out <= BENCH_EXEC_IN_MAX)
                     ? 0u
                     : actual + BENCH_FRAME_OVERHEAD * read_frames;
    wire_bytes = load_bytes + exec_bytes + rsp_bytes + read_bytes;
    overhead = wire_bytes - in_len;
    steps = vm.steps;
    fuel_used = hdr.fuel_budget - vm.fuel_left;

    if (json) {
        printf("{\"module\":\"%s\",\"stream\":1,\"in_len\":%lu,"
               "\"max_out\":%lu,\"actual_out\":%lu,\"image\":%u,"
               "\"load_frames\":%u,\"exec_frames\":%u,"
               "\"read_frames\":%u,\"wire_bytes\":%lu,"
               "\"overhead_bytes\":%lu,\"steps\":%llu,"
               "\"fuel_used\":%u,\"result\":\"0x%08lx\"}\n",
               name, (unsigned long)in_len, (unsigned long)max_out,
               (unsigned long)actual, (unsigned)len,
               (unsigned)(load_chunks + 2u), (unsigned)exec_chunks,
               (unsigned)read_frames, (unsigned long)wire_bytes,
               (unsigned long)overhead, (unsigned long long)steps,
               (unsigned)fuel_used, (unsigned long)result);
    } else {
        printf("bench module=%s stream=1 in_len=%lu max_out=%lu "
               "actual_out=%lu image=%u load_frames=%u exec_frames=%u "
               "read_frames=%u wire_bytes=%lu overhead_bytes=%lu "
               "steps=%llu fuel_used=%u result=0x%08lx\n",
               name, (unsigned long)in_len, (unsigned long)max_out,
               (unsigned long)actual, (unsigned)len,
               (unsigned)(load_chunks + 2u), (unsigned)exec_chunks,
               (unsigned)read_frames, (unsigned long)wire_bytes,
               (unsigned long)overhead, (unsigned long long)steps,
               (unsigned)fuel_used, (unsigned long)result);
    }
    return 0;
}

static int run_stream(int json, int smoke, const char *wldir)
{
    static const uint32_t sizes[3] = {252u, 1024u, 4096u};
    static const uint32_t smoke_sizes[2] = {252u, 1024u};
    const uint32_t *use = smoke ? smoke_sizes : sizes;
    uint32_t count = smoke ? 2u : 3u;
    uint32_t rows = 0u;
    size_t r;
    uint32_t s;

    for (r = 0u; r < sizeof(wpu_refmods) / sizeof(wpu_refmods[0]); r++) {
        const wpu_refmod_t *ref = &wpu_refmods[r];
        uint16_t len = wpu_refmod_build(ref, g_img, sizeof(g_img));

        if (len == 0u || wpu_verify(g_img, len) != WPU_OK)
            return 4;
        for (s = 0u; s < count; s++) {
            uint32_t size = use[s];
            uint32_t i;
            int rc;

            fill_input(size);
            rc = stream_row(json, ref->name, g_img, len, g_in, size, size,
                            size, g_in);
            if (rc != 0)
                return rc;
            (void)i;
            rows++;
        }
    }

    /* Unpadded RLE round-trips when the workload images are available:
     * 1008 B and the full 4 KiB (4092 B) both ways. */
    if (wldir != NULL) {
        uint8_t raw[4096], comp[4096], img[WPU_REFMOD_MAX];
        uint8_t in[4u + 4096u];
        uint32_t comp_n, i;
        size_t len;
        char path[512];

        snprintf(path, sizeof(path), "%s/rle_compress.wpu", wldir);
        if (read_image(path, img, sizeof(img), &len) != 0)
            return 0; /* no workloads dir: skip silently */

        for (i = 0u; i < 1008u; i++)
            raw[i] = (uint8_t)(i / 16u);
        comp_n = rle_pairs(raw, 1008u, comp);
        if (comp_n != 126u)
            return 4;
        wpu_wr32(in, 1008u);
        memcpy(in + 4u, raw, 1008u);
        if (stream_row(json, "rle_compress", img, (uint16_t)len, in, 1012u,
                       1024u, 126u, comp) != 0)
            return 4;
        rows++;

        snprintf(path, sizeof(path), "%s/rle_decompress.wpu", wldir);
        if (read_image(path, img, sizeof(img), &len) != 0)
            return 4;
        for (i = 0u; i < 3072u; i++)
            raw[i] = (uint8_t)(i / 16u);
        comp_n = rle_pairs(raw, 3072u, comp);
        if (comp_n != 384u)
            return 4;
        wpu_wr32(in, comp_n);
        memcpy(in + 4u, comp, comp_n);
        if (stream_row(json, "rle_decompress", img, (uint16_t)len, in,
                       4u + comp_n, 3072u, 3072u, raw) != 0)
            return 4;
        rows++;

        /* full 4 KiB: 4092 B raw <-> 512 B compressed */
        snprintf(path, sizeof(path), "%s/rle_compress.wpu", wldir);
        if (read_image(path, img, sizeof(img), &len) != 0)
            return 4;
        for (i = 0u; i < 4092u; i++)
            raw[i] = (uint8_t)(i / 16u);
        comp_n = rle_pairs(raw, 4092u, comp);
        if (comp_n != 512u)
            return 4;
        wpu_wr32(in, 4092u);
        memcpy(in + 4u, raw, 4092u);
        if (stream_row(json, "rle_compress", img, (uint16_t)len, in, 4096u,
                       4096u, 512u, comp) != 0)
            return 4;
        rows++;

        snprintf(path, sizeof(path), "%s/rle_decompress.wpu", wldir);
        if (read_image(path, img, sizeof(img), &len) != 0)
            return 4;
        wpu_wr32(in, comp_n);
        memcpy(in + 4u, comp, comp_n);
        if (stream_row(json, "rle_decompress", img, (uint16_t)len, in,
                       4u + comp_n, 4092u, 4092u, raw) != 0)
            return 4;
        rows++;
    }
    if (smoke && !json)
        printf("bench stream: %u rows, staged output ok\n", (unsigned)rows);
    return 0;
}

static void usage(void)
{
    printf("usage: wpu-bench [--smoke] [--json] [workloads-dir]\n");
    printf("  --smoke   sizes 64/256 (and 252/1024 staged) for make test\n");
    printf("  --json    one deterministic JSON object per row\n");
    printf("  -h | --help\n");
    printf("sizes (full): 64 256 512 1024 4096; modules: sum xor crc32\n");
    printf("staged: 252 1024 4096 + RLE round-trip with a workloads dir\n");
}

int main(int argc, char **argv)
{
    int json = 0, smoke = 0, i;
    const char *wldir = NULL;

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--smoke") == 0) {
            smoke = 1;
        } else if (strcmp(argv[i], "--json") == 0) {
            json = 1;
        } else if (strcmp(argv[i], "-h") == 0 ||
                   strcmp(argv[i], "--help") == 0) {
            usage();
            return 0;
        } else if (argv[i][0] != '-') {
            wldir = argv[i];
        } else {
            usage();
            return 2;
        }
    }
    {
        int rc = run(json, smoke);

        if (rc != 0)
            return rc;
    }
    return run_stream(json, smoke, wldir);
}
