/* mod_exec_oracle.c — A2-1870 host oracle for the 65C02 module-exec smoke.
 *
 * Builds the exact framed WSP EXEC request for the reference crc32 image
 * (module id + 9-byte input "123456789", out_len 0, seq 1) and runs it
 * through the REAL wpu_proto + wpu_rp2350_bridge, printing the request and
 * response frames as hex.  The a2emu65 smoke seeds the response into the
 * modeled card and must produce the same request bytes and parse the same
 * result, so this oracle is the authentic wire reference.
 *
 * Usage: mod_exec_oracle            (prints REQ=, RSP=, RESULT=)
 */
#include "wpu_rp2350_bridge.h"
#include "wpu_refmod.h"

#include <stdio.h>
#include <string.h>

#define RING_CAP 2048u

static uint8_t rx_storage[RING_CAP], tx_storage[RING_CAP];
static wpu_ring_t rx, tx;
static wpu_proto_t proto;
static wpu_bridge_t bridge;
static uint8_t arena[WPU_MEM_MAX];
static uint8_t img[WPU_REFMOD_MAX];
static uint8_t req[512], rsp[512];
static uint16_t reqn, rspn;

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

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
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

static void print_hex(const char *tag, const uint8_t *p, uint16_t n)
{
    uint16_t i;

    printf("%s=", tag);
    for (i = 0u; i < n; i++)
        printf("%02x", p[i]);
    printf("\n");
}

/* Feed one whole frame through the wire and optionally collect the
 * response bytes.  Returns the number of response bytes collected (0 when
 * `out` is NULL). */
static uint16_t send_bytes(const uint8_t *data, uint16_t len, uint8_t *out,
                           uint16_t *outn)
{
    uint16_t i, collected = 0u;

    for (i = 0u; i < len; i++) {
        uint8_t b = data[i];
        uint8_t buf[64];
        uint16_t n;

        if (wpu_ring_write(&rx, &b, 1u) != 1u)
            return collected;
        (void)wpu_proto_pump(&proto, &rx, &tx, 16u);
        while ((n = wpu_ring_read(&tx, buf, sizeof(buf))) > 0u) {
            if (out != NULL && outn != NULL) {
                if (*outn + n <= sizeof(rsp)) {
                    memcpy(out + *outn, buf, n);
                    *outn += n;
                }
            }
            collected = (uint16_t)(collected + n);
        }
    }
    return collected;
}

int main(void)
{
    static const char input[] = "123456789";
    const wpu_refmod_t *ref = NULL;
    uint8_t pl[8 + sizeof(input) - 1u];
    uint16_t imglen, i;
    uint32_t id, result = 0u;

    for (i = 0u; i < sizeof(wpu_refmods) / sizeof(wpu_refmods[0]); i++) {
        if (wpu_refmods[i].host_id == WPU_HOST_CRC32)
            ref = &wpu_refmods[i];
    }
    if (ref == NULL) {
        fprintf(stderr, "oracle: no crc32 reference image\n");
        return 1;
    }
    imglen = wpu_refmod_build(ref, img, sizeof(img));
    id = rd32(img + 8u);

    put32(pl, id);
    put16(pl + 4, (uint16_t)sizeof(input) - 1u);
    put16(pl + 6, 0u);
    memcpy(pl + 8, input, sizeof(input) - 1u);
    reqn = mk_frame(req, WPU_BR_T_EXEC, 1u, pl, (uint16_t)(8u + sizeof(input) - 1u));

    if (wpu_ring_init(&rx, rx_storage, RING_CAP) != 0 ||
        wpu_ring_init(&tx, tx_storage, RING_CAP) != 0)
        return 1;
    wpu_proto_init(&proto, wpu_board_a2pico2());
    wpu_bridge_init(&bridge, arena, sizeof(arena), 0u);
    if (wpu_bridge_attach(&bridge, &proto) != 0)
        return 1;

    /* load the image over the real wire first (BEGIN/CHUNK/END), then send
     * the EXEC frame and keep only that response */
    {
        uint8_t f[512], pl[256];
        uint16_t n;

        put32(pl, id);
        put16(pl + 4, imglen);
        n = mk_frame(f, WPU_BR_T_LOAD_BEGIN, 1u, pl, 6u);
        (void)send_bytes(f, n, NULL, NULL);
        put16(pl, 0u);
        memcpy(pl + 2, img, imglen);
        n = mk_frame(f, WPU_BR_T_LOAD_CHUNK, 2u, pl,
                     (uint16_t)(2u + imglen));
        (void)send_bytes(f, n, NULL, NULL);
        n = mk_frame(f, WPU_BR_T_LOAD_END, 3u, NULL, 0u);
        (void)send_bytes(f, n, NULL, NULL);
    }
    (void)send_bytes(req, reqn, rsp, &rspn);
    if (rspn == 14u && rsp[3] == WPU_BR_RSP(WPU_BR_T_EXEC) && rsp[5] == 0u)
        result = rd32(rsp + 8u);

    printf("ID=0x%08x IMG=%u\n", id, (unsigned)imglen);
    print_hex("REQ", req, reqn);
    print_hex("RSP", rsp, rspn);
    printf("RESULT=0x%08x\n", result);
    return 0;
}
