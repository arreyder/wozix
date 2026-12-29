/* wozgl_wpu.h -- WozGL WPU geometry provider binding (A2-4106, gh#98).
 *
 * Guest (LLVM-MOS): real Slot-1 dynamic runtime client (sdk wpu_rt.h):
 *   wpu_rt_open (read-only probe + lease + CTRL.RESET + INFO), then
 *   wpu_rt_load of the verified 0xA2C3 image (wozgl_geom_img.h), then one
 *   wpu_rt_exec per frame. Any probe/open/load failure maps to a reason
 *   and the caller decides (auto -> CPU fallback, forced -> exit 3).
 * Host with WOZCUBE_HOST_WPU=1: real firmware/wpu-runtime wpu_rt_host
 *   model running the exact module built by wpu_geom_mod.h.
 * Host otherwise: WPU absent.
 */
#ifndef WOZGL_WPU_H
#define WOZGL_WPU_H
#include <stddef.h>
#include <stdint.h>

#include "wozgl.h"

enum {
    WZW_OK = 0,
    WZW_ABSENT,   /* no offload gate / no card in Slot 1 */
    WZW_NO_RT,    /* card present but pre-runtime firmware (no CAPS bit5) */
    WZW_BUSY,     /* lease/contention */
    WZW_TIMEOUT,
    WZW_LOAD,     /* module load/verify rejected */
    WZW_ERROR
};
static const char *const wzw_reason_names[] = {
    "OK", "WPU_ABSENT", "WPU_NO_RT", "WPU_BUSY", "WPU_TIMEOUT", "WPU_LOAD",
    "WPU_ERROR"
};

#if defined(__mos__) || defined(__MOS__) || defined(__llvm_mos__)
#include "wpu.h"
#include "wpu_rt.h"
#include "wozgl_geom_img.h"
#define WZW_MODULE_ID 0xA2C3u
static wpu_rt_ctx wzw_ctx;
static uint8_t wzw_open;
static int wzw_map_reason(uint8_t r)
{
    switch (r) {
    case WPU_RT_REASON_NO_OFFLOAD:
    case WPU_RT_REASON_NO_CARD: return WZW_ABSENT;
    case WPU_RT_REASON_OLD_FIRMWARE:
    case WPU_RT_REASON_INFO_MISMATCH: return WZW_NO_RT;
    case WPU_RT_REASON_CONTENTION:
    case WPU_RT_REASON_LEASE_ERROR: return WZW_BUSY;
    case WPU_RT_REASON_TIMEOUT: return WZW_TIMEOUT;
    case WPU_RT_REASON_VERIFY_FAIL:
    case WPU_RT_REASON_MODULE_INVALID: return WZW_LOAD;
    default: return WZW_ERROR;
    }
}
static int wzw_exec(void *user, const uint8_t *req, size_t len, uint8_t *out,
                    size_t cap, size_t *out_len)
{
    uint32_t res = 0;
    (void)user;
    if (!wzw_open) return -1;
    if (wpu_rt_exec(&wzw_ctx, WZW_MODULE_ID, req, len, out, cap, out_len,
                    &res, 0) != WPU_OFFLOAD_OK)
        return -1;
    return 0;
}
/* Returns WZW_*; on WZW_OK binds the provider as "wpu-rt". */
static int wzw_attach(void)
{
    int rc;
    if (wpu_rt_open(&wzw_ctx) != WPU_OFFLOAD_OK)
        return wzw_map_reason(wzw_ctx.reason ? wzw_ctx.reason
                                             : WPU_RT_REASON_NO_CARD);
    wzw_open = 1;
    rc = wpu_rt_load(&wzw_ctx, wozgl_geom_img, WOZGL_GEOM_IMG_LEN);
    if (rc != WPU_OFFLOAD_OK) {
        int r = wzw_map_reason(wzw_ctx.reason);
        wpu_rt_close(&wzw_ctx);
        wzw_open = 0;
        return r == WZW_ERROR ? WZW_LOAD : r;
    }
    wzBindWpu(wzw_exec, NULL, "wpu-rt");
    return WZW_OK;
}
static void wzw_detach(void)
{
    if (wzw_open) { wpu_rt_close(&wzw_ctx); wzw_open = 0; }
    wzBindWpu(NULL, NULL, NULL);
}
#elif defined(WOZCUBE_HOST_WPU) && WOZCUBE_HOST_WPU
#include "wpu_geom_mod.h"
#include "wpu_rt_host.h"
static wpu_rt_host_t wzw_rt;
static uint8_t wzw_arena[WPU_GEOM_MEM_CEILING];
static uint8_t wzw_img[WPU_GEOM_MOD_MAX];
uint32_t wzw_last_fuel; /* VM steps of the last frame (benchmarks) */
static int wzw_exec(void *user, const uint8_t *req, size_t len, uint8_t *out,
                    size_t cap, size_t *out_len)
{
    uint32_t i;
    (void)user;
    if (wpu_rt_host_exec_oneshot(&wzw_rt, WPU_GEOM_MODULE_ID, req, len,
                                 (uint32_t)cap) != WPU_S1F_ERR_OK)
        return -1;
    wzw_last_fuel = wzw_rt.last_vm_steps;
    for (i = 0; i < wzw_rt.out_len; i++)
        out[i] = wpu_rt_host_fifo_read(&wzw_rt); /* FIFO drain like guest */
    *out_len = wzw_rt.out_len;
    return 0;
}
static int wzw_attach(void)
{
    uint32_t n = wpu_geom_build(wzw_img, sizeof wzw_img, 0);
    if (n == 0) return WZW_LOAD;
    wpu_rt_host_init(&wzw_rt, wzw_arena, sizeof wzw_arena);
    if (wpu_rt_host_load(&wzw_rt, wzw_img, n) != WPU_S1F_ERR_OK) return WZW_LOAD;
    wzBindWpu(wzw_exec, NULL, "wpu-vm");
    return WZW_OK;
}
static void wzw_detach(void) { wzBindWpu(NULL, NULL, NULL); }
#else
static int wzw_attach(void) { return WZW_ABSENT; }
static void wzw_detach(void) { wzBindWpu(NULL, NULL, NULL); }
#endif

#endif /* WOZGL_WPU_H */
