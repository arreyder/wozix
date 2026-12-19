/* test_wpuctl_loopback.c — HOST end-to-end loopback for the 65C02
 * /bin/wpuctl client core (apps/maux/wpuctl_core.h) against the real
 * device stack: wpu_proto + wpu_rp2350_bridge + wpu-runtime VM, over
 * the bounded SPSC rings. Exercises probe/ping/load/exec (valid,
 * fuel-exhaustion, malformed, CRC-16 frame corruption, CRC-32 module
 * corruption)/unload/status and the missing-slot ENODEV path.
 * Deterministic; no allocation in the code under test. */
#include "wpu_abi.h"
#include "wpu_bsp.h"
#include "wpu_mod.h"
#include "wpu_rp2350_bridge.h"
#include "wpu_trace_svc.h"
#include "wpuctl_core.h"

#include <stdio.h>
#include <stdlib.h>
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

/* --- pinned-constant agreement with the firmware headers ------------------ */
static void check_constants(void)
{
    CHECK(WCTL_MAGIC0 == WPU_MAGIC0 && WCTL_MAGIC1 == WPU_MAGIC1);
    CHECK(WCTL_WIRE_VERSION == WPU_ABI_WIRE_VERSION);
    CHECK(WCTL_PAYLOAD_MAX == WPU_PAYLOAD_MAX);
    CHECK(WCTL_T_PING == WPU_T_PING && WCTL_T_CAPS == WPU_T_CAPS);
    CHECK(WCTL_T_PONG == WPU_T_PONG && WCTL_T_CAPS_RSP == WPU_T_CAPS_RSP);
    CHECK(WCTL_T_FAULT == WPU_T_FAULT && WCTL_ST_OK == WPU_ST_OK);
    CHECK(WCTL_CAPS_PAYLOAD_LEN == WPU_CAPS_PAYLOAD_LEN);
    CHECK(WCTL_CAPS_OFF_BOARD_ID == WPU_CAPS_OFF_BOARD_ID);
    CHECK(WCTL_CAPS_OFF_ABI == WPU_CAPS_OFF_ABI);
    CHECK(WCTL_CAPS_OFF_CAPS == WPU_CAPS_OFF_CAPS);
    CHECK(WCTL_CAPS_OFF_MAX_FRAME == WPU_CAPS_OFF_MAX_FRAME);
    CHECK(WCTL_CAPS_OFF_TX_RING == WPU_CAPS_OFF_TX_RING);
    CHECK(WCTL_CAPS_OFF_RX_RING == WPU_CAPS_OFF_RX_RING);
    CHECK(WCTL_CAPS_OFF_SLOT == WPU_CAPS_OFF_SLOT);
    CHECK(WCTL_CAPS_OFF_FLAGS == WPU_CAPS_OFF_FLAGS);
    CHECK(WCTL_CAPS_OFF_CLOCK_KHZ == WPU_CAPS_OFF_CLOCK_KHZ);
    CHECK(WCTL_BR_LOAD_BEGIN == WPU_BR_T_LOAD_BEGIN);
    CHECK(WCTL_BR_LOAD_CHUNK == WPU_BR_T_LOAD_CHUNK);
    CHECK(WCTL_BR_LOAD_END == WPU_BR_T_LOAD_END);
    CHECK(WCTL_BR_EXEC == WPU_BR_T_EXEC);
    CHECK(WCTL_BR_UNLOAD == WPU_BR_T_UNLOAD);
    CHECK(WCTL_BST_NO_MODULE == WPU_BST_NO_MODULE);
    CHECK(WPU_BST_VM_FAULT == 0x27u && WPU_BST_OVERFLOW == 0x25u);
    CHECK(WCTL_BST_VERIFY == WPU_BST_VERIFY);
    CHECK(WCTL_BST_FUEL == WPU_BST_FUEL);
    CHECK(WCTL_MOD_MAX == WPU_BRIDGE_MOD_MAX);
    CHECK(WCTL_EXEC_OUT_MAX == WPU_BRIDGE_EXEC_OUT_MAX);
    CHECK(WCTL_REG_TX == WPU_REG_TX && WCTL_REG_RX == WPU_REG_RX);
    CHECK(WCTL_REG_RXCNT == WPU_REG_RXCNT && WCTL_REG_TXFREE == WPU_REG_TXFREE);
    CHECK(WCTL_BR_LIST_MODULES == WPU_BR_T_LIST_MODULES);
    CHECK(WCTL_OP_LIST_MODULES == WPU_OP_LIST_MODULES);
    CHECK(WCTL_LIST_ENTRY_LEN == WPU_BR_LIST_ENTRY_LEN);
    CHECK(WCTL_LIST_OFF_MOD_ID == WPU_BR_LIST_OFF_MOD_ID);
    CHECK(WCTL_LIST_OFF_CODE_SIZE == WPU_BR_LIST_OFF_CODE_SIZE);
    CHECK(WCTL_LIST_OFF_EXEC_COUNT == WPU_BR_LIST_OFF_EXEC_COUNT);
    CHECK(WCTL_LIST_OFF_FLAGS == WPU_BR_LIST_OFF_FLAGS);
    CHECK(WCTL_LIST_OFF_SLOT == WPU_BR_LIST_OFF_SLOT);
    CHECK(WCTL_LIST_FLAG_LOADED == WPU_BR_LIST_FLAG_LOADED);
    CHECK(WCTL_CAP_TRACE == WPU_CAP_TRACE);
    CHECK(WCTL_TR_ARM == WPU_TR_T_ARM && WCTL_TR_STATUS == WPU_TR_T_STATUS);
    CHECK(WCTL_TR_DRAIN == WPU_TR_T_DRAIN && WCTL_TR_RESET == WPU_TR_T_RESET);
    CHECK(WCTL_TR_RSP(WCTL_TR_ARM) == WPU_TR_RSP(WPU_TR_T_ARM));
    CHECK(WCTL_TRST_BAD_PAYLOAD == WPU_TRST_BAD_PAYLOAD &&
          WCTL_TRST_BAD_FILTER == WPU_TRST_BAD_FILTER &&
          WCTL_TRST_BAD_INDEX == WPU_TRST_BAD_INDEX &&
          WCTL_TRST_BAD_CHUNK == WPU_TRST_BAD_CHUNK);
    CHECK(WCTL_TR_ARM_LEN == WPU_TR_ARM_LEN &&
          WCTL_TR_STATUS_LEN == WPU_TR_STATUS_LEN &&
          WCTL_TR_DRAIN_REQ_LEN == WPU_TR_DRAIN_REQ_LEN &&
          WCTL_TR_DRAIN_RSP_HDR == WPU_TR_DRAIN_RSP_HDR &&
          WCTL_TR_DRAIN_MAX_RECORDS == WPU_TR_DRAIN_MAX_RECORDS &&
          WCTL_TR_RECORD_LEN == A2F_RECORD_SIZE &&
          WCTL_TR_HEADER_LEN == A2F_HEADER_SIZE);
    CHECK(WCTL_TR_ARM_OFF_WINDOW == WPU_TR_ARM_OFF_WINDOW &&
          WCTL_TR_ST_OFF_CAPTURED == WPU_TR_ST_OFF_CAPTURED);
    CHECK(WCTL_TR_FIELD_IO_MODE == WPU_TR_FIELD_IO_MODE &&
          WCTL_TR_FIELD_TRIG_MODE == WPU_TR_FIELD_TRIG_MODE);
    CHECK(wctl_crc32((const uint8_t *)"123456789", 9) == 0xCBF43926u);
    /* CRC-16/CCITT-FALSE standard check value. */
    CHECK(wctl_crc16((const uint8_t *)"123456789", 9) == 0x29B1u);
    CHECK(wpu_crc16((const uint8_t *)"123456789", 9) == 0x29B1u);
}

/* --- pure helpers ---------------------------------------------------------- */
static void check_helpers(void)
{
    uint32_t v = 0u;
    uint8_t buf[8];
    uint16_t n = 0u;

    CHECK(wpuctl_parse_u32("0", &v) == 0 && v == 0u);
    CHECK(wpuctl_parse_u32("4198401", &v) == 0 && v == 4198401u);
    CHECK(wpuctl_parse_u32("4294967295", &v) == 0 && v == 0xFFFFFFFFu);
    CHECK(wpuctl_parse_u32("4294967296", &v) != 0);
    CHECK(wpuctl_parse_u32("-1", &v) != 0);
    CHECK(wpuctl_parse_u32("12x", &v) != 0);
    CHECK(wpuctl_parse_u32("", &v) != 0);

    CHECK(wpuctl_hex_decode("deadBEEF", buf, (uint16_t)sizeof buf, &n) == 0 &&
          n == 4u && buf[0] == 0xDEu && buf[3] == 0xEFu);
    CHECK(wpuctl_hex_decode("01, 02 03", buf, (uint16_t)sizeof buf, &n) == 0 &&
          n == 3u && buf[2] == 3u);
    CHECK(wpuctl_hex_decode("abc", buf, (uint16_t)sizeof buf, &n) != 0);
    CHECK(wpuctl_hex_decode("zz", buf, (uint16_t)sizeof buf, &n) != 0);
    CHECK(wpuctl_hex_decode("010203", buf, 2, &n) != 0);
    CHECK(wpuctl_hex_decode("", buf, (uint16_t)sizeof buf, &n) == 0 && n == 0u);
}

/* --- ring bus: wpuctl transport <-> device proto/bridge -------------------- */
#define RING_CAP 4096u
static uint8_t rx_storage[RING_CAP], tx_storage[RING_CAP];
static wpu_ring_t rx_ring, tx_ring;
static wpu_proto_t proto;
static wpu_bridge_t bridge;
static uint8_t arena[16384];

typedef struct {
    int present;          /* 0 = empty slot: bytes vanish, nothing answers */
    long corrupt_at_put;  /* flip the byte with this put ordinal; -1 = off */
    long puts;
    long flip_resp_at;    /* flip response byte with this get ordinal; -1 = off */
    long resp_gets;
} loop_ctx_t;

static loop_ctx_t loop_ctx;
static wpuctl_bus_t bus;
static wpuctl_t client;

static void pump(void)
{
    if (loop_ctx.present) {
        while (wpu_proto_pump(&proto, &rx_ring, &tx_ring, 4096u) != 0u) {
        }
    }
}

static int loop_put(void *vctx, uint8_t byte)
{
    loop_ctx_t *lc = (loop_ctx_t *)vctx;
    if (!lc->present)
        return 0;
    if (lc->puts == lc->corrupt_at_put)
        byte = (uint8_t)(byte ^ 0xFFu);
    lc->puts++;
    return wpu_ring_write(&rx_ring, &byte, 1) == 1u ? 0 : -1;
}

static int loop_get(void *vctx, uint8_t *out)
{
    loop_ctx_t *lc = (loop_ctx_t *)vctx;
    pump();
    if (!lc->present)
        return 0;
    if (wpu_ring_read(&tx_ring, out, 1) != 1u)
        return 0;
    if (lc->resp_gets == lc->flip_resp_at)
        *out = (uint8_t)(*out ^ 0xFFu);
    lc->resp_gets++;
    return 1;
}

static void setup_cap(int present, uint32_t fuel_cap)
{
    memset(rx_storage, 0, sizeof rx_storage);
    memset(tx_storage, 0, sizeof tx_storage);
    CHECK(wpu_ring_init(&rx_ring, rx_storage, RING_CAP) == 0);
    CHECK(wpu_ring_init(&tx_ring, tx_storage, RING_CAP) == 0);
    wpu_proto_init(&proto, wpu_board_a2pico2());
    wpu_bridge_init(&bridge, arena, sizeof arena, fuel_cap);
    CHECK(wpu_bridge_attach(&bridge, &proto) == 0);
    loop_ctx.present = present;
    loop_ctx.corrupt_at_put = -1;
    loop_ctx.puts = 0;
    loop_ctx.flip_resp_at = -1;
    loop_ctx.resp_gets = 0;
    bus.ctx = &loop_ctx;
    bus.put = loop_put;
    bus.get = loop_get;
    wpuctl_init(&client, &bus);
}

static void setup(int present)
{
    setup_cap(present, 0u);
}

/* --- module builder (same layout as test_wpu_bridge.c) --------------------- */
typedef struct {
    uint8_t b[256];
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

static uint8_t mod_crc[1024], mod_add[1024], mod_loop[1024], mod_lsum[1024];
static uint16_t len_lsum = 0u;
#define WL_LSUM_ID 0xA205u
static size_t len_crc, len_add, len_loop;
static cb_t cb;

static void build_modules(void)
{
    static const wpu_import_t imp_crc[] = {{WPU_HOST_CRC32, WPU_CAP_CRC32}};
    cb.n = 0;
    emit_imm(&cb, WPU_OP_PUSH, 0);
    emit_imm(&cb, WPU_OP_PUSH, 9);
    emit_imm(&cb, WPU_OP_CALL_HOST, WPU_HOST_CRC32);
    emit(&cb, WPU_OP_RET);
    len_crc = build(mod_crc, 0xA201, cb.b, cb.n, imp_crc, 1, WPU_CAP_CRC32, 64, 1000);

    cb.n = 0;
    emit_imm(&cb, WPU_OP_PUSH, 40);
    emit_imm(&cb, WPU_OP_PUSH, 2);
    emit(&cb, WPU_OP_ADD);
    emit(&cb, WPU_OP_RET);
    len_add = build(mod_add, 0xA204, cb.b, cb.n, NULL, 0, 0, 64, 1000);

    cb.n = 0;
    emit_imm(&cb, WPU_OP_JMP, 0);
    len_loop = build(mod_loop, 0xA203, cb.b, cb.n, NULL, 0, 0, 64, 1000);

    /* A2-1598 length-aware sum: sums mem[0..INPUT_LEN). */
    {
        static const wpu_import_t imp_lsum[] = {
            {WPU_HOST_REDUCE_SUM, WPU_CAP_REDUCE},
            {WPU_HOST_INPUT_LEN, WPU_CAP_INPUT_LEN}};
        cb.n = 0;
        emit_imm(&cb, WPU_OP_PUSH, 0);
        emit_imm(&cb, WPU_OP_CALL_HOST, WPU_HOST_INPUT_LEN);
        emit_imm(&cb, WPU_OP_CALL_HOST, WPU_HOST_REDUCE_SUM);
        emit(&cb, WPU_OP_RET);
        len_lsum = (uint16_t)build(mod_lsum, WL_LSUM_ID, cb.b, cb.n, imp_lsum,
                                   2, WPU_CAP_REDUCE | WPU_CAP_INPUT_LEN, 4096,
                                   100000);
    }
}

/* --- scenarios -------------------------------------------------------------- */
static void scenario_happy(void)
{
    wpuctl_caps_t caps;
    uint32_t result = 0u;
    uint16_t got = 0u;
    uint8_t out[16];
    int rc;

    setup(1);
    rc = wpuctl_probe(&client, &caps);
    CHECK(rc == WCTL_OK);
    CHECK(caps.board_id == WPU_BOARD_A2PICO2);
    CHECK(caps.abi == WPU_ABI_VERSION);
    CHECK(caps.slot == WPU_SLOT_A2PICO2);
    CHECK(caps.max_frame == WPU_FRAME_MAX);
    CHECK((caps.caps & WPU_CAP_PING) != 0u);
    CHECK(wpuctl_ping(&client) == WCTL_OK);

    /* load + exec CRC32 module over "123456789", echo 9 bytes back */
    CHECK(wpuctl_load(&client, mod_crc, (uint16_t)len_crc) == WCTL_OK);
    rc = wpuctl_exec(&client, 0xA201, (const uint8_t *)"123456789", 9, 9,
                     &result, out, &got);
    CHECK(rc == WCTL_OK && result == 0xCBF43926u && got == 9u &&
          memcmp(out, "123456789", 9) == 0);

    CHECK(wpuctl_load(&client, mod_add, (uint16_t)len_add) == WCTL_OK);
    rc = wpuctl_exec(&client, 0xA204, NULL, 0, 0, &result, out, &got);
    CHECK(rc == WCTL_OK && result == 42u);

    /* status == fresh CAPS banner after activity (no module enumeration
     * opcode exists in the bridge ABI). */
    CHECK(wpuctl_probe(&client, &caps) == WCTL_OK && caps.slot == WPU_SLOT_A2PICO2);
    CHECK(wpuctl_ping(&client) == WCTL_OK);

    /* unload, then exec/unload must report NO_MODULE, survivor unaffected */
    CHECK(wpuctl_unload(&client, 0xA201) == WCTL_OK);
    rc = wpuctl_exec(&client, 0xA201, (const uint8_t *)"123456789", 9, 0,
                     &result, out, &got);
    CHECK(rc == WCTL_E_REJECTED && client.last_status == WCTL_BST_NO_MODULE);
    rc = wpuctl_unload(&client, 0xA201);
    CHECK(rc == WCTL_E_REJECTED && client.last_status == WCTL_BST_NO_MODULE);
    rc = wpuctl_exec(&client, 0xA204, NULL, 0, 0, &result, out, &got);
    CHECK(rc == WCTL_OK && result == 42u);
    CHECK(wpuctl_unload(&client, 0xA204) == WCTL_OK);
}

static void scenario_rejections(void)
{
    uint8_t bad[1024];
    uint32_t result = 0u;
    uint8_t out[4];
    uint16_t got = 0u;
    int rc;

    setup(1);
    /* fuel exhaustion: loop module stays loaded, device stays responsive */
    CHECK(wpuctl_load(&client, mod_loop, (uint16_t)len_loop) == WCTL_OK);
    rc = wpuctl_exec(&client, 0xA203, NULL, 0, 0, &result, out, &got);
    CHECK(rc == WCTL_E_REJECTED && client.last_status == WCTL_BST_FUEL &&
          client.last_subcode == WPU_ERR_FUEL);
    CHECK(wpuctl_ping(&client) == WCTL_OK);

    /* malformed module: bad magic -> VERIFY / FORMAT */
    memcpy(bad, mod_add, len_add);
    bad[0] ^= 0xFFu;
    rc = wpuctl_load(&client, bad, (uint16_t)len_add);
    CHECK(rc == WCTL_E_REJECTED && client.last_status == WCTL_BST_VERIFY &&
          client.last_subcode == WPU_ERR_FORMAT);

    /* CRC mismatch: flip a code byte, header code_crc32 now stale */
    memcpy(bad, mod_crc, len_crc);
    bad[len_crc - 1] ^= 0xA5u;
    rc = wpuctl_load(&client, bad, (uint16_t)len_crc);
    CHECK(rc == WCTL_E_REJECTED && client.last_status == WCTL_BST_VERIFY &&
          client.last_subcode == WPU_ERR_FORMAT);
    rc = wpuctl_exec(&client, 0xA201, (const uint8_t *)"123456789", 9, 0,
                     &result, out, &got);
    CHECK(rc == WCTL_E_REJECTED && client.last_status == WCTL_BST_NO_MODULE);

    /* CRC-16 frame corruption: flip a PING payload-region byte on the wire;
     * device answers FAULT/BAD_CRC and the next ping recovers. */
    loop_ctx.corrupt_at_put = loop_ctx.puts + 9; /* last CRC byte of PING frame */
    rc = wpuctl_ping(&client);
    CHECK(rc == WCTL_E_REJECTED && client.last_status == WPU_ST_BAD_CRC);
    loop_ctx.corrupt_at_put = -1;
    CHECK(wpuctl_ping(&client) == WCTL_OK);

    /* local bounds: oversized exec output refused before any wire traffic */
    rc = wpuctl_exec(&client, 0xA203, NULL, 0,
                     (uint16_t)WCTL_EXEC_OUT_MAX + 1u, &result, out, &got);
    CHECK(rc == WCTL_E_BADARG);
    CHECK(wpuctl_ping(&client) == WCTL_OK);
}

static const wpuctl_module_t *find_mod(const wpuctl_module_t *m, uint16_t n,
                                        uint32_t id)
{
    uint16_t i;
    for (i = 0; i < n; i++)
        if (m[i].module_id == id)
            return &m[i];
    return NULL;
}

static void scenario_list(void)
{
    wpuctl_module_t mods[4];
    uint16_t count = 99u;
    uint8_t slots = 0u;
    uint32_t result = 0u;
    uint8_t out[4];
    uint16_t got = 0u;
    const wpuctl_module_t *e;
    /* hand-built malformed/valid LIST payloads for the parse helper */
    uint8_t pl[32];

    setup(1);
    CHECK(wpuctl_list(&client, mods, 4, &count, &slots) == WCTL_OK);
    CHECK(count == 0u && slots == WPU_BRIDGE_SLOTS);

    /* parse-helper malformed shapes: truncated, count/length mismatch,
     * over-capacity, and one valid hand-built payload. */
    memset(pl, 0, sizeof pl);
    pl[0] = 2u;
    pl[1] = 2u; /* claims 2 entries, buffer below is truncated */
    CHECK(wpuctl_list_parse(pl, 12, mods, 4, &count, &slots) == WCTL_E_BADRESP);
    CHECK(wpuctl_list_parse(pl, 1, mods, 4, &count, &slots) == WCTL_E_BADRESP);
    pl[1] = 1u;
    wctl_wr32(pl + 2, 0x77u);
    wctl_wr16(pl + 6, 12u);
    wctl_wr16(pl + 8, 3u);
    pl[10] = WCTL_LIST_FLAG_LOADED;
    pl[11] = 1u;
    CHECK(wpuctl_list_parse(pl, 12, mods, 4, &count, &slots) == WCTL_OK &&
          count == 1u && mods[0].module_id == 0x77u && mods[0].code_size == 12u &&
          mods[0].exec_count == 3u && mods[0].slot == 1u);
    CHECK(wpuctl_list_parse(pl, 12, mods, 0, &count, &slots) == WCTL_E_BADRESP);

    CHECK(wpuctl_load(&client, mod_crc, (uint16_t)len_crc) == WCTL_OK);
    CHECK(wpuctl_load(&client, mod_add, (uint16_t)len_add) == WCTL_OK);
    CHECK(wpuctl_list(&client, mods, 4, &count, &slots) == WCTL_OK && count == 2u);
    e = find_mod(mods, count, 0xA201);
    CHECK(e != NULL && e->code_size == 16u && e->exec_count == 0u &&
          e->flags == WCTL_LIST_FLAG_LOADED);
    e = find_mod(mods, count, 0xA204);
    CHECK(e != NULL && e->code_size == 12u && e->exec_count == 0u);

    /* exec_count increments on successful exec only */
    CHECK(wpuctl_exec(&client, 0xA201, (const uint8_t *)"123456789", 9, 0,
                      &result, out, &got) == WCTL_OK);
    CHECK(wpuctl_exec(&client, 0xA201, (const uint8_t *)"123456789", 9, 0,
                      &result, out, &got) == WCTL_OK);
    CHECK(wpuctl_exec(&client, 0xA204, NULL, 0, 0, &result, out, &got) == WCTL_OK);
    CHECK(wpuctl_list(&client, mods, 4, &count, &slots) == WCTL_OK && count == 2u);
    e = find_mod(mods, count, 0xA201);
    CHECK(e != NULL && e->exec_count == 2u);
    e = find_mod(mods, count, 0xA204);
    CHECK(e != NULL && e->exec_count == 1u);

    /* malformed wire response: flip first payload byte -> CRC rejects it,
     * counts unchanged, next list recovers. */
    loop_ctx.resp_gets = 0;
    loop_ctx.flip_resp_at = 8; /* header(8) then payload[0] */
    CHECK(wpuctl_list(&client, mods, 4, &count, &slots) == WCTL_E_BADRESP);
    loop_ctx.flip_resp_at = -1;
    CHECK(wpuctl_list(&client, mods, 4, &count, &slots) == WCTL_OK && count == 2u);
    e = find_mod(mods, count, 0xA201);
    CHECK(e != NULL && e->exec_count == 2u);

    /* post-unload removal */
    CHECK(wpuctl_unload(&client, 0xA204) == WCTL_OK);
    CHECK(wpuctl_list(&client, mods, 4, &count, &slots) == WCTL_OK && count == 1u);
    CHECK(find_mod(mods, count, 0xA201) != NULL);
    CHECK(find_mod(mods, count, 0xA204) == NULL);
}

static int write_file(const char *path, const uint8_t *data, size_t n)
{
    FILE *f = fopen(path, "wb");
    size_t i;
    if (!f)
        return -1;
    for (i = 0; i < n; i++)
        if (fputc(data[i], f) == EOF) {
            fclose(f);
            return -1;
        }
    return fclose(f) == 0 ? 0 : -1;
}

static void scenario_builtin(void)
{
    static uint8_t img[WCTL_BUILTIN_SUM_LEN];
    static uint8_t payload[WCTL_EXEC_IN_MAX];
    static uint8_t big[WCTL_EXEC_IN_MAX + 1u];
    uint16_t mlen = 0u, plen = 0u, count = 0u, got = 0u;
    uint32_t mid = 0u, result = 0u;
    uint8_t out[8];
    wpuctl_module_t mods[4];
    const wpuctl_module_t *e;
    const uint8_t file_bytes[] = {10u, 20u, 30u, 0u, 255u};
    int rc;
    uint16_t i;

    /* builder: known name, alias, unknown name, small buffer */
    CHECK(wpuctl_builtin_build("sum", img, (uint16_t)sizeof img, &mlen, &mid) == 0);
    CHECK(mlen == WCTL_BUILTIN_SUM_LEN && mid == WCTL_BUILTIN_SUM_ID);
    CHECK(wctl_rd32(img + 8) == WCTL_BUILTIN_SUM_ID);
    CHECK(wpuctl_builtin_build("sum32", img, (uint16_t)sizeof img, NULL, NULL) == 0);
    CHECK(wpuctl_builtin_build("nope", img, (uint16_t)sizeof img, NULL, NULL) != 0);
    CHECK(wpuctl_builtin_build("sum", img, 8, NULL, NULL) != 0);
    CHECK(wpu_verify(img, mlen) == WPU_OK);

    setup(1);
    CHECK(wpuctl_load(&client, img, mlen) == WCTL_OK);
    CHECK(wpuctl_list(&client, mods, 4, &count, NULL) == WCTL_OK && count == 1u);
    e = find_mod(mods, count, WCTL_BUILTIN_SUM_ID);
    CHECK(e != NULL && e->code_size == 16u && e->exec_count == 0u);

    /* hex input -> exact oracle sum */
    CHECK(wpuctl_hex_decode("010203ff", payload, (uint16_t)sizeof payload, &plen) == 0);
    rc = wpuctl_exec(&client, mid, payload, plen, 0, &result, out, &got);
    CHECK(rc == WCTL_OK && result == 261u);

    /* malformed --hex shapes are rejected by the decoder */
    CHECK(wpuctl_hex_decode("01020", payload, (uint16_t)sizeof payload, &plen) != 0);
    CHECK(wpuctl_hex_decode("01xz", payload, (uint16_t)sizeof payload, &plen) != 0);

    /* -f file input -> exact oracle sum (embedded zero counts as zero) */
    CHECK(write_file("/tmp/wozix-1572-input.bin", file_bytes, sizeof file_bytes) == 0);
    CHECK(wpuctl_read_input_file("/tmp/wozix-1572-input.bin", payload,
                                 (uint16_t)sizeof payload, &plen) == 0 &&
          plen == (uint16_t)sizeof file_bytes &&
          memcmp(payload, file_bytes, sizeof file_bytes) == 0);
    rc = wpuctl_exec(&client, mid, payload, plen, plen, &result, out, &got);
    CHECK(rc == WCTL_OK && result == 315u && got == plen);

    /* -f error paths: missing file, oversized file (never truncated) */
    CHECK(wpuctl_read_input_file("/tmp/wozix-1572-does-not-exist.bin", payload,
                                 (uint16_t)sizeof payload, &plen) != 0);
    for (i = 0; i < (uint16_t)sizeof big; i++)
        big[i] = 1u;
    CHECK(write_file("/tmp/wozix-1572-big.bin", big, sizeof big) == 0);
    CHECK(wpuctl_read_input_file("/tmp/wozix-1572-big.bin", payload,
                                 (uint16_t)sizeof payload, &plen) == -2);
    /* oversized exec payload is refused locally too */
    CHECK(wpuctl_exec(&client, mid, payload, (uint16_t)WCTL_EXEC_IN_MAX + 1u,
                      0, &result, out, &got) == WCTL_E_BADARG);

    /* exec_count incremented exactly twice (hex + file successes) */
    CHECK(wpuctl_list(&client, mods, 4, &count, NULL) == WCTL_OK && count == 1u);
    e = find_mod(mods, count, WCTL_BUILTIN_SUM_ID);
    CHECK(e != NULL && e->exec_count == 2u);

    /* unload removes the built-in */
    CHECK(wpuctl_unload(&client, mid) == WCTL_OK);
    CHECK(wpuctl_list(&client, mods, 4, &count, NULL) == WCTL_OK && count == 0u);
    rc = wpuctl_exec(&client, mid, payload, 1, 0, &result, out, &got);
    CHECK(rc == WCTL_E_REJECTED && client.last_status == WCTL_BST_NO_MODULE);
}

static void scenario_bench_xor(void)
{
    static uint8_t img[WCTL_BUILTIN_SUM_LEN];
    uint8_t in[8];
    uint16_t mlen = 0u, plen = 0u, count = 0u, done = 0u;
    uint32_t xmid = 0u, smid = 0u, result = 0u;
    uint8_t out[4];
    uint16_t got = 0u;
    wpuctl_module_t mods[4];
    const wpuctl_module_t *e;
    int rc;

    /* xor built-in: builder, verify, alias */
    CHECK(wpuctl_builtin_build("xor", img, (uint16_t)sizeof img, &mlen, &xmid) == 0);
    CHECK(xmid == WCTL_BUILTIN_XOR_ID && mlen == WCTL_BUILTIN_SUM_LEN);
    CHECK(wctl_rd32(img + 8) == WCTL_BUILTIN_XOR_ID);
    CHECK(wpuctl_builtin_build("xor8", img, (uint16_t)sizeof img, NULL, NULL) == 0);
    CHECK(wpu_verify(img, mlen) == WPU_OK);
    CHECK(wpuctl_expected_xor((const uint8_t *)"123456789", 9) ==
          (uint32_t)('1' ^ '2' ^ '3' ^ '4' ^ '5' ^ '6' ^ '7' ^ '8' ^ '9'));
    CHECK(wpuctl_expected_sum((const uint8_t *)"123456789", 9) == 477u);

    setup(1);
    CHECK(wpuctl_load(&client, img, mlen) == WCTL_OK);
    CHECK(wpuctl_hex_decode("0f10ff5a", in, (uint16_t)sizeof in, &plen) == 0);
    rc = wpuctl_exec(&client, xmid, in, plen, 0, &result, out, &got);
    CHECK(rc == WCTL_OK && result == wpuctl_expected_xor(in, plen));

    /* bench: 16 verified iterations, exec_count tracks them (+1 above) */
    rc = wpuctl_bench(&client, xmid, in, plen, 16,
                      wpuctl_expected_xor(in, plen), &done);
    CHECK(rc == WCTL_OK && done == 16u);
    CHECK(wpuctl_list(&client, mods, 4, &count, NULL) == WCTL_OK && count == 1u);
    e = find_mod(mods, count, xmid);
    CHECK(e != NULL && e->exec_count == 17u);

    /* mismatch stops at the first bad iteration, exactly one exec spent */
    done = 99u;
    rc = wpuctl_bench(&client, xmid, in, plen, 8,
                      wpuctl_expected_xor(in, plen) ^ 0xFFu, &done);
    CHECK(rc == WCTL_E_MISMATCH && done == 0u);
    CHECK(wpuctl_list(&client, mods, 4, &count, NULL) == WCTL_OK);
    e = find_mod(mods, count, xmid);
    CHECK(e != NULL && e->exec_count == 18u);

    /* invalid -n shapes refused locally, no wire traffic spent */
    CHECK(wpuctl_bench(&client, xmid, in, plen, 0, 0, &done) == WCTL_E_BADARG);
    CHECK(wpuctl_bench(&client, xmid, in, plen,
                       (uint16_t)WCTL_BENCH_MAX_ITERS + 1u, 0, &done) == WCTL_E_BADARG);
    CHECK(wpuctl_list(&client, mods, 4, &count, NULL) == WCTL_OK);
    e = find_mod(mods, count, xmid);
    CHECK(e != NULL && e->exec_count == 18u);

    /* bench against an unloaded module surfaces the device rejection */
    CHECK(wpuctl_unload(&client, xmid) == WCTL_OK);
    rc = wpuctl_bench(&client, xmid, in, plen, 4,
                      wpuctl_expected_xor(in, plen), &done);
    CHECK(rc == WCTL_E_REJECTED && client.last_status == WCTL_BST_NO_MODULE);

    /* sum built-in still benches to its oracle */
    CHECK(wpuctl_builtin_build("sum", img, (uint16_t)sizeof img, &mlen, &smid) == 0);
    CHECK(wpuctl_load(&client, img, mlen) == WCTL_OK);
    rc = wpuctl_bench(&client, smid, (const uint8_t *)"123456789", 9, 4,
                      wpuctl_expected_sum((const uint8_t *)"123456789", 9), &done);
    CHECK(rc == WCTL_OK && done == 4u);
    CHECK(wpuctl_unload(&client, smid) == WCTL_OK);
    CHECK(wpuctl_list(&client, mods, 4, &count, NULL) == WCTL_OK && count == 0u);
}

static void scenario_file_module(void)
{
    static uint8_t img[WCTL_MOD_MAX];
    static uint8_t big[WCTL_MOD_MAX + 1u];
    uint16_t n = 0u, got = 0u;
    uint32_t result = 0u;
    uint8_t out[4];
    int rc;
    uint16_t i;

    setup(1);
    /* load -f core path: write mod_add to disk, read it back whole */
    CHECK(write_file("/tmp/wozix-1574-mod.wpu", mod_add, len_add) == 0);
    CHECK(wpuctl_read_input_file("/tmp/wozix-1574-mod.wpu", img,
                                 (uint16_t)sizeof img, &n) == 0 &&
          n == (uint16_t)len_add && memcmp(img, mod_add, len_add) == 0);
    CHECK(wpuctl_load(&client, img, n) == WCTL_OK);
    rc = wpuctl_exec(&client, 0xA204, NULL, 0, 0, &result, out, &got);
    CHECK(rc == WCTL_OK && result == 42u);
    CHECK(wpuctl_unload(&client, 0xA204) == WCTL_OK);

    /* missing file */
    CHECK(wpuctl_read_input_file("/tmp/wozix-1574-nope.wpu", img,
                                 (uint16_t)sizeof img, &n) != 0);
    /* oversized file: rejected, never truncated */
    for (i = 0; i < (uint16_t)sizeof big; i++)
        big[i] = 0x5Au;
    CHECK(write_file("/tmp/wozix-1574-big.wpu", big, sizeof big) == 0);
    CHECK(wpuctl_read_input_file("/tmp/wozix-1574-big.wpu", img,
                                 (uint16_t)sizeof img, &n) == -2);
    /* too-small image refused locally; truncated image rejected by verify */
    CHECK(wpuctl_load(&client, img, 8) == WCTL_E_BADARG);
    CHECK(write_file("/tmp/wozix-1574-trunc.wpu", mod_add, 20) == 0);
    CHECK(wpuctl_read_input_file("/tmp/wozix-1574-trunc.wpu", img,
                                 (uint16_t)sizeof img, &n) == 0 && n == 20u);
    rc = wpuctl_load(&client, img, n);
    CHECK(rc == WCTL_E_REJECTED && client.last_status == WCTL_BST_VERIFY);
    CHECK(wpuctl_ping(&client) == WCTL_OK);
}

static void scenario_missing_slot(void)
{
    wpuctl_caps_t caps;
    wpuctl_module_t mods[2];
    uint16_t count = 0u;
    setup(0);
    CHECK(wpuctl_probe(&client, &caps) == WCTL_E_NODEV);
    wpuctl_init(&client, &bus);
    CHECK(wpuctl_ping(&client) == WCTL_E_NODEV);
    wpuctl_init(&client, &bus);
    CHECK(wpuctl_list(&client, mods, 2, &count, NULL) == WCTL_E_NODEV);
}

/* --- A2-1586 workload modules: host references + end-to-end scenario ------- */

#define WL_ADLER_ID 0xA260u
#define WL_COMP_ID 0xA261u
#define WL_DEC_ID 0xA262u

static uint32_t wl_ref_adler32(const uint8_t *p, uint16_t n)
{
    uint32_t a = 1u, b = 0u;
    uint16_t i;
    for (i = 0u; i < n; i++) {
        a = (a + p[i]) % 65521u;
        b = (b + a) % 65521u;
    }
    return (b << 16) | a;
}

static uint16_t wl_ref_compress(const uint8_t *in, uint16_t n, uint8_t *out)
{
    uint16_t rp = 0u, wp = 0u;
    while (rp < n) {
        uint8_t byte = in[rp];
        uint16_t run = 1u;
        while ((uint16_t)(rp + run) < n && in[rp + run] == byte && run < 255u)
            run++;
        out[wp++] = (uint8_t)run;
        out[wp++] = byte;
        rp = (uint16_t)(rp + run);
    }
    return wp;
}

static int wl_read_file(const char *path, uint8_t *buf, uint16_t cap,
                        uint16_t *n)
{
    FILE *f = fopen(path, "rb");
    size_t got;
    if (!f)
        return -1;
    got = fread(buf, 1, cap, f);
    if (ferror(f) || !feof(f)) {
        fclose(f);
        return -1;
    }
    fclose(f);
    *n = (uint16_t)got;
    return 0;
}

static uint8_t wl_adler[4096], wl_comp[4096], wl_dec[4096];
static uint16_t wl_adler_n, wl_comp_n, wl_dec_n;

static void wl_load_images(const char *dir)
{
    char path[512];
    snprintf(path, sizeof path, "%s/adler32.wpu", dir);
    if (wl_read_file(path, wl_adler, (uint16_t)sizeof wl_adler, &wl_adler_n) != 0) {
        printf("test_wpuctl_loopback: cannot read %s\n", path);
        exit(1);
    }
    snprintf(path, sizeof path, "%s/rle_compress.wpu", dir);
    if (wl_read_file(path, wl_comp, (uint16_t)sizeof wl_comp, &wl_comp_n) != 0) {
        printf("test_wpuctl_loopback: cannot read %s\n", path);
        exit(1);
    }
    snprintf(path, sizeof path, "%s/rle_decompress.wpu", dir);
    if (wl_read_file(path, wl_dec, (uint16_t)sizeof wl_dec, &wl_dec_n) != 0) {
        printf("test_wpuctl_loopback: cannot read %s\n", path);
        exit(1);
    }
}

static void scenario_workloads(void)
{
    uint8_t in[4u + 244u];
    uint8_t out[WCTL_EXEC_OUT_MAX];
    uint8_t ref[2u * 244u];
    uint8_t bad[4096];
    uint32_t result = 0u;
    uint16_t got = 0u, ref_n = 0u, count = 0u;
    wpuctl_module_t mods[4];
    uint16_t i;
    int rc;

    /* --- adler32: empty, 1 byte, max payload ---------------------------- */
    setup(1);
    CHECK(wpuctl_load(&client, wl_adler, wl_adler_n) == WCTL_OK);
    wctl_wr32(in, 0u);
    rc = wpuctl_exec(&client, WL_ADLER_ID, in, 4u, 0u, &result, out, &got);
    CHECK(rc == WCTL_OK && result == 1u); /* Adler-32 of empty = 1 */
    wctl_wr32(in, 1u);
    in[4] = 0xFFu;
    rc = wpuctl_exec(&client, WL_ADLER_ID, in, 5u, 0u, &result, out, &got);
    CHECK(rc == WCTL_OK && result == wl_ref_adler32(in + 4, 1u));
    for (i = 0u; i < 244u; i++)
        in[4u + i] = (uint8_t)(i * 7u + 3u);
    wctl_wr32(in, 244u);
    rc = wpuctl_exec(&client, WL_ADLER_ID, in, 248u, 0u, &result, out, &got);
    CHECK(rc == WCTL_OK && result == wl_ref_adler32(in + 4, 244u));
    CHECK(wpuctl_list(&client, mods, 4u, &count, NULL) == WCTL_OK && count == 1u);
    CHECK(mods[0].module_id == WL_ADLER_ID && mods[0].exec_count == 3u);

    /* --- rle_compress: empty, 1 byte, 244-run, incompressible ----------- */
    CHECK(wpuctl_load(&client, wl_comp, wl_comp_n) == WCTL_OK);
    wctl_wr32(in, 0u);
    rc = wpuctl_exec(&client, WL_COMP_ID, in, 4u, 0u, &result, out, &got);
    CHECK(rc == WCTL_OK && result == 0u && got == 0u);
    wctl_wr32(in, 1u);
    in[4] = 0x5Au;
    ref_n = wl_ref_compress(in + 4, 1u, ref);
    rc = wpuctl_exec(&client, WL_COMP_ID, in, 5u, ref_n, &result, out, &got);
    CHECK(rc == WCTL_OK && result == ref_n && got == ref_n &&
          memcmp(out, ref, ref_n) == 0);
    memset(in + 4, 'A', 244u);
    wctl_wr32(in, 244u);
    ref_n = wl_ref_compress(in + 4, 244u, ref);
    CHECK(ref_n == 2u);
    rc = wpuctl_exec(&client, WL_COMP_ID, in, 248u, ref_n, &result, out, &got);
    CHECK(rc == WCTL_OK && result == 2u && memcmp(out, ref, 2u) == 0);
    for (i = 0u; i < 126u; i++)
        in[4u + i] = (uint8_t)(i * 31u + 5u);
    wctl_wr32(in, 126u);
    ref_n = wl_ref_compress(in + 4, 126u, ref);
    CHECK(ref_n == 252u);
    rc = wpuctl_exec(&client, WL_COMP_ID, in, 130u, ref_n, &result, out, &got);
    CHECK(rc == WCTL_OK && result == 252u && got == 252u &&
          memcmp(out, ref, 252u) == 0);

    /* --- rle_decompress: 200-run, 244-run, 120-byte incompressible ------ */
    CHECK(wpuctl_load(&client, wl_dec, wl_dec_n) == WCTL_OK);
    memset(in + 4, 'A', 200u);
    ref_n = wl_ref_compress(in + 4, 200u, ref);
    CHECK(ref_n == 2u);
    wctl_wr32(in, ref_n);
    memcpy(in + 4u, ref, ref_n);
    rc = wpuctl_exec(&client, WL_DEC_ID, in, (uint16_t)(4u + ref_n), 200u,
                     &result, out, &got);
    CHECK(rc == WCTL_OK && result == 200u && got == 200u);
    for (i = 0u; i < 200u; i++)
        CHECK(out[i] == 'A');
    memset(in + 4, 'A', 244u);
    ref_n = wl_ref_compress(in + 4, 244u, ref);
    wctl_wr32(in, ref_n);
    memcpy(in + 4u, ref, ref_n);
    rc = wpuctl_exec(&client, WL_DEC_ID, in, (uint16_t)(4u + ref_n), 244u,
                     &result, out, &got);
    CHECK(rc == WCTL_OK && result == 244u && got == 244u);
    for (i = 0u; i < 244u; i++)
        CHECK(out[i] == 'A');
    for (i = 0u; i < 120u; i++)
        in[4u + i] = (uint8_t)(i * 13u + 1u);
    ref_n = wl_ref_compress(in + 4, 120u, ref);
    CHECK(ref_n == 240u);
    wctl_wr32(in, ref_n);
    memcpy(in + 4u, ref, ref_n);
    rc = wpuctl_exec(&client, WL_DEC_ID, in, (uint16_t)(4u + ref_n), 120u,
                     &result, out, &got);
    CHECK(rc == WCTL_OK && result == 120u && got == 120u);
    for (i = 0u; i < 120u; i++)
        CHECK(out[i] == (uint8_t)(i * 13u + 1u));

    /* --- fault isolation ------------------------------------------------ */
    /* bridge fuel cap: adler32 declares 100000 fuel, the cap is 1000 */
    setup_cap(1, 1000u);
    CHECK(wpuctl_load(&client, wl_adler, wl_adler_n) == WCTL_OK);
    wctl_wr32(in, 4u);
    in[4] = 'A';
    in[5] = 'B';
    in[6] = 'C';
    in[7] = 'D';
    rc = wpuctl_exec(&client, WL_ADLER_ID, in, 8u, 0u, &result, out, &got);
    CHECK(rc == WCTL_E_REJECTED && client.last_status == WPU_BST_FUEL &&
          client.last_subcode == WPU_ERR_FUEL);
    CHECK(wpuctl_ping(&client) == WCTL_OK);
    /* a module inside the cap still runs on the same bridge */
    CHECK(wpuctl_load(&client, mod_add, (uint16_t)len_add) == WCTL_OK);
    rc = wpuctl_exec(&client, 0xA204u, NULL, 0u, 0u, &result, out, &got);
    CHECK(rc == WCTL_OK && result == 42u);

    /* VM bounds fault: 0xFFFFFFFF length prefix traps inside the VM.
     * Fresh bridge at the default fuel cap so the fuel gate cannot mask
     * the VM fault. */
    setup(1);
    CHECK(wpuctl_load(&client, wl_adler, wl_adler_n) == WCTL_OK);
    wctl_wr32(in, 0xFFFFFFFFu);
    rc = wpuctl_exec(&client, WL_ADLER_ID, in, 8u, 0u, &result, out, &got);
    CHECK(rc == WCTL_E_REJECTED && client.last_status == WPU_BST_VM_FAULT &&
          client.last_subcode == WPU_ERR_BOUNDS);
    /* the module stays loaded and the next valid exec works */
    wctl_wr32(in, 4u);
    rc = wpuctl_exec(&client, WL_ADLER_ID, in, 8u, 0u, &result, out, &got);
    CHECK(rc == WCTL_OK && result == wl_ref_adler32(in + 4, 4u));

    /* verifier rejection frees the slot; the bridge stays responsive */
    memcpy(bad, wl_adler, wl_adler_n);
    bad[0] ^= 0xFFu;
    rc = wpuctl_load(&client, bad, wl_adler_n);
    CHECK(rc == WCTL_E_REJECTED && client.last_status == WPU_BST_VERIFY &&
          client.last_subcode == WPU_ERR_FORMAT);
    CHECK(wpuctl_ping(&client) == WCTL_OK);
    CHECK(wpuctl_load(&client, wl_adler, wl_adler_n) == WCTL_OK);
    CHECK(wpuctl_unload(&client, WL_ADLER_ID) == WCTL_OK);
}

/* --- WSP_SVC_TRACE scenario (A2-1590) ------------------------------------- */
static a2f_event_t trace_store[256];
static wpu_trace_svc_t trace_svc;

static void scenario_trace(void)
{
    static uint8_t drained[WCTL_TR_DRAIN_MAX_RECORDS * WCTL_TR_RECORD_LEN];
    static uint8_t direct[65584];
    static uint8_t wire[65584];
    static a2f_event_t evs[256];
    wpuctl_trace_filter_t f;
    wpuctl_trace_status_t st;
    size_t direct_len = 0u, wire_len = 0u;
    uint32_t next = 0u, total = 0u, i;
    a2f_header_t hdr;
    int rc;

    /* Fresh proto with the trace service attached (this scenario speaks
     * WSP_SVC_TRACE + legacy commands only). */
    memset(rx_storage, 0, sizeof rx_storage);
    memset(tx_storage, 0, sizeof tx_storage);
    CHECK(wpu_ring_init(&rx_ring, rx_storage, RING_CAP) == 0);
    CHECK(wpu_ring_init(&tx_ring, tx_storage, RING_CAP) == 0);
    wpu_proto_init(&proto, wpu_board_a2pico2());
    CHECK(wpu_trace_svc_init(&trace_svc, trace_store, 256u) == 0);
    CHECK(wpu_trace_svc_attach(&trace_svc, &proto) == 0);
    loop_ctx.present = 1;
    loop_ctx.corrupt_at_put = -1;
    loop_ctx.flip_resp_at = -1;
    loop_ctx.puts = 0;
    loop_ctx.resp_gets = 0;
    bus.ctx = &loop_ctx;
    bus.put = loop_put;
    bus.get = loop_get;
    wpuctl_init(&client, &bus);

    /* ARM a SYNC-only capture through the client core. */
    memset(&f, 0, sizeof f);
    f.required_mask = WCTL_TR_FLAG_SYNC;
    f.required_value = WCTL_TR_FLAG_SYNC;
    CHECK(wpuctl_trace_arm(&client, &f) == WCTL_OK);

    /* Deterministic event run: 50 opcode fetches, $C0xx/RAM traffic and
     * an IRQ/RTI tail. Only the 53 SYNC records may be captured. */
    for (i = 0u; i < 100u; i++) {
        uint16_t addr = (uint16_t)(0x2000u + i);
        uint8_t flags = A2F_FLAG_WRITE;
        uint8_t data = (uint8_t)i;
        if ((i & 1u) == 0u) {
            addr = (uint16_t)(0x0300u + (i & 0x1Fu));
            flags = A2F_FLAG_SYNC;
            data = 0xEAu;
        } else if ((i % 4u) == 1u) {
            addr = (uint16_t)(0xC000u + i);
            flags = A2F_FLAG_IOSEL;
        }
        wpu_trace_svc_push(&trace_svc, (uint32_t)(i * 2u + 2u), addr, data,
                           flags);
    }
    wpu_trace_svc_push(&trace_svc, 230u, 0x0300u, 0x58u,
                       A2F_FLAG_SYNC | A2F_FLAG_IRQ);
    wpu_trace_svc_push(&trace_svc, 232u, 0xFFFEu, 0x00u, A2F_FLAG_IRQ);
    wpu_trace_svc_push(&trace_svc, 234u, 0x0400u, 0x40u,
                       A2F_FLAG_SYNC | A2F_FLAG_IRQ);
    wpu_trace_svc_push(&trace_svc, 236u, 0x0404u, 0xA9u, A2F_FLAG_SYNC);

    CHECK(wpuctl_trace_status(&client, &st) == WCTL_OK);
    CHECK(st.armed == 1u && st.capacity_records == 256u);
    CHECK(st.ring_count == 53u &&
          st.ring_count == (uint16_t)a2f_capture_count(&trace_svc.cap));
    CHECK(st.capacity_records == 256u);

    /* Drain through the core, rebuild the a2trace_v1 file and compare
     * with the direct serializer. */
    for (;;) {
        uint32_t got_start = 0u;
        uint16_t count = 0u;
        uint8_t last = 0u;
        rc = wpuctl_trace_drain_chunk(&client, next,
                                      (uint8_t)WCTL_TR_DRAIN_MAX_RECORDS,
                                      &got_start, &count, &last, drained,
                                      (uint16_t)sizeof drained);
        CHECK(rc == WCTL_OK && got_start == next);
        if (rc != WCTL_OK)
            break;
        for (i = 0u; i < count; i++) {
            const uint8_t *r = &drained[i * WCTL_TR_RECORD_LEN];
            evs[total + i].delta_cycles = wctl_rd32(r);
            evs[total + i].address = wctl_rd16(r + 4);
            evs[total + i].data = r[6];
            evs[total + i].flags = r[7];
        }
        total += count;
        next += count;
        if (last != 0u || count == 0u)
            break;
    }
    CHECK(total == st.ring_count);

    wpuctl_trace_header_build(&st, wire);
    for (i = 0u; i < total; i++)
        a2f_event_encode(&evs[i],
                         &wire[WCTL_TR_HEADER_LEN + i * A2F_RECORD_SIZE]);
    wire_len = WCTL_TR_HEADER_LEN + (size_t)total * A2F_RECORD_SIZE;
    CHECK(a2f_capture_serialize(&trace_svc.cap, direct, sizeof direct,
                                &direct_len) == 0);
    CHECK(direct_len == wire_len &&
          memcmp(direct, wire, direct_len) == 0);
    CHECK(a2f_trace_check(wire, wire_len, &hdr, NULL).code == A2F_CHECK_OK);
    CHECK(hdr.recorded == (uint64_t)total && hdr.capacity_records == 256u);
    CHECK(hdr.total_cycles ==
          ((uint64_t)st.total_lo | ((uint64_t)st.total_hi << 32)));

    /* Service error paths over the real wire. */
    memset(&f, 0, sizeof f);
    f.io_mode = 9u;
    rc = wpuctl_trace_arm(&client, &f);
    CHECK(rc == WCTL_E_REJECTED &&
          client.last_status == WCTL_TRST_BAD_FILTER &&
          client.last_subcode == WCTL_TR_FIELD_IO_MODE);
    CHECK(wpuctl_trace_status(&client, &st) == WCTL_OK);
    rc = wpuctl_trace_drain_chunk(&client, 100000u, 1u, NULL, NULL, NULL,
                                  drained, (uint16_t)sizeof drained);
    CHECK(rc == WCTL_E_REJECTED &&
          client.last_status == WCTL_TRST_BAD_INDEX);
    rc = wpuctl_trace_drain_chunk(&client, 0u,
                                  (uint8_t)(WCTL_TR_DRAIN_MAX_RECORDS + 1u),
                                  NULL, NULL, NULL, drained,
                                  (uint16_t)sizeof drained);
    CHECK(rc == WCTL_E_BADARG);

    /* Re-arm restarts the ring; RESET clears and disarms; legacy PING
     * still works with the trace hook attached. */
    memset(&f, 0, sizeof f);
    CHECK(wpuctl_trace_arm(&client, &f) == WCTL_OK);
    CHECK(a2f_capture_count(&trace_svc.cap) == 0u);
    CHECK(wpuctl_trace_reset(&client) == WCTL_OK);
    CHECK(trace_svc.armed == 0u && a2f_capture_count(&trace_svc.cap) == 0u);
    CHECK(wpuctl_ping(&client) == WCTL_OK);
}

/* --- multi-module coexistence (A2-1597) ----------------------------------- */
static void scenario_multi_modules(void)
{
    wpuctl_module_t mods[4];
    uint16_t count = 0u;
    uint8_t slots = 0u;
    uint32_t result = 0u;
    uint8_t out[8];
    uint16_t got = 0u;
    const wpuctl_module_t *e;
    uint8_t in[8];
    uint16_t hits = 0u, i;

    setup(1);

    /* three distinct modules co-resident in the three bridge slots */
    CHECK(wpuctl_load(&client, mod_crc, (uint16_t)len_crc) == WCTL_OK);
    CHECK(wpuctl_load(&client, mod_add, (uint16_t)len_add) == WCTL_OK);
    CHECK(wpuctl_load(&client, wl_adler, wl_adler_n) == WCTL_OK);
    CHECK(wpuctl_list(&client, mods, 4, &count, &slots) == WCTL_OK);
    CHECK(count == 3u && slots == WPU_BRIDGE_SLOTS);
    e = find_mod(mods, count, 0xA201);
    CHECK(e != NULL && e->slot == 0u);
    e = find_mod(mods, count, 0xA204);
    CHECK(e != NULL && e->slot == 1u);
    e = find_mod(mods, count, WL_ADLER_ID);
    CHECK(e != NULL && e->slot == 2u);

    /* each co-resident module executes with its known vector */
    CHECK(wpuctl_exec(&client, 0xA201, (const uint8_t *)"123456789", 9u, 0u,
                      &result, out, &got) == WCTL_OK);
    CHECK(result == wctl_crc32((const uint8_t *)"123456789", 9u));
    CHECK(wpuctl_exec(&client, 0xA204, NULL, 0u, 0u, &result, out, &got) ==
          WCTL_OK);
    CHECK(result == 42u);
    memset(in, 0, sizeof in);
    wctl_wr32(in, 4u);
    in[4] = 'A';
    in[5] = 'B';
    in[6] = 'C';
    in[7] = 'D';
    CHECK(wpuctl_exec(&client, WL_ADLER_ID, in, 8u, 0u, &result, out, &got) ==
          WCTL_OK);
    CHECK(result == wl_ref_adler32(in + 4, 4u));

    /* unload the middle slot and reload it: count recovers, slot reused */
    CHECK(wpuctl_unload(&client, 0xA204) == WCTL_OK);
    CHECK(wpuctl_list(&client, mods, 4, &count, &slots) == WCTL_OK &&
          count == 2u);
    CHECK(find_mod(mods, count, 0xA204) == NULL);
    CHECK(wpuctl_load(&client, mod_add, (uint16_t)len_add) == WCTL_OK);
    CHECK(wpuctl_list(&client, mods, 4, &count, &slots) == WCTL_OK &&
          count == 3u);
    e = find_mod(mods, count, 0xA204);
    CHECK(e != NULL && e->slot == 1u);
    CHECK(wpuctl_exec(&client, 0xA204, NULL, 0u, 0u, &result, out, &got) ==
              WCTL_OK &&
          result == 42u);

    /* duplicate id replaces in place: still three entries, one 0xA201 */
    CHECK(wpuctl_load(&client, mod_crc, (uint16_t)len_crc) == WCTL_OK);
    CHECK(wpuctl_list(&client, mods, 4, &count, &slots) == WCTL_OK &&
          count == 3u);
    for (i = 0u; i < count; i++) {
        if (mods[i].module_id == 0xA201u) {
            hits++;
        }
    }
    CHECK(hits == 1u);
    CHECK(wpuctl_exec(&client, 0xA201, (const uint8_t *)"123456789", 9u, 0u,
                      &result, out, &got) == WCTL_OK);
    CHECK(result == wctl_crc32((const uint8_t *)"123456789", 9u));

    /* slot-full: a fourth distinct id evicts round-robin; the evicted
     * module reloads and runs again, the table stays consistent */
    CHECK(wpuctl_load(&client, mod_loop, (uint16_t)len_loop) == WCTL_OK);
    CHECK(wpuctl_list(&client, mods, 4, &count, &slots) == WCTL_OK &&
          count == 3u);
    CHECK(find_mod(mods, count, 0xA203) != NULL);
    CHECK(find_mod(mods, count, 0xA204) == NULL);
    CHECK(wpuctl_unload(&client, 0xA203) == WCTL_OK);
    CHECK(wpuctl_load(&client, mod_add, (uint16_t)len_add) == WCTL_OK);
    CHECK(wpuctl_list(&client, mods, 4, &count, &slots) == WCTL_OK &&
          count == 3u);
    CHECK(wpuctl_exec(&client, 0xA204, NULL, 0u, 0u, &result, out, &got) ==
              WCTL_OK &&
          result == 42u);
}

/* --- streaming EXEC staging (A2-1598) ------------------------------------- */
typedef struct {
    uint8_t *buf;
    uint16_t cap;
    uint16_t got;
} sink_t;

static int sink_collect(void *ctx, uint16_t off, const uint8_t *src,
                        uint16_t n)
{
    sink_t *s = (sink_t *)ctx;

    if ((uint32_t)off + (uint32_t)n > s->cap)
        return -1;
    memcpy(s->buf + off, src, n);
    s->got = (uint16_t)(off + n);
    return 0;
}

/* A2-1602: staged output (EXEC_READ) — identity over the length-aware
 * module at every size, then a genuine RLE transform against the host
 * reference compressor, plus the out_len bounds rejections. */
static void scenario_stream_out(void)
{
    static uint8_t in[WCTL_EXEC_STREAM_MAX];
    static uint8_t ref[4096];
    static uint8_t got_buf[WCTL_EXEC_STREAM_MAX];
    static const uint16_t outs[] = {252u, 253u, 512u, 1024u, 4096u};
    static const uint16_t raws[] = {1024u, 3072u};
    sink_t sink;
    uint32_t result = 0u;
    uint16_t got = 0u, ref_n, i;
    size_t k;

    /* 1. identity output: EXEC_END inline <=252, EXEC_READ above */
    setup(1);
    CHECK(wpuctl_load(&client, mod_lsum, len_lsum) == WCTL_OK);
    for (k = 0u; k < sizeof(outs) / sizeof(outs[0]); k++) {
        uint16_t out_len = outs[k];

        for (i = 0u; i < out_len; i++)
            in[i] = (uint8_t)(i * 7u + 1u);
        sink.buf = got_buf;
        sink.cap = (uint16_t)sizeof got_buf;
        sink.got = 0u;
        result = 0u;
        got = 0u;
        CHECK(wpuctl_exec_stream_sink(&client, WL_LSUM_ID, out_len, out_len,
                                      wctl_mem_src, in, &result, sink_collect,
                                      &sink, &got) == WCTL_OK);
        CHECK(got == out_len && sink.got == out_len &&
              memcmp(got_buf, in, out_len) == 0);
    }

    /* 2. genuine transform: host-compressed RLE -> module decompress */
    setup(1);
    CHECK(wpuctl_load(&client, wl_dec, wl_dec_n) == WCTL_OK);
    for (k = 0u; k < sizeof(raws) / sizeof(raws[0]); k++) {
        uint16_t raw = raws[k];

        for (i = 0u; i < raw; i++)
            ref[i] = (uint8_t)(i / 16u); /* 16-byte runs */
        ref_n = wl_ref_compress(ref, raw, in + 4u);
        CHECK(ref_n != 0u && ref_n <= 928u);
        wctl_wr32(in, ref_n);
        sink.buf = got_buf;
        sink.cap = (uint16_t)sizeof got_buf;
        sink.got = 0u;
        result = 0u;
        got = 0u;
        CHECK(wpuctl_exec_stream_sink(&client, WL_DEC_ID,
                                      (uint32_t)(4u + ref_n), raw,
                                      wctl_mem_src, in, &result, sink_collect,
                                      &sink, &got) == WCTL_OK);
        CHECK(result == raw && got == raw && sink.got == raw &&
              memcmp(got_buf, ref, raw) == 0);
    }

    /* 3. bounds: client-side ceiling and the bridge mem_ceiling gate */
    CHECK(wpuctl_exec_stream_sink(&client, WL_DEC_ID, 4u,
                                  (uint16_t)(WCTL_EXEC_OUT_STREAM_MAX + 1u),
                                  wctl_mem_src, in, &result, sink_collect,
                                  &sink, &got) == WCTL_E_BADARG);
    setup(1);
    CHECK(wpuctl_load(&client, wl_adler, wl_adler_n) == WCTL_OK);
    /* wl_adler mem_ceiling is 2048: out_len 2049 must be rejected */
    CHECK(wpuctl_exec_stream_sink(&client, WL_ADLER_ID, 4u, 2049u,
                                  wctl_mem_src, in, &result, sink_collect,
                                  &sink, &got) == WCTL_E_REJECTED);
    /* the device stays healthy after the rejected stream */
    CHECK(wpuctl_ping(&client) == WCTL_OK);
}

/* A2-1607: unpadded variable-length output — the module's result is the
 * actual produced length, which differs from both in_len and max_out. */
static void scenario_var_out(void)
{
    static uint8_t in[WCTL_EXEC_STREAM_MAX];
    static uint8_t ref[4096];
    static uint8_t ref_comp[4096];
    static uint8_t got_buf[WCTL_EXEC_STREAM_MAX];
    sink_t sink;
    uint32_t result = 0u;
    uint16_t got = 0u, ref_n, i;

    /* 1. compress: 1008 B raw -> actual 126 B (< in_len 1012, max 1024).
     * The module copies its payload to scratch 1024, so the staged
     * payload must end below 1024 (1008 + 4 prefix). */
    setup(1);
    CHECK(wpuctl_load(&client, wl_comp, wl_comp_n) == WCTL_OK);
    for (i = 0u; i < 1008u; i++)
        ref[i] = (uint8_t)(i / 16u);
    ref_n = wl_ref_compress(ref, 1008u, ref_comp);
    CHECK(ref_n == 126u);
    wctl_wr32(in, 1008u);
    memcpy(in + 4u, ref, 1008u);
    sink.buf = got_buf;
    sink.cap = (uint16_t)sizeof got_buf;
    sink.got = 0u;
    CHECK(wpuctl_exec_stream_sink(&client, WL_COMP_ID, 1012u, 1024u,
                                  wctl_mem_src, in, &result, sink_collect,
                                  &sink, &got) == WCTL_OK);
    CHECK(result == ref_n && got == ref_n && sink.got == ref_n &&
          memcmp(got_buf, ref_comp, ref_n) == 0);

    /* 2. decompress: host-compressed 3072 B (384 B) -> actual 3072 B */
    setup(1);
    CHECK(wpuctl_load(&client, wl_dec, wl_dec_n) == WCTL_OK);
    for (i = 0u; i < 3072u; i++)
        ref[i] = (uint8_t)(i / 16u);
    ref_n = wl_ref_compress(ref, 3072u, in + 4u);
    CHECK(ref_n == 384u);
    wctl_wr32(in, ref_n);
    sink.buf = got_buf;
    sink.cap = (uint16_t)sizeof got_buf;
    sink.got = 0u;
    CHECK(wpuctl_exec_stream_sink(&client, WL_DEC_ID, (uint32_t)(4u + ref_n),
                                  3072u, wctl_mem_src, in, &result,
                                  sink_collect, &sink, &got) == WCTL_OK);
    CHECK(result == 3072u && got == 3072u && sink.got == 3072u &&
          memcmp(got_buf, ref, 3072u) == 0);

    /* 3. full 4 KiB: 4092 B raw -> actual 512 B, then back to 4092 B */
    setup(1);
    CHECK(wpuctl_load(&client, wl_comp, wl_comp_n) == WCTL_OK);
    for (i = 0u; i < 4092u; i++)
        ref[i] = (uint8_t)(i / 16u);
    ref_n = wl_ref_compress(ref, 4092u, ref_comp);
    CHECK(ref_n == 512u);
    wctl_wr32(in, 4092u);
    memcpy(in + 4u, ref, 4092u);
    sink.buf = got_buf;
    sink.cap = (uint16_t)sizeof got_buf;
    sink.got = 0u;
    CHECK(wpuctl_exec_stream_sink(&client, WL_COMP_ID, 4096u, 4096u,
                                  wctl_mem_src, in, &result, sink_collect,
                                  &sink, &got) == WCTL_OK);
    CHECK(result == ref_n && got == ref_n && sink.got == ref_n &&
          memcmp(got_buf, ref_comp, ref_n) == 0);

    setup(1);
    CHECK(wpuctl_load(&client, wl_dec, wl_dec_n) == WCTL_OK);
    wctl_wr32(in, ref_n);
    memcpy(in + 4u, ref_comp, ref_n);
    sink.buf = got_buf;
    sink.cap = (uint16_t)sizeof got_buf;
    sink.got = 0u;
    CHECK(wpuctl_exec_stream_sink(&client, WL_DEC_ID, (uint32_t)(4u + ref_n),
                                  4092u, wctl_mem_src, in, &result,
                                  sink_collect, &sink, &got) == WCTL_OK);
    CHECK(result == 4092u && got == 4092u && sink.got == 4092u &&
          memcmp(got_buf, ref, 4092u) == 0);

    /* 4. actual > max_out is rejected and the device stays healthy */
    setup(1);
    CHECK(wpuctl_load(&client, wl_comp, wl_comp_n) == WCTL_OK);
    wctl_wr32(in, 1008u);
    CHECK(wpuctl_exec_stream_sink(&client, WL_COMP_ID, 1012u, 100u,
                                  wctl_mem_src, in, &result, sink_collect,
                                  &sink, &got) == WCTL_E_REJECTED);
    CHECK(wpuctl_ping(&client) == WCTL_OK);
}

static void scenario_stream_exec(void)
{
    static uint8_t in[WCTL_EXEC_STREAM_MAX];
    static const uint16_t sizes[2] = {512u, 1024u};
    uint8_t out[4];
    uint16_t got = 0u;
    uint32_t result = 0u;
    size_t s;

    setup(1);
    CHECK(wpuctl_load(&client, wl_adler, wl_adler_n) == WCTL_OK);

    /* staged inputs (length-prefixed adler32 module, mem_ceiling 2048) */
    for (s = 0u; s < 2u; s++) {
        uint16_t total = sizes[s];
        uint16_t payload = (uint16_t)(total - 4u);
        uint16_t i;

        wctl_wr32(in, payload);
        for (i = 0u; i < payload; i++)
            in[4u + i] = (uint8_t)(i * 13u + 1u);
        result = 0u;
        CHECK(wpuctl_exec_stream(&client, WL_ADLER_ID, in, total, 0u, &result,
                                 out, &got) == WCTL_OK);
        CHECK(got == 0u && result == wl_ref_adler32(in + 4, payload));
    }

    /* 4 KiB staged input over a 4096-ceiling length-aware module */
    {
        uint32_t expect = 0u;
        uint16_t i;

        setup(1);
        CHECK(wpuctl_load(&client, mod_lsum, len_lsum) == WCTL_OK);
        for (i = 0u; i < WCTL_EXEC_STREAM_MAX; i++)
            in[i] = (uint8_t)(i * 11u + 7u);
        for (i = 0u; i < WCTL_EXEC_STREAM_MAX; i++)
            expect += in[i];
        CHECK(wpuctl_exec_stream(&client, WL_LSUM_ID, in,
                                 WCTL_EXEC_STREAM_MAX, 0u, &result, out,
                                 &got) == WCTL_OK);
        CHECK(result == expect);
    }

    /* 248/249 boundary: single-frame vs EXEC_BEGIN/CHUNK/END */
    setup(1);
    CHECK(wpuctl_load(&client, wl_adler, wl_adler_n) == WCTL_OK);
    {
        uint16_t payload = 244u; /* total 248 */
        uint16_t i;

        wctl_wr32(in, payload);
        for (i = 0u; i < payload; i++)
            in[4u + i] = (uint8_t)(i * 5u + 3u);
        CHECK(wpuctl_exec_stream(&client, WL_ADLER_ID, in, 248u, 0u, &result,
                                 out, &got) == WCTL_OK);
        CHECK(result == wl_ref_adler32(in + 4, payload));

        payload = 245u; /* total 249 -> staged */
        wctl_wr32(in, payload);
        for (i = 0u; i < payload; i++)
            in[4u + i] = (uint8_t)(i * 5u + 3u);
        CHECK(wpuctl_exec_stream(&client, WL_ADLER_ID, in, 249u, 0u, &result,
                                 out, &got) == WCTL_OK);
        CHECK(result == wl_ref_adler32(in + 4, payload));
    }

    /* >4096 is rejected client-side before any wire traffic */
    CHECK(wpuctl_exec_stream(&client, WL_ADLER_ID, in,
                             WCTL_EXEC_STREAM_MAX + 1u, 0u, &result, out,
                             &got) == WCTL_E_BADARG);
    /* the device stays healthy after the rejected stream */
    CHECK(wpuctl_ping(&client) == WCTL_OK);
}

int main(int argc, char **argv)
{
    const char *wldir = argc > 1 ? argv[1] : "build/workloads";
    const char *dump = getenv("WPUCTL_DUMP_BUILTIN_DIR");
    if (dump) {
        static uint8_t img[WCTL_BUILTIN_SUM_LEN];
        uint16_t len = 0u;
        char path[512];
        if (wpuctl_builtin_build("sum", img, (uint16_t)sizeof img, &len, NULL) == 0) {
            snprintf(path, sizeof path, "%s/sum.wpu", dump);
            if (write_file(path, img, len) != 0)
                return 1;
        }
        if (wpuctl_builtin_build("xor", img, (uint16_t)sizeof img, &len, NULL) == 0) {
            snprintf(path, sizeof path, "%s/xor.wpu", dump);
            if (write_file(path, img, len) != 0)
                return 1;
        }
    }
    check_constants();
    check_helpers();
    build_modules();
    wl_load_images(wldir);
    scenario_happy();
    scenario_list();
    scenario_multi_modules();
    scenario_stream_exec();
    scenario_stream_out();
    scenario_var_out();
    scenario_builtin();
    scenario_bench_xor();
    scenario_file_module();
    scenario_rejections();
    scenario_missing_slot();
    scenario_workloads();
    scenario_trace();
    printf("test_wpuctl_loopback: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
