/*
 * bench_bridge_3way — A2-1865 (GH16/#17): measured guest-visible cost of a
 * dynamically loaded wpu_mod_v1 module through the REAL wire path
 * (wpu_proto + wpu_rp2350_bridge over the SPSC rings).
 *
 * The reference crc32 image is loaded once over LOAD_BEGIN/CHUNK/END, then
 * executed N times -- a single-frame EXEC at <= 248 B and staged
 * EXEC_BEGIN/CHUNK/END above -- with exact request/response frame counts
 * and wire bytes, VM steps and fuel for the last execution.  Output is one
 * JSON object per row on stdout (HOST timing, exact wire accounting).
 *
 * Build: make -C firmware/wpu-runtime build/wpu-bridge-bench
 * Run:   build/wpu-bridge-bench [reps]
 */
#define _POSIX_C_SOURCE 199309L /* clock_gettime, -std=c11 strict */

#include "wpu_rp2350_bridge.h"
#include "wpu_refmod.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define RING_CAP 2048u
#define BENCH_MAX_IN 4096u

static uint8_t rx_storage[RING_CAP], tx_storage[RING_CAP];
static wpu_ring_t rx, tx;
static wpu_proto_t proto;
static wpu_bridge_t bridge;
static uint8_t arena[WPU_MEM_MAX];
static uint8_t img[WPU_REFMOD_MAX];
static uint8_t in[BENCH_MAX_IN];
static uint8_t seq_next = 1u;

/* exact wire accounting for the current window */
static uint64_t req_bytes, rsp_bytes;
static uint32_t rsp_frames;
static uint32_t last_result;
static int last_result_ok;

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

static uint16_t rd16(const uint8_t *p)
{
    return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t now_ns(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

/* Queue one request frame for the device; returns its total wire size. */
static uint16_t send_frame(uint8_t type, const uint8_t *pl, uint16_t len)
{
    uint8_t f[WPU_FRAME_MAX];
    uint16_t total;

    f[0] = WPU_MAGIC0;
    f[1] = WPU_MAGIC1;
    f[2] = WPU_ABI_WIRE_VERSION;
    f[3] = type;
    f[4] = seq_next++;
    f[5] = 0u;
    put16(f + 6, len);
    if (len != 0u)
        memcpy(f + WPU_HDR_LEN, pl, len);
    put16(f + WPU_HDR_LEN + len, wpu_crc16(f, (size_t)WPU_HDR_LEN + len));
    total = (uint16_t)(WPU_HDR_LEN + len + WPU_CRC_LEN);
    (void)wpu_ring_write(&rx, f, total);
    req_bytes += total;
    return total;
}

/* Pump the device and account every queued response frame. */
static void drain(void)
{
    uint8_t buf[4096];
    uint16_t n, off = 0u;

    while (wpu_proto_pump(&proto, &rx, &tx, 4096u) != 0u) {
    }
    n = wpu_ring_read(&tx, buf, sizeof buf);
    while (off + WPU_HDR_LEN + WPU_CRC_LEN <= n) {
        uint16_t len = rd16(buf + off + 6);
        uint16_t total = (uint16_t)(WPU_HDR_LEN + len + WPU_CRC_LEN);
        uint8_t type = buf[off + 3];
        uint8_t status = buf[off + 5];

        if (off + total > n)
            break;
        if ((type == WPU_BR_RSP(WPU_BR_T_EXEC) ||
             type == WPU_BR_RSP(WPU_BR_T_EXEC_END)) &&
            status == WPU_BST_OK && len >= 4u) {
            last_result = rd32(buf + off + WPU_HDR_LEN);
            last_result_ok = 1;
        }
        rsp_bytes += total;
        rsp_frames++;
        off = (uint16_t)(off + total);
    }
}

static void setup(void)
{
    memset(rx_storage, 0, sizeof rx_storage);
    memset(tx_storage, 0, sizeof tx_storage);
    if (wpu_ring_init(&rx, rx_storage, RING_CAP) != 0 ||
        wpu_ring_init(&tx, tx_storage, RING_CAP) != 0) {
        fprintf(stderr, "bench: ring init failed\n");
        exit(1);
    }
    wpu_proto_init(&proto, wpu_board_a2pico2());
    wpu_bridge_init(&bridge, arena, sizeof arena, 0u);
    if (wpu_bridge_attach(&bridge, &proto) != 0) {
        fprintf(stderr, "bench: bridge attach failed\n");
        exit(1);
    }
}

static void wire_load(uint32_t id, const uint8_t *m, uint16_t len)
{
    uint8_t pl[2 + 250];
    uint16_t off = 0u;

    put32(pl, id);
    put16(pl + 4, len);
    send_frame(WPU_BR_T_LOAD_BEGIN, pl, 6u);
    drain();
    while (off < len) {
        uint16_t left = (uint16_t)(len - off);
        uint16_t n = (uint16_t)(left < 250u ? left : 250u);

        put16(pl, off);
        memcpy(pl + 2, m + off, n);
        send_frame(WPU_BR_T_LOAD_CHUNK, pl, (uint16_t)(2u + n));
        drain();
        off = (uint16_t)(off + n);
    }
    send_frame(WPU_BR_T_LOAD_END, NULL, 0u);
    drain();
}

static void do_exec(uint32_t id, const uint8_t *data, uint16_t len)
{
    uint8_t pl[8 + 250];

    put32(pl, id);
    put16(pl + 4, len);
    put16(pl + 6, 0u);
    if (len <= 248u) {
        if (len != 0u)
            memcpy(pl + 8, data, len);
        send_frame(WPU_BR_T_EXEC, pl, (uint16_t)(8u + len));
        drain();
        return;
    }
    send_frame(WPU_BR_T_EXEC_BEGIN, pl, 8u);
    drain();
    {
        uint16_t off = 0u;

        while (off < len) {
            uint16_t left = (uint16_t)(len - off);
            uint16_t n = (uint16_t)(left < 250u ? left : 250u);

            put16(pl, off);
            memcpy(pl + 2, data + off, n);
            send_frame(WPU_BR_T_EXEC_CHUNK, pl, (uint16_t)(2u + n));
            drain();
            off = (uint16_t)(off + n);
        }
    }
    send_frame(WPU_BR_T_EXEC_END, NULL, 0u);
    drain();
}

static void bench_row(uint32_t id, uint16_t len, int reps,
                      uint32_t fuel_budget)
{
    uint64_t t0, t1, steps1;
    uint64_t rq0, rs0;
    uint32_t rf0, fuel_left;
    uint32_t want = wpu_crc32(in, len);
    int i;

    /* warm up and take one measured execution's VM counters */
    do_exec(id, in, len); /* warm up */
    do_exec(id, in, len);
    steps1 = bridge.vm.steps;
    fuel_left = bridge.vm.fuel_left;
    if (!last_result_ok || last_result != want) {
        fprintf(stderr, "bench: result mismatch (got %s%08x want %08x)\n",
                last_result_ok ? "" : "none ", last_result, want);
        exit(1);
    }

    rq0 = req_bytes;
    rs0 = rsp_bytes;
    rf0 = rsp_frames;
    t0 = now_ns();
    for (i = 0; i < reps; i++)
        do_exec(id, in, len);
    t1 = now_ns();

    printf("{\"row\":\"module-exec\",\"module\":\"crc32\",\"in_len\":%u,"
           "\"reps\":%d,\"ns_per_exec\":%llu,"
           "\"exec_frames\":%llu,\"exec_req_bytes\":%llu,"
           "\"exec_rsp_bytes\":%llu,\"exec_wire_bytes\":%llu,"
           "\"vm_steps\":%llu,\"fuel_used\":%u,\"result_ok\":true}\n",
           (unsigned)len, reps, (unsigned long long)((t1 - t0) / (uint64_t)reps),
           (unsigned long long)((rsp_frames - rf0) / (uint64_t)reps),
           (unsigned long long)((req_bytes - rq0) / (uint64_t)reps),
           (unsigned long long)((rsp_bytes - rs0) / (uint64_t)reps),
           (unsigned long long)(((req_bytes - rq0) + (rsp_bytes - rs0)) /
                                (uint64_t)reps),
           (unsigned long long)steps1, /* wpu_vm_exec() zeroes vm->steps */
           fuel_budget - fuel_left);
}

int main(int argc, char **argv)
{
    static const wpu_refmod_t *ref = NULL;
    wpu_header_t parsed;
    const uint8_t *code;
    uint16_t imglen;
    uint32_t id;
    uint64_t rq0, rs0;
    uint32_t rf0;
    size_t r;
    int reps = (argc > 1) ? atoi(argv[1]) : 2000;

    if (reps < 1)
        reps = 1;

    for (r = 0; r < sizeof(wpu_refmods) / sizeof(wpu_refmods[0]); r++) {
        if (wpu_refmods[r].host_id == WPU_HOST_CRC32)
            ref = &wpu_refmods[r];
    }
    if (ref == NULL) {
        fprintf(stderr, "bench: no crc32 reference image\n");
        return 1;
    }
    imglen = wpu_refmod_build(ref, img, sizeof img);
    if (wpu_parse_header(img, imglen, &parsed, &code) != WPU_OK) {
        fprintf(stderr, "bench: reference image does not parse\n");
        return 1;
    }
    id = parsed.module_id;

    for (r = 0; r < BENCH_MAX_IN; r++)
        in[r] = (uint8_t)(r * 7u + 1u);

    setup();
    rq0 = req_bytes;
    rs0 = rsp_bytes;
    rf0 = rsp_frames;
    wire_load(id, img, imglen);
    printf("{\"row\":\"module-load\",\"module\":\"crc32\",\"image_bytes\":%u,"
           "\"load_frames\":%llu,\"load_req_bytes\":%llu,"
           "\"load_rsp_bytes\":%llu,\"load_wire_bytes\":%llu}\n",
           (unsigned)imglen, (unsigned long long)(rsp_frames - rf0),
           (unsigned long long)(req_bytes - rq0),
           (unsigned long long)(rsp_bytes - rs0),
           (unsigned long long)((req_bytes - rq0) + (rsp_bytes - rs0)));

    bench_row(id, 64u, reps, parsed.fuel_budget);
    bench_row(id, 255u, reps, parsed.fuel_budget);
    bench_row(id, 4096u, reps / 4 < 1 ? 1 : reps / 4, parsed.fuel_budget);
    return 0;
}
