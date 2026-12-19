/* test_wpu.c — deterministic host tests for the WPU core.
 *
 * Sections: CRC, board descriptors (+ validation mutants), ring boundaries
 * and wrap, protocol basics, malformed-frame recovery, pump budgeting, and
 * a seeded corruption fuzz that must always resync.  No randomness beyond
 * the fixed LCG seed; the same run (and the same pass count) happens on
 * every host.
 */
#include <stdio.h>
#include <string.h>

#include "wpu_bsp.h"

static int g_checks;
static int g_fails;

#define CHECK(cond, what)                                                    \
    do {                                                                     \
        g_checks++;                                                          \
        if (!(cond)) {                                                       \
            g_fails++;                                                       \
            printf("FAIL: %s (line %d)\n", (what), __LINE__);                \
        }                                                                    \
    } while (0)

/* --- helpers ------------------------------------------------------------ */

static uint16_t mk_frame(uint8_t *buf, uint8_t type, uint8_t seq,
                         uint8_t status, const uint8_t *payload, uint16_t len)
{
    uint16_t total;

    buf[WPU_OFF_MAGIC0] = WPU_MAGIC0;
    buf[WPU_OFF_MAGIC1] = WPU_MAGIC1;
    buf[WPU_OFF_VERSION] = WPU_ABI_WIRE_VERSION;
    buf[WPU_OFF_TYPE] = type;
    buf[WPU_OFF_SEQ] = seq;
    buf[WPU_OFF_STATUS] = status;
    wpu_wr16(&buf[WPU_OFF_LEN], len);
    if (len != 0u && payload != NULL)
        memcpy(&buf[WPU_HDR_LEN], payload, len);
    wpu_wr16(&buf[WPU_HDR_LEN + len], wpu_crc16(buf, (size_t)WPU_HDR_LEN + len));
    total = (uint16_t)(WPU_HDR_LEN + len + WPU_CRC_LEN);
    return total;
}

static void feed(wpu_proto_t *p, wpu_ring_t *tx, const uint8_t *b, uint16_t n)
{
    uint16_t i;

    for (i = 0; i < n; i++)
        wpu_proto_feed(p, b[i], tx);
}

typedef struct {
    uint8_t type;
    uint8_t seq;
    uint8_t status;
    uint16_t len;
    uint8_t payload[WPU_PAYLOAD_MAX];
    int crc_ok;
} rsp_t;

/* Pop one response frame from the ring.  1 = got a frame, 0 = empty. */
static int take_rsp(wpu_ring_t *tx, rsp_t *r)
{
    uint8_t hdr[WPU_HDR_LEN];
    uint8_t crcb[WPU_CRC_LEN];
    uint8_t tmp[WPU_FRAME_MAX];

    if (wpu_ring_read(tx, hdr, WPU_HDR_LEN) != WPU_HDR_LEN)
        return 0;
    r->type = hdr[WPU_OFF_TYPE];
    r->seq = hdr[WPU_OFF_SEQ];
    r->status = hdr[WPU_OFF_STATUS];
    r->len = wpu_rd16(&hdr[WPU_OFF_LEN]);
    if (r->len > WPU_PAYLOAD_MAX) {
        r->crc_ok = 0;
        return -1;
    }
    if (wpu_ring_read(tx, r->payload, r->len) != r->len)
        return -1;
    if (wpu_ring_read(tx, crcb, WPU_CRC_LEN) != WPU_CRC_LEN)
        return -1;
    memcpy(tmp, hdr, WPU_HDR_LEN);
    memcpy(tmp + WPU_HDR_LEN, r->payload, r->len);
    r->crc_ok = wpu_rd16(crcb) == wpu_crc16(tmp, (size_t)WPU_HDR_LEN + r->len);
    return 1;
}

static int expect_empty(wpu_ring_t *tx)
{
    return wpu_ring_count(tx) == 0u;
}

/* --- sections ----------------------------------------------------------- */

static void test_crc(void)
{
    static const uint8_t check9[9] = {'1', '2', '3', '4', '5', '6', '7', '8', '9'};

    CHECK(wpu_crc16(check9, 9u) == 0x29B1u, "CRC-16/CCITT-FALSE check value");
    CHECK(wpu_crc16(check9, 0u) == 0xFFFFu, "CRC of the empty message is init");
    CHECK(wpu_crc16(NULL, 0u) == 0xFFFFu, "CRC tolerates a zero-length NULL");
    CHECK(wpu_crc16_update(wpu_crc16_update(0xFFFFu, check9, 4u), check9 + 4u, 5u)
              == 0x29B1u,
          "incremental CRC equals the one-shot value");
}

static void test_boards(void)
{
    const wpu_board_t *a = wpu_board_a2pico2();
    const wpu_board_t *c = wpu_board_cogs();
    const wpu_board_t *o = wpu_board_cogs_open();
    wpu_board_t m;
    wpu_pinmap_t pm;
    char err[64];
    uint8_t pl[WPU_CAPS_PAYLOAD_LEN];
    uint8_t flags = 0u;
    unsigned i;

    CHECK(a->board_id == WPU_BOARD_A2PICO2, "A2Pico2 board id");
    CHECK(a->slot == WPU_SLOT_A2PICO2, "A2Pico2 slot 5");
    CHECK((a->caps & WPU_CAP_SMARTPORT) != 0u, "A2Pico2 is a SmartPort card");
    CHECK((a->caps & WPU_CAP_UF2_RECOVERY) != 0u, "A2Pico2 has UF2 recovery");
    CHECK((a->recovery & WPU_REC_UF2) != 0u &&
              (a->recovery & WPU_REC_BOOTSEL) != 0u,
          "A2Pico2 recovery is UF2 + BOOTSEL");
    CHECK(a->coGS_guard == 0u, "A2Pico2 is not CoGS-guarded");
    CHECK(a->pins != NULL &&
              (a->pins->flags & WPU_PINMAP_FLAG_UNPROBED) != 0u,
          "A2Pico2 pin map starts unprobed");
    CHECK(wpu_board_validate(a, err, sizeof err) == 0, "A2Pico2 validates");

    CHECK(c->board_id == WPU_BOARD_COGS_CARRIER, "CoGS board id");
    CHECK(c->slot == WPU_SLOT_COGS, "CoGS slot 6");
    CHECK(c->coGS_guard == 1u, "CoGS is guarded");
    CHECK((c->recovery & WPU_REC_OWNER_ONLY) != 0u, "CoGS recovery is owner-only");
    CHECK((c->caps & WPU_CAP_OWNER_GATED_RESET) != 0u,
          "CoGS reset is owner-gated");
    CHECK((c->caps & WPU_CAP_SMARTPORT) == 0u, "CoGS is not claimed as SmartPort");
    CHECK(wpu_board_validate(c, err, sizeof err) == 0, "CoGS validates");

    /* A2-1900: clean-slate open CoGS target (placeholder pin map). */
    CHECK(o->board_id == WPU_BOARD_COGS_OPEN, "cogs-open board id");
    CHECK(o->slot == WPU_SLOT_COGS, "cogs-open slot 6");
    CHECK(o->coGS_guard == 1u, "cogs-open keeps the resident-firmware guard");
    CHECK((o->recovery & WPU_REC_OWNER_ONLY) != 0u,
          "cogs-open recovery is owner-only");
    CHECK((o->caps & WPU_CAP_OWNER_GATED_RESET) != 0u,
          "cogs-open reset is owner-gated");
    CHECK(o->pins != NULL &&
              (o->pins->flags & WPU_PINMAP_FLAG_UNPROBED) != 0u &&
              (o->pins->flags & WPU_PINMAP_FLAG_CONTINUITY_VERIFIED) == 0u,
          "cogs-open pin map is an unverified placeholder");
    CHECK(wpu_board_validate(o, err, sizeof err) == 0, "cogs-open validates");

    CHECK(wpu_board_find(WPU_BOARD_A2PICO2) == a, "find A2Pico2");
    CHECK(wpu_board_find(WPU_BOARD_COGS_CARRIER) == c, "find CoGS");
    CHECK(wpu_board_find(WPU_BOARD_COGS_OPEN) == o, "find cogs-open");
    CHECK(wpu_board_find(0xFFFFu) == NULL, "find unknown is NULL");
    CHECK(strcmp(wpu_board_name(WPU_BOARD_COGS_CARRIER), c->name) == 0,
          "board name");
    CHECK(strcmp(wpu_board_name(0xFFFFu), "unknown") == 0,
          "unknown board name");

    /* Validation mutants: every one must be rejected with a message. */
    err[0] = '\0';
    m = *a;
    m.slot = 0u;
    CHECK(wpu_board_validate(&m, err, sizeof err) == -1 && err[0] != '\0',
          "slot 0 rejected");
    m = *a;
    m.slot = 8u;
    CHECK(wpu_board_validate(&m, NULL, 0u) == -1, "slot 8 rejected");
    m = *a;
    m.max_frame = (uint16_t)(WPU_FRAME_MAX + 1u);
    CHECK(wpu_board_validate(&m, err, sizeof err) == -1, "max_frame too big");
    m = *a;
    m.tx_ring = 100u;
    CHECK(wpu_board_validate(&m, err, sizeof err) == -1, "non-pow2 tx ring");
    m = *a;
    m.tx_ring = 64u;
    CHECK(wpu_board_validate(&m, err, sizeof err) == -1,
          "tx ring below max_frame");
    m = *a;
    m.caps &= ~WPU_CAP_CAPS;
    CHECK(wpu_board_validate(&m, err, sizeof err) == -1, "caps without CAPS");
    m = *a;
    m.recovery = 0u;
    CHECK(wpu_board_validate(&m, err, sizeof err) == -1, "recovery without path");
    m = *a;
    m.name = NULL;
    CHECK(wpu_board_validate(&m, err, sizeof err) == -1, "NULL name");
    m = *a;
    m.pins = NULL;
    CHECK(wpu_board_validate(&m, err, sizeof err) == -1, "NULL pin map");
    m = *c;
    m.recovery = WPU_REC_UF2 | WPU_REC_BOOTSEL;
    CHECK(wpu_board_validate(&m, err, sizeof err) == -1,
          "CoGS guard without OWNER_ONLY");
    m = *c;
    m.caps &= ~WPU_CAP_OWNER_GATED_RESET;
    CHECK(wpu_board_validate(&m, err, sizeof err) == -1,
          "CoGS guard without owner-gated reset");

    memset(&pm, 0, sizeof pm);
    for (i = 0; i < WPU_SIG_COUNT; i++)
        pm.gpio[i] = (uint8_t)(i + 2u);
    pm.flags = WPU_PINMAP_FLAG_CONTINUITY_VERIFIED;
    m = *a;
    m.pins = &pm;
    CHECK(wpu_board_validate(&m, err, sizeof err) == 0, "probed map validates");

    /* A2-1900: clearing UNPROBED without the continuity record is not a
     * probed map; and a placeholder may never claim continuity. */
    pm.flags = 0u;
    CHECK(wpu_board_validate(&m, err, sizeof err) == -1,
          "probed map without continuity record");
    pm.flags = WPU_PINMAP_FLAG_UNPROBED | WPU_PINMAP_FLAG_CONTINUITY_VERIFIED;
    CHECK(wpu_board_validate(&m, err, sizeof err) == -1,
          "unprobed map claiming continuity");
    pm.flags = WPU_PINMAP_FLAG_CONTINUITY_VERIFIED;

    /* CAPS reports PINMAP_PROBED only for a continuity-verified map. */
    flags = 0u;
    CHECK(wpu_caps_encode(&m, pl, &flags) == WPU_CAPS_PAYLOAD_LEN &&
              (flags & WPU_CAPS_FLAG_PINMAP_PROBED) != 0u,
          "probed map reports PINMAP_PROBED");
    flags = 0u;
    CHECK(wpu_caps_encode(o, pl, &flags) == WPU_CAPS_PAYLOAD_LEN &&
              (flags & WPU_CAPS_FLAG_PINMAP_PROBED) == 0u,
          "placeholder map does not report PINMAP_PROBED");

    pm.gpio[3] = pm.gpio[2];
    CHECK(wpu_board_validate(&m, err, sizeof err) == -1, "duplicate gpio");
    pm.gpio[3] = 5u;
    pm.gpio[10] = WPU_GPIO_MAX;
    CHECK(wpu_board_validate(&m, err, sizeof err) == -1, "gpio out of range");

    /* CAPS payload layout is wire-pinned. */
    flags = 0xFFu;
    CHECK(wpu_caps_encode(a, pl, &flags) == WPU_CAPS_PAYLOAD_LEN, "caps len");
    CHECK(wpu_rd16(&pl[WPU_CAPS_OFF_BOARD_ID]) == WPU_BOARD_A2PICO2, "caps id");
    CHECK(wpu_rd16(&pl[WPU_CAPS_OFF_ABI]) == WPU_ABI_VERSION, "caps abi");
    CHECK(wpu_rd32(&pl[WPU_CAPS_OFF_CAPS]) == a->caps, "caps bits");
    CHECK(wpu_rd16(&pl[WPU_CAPS_OFF_MAX_FRAME]) == a->max_frame, "caps max_frame");
    CHECK(wpu_rd16(&pl[WPU_CAPS_OFF_TX_RING]) == a->tx_ring, "caps tx ring");
    CHECK(wpu_rd16(&pl[WPU_CAPS_OFF_RX_RING]) == a->rx_ring, "caps rx ring");
    CHECK(pl[WPU_CAPS_OFF_SLOT] == WPU_SLOT_A2PICO2, "caps slot");
    CHECK(pl[WPU_CAPS_OFF_FLAGS] == WPU_CAPS_FLAG_REVERSIBLE_BOOT,
          "unprobed A2Pico2 is reversible, not probed, not owner-gated");
    CHECK(wpu_rd32(&pl[WPU_CAPS_OFF_CLOCK_KHZ]) == a->clock_khz, "caps clock");
    CHECK(wpu_caps_encode(c, pl, &flags) == WPU_CAPS_PAYLOAD_LEN, "CoGS caps len");
    CHECK((flags & WPU_CAPS_FLAG_OWNER_GATED) != 0u, "CoGS owner-gated flag");
    CHECK(wpu_caps_encode(NULL, pl, &flags) == 0u, "caps NULL board");
}

static void test_ring(void)
{
    uint8_t st[64];
    uint8_t src[96];
    uint8_t out[96];
    wpu_ring_t r;
    unsigned i;

    for (i = 0; i < sizeof src; i++)
        src[i] = (uint8_t)(i ^ 0x5Au);

    CHECK(wpu_ring_init(&r, st, 64u) == 0, "ring init 64");
    CHECK(wpu_ring_init(&r, st, 60u) == -1, "ring rejects non-pow2");
    CHECK(wpu_ring_init(&r, st, 32u) == -1, "ring rejects below minimum");
    CHECK(wpu_ring_init(&r, NULL, 64u) == -1, "ring rejects NULL storage");
    CHECK(wpu_ring_init(NULL, st, 64u) == -1, "ring rejects NULL ring");
    CHECK(wpu_ring_init(&r, st, 64u) == 0, "ring re-init");
    CHECK(wpu_ring_capacity(&r) == 64u, "ring capacity");

    CHECK(wpu_ring_count(&r) == 0u && wpu_ring_space(&r) == 64u, "empty");
    CHECK(wpu_ring_read(&r, out, 1u) == 0u, "read from empty");
    CHECK(wpu_ring_write(&r, src, 0u) == 0u, "zero-length write");

    /* Wrap-around: leave an 8-byte queued prefix behind the tail. */
    CHECK(wpu_ring_write(&r, src, 40u) == 40u, "write 40");
    CHECK(wpu_ring_read(&r, out, 32u) == 32u, "read 32");
    CHECK(memcmp(out, src, 32u) == 0, "order before wrap");
    CHECK(wpu_ring_write(&r, src + 40u, 56u) == 56u, "write across the wrap");
    CHECK(wpu_ring_count(&r) == 64u && wpu_ring_space(&r) == 0u, "full");
    CHECK(wpu_ring_write(&r, src, 1u) == 0u, "write to full is refused");
    CHECK(wpu_ring_read(&r, out, 64u) == 64u, "read across the wrap");
    CHECK(memcmp(out, src + 32u, 64u) == 0, "order across the wrap");
    CHECK(wpu_ring_count(&r) == 0u, "drained");

    /* Partial write/read boundaries. */
    CHECK(wpu_ring_write(&r, src, 10u) == 10u, "write 10");
    CHECK(wpu_ring_write(&r, src, 96u) == 54u, "partial write returns space");
    CHECK(wpu_ring_count(&r) == 64u, "partial write filled the ring");
    CHECK(wpu_ring_read(&r, out, 96u) == 64u, "partial read returns count");
    CHECK(wpu_ring_count(&r) == 0u, "empty again");

    wpu_ring_reset(&r);
    CHECK(wpu_ring_count(&r) == 0u && wpu_ring_capacity(&r) == 64u,
          "reset keeps capacity");
    CHECK(wpu_ring_write(&r, src, 8u) == 8u &&
              wpu_ring_read(&r, out, 8u) == 8u && memcmp(out, src, 8u) == 0,
          "usable after reset");
}

static void test_proto_basic(void)
{
    const wpu_board_t *a = wpu_board_a2pico2();
    uint8_t txbuf[1024];
    wpu_ring_t tx;
    wpu_proto_t p;
    rsp_t r;
    uint8_t fr[WPU_FRAME_MAX];
    uint8_t payload[WPU_PAYLOAD_MAX];
    uint16_t n;
    unsigned i;

    CHECK(wpu_ring_init(&tx, txbuf, sizeof txbuf) == 0, "tx ring");
    wpu_proto_init(&p, a);

    /* PING -> PONG */
    n = mk_frame(fr, WPU_T_PING, 7u, 0u, NULL, 0u);
    feed(&p, &tx, fr, n);
    CHECK(take_rsp(&tx, &r) == 1, "PING answered");
    CHECK(r.type == WPU_T_PONG && r.seq == 7u && r.status == WPU_ST_OK &&
              r.len == 0u && r.crc_ok,
          "PONG shape");
    CHECK(p.frames_ok == 1u && p.frames_bad == 0u && p.last_status == WPU_ST_OK,
          "PING counters");

    /* CAPS -> CAPS response with the wire-pinned payload */
    n = mk_frame(fr, WPU_T_CAPS, 8u, 0u, NULL, 0u);
    feed(&p, &tx, fr, n);
    CHECK(take_rsp(&tx, &r) == 1, "CAPS answered");
    CHECK(r.type == WPU_T_CAPS_RSP && r.seq == 8u && r.len == WPU_CAPS_PAYLOAD_LEN,
          "CAPS response shape");
    CHECK(wpu_rd16(&r.payload[WPU_CAPS_OFF_BOARD_ID]) == WPU_BOARD_A2PICO2,
          "CAPS wire board id");
    CHECK(wpu_rd16(&r.payload[WPU_CAPS_OFF_ABI]) == WPU_ABI_VERSION,
          "CAPS wire abi");
    CHECK(wpu_rd32(&r.payload[WPU_CAPS_OFF_CAPS]) == a->caps, "CAPS wire caps");
    CHECK(wpu_rd16(&r.payload[WPU_CAPS_OFF_MAX_FRAME]) == a->max_frame,
          "CAPS wire max_frame");
    CHECK(r.payload[WPU_CAPS_OFF_SLOT] == a->slot, "CAPS wire slot");
    CHECK((r.payload[WPU_CAPS_OFF_FLAGS] & WPU_CAPS_FLAG_REVERSIBLE_BOOT) != 0u,
          "CAPS wire reversible flag");
    CHECK(wpu_rd32(&r.payload[WPU_CAPS_OFF_CLOCK_KHZ]) == a->clock_khz,
          "CAPS wire clock");

    /* ECHO at the length boundaries */
    for (i = 0; i < sizeof payload; i++)
        payload[i] = (uint8_t)(i * 3u + 1u);
    {
        static const uint16_t lens[] = {0u, 1u, 255u, 256u};
        unsigned k;

        for (k = 0; k < sizeof lens / sizeof lens[0]; k++) {
            n = mk_frame(fr, WPU_T_ECHO, (uint8_t)(0x30u + k), 0u, payload,
                         lens[k]);
            feed(&p, &tx, fr, n);
            CHECK(take_rsp(&tx, &r) == 1, "ECHO answered");
            CHECK(r.type == WPU_T_ECHO_RSP && r.len == lens[k] &&
                      r.crc_ok &&
                      memcmp(r.payload, payload, lens[k]) == 0,
                  "ECHO payload preserved");
        }
    }

    /* RESET -> ACK + soft reset, then the parser keeps working */
    n = mk_frame(fr, WPU_T_RESET, 9u, 0u, NULL, 0u);
    feed(&p, &tx, fr, n);
    CHECK(take_rsp(&tx, &r) == 1, "RESET answered");
    CHECK(r.type == WPU_T_ACK && r.seq == 9u && r.status == WPU_ST_RESET,
          "ACK shape");
    CHECK(p.frames_ok == 0u && p.frames_bad == 0u && p.tx_dropped == 0u &&
              p.garbage_bytes == 0u && p.state == WPU_PS_HDR,
          "RESET cleared the counters and parser");
    n = mk_frame(fr, WPU_T_PING, 1u, 0u, NULL, 0u);
    feed(&p, &tx, fr, n);
    CHECK(take_rsp(&tx, &r) == 1 && r.type == WPU_T_PONG, "PING after RESET");
    CHECK(expect_empty(&tx), "no residue after basics");
}

static void test_proto_malformed(void)
{
    const wpu_board_t *a = wpu_board_a2pico2();
    uint8_t txbuf[1024];
    wpu_ring_t tx;
    wpu_proto_t p;
    rsp_t r;
    uint8_t fr[WPU_FRAME_MAX];
    uint8_t pl[4] = {1u, 2u, 3u, 4u};
    uint16_t n;

    CHECK(wpu_ring_init(&tx, txbuf, sizeof txbuf) == 0, "malformed tx ring");

    /* Leading garbage is rescanned, not answered. */
    wpu_proto_init(&p, a);
    {
        static const uint8_t junk[] = {'h', 'e', 'l', 'l', 'o'};

        feed(&p, &tx, junk, sizeof junk);
        CHECK(p.garbage_bytes == 5u, "garbage counted");
        CHECK(expect_empty(&tx), "garbage is not answered");
    }
    /* A broken W/? pair is consumed as garbage, not as a frame. */
    {
        static const uint8_t near_magic[] = {'W', 'x', 'W', 'y'};

        feed(&p, &tx, near_magic, sizeof near_magic);
        CHECK(p.garbage_bytes == 7u, "near-magic garbage counted");
    }
    n = mk_frame(fr, WPU_T_PING, 1u, 0u, NULL, 0u);
    feed(&p, &tx, fr, n);
    CHECK(take_rsp(&tx, &r) == 1 && r.type == WPU_T_PONG,
          "PONG after garbage");

    /* Bad version */
    wpu_proto_init(&p, a);
    n = mk_frame(fr, WPU_T_PING, 2u, 0u, NULL, 0u);
    fr[WPU_OFF_VERSION] = 0x7Fu;
    feed(&p, &tx, fr, n);
    CHECK(take_rsp(&tx, &r) == 1 && r.type == WPU_T_FAULT &&
              r.status == WPU_ST_BAD_VERSION && r.seq == 2u,
          "bad version fault");
    n = mk_frame(fr, WPU_T_PING, 3u, 0u, NULL, 0u);
    feed(&p, &tx, fr, n);
    CHECK(take_rsp(&tx, &r) == 1 && r.type == WPU_T_PONG,
          "PONG after bad version");

    /* Bad CRC (flip one CRC byte) */
    wpu_proto_init(&p, a);
    n = mk_frame(fr, WPU_T_ECHO, 4u, 0u, pl, sizeof pl);
    fr[n - 1u] ^= 0x5Au;
    feed(&p, &tx, fr, n);
    CHECK(take_rsp(&tx, &r) == 1 && r.type == WPU_T_FAULT &&
              r.status == WPU_ST_BAD_CRC && p.frames_bad == 1u,
          "bad CRC fault");
    CHECK(expect_empty(&tx), "fault frame was the only response");

    /* Unknown type and a response-typed request are both rejected */
    wpu_proto_init(&p, a);
    n = mk_frame(fr, 0x09u, 5u, 0u, NULL, 0u);
    feed(&p, &tx, fr, n);
    CHECK(take_rsp(&tx, &r) == 1 && r.status == WPU_ST_BAD_TYPE,
          "unknown type fault");
    n = mk_frame(fr, WPU_T_PONG, 6u, 0u, NULL, 0u);
    feed(&p, &tx, fr, n);
    CHECK(take_rsp(&tx, &r) == 1 && r.status == WPU_ST_BAD_TYPE,
          "response-typed request fault");

    /* Truncated frame stalls, then completes */
    wpu_proto_init(&p, a);
    n = mk_frame(fr, WPU_T_ECHO, 7u, 0u, pl, sizeof pl);
    feed(&p, &tx, fr, (uint16_t)(n - 1u));
    CHECK(expect_empty(&tx), "truncated frame is not answered");
    wpu_proto_feed(&p, fr[n - 1u], &tx);
    CHECK(take_rsp(&tx, &r) == 1 && r.type == WPU_T_ECHO_RSP,
          "frame completes after the last byte");

    /* Oversized length is rejected at the header, not by consuming bytes */
    wpu_proto_init(&p, a);
    fr[WPU_OFF_MAGIC0] = WPU_MAGIC0;
    fr[WPU_OFF_MAGIC1] = WPU_MAGIC1;
    fr[WPU_OFF_VERSION] = WPU_ABI_WIRE_VERSION;
    fr[WPU_OFF_TYPE] = WPU_T_ECHO;
    fr[WPU_OFF_SEQ] = 10u;
    fr[WPU_OFF_STATUS] = 0u;
    wpu_wr16(&fr[WPU_OFF_LEN], (uint16_t)(WPU_PAYLOAD_MAX + 44u));
    wpu_wr16(&fr[WPU_HDR_LEN], wpu_crc16(fr, WPU_HDR_LEN));
    feed(&p, &tx, fr, (uint16_t)(WPU_HDR_LEN + WPU_CRC_LEN));
    CHECK(take_rsp(&tx, &r) == 1 && r.type == WPU_T_FAULT &&
              r.status == WPU_ST_BAD_LEN && r.seq == 10u,
          "oversized length fault at the header");
    CHECK(p.state == WPU_PS_HDR, "parser resynced after the oversized length");

    /* Back-to-back frames in one buffer */
    wpu_proto_init(&p, a);
    {
        uint16_t a1 = mk_frame(fr, WPU_T_PING, 0x11u, 0u, NULL, 0u);
        uint8_t fr2[WPU_FRAME_MAX];
        uint16_t a2 = mk_frame(fr2, WPU_T_PING, 0x12u, 0u, NULL, 0u);

        feed(&p, &tx, fr, a1);
        feed(&p, &tx, fr2, a2);
        CHECK(take_rsp(&tx, &r) == 1 && r.seq == 0x11u, "first of back-to-back");
        CHECK(take_rsp(&tx, &r) == 1 && r.seq == 0x12u, "second of back-to-back");
    }
    CHECK(expect_empty(&tx), "no residue after malformed section");
}

static void test_proto_overflow(void)
{
    const wpu_board_t *a = wpu_board_a2pico2();
    uint8_t txbuf[64];
    wpu_ring_t tx;
    wpu_proto_t p;
    rsp_t r;
    uint8_t fr[WPU_FRAME_MAX];
    uint8_t payload[100];
    uint16_t n;
    unsigned i;

    for (i = 0; i < sizeof payload; i++)
        payload[i] = (uint8_t)i;

    CHECK(wpu_ring_init(&tx, txbuf, sizeof txbuf) == 0, "small tx ring");
    wpu_proto_init(&p, a);

    /* A response that cannot fit is dropped whole: no partial frame. */
    n = mk_frame(fr, WPU_T_ECHO, 21u, 0u, payload, sizeof payload);
    feed(&p, &tx, fr, n);
    CHECK(expect_empty(&tx), "dropped response leaves no partial frame");
    CHECK(p.tx_dropped == 1u && p.last_status == WPU_ST_TX_DROP,
          "drop is counted");
    CHECK(p.frames_ok == 1u, "dropped frame was still parsed");

    /* Overflow recovery: the next small frame is answered normally. */
    n = mk_frame(fr, WPU_T_PING, 22u, 0u, NULL, 0u);
    feed(&p, &tx, fr, n);
    CHECK(take_rsp(&tx, &r) == 1 && r.type == WPU_T_PONG && r.seq == 22u &&
              r.crc_ok,
          "PONG after a dropped response");
    CHECK(p.tx_dropped == 1u, "drop count did not double");
    CHECK(expect_empty(&tx), "no residue after overflow section");
}

static void test_pump(void)
{
    const wpu_board_t *a = wpu_board_a2pico2();
    uint8_t txbuf[1024];
    uint8_t rxbuf[256];
    wpu_ring_t tx;
    wpu_ring_t rx;
    wpu_proto_t p;
    rsp_t r;
    uint8_t fr[WPU_FRAME_MAX];
    uint16_t n;

    CHECK(wpu_ring_init(&tx, txbuf, sizeof txbuf) == 0, "pump tx ring");
    CHECK(wpu_ring_init(&rx, rxbuf, sizeof rxbuf) == 0, "pump rx ring");
    wpu_proto_init(&p, a);

    n = mk_frame(fr, WPU_T_PING, 0x40u, 0u, NULL, 0u);
    CHECK(wpu_ring_write(&rx, fr, n) == n, "pump queued a frame");
    CHECK(wpu_proto_pump(&p, &rx, &tx, 0u) == 0u, "zero budget consumes none");
    CHECK(wpu_proto_pump(&p, &rx, &tx, 3u) == 3u, "budget is honored");
    CHECK(expect_empty(&tx), "no response before the frame ends");
    CHECK(wpu_proto_pump(&p, &rx, &tx, 64u) == (uint16_t)(n - 3u),
          "pump drains the rest");
    CHECK(take_rsp(&tx, &r) == 1 && r.type == WPU_T_PONG && r.seq == 0x40u,
          "pumped frame answered");
    CHECK(wpu_proto_pump(&p, &rx, &tx, 8u) == 0u, "empty rx consumes none");
}

static uint32_t g_lcg = 0xA2E8u;

static uint32_t lcg_next(void)
{
    g_lcg = g_lcg * 1664525u + 1013904223u;
    return g_lcg;
}

static void test_fuzz(void)
{
    const wpu_board_t *a = wpu_board_a2pico2();
    uint8_t txbuf[1024];
    wpu_ring_t tx;
    wpu_proto_t p;
    rsp_t r;
    unsigned iter;

    CHECK(wpu_ring_init(&tx, txbuf, sizeof txbuf) == 0, "fuzz tx ring");
    wpu_proto_init(&p, a);

    for (iter = 0; iter < 2000u; iter++) {
        uint8_t fr[WPU_FRAME_MAX];
        uint8_t payload[WPU_PAYLOAD_MAX];
        uint8_t types[4] = {WPU_T_PING, WPU_T_CAPS, WPU_T_ECHO, WPU_T_RESET};
        uint8_t type = types[lcg_next() & 3u];
        uint16_t len = (uint16_t)(lcg_next() % (WPU_PAYLOAD_MAX + 1u));
        uint16_t i, n;
        unsigned corrupt, k;
        int found = 0;

        for (i = 0; i < len; i++)
            payload[i] = (uint8_t)(lcg_next() & 0xFFu);
        n = mk_frame(fr, type, (uint8_t)(lcg_next() & 0xFFu), 0u, payload, len);

        corrupt = (unsigned)(lcg_next() % 5u);
        for (k = 0; k < corrupt; k++)
            fr[lcg_next() % n] = (uint8_t)(lcg_next() & 0xFFu);

        while (take_rsp(&tx, &r) != 0)
            ; /* drain whatever the previous iteration produced */

        feed(&p, &tx, fr, n);

        /* Zero padding completes any frame left pending by a corrupted
         * length field and forces a resync before the oracle frame. */
        {
            uint8_t zeros[280];
            memset(zeros, 0, sizeof zeros);
            feed(&p, &tx, zeros, sizeof zeros);
        }
        while (take_rsp(&tx, &r) != 0)
            ;

        n = mk_frame(fr, WPU_T_PING, 0x5Au, 0u, NULL, 0u);
        feed(&p, &tx, fr, n);
        while (take_rsp(&tx, &r) == 1) {
            if (r.type == WPU_T_PONG && r.seq == 0x5Au && r.crc_ok)
                found = 1;
        }
        CHECK(found, "fuzz: parser resyncs and answers the oracle PING");
    }
    CHECK(p.state == WPU_PS_HDR, "fuzz ends at a frame boundary");
}

int main(void)
{
    test_crc();
    test_boards();
    test_ring();
    test_proto_basic();
    test_proto_malformed();
    test_proto_overflow();
    test_pump();
    test_fuzz();

    printf("test_wpu: %d checks, %d failures\n", g_checks, g_fails);
    return g_fails == 0 ? 0 : 1;
}
