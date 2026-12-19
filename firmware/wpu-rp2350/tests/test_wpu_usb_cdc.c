/* test_wpu_usb_cdc.c — A2-1870 (GH16/#17) USB CDC framed transport tests.
 *
 * Drives the real `wpu_usb_cdc` adapter (arbitrary chunk sizes, ring
 * backpressure, partial frames) into a `wpu_rp2350_bridge` with the real
 * protocol state machine, and verifies an independent frame parser over the
 * drained byte stream: PING/CAPS/ECHO, module LOAD/EXEC/REPLACE/UNLOAD,
 * resync after garbage/bad CRC, RX overflow recovery, TX backpressure
 * without frame truncation, and a deterministic corruption fuzz.
 *
 * Deterministic; no dynamic allocation; host-only.
 */
#include "wpu_usb_cdc.h"
#include "wpu_rp2350_bridge.h"
#include "wpu_refmod.h"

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

static wpu_usb_cdc_t usb;
static wpu_bridge_t bridge;
static uint8_t arena[WPU_MEM_MAX];
static uint8_t img[WPU_REFMOD_MAX];

/* --- independent response parser --------------------------------------- */
#define MAX_FRAMES 128

typedef struct {
    uint8_t type, seq, status;
    uint16_t len;
    uint8_t payload[WPU_PAYLOAD_MAX];
} frame_t;

static uint8_t resp[16384];
static size_t respn;
static frame_t frames[MAX_FRAMES];
static int nframes;
static uint32_t crc_bad, parse_bad;

static uint16_t rd16(const uint8_t *p)
{
    return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void put16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
}

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
    p[2] = (uint8_t)((v >> 16) & 0xffu);
    p[3] = (uint8_t)((v >> 24) & 0xffu);
}

/* Parse every complete frame currently in `resp`. */
static void parse_resp(void)
{
    size_t off = 0u;

    while (off + WPU_HDR_LEN + WPU_CRC_LEN <= respn) {
        uint8_t type = resp[off + 3];
        uint16_t len = rd16(resp + off + 6);
        uint16_t total = (uint16_t)(WPU_HDR_LEN + len + WPU_CRC_LEN);

        if (resp[off] != WPU_MAGIC0 || resp[off + 1] != WPU_MAGIC1 ||
            resp[off + 2] != WPU_ABI_WIRE_VERSION ||
            len > WPU_PAYLOAD_MAX || off + total > respn) {
            parse_bad++;
            break;
        }
        if (wpu_crc16(resp + off, (size_t)WPU_HDR_LEN + len) !=
            rd16(resp + off + WPU_HDR_LEN + len)) {
            crc_bad++;
            break;
        }
        if (nframes < MAX_FRAMES) {
            frame_t *f = &frames[nframes++];

            f->type = type;
            f->seq = resp[off + 4];
            f->status = resp[off + 5];
            f->len = len;
            if (len != 0u)
                memcpy(f->payload, resp + off + WPU_HDR_LEN, len);
        }
        off += total;
    }
    if (off == 0u)
        return;
    memmove(resp, resp + off, respn - off);
    respn -= off;
}

static uint8_t pollbuf[256];

static void drain_all(uint16_t pollcap)
{
    for (;;) {
        uint16_t n = wpu_usb_cdc_poll(&usb, pollbuf, pollcap);

        if (n == 0u)
            break;
        if (respn + n > sizeof(resp)) {
            CHECK(0); /* response collector overflow */
            respn = 0;
            break;
        }
        memcpy(resp + respn, pollbuf, n);
        respn += n;
    }
    parse_resp();
}

/* Reset the response bookkeeping (between scenarios). */
static void reset_stream(void)
{
    drain_all(256u);
    respn = 0;
    nframes = 0;
    crc_bad = parse_bad = 0;
}

static uint16_t mk_frame(uint8_t *out, uint8_t type, uint8_t seq,
                         const uint8_t *pl, uint16_t len)
{
    out[0] = WPU_MAGIC0;
    out[1] = WPU_MAGIC1;
    out[2] = WPU_ABI_WIRE_VERSION;
    out[3] = type;
    out[4] = seq;
    out[5] = 0u;
    put16(out + 6, len);
    if (len != 0u)
        memcpy(out + WPU_HDR_LEN, pl, len);
    put16(out + WPU_HDR_LEN + len,
          wpu_crc16(out, (size_t)WPU_HDR_LEN + len));
    return (uint16_t)(WPU_HDR_LEN + len + WPU_CRC_LEN);
}

/* Feed `len` bytes in `chunk`-sized pieces, draining between pieces when the
 * RX ring pushes back. */
static void feed(const uint8_t *data, uint16_t len, uint16_t chunk)
{
    uint16_t off = 0u;

    while (off < len) {
        uint16_t left = (uint16_t)(len - off);
        uint16_t n = (left < chunk) ? left : chunk;
        uint16_t got = wpu_usb_cdc_rx(&usb, data + off, n);

        off = (uint16_t)(off + got);
        if (got < n)
            drain_all(256u);
    }
}

static void send_cmd(uint8_t type, uint8_t seq, const uint8_t *pl,
                     uint16_t len, uint16_t chunk)
{
    uint8_t f[WPU_FRAME_MAX];
    uint16_t n = mk_frame(f, type, seq, pl, len);

    feed(f, n, chunk);
}

static frame_t *find_rsp(uint8_t type, uint8_t seq)
{
    int i;

    for (i = 0; i < nframes; i++) {
        if (frames[i].type == type && (seq == 0u || frames[i].seq == seq))
            return &frames[i];
    }
    return NULL;
}

static void setup(void)
{
    CHECK(wpu_usb_cdc_init(&usb, wpu_board_a2pico2()) == 0);
    wpu_bridge_init(&bridge, arena, sizeof(arena), 0u);
    CHECK(wpu_bridge_attach(&bridge, wpu_usb_cdc_proto(&usb)) == 0);
    reset_stream();
}

/* --- scenarios ----------------------------------------------------------- */
static void scenario_legacy(uint8_t *seq)
{
    uint8_t echo_in[250];
    frame_t *r;
    uint16_t i;

    for (i = 0u; i < sizeof(echo_in); i++)
        echo_in[i] = (uint8_t)(i * 3u + 7u);

    send_cmd(WPU_T_PING, (*seq)++, NULL, 0u, 1u);
    drain_all(256u);
    r = find_rsp(WPU_T_PONG, (uint8_t)(*seq - 1u));
    CHECK(r != NULL && r->status == WPU_ST_OK && r->len == 0u);

    send_cmd(WPU_T_CAPS, (*seq)++, NULL, 0u, 3u);
    drain_all(256u);
    r = find_rsp(WPU_T_CAPS_RSP, (uint8_t)(*seq - 1u));
    CHECK(r != NULL && r->status == WPU_ST_OK &&
          r->len == WPU_CAPS_PAYLOAD_LEN);

    send_cmd(WPU_T_ECHO, (*seq)++, echo_in, 5u, 4u);
    drain_all(256u);
    r = find_rsp(WPU_T_ECHO_RSP, (uint8_t)(*seq - 1u));
    CHECK(r != NULL && r->status == WPU_ST_OK && r->len == 5u &&
          memcmp(r->payload, echo_in, 5u) == 0);

    /* a full 250-byte payload split across many CDC chunks */
    send_cmd(WPU_T_ECHO, (*seq)++, echo_in, 250u, 17u);
    drain_all(64u);
    r = find_rsp(WPU_T_ECHO_RSP, (uint8_t)(*seq - 1u));
    CHECK(r != NULL && r->status == WPU_ST_OK && r->len == 250u &&
          memcmp(r->payload, echo_in, 250u) == 0);
}

static void scenario_partial_frame(uint8_t *seq)
{
    uint8_t f[WPU_FRAME_MAX];
    uint8_t s = (*seq)++;
    uint16_t n = mk_frame(f, WPU_T_PING, s, NULL, 0u);

    /* split the frame across two rx calls: nothing may answer early, and
     * the PONG must arrive when the tail lands */
    feed(f, 4u, 4u);
    drain_all(256u);
    CHECK(find_rsp(WPU_T_PONG, s) == NULL);
    feed(f + 4u, (uint16_t)(n - 4u), 3u);
    drain_all(256u);
    CHECK(find_rsp(WPU_T_PONG, s) != NULL);

    /* one byte at a time, interleaved with unrelated PINGs after it */
    send_cmd(WPU_T_PING, (*seq)++, NULL, 0u, 1u);
    drain_all(256u);
    CHECK(find_rsp(WPU_T_PONG, (uint8_t)(*seq - 1u)) != NULL);
}

static void scenario_module(uint8_t *seq)
{
    static const wpu_refmod_t *ref = NULL;
    uint8_t pl[256];
    uint8_t bad[WPU_REFMOD_MAX];
    uint16_t imglen, off, i;
    uint32_t id;
    uint8_t s = (*seq)++;
    frame_t *r;

    for (i = 0u; i < sizeof(wpu_refmods) / sizeof(wpu_refmods[0]); i++) {
        if (wpu_refmods[i].host_id == WPU_HOST_CRC32)
            ref = &wpu_refmods[i];
    }
    CHECK(ref != NULL);
    if (ref == NULL)
        return;
    imglen = wpu_refmod_build(ref, img, sizeof(img));
    id = rd32(img + 8u); /* wpu_mod_v1 header: module_id at offset 8 */

    /* LOAD begin/chunks/end in awkward chunk sizes, PING interleaved */
    put32(pl, id);
    put16(pl + 4, imglen);
    send_cmd(WPU_BR_T_LOAD_BEGIN, s++, pl, 6u, 1u);
    for (off = 0u; off < imglen; off += 7u) {
        uint16_t left = (uint16_t)(imglen - off);
        uint16_t n = (left < 7u) ? left : 7u;

        put16(pl, off);
        memcpy(pl + 2, img + off, n);
        send_cmd(WPU_BR_T_LOAD_CHUNK, s++, pl, (uint16_t)(2u + n), 3u);
        if ((off & 14u) == 0u)
            send_cmd(WPU_T_PING, s++, NULL, 0u, 1u);
    }
    send_cmd(WPU_BR_T_LOAD_END, s++, NULL, 0u, 2u);
    drain_all(256u);
    r = find_rsp(WPU_BR_RSP(WPU_BR_T_LOAD_END), s - 1u);
    CHECK(r != NULL && r->status == WPU_BST_OK);

    /* EXEC 123456789 -> CRC-32 0xCBF43926, single frame with odd chunking */
    put32(pl, id);
    put16(pl + 4, 9u);
    put16(pl + 6, 0u);
    memcpy(pl + 8, "123456789", 9u);
    send_cmd(WPU_BR_T_EXEC, s++, pl, 17u, 5u);
    drain_all(256u);
    r = find_rsp(WPU_BR_RSP(WPU_BR_T_EXEC), s - 1u);
    CHECK(r != NULL && r->status == WPU_BST_OK && r->len >= 4u &&
          rd32(r->payload) == 0xCBF43926u);

    /* malformed replacement (bad code CRC) is refused on the stream and the
     * resident image keeps executing */
    memcpy(bad, img, imglen);
    bad[imglen - 1u] ^= 0xA5u;
    put32(pl, id);
    put16(pl + 4, imglen);
    send_cmd(WPU_BR_T_LOAD_BEGIN, s++, pl, 6u, 250u);
    {
        uint16_t o = 0u;

        while (o < imglen) {
            uint16_t left = (uint16_t)(imglen - o);
            uint16_t n = (left < 200u) ? left : 200u;

            put16(pl, o);
            memcpy(pl + 2, bad + o, n);
            send_cmd(WPU_BR_T_LOAD_CHUNK, s++, pl, (uint16_t)(2u + n), 250u);
            o = (uint16_t)(o + n);
        }
    }
    send_cmd(WPU_BR_T_LOAD_END, s++, NULL, 0u, 250u);
    drain_all(256u);
    r = find_rsp(WPU_BR_RSP(WPU_BR_T_LOAD_END), s - 1u);
    CHECK(r != NULL && r->status == WPU_BST_VERIFY);
    put32(pl, id);
    put16(pl + 4, 9u);
    put16(pl + 6, 0u);
    memcpy(pl + 8, "123456789", 9u);
    send_cmd(WPU_BR_T_EXEC, s++, pl, 17u, 4u);
    drain_all(256u);
    r = find_rsp(WPU_BR_RSP(WPU_BR_T_EXEC), s - 1u);
    CHECK(r != NULL && r->status == WPU_BST_OK &&
          rd32(r->payload) == 0xCBF43926u);

    /* UNLOAD then EXEC -> NO_MODULE */
    put32(pl, id);
    send_cmd(WPU_BR_T_UNLOAD, s++, pl, 4u, 2u);
    drain_all(256u);
    r = find_rsp(WPU_BR_RSP(WPU_BR_T_UNLOAD), s - 1u);
    CHECK(r != NULL && r->status == WPU_BST_OK);
    put32(pl, id);
    put16(pl + 4, 9u);
    put16(pl + 6, 0u);
    memcpy(pl + 8, "123456789", 9u);
    send_cmd(WPU_BR_T_EXEC, s++, pl, 17u, 2u);
    drain_all(256u);
    r = find_rsp(WPU_BR_RSP(WPU_BR_T_EXEC), s - 1u);
    CHECK(r != NULL && r->status == WPU_BST_NO_MODULE);
    *seq = s;
}

static void scenario_resync(uint8_t *seq)
{
    uint8_t garbage[9] = {0x00, 0xFF, 0x57, 0x00, 0x57, 0x57, 0x50, 0x50,
                          0xAA};
    uint8_t f[WPU_FRAME_MAX];
    uint16_t n;
    uint32_t garbage_before = usb.proto.garbage_bytes;
    uint8_t s = (*seq)++;

    feed(garbage, sizeof(garbage), 2u);
    /* a valid header with a corrupted CRC must be rejected, not accepted */
    n = mk_frame(f, WPU_T_PING, s, NULL, 0u);
    f[n - 1u] ^= 0x55u;
    feed(f, n, 3u);
    /* an unsupported wire version is a fault frame, then recovery */
    n = mk_frame(f, WPU_T_PING, (uint8_t)(s + 1u), NULL, 0u);
    f[2] = (uint8_t)(WPU_ABI_WIRE_VERSION + 1u);
    feed(f, n, 1u);
    /* flush any half-consumed frame, then a clean PING */
    memset(f, 0, WPU_FRAME_MAX);
    feed(f, 64u, 8u);
    send_cmd(WPU_T_PING, (uint8_t)(s + 2u), NULL, 0u, 1u);
    drain_all(256u);
    CHECK(usb.proto.garbage_bytes > garbage_before);
    CHECK(find_rsp(WPU_T_PONG, (uint8_t)(s + 2u)) != NULL);
    CHECK(crc_bad + parse_bad == 0u); /* the adapter never emitted a bad frame */
}

static void scenario_overflow(uint8_t *seq)
{
    static uint8_t flood[WPU_USB_CDC_RX_CAP + 256u];
    uint16_t i;
    uint8_t s = (*seq)++;
    uint32_t drops = usb.stats.rx_overflows;

    memset(flood, 0x5A, sizeof(flood));
    for (i = 0u; i < 8u; i++)
        flood[i] = (uint8_t)(i == 2u ? WPU_MAGIC0 : 0u);
    (void)wpu_usb_cdc_rx(&usb, flood, sizeof(flood));
    CHECK(usb.stats.rx_overflows > drops);
    drain_all(256u);
    /* the oversized burst is discarded frame-wise; a fresh exchange works */
    send_cmd(WPU_T_PING, s, NULL, 0u, 1u);
    drain_all(256u);
    CHECK(find_rsp(WPU_T_PONG, s) != NULL);
}

static void scenario_backpressure(uint8_t *seq)
{
    int expect = 0;
    int i;
    uint8_t base = *seq;

    /* queue 96 PINGs, then drain in 3-byte polls: the TX ring fills mid-burst
     * so the adapter must stop feeding; the proto must not drop a frame */
    for (i = 0; i < 96; i++) {
        send_cmd(WPU_T_PING, (uint8_t)(base + i), NULL, 0u, 1u);
        expect++;
        *seq = (uint8_t)(base + i + 1);
    }
    drain_all(3u);
    CHECK(usb.stats.tx_backpressure > 0u);
    CHECK(usb.proto.tx_dropped == 0u); /* backpressure prevented frame loss */
    for (i = 0; i < expect; i++)
        CHECK(find_rsp(WPU_T_PONG, (uint8_t)(base + i)) != NULL);
    CHECK(crc_bad + parse_bad == 0u);
}

static uint32_t fuzz_state = 0x12345678u;

static uint32_t fuzz_next(void)
{
    fuzz_state ^= fuzz_state << 13;
    fuzz_state ^= fuzz_state >> 17;
    fuzz_state ^= fuzz_state << 5;
    return fuzz_state;
}

static void scenario_fuzz(uint8_t *seq)
{
    uint8_t f[WPU_FRAME_MAX];
    uint8_t junk[64];
    int iter;

    for (iter = 0; iter < 300; iter++) {
        uint16_t n;
        uint32_t mode;
        uint8_t s;
        uint16_t i;

        for (i = 0u; i < sizeof(junk); i++)
            junk[i] = (uint8_t)(fuzz_next() >> 24);
        n = mk_frame(f, WPU_T_ECHO, (uint8_t)iter, junk, 8u);
        mode = fuzz_next() % 3u;
        s = (*seq)++;

        if (mode == 0u) { /* random bit flips */
            int flips = 1 + (int)(fuzz_next() % 6u);
            int k;

            for (k = 0; k < flips; k++)
                f[fuzz_next() % n] ^= (uint8_t)(1u << (fuzz_next() % 8u));
            feed(f, n, 1u + (uint16_t)(fuzz_next() % 9u));
        } else if (mode == 1u) { /* truncation */
            feed(f, (uint16_t)(1u + (fuzz_next() % (n - 1u))),
                 1u + (uint16_t)(fuzz_next() % 5u));
        } else { /* pure junk */
            uint16_t jlen = (uint16_t)(1u + (fuzz_next() % sizeof(junk)));

            for (i = 0u; i < jlen; i++)
                junk[i] = (uint8_t)(fuzz_next() >> 24);
            feed(junk, jlen, 2u);
        }
        drain_all(37u);

        /* flush any half-consumed frame (filler cannot be magic), then a
         * clean PING must always resync and answer */
        memset(f, 0, WPU_FRAME_MAX);
        feed(f, WPU_FRAME_MAX, 64u);
        send_cmd(WPU_T_PING, s, NULL, 0u, 1u);
        drain_all(64u);
        CHECK(find_rsp(WPU_T_PONG, s) != NULL);
        CHECK(crc_bad + parse_bad == 0u);
        /* bound the frame collector across 300 iterations */
        respn = 0;
        nframes = 0;
        crc_bad = parse_bad = 0;
    }
}

int main(void)
{
    uint8_t seq = 1u;

    setup();
    scenario_legacy(&seq);
    scenario_partial_frame(&seq);
    setup();
    scenario_module(&seq);
    setup();
    scenario_resync(&seq);
    setup();
    scenario_overflow(&seq);
    setup();
    scenario_backpressure(&seq);
    setup();
    scenario_fuzz(&seq);

    printf("wpu_usb_cdc: %d checks, %d failures\n", checks, failures);
    return failures != 0;
}
