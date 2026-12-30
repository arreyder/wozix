/* ctx_layout.c -- A2-4280 exact field-by-field wpu_gfx_ctx_t layout probe.
 * Printed by `make arm-check` alongside ARM object size and stack usage. */
#include <stdio.h>
#include <stddef.h>
#include "wpu_gfx_core.h"

int main(void) {
    size_t sum = 0;
    printf("CTX_CAPACITY slots=%u mesh_verts=%u mesh_tris=%u texels=%u "
           "fb_bytes=%u hgr_shadow_bytes=%u\n",
           (unsigned)WPU_GFX_MAX_SLOTS, (unsigned)WPU_GFX_MAX_MESH_VERTS,
           (unsigned)WPU_GFX_MAX_MESH_TRIS, (unsigned)WPU_GFX_MAX_TEXELS,
           (unsigned)WPU_GFX_FB_BYTES,
           (unsigned)(WPU_GFX_HGR_PAGES * WPU_GFX_HGR_BYTES));
    printf("CTX_BYTES %zu\n", sizeof(wpu_gfx_ctx_t));
#define FIELD(name, elem) do { \
        size_t total = sizeof(((wpu_gfx_ctx_t *)0)->name); \
        size_t esz = sizeof(((wpu_gfx_ctx_t *)0)->elem); \
        printf("CTX_FIELD %-18s offset=%6zu bytes=%7zu elem_bytes=%6zu count=%3zu\n", \
               #name, offsetof(wpu_gfx_ctx_t, name), total, esz, \
               esz ? (total / esz) : 0u); \
        sum += total; \
    } while (0)
    FIELD(slots, slots[0]);
    FIELD(mesh_v, mesh_v[0]);
    FIELD(mesh_e, mesh_e[0]);
    FIELD(mesh_t, mesh_t[0]);
    FIELD(tex, tex[0]);
    FIELD(fb, fb[0]);
    FIELD(zb, zb[0]);
    FIELD(cur, cur);
    FIELD(hgr_cur, hgr_cur[0]);
    FIELD(hgr_shadow, hgr_shadow[0]);
    FIELD(hgr_shadow_valid, hgr_shadow_valid[0]);
    FIELD(hgr_dst_page, hgr_dst_page);
    FIELD(span_merge_gap, span_merge_gap);
    FIELD(span_whole_row, span_whole_row);
    FIELD(dlo_cur, dlo_cur[0]);
    FIELD(dlo_prev, dlo_prev[0]);
    FIELD(seq, seq);
    FIELD(frames, frames);
    FIELD(pending_valid, pending_valid);
    FIELD(pending_page, pending_page);
    FIELD(pending_seq, pending_seq);
#undef FIELD
    printf("CTX_FIELDS_SUM %zu\n", sum);
    printf("CTX_PADDING %zu\n", sizeof(wpu_gfx_ctx_t) - sum);
    return 0;
}
