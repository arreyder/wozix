/* A2-4098 host helper for bench_geom_3way.py: builds the 0xA2C3 module,
 * runs each canonical mesh through the real wpu_rt_host runtime model
 * (VM) and the native ABI implementation, validates identical bytes, and
 * prints one JSON line per mesh. Usage: bench_geom_host <frames> <vp> */
#define _POSIX_C_SOURCE 199309L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "wpu_geom_mod.h"
#include "wpu_geom_native.h"
#include "wpu_rt_host.h"

static uint8_t g_img[WPU_GEOM_MOD_MAX], g_arena[WPU_GEOM_MEM_CEILING];

static double now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1e9 + (double)ts.tv_nsec;
}

int main(int argc, char **argv)
{
    static const uint16_t W[4] = {80, 40, 280, 560};
    static const uint8_t H[4] = {24, 48, 192, 192};
    unsigned frames = argc > 1 ? (unsigned)atoi(argv[1]) : 256u;
    unsigned vp = argc > 2 ? (unsigned)atoi(argv[2]) : 0u, m, f;
    wpu_rt_host_t rt;
    uint32_t len = wpu_geom_build(g_img, sizeof g_img, 0);
    if (len == 0 || wpu_verify(g_img, len) != WPU_OK || vp > 3) return 2;
    wpu_rt_host_init(&rt, g_arena, sizeof g_arena);
    if (wpu_rt_host_load(&rt, g_img, len) != WPU_S1F_ERR_OK) return 2;
    for (m = 0; m < WPU_GEOM_MESH_COUNT; m++) {
        uint8_t req[12] = {0}, nat[256], vmo[256];
        uint32_t fmin = 0xffffffffu, fmax = 0;
        uint64_t fsum = 0;
        double t0, tvm, tnat;
        volatile unsigned sink = 0;
        req[0] = (uint8_t)m; req[4] = (uint8_t)W[vp]; req[5] = (uint8_t)(W[vp] >> 8);
        req[6] = H[vp]; req[7] = 1; req[8] = 1; req[10] = 1;
        t0 = now_ns();
        for (f = 0; f < frames; f++) {
            req[1] = (uint8_t)(f * 2u); req[2] = (uint8_t)(f * 4u); req[3] = (uint8_t)(f + 1u);
            if (wpu_rt_host_exec_oneshot(&rt, WPU_GEOM_MODULE_ID, req, 12, 256) != 0)
                return 3;
            if (rt.last_vm_steps < fmin) fmin = rt.last_vm_steps;
            if (rt.last_vm_steps > fmax) fmax = rt.last_vm_steps;
            fsum += rt.last_vm_steps;
            memcpy(vmo, rt.out_buf, rt.out_len);
            sink += vmo[0];
        }
        tvm = (now_ns() - t0) / frames;
        t0 = now_ns();
        for (f = 0; f < frames; f++) {
            req[1] = (uint8_t)(f * 2u); req[2] = (uint8_t)(f * 4u); req[3] = (uint8_t)(f + 1u);
            sink += (unsigned)wpu_geom_native_exec(req, 12, nat, sizeof nat);
        }
        tnat = (now_ns() - t0) / frames;
        /* last frame bit-identity */
        if (memcmp(nat, vmo, rt.out_len) != 0) return 4;
        printf("{\"mesh\":\"%s\",\"nv\":%u,\"ne\":%u,\"module_bytes\":%u,"
               "\"in_bytes\":12,\"out_bytes\":%u,\"fuel_min\":%u,\"fuel_max\":%u,"
               "\"fuel_mean\":%.1f,\"vm_ns_per_frame\":%.1f,"
               "\"native_host_ns_per_frame\":%.1f,\"frames\":%u,\"vp\":\"%ux%u\","
               "\"out_hex_last\":\"",
               wpu_geom_meshes[m].name, wpu_geom_meshes[m].nv,
               wpu_geom_meshes[m].ne, len, rt.out_len, fmin, fmax,
               (double)fsum / frames, tvm, tnat, frames, W[vp], H[vp]);
        for (f = 0; f < rt.out_len; f++) printf("%02x", vmo[f]);
        printf("\"}\n");
        (void)sink;
    }
    return 0;
}
