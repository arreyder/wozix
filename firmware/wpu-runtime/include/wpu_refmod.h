/*
 * wpu_refmod.h — reference wpu_mod_v1 images (A2-1597).
 *
 * One definition of the sum/xor/crc32 host-call reference modules shared
 * by the host-side `wpu-pack` and `wpu-bench` tools (and pinned against
 * the guest-side SDK builtin dump by scripts/test-wpuctl-host.sh).
 * `build` returns the image length or 0 when the name is unknown or the
 * output buffer is too small; the caller still runs wpu_verify().
 */
#ifndef WPU_REFMOD_H
#define WPU_REFMOD_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "wpu_mod.h"

typedef struct {
    const char *name;
    uint32_t module_id;
    uint32_t host_id;
    uint32_t cap_bit;
} wpu_refmod_t;

static const wpu_refmod_t wpu_refmods[3] = {
    {"sum", 0xA250u, WPU_HOST_REDUCE_SUM, WPU_CAP_REDUCE},
    {"xor", 0xA251u, WPU_HOST_XOR_FOLD, WPU_CAP_XOR_FOLD},
    {"crc32", 0xA252u, WPU_HOST_CRC32, WPU_CAP_CRC32}
};

#define WPU_REFMOD_IMAGE_LEN 72u
#define WPU_REFMOD_MAX \
    (WPU_HEADER_LEN + WPU_IMPORT_LEN * WPU_IMPORT_MAX + WPU_CODE_MAX)

static inline void wpu_refmod_put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static inline void wpu_refmod_put16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)(v >> 8);
}

/* Body: result = host_call(mem[0..256)). */
static inline uint16_t wpu_refmod_build(const wpu_refmod_t *ref, uint8_t *out,
                                 size_t cap)
{
    uint8_t code[16];
    uint16_t n = 0u, i;

    if (ref == NULL || out == NULL || cap < WPU_REFMOD_IMAGE_LEN) {
        return 0u;
    }
    code[n++] = WPU_OP_PUSH;
    wpu_refmod_put32(&code[n], 0u);
    n = (uint16_t)(n + 4u);
    code[n++] = WPU_OP_PUSH;
    wpu_refmod_put32(&code[n], 256u);
    n = (uint16_t)(n + 4u);
    code[n++] = WPU_OP_CALL_HOST;
    wpu_refmod_put32(&code[n], ref->host_id);
    n = (uint16_t)(n + 4u);
    code[n++] = WPU_OP_RET;

    memset(out, 0, WPU_REFMOD_IMAGE_LEN);
    wpu_refmod_put32(&out[0], WPU_MAGIC);
    wpu_refmod_put16(&out[4], (uint16_t)WPU_VERSION);
    wpu_refmod_put16(&out[6], (uint16_t)WPU_HEADER_LEN);
    wpu_refmod_put32(&out[8], ref->module_id);
    wpu_refmod_put16(&out[12], n);
    wpu_refmod_put16(&out[14], 0u);
    wpu_refmod_put32(&out[16], 256u);  /* mem_ceiling */
    wpu_refmod_put32(&out[20], 8u);    /* stack_ceiling */
    wpu_refmod_put32(&out[24], 1000u); /* fuel_budget */
    wpu_refmod_put32(&out[28], ref->cap_bit);
    wpu_refmod_put32(&out[32], 0u);    /* entrypoint */
    wpu_refmod_put32(&out[36], wpu_crc32(code, n));
    wpu_refmod_put32(&out[40], 1u);    /* import_count */
    wpu_refmod_put32(&out[48], ref->host_id);
    wpu_refmod_put32(&out[52], ref->cap_bit);
    for (i = 0u; i < n; i++) {
        out[56u + i] = code[i];
    }
    return (uint16_t)(56u + n);
}

static inline const wpu_refmod_t *wpu_refmod_find(const char *name)
{
    size_t i;
    if (name == NULL) {
        return NULL;
    }
    for (i = 0u; i < sizeof(wpu_refmods) / sizeof(wpu_refmods[0]); i++) {
        if (strcmp(name, wpu_refmods[i].name) == 0) {
            return &wpu_refmods[i];
        }
    }
    return NULL;
}

#endif /* WPU_REFMOD_H */
