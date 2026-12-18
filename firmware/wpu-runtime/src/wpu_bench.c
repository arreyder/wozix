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

#include "wpu_mod.h"
#include "wpu_refmod.h"

#define BENCH_FRAME_OVERHEAD 10u /* 8-byte header + 2-byte CRC */
#define BENCH_EXEC_IN_MAX 248u   /* WPU_PAYLOAD_MAX - exec header */
#define BENCH_LOAD_CHUNK_MAX 250u

static const uint32_t g_sizes[5] = {64u, 256u, 512u, 1024u, 4096u};
static const uint32_t g_smoke_sizes[2] = {64u, 256u};

static uint8_t g_arena[WPU_MEM_MAX];
static uint8_t g_img[WPU_REFMOD_MAX];

static void fill_window(uint32_t len)
{
    uint32_t i;
    memset(g_arena, 0, sizeof(g_arena));
    for (i = 0u; i < len; i++) {
        g_arena[i] = (uint8_t)(i * 7u + 1u);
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

static void usage(void)
{
    printf("usage: wpu-bench [--smoke] [--json]\n");
    printf("  --smoke   sizes 64/256 only (make test gate)\n");
    printf("  --json    one deterministic JSON object per row\n");
    printf("  -h | --help\n");
    printf("sizes (full): 64 256 512 1024 4096; modules: sum xor crc32\n");
}

int main(int argc, char **argv)
{
    int json = 0, smoke = 0, i;

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--smoke") == 0) {
            smoke = 1;
        } else if (strcmp(argv[i], "--json") == 0) {
            json = 1;
        } else if (strcmp(argv[i], "-h") == 0 ||
                   strcmp(argv[i], "--help") == 0) {
            usage();
            return 0;
        } else {
            usage();
            return 2;
        }
    }
    return run(json, smoke);
}
