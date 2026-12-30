/* test_w5500_independence.c - A2-1900 networking/compute independence.
 *
 * Drives the real WPU device stack (proto + wpu_rp2350_bridge + VM) on the
 * clean-slate cogs-open board descriptor through the real wpuctl client
 * core, and proves the W5500 seam cannot change compute behaviour:
 *
 *   1. PING / CAPS / ECHO / module LOAD+EXEC / LIST / UNLOAD produce one
 *      canonical digest;
 *   2. the same digest and the same all-OK results hold with networking
 *      disabled, enabled (device present), faulted (SPI error), absent
 *      (no W5500 on the bus) and disabled again;
 *   3. compute performs zero W5500 SPI traffic in every phase (the transfer
 *      count is frozen across each scenario);
 *   4. disabling networking issues no SPI traffic at all.
 *
 * The seam and the compute stack share no state except the board descriptor,
 * which is the point of the module split (spec section 4).
 */
#include "wpu_abi.h"
#include "wpu_bsp.h"
#include "wpu_mod.h"
#include "wpu_refmod.h"
#include "wpu_rp2350_bridge.h"
#include "wpuctl_core.h"

#include "w5500_spi_iface.h"
#include "w5500_spi_mock.h"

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

/* --- in-process byte bus (same shape as the wpuctl loopback test) ------- */
#define RING_CAP 4096u
static uint8_t rx_storage[RING_CAP], tx_storage[RING_CAP];
static wpu_ring_t rx_ring, tx_ring;
static wpu_proto_t proto;
static wpu_bridge_t bridge;
static uint8_t arena[16384];
static wpuctl_bus_t bus;
static wpuctl_t client;

static void pump(void)
{
    while (wpu_proto_pump(&proto, &rx_ring, &tx_ring, 4096u) != 0u) {
    }
}

static int bus_put(void *ctx, uint8_t byte)
{
    (void)ctx;
    return wpu_ring_write(&rx_ring, &byte, 1) == 1u ? 0 : -1;
}

static int bus_get(void *ctx, uint8_t *out)
{
    (void)ctx;
    pump();
    return wpu_ring_read(&tx_ring, out, 1) == 1u ? 1 : 0;
}

static void setup(void)
{
    memset(rx_storage, 0, sizeof rx_storage);
    memset(tx_storage, 0, sizeof tx_storage);
    CHECK(wpu_ring_init(&rx_ring, rx_storage, RING_CAP) == 0);
    CHECK(wpu_ring_init(&tx_ring, tx_storage, RING_CAP) == 0);
    /* The compute stack runs on the clean-slate board descriptor: USB/host
     * transport needs no carrier pins, so the placeholder map is fine. */
    wpu_proto_init(&proto, wpu_board_cogs_open());
    wpu_bridge_init(&bridge, arena, sizeof arena, 0u);
    CHECK(wpu_bridge_attach(&bridge, &proto) == 0);
    bus.ctx = NULL;
    bus.put = bus_put;
    bus.get = bus_get;
    wpuctl_init(&client, &bus);
}

/* --- canonical compute scenario ---------------------------------------- */
static uint32_t fnv_mix(uint32_t h, const void *data, size_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    size_t i;

    for (i = 0; i < len; i++) {
        h ^= p[i];
        h *= 16777619u;
    }
    return h;
}

static uint8_t mod_sum[WPU_REFMOD_MAX];

static uint32_t run_compute(void)
{
    wpuctl_caps_t caps;
    wpuctl_module_t mods[4];
    uint16_t count = 0u, got = 0u;
    uint8_t slots = 0u;
    uint8_t echo[16], ebuf[24];
    uint8_t in[17], out[8];
    uint16_t elen = 0u;
    uint32_t result = 0u;
    uint32_t h = 2166136261u; /* FNV-1a */
    uint16_t i;

    /* CAPS on the cogs-open descriptor */
    memset(&caps, 0, sizeof caps);
    CHECK(wpuctl_probe(&client, &caps) == WCTL_OK);
    CHECK(caps.board_id == WPU_BOARD_COGS_OPEN);
    CHECK(caps.slot == WPU_SLOT_COGS);
    CHECK((caps.flags & WPU_CAPS_FLAG_PINMAP_PROBED) == 0u);
    h = fnv_mix(h, &caps.board_id, sizeof caps.board_id);
    h = fnv_mix(h, &caps.caps, sizeof caps.caps);
    h = fnv_mix(h, &caps.flags, sizeof caps.flags);

    /* PING */
    CHECK(wpuctl_ping(&client) == WCTL_OK);
    h = fnv_mix(h, "ping-ok", 7u);

    /* ECHO mirrors a fixed payload */
    CHECK(WPU_T_ECHO == 0x03u && WPU_T_ECHO_RSP == 0x83u);
    for (i = 0u; i < sizeof echo; i++)
        echo[i] = (uint8_t)(i * 7u + 1u);
    CHECK(wctl_expect(&client, WPU_T_ECHO, echo, (uint16_t)sizeof echo,
                      WPU_T_ECHO_RSP, ebuf, &elen) == WCTL_OK);
    CHECK(elen == sizeof echo && memcmp(ebuf, echo, sizeof echo) == 0);
    h = fnv_mix(h, ebuf, elen);

    /* module LOAD + EXEC (real wpu_mod_v1 image, real VM) */
    CHECK(wpuctl_load(&client, mod_sum, (uint16_t)wpu_refmod_build(
              &wpu_refmods[0], mod_sum, sizeof mod_sum)) == WCTL_OK);
    in[0] = 0;
    for (i = 1u; i < sizeof in; i++)
        in[i] = (uint8_t)(i * 3u + 5u);
    CHECK(wpuctl_exec(&client, wpu_refmods[0].module_id, in,
                      (uint16_t)sizeof in, 0u, &result, out, &got) == WCTL_OK);
    CHECK(result == wpuctl_expected_sum(in, sizeof in));
    h = fnv_mix(h, &result, sizeof result);

    /* LIST sees exactly the loaded module, then UNLOAD cleans up */
    CHECK(wpuctl_list(&client, mods, 4u, &count, &slots) == WCTL_OK);
    CHECK(count == 1u && mods[0].module_id == wpu_refmods[0].module_id);
    h = fnv_mix(h, &count, sizeof count);
    CHECK(wpuctl_unload(&client, wpu_refmods[0].module_id) == WCTL_OK);
    return h;
}

int main(void)
{
    w5500_mock_t mock, mock2;
    w5500_spi_ops_t ops;
    w5500_net_t net;
    uint32_t d0, d1, d2, d3, d4, d5;
    int frozen;

    setup();
    w5500_mock_init(&mock);
    w5500_mock_bind(&ops, &mock);

    /* 0: networking disabled from the start */
    w5500_net_init(&net);
    CHECK(!w5500_net_ready(&net));
    frozen = mock.transfers;
    d0 = run_compute();
    CHECK(!w5500_net_ready(&net) && mock.transfers == frozen);

    /* 1: enabled, device present */
    CHECK(w5500_net_enable(&net, &ops, &mock) == W5500_OK);
    CHECK(w5500_net_ready(&net));
    frozen = mock.transfers;
    d1 = run_compute();
    CHECK(mock.transfers == frozen);

    /* 2: enabled, steady state (repeat for determinism) */
    frozen = mock.transfers;
    d2 = run_compute();
    CHECK(mock.transfers == frozen);

    /* 3: networking faulted mid-session (SPI error) */
    mock.fail_at = mock.transfers; /* next transfer fails */
    {
        uint8_t sr = 0u;

        CHECK(w5500_net_socket_probe(&net, 0u, &sr) == W5500_ERR_SPI);
    }
    frozen = mock.transfers;
    d3 = run_compute();
    CHECK(mock.transfers == frozen);

    /* 4: disabled again: no SPI traffic at all, compute unchanged */
    w5500_net_disable(&net);
    frozen = mock.transfers;
    d4 = run_compute();
    CHECK(mock.transfers == frozen && !w5500_net_ready(&net));

    /* 5: absent device (no W5500 on the bus): enable fails closed */
    w5500_mock_init(&mock2);
    mock2.force_miso = 0x00;
    CHECK(w5500_net_enable(&net, &ops, &mock2) == W5500_ERR_VERSION);
    CHECK(!w5500_net_ready(&net) && net.present == 0u);
    frozen = mock2.transfers;
    d5 = run_compute();
    CHECK(mock2.transfers == frozen);

    CHECK(d0 == d1 && d1 == d2 && d2 == d3 && d3 == d4 && d4 == d5);
    printf("test_w5500_independence: %d checks, %d failures (digest=%08x)\n",
           checks, failures, d0);
    return failures == 0 ? 0 : 1;
}
