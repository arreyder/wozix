/* wpu_gfx_core.h -- portable C99 RP2350 graphics core (A2-4243, gh#118/#99).
 * Zero heap: all storage lives in caller-owned wpu_gfx_ctx_t (static arena).
 * Handles reuse gh#102 discipline: 32-bit, owner-scoped, generation-tagged.
 *   handle = (kind<<28) | (generation<<8) | slot     (generation never 0)
 * Stale/wrong-owner handles are rejected, never dereferenced.
 */
#ifndef WPU_GFX_CORE_H
#define WPU_GFX_CORE_H
#include <stddef.h>
#include <stdint.h>
#include "wpu_gfx_hal.h"

#define WPU_GFX_W 280u
#define WPU_GFX_H 192u
#define WPU_GFX_PIXELS (WPU_GFX_W * WPU_GFX_H)          /* 53760 */
#define WPU_GFX_FB_BYTES ((WPU_GFX_PIXELS + 1u) / 2u)   /* packed 4-bpp: 26880 */
#define WPU_GFX_HGR_BYTES 8192u
#define WPU_GFX_DLORES_W 80u
#define WPU_GFX_DLORES_H 48u
#define WPU_GFX_DLORES_BYTES 1920u                      /* 80*48/2 nibbles */
/* Static pool limits are compile-time overridable for larger profiles
 * (e.g. Open CoGS); the compact defaults fit copy_to_ram Slot-1 + arena. */
#ifndef WPU_GFX_MAX_SLOTS
#define WPU_GFX_MAX_SLOTS 16u
#endif
#ifndef WPU_GFX_MAX_MESH_VERTS
#define WPU_GFX_MAX_MESH_VERTS 64u
#endif
#ifndef WPU_GFX_MAX_MESH_TRIS
#define WPU_GFX_MAX_MESH_TRIS 128u
#endif
#ifndef WPU_GFX_MAX_TEXELS
#define WPU_GFX_MAX_TEXELS 1024u /* default 32x32 texels per slot; -D to raise */
#endif
#define WPU_GFX_HGR_PAGES 2u /* destination pages: 0=HGR Page 1 ($2000), 1=Page 2 ($4000) */
#define WPU_GFX_SPAN_HDR 4u /* row u16le, byte_off u8, len u8 */
#define WPU_GFX_SPAN_MAX_LEN 255u
#define WPU_GFX_SPAN_GAP_MAX 6u /* producer gap coalescing sweep upper bound */
/* Measured FIFO-optimal default (A2-4279 0..6 B gap vs whole-row sweep:
 * gap=4 minimizes total FIFO blit cycles on the A2Pico2 Slot-1 path;
 * RAM-only and combined RAM+FIFO minima are gap=5, with gap=4 within
 * 0.008% of combined and no larger stream bytes on any scene). */
#define WPU_GFX_SPAN_MERGE_GAP 4u /* equal bytes merged into a span */
#define WPU_GFX_SPAN_WHOLE_ROW_DEFAULT 0u /* 1 = whole-row (40 B) spans */

typedef enum { WPU_GFX_OK=0, WPU_GFX_ERR_PARAM=1, WPU_GFX_ERR_STALE=2,
    WPU_GFX_ERR_OWNER=3, WPU_GFX_ERR_FULL=4, WPU_GFX_ERR_RANGE=5 } wpu_gfx_status_t;

typedef enum { WPU_GFX_KIND_NONE=0, WPU_GFX_KIND_MESH=1, WPU_GFX_KIND_TEXTURE=2,
    WPU_GFX_KIND_FB=3 } wpu_gfx_kind_t;

#define WPU_GFX_HANDLE_KIND(h) (((uint32_t)(h) >> 28) & 0xFu)
#define WPU_GFX_HANDLE_GEN(h)  (((uint32_t)(h) >> 8) & 0xFFFFFu)
#define WPU_GFX_HANDLE_SLOT(h) ((uint32_t)(h) & 0xFFu)

typedef struct { uint32_t owner_id; uint32_t gen; uint8_t active; uint8_t kind;
    uint8_t nv, nt, ne; uint16_t tex_w, tex_h; } wpu_gfx_slot_t;

typedef struct {
    wpu_gfx_slot_t slots[WPU_GFX_MAX_SLOTS];
    /* Persistent resource payloads (slot-indexed, no malloc). */
    int8_t mesh_v[WPU_GFX_MAX_SLOTS][WPU_GFX_MAX_MESH_VERTS][3];
    uint8_t mesh_e[WPU_GFX_MAX_SLOTS][WPU_GFX_MAX_MESH_TRIS][2];
    uint8_t mesh_t[WPU_GFX_MAX_SLOTS][WPU_GFX_MAX_MESH_TRIS][3];
    uint8_t tex[WPU_GFX_MAX_SLOTS][WPU_GFX_MAX_TEXELS];
    /* Double-buffered packed 4-bpp off-screen framebuffers (low nibble =
     * even pixel, high nibble = odd pixel; 26,880 B each) plus one 16-bit
     * Z-buffer reused per frame. */
    uint8_t fb[2][WPU_GFX_FB_BYTES];
    uint16_t zb[WPU_GFX_PIXELS];
    uint8_t cur;                 /* back buffer index */
    uint8_t hgr_cur[WPU_GFX_HGR_BYTES]; /* current encoded frame */
    /* Per-destination-page materialized HGR shadows (N-2 diffing): page 0 is
     * HGR Page 1 ($2000), page 1 is HGR Page 2 ($4000). Each is 8,192 B. */
    uint8_t hgr_shadow[WPU_GFX_HGR_PAGES][WPU_GFX_HGR_BYTES];
    uint8_t hgr_shadow_valid[WPU_GFX_HGR_PAGES]; /* 0 -> next flush full-resyncs */
    uint8_t hgr_dst_page;       /* default destination for wpu_gfx_flush() */
    uint8_t span_merge_gap;     /* 0..WPU_GFX_SPAN_GAP_MAX */
    uint8_t span_whole_row;     /* 1 = whole-row 40-byte spans, 0 = gap merge */
    uint8_t dlo_cur[WPU_GFX_DLORES_BYTES], dlo_prev[WPU_GFX_DLORES_BYTES];
    uint32_t seq;                /* transport sequence counter */
    uint32_t frames;             /* completed encodes */
} wpu_gfx_ctx_t;

typedef struct { int32_t x, y, z; } wpu_gfx_v3_t; /* rotated (pre-project) */
typedef struct { int32_t sx, sy; uint16_t depth; int16_t rz; } wpu_gfx_pv_t;

/* --- lifecycle / handles --- */
void wpu_gfx_init(wpu_gfx_ctx_t *ctx);
void wpu_gfx_owner_exit(wpu_gfx_ctx_t *ctx, uint32_t owner_id); /* cancel teardown */
wpu_gfx_status_t wpu_gfx_mesh_create(wpu_gfx_ctx_t *ctx, uint32_t owner_id,
    const int8_t verts[][3], uint8_t nv, const uint8_t *edges, uint8_t ne,
    const uint8_t *tris, uint8_t nt, uint32_t *handle_out);
wpu_gfx_status_t wpu_gfx_texture_create(wpu_gfx_ctx_t *ctx, uint32_t owner_id,
    const uint8_t *texels, uint16_t w, uint16_t h, uint32_t *handle_out);
wpu_gfx_status_t wpu_gfx_mesh_destroy(wpu_gfx_ctx_t *ctx, uint32_t owner_id, uint32_t handle);
wpu_gfx_status_t wpu_gfx_validate(const wpu_gfx_ctx_t *ctx, uint32_t owner_id,
                                  uint32_t handle, wpu_gfx_kind_t kind);
/* Built-in meshes from wpu_geom_ref.h (sin256 parity): 0 cube,2 torus32 */
wpu_gfx_status_t wpu_gfx_builtin_mesh(wpu_gfx_ctx_t *ctx, uint32_t owner_id,
                                      uint8_t mesh_id, uint32_t *handle_out);

/* --- pipeline --- */
/* Fixed-point transform identical arithmetic to wpu_geom_ref (>>7, sin256). */
void wpu_gfx_transform(const int8_t verts[][3], uint8_t n, uint8_t ax, uint8_t ay,
                       uint8_t az, wpu_gfx_v3_t *rot);
void wpu_gfx_project(const wpu_gfx_v3_t *rot, uint8_t n, wpu_gfx_pv_t *out);
void wpu_gfx_clear(wpu_gfx_ctx_t *ctx, uint8_t color);
void wpu_gfx_plot(wpu_gfx_ctx_t *ctx, int32_t x, int32_t y, uint8_t color);
void wpu_gfx_draw_wireframe(wpu_gfx_ctx_t *ctx, uint32_t owner, uint32_t mesh,
                            uint8_t ax, uint8_t ay, uint8_t az, uint8_t color);
void wpu_gfx_draw_solid(wpu_gfx_ctx_t *ctx, uint32_t owner, uint32_t mesh,
                        uint8_t ax, uint8_t ay, uint8_t az, uint8_t base_color,
                        int use_bayer);
void wpu_gfx_render_maze(wpu_gfx_ctx_t *ctx, uint8_t frame); /* Demo 3 / gh#94 */
uint8_t wpu_gfx_peek(const wpu_gfx_ctx_t *ctx, uint16_t x, uint16_t y);
void wpu_gfx_swap(wpu_gfx_ctx_t *ctx);

/* --- native Apple II encoding + dirty spans (gh#99) --- */
/* HGR: byte = (y&7)*1024 + ((y>>3)&1)*128 + ((y>>4)&3)*256 + (y>>6)*40
 * + x/7 (apps/common/hgrrow.inc interleave); bit x%7 on when index>=8;
 * bit7 palette when any pixel in byte has index>=12. */
uint32_t wpu_gfx_hgr_byte_offset(uint16_t x, uint16_t y);
void wpu_gfx_encode_hgr(const wpu_gfx_ctx_t *ctx, uint8_t out[WPU_GFX_HGR_BYTES]);
void wpu_gfx_encode_dlo(const wpu_gfx_ctx_t *ctx, uint8_t out[WPU_GFX_DLORES_BYTES]);
/* Destination-page shadow management. page 0 = HGR Page 1 ($2000),
 * page 1 = HGR Page 2 ($4000). Invalidating forces the next flush to
 * that page to emit a complete full-page resync (all 8,192 B including
 * zero bytes), clearing stale trails after dropped frames or a provider
 * switch. */
void wpu_gfx_invalidate_page(wpu_gfx_ctx_t *ctx, uint8_t page);
void wpu_gfx_invalidate_all(wpu_gfx_ctx_t *ctx);
/* Configurable HGR dirty-span encoder mode: merge_gap 0..6 bytes, or
 * whole_row=1 for 40-byte whole-row spans. Returns ERR_PARAM on invalid
 * context or merge_gap > WPU_GFX_SPAN_GAP_MAX. */
wpu_gfx_status_t wpu_gfx_set_span_mode(wpu_gfx_ctx_t *ctx, uint8_t merge_gap,
                                       int whole_row);
void wpu_gfx_get_span_mode(const wpu_gfx_ctx_t *ctx, uint8_t *merge_gap,
                           int *whole_row);
/* Spans over a byte image with row width row_bytes (40 for HGR rows of
 * 40 bytes... HGR span row = byte_offset/40 in interleaved space is NOT
 * used: spans address the flat image in units of addr_row_bytes and the
 * consumer (65C02 FLUSH_SPANS) walks the same flat order; `row` here is
 * the flat row index). `row_bytes` must be 1..256 (u8 byte_off) and the
 * row count <=65535 (u16le row); invalid geometry is rejected (diff
 * returns 0 with *needed=0; apply returns -1). `wpu_gfx_diff_spans_gap`
 * selects merge_gap 0..6 or whole_row=1 (one row_bytes span for every
 * dirty flat row); `wpu_gfx_diff_spans` uses the measured default mode.
 * Returns bytes written, or 0 with *needed set. */
size_t wpu_gfx_diff_spans_gap(const uint8_t *cur, const uint8_t *prev, size_t len,
                              uint32_t row_bytes, uint8_t merge_gap, int whole_row,
                              uint8_t *out, size_t cap, size_t *needed);
size_t wpu_gfx_diff_spans(const uint8_t *cur, const uint8_t *prev, size_t len,
                          uint32_t row_bytes, uint8_t *out, size_t cap,
                          size_t *needed);
/* Apply spans into dst (len bytes). Returns 0 ok, -1 on malformed/overflow. */
int wpu_gfx_apply_spans(uint8_t *dst, size_t len, uint32_t row_bytes,
                        const uint8_t *spans, size_t spans_len);
/* Encode backbuffer and flush to an explicit destination page (0=Page 1,
 * 1=Page 2). Diffs against that page's materialized shadow (frame N-2),
 * or emits a full-page resync when the shadow is invalid. Submits via HAL
 * (if any) and advances shadow/valid/dlo_prev/seq/frames only when the
 * span buffer fits and submit returns WPU_GFX_SUBMIT_OK. On buffer
 * overflow or HAL BUSY/ERR returns 0 with *needed set to the pending batch
 * size and leaves destination state unchanged so a retry re-emits cleanly. */
size_t wpu_gfx_flush_page(wpu_gfx_ctx_t *ctx, wpu_gfx_hal_t *hal, uint8_t page,
                          uint8_t *span_out, size_t cap, size_t *needed);
/* Back-compatible default flush: targets ctx->hgr_dst_page and advances to
 * the other HGR page only after a successful flush (Page 1 -> Page 2 -> ...).
 * Even when needed is NULL, internal overflow/HAL-failure detection prevents
 * a failed flush from flipping hgr_dst_page. */
size_t wpu_gfx_flush(wpu_gfx_ctx_t *ctx, wpu_gfx_hal_t *hal,
                     uint8_t *span_out, size_t cap, size_t *needed);
size_t wpu_gfx_ctx_bytes(void); /* sizeof(wpu_gfx_ctx_t): SRAM budget proof */

/* Bayer 4x4 thresholds 0..15 for intensity dithering. */
extern const uint8_t wpu_gfx_bayer4[16];

#endif /* WPU_GFX_CORE_H */
