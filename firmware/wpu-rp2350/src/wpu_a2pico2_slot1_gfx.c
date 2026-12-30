/* wpu_a2pico2_slot1_gfx.c - A2Pico2 Slot-1 HAL/command bridge for the
 * portable RP2350 graphics core (A2-4294, gh#118/gh#99).
 *
 * All rendering, HGR encoding and dirty-span generation happen on Core 0
 * inside the optional `wpu_a2pico2_slot1_fast_worker_step` call through
 * wpu_gfx_slot1_exec(). Core 1 only validates O(1) wire arguments, hands
 * the staged payload to Core 0 via the existing generation-tagged fast
 * plane, and streams the published bytes through the RX FIFO. The bridge
 * implements the board-agnostic wpu_gfx_hal_t contract with an async
 * submit/poll/cancel sink over the Slot-1 transport-owned span buffer.
 *
 * The reset path is split-core safe and generation-tagged (A2-4299,
 * CONC-01/FW-08 parity): Core 1 bumps a monotonic GFX reset generation
 * (O(1), atomic), snapshots it per handoff bank, and Core 0 reconciles
 * strictly up to that snapshotted generation before executing a job (and
 * up to the loaded generation when idle). Reconcile releases active slots
 * with wpu_gfx_owner_exit() (generation-tagged stale handles) and calls
 * wpu_gfx_invalidate_all() without touching the arena from Core 1.
 */
#include "wpu_a2pico2_slot1_gfx.h"

#include <string.h>

wpu_gfx_ctx_t wpu_gfx_arena;
uint8_t wpu_gfx_slot1_out[WPU_GFX_SLOT1_OUT_MAX];

typedef struct {
    uint8_t initialized;
    uint8_t submit_failed;
    uint8_t frame;
    /* A2-4299 GFX-01: one bit per generation-tagged mesh slot; set when
     * that slot was created via GFX_MESH_BUILTIN(maze), cleared on
     * destroy/owner_cleanup/reset. Draw routes by slot bit after
     * wpu_gfx_validate() succeeds, so multiple live maze handles work. */
    uint16_t maze_slot_mask;
    uint32_t last_seq;
    uint32_t submit_len;
    volatile uint32_t request_reset_gen;
    uint32_t applied_reset_gen;
    uint32_t applied_invalidate_gen;
    wpu_gfx_hal_t hal;
} wpu_gfx_slot1_state_t;

static wpu_gfx_slot1_state_t s_gfx;

static uint32_t gfx_rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void gfx_wr16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void gfx_wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static void gfx_hal_init(wpu_gfx_hal_t *hal)
{
    memset(hal, 0, sizeof *hal);
    hal->board = WPU_GFX_BOARD_A2PICO2_SLOT1;
    hal->caps = WPU_GFX_HAL_CAP_ASYNC_SUBMIT | WPU_GFX_HAL_CAP_POLL |
                WPU_GFX_HAL_CAP_BURST_FIFO;
    hal->max_burst_bytes = WPU_GFX_SLOT1_OUT_MAX;
    hal->bytes_per_us_x1000 = 0u; /* unknown until measured on silicon */
    hal->ctx = &s_gfx;
    /* Callbacks are assigned below (declared after this helper). */
}

static wpu_gfx_submit_status_t gfx_hal_submit(wpu_gfx_hal_t *hal,
                                              const uint8_t *spans,
                                              size_t len, uint32_t seq);
static wpu_gfx_poll_status_t gfx_hal_poll(wpu_gfx_hal_t *hal, uint32_t seq);
static void gfx_hal_cancel(wpu_gfx_hal_t *hal, uint32_t seq);

static void gfx_bridge_construct(void)
{
    memset(&s_gfx, 0, sizeof s_gfx);
    wpu_gfx_init(&wpu_gfx_arena);
    memset(wpu_gfx_slot1_out, 0, sizeof wpu_gfx_slot1_out);
    gfx_hal_init(&s_gfx.hal);
    s_gfx.hal.submit = gfx_hal_submit;
    s_gfx.hal.poll = gfx_hal_poll;
    s_gfx.hal.cancel = gfx_hal_cancel;
    s_gfx.initialized = 1u;
}

static void gfx_ensure_init(void)
{
    if (!s_gfx.initialized)
        gfx_bridge_construct();
}

static void gfx_release_all_slots(void)
{
    uint32_t i;

    for (i = 0; i < WPU_GFX_MAX_SLOTS; i++) {
        if (wpu_gfx_arena.slots[i].active) {
            uint32_t owner = wpu_gfx_arena.slots[i].owner_id;
            if (owner != 0u)
                wpu_gfx_owner_exit(&wpu_gfx_arena, owner);
        }
    }
}

static int gfx_gen_newer(uint32_t target, uint32_t seen)
{
    return target != seen && (int32_t)(target - seen) > 0;
}

static void gfx_reset_state(void)
{
    gfx_release_all_slots();
    wpu_gfx_invalidate_all(&wpu_gfx_arena);
    s_gfx.submit_failed = 0u;
    s_gfx.maze_slot_mask = 0u;
    s_gfx.frame = 0u;
    s_gfx.last_seq = 0u;
    s_gfx.submit_len = 0u;
}

static uint8_t gfx_map_status(wpu_gfx_status_t st)
{
    switch (st) {
    case WPU_GFX_OK: return WPU_S1F_ERR_OK;
    case WPU_GFX_ERR_PARAM: return WPU_S1F_GFX_ERR_PARAM;
    case WPU_GFX_ERR_STALE: return WPU_S1F_GFX_ERR_STALE;
    case WPU_GFX_ERR_OWNER: return WPU_S1F_GFX_ERR_OWNER;
    case WPU_GFX_ERR_FULL: return WPU_S1F_GFX_ERR_FULL;
    case WPU_GFX_ERR_RANGE: return WPU_S1F_GFX_ERR_RANGE;
    default: return WPU_S1F_GFX_ERR_PARAM;
    }
}

void wpu_gfx_slot1_init(void)
{
    gfx_bridge_construct();
}

void wpu_gfx_slot1_on_reset(void)
{
    gfx_ensure_init();
    __atomic_store_n(&s_gfx.request_reset_gen, 0u, __ATOMIC_RELEASE);
    s_gfx.applied_reset_gen = 0u;
    s_gfx.applied_invalidate_gen = 0u;
    gfx_reset_state();
}

void wpu_gfx_slot1_request_reset(void)
{
    uint32_t g;

    gfx_ensure_init();
    g = __atomic_add_fetch(&s_gfx.request_reset_gen, 1u, __ATOMIC_ACQ_REL);
    if (g == 0u)
        (void)__atomic_add_fetch(&s_gfx.request_reset_gen, 1u,
                                 __ATOMIC_ACQ_REL);
}

int wpu_gfx_slot1_reconcile_gen(uint32_t reset_gen)
{
    gfx_ensure_init();
    if (reset_gen == 0u ||
        !gfx_gen_newer(reset_gen, s_gfx.applied_reset_gen))
        return 0;
    /* Generation-matched reset: an older snapshot or a reset already
     * covered by a newer applied generation is a strict no-op, so a
     * post-reset job can never be wiped by a stale in-flight snapshot. */
    gfx_reset_state();
    s_gfx.applied_reset_gen = reset_gen;
    return 1;
}

int wpu_gfx_slot1_reconcile(void)
{
    uint32_t req;

    gfx_ensure_init();
    req = __atomic_load_n(&s_gfx.request_reset_gen, __ATOMIC_ACQUIRE);
    return wpu_gfx_slot1_reconcile_gen(req);
}

/* A2-4305: Core-0 pending-flush invalidation reconciliation driven by the
 * fast plane's monotonic gfx_invalidate_gen. Strictly generation-ordered:
 * an older/already-covered snapshot is a no-op. Clears pending batch and
 * invalidates only its pending page shadow; never releases mesh slots. */
int wpu_gfx_slot1_abort_pending_gen(uint32_t invalidate_gen)
{
    int did;

    gfx_ensure_init();
    if (invalidate_gen == 0u ||
        !gfx_gen_newer(invalidate_gen, s_gfx.applied_invalidate_gen))
        return 0;
    did = wpu_gfx_has_pending(&wpu_gfx_arena);
    wpu_gfx_abort_pending(&wpu_gfx_arena);
    s_gfx.applied_invalidate_gen = invalidate_gen;
    s_gfx.submit_failed = 0u;
    s_gfx.last_seq = 0u;
    s_gfx.submit_len = 0u;
    return did;
}

void wpu_gfx_slot1_owner_cleanup(uint32_t owner)
{
    unsigned i;

    if (owner == 0u)
        return;
    gfx_ensure_init();
    wpu_gfx_owner_exit(&wpu_gfx_arena, owner);
    /* A2-4299 GFX-01: drop maze bits for slots released by owner exit
     * (and any already-inactive slot) without disturbing other owners. */
    for (i = 0u; i < WPU_GFX_MAX_SLOTS; i++) {
        if (!wpu_gfx_arena.slots[i].active)
            s_gfx.maze_slot_mask &= (uint16_t)~(1u << i);
    }
    wpu_gfx_invalidate_all(&wpu_gfx_arena);
    s_gfx.submit_failed = 0u;
    s_gfx.last_seq = 0u;
    s_gfx.submit_len = 0u;
}

int wpu_gfx_slot1_available(void)
{
    return 1;
}

uint8_t wpu_gfx_slot1_valid_args(uint8_t op, const uint8_t *payload,
                                 uint32_t len)
{
    if (payload == NULL && len != 0u)
        return WPU_S1F_GFX_ERR_PARAM;
    if (len > WPU_S1F_MAX_INPUT)
        return WPU_S1F_ERR_TOO_BIG;
    switch (op) {
    case WPU_S1F_OP_GFX_INFO:
        return len == 0u ? WPU_S1F_ERR_OK : WPU_S1F_GFX_ERR_LENGTH;
    case WPU_S1F_OP_GFX_MESH_CREATE: {
        uint32_t nv, ne, nt, expected;

        if (len < 8u)
            return WPU_S1F_GFX_ERR_LENGTH;
        if (gfx_rd32(payload) == 0u || payload[7] != 0u)
            return WPU_S1F_GFX_ERR_PARAM;
        nv = payload[4];
        ne = payload[5];
        nt = payload[6];
        if (nv == 0u || nv > WPU_GFX_MAX_MESH_VERTS ||
            ne > WPU_GFX_MAX_MESH_TRIS || nt > WPU_GFX_MAX_MESH_TRIS)
            return WPU_S1F_GFX_ERR_PARAM;
        expected = 8u + 3u * nv + 2u * ne + 3u * nt;
        if (len != expected)
            return WPU_S1F_GFX_ERR_LENGTH;
        return WPU_S1F_ERR_OK;
    }
    case WPU_S1F_OP_GFX_MESH_BUILTIN:
        if (len != 8u)
            return WPU_S1F_GFX_ERR_LENGTH;
        if (gfx_rd32(payload) == 0u || payload[4] > WPU_GFX_MESH_MAX ||
            payload[5] != 0u || payload[6] != 0u || payload[7] != 0u)
            return WPU_S1F_GFX_ERR_PARAM;
        return WPU_S1F_ERR_OK;
    case WPU_S1F_OP_GFX_DESTROY:
        if (len != 8u)
            return WPU_S1F_GFX_ERR_LENGTH;
        if (gfx_rd32(payload) == 0u || gfx_rd32(payload + 4) == 0u)
            return WPU_S1F_GFX_ERR_PARAM;
        return WPU_S1F_ERR_OK;
    case WPU_S1F_OP_GFX_BEGIN_FRAME:
        if (len != 2u)
            return WPU_S1F_GFX_ERR_LENGTH;
        if (payload[0] > 15u)
            return WPU_S1F_GFX_ERR_PARAM;
        return WPU_S1F_ERR_OK;
    case WPU_S1F_OP_GFX_DRAW_WIRE:
        if (len != 12u)
            return WPU_S1F_GFX_ERR_LENGTH;
        if (gfx_rd32(payload) == 0u || gfx_rd32(payload + 4) == 0u ||
            payload[11] > 15u)
            return WPU_S1F_GFX_ERR_PARAM;
        return WPU_S1F_ERR_OK;
    case WPU_S1F_OP_GFX_DRAW_SOLID:
        if (len != 14u)
            return WPU_S1F_GFX_ERR_LENGTH;
        if (gfx_rd32(payload) == 0u || gfx_rd32(payload + 4) == 0u ||
            payload[11] > 15u || (payload[12] & 0xFEu) != 0u ||
            payload[13] != 0u)
            return WPU_S1F_GFX_ERR_PARAM;
        return WPU_S1F_ERR_OK;
    case WPU_S1F_OP_GFX_FLUSH_HGR:
        if (len != 4u)
            return WPU_S1F_GFX_ERR_LENGTH;
        if (payload[0] > 1u || payload[1] > WPU_GFX_SPAN_GAP_MAX ||
            payload[2] > 1u || payload[3] > WPU_GFX_WIRE_PG)
            return WPU_S1F_GFX_ERR_PARAM;
        return WPU_S1F_ERR_OK;
    case WPU_S1F_OP_GFX_INVALIDATE:
        if (len != 1u)
            return WPU_S1F_GFX_ERR_LENGTH;
        if (payload[0] > 2u)
            return WPU_S1F_GFX_ERR_PARAM;
        return WPU_S1F_ERR_OK;
    case WPU_S1F_OP_GFX_COMMIT:
        if (len != 5u)
            return WPU_S1F_GFX_ERR_LENGTH;
        if (payload[0] > 1u)
            return WPU_S1F_GFX_ERR_PARAM;
        return WPU_S1F_ERR_OK;
    default:
        return WPU_S1F_GFX_ERR_UNSUPPORTED;
    }
}

static uint8_t gfx_status_reply(wpu_gfx_slot1_reply_t *reply,
                                wpu_gfx_status_t st)
{
    reply->result = (uint32_t)st;
    reply->out = NULL;
    reply->out_len = 0u;
    reply->out_active = 0u;
    return gfx_map_status(st);
}

static void gfx_fill_info(uint8_t out[WPU_GFX_INFO_BYTES])
{
    memset(out, 0, WPU_GFX_INFO_BYTES);
    gfx_wr32(out + WPU_GFX_INFO_OFF_SIGNATURE, WPU_GFX_INFO_SIGNATURE);
    gfx_wr32(out + WPU_GFX_INFO_OFF_ABI, WPU_GFX_ABI_V1);
    gfx_wr16(out + WPU_GFX_INFO_OFF_WIDTH, (uint16_t)WPU_GFX_W);
    gfx_wr16(out + WPU_GFX_INFO_OFF_HEIGHT, (uint16_t)WPU_GFX_H);
    gfx_wr16(out + WPU_GFX_INFO_OFF_HGR_BYTES,
             (uint16_t)WPU_GFX_HGR_BYTES);
    out[WPU_GFX_INFO_OFF_HGR_PAGES] = (uint8_t)WPU_GFX_HGR_PAGES;
    out[WPU_GFX_INFO_OFF_SPAN_GAP] = (uint8_t)WPU_GFX_SPAN_MERGE_GAP;
    out[WPU_GFX_INFO_OFF_WHOLE_ROW] =
        (uint8_t)WPU_GFX_SPAN_WHOLE_ROW_DEFAULT;
    out[WPU_GFX_INFO_OFF_FLAGS] =
        (uint8_t)(WPU_GFX_INFO_FLAG_HGR | WPU_GFX_INFO_FLAG_DUAL_N2 |
                  WPU_GFX_INFO_FLAG_ZBUF16 |
                  WPU_GFX_INFO_FLAG_GAP4_DEFAULT | WPU_GFX_INFO_FLAG_MAZE |
                  WPU_GFX_INFO_FLAG_CUSTOM_MESH |
                  WPU_GFX_INFO_FLAG_PG_STREAM);
    gfx_wr16(out + WPU_GFX_INFO_OFF_MAX_SLOTS, (uint16_t)WPU_GFX_MAX_SLOTS);
    gfx_wr16(out + WPU_GFX_INFO_OFF_MAX_VERTS,
             (uint16_t)WPU_GFX_MAX_MESH_VERTS);
    gfx_wr16(out + WPU_GFX_INFO_OFF_MAX_TRIS,
             (uint16_t)WPU_GFX_MAX_MESH_TRIS);
    gfx_wr16(out + WPU_GFX_INFO_OFF_MAX_TEXELS,
             (uint16_t)WPU_GFX_MAX_TEXELS);
    gfx_wr16(out + WPU_GFX_INFO_OFF_ZBITS, 16u);
    gfx_wr32(out + WPU_GFX_INFO_OFF_MAX_SPAN, WPU_GFX_SLOT1_OUT_MAX);
}

static uint8_t gfx_exec_mesh_create(const uint8_t *payload,
                                    wpu_gfx_slot1_reply_t *reply)
{
    uint32_t owner = gfx_rd32(payload);
    uint8_t nv = payload[4];
    uint8_t ne = payload[5];
    uint8_t nt = payload[6];
    const uint8_t *verts = payload + 8;
    const uint8_t *edges = verts + 3u * (uint32_t)nv;
    const uint8_t *tris = edges + 2u * (uint32_t)ne;
    uint32_t handle = 0u;
    wpu_gfx_status_t st;

    st = wpu_gfx_mesh_create(&wpu_gfx_arena, owner,
                             (const int8_t (*)[3])(const void *)verts,
                             nv, edges, ne, tris, nt, &handle);
    if (st != WPU_GFX_OK)
        return gfx_status_reply(reply, st);
    reply->result = handle;
    return WPU_S1F_ERR_OK;
}

static uint8_t gfx_exec_builtin(const uint8_t *payload,
                                wpu_gfx_slot1_reply_t *reply)
{
    uint32_t owner = gfx_rd32(payload);
    uint8_t mesh_id = payload[4];
    uint32_t handle = 0u;
    wpu_gfx_status_t st;

    if (mesh_id == WPU_GFX_MESH_MAZE) {
        static const int8_t seed_v[1][3] = { { 0, 0, 0 } };

        /* A real generation-tagged mesh slot backs the handle; draw
         * commands route this handle to wpu_gfx_render_maze(frame). */
        st = wpu_gfx_mesh_create(&wpu_gfx_arena, owner, seed_v, 1u,
                                 NULL, 0u, NULL, 0u, &handle);
        if (st != WPU_GFX_OK)
            return gfx_status_reply(reply, st);
        s_gfx.maze_slot_mask |=
            (uint16_t)(1u << WPU_GFX_HANDLE_SLOT(handle));
    } else {
        st = wpu_gfx_builtin_mesh(&wpu_gfx_arena, owner, mesh_id, &handle);
        if (st != WPU_GFX_OK)
            return gfx_status_reply(reply, st);
    }
    reply->result = handle;
    return WPU_S1F_ERR_OK;
}

static uint8_t gfx_exec_draw(uint8_t op, const uint8_t *payload,
                             wpu_gfx_slot1_reply_t *reply)
{
    uint32_t owner = gfx_rd32(payload);
    uint32_t handle = gfx_rd32(payload + 4);
    uint8_t ax = payload[8];
    uint8_t ay = payload[9];
    uint8_t az = payload[10];
    uint8_t color = payload[11];
    wpu_gfx_status_t st;

    st = wpu_gfx_validate(&wpu_gfx_arena, owner, handle,
                          WPU_GFX_KIND_MESH);
    if (st != WPU_GFX_OK)
        return gfx_status_reply(reply, st);
    if ((s_gfx.maze_slot_mask &
         (uint16_t)(1u << WPU_GFX_HANDLE_SLOT(handle))) != 0u) {
        wpu_gfx_render_maze(&wpu_gfx_arena, s_gfx.frame);
    } else if (op == WPU_S1F_OP_GFX_DRAW_WIRE) {
        wpu_gfx_draw_wireframe(&wpu_gfx_arena, owner, handle,
                               ax, ay, az, color);
    } else {
        int use_bayer = (payload[12] & 1u) != 0u;
        wpu_gfx_draw_solid(&wpu_gfx_arena, owner, handle,
                           ax, ay, az, color, use_bayer);
    }
    reply->result = 0u;
    return WPU_S1F_ERR_OK;
}

static uint8_t gfx_exec_flush(const uint8_t *payload,
                              wpu_gfx_slot1_reply_t *reply)
{
    uint8_t page = payload[0];
    uint8_t gap = payload[1];
    int whole_row = payload[2] != 0u;
    uint8_t wire_mode = payload[3];
    wpu_gfx_status_t st;
    size_t needed = 0u;
    size_t n;

    st = wpu_gfx_set_span_mode(&wpu_gfx_arena, gap, whole_row);
    if (st != WPU_GFX_OK)
        return gfx_status_reply(reply, st);
    s_gfx.submit_failed = 0u;
    s_gfx.last_seq = 0u;
    s_gfx.submit_len = 0u;
    n = wpu_gfx_flush_page_mode(&wpu_gfx_arena, &s_gfx.hal, page,
                                wire_mode, wpu_gfx_slot1_out,
                                WPU_GFX_SLOT1_OUT_MAX, &needed);
    if (n == 0u) {
        if (needed > WPU_GFX_SLOT1_OUT_MAX) {
            reply->result = (uint32_t)needed;
            return WPU_S1F_GFX_ERR_RANGE;
        }
        if (needed != 0u) {
            /* HAL submit failed (BUSY/ERR): core left shadow/frames
             * untouched; report retryable BUSY and needed byte count. */
            reply->result = (uint32_t)needed;
            return s_gfx.submit_failed ? WPU_S1F_GFX_ERR_BUSY
                                       : WPU_S1F_GFX_ERR_RANGE;
        }
        reply->result = 0u;
        return WPU_S1F_ERR_OK;
    }
    if (n > 0xFFFFu) {
        reply->result = (uint32_t)n;
        return WPU_S1F_GFX_ERR_RANGE;
    }
    reply->result = (uint32_t)n;
    reply->out = wpu_gfx_slot1_out;
    reply->out_len = (uint16_t)n;
    reply->out_active = 1u;
    return WPU_S1F_ERR_OK;
}

static uint8_t gfx_exec_commit(const uint8_t *payload,
                               wpu_gfx_slot1_reply_t *reply)
{
    uint8_t page = payload[0];
    uint32_t seq = gfx_rd32(payload + 1u);
    wpu_gfx_status_t st = wpu_gfx_commit_pending(&wpu_gfx_arena, page, seq);

    if (st != WPU_GFX_OK)
        return gfx_status_reply(reply, st);
    s_gfx.submit_failed = 0u;
    reply->result = 0u;
    return WPU_S1F_ERR_OK;
}

uint8_t wpu_gfx_slot1_exec(uint8_t op, const uint8_t *payload, uint32_t len,
                          wpu_gfx_slot1_reply_t *reply)
{
    uint8_t code;

    if (reply == NULL)
        return WPU_S1F_GFX_ERR_PARAM;
    memset(reply, 0, sizeof *reply);
    gfx_ensure_init();
    code = wpu_gfx_slot1_valid_args(op, payload, len);
    if (code != WPU_S1F_ERR_OK)
        return code;
    switch (op) {
    case WPU_S1F_OP_GFX_INFO:
        gfx_fill_info(wpu_gfx_slot1_out);
        reply->result = WPU_GFX_ABI_V1;
        reply->out = wpu_gfx_slot1_out;
        reply->out_len = WPU_GFX_INFO_BYTES;
        reply->out_active = 1u;
        return WPU_S1F_ERR_OK;
    case WPU_S1F_OP_GFX_MESH_CREATE:
        return gfx_exec_mesh_create(payload, reply);
    case WPU_S1F_OP_GFX_MESH_BUILTIN:
        return gfx_exec_builtin(payload, reply);
    case WPU_S1F_OP_GFX_DESTROY: {
        uint32_t owner = gfx_rd32(payload);
        uint32_t handle = gfx_rd32(payload + 4);
        wpu_gfx_status_t st = wpu_gfx_mesh_destroy(&wpu_gfx_arena,
                                                   owner, handle);
        if (st != WPU_GFX_OK)
            return gfx_status_reply(reply, st);
        s_gfx.maze_slot_mask &=
            (uint16_t)~(1u << WPU_GFX_HANDLE_SLOT(handle));
        reply->result = 0u;
        return WPU_S1F_ERR_OK;
    }
    case WPU_S1F_OP_GFX_BEGIN_FRAME:
        wpu_gfx_clear(&wpu_gfx_arena, payload[0]);
        s_gfx.frame = payload[1];
        reply->result = 0u;
        return WPU_S1F_ERR_OK;
    case WPU_S1F_OP_GFX_DRAW_WIRE:
    case WPU_S1F_OP_GFX_DRAW_SOLID:
        return gfx_exec_draw(op, payload, reply);
    case WPU_S1F_OP_GFX_FLUSH_HGR:
        return gfx_exec_flush(payload, reply);
    case WPU_S1F_OP_GFX_COMMIT:
        return gfx_exec_commit(payload, reply);
    case WPU_S1F_OP_GFX_INVALIDATE:
        if (payload[0] == 0u)
            wpu_gfx_invalidate_page(&wpu_gfx_arena, 0u);
        else if (payload[0] == 1u)
            wpu_gfx_invalidate_page(&wpu_gfx_arena, 1u);
        else
            wpu_gfx_invalidate_all(&wpu_gfx_arena);
        reply->result = 0u;
        return WPU_S1F_ERR_OK;
    default:
        return WPU_S1F_GFX_ERR_UNSUPPORTED;
    }
}

static wpu_gfx_submit_status_t gfx_hal_submit(wpu_gfx_hal_t *hal,
                                              const uint8_t *spans,
                                              size_t len, uint32_t seq)
{
    wpu_gfx_slot1_state_t *st;

    if (hal == NULL || hal->ctx == NULL)
        return WPU_GFX_SUBMIT_ERR;
    st = (wpu_gfx_slot1_state_t *)hal->ctx;
    /* A2-4305 HAL contract: an older submitted batch that has not been
     * committed via GFX_COMMIT still owns the transport; reject direct
     * submit with BUSY. Normal GFX_FLUSH_HGR path abandons/invalidates a
     * prior pending batch in the core before invoking submit. */
    if (wpu_gfx_has_pending(&wpu_gfx_arena)) {
        st->submit_failed = 1u;
        return WPU_GFX_SUBMIT_BUSY;
    }
    if (spans == NULL || len == 0u || len > WPU_GFX_SLOT1_OUT_MAX ||
        seq == 0u) {
        st->submit_failed = 1u;
        return WPU_GFX_SUBMIT_ERR;
    }
    if (spans != wpu_gfx_slot1_out)
        memcpy(wpu_gfx_slot1_out, spans, len);
    st->submit_failed = 0u;
    st->last_seq = seq;
    st->submit_len = (uint32_t)len;
    return WPU_GFX_SUBMIT_OK;
}

static wpu_gfx_poll_status_t gfx_hal_poll(wpu_gfx_hal_t *hal, uint32_t seq)
{
    wpu_gfx_slot1_state_t *st;

    if (hal == NULL || hal->ctx == NULL)
        return WPU_GFX_POLL_ERR;
    st = (wpu_gfx_slot1_state_t *)hal->ctx;
    /* A2-4305: pending/uncommitted batch never polls DONE; GFX_COMMIT
     * clears pending_valid so the matching sequence transitions to DONE. */
    if (wpu_gfx_has_pending(&wpu_gfx_arena))
        return WPU_GFX_POLL_PENDING;
    if (seq == 0u || seq == st->last_seq)
        return WPU_GFX_POLL_DONE;
    return WPU_GFX_POLL_PENDING;
}

static void gfx_hal_cancel(wpu_gfx_hal_t *hal, uint32_t seq)
{
    wpu_gfx_slot1_state_t *st;

    if (hal == NULL || hal->ctx == NULL)
        return;
    st = (wpu_gfx_slot1_state_t *)hal->ctx;
    if (seq == 0u || seq == st->last_seq) {
        wpu_gfx_abort_pending(&wpu_gfx_arena);
        st->last_seq = 0u;
        st->submit_len = 0u;
    }
}

wpu_gfx_hal_t *wpu_gfx_slot1_hal(void)
{
    gfx_ensure_init();
    return &s_gfx.hal;
}
