/* wpu_a2pico2_slot1_gfx.h - A2Pico2 Slot-1 transport binding for the
 * portable RP2350 graphics core (A2-4294, gh#118/gh#99).
 *
 * Wire/ABI contract (Slot-1 fast plane, $C090-$C09F):
 *   - Opcode block 0x30..0x38 (WPU_S1F_OP_GFX_* in
 *     wpu_a2pico2_slot1_fast.h). All payloads are staged through $C096,
 *     IN_LEN is the exact payload byte count, then CTRL.START arms the
 *     command. Core 1 validates lengths/fields in O(1) and publishes
 *     STATUS=BUSY; the rendering/span-generation work runs strictly on
 *     Core 0 through the generation-tagged fast-plane worker handoff.
 *   - Output bytes (GFX_INFO 32-byte descriptor, GFX_FLUSH_HGR span wire
 *     stream) are published by Core-1 poll() into OUT_LEN and drained from
 *     the Slot-1 RX FIFO ($C096 reads); the scalar RESULT register returns
 *     the handle / wire byte count / raw core status as documented below.
 *   - GFX_FLUSH_HGR emits canonical logical HGR scanline spans
 *     (A2-4305): `row u16le, byte_off u8, len u8, payload[len]` with
 *     logical y = 0..191, byte_off 0..39, 1 <= len <= 40 - byte_off, and
 *     a trailing 4-byte EOF sentinel {0xFF,0xFF,0x00,0x00}
 *     (WPU_GFX_SPAN_EOF_ROW). Row payload addresses the Apple //e
 *     interleaved image at hgrrow_lo/hi[y]; ZERO of the 512 screen-hole
 *     bytes are emitted or written. page 0 = HGR Page 1 ($2000),
 *     page 1 = HGR Page 2 ($4000). Core 0 encodes the current framebuffer
 *     with wpu_gfx_encode_hgr(), diffs only logical scanlines against the
 *     selected destination page's N-2 shadow (or emits a full 192-row
 *     resync when the shadow is invalid), and submits through
 *     wpu_gfx_hal_t.
 *   - Every valid HGR flush fits the static 20,480 B wire buffer for all
 *     documented modes gap=0..6 / whole_row (gap=0 worst-case 20,480 B;
 *     full resync/whole-row 8,452 B = 192 rows * (4 B header + 40 B
 *     payload) + 4 B EOF = 8,448 B + 4 B; default gap=4 smaller).
 *   - Deferred shadow commit (A2-4305): GFX_FLUSH_HGR stages ctx->hgr_cur
 *     as a pending batch and returns the wire bytes for the guest to
 *     drain/apply, but does NOT update ctx->hgr_shadow[page] or
 *     hgr_shadow_valid[page]. After applying the stream the guest issues
 *     GFX_COMMIT (0x39, len 5: [0] page, [1..4] seq u32le matching the
 *     flush or 0 for the current pending batch) which copies hgr_cur into
 *     the page shadow, sets hgr_shadow_valid=1, clears pending_valid and
 *     transitions gfx_hal_poll() to DONE. gfx_hal_poll() stays PENDING
 *     while a batch is pending/uncommitted. Direct gfx_hal_submit() while
 *     a batch is pending returns WPU_GFX_SUBMIT_BUSY; a new GFX_FLUSH_HGR
 *     arriving while an earlier flush is uncommitted first invalidates the
 *     earlier pending page shadow (and clears its pending state) cleanly
 *     before flushing, so any abandoned page next emits a full 8,452 B
 *     resync. CTRL.CANCEL invalidates any in-flight/pending GFX flush via
 *     a dedicated monotonic pending-invalidation generation (Core 0
 *     reconciles it); CTRL.CLEAR and foreign non-GFX STARTs also bump that
 *     generation (and GFX command transitions abandon pending output), so
 *     a dropped/partial FIFO drain or cancelled flush can never leave a
 *     stale shadow: the next flush to that page is a full 8,452 B resync.
 *   - Errors use the existing 5-bit fast-plane STATUS error code space
 *     (no ABI renumbering): malformed payload length -> ERR_LENGTH;
 *     reserved/unavailable opcode -> UNSUPPORTED; bad field/handle/param
 *     -> PARAM/STALE/OWNER/FULL/RANGE/BUSY aliases below; RESULT carries
 *     the raw wpu_gfx_status_t on handle validation failures and the
 *     required byte count on span-cap failures.
 *
 * Payloads (LE fields, exact IN_LEN required):
 *   GFX_INFO          len 0. OUT=32 B descriptor, RESULT=ABI_VERSION.
 *                     Descriptor:
 *                       0 u32 signature "WGX1" (0x31584757)
 *                       4 u32 abi_version (WPU_GFX_ABI_V1)
 *                       8 u16 width (280), 10 u16 height (192)
 *                       12 u16 hgr_bytes (8192)
 *                       14 u8 hgr_pages (2), 15 u8 span_gap_default (4)
 *                       16 u8 span_whole_row_default (0)
 *                       17 u8 flags (HGR|DUAL_N2|ZBUF16|GAP4|MAZE|CUSTOM|PG_STREAM)
 *                       18 u16 max_slots (16)
 *                       20 u16 max_mesh_verts (64)
 *                       22 u16 max_mesh_tris (128)
 *                       24 u16 max_texels (1024)
 *                       26 u16 z_buffer_bits (16)
 *                       28 u32 max_span_wire_bytes (20480)
 *   GFX_MESH_CREATE   len 8+3*nv+2*ne+3*nt (max 4096).
 *                     [0..3] owner u32 (!=0); [4] nv (1..64);
 *                     [5] ne (0..128); [6] nt (0..128); [7] reserved=0;
 *                     then nv*3 signed int8 vertices, ne*2 uint8 edges,
 *                     nt*3 uint8 triangles. RESULT=mesh handle.
 *   GFX_MESH_BUILTIN  len 8: [0..3] owner u32 (!=0); [4] mesh_id;
 *                     [5..7] reserved=0. IDs: 0 cube, 1 icosa,
 *                     2 torus32, 3 mesh64, 4 maze (Core-0 pseudo mesh
 *                     routed to wpu_gfx_render_maze(frame)).
 *                     RESULT=mesh handle.
 *   GFX_DESTROY       len 8: [0..3] owner, [4..7] mesh handle.
 *                     RESULT=0.
 *   GFX_BEGIN_FRAME   len 2: [0] bg_color (0..15), [1] frame (0..255).
 *                     Clears the current 280x192 backbuffer; frame is
 *                     saved for maze rendering. RESULT=0.
 *   GFX_DRAW_WIRE     len 12: [0..3] owner, [4..7] mesh handle,
 *                     [8] ax, [9] ay, [10] az, [11] color (0..15).
 *                     RESULT=0.
 *   GFX_DRAW_SOLID    len 14: [0..3] owner, [4..7] mesh handle,
 *                     [8] ax, [9] ay, [10] az, [11] base_color (0..15),
 *                     [12] mode (bit0=Bayer dither, bits1..7=0),
 *                     [13] reserved=0. RESULT=0.
 *   GFX_FLUSH_HGR     len 4: [0] page (0|1), [1] merge_gap (0..6,
 *                     V1 mode only), [2] whole_row (0|1, V1 mode only),
 *                     [3] wire_mode: 0=V1 scanline literal (control),
 *                     1=PG page-grouped RUN+PAIRS (PG_STREAM flag);
 *                     >=2 -> ERR_PARAM. Sets the core span mode, flushes
 *                     `page` via wpu_gfx_flush_page_mode() (V1 or PG +
 *                     EOF), publishes wire bytes to the RX FIFO,
 *                     RESULT=wire bytes (0 if no change). Does not
 *                     commit the shadow.
 *   GFX_INVALIDATE    len 1: [0] scope 0=Page 1, 1=Page 2, 2=all pages.
 *                     Next flush to each invalidated page emits a full
 *                     8,452 B resync. RESULT=0.
 *   GFX_COMMIT        len 5: [0] page (0|1), [1..4] seq u32le matching
 *                     GFX_FLUSH_HGR (or 0 for the current pending batch).
 *                     RESULT=0 on success; ERR_STALE (raw RESULT=
 *                     WPU_GFX_ERR_STALE) when no pending batch exists or
 *                     page/seq mismatches; ERR_PARAM for bad page/len.
 *                     Commits hgr_cur -> hgr_shadow[page], sets
 *                     hgr_shadow_valid[page]=1, clears pending and lets
 *                     gfx_hal_poll() report DONE.
 *
 * Capability discovery: callers MUST use GFX_INFO (signature, ABI
 * version, width/height, N-2 dual-page flag, default gap=4 flag, limits)
 * rather than probing by card name/slot.
 *
 * Reset / owner cleanup: `/RESET` (CTRL.RESET or GPIO_RESET) bumps the
 * fast plane's monotonic GFX reset generation from the O(1) Core-1 reset
 * context (A2-4299 CONC-01, FW-08 parity). The generation is snapshotted
 * per bank before job_gen release, copied to Core-0-private w_gfx_reset_gen
 * at pickup, and Core 0 reconciles strictly up to that snapshot via
 * wpu_gfx_slot1_reconcile_gen(reset_gen) before executing the job (and
 * when idle up to the loaded generation before checking job_gen): releases
 * every active GFX slot through wpu_gfx_owner_exit() (generation-tagged so
 * pre-reset handles stay stale), calls wpu_gfx_invalidate_all() and clears
 * maze/output publication state without a 220 KiB memset on Core 1.
 * wpu_gfx_slot1_owner_cleanup(owner) provides the same release +
 * invalidate_all on Core 0 for owner teardown. Visible FIFO/OUT_LEN/status
 * state is cleared synchronously by the fast plane on reset, so no stale
 * bytes or wedged FIFO state survive.
 */
#ifndef WPU_A2PICO2_SLOT1_GFX_H
#define WPU_A2PICO2_SLOT1_GFX_H

#include "wpu_a2pico2_slot1_fast.h"
#include "wpu_gfx_core.h"

#define WPU_GFX_ABI_V1 0x00010000u
#define WPU_GFX_INFO_SIGNATURE 0x31584757u /* "WGX1" little-endian */
#define WPU_GFX_INFO_BYTES 32u

#define WPU_GFX_INFO_OFF_SIGNATURE   0u
#define WPU_GFX_INFO_OFF_ABI         4u
#define WPU_GFX_INFO_OFF_WIDTH       8u
#define WPU_GFX_INFO_OFF_HEIGHT      10u
#define WPU_GFX_INFO_OFF_HGR_BYTES   12u
#define WPU_GFX_INFO_OFF_HGR_PAGES   14u
#define WPU_GFX_INFO_OFF_SPAN_GAP    15u
#define WPU_GFX_INFO_OFF_WHOLE_ROW   16u
#define WPU_GFX_INFO_OFF_FLAGS       17u
#define WPU_GFX_INFO_OFF_MAX_SLOTS   18u
#define WPU_GFX_INFO_OFF_MAX_VERTS   20u
#define WPU_GFX_INFO_OFF_MAX_TRIS    22u
#define WPU_GFX_INFO_OFF_MAX_TEXELS  24u
#define WPU_GFX_INFO_OFF_ZBITS       26u
#define WPU_GFX_INFO_OFF_MAX_SPAN    28u

#define WPU_GFX_INFO_FLAG_HGR          0x01u
#define WPU_GFX_INFO_FLAG_DUAL_N2      0x02u
#define WPU_GFX_INFO_FLAG_ZBUF16       0x04u
#define WPU_GFX_INFO_FLAG_GAP4_DEFAULT 0x08u
#define WPU_GFX_INFO_FLAG_MAZE         0x10u
#define WPU_GFX_INFO_FLAG_CUSTOM_MESH  0x20u
#define WPU_GFX_INFO_FLAG_PG_STREAM    0x40u /* A2-4318 wire_mode=1 PG */

#define WPU_GFX_MESH_CUBE    0u
#define WPU_GFX_MESH_ICOSA   1u
#define WPU_GFX_MESH_TORUS32 2u
#define WPU_GFX_MESH_MESH64  3u
#define WPU_GFX_MESH_MAZE    4u
#define WPU_GFX_MESH_MAX     4u

#define WPU_GFX_SLOT1_OUT_MAX 20480u

/* Reused numeric fast-plane error codes (stable wire values). */
#define WPU_S1F_GFX_ERR_LENGTH      WPU_S1F_ERR_LENGTH
#define WPU_S1F_GFX_ERR_PARAM       WPU_RT_ERR_RES_PARAM
#define WPU_S1F_GFX_ERR_FULL        WPU_RT_ERR_RES_FULL
#define WPU_S1F_GFX_ERR_STALE       WPU_RT_ERR_RES_STALE
#define WPU_S1F_GFX_ERR_OWNER       WPU_RT_ERR_RES_OWNER
#define WPU_S1F_GFX_ERR_RANGE       WPU_RT_ERR_RES_BOUNDS
#define WPU_S1F_GFX_ERR_BUSY        WPU_RT_ERR_RES_BUSY
#define WPU_S1F_GFX_ERR_UNSUPPORTED WPU_RT_ERR_UNSUPPORTED

/* Real linked Slot-1 arena and span wire buffer (global symbols for the
 * linked-ELF SRAM audit). */
extern wpu_gfx_ctx_t wpu_gfx_arena;
extern uint8_t wpu_gfx_slot1_out[WPU_GFX_SLOT1_OUT_MAX];

void wpu_gfx_slot1_init(void);
void wpu_gfx_slot1_request_reset(void);
int wpu_gfx_slot1_reconcile(void);
int wpu_gfx_slot1_reconcile_gen(uint32_t reset_gen);
int wpu_gfx_slot1_abort_pending_gen(uint32_t invalidate_gen);
void wpu_gfx_slot1_on_reset(void);
void wpu_gfx_slot1_owner_cleanup(uint32_t owner);
wpu_gfx_hal_t *wpu_gfx_slot1_hal(void);

#endif /* WPU_A2PICO2_SLOT1_GFX_H */
