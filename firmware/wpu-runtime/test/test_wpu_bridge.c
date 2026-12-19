/* Deterministic HOST end-to-end tests for the RP2350 wire-to-runtime
 * bridge: legacy proto commands and wpu_mod_v1 load/verify/exec/unload
 * share one pair of SPSC rings; corruption, verifier rejection, fuel
 * exhaustion, and a seeded fuzz loop must all recover cleanly. */
#include "wpu_rp2350_bridge.h"

#include <stdio.h>
#include <string.h>

static int checks = 0, failures = 0;
#define CHECK(cond)                                                          \
    do {                                                                     \
        checks++;                                                            \
        if (!(cond)) {                                                       \
            failures++;                                                      \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);           \
        }                                                                    \
    } while (0)

/* --- module builder (same image layout as test_wpu_runtime.c) ----------- */
typedef struct {
    uint8_t b[1024];
    size_t n;
} cb_t;

static void emit(cb_t *c, uint8_t op) { c->b[c->n++] = op; }
static void emit32(cb_t *c, uint32_t v)
{
    c->b[c->n++] = (uint8_t)(v & 0xffu);
    c->b[c->n++] = (uint8_t)((v >> 8) & 0xffu);
    c->b[c->n++] = (uint8_t)((v >> 16) & 0xffu);
    c->b[c->n++] = (uint8_t)((v >> 24) & 0xffu);
}
static void emit_imm(cb_t *c, uint8_t op, uint32_t v)
{
    emit(c, op);
    emit32(c, v);
}
static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
    p[2] = (uint8_t)((v >> 16) & 0xffu);
    p[3] = (uint8_t)((v >> 24) & 0xffu);
}
static void put16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
}

static size_t build(uint8_t *mod, uint32_t id, const uint8_t *code,
                    size_t code_len, const wpu_import_t *imps, uint32_t nimp,
                    uint32_t caps, uint32_t mem_ceiling, uint32_t fuel)
{
    size_t off = WPU_HEADER_LEN;
    uint32_t i;

    memset(mod, 0, WPU_HEADER_LEN);
    put32(mod + 0, WPU_MAGIC);
    put16(mod + 4, (uint16_t)WPU_VERSION);
    put16(mod + 6, (uint16_t)WPU_HEADER_LEN);
    put32(mod + 8, id);
    put32(mod + 12, (uint32_t)code_len);
    put32(mod + 16, mem_ceiling);
    put32(mod + 20, 8);
    put32(mod + 24, fuel);
    put32(mod + 28, caps);
    put32(mod + 32, 0);
    put32(mod + 36, wpu_crc32(code, code_len));
    put32(mod + 40, nimp);
    for (i = 0; i < nimp; i++) {
        put32(mod + off, imps[i].host_id);
        put32(mod + off + 4, imps[i].required_cap);
        off += WPU_IMPORT_LEN;
    }
    memcpy(mod + off, code, code_len);
    return off + code_len;
}

/* --- wire client harness -------------------------------------------------- */
#define RING_CAP 2048u
static uint8_t rx_storage[RING_CAP], tx_storage[RING_CAP];
static wpu_ring_t rx, tx;
static wpu_proto_t proto;
static wpu_bridge_t bridge;
static uint8_t arena[16384];
static uint8_t seq_next;

typedef struct {
    uint8_t type, seq, status;
    uint16_t len;
    uint8_t payload[WPU_PAYLOAD_MAX];
} frame_t;

static frame_t frames[64];
static int nframes;

static void setup(uint32_t fuel_cap)
{
    memset(rx_storage, 0, sizeof rx_storage);
    memset(tx_storage, 0, sizeof tx_storage);
    CHECK(wpu_ring_init(&rx, rx_storage, RING_CAP) == 0);
    CHECK(wpu_ring_init(&tx, tx_storage, RING_CAP) == 0);
    wpu_proto_init(&proto, wpu_board_a2pico2());
    wpu_bridge_init(&bridge, arena, sizeof arena, fuel_cap);
    CHECK(wpu_bridge_attach(&bridge, &proto) == 0);
    seq_next = 1;
    nframes = 0;
}

/* Queue one raw frame (CRC computed over header+payload as given). */
static void send_frame(uint8_t type, uint8_t seq, const uint8_t *pl,
                       uint16_t len)
{
    uint8_t f[WPU_FRAME_MAX];
    uint16_t total;

    f[0] = WPU_MAGIC0;
    f[1] = WPU_MAGIC1;
    f[2] = WPU_ABI_WIRE_VERSION;
    f[3] = type;
    f[4] = seq;
    f[5] = 0;
    wpu_wr16(f + 6, len);
    if (len != 0u)
        memcpy(f + WPU_HDR_LEN, pl, len);
    wpu_wr16(f + WPU_HDR_LEN + len,
             wpu_crc16(f, (size_t)WPU_HDR_LEN + len));
    total = (uint16_t)(WPU_HDR_LEN + len + WPU_CRC_LEN);
    CHECK(wpu_ring_write(&rx, f, total) == total);
}

/* Pump the device and parse every queued response frame.  Returns the
 * number of frames parsed this call; malformed device output is a failure. */
static int drain(void)
{
    uint8_t buf[4096];
    uint16_t n, off = 0;
    int count = 0;

    while (wpu_proto_pump(&proto, &rx, &tx, 4096u) != 0u) {
    }
    nframes = 0; /* frames[] holds only the latest batch */
    n = wpu_ring_read(&tx, buf, sizeof buf);
    while (off < n) {
        uint16_t len, total;
        frame_t *fr;

        CHECK((uint16_t)(n - off) >= WPU_HDR_LEN + WPU_CRC_LEN);
        if ((uint16_t)(n - off) < WPU_HDR_LEN + WPU_CRC_LEN)
            break;
        CHECK(buf[off] == WPU_MAGIC0 && buf[off + 1] == WPU_MAGIC1);
        CHECK(buf[off + 2] == WPU_ABI_WIRE_VERSION);
        len = wpu_rd16(buf + off + 6);
        CHECK(len <= WPU_PAYLOAD_MAX);
        total = (uint16_t)(WPU_HDR_LEN + len + WPU_CRC_LEN);
        CHECK((uint16_t)(n - off) >= total);
        if ((uint16_t)(n - off) < total)
            break;
        CHECK(wpu_rd16(buf + off + WPU_HDR_LEN + len) ==
              wpu_crc16(buf + off, (size_t)WPU_HDR_LEN + len));
        if (nframes < (int)(sizeof frames / sizeof frames[0])) {
            fr = &frames[nframes++];
            fr->type = buf[off + 3];
            fr->seq = buf[off + 4];
            fr->status = buf[off + 5];
            fr->len = len;
            if (len != 0u)
                memcpy(fr->payload, buf + off + WPU_HDR_LEN, len);
        }
        count++;
        off = (uint16_t)(off + total);
    }
    return count;
}

/* Send a command, drain, and return its response frame (or NULL). */
static uint8_t last_seq; /* sequence of the most recent cmd() request */

static frame_t *cmd(uint8_t type, const uint8_t *pl, uint16_t len)
{
    uint8_t seq = seq_next++;

    last_seq = seq;
    send_frame(type, seq, pl, len);
    drain(); /* resets nframes, then parses this batch's responses */
    if (nframes > 0)
        return &frames[nframes - 1];
    return NULL;
}

static frame_t *ping(void)
{
    return cmd(WPU_T_PING, NULL, 0);
}

/* A2-1823: every response must echo its request type and sequence, so a
 * stale response can never be matched to a newer request. */
static void check_rsp(const frame_t *r, uint8_t req_type, uint8_t status)
{
    CHECK(r != NULL && r->type == WPU_BR_RSP(req_type) &&
          r->seq == last_seq && r->status == status);
}

/* LIST_MODULES helper: returns the entry count and optionally fills the
 * id/exec-count/slot arrays; asserts the documented frame shape and that
 * every listed entry is a loaded slot. */
static int list_ids(uint32_t *ids, uint16_t *counts, uint8_t *slots)
{
    frame_t *r = cmd(WPU_BR_T_LIST_MODULES, NULL, 0);
    int n, i;

    CHECK(r != NULL && r->type == WPU_BR_RSP(WPU_BR_T_LIST_MODULES) &&
          r->seq == last_seq && r->status == WPU_BST_OK && r->len >= 2u);
    if (r == NULL || r->status != WPU_BST_OK || r->len < 2u)
        return -1;
    n = (int)r->payload[1];
    CHECK(r->payload[0] == (uint8_t)WPU_BRIDGE_SLOTS);
    CHECK(r->len == (uint16_t)(2u + (uint16_t)n * WPU_BR_LIST_ENTRY_LEN));
    if (n < 0 || n > (int)WPU_BRIDGE_SLOTS)
        return -1;
    for (i = 0; i < n; i++) {
        const uint8_t *e = r->payload + 2u + (size_t)i * WPU_BR_LIST_ENTRY_LEN;

        if (ids != NULL)
            ids[i] = wpu_rd32(e + WPU_BR_LIST_OFF_MOD_ID);
        if (counts != NULL)
            counts[i] = wpu_rd16(e + WPU_BR_LIST_OFF_EXEC_COUNT);
        if (slots != NULL)
            slots[i] = e[WPU_BR_LIST_OFF_SLOT];
        CHECK((e[WPU_BR_LIST_OFF_FLAGS] & WPU_BR_LIST_FLAG_LOADED) != 0u);
        CHECK(e[WPU_BR_LIST_OFF_SLOT] < WPU_BRIDGE_SLOTS);
    }
    return n;
}

static int has_id(const uint32_t *ids, int n, uint32_t id)
{
    int i;

    for (i = 0; i < n; i++) {
        if (ids[i] == id)
            return 1;
    }
    return 0;
}

static void check_ping_ok(void)
{
    frame_t *r = ping();

    CHECK(r != NULL && r->type == WPU_T_PONG && r->status == WPU_ST_OK);
}

/* --- bridge-level helpers ------------------------------------------------- */
static frame_t *load_begin(uint32_t id, uint16_t total)
{
    uint8_t pl[6];

    put32(pl, id);
    put16(pl + 4, total);
    return cmd(WPU_BR_T_LOAD_BEGIN, pl, sizeof pl);
}

static frame_t *load_chunk(uint16_t off, const uint8_t *data, uint16_t n)
{
    uint8_t pl[2 + 250];

    put16(pl, off);
    if (n != 0u)
        memcpy(pl + 2, data, n);
    return cmd(WPU_BR_T_LOAD_CHUNK, pl, (uint16_t)(2u + n));
}

/* Load a whole image in small chunks; returns the LOAD_END response. */
static frame_t *load_image(uint32_t id, const uint8_t *img, size_t len,
                           uint16_t chunk)
{
    size_t off = 0;
    frame_t *r = load_begin(id, (uint16_t)len);

    if (r == NULL || r->status != WPU_BST_OK)
        return r;
    while (off < len) {
        uint16_t n = (uint16_t)((len - off) < chunk ? (len - off) : chunk);

        r = load_chunk((uint16_t)off, img + off, n);
        if (r == NULL || r->status != WPU_BST_OK)
            return r;
        off += n;
    }
    return cmd(WPU_BR_T_LOAD_END, NULL, 0);
}

static frame_t *exec_mod(uint32_t id, const uint8_t *in, uint16_t in_len,
                         uint16_t out_len)
{
    uint8_t pl[8 + 250];

    put32(pl, id);
    put16(pl + 4, in_len);
    put16(pl + 6, out_len);
    if (in_len != 0u)
        memcpy(pl + 8, in, in_len);
    return cmd(WPU_BR_T_EXEC, pl, (uint16_t)(8u + in_len));
}

static frame_t *unload_mod(uint32_t id)
{
    uint8_t pl[4];

    put32(pl, id);
    return cmd(WPU_BR_T_UNLOAD, pl, sizeof pl);
}

/* --- multi-frame EXEC helpers (A2-1598) --------------------------------- */
static frame_t *exec_begin(uint32_t id, uint16_t in_len, uint16_t out_len)
{
    uint8_t pl[8];

    put32(pl, id);
    put16(pl + 4, in_len);
    put16(pl + 6, out_len);
    return cmd(WPU_BR_T_EXEC_BEGIN, pl, sizeof pl);
}

static frame_t *exec_chunk(uint16_t off, const uint8_t *data, uint16_t n)
{
    uint8_t pl[2 + 250];

    put16(pl, off);
    if (n != 0u)
        memcpy(pl + 2, data, n);
    return cmd(WPU_BR_T_EXEC_CHUNK, pl, (uint16_t)(2u + n));
}

static frame_t *exec_end(void)
{
    return cmd(WPU_BR_T_EXEC_END, NULL, 0);
}

static frame_t *exec_read(uint16_t off, uint16_t req)
{
    uint8_t pl[4];

    put16(pl, off);
    put16(pl + 2, req);
    return cmd(WPU_BR_T_EXEC_READ, pl, sizeof pl);
}

static frame_t *exec_staged_out(uint32_t id, const uint8_t *in, uint16_t len,
                                uint16_t max_out);

/* Stage and run `len` bytes in <=250-byte chunks; returns the END frame. */
static frame_t *exec_staged(uint32_t id, const uint8_t *in, uint16_t len)
{
    return exec_staged_out(id, in, len, 0u);
}

static frame_t *exec_staged_out(uint32_t id, const uint8_t *in, uint16_t len,
                                uint16_t max_out)
{
    frame_t *r = exec_begin(id, len, max_out);
    uint16_t off = 0u;

    if (r == NULL || r->status != WPU_BST_OK)
        return r;
    while (off < len) {
        uint32_t remain = (uint32_t)len - (uint32_t)off;
        uint16_t n = (uint16_t)(remain < 250u ? remain : 250u);

        r = exec_chunk(off, in + off, n);
        if (r == NULL || r->status != WPU_BST_OK)
            return r;
        off = (uint16_t)(off + n);
    }
    return exec_end();
}

/* Drain `total` staged bytes into `out` (strictly increasing offsets). */
static void drain_into(uint16_t total, uint8_t *out)
{
    uint16_t got = 0u;

    while (got < total) {
        uint32_t remain = (uint32_t)total - (uint32_t)got;
        uint16_t req = (uint16_t)(remain < WPU_BRIDGE_EXEC_READ_MAX
                                      ? remain
                                      : WPU_BRIDGE_EXEC_READ_MAX);
        frame_t *r = exec_read(got, req);

        CHECK(r != NULL && r->status == WPU_BST_OK &&
              r->len == (uint16_t)(2u + req) && wpu_rd16(r->payload) == got);
        if (r == NULL || r->status != WPU_BST_OK)
            return;
        memcpy(out + got, r->payload + 2, req);
        got = (uint16_t)(got + req);
    }
}

/* --- scenarios -------------------------------------------------------------- */
static uint8_t mod_crc[8192], mod_xor[8192], mod_loop[8192], mod_add[8192];
static uint8_t mod_lsum[8192], mod_var[8192];
static uint8_t mod_alt[8192], mod_alt2[8192];
static size_t len_crc, len_xor, len_loop, len_add, len_lsum, len_var;
static size_t len_alt, len_alt2;
/* A2-1865 (GH16/#17): streaming CRC-32 scanner + its same-id replacement. */
static uint8_t mod_scrc[8192], mod_scrc_alt[8192];
static size_t len_scrc, len_scrc_alt;
/* A2-1870 (GH16/#17): 3rd bounded compute module -- byte-scanner -- and a
 * valid-CRC malformed-bytecode image. */
static uint8_t mod_scan[8192], mod_bad[8192];
static size_t len_scan, len_bad;
#define MOD_LSUM_ID 0xA205u
#define MOD_VAR_ID 0xA206u
#define MOD_SCRC_ID 0xA207u
#define MOD_SCAN_ID 0xA208u
static cb_t cb;

static void build_modules(void)
{
    static const wpu_import_t imp_crc[] = {{WPU_HOST_CRC32, WPU_CAP_CRC32}};
    static const wpu_import_t imp_xor[] = {{WPU_HOST_XOR_FOLD,
                                            WPU_CAP_XOR_FOLD}};

    cb.n = 0;
    emit_imm(&cb, WPU_OP_PUSH, 0);
    emit_imm(&cb, WPU_OP_PUSH, 9);
    emit_imm(&cb, WPU_OP_CALL_HOST, WPU_HOST_CRC32);
    emit(&cb, WPU_OP_RET);
    len_crc = build(mod_crc, 0xA201, cb.b, cb.n, imp_crc, 1, WPU_CAP_CRC32,
                    64, 1000);

    cb.n = 0;
    emit_imm(&cb, WPU_OP_PUSH, 0);
    emit_imm(&cb, WPU_OP_PUSH, 5);
    emit_imm(&cb, WPU_OP_CALL_HOST, WPU_HOST_XOR_FOLD);
    emit(&cb, WPU_OP_RET);
    len_xor = build(mod_xor, 0xA202, cb.b, cb.n, imp_xor, 1,
                    WPU_CAP_XOR_FOLD, 64, 1000);

    cb.n = 0;
    emit_imm(&cb, WPU_OP_JMP, 0); /* infinite loop: fuel exhaustion */
    len_loop = build(mod_loop, 0xA203, cb.b, cb.n, NULL, 0, 0, 64, 1000);

    cb.n = 0;
    emit_imm(&cb, WPU_OP_PUSH, 40);
    emit_imm(&cb, WPU_OP_PUSH, 2);
    emit(&cb, WPU_OP_ADD);
    emit(&cb, WPU_OP_RET);
    len_add = build(mod_add, 0xA204, cb.b, cb.n, NULL, 0, 0, 64, 1000);

    /* A2-1598 length-aware sum: sums mem[0..INPUT_LEN) so multi-frame
     * staging is observable over the whole payload. */
    {
        static const wpu_import_t imp_lsum[] = {
            {WPU_HOST_REDUCE_SUM, WPU_CAP_REDUCE},
            {WPU_HOST_INPUT_LEN, WPU_CAP_INPUT_LEN}};
        cb.n = 0;
        emit_imm(&cb, WPU_OP_PUSH, 0);
        emit_imm(&cb, WPU_OP_CALL_HOST, WPU_HOST_INPUT_LEN);
        emit_imm(&cb, WPU_OP_CALL_HOST, WPU_HOST_REDUCE_SUM);
        emit(&cb, WPU_OP_RET);
        len_lsum = build(mod_lsum, MOD_LSUM_ID, cb.b, cb.n, imp_lsum, 2,
                         WPU_CAP_REDUCE | WPU_CAP_INPUT_LEN, 4096, 100000);
    }

    /* A2-1823 lifecycle: two constant-result images sharing the 0xA204
     * id with mod_add (result 7) and the 0xA205 id (result 9), so an
     * atomic replacement is distinguishable from the replaced module. */
    cb.n = 0;
    emit_imm(&cb, WPU_OP_PUSH, 7);
    emit(&cb, WPU_OP_RET);
    len_alt = build(mod_alt, 0xA204u, cb.b, cb.n, NULL, 0u, 0u, 64u, 1000u);

    cb.n = 0;
    emit_imm(&cb, WPU_OP_PUSH, 9);
    emit(&cb, WPU_OP_RET);
    len_alt2 = build(mod_alt2, 0xA205u, cb.b, cb.n, NULL, 0u, 0u, 64u, 1000u);

    /* A2-1865: streaming length-aware CRC-32 scanner (the Q16.16/byte-
     * scanner class): reduce exactly the staged window with the CRC32
     * engine, so multi-frame EXEC input of any legal size is covered. */
    {
        static const wpu_import_t imp_scrc[] = {
            {WPU_HOST_CRC32, WPU_CAP_CRC32},
            {WPU_HOST_INPUT_LEN, WPU_CAP_INPUT_LEN}};
        cb.n = 0;
        emit_imm(&cb, WPU_OP_PUSH, 0);
        emit_imm(&cb, WPU_OP_CALL_HOST, WPU_HOST_INPUT_LEN);
        emit_imm(&cb, WPU_OP_CALL_HOST, WPU_HOST_CRC32);
        emit(&cb, WPU_OP_RET);
        len_scrc = build(mod_scrc, MOD_SCRC_ID, cb.b, cb.n, imp_scrc, 2,
                         WPU_CAP_CRC32 | WPU_CAP_INPUT_LEN, 4096, 100000);

        /* same id, same ceiling, different bounded result (the staged
         * length) so an atomic replacement is observable. */
        static const wpu_import_t imp_slen[] = {
            {WPU_HOST_INPUT_LEN, WPU_CAP_INPUT_LEN}};
        cb.n = 0;
        emit_imm(&cb, WPU_OP_PUSH, 0);
        emit_imm(&cb, WPU_OP_CALL_HOST, WPU_HOST_INPUT_LEN);
        emit(&cb, WPU_OP_RET);
        len_scrc_alt = build(mod_scrc_alt, MOD_SCRC_ID, cb.b, cb.n, imp_slen,
                             1, WPU_CAP_INPUT_LEN, 4096, 100000);
    }

    /* A2-1870: bounded byte-scanner (count of nonzero bytes over
     * mem[0..INPUT_LEN)) with a real loop and jump fixups; scratch lives
     * above the 4096-byte input window (ceiling 8192). */
    {
        static const wpu_import_t imp_scan[] = {
            {WPU_HOST_INPUT_LEN, WPU_CAP_INPUT_LEN}};
        size_t p_done, p_skip, p_loop, l_loop, l_skip, l_done;

        cb.n = 0;
        emit_imm(&cb, WPU_OP_PUSH, 0);
        emit_imm(&cb, WPU_OP_CALL_HOST, WPU_HOST_INPUT_LEN);
        emit_imm(&cb, WPU_OP_PUSH, 4096); /* r = INPUT_LEN */
        emit(&cb, WPU_OP_STORE32);
        emit_imm(&cb, WPU_OP_PUSH, 0);
        emit_imm(&cb, WPU_OP_PUSH, 4100); /* i = 0 */
        emit(&cb, WPU_OP_STORE32);
        emit_imm(&cb, WPU_OP_PUSH, 0);
        emit_imm(&cb, WPU_OP_PUSH, 4104); /* c = 0 */
        emit(&cb, WPU_OP_STORE32);
        l_loop = cb.n;
        emit_imm(&cb, WPU_OP_PUSH, 4100); /* i */
        emit(&cb, WPU_OP_LOAD32);
        emit_imm(&cb, WPU_OP_PUSH, 4096); /* r */
        emit(&cb, WPU_OP_LOAD32);
        emit(&cb, WPU_OP_LT);             /* i < r */
        emit_imm(&cb, WPU_OP_JZ, 0);
        p_done = cb.n - 4u;
        emit_imm(&cb, WPU_OP_PUSH, 4100);
        emit(&cb, WPU_OP_LOAD32);
        emit(&cb, WPU_OP_LOAD8);          /* mem[i] */
        emit_imm(&cb, WPU_OP_JZ, 0);
        p_skip = cb.n - 4u;
        emit_imm(&cb, WPU_OP_PUSH, 4104); /* c + 1 */
        emit(&cb, WPU_OP_LOAD32);
        emit_imm(&cb, WPU_OP_PUSH, 1);
        emit(&cb, WPU_OP_ADD);
        emit_imm(&cb, WPU_OP_PUSH, 4104);
        emit(&cb, WPU_OP_STORE32);
        l_skip = cb.n;
        emit_imm(&cb, WPU_OP_PUSH, 4100); /* i + 1 */
        emit(&cb, WPU_OP_LOAD32);
        emit_imm(&cb, WPU_OP_PUSH, 1);
        emit(&cb, WPU_OP_ADD);
        emit_imm(&cb, WPU_OP_PUSH, 4100);
        emit(&cb, WPU_OP_STORE32);
        emit_imm(&cb, WPU_OP_JMP, 0);
        p_loop = cb.n - 4u;
        l_done = cb.n;
        emit_imm(&cb, WPU_OP_PUSH, 4104); /* return c */
        emit(&cb, WPU_OP_LOAD32);
        emit(&cb, WPU_OP_RET);
        put32(cb.b + p_done, (uint32_t)l_done);
        put32(cb.b + p_skip, (uint32_t)l_skip);
        put32(cb.b + p_loop, (uint32_t)l_loop);
        len_scan = build(mod_scan, MOD_SCAN_ID, cb.b, cb.n, imp_scan, 1,
                         WPU_CAP_INPUT_LEN, 8192, 100000);
    }

    /* A2-1870: malformed bytecode with a *valid* code CRC -- the verifier
     * must reject the opcode itself. */
    cb.n = 0;
    emit(&cb, 0xFFu);
    emit(&cb, WPU_OP_RET);
    len_bad = build(mod_bad, 0xA209u, cb.b, cb.n, NULL, 0u, 0u, 64u, 1000u);

    /* A2-1607 variable-length output: the result is the actual produced
     * length (in_len / 2), which may differ from the declared max. */
    {
        static const wpu_import_t imp_var[] = {
            {WPU_HOST_INPUT_LEN, WPU_CAP_INPUT_LEN}};
        cb.n = 0;
        emit_imm(&cb, WPU_OP_PUSH, 0);
        emit_imm(&cb, WPU_OP_CALL_HOST, WPU_HOST_INPUT_LEN);
        emit_imm(&cb, WPU_OP_PUSH, 1);
        emit(&cb, WPU_OP_SHR);
        emit(&cb, WPU_OP_RET);
        len_var = build(mod_var, MOD_VAR_ID, cb.b, cb.n, imp_var, 1,
                        WPU_CAP_INPUT_LEN | WPU_CAP_OUT_LEN, 4096, 100000);
    }
}

static void scenario_multi_module(void)
{
    frame_t *r;
    const uint8_t five[] = {1, 2, 3, 4, 5};

    setup(0);
    check_ping_ok(); /* legacy command still answered with hook attached */

    r = load_image(0xA201, mod_crc, len_crc, 7);
    CHECK(r != NULL && r->type == WPU_BR_RSP(WPU_BR_T_LOAD_END) &&
          r->status == WPU_BST_OK);
    r = load_image(0xA202, mod_xor, len_xor, 250);
    CHECK(r != NULL && r->status == WPU_BST_OK);

    r = exec_mod(0xA201, (const uint8_t *)"123456789", 9, 0);
    CHECK(r != NULL && r->status == WPU_BST_OK && r->len >= 4u &&
          wpu_rd32(r->payload) == 0xCBF43926u);
    r = exec_mod(0xA202, five, 5, 5);
    CHECK(r != NULL && r->status == WPU_BST_OK &&
          wpu_rd32(r->payload) == (1u ^ 2u ^ 3u ^ 4u ^ 5u) &&
          memcmp(r->payload + 4, five, 5) == 0);

    r = unload_mod(0xA201);
    CHECK(r != NULL && r->status == WPU_BST_OK);
    r = exec_mod(0xA201, (const uint8_t *)"123456789", 9, 0);
    CHECK(r != NULL && r->status == WPU_BST_NO_MODULE);
    r = exec_mod(0xA202, five, 5, 0); /* survivor unaffected */
    CHECK(r != NULL && r->status == WPU_BST_OK);
    r = unload_mod(0xA201);
    CHECK(r != NULL && r->status == WPU_BST_NO_MODULE);
}

static void scenario_multi_exec(void)
{
    static uint8_t payload[4096];
    frame_t *r;
    uint32_t expect = 0u;
    uint16_t i;

    for (i = 0u; i < sizeof(payload); i++)
        payload[i] = (uint8_t)(i * 7u + 1u);

    /* 1. the length-aware module runs every staged size correctly */
    {
        static const uint16_t sizes[] = {64u, 256u, 512u, 1024u, 4096u};
        size_t k;

        for (k = 0u; k < sizeof(sizes) / sizeof(sizes[0]); k++) {
            uint16_t len = sizes[k];

            setup(0u);
            CHECK(load_image(MOD_LSUM_ID, mod_lsum, len_lsum, 200)->status ==
                  WPU_BST_OK);
            r = exec_staged(MOD_LSUM_ID, payload, len);
            CHECK(r != NULL && r->type == WPU_BR_RSP(WPU_BR_T_EXEC_END) &&
                  r->status == WPU_BST_OK && r->len == 4u);
            expect = 0u;
            for (i = 0u; i < len; i++)
                expect += payload[i];
            CHECK(r != NULL && r->len == 4u &&
                  wpu_rd32(r->payload) == expect);
        }
    }

    /* 2. bounds/order/state rejections */
    setup(0u);
    CHECK(load_image(MOD_LSUM_ID, mod_lsum, len_lsum, 200)->status ==
          WPU_BST_OK);

    r = exec_chunk(0u, payload, 10u);
    CHECK(r != NULL && r->type == WPU_BR_RSP(WPU_BR_T_EXEC_CHUNK) &&
          r->status == WPU_BST_BAD_STATE);
    r = exec_end();
    CHECK(r != NULL && r->status == WPU_BST_BAD_STATE);
    r = exec_begin(MOD_LSUM_ID, (uint16_t)(WPU_BRIDGE_EXEC_MAX + 1u), 0u);
    CHECK(r != NULL && r->status == WPU_BST_OVERFLOW);
    r = exec_begin(MOD_LSUM_ID, 10u, 0u);
    CHECK(r != NULL && r->status == WPU_BST_OK);
    /* out-of-order first chunk clears the staging state */
    r = exec_chunk(5u, payload, 5u);
    CHECK(r != NULL && r->status == WPU_BST_BAD_OFFSET);
    r = exec_chunk(0u, payload, 5u);
    CHECK(r != NULL && r->status == WPU_BST_BAD_STATE);
    /* oversize chunk beyond the declared total */
    r = exec_begin(MOD_LSUM_ID, 10u, 0u);
    CHECK(r != NULL && r->status == WPU_BST_OK);
    r = exec_chunk(0u, payload, 11u);
    CHECK(r != NULL && r->status == WPU_BST_OVERFLOW);
    /* truncated END */
    r = exec_begin(MOD_LSUM_ID, 10u, 0u);
    CHECK(r != NULL && r->status == WPU_BST_OK);
    CHECK(exec_chunk(0u, payload, 5u)->status == WPU_BST_OK);
    r = exec_end();
    CHECK(r != NULL && r->status == WPU_BST_TRUNCATED);
    /* unloaded id */
    r = exec_begin(0xDEADu, 10u, 0u);
    CHECK(r != NULL && r->status == WPU_BST_NO_MODULE);
    /* a fresh BEGIN after every error works */
    r = exec_staged(MOD_LSUM_ID, payload, 10u);
    CHECK(r != NULL && r->status == WPU_BST_OK && r->len == 4u);

    /* 3. EXEC/LOAD interleaving is rejected and recovers */
    r = load_begin(0xA999u, 64u);
    CHECK(r != NULL && r->status == WPU_BST_OK);
    r = exec_begin(MOD_LSUM_ID, 10u, 0u);
    CHECK(r != NULL && r->status == WPU_BST_BAD_STATE);
    r = cmd(WPU_BR_T_LOAD_END, NULL, 0);
    CHECK(r != NULL && r->status == WPU_BST_TRUNCATED);
    r = exec_staged(MOD_LSUM_ID, payload, 16u);
    CHECK(r != NULL && r->status == WPU_BST_OK);
    CHECK(exec_mod(MOD_LSUM_ID, payload, 16u, 0u) != NULL);

    /* 4. reset while staging: state and arena recover */
    r = exec_begin(MOD_LSUM_ID, 32u, 0u);
    CHECK(r != NULL && r->status == WPU_BST_OK);
    CHECK(cmd(WPU_BR_T_RESET_ALL, NULL, 0)->status == WPU_BST_OK);
    r = exec_chunk(0u, payload, 4u);
    CHECK(r != NULL && r->status == WPU_BST_BAD_STATE);
}

/* A2-1602: staged output (EXEC_READ) across the 252/253 boundary and
 * every documented rejection, byte-for-byte against the staged input. */
static void scenario_stream_out(void)
{
    static uint8_t payload[4096];
    static const uint16_t outs[] = {252u, 253u, 512u, 1024u, 4096u};
    frame_t *r;
    uint16_t i;
    size_t k;

    for (i = 0u; i < sizeof(payload); i++)
        payload[i] = (uint8_t)(i * 7u + 1u);

    /* 1. every output size: inline <=252, staged >252, byte-for-byte */
    for (k = 0u; k < sizeof(outs) / sizeof(outs[0]); k++) {
        uint16_t out_len = outs[k];
        uint16_t off = 0u;

        setup(0u);
        CHECK(load_image(MOD_LSUM_ID, mod_lsum, len_lsum, 200)->status ==
              WPU_BST_OK);
        r = exec_begin(MOD_LSUM_ID, out_len, out_len);
        CHECK(r != NULL && r->status == WPU_BST_OK);
        while (off < out_len) {
            uint32_t remain = (uint32_t)out_len - (uint32_t)off;
            uint16_t n = (uint16_t)(remain < 250u ? remain : 250u);

            r = exec_chunk(off, payload + off, n);
            CHECK(r != NULL && r->status == WPU_BST_OK);
            off = (uint16_t)(off + n);
        }
        r = exec_end();
        CHECK(r != NULL && r->type == WPU_BR_RSP(WPU_BR_T_EXEC_END) &&
              r->status == WPU_BST_OK);
        if (out_len <= WPU_BRIDGE_EXEC_OUT_MAX) {
            CHECK(r->len == (uint16_t)(4u + out_len));
            CHECK(memcmp(r->payload + 4, payload, out_len) == 0);
        } else {
            uint16_t got = 0u;

            CHECK(r->len == 6u && wpu_rd16(r->payload + 4) == out_len);
            while (got < out_len) {
                uint32_t remain = (uint32_t)out_len - (uint32_t)got;
                uint16_t req = (uint16_t)(remain < WPU_BRIDGE_EXEC_READ_MAX
                                              ? remain
                                              : WPU_BRIDGE_EXEC_READ_MAX);

                r = exec_read(got, req);
                CHECK(r != NULL &&
                      r->type == WPU_BR_RSP(WPU_BR_T_EXEC_READ) &&
                      r->status == WPU_BST_OK);
                CHECK(r->len == (uint16_t)(2u + req) &&
                      wpu_rd16(r->payload) == got &&
                      memcmp(r->payload + 2, payload + got, req) == 0);
                got = (uint16_t)(got + req);
            }
            r = exec_read(0u, 1u); /* drained */
            CHECK(r != NULL && r->status == WPU_BST_BAD_STATE);
        }
    }

    /* 2. rejections: no output, bad shape, bad offset, over ceiling */
    setup(0u);
    CHECK(load_image(MOD_LSUM_ID, mod_lsum, len_lsum, 200)->status ==
          WPU_BST_OK);
    r = exec_read(0u, 4u);
    CHECK(r != NULL && r->status == WPU_BST_BAD_STATE);
    r = exec_begin(MOD_LSUM_ID, 4u,
                   (uint16_t)(WPU_BRIDGE_EXEC_OUT_STREAM_MAX + 1u));
    CHECK(r != NULL && r->status == WPU_BST_OVERFLOW);
    r = exec_begin(0xA201u, 4u, 65u); /* mod_crc mem_ceiling is 64 */
    CHECK(r != NULL && r->status == WPU_BST_NO_MODULE);
    CHECK(load_image(0xA201u, mod_crc, len_crc, 200)->status == WPU_BST_OK);
    r = exec_begin(0xA201u, 4u, 65u);
    CHECK(r != NULL && r->status == WPU_BST_OVERFLOW);

    /* 3. a rejected read keeps the staged output readable */
    r = exec_begin(MOD_LSUM_ID, 300u, 300u);
    CHECK(r != NULL && r->status == WPU_BST_OK);
    CHECK(exec_chunk(0u, payload, 250u)->status == WPU_BST_OK);
    CHECK(exec_chunk(250u, payload + 250, 50u)->status == WPU_BST_OK);
    r = exec_end();
    CHECK(r != NULL && r->status == WPU_BST_OK && r->len == 6u);
    r = exec_read(1u, 4u); /* out of order */
    CHECK(r != NULL && r->status == WPU_BST_BAD_OFFSET);
    r = exec_read(0u, 0u); /* zero length */
    CHECK(r != NULL && r->status == WPU_BST_BAD_PAYLOAD);
    r = exec_read(0u, (uint16_t)(WPU_BRIDGE_EXEC_READ_MAX + 1u));
    CHECK(r != NULL && r->status == WPU_BST_BAD_PAYLOAD);
    r = exec_read(0u, 4u);
    CHECK(r != NULL && r->status == WPU_BST_OK &&
          wpu_rd16(r->payload) == 0u &&
          memcmp(r->payload + 2, payload, 4u) == 0);
    r = exec_read(4u, 4u);
    CHECK(r != NULL && r->status == WPU_BST_OK);

    /* 4. new BEGIN / single-frame EXEC / UNLOAD / RESET_ALL invalidate */
    r = exec_begin(MOD_LSUM_ID, 16u, 300u);
    CHECK(r != NULL && r->status == WPU_BST_OK);
    r = exec_read(0u, 4u);
    CHECK(r != NULL && r->status == WPU_BST_BAD_STATE);
    CHECK(exec_chunk(0u, payload, 16u)->status == WPU_BST_OK);
    r = exec_end();
    CHECK(r != NULL && r->status == WPU_BST_OK && r->len == 6u);
    CHECK(exec_mod(MOD_LSUM_ID, payload, 16u, 0u) != NULL);
    r = exec_read(0u, 4u);
    CHECK(r != NULL && r->status == WPU_BST_BAD_STATE);

    r = exec_begin(MOD_LSUM_ID, 16u, 300u);
    CHECK(r != NULL && r->status == WPU_BST_OK);
    CHECK(exec_chunk(0u, payload, 16u)->status == WPU_BST_OK);
    CHECK(exec_end() != NULL);
    CHECK(unload_mod(MOD_LSUM_ID)->status == WPU_BST_OK);
    r = exec_read(0u, 4u);
    CHECK(r != NULL && r->status == WPU_BST_BAD_STATE);

    CHECK(load_image(MOD_LSUM_ID, mod_lsum, len_lsum, 200)->status ==
          WPU_BST_OK);
    r = exec_begin(MOD_LSUM_ID, 16u, 300u);
    CHECK(r != NULL && r->status == WPU_BST_OK);
    CHECK(exec_chunk(0u, payload, 16u)->status == WPU_BST_OK);
    CHECK(exec_end() != NULL);
    CHECK(cmd(WPU_BR_T_RESET_ALL, NULL, 0)->status == WPU_BST_OK);
    r = exec_read(0u, 4u);
    CHECK(r != NULL && r->status == WPU_BST_BAD_STATE);
}

/* A2-1607: the module reports the actual produced length; the declared
 * out_len is only the max.  Inline <=252, staged above, OVERFLOW when the
 * module produces more than the declared max. */
static void scenario_var_out(void)
{
    static uint8_t payload[4096];
    static const uint16_t ins[] = {504u, 1024u, 4096u};
    frame_t *r;
    uint16_t i;
    size_t k;

    for (i = 0u; i < sizeof(payload); i++)
        payload[i] = (uint8_t)(i * 7u + 1u);

    for (k = 0u; k < sizeof(ins) / sizeof(ins[0]); k++) {
        uint16_t in_len = ins[k];
        uint16_t actual = (uint16_t)(in_len / 2u);
        uint16_t max_out = (actual <= WPU_BRIDGE_EXEC_OUT_MAX)
                               ? (uint16_t)WPU_BRIDGE_EXEC_OUT_MAX
                               : in_len;
        uint16_t off = 0u;

        setup(0u);
        CHECK(load_image(MOD_VAR_ID, mod_var, len_var, 200)->status ==
              WPU_BST_OK);
        r = exec_begin(MOD_VAR_ID, in_len, max_out);
        CHECK(r != NULL && r->status == WPU_BST_OK);
        while (off < in_len) {
            uint32_t remain = (uint32_t)in_len - (uint32_t)off;
            uint16_t n = (uint16_t)(remain < 250u ? remain : 250u);

            r = exec_chunk(off, payload + off, n);
            CHECK(r != NULL && r->status == WPU_BST_OK);
            off = (uint16_t)(off + n);
        }
        r = exec_end();
        CHECK(r != NULL && r->type == WPU_BR_RSP(WPU_BR_T_EXEC_END) &&
              r->status == WPU_BST_OK);
        if (actual <= WPU_BRIDGE_EXEC_OUT_MAX) {
            CHECK(r->len == (uint16_t)(4u + actual) &&
                  wpu_rd32(r->payload) == actual &&
                  memcmp(r->payload + 4, payload, actual) == 0);
        } else {
            uint16_t got = 0u;

            CHECK(r->len == 6u && wpu_rd16(r->payload + 4) == actual);
            while (got < actual) {
                uint32_t remain = (uint32_t)actual - (uint32_t)got;
                uint16_t req = (uint16_t)(remain < WPU_BRIDGE_EXEC_READ_MAX
                                              ? remain
                                              : WPU_BRIDGE_EXEC_READ_MAX);

                r = exec_read(got, req);
                CHECK(r != NULL && r->status == WPU_BST_OK &&
                      r->len == (uint16_t)(2u + req) &&
                      wpu_rd16(r->payload) == got &&
                      memcmp(r->payload + 2, payload + got, req) == 0);
                got = (uint16_t)(got + req);
            }
            CHECK(exec_read(0u, 1u)->status == WPU_BST_BAD_STATE);
        }
    }

    /* max_out smaller than the produced length: OVERFLOW, state cleared */
    setup(0u);
    CHECK(load_image(MOD_VAR_ID, mod_var, len_var, 200)->status ==
          WPU_BST_OK);
    r = exec_begin(MOD_VAR_ID, 1024u, 100u);
    CHECK(r != NULL && r->status == WPU_BST_OK);
    CHECK(exec_chunk(0u, payload, 250u)->status == WPU_BST_OK);
    CHECK(exec_chunk(250u, payload + 250, 250u)->status == WPU_BST_OK);
    CHECK(exec_chunk(500u, payload + 500, 250u)->status == WPU_BST_OK);
    CHECK(exec_chunk(750u, payload + 750, 250u)->status == WPU_BST_OK);
    CHECK(exec_chunk(1000u, payload + 1000, 24u)->status == WPU_BST_OK);
    r = exec_end();
    CHECK(r != NULL && r->status == WPU_BST_OVERFLOW);
    r = exec_read(0u, 4u);
    CHECK(r != NULL && r->status == WPU_BST_BAD_STATE);
    /* the overflow reset the bridge cleanly: a fresh valid exec works */
    r = exec_staged_out(MOD_VAR_ID, payload, 16u, 16u);
    CHECK(r != NULL && r->status == WPU_BST_OK && r->len == 4u + 8u);

    /* truncated staging aborts, then a fresh BEGIN recovers */
    r = exec_begin(MOD_VAR_ID, 100u, 0u);
    CHECK(r != NULL && r->status == WPU_BST_OK);
    CHECK(exec_chunk(0u, payload, 10u)->status == WPU_BST_OK);
    r = exec_end();
    CHECK(r != NULL && r->status == WPU_BST_TRUNCATED);
    r = exec_staged_out(MOD_VAR_ID, payload, 16u, 16u);
    CHECK(r != NULL && r->status == WPU_BST_OK);

    /* out-of-range EXEC_READ offset, then a fresh BEGIN recovers */
    r = exec_staged_out(MOD_VAR_ID, payload, 1024u, 1024u);
    CHECK(r != NULL && r->status == WPU_BST_OK && r->len == 6u);
    r = exec_read(999u, 4u);
    CHECK(r != NULL && r->status == WPU_BST_BAD_OFFSET);
    r = exec_read(0u, 4u);
    CHECK(r != NULL && r->status == WPU_BST_OK);
    r = exec_begin(MOD_VAR_ID, 16u, 16u);
    CHECK(r != NULL && r->status == WPU_BST_OK);
    CHECK(exec_chunk(0u, payload, 16u)->status == WPU_BST_OK);
    r = exec_end();
    CHECK(r != NULL && r->status == WPU_BST_OK);

    /* max_out larger than the produced length: staged actual bytes */
    setup(0u);
    CHECK(load_image(MOD_VAR_ID, mod_var, len_var, 200)->status ==
          WPU_BST_OK);
    r = exec_begin(MOD_VAR_ID, 1024u, 4096u);
    CHECK(r != NULL && r->status == WPU_BST_OK);
    CHECK(exec_chunk(0u, payload, 250u)->status == WPU_BST_OK);
    CHECK(exec_chunk(250u, payload + 250, 250u)->status == WPU_BST_OK);
    CHECK(exec_chunk(500u, payload + 500, 250u)->status == WPU_BST_OK);
    CHECK(exec_chunk(750u, payload + 750, 250u)->status == WPU_BST_OK);
    CHECK(exec_chunk(1000u, payload + 1000, 24u)->status == WPU_BST_OK);
    r = exec_end();
    CHECK(r != NULL && r->status == WPU_BST_OK && r->len == 6u &&
          wpu_rd16(r->payload + 4) == 512u);
    r = exec_read(0u, 248u);
    CHECK(r != NULL && r->status == WPU_BST_OK && r->len == 250u &&
          memcmp(r->payload + 2, payload, 248u) == 0);
    r = exec_read(248u, 248u);
    CHECK(r != NULL && r->status == WPU_BST_OK && r->len == 250u);
    r = exec_read(496u, 16u);
    CHECK(r != NULL && r->status == WPU_BST_OK && r->len == 18u &&
          memcmp(r->payload + 2, payload + 496, 16u) == 0);
    r = exec_read(512u, 4u);
    CHECK(r != NULL && r->status == WPU_BST_BAD_STATE);
}

static uint32_t ref_rle(const uint8_t *in, uint32_t n, uint8_t *out)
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

static int read_file(const char *path, uint8_t *buf, size_t cap, size_t *len)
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

/* A2-1610: the full 4 KiB RLE round-trip through the bridge, byte-for-byte
 * against the host reference (the workload images come from the caller). */
static void scenario_rle_4k(const char *dir)
{
    static uint8_t comp_img[8192], dec_img[8192];
    static uint8_t raw[4096], refc[8192], in[4u + 4096u], got[4096];
    size_t comp_len = 0u, dec_len = 0u;
    uint32_t refn, i;
    char path[512];
    frame_t *r;

    if (dir == NULL)
        return;
    snprintf(path, sizeof path, "%s/rle_compress.wpu", dir);
    CHECK(read_file(path, comp_img, sizeof comp_img, &comp_len) == 0);
    snprintf(path, sizeof path, "%s/rle_decompress.wpu", dir);
    CHECK(read_file(path, dec_img, sizeof dec_img, &dec_len) == 0);
    if (failures != 0)
        return;

    /* 4092 B of 16-byte runs -> 512 B compressed */
    for (i = 0u; i < 4092u; i++)
        raw[i] = (uint8_t)(i / 16u);
    refn = ref_rle(raw, 4092u, refc);
    CHECK(refn == 512u);

    /* compress: staged 4096 B input, max_out 4096, actual 512 */
    setup(0u);
    CHECK(load_image(0xA261u, comp_img, (uint16_t)comp_len, 200)->status ==
          WPU_BST_OK);
    wpu_wr32(in, 4092u);
    memcpy(in + 4u, raw, 4092u);
    r = exec_staged_out(0xA261u, in, 4096u, 4096u);
    CHECK(r != NULL && r->type == WPU_BR_RSP(WPU_BR_T_EXEC_END) &&
          r->status == WPU_BST_OK && r->len == 6u &&
          wpu_rd16(r->payload + 4) == 512u);
    memset(got, 0, sizeof got);
    drain_into(512u, got);
    CHECK(memcmp(got, refc, 512u) == 0);

    /* decompress: staged 516 B input, max_out 4092, actual 4092 */
    setup(0u);
    CHECK(load_image(0xA262u, dec_img, (uint16_t)dec_len, 200)->status ==
          WPU_BST_OK);
    wpu_wr32(in, 512u);
    memcpy(in + 4u, refc, 512u);
    r = exec_staged_out(0xA262u, in, 516u, 4092u);
    CHECK(r != NULL && r->status == WPU_BST_OK && r->len == 6u &&
          wpu_rd16(r->payload + 4) == 4092u);
    memset(got, 0, sizeof got);
    drain_into(4092u, got);
    CHECK(memcmp(got, raw, 4092u) == 0);
}

static void scenario_corruption_and_recovery(void)
{
    frame_t *r;
    uint8_t pl[2 + 16];
    uint16_t total = (uint16_t)len_add;

    setup(0);
    /* Corrupted chunk frame: flip a payload byte after CRC is computed. */
    r = load_begin(0xA204, total);
    CHECK(r != NULL && r->status == WPU_BST_OK);
    {
        uint8_t f[WPU_FRAME_MAX];
        uint16_t n = 8; /* offset 0 + first 6 image bytes */

        put16(pl, 0);
        memcpy(pl + 2, mod_add, 6);
        f[0] = WPU_MAGIC0;
        f[1] = WPU_MAGIC1;
        f[2] = WPU_ABI_WIRE_VERSION;
        f[3] = WPU_BR_T_LOAD_CHUNK;
        f[4] = seq_next++;
        f[5] = 0;
        wpu_wr16(f + 6, n);
        memcpy(f + WPU_HDR_LEN, pl, n);
        wpu_wr16(f + WPU_HDR_LEN + n,
                 wpu_crc16(f, (size_t)WPU_HDR_LEN + n));
        f[WPU_HDR_LEN + 3] ^= 0xFFu; /* corrupt after CRC */
        CHECK(wpu_ring_write(&rx, f, (uint16_t)(WPU_HDR_LEN + n + 2)) ==
              WPU_HDR_LEN + n + 2);
        drain();
        CHECK(nframes > 0 && frames[nframes - 1].type == WPU_T_FAULT &&
              frames[nframes - 1].status == WPU_ST_BAD_CRC);
    }
    /* The same chunk, intact, is accepted: load state was not corrupted. */
    r = load_chunk(0, mod_add, 6);
    CHECK(r != NULL && r->status == WPU_BST_OK);
    /* Truncated image: END before total_len -> TRUNCATED, slot freed. */
    r = cmd(WPU_BR_T_LOAD_END, NULL, 0);
    CHECK(r != NULL && r->status == WPU_BST_TRUNCATED);
    r = exec_mod(0xA204, NULL, 0, 0);
    CHECK(r != NULL && r->status == WPU_BST_NO_MODULE);
    check_ping_ok();

    /* Bad-offset chunk is rejected but the load continues. */
    r = load_begin(0xA204, total);
    CHECK(r != NULL && r->status == WPU_BST_OK);
    r = load_chunk(3, mod_add + 3, 4);
    CHECK(r != NULL && r->status == WPU_BST_BAD_OFFSET);
    r = unload_mod(0xA204); /* cancels the in-flight load */
    CHECK(r != NULL && r->status == WPU_BST_OK);
    r = load_image(0xA204, mod_add, len_add, 9); /* fresh load */
    CHECK(r != NULL && r->status == WPU_BST_OK);
    r = exec_mod(0xA204, NULL, 0, 0);
    CHECK(r != NULL && r->status == WPU_BST_OK &&
          wpu_rd32(r->payload) == 42u);

    /* Chunk overrunning the declared total aborts the load. */
    r = load_begin(0xA299, 10);
    CHECK(r != NULL && r->status == WPU_BST_OK);
    r = load_chunk(0, mod_add, 16);
    CHECK(r != NULL && r->status == WPU_BST_OVERFLOW);
    r = exec_mod(0xA299, NULL, 0, 0);
    CHECK(r != NULL && r->status == WPU_BST_NO_MODULE);
    check_ping_ok();
}

static void scenario_verify_fuel_overflow(void)
{
    frame_t *r;
    uint8_t bad[8192];

    setup(0);
    /* Verifier rejection: corrupt one code byte (code CRC-32 now wrong). */
    memcpy(bad, mod_crc, len_crc);
    bad[len_crc - 1] ^= 0xA5u;
    r = load_image(0xA201, bad, len_crc, 31);
    CHECK(r != NULL && r->status == WPU_BST_VERIFY && r->len == 1u &&
          r->payload[0] == WPU_ERR_FORMAT);
    r = exec_mod(0xA201, (const uint8_t *)"123456789", 9, 0);
    CHECK(r != NULL && r->status == WPU_BST_NO_MODULE);
    /* A good module still loads and runs afterwards. */
    r = load_image(0xA201, mod_crc, len_crc, 31);
    CHECK(r != NULL && r->status == WPU_BST_OK);

    /* Fuel exhaustion: loop module burns its budget, stays loaded. */
    r = load_image(0xA203, mod_loop, len_loop, 250);
    CHECK(r != NULL && r->status == WPU_BST_OK);
    r = exec_mod(0xA203, NULL, 0, 0);
    CHECK(r != NULL && r->status == WPU_BST_FUEL && r->len == 1u &&
          r->payload[0] == WPU_ERR_FUEL);
    r = exec_mod(0xA201, (const uint8_t *)"123456789", 9, 0);
    CHECK(r != NULL && r->status == WPU_BST_OK &&
          wpu_rd32(r->payload) == 0xCBF43926u);

    /* Output-buffer overflow: beyond a frame, and beyond the ceiling. */
    r = exec_mod(0xA201, (const uint8_t *)"123456789", 9, 300);
    CHECK(r != NULL && r->status == WPU_BST_OVERFLOW);
    r = exec_mod(0xA201, (const uint8_t *)"123456789", 9,
                 (uint16_t)WPU_BRIDGE_EXEC_OUT_MAX + 1u);
    CHECK(r != NULL && r->status == WPU_BST_OVERFLOW);
    /* Input longer than the module ceiling is rejected too. */
    {
        uint8_t big[65];

        memset(big, 0, sizeof big);
        r = exec_mod(0xA201, big, (uint16_t)sizeof big, 0);
        CHECK(r != NULL && r->status == WPU_BST_OVERFLOW);
    }
    r = exec_mod(0xA201, (const uint8_t *)"123456789", 9, 9);
    CHECK(r != NULL && r->status == WPU_BST_OK);

    /* Unknown opcode: FAULT from the proto gate, then normal service. */
    r = cmd(0x7Fu, NULL, 0);
    CHECK(r != NULL && r->type == WPU_T_FAULT &&
          r->status == WPU_ST_BAD_TYPE);
    check_ping_ok();

    /* RESET_ALL unloads everything. */
    r = cmd(WPU_BR_T_RESET_ALL, NULL, 0);
    CHECK(r != NULL && r->status == WPU_BST_OK);
    r = exec_mod(0xA201, (const uint8_t *)"123456789", 9, 0);
    CHECK(r != NULL && r->status == WPU_BST_NO_MODULE);
    check_ping_ok();
}

static void scenario_fuel_cap(void)
{
    frame_t *r;

    setup(10); /* bridge cap below every module header budget (1000) */
    r = load_image(0xA204, mod_add, len_add, 250);
    CHECK(r != NULL && r->status == WPU_BST_OK);
    r = exec_mod(0xA204, NULL, 0, 0);
    CHECK(r != NULL && r->status == WPU_BST_FUEL);
    check_ping_ok();
}

/* A2-1823 (GitHub #17): the module's mem_ceiling bounds the whole EXEC
 * window -- in_len and out_len -- on the single-frame path too, and a
 * rejected EXEC must never read arena bytes above the ceiling left there
 * by a prior job.  Red first: a 64 B-ceiling module asked for 65 output
 * bytes used to return the previous job's mem[64] as a leak. */
static void scenario_output_ceiling_isolation(void)
{
    static uint8_t marker[256], zeros[64], big[65];
    static const char nine[] = "123456789";
    frame_t *r;
    uint16_t i;

    for (i = 0u; i < sizeof marker; i++)
        marker[i] = (uint8_t)(0xA5u ^ (uint8_t)(i * 3u));
    memset(big, 0x5A, sizeof big);
    memset(zeros, 0, sizeof zeros);

    setup(0u);
    CHECK(load_image(0xA201u, mod_crc, len_crc, 200)->status == WPU_BST_OK);
    CHECK(load_image(MOD_LSUM_ID, mod_lsum, len_lsum, 200)->status ==
          WPU_BST_OK);
    /* Prior large job seeds recognizable bytes above byte 64. */
    r = exec_staged_out(MOD_LSUM_ID, marker, 256u, 0u);
    CHECK(r != NULL && r->type == WPU_BR_RSP(WPU_BR_T_EXEC_END) &&
          r->status == WPU_BST_OK);

    /* Boundary PASS: out_len == ceiling (64) stays inline and clean. */
    r = exec_mod(0xA201u, (const uint8_t *)nine, 9u, 64u);
    CHECK(r != NULL && r->status == WPU_BST_OK &&
          r->len == (uint16_t)(4u + 64u) &&
          wpu_rd32(r->payload) == 0xCBF43926u);
    CHECK(r != NULL && memcmp(r->payload + 4, nine, 9u) == 0 &&
          memcmp(r->payload + 4 + 9, zeros, 64u - 9u) == 0);

    /* Boundary FAIL: one byte past the ceiling is OVERFLOW before the VM
     * runs, so the prior job's mem[64..] can never leak. */
    r = exec_mod(0xA201u, (const uint8_t *)nine, 9u, 65u);
    if (r != NULL && r->status == WPU_BST_OK)
        printf("leak: out_len=65 > ceiling=64 ran; response mem[64]=0x%02x "
               "(prior job marker=0x%02x)\n",
               r->payload[4u + 64u], marker[64u]);
    check_rsp(r, WPU_BR_T_EXEC, WPU_BST_OVERFLOW);
    CHECK(r != NULL && r->len == 1u && r->payload[0] == WPU_OK);
    /* ... and further out: the frame ceiling is not the module ceiling. */
    check_rsp(exec_mod(0xA201u, (const uint8_t *)nine, 9u, 252u),
              WPU_BR_T_EXEC, WPU_BST_OVERFLOW);

    /* in_len boundary: 64 PASS, 65 OVERFLOW. */
    check_rsp(exec_mod(0xA201u, big, 64u, 0u), WPU_BR_T_EXEC, WPU_BST_OK);
    check_rsp(exec_mod(0xA201u, big, 65u, 0u), WPU_BR_T_EXEC, WPU_BST_OVERFLOW);

    /* The larger-ceiling module still receives its own window, so the
     * check is per module, not a global shrink. */
    r = exec_mod(MOD_LSUM_ID, marker, 65u, 65u);
    CHECK(r != NULL && r->status == WPU_BST_OK && r->len == (4u + 65u));

    /* The rejected EXEC left the small module loaded and runnable. */
    r = exec_mod(0xA201u, (const uint8_t *)nine, 9u, 9u);
    CHECK(r != NULL && r->status == WPU_BST_OK &&
          wpu_rd32(r->payload) == 0xCBF43926u);

    /* The staged path enforces the same ceiling at BEGIN, before the
     * arena window is zeroed or any output can be read back. */
    r = exec_begin(0xA201u, 9u, 64u);
    CHECK(r != NULL && r->status == WPU_BST_OK);
    CHECK(exec_chunk(0u, (const uint8_t *)nine, 9u)->status == WPU_BST_OK);
    check_rsp(exec_end(), WPU_BR_T_EXEC_END, WPU_BST_OK);
    check_rsp(exec_begin(0xA201u, 9u, 65u), WPU_BR_T_EXEC_BEGIN,
              WPU_BST_OVERFLOW);
    check_rsp(exec_read(0u, 4u), WPU_BR_T_EXEC_READ, WPU_BST_BAD_STATE);
    check_rsp(exec_mod(0xA201u, (const uint8_t *)nine, 9u, 64u),
              WPU_BR_T_EXEC, WPU_BST_OK);
}

/* A2-1823 (GitHub #17): the load lifecycle is stage -> verify -> publish.
 * A malformed or aborted upload (replacement, fresh id, or would-be
 * eviction) leaves the published set untouched; modules stay executable
 * while their own replacement is staged; the eviction cursor advances
 * only on a successful publish; UNLOAD cancels the in-flight load of its
 * id and clears any published copy.  Red first: LOAD_BEGIN used to clear
 * the target slot immediately, so every failure above evicted the module
 * and a failed would-be eviction advanced the cursor. */
static void scenario_atomic_load_lifecycle(void)
{
    static uint8_t bad[8192];
    uint32_t ids[WPU_BRIDGE_SLOTS + 1];
    uint16_t counts[WPU_BRIDGE_SLOTS + 1];
    frame_t *r;
    int n;

    /* 1. rejected replacement (bad code CRC) keeps the old module. */
    setup(0u);
    CHECK(load_image(0xA204u, mod_add, len_add, 250)->status == WPU_BST_OK);
    memcpy(bad, mod_xor, len_xor);
    bad[len_xor - 1u] ^= 0xA5u;
    r = load_image(0xA204u, bad, len_xor, 31);
    check_rsp(r, WPU_BR_T_LOAD_END, WPU_BST_VERIFY);
    r = exec_mod(0xA204u, NULL, 0u, 0u);
    CHECK(r != NULL && r->status == WPU_BST_OK && wpu_rd32(r->payload) == 42u);
    n = list_ids(ids, NULL, NULL);
    CHECK(n == 1 && ids[0] == 0xA204u);

    /* 2. truncated replacement keeps it; overrunning chunk too. */
    r = load_begin(0xA204u, (uint16_t)len_add);
    CHECK(r != NULL && r->status == WPU_BST_OK);
    CHECK(load_chunk(0u, mod_add, 6u)->status == WPU_BST_OK);
    check_rsp(cmd(WPU_BR_T_LOAD_END, NULL, 0), WPU_BR_T_LOAD_END,
              WPU_BST_TRUNCATED);
    r = exec_mod(0xA204u, NULL, 0u, 0u);
    CHECK(r != NULL && r->status == WPU_BST_OK && wpu_rd32(r->payload) == 42u);
    r = load_begin(0xA204u, 4u);
    CHECK(r != NULL && r->status == WPU_BST_OK);
    check_rsp(load_chunk(0u, mod_add, 16u), WPU_BR_T_LOAD_CHUNK,
              WPU_BST_OVERFLOW);
    r = exec_mod(0xA204u, NULL, 0u, 0u);
    CHECK(r != NULL && r->status == WPU_BST_OK && wpu_rd32(r->payload) == 42u);

    /* 3. the module runs while its own replacement is staged; UNLOAD of
     * the id aborts the staging and clears the published copy. */
    r = load_begin(0xA204u, (uint16_t)len_alt);
    CHECK(r != NULL && r->status == WPU_BST_OK);
    CHECK(load_chunk(0u, mod_alt, 4u)->status == WPU_BST_OK);
    r = exec_mod(0xA204u, NULL, 0u, 0u);
    CHECK(r != NULL && r->status == WPU_BST_OK && wpu_rd32(r->payload) == 42u);
    check_rsp(unload_mod(0xA204u), WPU_BR_T_UNLOAD, WPU_BST_OK);
    check_rsp(cmd(WPU_BR_T_LOAD_END, NULL, 0), WPU_BR_T_LOAD_END,
              WPU_BST_BAD_STATE);
    check_rsp(exec_mod(0xA204u, NULL, 0u, 0u), WPU_BR_T_EXEC,
              WPU_BST_NO_MODULE);
    CHECK(list_ids(ids, NULL, NULL) == 0);

    /* 4. a failed would-be eviction keeps all three modules and does not
     * advance the eviction cursor; the next successful load evicts the
     * slot the failed one had reserved. */
    setup(0u);
    CHECK(load_image(0xA201u, mod_crc, len_crc, 250)->status == WPU_BST_OK);
    CHECK(load_image(0xA202u, mod_xor, len_xor, 250)->status == WPU_BST_OK);
    CHECK(load_image(0xA203u, mod_loop, len_loop, 250)->status == WPU_BST_OK);
    CHECK(list_ids(ids, NULL, NULL) == 3);
    r = load_begin(0xA205u, 64u);
    CHECK(r != NULL && r->status == WPU_BST_OK);
    CHECK(load_chunk(0u, mod_alt2, 4u)->status == WPU_BST_OK);
    check_rsp(cmd(WPU_BR_T_LOAD_END, NULL, 0), WPU_BR_T_LOAD_END,
              WPU_BST_TRUNCATED);
    CHECK(list_ids(ids, NULL, NULL) == 3);
    r = exec_mod(0xA201u, (const uint8_t *)"123456789", 9u, 0u);
    CHECK(r != NULL && r->status == WPU_BST_OK); /* reserved victim lives */
    CHECK(load_image(0xA205u, mod_alt2, len_alt2, 250)->status == WPU_BST_OK);
    n = list_ids(ids, NULL, NULL);
    CHECK(n == 3);
    CHECK(!has_id(ids, n, 0xA201u)); /* this publish evicted slot 0 */
    CHECK(has_id(ids, n, 0xA202u));  /* the abort did not move the cursor */
    CHECK(has_id(ids, n, 0xA203u));
    CHECK(has_id(ids, n, 0xA205u));
    /* the evicted id is stale: NO_MODULE, echoing type and sequence */
    check_rsp(exec_mod(0xA201u, (const uint8_t *)"123456789", 9u, 0u),
              WPU_BR_T_EXEC, WPU_BST_NO_MODULE);
    check_rsp(unload_mod(0xA201u), WPU_BR_T_UNLOAD, WPU_BST_NO_MODULE);

    /* 5. in-place replacement publishes once, drops the old result, and
     * resets the exec counter. */
    setup(0u);
    CHECK(load_image(0xA204u, mod_add, len_add, 250)->status == WPU_BST_OK);
    r = exec_mod(0xA204u, NULL, 0u, 0u);
    CHECK(r != NULL && r->status == WPU_BST_OK && wpu_rd32(r->payload) == 42u);
    n = list_ids(ids, counts, NULL);
    CHECK(n == 1 && counts[0] == 1u);
    CHECK(load_image(0xA204u, mod_alt, len_alt, 250)->status == WPU_BST_OK);
    n = list_ids(ids, counts, NULL);
    CHECK(n == 1 && ids[0] == 0xA204u && counts[0] == 0u);
    r = exec_mod(0xA204u, NULL, 0u, 0u);
    CHECK(r != NULL && r->status == WPU_BST_OK && wpu_rd32(r->payload) == 7u);

    /* 6. UNLOAD of a different id does not disturb the staged load. */
    setup(0u);
    CHECK(load_image(0xA204u, mod_add, len_add, 250)->status == WPU_BST_OK);
    CHECK(load_image(0xA202u, mod_xor, len_xor, 250)->status == WPU_BST_OK);
    r = load_begin(0xA204u, (uint16_t)len_alt);
    CHECK(r != NULL && r->status == WPU_BST_OK);
    CHECK(load_chunk(0u, mod_alt, 4u)->status == WPU_BST_OK);
    check_rsp(unload_mod(0xA202u), WPU_BR_T_UNLOAD, WPU_BST_OK);
    CHECK(load_chunk(4u, mod_alt + 4u,
                     (uint16_t)(len_alt - 4u))->status == WPU_BST_OK);
    check_rsp(cmd(WPU_BR_T_LOAD_END, NULL, 0), WPU_BR_T_LOAD_END,
              WPU_BST_OK);
    n = list_ids(ids, NULL, NULL);
    CHECK(n == 1 && ids[0] == 0xA204u);
    r = exec_mod(0xA204u, NULL, 0u, 0u);
    CHECK(r != NULL && r->status == WPU_BST_OK && wpu_rd32(r->payload) == 7u);

    /* 7. RESET_ALL mid-load publishes nothing and clears the set. */
    setup(0u);
    CHECK(load_image(0xA204u, mod_add, len_add, 250)->status == WPU_BST_OK);
    r = load_begin(0xA204u, (uint16_t)len_alt);
    CHECK(r != NULL && r->status == WPU_BST_OK);
    CHECK(load_chunk(0u, mod_alt, 4u)->status == WPU_BST_OK);
    check_rsp(cmd(WPU_BR_T_RESET_ALL, NULL, 0), WPU_BR_T_RESET_ALL,
              WPU_BST_OK);
    check_rsp(cmd(WPU_BR_T_LOAD_END, NULL, 0), WPU_BR_T_LOAD_END,
              WPU_BST_BAD_STATE);
    check_rsp(load_chunk(0u, mod_alt, 4u), WPU_BR_T_LOAD_CHUNK,
              WPU_BST_BAD_STATE);
    CHECK(list_ids(ids, NULL, NULL) == 0);
    CHECK(load_image(0xA204u, mod_alt, len_alt, 250)->status == WPU_BST_OK);
    r = exec_mod(0xA204u, NULL, 0u, 0u);
    CHECK(r != NULL && r->status == WPU_BST_OK && wpu_rd32(r->payload) == 7u);

    /* 8. a second LOAD_BEGIN while one is in flight is BAD_STATE and does
     * not disturb the staging; a cancelled id is not a module. */
    setup(0u);
    r = load_begin(0xA204u, (uint16_t)len_add);
    CHECK(r != NULL && r->status == WPU_BST_OK);
    CHECK(load_chunk(0u, mod_add, 4u)->status == WPU_BST_OK);
    check_rsp(load_begin(0xA204u, (uint16_t)len_add), WPU_BR_T_LOAD_BEGIN,
              WPU_BST_BAD_STATE);
    check_rsp(load_begin(0xA205u, 4u), WPU_BR_T_LOAD_BEGIN,
              WPU_BST_BAD_STATE);
    CHECK(load_chunk(4u, mod_add + 4u,
                     (uint16_t)(len_add - 4u))->status == WPU_BST_OK);
    check_rsp(cmd(WPU_BR_T_LOAD_END, NULL, 0), WPU_BR_T_LOAD_END,
              WPU_BST_OK);
    r = exec_mod(0xA204u, NULL, 0u, 0u);
    CHECK(r != NULL && r->status == WPU_BST_OK && wpu_rd32(r->payload) == 42u);

    /* 9. UNLOAD cancels a fresh in-flight id with no published copy. */
    setup(0u);
    r = load_begin(0xA205u, 64u);
    CHECK(r != NULL && r->status == WPU_BST_OK);
    check_rsp(unload_mod(0xA205u), WPU_BR_T_UNLOAD, WPU_BST_OK);
    check_rsp(cmd(WPU_BR_T_LOAD_END, NULL, 0), WPU_BR_T_LOAD_END,
              WPU_BST_BAD_STATE);
    check_rsp(load_chunk(0u, mod_alt2, 4u), WPU_BR_T_LOAD_CHUNK,
              WPU_BST_BAD_STATE);
    CHECK(list_ids(ids, NULL, NULL) == 0);
    check_rsp(exec_mod(0xA205u, NULL, 0u, 0u), WPU_BR_T_EXEC,
              WPU_BST_NO_MODULE);
}

/* --- seeded fuzz ------------------------------------------------------------ */
static uint32_t rng_state = 0xA21564u;

static uint32_t rnd(void) /* xorshift32, deterministic */
{
    uint32_t x = rng_state;

    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    rng_state = x;
    return x;
}

/* The parser resyncs on faults but a truncated bogus frame can swallow
 * following requests as its payload (up to WPU_PAYLOAD_MAX bytes); retry
 * the ping enough times to flush any single bogus frame whole. */
static int ping_recovers(void)
{
    int i;

    for (i = 0; i < 48; i++) {
        frame_t *r = ping();

        if (r != NULL && r->type == WPU_T_PONG)
            return 1;
    }
    return 0;
}

static void scenario_fuzz(void)
{
    frame_t *r;
    int it;

    setup(0);
    r = load_image(0xA201, mod_crc, len_crc, 250);
    CHECK(r != NULL && r->status == WPU_BST_OK);

    for (it = 0; it < 2000; it++) {
        uint32_t action = rnd() % 5u;
        uint8_t junk[300];
        uint16_t n, i;

        switch (action) {
        case 0: /* raw garbage bytes */
            n = (uint16_t)(rnd() % 40u);
            for (i = 0; i < n; i++)
                junk[i] = (uint8_t)rnd();
            CHECK(wpu_ring_write(&rx, junk, n) == n);
            break;
        case 1: { /* frame with random type, correct CRC */
            uint8_t pl[32];

            n = (uint16_t)(rnd() % (sizeof pl + 1u));
            for (i = 0; i < n; i++)
                pl[i] = (uint8_t)rnd();
            send_frame((uint8_t)rnd(), (uint8_t)rnd(), pl, n);
            break;
        }
        case 2: { /* well-formed bridge command, random payload */
            static const uint8_t types[] = {WPU_BR_T_LOAD_BEGIN,
                                            WPU_BR_T_LOAD_CHUNK,
                                            WPU_BR_T_LOAD_END, WPU_BR_T_EXEC,
                                            WPU_BR_T_UNLOAD,
                                            WPU_BR_T_RESET_ALL};
            uint8_t pl[64];

            n = (uint16_t)(rnd() % (sizeof pl + 1u));
            for (i = 0; i < n; i++)
                pl[i] = (uint8_t)rnd();
            send_frame(types[rnd() % 6u], (uint8_t)rnd(), pl, n);
            break;
        }
        case 3: { /* valid PING frame mutated after CRC */
            uint8_t f[WPU_FRAME_MAX];
            uint16_t total = (uint16_t)(WPU_HDR_LEN + WPU_CRC_LEN);
            uint32_t at = rnd() % total;

            f[0] = WPU_MAGIC0;
            f[1] = WPU_MAGIC1;
            f[2] = WPU_ABI_WIRE_VERSION;
            f[3] = WPU_T_PING;
            f[4] = (uint8_t)rnd();
            f[5] = 0;
            wpu_wr16(f + 6, 0);
            wpu_wr16(f + WPU_HDR_LEN, wpu_crc16(f, WPU_HDR_LEN));
            f[at] ^= (uint8_t)(1u + rnd() % 255u);
            CHECK(wpu_ring_write(&rx, f, total) == total);
            break;
        }
        default: /* truncated frame: header claims a long payload */
            junk[0] = WPU_MAGIC0;
            junk[1] = WPU_MAGIC1;
            junk[2] = WPU_ABI_WIRE_VERSION;
            junk[3] = WPU_T_ECHO;
            junk[4] = (uint8_t)rnd();
            junk[5] = 0;
            wpu_wr16(junk + 6, (uint16_t)(100u + rnd() % 157u));
            n = (uint16_t)(WPU_HDR_LEN + rnd() % 20u);
            for (i = WPU_HDR_LEN; i < n; i++)
                junk[i] = (uint8_t)rnd();
            CHECK(wpu_ring_write(&rx, junk, n) == n);
            break;
        }
        drain(); /* also asserts every emitted frame is well-formed */
        CHECK(ping_recovers());
        if (it % 250 == 249) { /* periodic hard resync */
            frame_t *a = NULL;
            int k;

            for (k = 0; k < 48 && a == NULL; k++) {
                a = cmd(WPU_T_RESET, NULL, 0);
                if (a != NULL && a->type != WPU_T_ACK)
                    a = NULL;
            }
            CHECK(a != NULL);
        }
    }

    /* No leaked state: a full valid cycle still works after the storm. */
    r = cmd(WPU_BR_T_RESET_ALL, NULL, 0);
    CHECK(r != NULL && r->status == WPU_BST_OK);
    r = load_image(0xA201, mod_crc, len_crc, 13);
    CHECK(r != NULL && r->status == WPU_BST_OK);
    r = exec_mod(0xA201, (const uint8_t *)"123456789", 9, 0);
    CHECK(r != NULL && r->status == WPU_BST_OK &&
          wpu_rd32(r->payload) == 0xCBF43926u);
    check_ping_ok();
}

/* Independent bitwise CRC-32/IEEE (zlib polynomial) oracle; it shares no
 * table engine with the runtime. */
static uint32_t oracle_crc32(const uint8_t *p, size_t n)
{
    uint32_t c = 0xFFFFFFFFu;
    size_t i;
    int k;

    for (i = 0u; i < n; i++) {
        c ^= p[i];
        for (k = 0; k < 8; k++)
            c = (c >> 1) ^ (0xEDB88320u & (uint32_t)(-(int32_t)(c & 1u)));
    }
    return c ^ 0xFFFFFFFFu;
}

static uint16_t count_of(const uint32_t *ids, const uint16_t *counts, int n,
                         uint32_t id)
{
    int i;

    for (i = 0; i < n; i++)
        if (ids[i] == id)
            return counts[i];
    return 0xFFFFu;
}

/* A2-1865 (GH16/#17): the two-module, zero-reflash lifecycle this branch
 * exists to demonstrate -- two independent bounded compute modules are
 * loaded, executed over multi-frame EXEC staging, replaced atomically,
 * isolated by ceiling, cancelled via RESET_ALL and unloaded by owner id,
 * with PING/CAPS/ECHO answered throughout. */
static void scenario_two_module_gh16_17(void)
{
    static uint8_t payload[4096];
    static uint8_t bad[8192];
    const uint8_t echo_in[5] = {0x57, 0x50, 0x55, 0x00, 0xFF};
    uint32_t ids[WPU_BRIDGE_SLOTS + 1];
    uint16_t counts[WPU_BRIDGE_SLOTS + 1];
    uint32_t want;
    frame_t *r;
    int n;
    uint16_t i;

    for (i = 0u; i < sizeof payload; i++)
        payload[i] = (uint8_t)(i * 7u + 1u);
    want = oracle_crc32(payload, sizeof payload);

    /* 1. two independent bounded compute modules resident at once: the
     * streaming CRC-32 scanner (4 KiB ceiling) and the 64-byte reducer. */
    setup(0u);
    CHECK(load_image(MOD_SCRC_ID, mod_scrc, len_scrc, 128)->status ==
          WPU_BST_OK);
    CHECK(load_image(0xA201u, mod_crc, len_crc, 250)->status == WPU_BST_OK);
    n = list_ids(ids, counts, NULL);
    CHECK(n == 2 && has_id(ids, n, MOD_SCRC_ID) && has_id(ids, n, 0xA201u));
    CHECK(count_of(ids, counts, n, MOD_SCRC_ID) == 0u &&
          count_of(ids, counts, n, 0xA201u) == 0u);

    /* PING/CAPS/ECHO keep working with the bridge hook attached */
    check_ping_ok();
    r = cmd(WPU_T_CAPS, NULL, 0);
    CHECK(r != NULL && r->type == WPU_T_CAPS_RSP && r->seq == last_seq &&
          r->status == WPU_ST_OK && r->len == WPU_CAPS_PAYLOAD_LEN);
    r = cmd(WPU_T_ECHO, echo_in, sizeof echo_in);
    CHECK(r != NULL && r->type == WPU_T_ECHO_RSP && r->seq == last_seq &&
          r->len == sizeof echo_in &&
          memcmp(r->payload, echo_in, sizeof echo_in) == 0);

    /* 2. streaming CRC-32 over the full 4096 staged bytes (17 CHUNK frames
     * + BEGIN/END); the result matches the independent oracle. */
    r = exec_staged(MOD_SCRC_ID, payload, (uint16_t)sizeof payload);
    CHECK(r != NULL && r->type == WPU_BR_RSP(WPU_BR_T_EXEC_END) &&
          r->status == WPU_BST_OK && r->len == 4u &&
          wpu_rd32(r->payload) == want);
    n = list_ids(ids, counts, NULL);
    CHECK(count_of(ids, counts, n, MOD_SCRC_ID) == 1u &&
          count_of(ids, counts, n, 0xA201u) == 0u);
    r = exec_mod(0xA201u, (const uint8_t *)"123456789", 9u, 0u);
    CHECK(r != NULL && r->status == WPU_BST_OK &&
          wpu_rd32(r->payload) == 0xCBF43926u);
    r = exec_staged(MOD_SCRC_ID, payload, (uint16_t)sizeof payload);
    CHECK(r != NULL && r->status == WPU_BST_OK && wpu_rd32(r->payload) == want);
    n = list_ids(ids, counts, NULL);
    CHECK(count_of(ids, counts, n, MOD_SCRC_ID) == 2u &&
          count_of(ids, counts, n, 0xA201u) == 1u);

    /* 3. atomic generation: a malformed same-id replacement verifies
     * nowhere near the slot; a valid one swaps the image, resets only
     * that id's exec counter and leaves the other module alone. */
    memcpy(bad, mod_scrc_alt, len_scrc_alt);
    bad[len_scrc_alt - 1u] ^= 0xA5u;
    check_rsp(load_image(MOD_SCRC_ID, bad, len_scrc_alt, 64),
              WPU_BR_T_LOAD_END, WPU_BST_VERIFY);
    r = exec_staged(MOD_SCRC_ID, payload, (uint16_t)sizeof payload);
    CHECK(r != NULL && r->status == WPU_BST_OK && wpu_rd32(r->payload) == want);
    CHECK(load_image(MOD_SCRC_ID, mod_scrc_alt, len_scrc_alt, 250)->status ==
          WPU_BST_OK);
    r = exec_staged(MOD_SCRC_ID, payload, (uint16_t)sizeof payload);
    CHECK(r != NULL && r->status == WPU_BST_OK &&
          wpu_rd32(r->payload) == (uint32_t)sizeof payload);
    n = list_ids(ids, counts, NULL);
    CHECK(n == 2 && count_of(ids, counts, n, MOD_SCRC_ID) == 1u &&
          count_of(ids, counts, n, 0xA201u) == 1u);

    /* 4. ceiling isolation: the 64-byte reducer refuses an in/out above
     * its own mem_ceiling before the VM runs; the resident pair still
     * executes afterwards. */
    check_rsp(exec_begin(0xA201u, 65u, 0u), WPU_BR_T_EXEC_BEGIN,
              WPU_BST_OVERFLOW);
    check_rsp(exec_begin(0xA201u, 9u, 65u), WPU_BR_T_EXEC_BEGIN,
              WPU_BST_OVERFLOW);
    r = exec_mod(0xA201u, (const uint8_t *)"123456789", 9u, 0u);
    CHECK(r != NULL && r->status == WPU_BST_OK &&
          wpu_rd32(r->payload) == 0xCBF43926u);
    r = exec_staged(MOD_SCRC_ID, payload, 16u);
    CHECK(r != NULL && r->status == WPU_BST_OK &&
          wpu_rd32(r->payload) == 16u);

    /* 5. cancellation: RESET_ALL aborts the in-flight staged EXEC,
     * unloads both modules and zeroes the arena; the device still
     * answers PING and reloads. */
    CHECK(exec_begin(MOD_SCRC_ID, (uint16_t)sizeof payload, 0u)->status ==
          WPU_BST_OK);
    CHECK(exec_chunk(0u, payload, 250u)->status == WPU_BST_OK);
    check_rsp(cmd(WPU_BR_T_RESET_ALL, NULL, 0), WPU_BR_T_RESET_ALL,
              WPU_BST_OK);
    check_rsp(exec_end(), WPU_BR_T_EXEC_END, WPU_BST_BAD_STATE);
    CHECK(list_ids(ids, counts, NULL) == 0);
    check_rsp(exec_mod(MOD_SCRC_ID, payload, 16u, 0u), WPU_BR_T_EXEC,
              WPU_BST_NO_MODULE);
    check_ping_ok();
    CHECK(load_image(MOD_SCRC_ID, mod_scrc, len_scrc, 250)->status ==
          WPU_BST_OK);
    CHECK(load_image(0xA201u, mod_crc, len_crc, 250)->status == WPU_BST_OK);
    r = exec_staged(MOD_SCRC_ID, payload, (uint16_t)sizeof payload);
    CHECK(r != NULL && r->status == WPU_BST_OK && wpu_rd32(r->payload) == want);

    /* 6. ownership: unload is per id; the survivor keeps running, and a
     * second unload / unknown id answers NO_MODULE. */
    check_rsp(unload_mod(0xA201u), WPU_BR_T_UNLOAD, WPU_BST_OK);
    check_rsp(exec_mod(0xA201u, (const uint8_t *)"123456789", 9u, 0u),
              WPU_BR_T_EXEC, WPU_BST_NO_MODULE);
    r = exec_staged(MOD_SCRC_ID, payload, (uint16_t)sizeof payload);
    CHECK(r != NULL && r->status == WPU_BST_OK && wpu_rd32(r->payload) == want);
    check_rsp(unload_mod(MOD_SCRC_ID), WPU_BR_T_UNLOAD, WPU_BST_OK);
    check_rsp(unload_mod(MOD_SCRC_ID), WPU_BR_T_UNLOAD, WPU_BST_NO_MODULE);
    check_rsp(unload_mod(0xDEADBEEFu), WPU_BR_T_UNLOAD, WPU_BST_NO_MODULE);
}

/* A2-1870: 3rd replaceable module + eviction order + malformed-bytecode
 * rejection + fuel exhaustion across a 3-module working set. */
static void scenario_three_module_scan(void)
{
    static uint8_t ban[96];
    uint32_t ids[WPU_BRIDGE_SLOTS + 1];
    uint16_t counts[WPU_BRIDGE_SLOTS + 1];
    uint32_t want = 0u;
    frame_t *r;
    int n, i;

    for (i = 0; i < (int)sizeof(ban); i++) {
        ban[i] = (uint8_t)(i * 7u + 1u);
        if (ban[i] != 0u)
            want++;
    }

    /* three slots resident; a fourth publish evicts the round-robin slot */
    setup(0u);
    CHECK(load_image(MOD_SCRC_ID, mod_scrc, len_scrc, 128)->status ==
          WPU_BST_OK);
    CHECK(load_image(0xA201u, mod_crc, len_crc, 250)->status == WPU_BST_OK);
    CHECK(load_image(MOD_SCAN_ID, mod_scan, len_scan, 250)->status ==
          WPU_BST_OK);
    n = list_ids(ids, counts, NULL);
    CHECK(n == 3 && has_id(ids, n, MOD_SCRC_ID) &&
          has_id(ids, n, MOD_SCAN_ID) && has_id(ids, n, 0xA201u));
    r = exec_mod(MOD_SCAN_ID, ban, sizeof(ban), 0u);
    CHECK(r != NULL && r->status == WPU_BST_OK && wpu_rd32(r->payload) == want);
    r = exec_mod(0xA201u, (const uint8_t *)"123456789", 9u, 0u);
    CHECK(r != NULL && r->status == WPU_BST_OK && wpu_rd32(r->payload) ==
          0xCBF43926u);

    /* 4th publish: evicts slot 0 (the first-published scanning CRC module) */
    CHECK(load_image(0xA204u, mod_add, len_add, 250)->status == WPU_BST_OK);
    n = list_ids(ids, counts, NULL);
    CHECK(n == 3 && has_id(ids, n, MOD_SCAN_ID) &&
          has_id(ids, n, 0xA201u) && has_id(ids, n, 0xA204u) &&
          !has_id(ids, n, MOD_SCRC_ID));
    check_rsp(exec_mod(MOD_SCRC_ID, ban, sizeof(ban), 0u), WPU_BR_T_EXEC,
              WPU_BST_NO_MODULE);
    r = exec_mod(MOD_SCAN_ID, ban, sizeof(ban), 0u);
    CHECK(r != NULL && r->status == WPU_BST_OK && wpu_rd32(r->payload) == want);
    r = exec_mod(0xA204u, NULL, 0u, 0u);
    CHECK(r != NULL && r->status == WPU_BST_OK && wpu_rd32(r->payload) == 42u);

    /* malformed bytecode with a valid CRC is refused and moves nothing */
    check_rsp(load_image(0xA209u, mod_bad, len_bad, 250),
              WPU_BR_T_LOAD_END, WPU_BST_VERIFY);
    n = list_ids(ids, counts, NULL);
    CHECK(n == 3 && has_id(ids, n, MOD_SCAN_ID) && has_id(ids, n, 0xA201u) &&
          has_id(ids, n, 0xA204u));
    r = exec_mod(MOD_SCAN_ID, ban, sizeof(ban), 0u);
    CHECK(r != NULL && r->status == WPU_BST_OK && wpu_rd32(r->payload) == want);

    /* the next valid publish evicts the *next* slot: the scanner survives */
    CHECK(load_image(MOD_SCRC_ID, mod_scrc, len_scrc, 250)->status ==
          WPU_BST_OK);
    n = list_ids(ids, counts, NULL);
    CHECK(n == 3 && has_id(ids, n, MOD_SCAN_ID) &&
          has_id(ids, n, 0xA204u) && has_id(ids, n, MOD_SCRC_ID) &&
          !has_id(ids, n, 0xA201u));
    r = exec_mod(MOD_SCAN_ID, ban, sizeof(ban), 0u);
    CHECK(r != NULL && r->status == WPU_BST_OK && wpu_rd32(r->payload) == want);

    /* fuel exhaustion stays bounded and keeps the module resident */
    setup(0u);
    CHECK(load_image(0xA203u, mod_loop, len_loop, 250)->status == WPU_BST_OK);
    check_rsp(exec_mod(0xA203u, NULL, 0u, 0u), WPU_BR_T_EXEC, WPU_BST_FUEL);
    CHECK(list_ids(ids, counts, NULL) == 1 && ids[0] == 0xA203u);
}

int main(int argc, char **argv)
{
    build_modules();
    scenario_multi_module();
    scenario_multi_exec();
    scenario_stream_out();
    scenario_var_out();
    scenario_rle_4k(argc > 1 ? argv[1] : NULL);
    scenario_corruption_and_recovery();
    scenario_verify_fuel_overflow();
    scenario_fuel_cap();
    scenario_output_ceiling_isolation();
    scenario_atomic_load_lifecycle();
    scenario_two_module_gh16_17();
    scenario_three_module_scan();
    scenario_fuzz();
    printf("wpu-bridge: %d checks, %d failures\n", checks, failures);
    return failures != 0;
}

