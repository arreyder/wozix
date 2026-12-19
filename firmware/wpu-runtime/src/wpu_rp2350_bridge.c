/* wpu_rp2350_bridge.c — see wpu_rp2350_bridge.h.
 *
 * Error-propagation contract: a rejected command never changes the
 * published module set -- a malformed or aborted load only discards its
 * own staging state (A2-1823), and a rejected EXEC never reads arena
 * bytes beyond the module's mem_ceiling.  It never emits a partial frame
 * (wpu_proto_send drops whole frames) and leaves every loaded module
 * executable.  Frame-level corruption (bad CRC, bad version/type/length)
 * is answered by the proto layer with WPU_T_FAULT and a resync before the
 * hook ever runs.
 */
#include <string.h>

#include "wpu_rp2350_bridge.h"

static void reply_err(wpu_proto_t *p, wpu_ring_t *tx, uint8_t type,
                      uint8_t seq, uint8_t status, uint8_t subcode)
{
    (void)wpu_proto_send(p, tx, WPU_BR_RSP(type), seq, status, &subcode, 1u);
}

static void reply_ok(wpu_proto_t *p, wpu_ring_t *tx, uint8_t type,
                     uint8_t seq)
{
    (void)wpu_proto_send(p, tx, WPU_BR_RSP(type), seq, WPU_BST_OK, NULL, 0u);
}

static void clear_exec(wpu_bridge_t *b);

static int find_slot(const wpu_bridge_t *b, uint32_t module_id)
{
    uint32_t i;

    for (i = 0; i < WPU_BRIDGE_SLOTS; i++) {
        if (b->slots[i].len != 0u && b->slots[i].loaded &&
            b->slots[i].module_id == module_id)
            return (int)i;
    }
    return -1;
}

static void clear_slot(wpu_bridge_t *b, uint32_t idx)
{
    memset(b->slots[idx].image, 0, sizeof b->slots[idx].image);
    b->slots[idx].module_id = 0u;
    b->slots[idx].len = 0u;
    b->slots[idx].loaded = 0u;
    b->slots[idx].flags = 0u;
    b->slots[idx].exec_count = 0u;
}

/* --- multi-frame EXEC staging (A2-1598) -------------------------------- */

static int exec_err(wpu_bridge_t *b, wpu_proto_t *p, wpu_ring_t *tx,
                    uint8_t type, uint8_t seq, uint8_t status, uint8_t sub)
{
    clear_exec(b);
    reply_err(p, tx, type, seq, status, sub);
    return 1;
}

static int on_exec_begin(wpu_bridge_t *b, wpu_proto_t *p, wpu_ring_t *tx,
                         uint8_t seq, const uint8_t *pl, uint16_t len)
{
    int idx;
    const wpu_bridge_slot_t *s;
    wpu_header_t hdr;
    const uint8_t *code = NULL;
    uint32_t in_len, out_len;

    if (len != 8u) {
        return exec_err(b, p, tx, WPU_BR_T_EXEC_BEGIN, seq,
                        WPU_BST_BAD_PAYLOAD, WPU_OK);
    }
    if (b->loading || b->exec_staging) {
        return exec_err(b, p, tx, WPU_BR_T_EXEC_BEGIN, seq, WPU_BST_BAD_STATE,
                        WPU_OK);
    }
    idx = find_slot(b, wpu_rd32(pl));
    if (idx < 0 || !b->slots[idx].loaded) {
        return exec_err(b, p, tx, WPU_BR_T_EXEC_BEGIN, seq, WPU_BST_NO_MODULE,
                        WPU_OK);
    }
    s = &b->slots[idx];
    in_len = wpu_rd16(pl + 4);
    out_len = wpu_rd16(pl + 6);
    if (in_len > WPU_BRIDGE_EXEC_MAX ||
        out_len > WPU_BRIDGE_EXEC_OUT_STREAM_MAX) {
        return exec_err(b, p, tx, WPU_BR_T_EXEC_BEGIN, seq, WPU_BST_OVERFLOW,
                        WPU_OK);
    }
    if (wpu_parse_header(s->image, s->len, &hdr, &code) != WPU_OK ||
        code == NULL) {
        return exec_err(b, p, tx, WPU_BR_T_EXEC_BEGIN, seq, WPU_BST_VERIFY,
                        WPU_ERR_FORMAT);
    }
    if (hdr.fuel_budget > b->fuel_cap) {
        return exec_err(b, p, tx, WPU_BR_T_EXEC_BEGIN, seq, WPU_BST_FUEL,
                        WPU_ERR_FUEL);
    }
    if ((size_t)hdr.mem_ceiling > b->mem_cap || in_len > hdr.mem_ceiling ||
        out_len > hdr.mem_ceiling) {
        return exec_err(b, p, tx, WPU_BR_T_EXEC_BEGIN, seq, WPU_BST_OVERFLOW,
                        WPU_OK);
    }
    /* Deterministic arena for the staged run; chunks fill [0, in_len).
     * A fresh BEGIN discards any output still awaiting EXEC_READ. */
    memset(b->mem, 0, hdr.mem_ceiling);
    b->exec_out_staged = 0u;
    b->exec_out_got = 0u;
    b->exec_staging = 1u;
    b->exec_id = wpu_rd32(pl);
    b->exec_in_len = in_len;
    b->exec_out_len = (uint16_t)out_len;
    b->exec_got = 0u;
    reply_ok(p, tx, WPU_BR_T_EXEC_BEGIN, seq);
    return 1;
}

static int on_exec_chunk(wpu_bridge_t *b, wpu_proto_t *p, wpu_ring_t *tx,
                         uint8_t seq, const uint8_t *pl, uint16_t len)
{
    uint16_t off, n;

    if (!b->exec_staging) {
        return exec_err(b, p, tx, WPU_BR_T_EXEC_CHUNK, seq, WPU_BST_BAD_STATE,
                        WPU_OK);
    }
    if (len < 3u || len > 2u + WPU_BRIDGE_EXEC_CHUNK_MAX) {
        return exec_err(b, p, tx, WPU_BR_T_EXEC_CHUNK, seq,
                        WPU_BST_BAD_PAYLOAD, WPU_OK);
    }
    off = wpu_rd16(pl);
    n = (uint16_t)(len - 2u);
    if ((uint32_t)off != b->exec_got) {
        return exec_err(b, p, tx, WPU_BR_T_EXEC_CHUNK, seq, WPU_BST_BAD_OFFSET,
                        WPU_OK);
    }
    if ((uint32_t)off + (uint32_t)n > b->exec_in_len) {
        return exec_err(b, p, tx, WPU_BR_T_EXEC_CHUNK, seq, WPU_BST_OVERFLOW,
                        WPU_OK);
    }
    memcpy(b->mem + off, pl + 2, n);
    b->exec_got += n;
    reply_ok(p, tx, WPU_BR_T_EXEC_CHUNK, seq);
    return 1;
}

static int on_exec_end(wpu_bridge_t *b, wpu_proto_t *p, wpu_ring_t *tx,
                       uint8_t seq, const uint8_t *pl, uint16_t len)
{
    int idx;
    const wpu_bridge_slot_t *s;
    wpu_header_t hdr;
    const uint8_t *code = NULL;
    uint32_t result = 0u;
    int err;

    (void)pl;
    if (len != 0u) {
        return exec_err(b, p, tx, WPU_BR_T_EXEC_END, seq, WPU_BST_BAD_PAYLOAD,
                        WPU_OK);
    }
    if (!b->exec_staging) {
        return exec_err(b, p, tx, WPU_BR_T_EXEC_END, seq, WPU_BST_BAD_STATE,
                        WPU_OK);
    }
    if (b->exec_got != b->exec_in_len) {
        return exec_err(b, p, tx, WPU_BR_T_EXEC_END, seq, WPU_BST_TRUNCATED,
                        WPU_OK);
    }
    idx = find_slot(b, b->exec_id);
    if (idx < 0 || !b->slots[idx].loaded) {
        return exec_err(b, p, tx, WPU_BR_T_EXEC_END, seq, WPU_BST_NO_MODULE,
                        WPU_OK);
    }
    s = &b->slots[idx];
    if (wpu_parse_header(s->image, s->len, &hdr, &code) != WPU_OK ||
        code == NULL) {
        return exec_err(b, p, tx, WPU_BR_T_EXEC_END, seq, WPU_BST_VERIFY,
                        WPU_ERR_FORMAT);
    }
    if (hdr.fuel_budget > b->fuel_cap) {
        return exec_err(b, p, tx, WPU_BR_T_EXEC_END, seq, WPU_BST_FUEL,
                        WPU_ERR_FUEL);
    }
    err = wpu_vm_run(s->image, s->len, b->mem, b->mem_cap, &b->vm,
                     b->exec_in_len, &result);
    if (err != WPU_OK) {
        b->execs_failed++;
        return exec_err(b, p, tx, WPU_BR_T_EXEC_END, seq,
                        err == WPU_ERR_FUEL ? WPU_BST_FUEL : WPU_BST_VM_FAULT,
                        (uint8_t)err);
    }
    {
        uint8_t out[WPU_PAYLOAD_MAX];
        uint16_t max_out = b->exec_out_len;
        uint32_t actual = (hdr.caps & WPU_CAP_OUT_LEN) != 0u
                              ? result
                              : (uint32_t)max_out;
        uint16_t rsp_len;

        /* A variable-length module reports its produced length as the
         * result; it may not exceed the declared max_out_len.  Fixed
         * modules keep the A2-1602 contract (exactly max_out_len). */
        if (actual > max_out) {
            b->execs_failed++;
            return exec_err(b, p, tx, WPU_BR_T_EXEC_END, seq,
                            WPU_BST_OVERFLOW, WPU_OK);
        }
        wpu_wr32(out, result);
        if (max_out <= WPU_BRIDGE_EXEC_OUT_MAX) {
            /* Inline legacy shape: result + the actual bytes. */
            if (actual != 0u) {
                memcpy(out + 4, b->mem, actual);
            }
            rsp_len = (uint16_t)(4u + actual);
        } else {
            /* Staged shape: result + the actual length, then EXEC_READ
             * drains exactly those bytes from offset 0. */
            wpu_wr16(out + 4, (uint16_t)actual);
            rsp_len = 6u;
        }
        if (!wpu_proto_send(p, tx, WPU_BR_RSP(WPU_BR_T_EXEC_END), seq,
                            WPU_BST_OK, out, rsp_len)) {
            b->execs_failed++;
            clear_exec(b);
            return 1;
        }
        if (max_out > WPU_BRIDGE_EXEC_OUT_MAX) {
            b->exec_staging = 0u;
            b->exec_got = 0u;
            b->exec_out_staged = 1u;
            b->exec_out_got = 0u;
            b->exec_out_len = (uint16_t)actual;
        } else {
            clear_exec(b);
        }
    }
    b->execs_ok++;
    if (b->slots[idx].exec_count < 0xFFFFu) {
        b->slots[idx].exec_count++;
    }
    return 1;
}

/* EXEC_READ: drain staged output in strictly increasing offset order.
 * A rejected read (bad offset/length) leaves the staged output intact so
 * the caller can retry; a completed drain clears the exec state. */
static int on_exec_read(wpu_bridge_t *b, wpu_proto_t *p, wpu_ring_t *tx,
                        uint8_t seq, const uint8_t *pl, uint16_t len)
{
    uint8_t out[2u + WPU_BRIDGE_EXEC_READ_MAX];
    uint16_t off, req, n;

    if (len != 4u) {
        reply_err(p, tx, WPU_BR_T_EXEC_READ, seq, WPU_BST_BAD_PAYLOAD,
                  WPU_OK);
        return 1;
    }
    if (!b->exec_out_staged) {
        reply_err(p, tx, WPU_BR_T_EXEC_READ, seq, WPU_BST_BAD_STATE, WPU_OK);
        return 1;
    }
    off = wpu_rd16(pl);
    req = wpu_rd16(pl + 2);
    if (req == 0u || req > WPU_BRIDGE_EXEC_READ_MAX) {
        reply_err(p, tx, WPU_BR_T_EXEC_READ, seq, WPU_BST_BAD_PAYLOAD,
                  WPU_OK);
        return 1;
    }
    if ((uint32_t)off != b->exec_out_got || off >= b->exec_out_len) {
        reply_err(p, tx, WPU_BR_T_EXEC_READ, seq, WPU_BST_BAD_OFFSET, WPU_OK);
        return 1;
    }
    n = (uint16_t)(b->exec_out_len - off);
    if (n > req) {
        n = req;
    }
    wpu_wr16(out, off);
    memcpy(out + 2, b->mem + off, n);
    if (!wpu_proto_send(p, tx, WPU_BR_RSP(WPU_BR_T_EXEC_READ), seq,
                        WPU_BST_OK, out, (uint16_t)(2u + n))) {
        clear_exec(b);
        return 1;
    }
    b->exec_out_got = (uint16_t)(off + n);
    if (b->exec_out_got == b->exec_out_len) {
        clear_exec(b);
    }
    return 1;
}

static int bridge_hook(void *ctx, wpu_proto_t *p, wpu_ring_t *tx,
                       uint8_t type, uint8_t seq, const uint8_t *payload,
                       uint16_t len);

/* Discard an in-flight load.  A2-1823: the staged image is the only state
 * this touches -- the reserved target slot is left exactly as published. */
static void abort_load(wpu_bridge_t *b)
{
    b->loading = 0u;
    b->load_slot = 0u;
    b->load_total = 0u;
    b->load_got = 0u;
    b->load_id = 0u;
}

static void clear_exec(wpu_bridge_t *b)
{
    b->exec_staging = 0u;
    b->exec_out_staged = 0u;
    b->exec_out_len = 0u;
    b->exec_out_got = 0u;
    b->exec_id = 0u;
    b->exec_in_len = 0u;
    b->exec_got = 0u;
}

void wpu_bridge_init(wpu_bridge_t *b, uint8_t *mem, size_t mem_cap,
                     uint32_t fuel_cap)
{
    if (b == NULL)
        return;
    memset(b, 0, sizeof *b);
    b->mem = mem;
    b->mem_cap = mem_cap;
    b->fuel_cap = fuel_cap != 0u ? fuel_cap : WPU_FUEL_MAX;
    if (mem != NULL && mem_cap != 0u)
        memset(mem, 0, mem_cap);
}

int wpu_bridge_attach(wpu_bridge_t *b, wpu_proto_t *p)
{
    if (b == NULL || p == NULL)
        return -1;
    p->hook_ctx = b;
    p->hook_mask = WPU_BR_HOOK_MASK;
    p->hook = bridge_hook;
    return 0;
}

void wpu_bridge_reset_all(wpu_bridge_t *b)
{
    uint32_t i;

    if (b == NULL)
        return;
    for (i = 0; i < WPU_BRIDGE_SLOTS; i++)
        clear_slot(b, i);
    abort_load(b);
    clear_exec(b);
    b->evict_next = 0u;
    if (b->mem != NULL && b->mem_cap != 0u)
        memset(b->mem, 0, b->mem_cap);
}

static int on_load_begin(wpu_bridge_t *b, wpu_proto_t *p, wpu_ring_t *tx,
                         uint8_t seq, const uint8_t *pl, uint16_t len)
{
    uint32_t total;
    uint32_t idx;
    uint32_t tries;

    if (len != 6u) {
        reply_err(p, tx, WPU_BR_T_LOAD_BEGIN, seq, WPU_BST_BAD_PAYLOAD,
                  WPU_OK);
        return 1;
    }
    if (b->loading || b->exec_staging) {
        reply_err(p, tx, WPU_BR_T_LOAD_BEGIN, seq, WPU_BST_BAD_STATE, WPU_OK);
        return 1;
    }
    total = wpu_rd16(pl + 4);
    if (total == 0u || total > WPU_BRIDGE_MOD_MAX) {
        reply_err(p, tx, WPU_BR_T_LOAD_BEGIN, seq, WPU_BST_OVERFLOW, WPU_OK);
        return 1;
    }

    /* Deterministic target reservation (A2-1597/A2-1823): a published
     * copy of this id is replaced in place (no duplicate entries),
     * otherwise the first empty slot, otherwise round-robin eviction.
     * The slot is only *reserved* here; nothing is cleared or evicted
     * until LOAD_END verifies the staged image and publishes it. */
    idx = WPU_BRIDGE_SLOTS;
    for (tries = 0; tries < WPU_BRIDGE_SLOTS; tries++) {
        uint32_t cand = (b->evict_next + tries) % WPU_BRIDGE_SLOTS;

        if (b->slots[cand].loaded &&
            b->slots[cand].module_id == wpu_rd32(pl)) {
            idx = cand;
            break;
        }
    }
    if (idx == WPU_BRIDGE_SLOTS) {
        for (tries = 0; tries < WPU_BRIDGE_SLOTS; tries++) {
            uint32_t cand = (b->evict_next + tries) % WPU_BRIDGE_SLOTS;

            if (b->slots[cand].len == 0u) {
                idx = cand;
                break;
            }
        }
    }
    if (idx == WPU_BRIDGE_SLOTS)
        idx = b->evict_next % WPU_BRIDGE_SLOTS;

    b->loading = 1u;
    b->load_slot = (uint8_t)idx;
    b->load_total = (uint16_t)total;
    b->load_got = 0u;
    b->load_id = wpu_rd32(pl);
    reply_ok(p, tx, WPU_BR_T_LOAD_BEGIN, seq);
    return 1;
}

static int on_load_chunk(wpu_bridge_t *b, wpu_proto_t *p, wpu_ring_t *tx,
                         uint8_t seq, const uint8_t *pl, uint16_t len)
{
    uint16_t off;

    if (!b->loading) {
        reply_err(p, tx, WPU_BR_T_LOAD_CHUNK, seq, WPU_BST_BAD_STATE, WPU_OK);
        return 1;
    }
    if (len < 2u) {
        reply_err(p, tx, WPU_BR_T_LOAD_CHUNK, seq, WPU_BST_BAD_PAYLOAD,
                  WPU_OK);
        return 1;
    }
    off = wpu_rd16(pl);
    if (off != b->load_got) {
        /* Out-of-order chunk: reject it, keep the in-flight load intact. */
        reply_err(p, tx, WPU_BR_T_LOAD_CHUNK, seq, WPU_BST_BAD_OFFSET, WPU_OK);
        return 1;
    }
    if ((uint32_t)off + (len - 2u) > b->load_total) {
        /* Chunk overruns the declared image: abort the load whole. */
        abort_load(b);
        reply_err(p, tx, WPU_BR_T_LOAD_CHUNK, seq, WPU_BST_OVERFLOW, WPU_OK);
        return 1;
    }
    if (len > 2u)
        memcpy(b->load_image + off, pl + 2, len - 2u);
    b->load_got = (uint16_t)(off + (len - 2u));
    reply_ok(p, tx, WPU_BR_T_LOAD_CHUNK, seq);
    return 1;
}

static int on_load_end(wpu_bridge_t *b, wpu_proto_t *p, wpu_ring_t *tx,
                       uint8_t seq, const uint8_t *pl, uint16_t len)
{
    wpu_bridge_slot_t *s;
    int err;

    (void)pl;
    if (len != 0u) {
        reply_err(p, tx, WPU_BR_T_LOAD_END, seq, WPU_BST_BAD_PAYLOAD, WPU_OK);
        return 1;
    }
    if (!b->loading) {
        reply_err(p, tx, WPU_BR_T_LOAD_END, seq, WPU_BST_BAD_STATE, WPU_OK);
        return 1;
    }
    if (b->load_got != b->load_total) {
        abort_load(b);
        b->loads_rejected++;
        reply_err(p, tx, WPU_BR_T_LOAD_END, seq, WPU_BST_TRUNCATED, WPU_OK);
        return 1;
    }
    /* Verify the staged image, not the live slot: until this passes the
     * published set is untouched, so a rejected upload cannot evict or
     * corrupt the module it was meant to replace. */
    err = wpu_verify(b->load_image, b->load_total);
    if (err != WPU_OK) {
        abort_load(b);
        b->loads_rejected++;
        reply_err(p, tx, WPU_BR_T_LOAD_END, seq, WPU_BST_VERIFY,
                  (uint8_t)err);
        return 1;
    }
    /* Atomic publish: now (and only now) the reserved slot is cleared and
     * filled, and the eviction cursor advances -- a failed load never
     * changes which slot the next successful load replaces. */
    s = &b->slots[b->load_slot];
    clear_slot(b, b->load_slot);
    memcpy(s->image, b->load_image, b->load_total);
    s->module_id = b->load_id;
    s->len = b->load_total;
    s->loaded = 1u;
    s->flags = WPU_BR_LIST_FLAG_LOADED;
    s->exec_count = 0u;
    b->evict_next = (uint8_t)((b->load_slot + 1u) % WPU_BRIDGE_SLOTS);
    /* Success: end the load without clearing the published slot. */
    b->loading = 0u;
    b->load_slot = 0u;
    b->load_total = 0u;
    b->load_got = 0u;
    b->load_id = 0u;
    b->loads_ok++;
    reply_ok(p, tx, WPU_BR_T_LOAD_END, seq);
    return 1;
}

static int on_exec(wpu_bridge_t *b, wpu_proto_t *p, wpu_ring_t *tx,
                   uint8_t seq, const uint8_t *pl, uint16_t len)
{
    int idx;
    const wpu_bridge_slot_t *s;
    wpu_header_t hdr;
    const uint8_t *code = NULL;
    uint16_t in_len, out_len;
    uint32_t result = 0u;
    int err;

    if (len < 8u) {
        reply_err(p, tx, WPU_BR_T_EXEC, seq, WPU_BST_BAD_PAYLOAD, WPU_OK);
        return 1;
    }
    /* A single-frame EXEC reuses the arena: drop any staged output. */
    if (b->exec_out_staged) {
        clear_exec(b);
    }
    idx = find_slot(b, wpu_rd32(pl));
    if (idx < 0) {
        reply_err(p, tx, WPU_BR_T_EXEC, seq, WPU_BST_NO_MODULE, WPU_OK);
        return 1;
    }
    s = &b->slots[idx];
    in_len = wpu_rd16(pl + 4);
    out_len = wpu_rd16(pl + 6);
    if ((uint32_t)len != 8u + in_len) {
        reply_err(p, tx, WPU_BR_T_EXEC, seq, WPU_BST_BAD_PAYLOAD, WPU_OK);
        return 1;
    }
    if (b->mem == NULL || (size_t)in_len > b->mem_cap ||
        (size_t)out_len > WPU_BRIDGE_EXEC_OUT_MAX ||
        (size_t)out_len > b->mem_cap) {
        b->execs_failed++;
        reply_err(p, tx, WPU_BR_T_EXEC, seq, WPU_BST_OVERFLOW, WPU_OK);
        return 1;
    }

    /* Fuel gate: the module header budget must fit the bridge cap.  The
     * image was verified at load, so parse cannot fail; stay defensive. */
    if (wpu_parse_header(s->image, s->len, &hdr, &code) != WPU_OK ||
        code == NULL) {
        b->execs_failed++;
        reply_err(p, tx, WPU_BR_T_EXEC, seq, WPU_BST_VERIFY, WPU_ERR_FORMAT);
        return 1;
    }
    if (hdr.fuel_budget > b->fuel_cap) {
        b->execs_failed++;
        reply_err(p, tx, WPU_BR_T_EXEC, seq, WPU_BST_FUEL, WPU_ERR_FUEL);
        return 1;
    }
    /* The ceiling bounds both the input window and the output slice that
     * is read back from the arena; out_len > ceiling would copy bytes a
     * previous job left above this module's ceiling (GitHub #17). */
    if ((size_t)hdr.mem_ceiling > b->mem_cap ||
        (size_t)in_len > hdr.mem_ceiling ||
        (size_t)out_len > hdr.mem_ceiling) {
        b->execs_failed++;
        reply_err(p, tx, WPU_BR_T_EXEC, seq, WPU_BST_OVERFLOW, WPU_OK);
        return 1;
    }

    /* Deterministic arena: seed input at 0, zero the rest of the ceiling. */
    memset(b->mem, 0, hdr.mem_ceiling);
    if (in_len != 0u)
        memcpy(b->mem, pl + 8, in_len);

    err = wpu_vm_run(s->image, s->len, b->mem, b->mem_cap, &b->vm,
                     (uint32_t)in_len, &result);
    if (err != WPU_OK) {
        b->execs_failed++;
        reply_err(p, tx, WPU_BR_T_EXEC, seq,
                  err == WPU_ERR_FUEL ? WPU_BST_FUEL : WPU_BST_VM_FAULT,
                  (uint8_t)err);
        return 1;
    }

    {
        uint8_t out[WPU_PAYLOAD_MAX];

        wpu_wr32(out, result);
        if (out_len != 0u)
            memcpy(out + 4, b->mem, out_len);
        if (!wpu_proto_send(p, tx, WPU_BR_RSP(WPU_BR_T_EXEC), seq,
                            WPU_BST_OK, out, (uint16_t)(4u + out_len))) {
            b->execs_failed++;
            return 1;
        }
    }
    b->execs_ok++;
    if (b->slots[idx].exec_count < 0xFFFFu)
        b->slots[idx].exec_count++;
    return 1;
}

static int on_list_modules(wpu_bridge_t *b, wpu_proto_t *p, wpu_ring_t *tx,
                           uint8_t seq, const uint8_t *pl, uint16_t len)
{
    uint8_t out[WPU_PAYLOAD_MAX];
    uint32_t i;
    uint16_t n = 2u;
    uint8_t count = 0u;

    (void)pl;
    if (len != 0u) {
        reply_err(p, tx, WPU_BR_T_LIST_MODULES, seq, WPU_BST_BAD_PAYLOAD,
                  WPU_OK);
        return 1;
    }
    for (i = 0; i < WPU_BRIDGE_SLOTS; i++) {
        const wpu_bridge_slot_t *s = &b->slots[i];
        wpu_header_t hdr;
        const uint8_t *code = NULL;
        uint16_t code_size;

        if (s->len == 0u || !s->loaded)
            continue;
        if (n + WPU_BR_LIST_ENTRY_LEN > WPU_PAYLOAD_MAX)
            break; /* strictly bounded: never emit a partial entry */
        code_size = s->len;
        if (wpu_parse_header(s->image, s->len, &hdr, &code) == WPU_OK)
            code_size = (uint16_t)hdr.code_len;
        wpu_wr32(out + n + WPU_BR_LIST_OFF_MOD_ID, s->module_id);
        wpu_wr16(out + n + WPU_BR_LIST_OFF_CODE_SIZE, code_size);
        wpu_wr16(out + n + WPU_BR_LIST_OFF_EXEC_COUNT, s->exec_count);
        out[n + WPU_BR_LIST_OFF_FLAGS] = s->flags;
        out[n + WPU_BR_LIST_OFF_SLOT] = (uint8_t)i;
        n = (uint16_t)(n + WPU_BR_LIST_ENTRY_LEN);
        count++;
    }
    out[0] = (uint8_t)WPU_BRIDGE_SLOTS;
    out[1] = count;
    (void)wpu_proto_send(p, tx, WPU_BR_RSP(WPU_BR_T_LIST_MODULES), seq,
                         WPU_BST_OK, out, n);
    return 1;
}

static int on_unload(wpu_bridge_t *b, wpu_proto_t *p, wpu_ring_t *tx,
                     uint8_t seq, const uint8_t *pl, uint16_t len)
{
    uint32_t id;
    int idx;

    if (len != 4u) {
        reply_err(p, tx, WPU_BR_T_UNLOAD, seq, WPU_BST_BAD_PAYLOAD, WPU_OK);
        return 1;
    }
    if (b->exec_staging) {
        return exec_err(b, p, tx, WPU_BR_T_UNLOAD, seq, WPU_BST_BAD_STATE,
                        WPU_OK);
    }
    /* UNLOAD invalidates any output still awaiting EXEC_READ. */
    if (b->exec_out_staged) {
        clear_exec(b);
    }
    id = wpu_rd32(pl);
    if (b->loading && b->load_id == id) {
        /* Cancels the in-flight load and removes the published copy (if
         * any): after UNLOAD(id) the id is not executable. */
        abort_load(b);
        idx = find_slot(b, id);
        if (idx >= 0)
            clear_slot(b, (uint32_t)idx);
        reply_ok(p, tx, WPU_BR_T_UNLOAD, seq);
        return 1;
    }
    idx = find_slot(b, id);
    if (idx < 0) {
        reply_err(p, tx, WPU_BR_T_UNLOAD, seq, WPU_BST_NO_MODULE, WPU_OK);
        return 1;
    }
    clear_slot(b, (uint32_t)idx);
    reply_ok(p, tx, WPU_BR_T_UNLOAD, seq);
    return 1;
}

static int bridge_hook(void *ctx, wpu_proto_t *p, wpu_ring_t *tx, uint8_t type,
                    uint8_t seq, const uint8_t *payload, uint16_t len)
{
    wpu_bridge_t *b = (wpu_bridge_t *)ctx;

    if (b == NULL || p == NULL || tx == NULL)
        return 0;
    switch (type) {
    case WPU_BR_T_LOAD_BEGIN:
        return on_load_begin(b, p, tx, seq, payload, len);
    case WPU_BR_T_LOAD_CHUNK:
        return on_load_chunk(b, p, tx, seq, payload, len);
    case WPU_BR_T_LOAD_END:
        return on_load_end(b, p, tx, seq, payload, len);
    case WPU_BR_T_EXEC:
        return on_exec(b, p, tx, seq, payload, len);
    case WPU_BR_T_EXEC_BEGIN:
        return on_exec_begin(b, p, tx, seq, payload, len);
    case WPU_BR_T_EXEC_CHUNK:
        return on_exec_chunk(b, p, tx, seq, payload, len);
    case WPU_BR_T_EXEC_END:
        return on_exec_end(b, p, tx, seq, payload, len);
    case WPU_BR_T_EXEC_READ:
        return on_exec_read(b, p, tx, seq, payload, len);
    case WPU_BR_T_UNLOAD:
        return on_unload(b, p, tx, seq, payload, len);
    case WPU_BR_T_LIST_MODULES:
        return on_list_modules(b, p, tx, seq, payload, len);
    case WPU_BR_T_RESET_ALL:
        if (len != 0u) {
            reply_err(p, tx, WPU_BR_T_RESET_ALL, seq,
                      WPU_BST_BAD_PAYLOAD, WPU_OK);
            return 1;
        }
        wpu_bridge_reset_all(b);
        reply_ok(p, tx, WPU_BR_T_RESET_ALL, seq);
        return 1;
    default:
        return 0;
    }
}
