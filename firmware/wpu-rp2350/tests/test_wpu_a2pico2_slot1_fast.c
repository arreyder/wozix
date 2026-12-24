/* test_wpu_a2pico2_slot1_fast.c - A2-3627 armed Slot-1 fast plane.
 * HOST only, fake-pico window semantics: guest pushes payloads through
 * the $C096 FIFO port, sets OP/IN_LEN/START, drains digest bytes.
 * Oracles: wpu_sw_crc32_update (existing mmio engine) and uov_digest
 * (independent in-repo SHA-256), plus known vectors ("123456789",
 * "abc"). Zero-drive invariants reuse wpu_a2pico2_slot1_should_drive. */
#include "wpu_a2pico2_slot1.h"
#include "wpu_a2pico2_slot1_fast.h"
#include "wpu_gpio_safe.h"
#include "wpu_mmio.h"
#include "uov_verify.h"

#include <stdio.h>
#include <string.h>

static int checks = 0, failures = 0;
#define CHECK(cond) do { checks++; if (!(cond)) { failures++; \
    printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)

static void guest_run(wpu_a2pico2_slot1_fast_t *f, uint8_t op,
                      const uint8_t *payload, uint16_t len,
                      uint8_t *out, uint16_t *out_len)
{
    uint16_t i;
    wpu_a2pico2_slot1_fast_write(f, WPU_S1F_REG_CTRL, WPU_S1F_CTRL_CLEAR);
    for (i = 0; i < len; i++)
        wpu_a2pico2_slot1_fast_write(f, WPU_S1F_REG_FIFO, payload[i]);
    wpu_a2pico2_slot1_fast_write(f, WPU_S1F_REG_OP, op);
    wpu_a2pico2_slot1_fast_write(f, WPU_S1F_REG_LENLO, (uint8_t)len);
    wpu_a2pico2_slot1_fast_write(f, WPU_S1F_REG_LENHI, (uint8_t)(len >> 8));
    wpu_a2pico2_slot1_fast_write(f, WPU_S1F_REG_CTRL, WPU_S1F_CTRL_START);
    /* A2-3628 FW-01: BUSY must be observable before completion. */
    CHECK((wpu_a2pico2_slot1_fast_read(f, WPU_S1F_REG_STATUS) &
           WPU_S1F_STATUS_BUSY) != 0);
    CHECK((wpu_a2pico2_slot1_fast_read(f, WPU_S1F_REG_STATUS) &
           WPU_S1F_STATUS_DONE) == 0);
    while (!wpu_a2pico2_slot1_fast_busy(f) &&
           (wpu_a2pico2_slot1_fast_read(f, WPU_S1F_REG_STATUS) &
            WPU_S1F_STATUS_DONE) == 0)
        wpu_a2pico2_slot1_fast_step(f, 64u);
    wpu_a2pico2_slot1_fast_step(f, 64u);
    while ((wpu_a2pico2_slot1_fast_read(f, WPU_S1F_REG_STATUS) &
            WPU_S1F_STATUS_DONE) == 0)
        wpu_a2pico2_slot1_fast_step(f, 64u);
    *out_len = (uint16_t)(wpu_a2pico2_slot1_fast_read(f, 0xEu) |
                 (wpu_a2pico2_slot1_fast_read(f, 0xFu) << 8));
    for (i = 0; i < *out_len; i++)
        out[i] = wpu_a2pico2_slot1_fast_read(f, WPU_S1F_REG_FIFO);
}

static void test_descriptors(void)
{
    const wpu_board_t *def = wpu_board_a2pico2_slot1();
    const wpu_board_t *arm = wpu_board_a2pico2_slot1_armed();
    uint8_t caps[WPU_CAPS_PAYLOAD_LEN];
    uint8_t flags = 0;
    CHECK(def != arm);
    CHECK((def->pins->flags & WPU_PINMAP_FLAG_UNPROBED) != 0);
    CHECK((def->caps & WPU_CAP_FAST_SLOT1) == 0);
    CHECK(wpu_board_validate(arm, NULL, 0) == 0);
    CHECK((arm->pins->flags & WPU_PINMAP_FLAG_CONTINUITY_VERIFIED) != 0);
    CHECK((arm->pins->flags & WPU_PINMAP_FLAG_UNPROBED) == 0);
    CHECK(arm->slot == 1u);
    CHECK((arm->caps & WPU_CAP_FAST_SLOT1) != 0);
    CHECK((arm->caps & WPU_CAP_SLOT_ROM_SHADOW) == 0);
    CHECK((arm->caps & WPU_CAP_SMARTPORT) == 0);
    /* armed pinout identical to upstream/default map */
    CHECK(memcmp(arm->pins->gpio, def->pins->gpio, sizeof arm->pins->gpio) == 0);
    CHECK(wpu_caps_encode(arm, caps, &flags) == (uint16_t)WPU_CAPS_PAYLOAD_LEN);
    CHECK(caps[WPU_CAPS_OFF_SLOT] == 1u);
    CHECK((flags & WPU_CAPS_FLAG_PINMAP_PROBED) != 0);
    /* default active board stays UNPROBED/silent; bus-safe agrees */
    CHECK(wpu_a2pico2_slot1_active_board() == def);
    {
        wpu_bus_safe_t s;
        /* fake ops via a probed-copy is covered in spare test; here the
         * armed descriptor must pass validate (lock path exercised in
         * test_wpu_a2pico2_slot1_fw with a synthetic probed map). */
        CHECK(wpu_bus_safe_start(&s, def, NULL, NULL) ==
              WPU_BUS_SAFE_BAD_DESCRIPTOR);
    }
}

static void test_discovery_and_errors(void)
{
    static wpu_a2pico2_slot1_fast_t f;
    wpu_a2pico2_slot1_fast_reset(&f);
    CHECK(wpu_a2pico2_slot1_fast_read(&f, 0) == 'W');
    CHECK(wpu_a2pico2_slot1_fast_read(&f, 1) == 'P');
    CHECK(wpu_a2pico2_slot1_fast_read(&f, 2) == 1u);
    CHECK(wpu_a2pico2_slot1_fast_read(&f, 3) == WPU_S1F_CAPS);
    /* writes to read-only discovery regs are ignored (no drive change) */
    wpu_a2pico2_slot1_fast_write(&f, 0, 0x00);
    wpu_a2pico2_slot1_fast_write(&f, 1, 0x00);
    wpu_a2pico2_slot1_fast_write(&f, 2, 0x05);
    CHECK(wpu_a2pico2_slot1_fast_read(&f, 0) == 'W');
    CHECK(wpu_a2pico2_slot1_fast_read(&f, 1) == 'P');
    CHECK(wpu_a2pico2_slot1_fast_read(&f, 2) == 1u);
    /* START with no OP -> ERR/NO_OP, no DONE */
    wpu_a2pico2_slot1_fast_write(&f, WPU_S1F_REG_CTRL, WPU_S1F_CTRL_START);
    CHECK((wpu_a2pico2_slot1_fast_read(&f, WPU_S1F_REG_STATUS) &
           WPU_S1F_STATUS_ERR) != 0);
    /* length mismatch -> ERR/LENGTH */
    wpu_a2pico2_slot1_fast_write(&f, WPU_S1F_REG_CTRL, WPU_S1F_CTRL_CLEAR);
    wpu_a2pico2_slot1_fast_write(&f, WPU_S1F_REG_FIFO, 0x41);
    wpu_a2pico2_slot1_fast_write(&f, WPU_S1F_REG_OP, WPU_S1F_OP_CRC32);
    wpu_a2pico2_slot1_fast_write(&f, WPU_S1F_REG_LENLO, 4);
    wpu_a2pico2_slot1_fast_write(&f, WPU_S1F_REG_LENHI, 0);
    wpu_a2pico2_slot1_fast_write(&f, WPU_S1F_REG_CTRL, WPU_S1F_CTRL_START);
    CHECK((wpu_a2pico2_slot1_fast_read(&f, WPU_S1F_REG_STATUS) &
           (WPU_S1F_STATUS_ERR | WPU_S1F_STATUS_CODE_MASK)) ==
          (WPU_S1F_STATUS_ERR | WPU_S1F_ERR_LENGTH));
    /* RESET clears staged/done and counts */
    wpu_a2pico2_slot1_fast_write(&f, WPU_S1F_REG_CTRL, WPU_S1F_CTRL_RESET);
    CHECK(f.in_staged == 0 && f.resets >= 2u);
    CHECK(wpu_a2pico2_slot1_fast_read(&f, WPU_S1F_REG_STATUS) == 0);
}

static void test_payloads(void)
{
    static wpu_a2pico2_slot1_fast_t f;
    static uint8_t payload[1024];
    static uint8_t out[32];
    uint16_t out_len = 0;
    unsigned k;
    const unsigned lens[] = {64u, 256u, 1024u};
    wpu_a2pico2_slot1_fast_reset(&f);
    for (k = 0; k < sizeof lens / sizeof lens[0]; k++) {
        unsigned i, len = lens[k];
        uint32_t expect_crc;
        uint8_t expect_sha[32];
        for (i = 0; i < len; i++)
            payload[i] = (uint8_t)(i * 31u + len + (i >> 3));
        expect_crc = wpu_sw_crc32_update(0xFFFFFFFFu, payload, len) ^
                     0xFFFFFFFFu;
        CHECK(uov_digest(payload, len, expect_sha, 32) == 0);
        guest_run(&f, WPU_S1F_OP_CRC32, payload, (uint16_t)len, out, &out_len);
        CHECK(out_len == 4u);
        CHECK(((uint32_t)out[0] | ((uint32_t)out[1] << 8) |
               ((uint32_t)out[2] << 16) | ((uint32_t)out[3] << 24)) == expect_crc);
        CHECK(f.result == expect_crc);
        guest_run(&f, WPU_S1F_OP_SHA256, payload, (uint16_t)len, out, &out_len);
        CHECK(out_len == 32u);
        CHECK(memcmp(out, expect_sha, 32) == 0);
        /* drained FIFO reads return 0, never stale drive bytes */
        CHECK(wpu_a2pico2_slot1_fast_read(&f, WPU_S1F_REG_FIFO) == 0);
    }
    /* known vectors */
    guest_run(&f, WPU_S1F_OP_CRC32, (const uint8_t *)"123456789", 9, out, &out_len);
    CHECK(out_len == 4u && f.result == 0xCBF43926u);
    guest_run(&f, WPU_S1F_OP_SHA256, (const uint8_t *)"abc", 3, out, &out_len);
    CHECK(out_len == 32u);
    CHECK(memcmp(out, "\xba\x78\x16\xbf\x8f\x01\xcf\xea\x41\x41\x40\xde\x5d\xae\x22\x23"
                      "\xb0\x03\x61\xa3\x96\x17\x7a\x9c\xb4\x10\xff\x61\xf2\x00\x15\xad", 32) == 0);
    /* empty payload SHA-256 */
    guest_run(&f, WPU_S1F_OP_SHA256, (const uint8_t *)"", 0, out, &out_len);
    CHECK(out_len == 32u && out[0] == 0xE3u && out[1] == 0xB0u);
}

static void test_no_drive_windows(void)
{
    /* Session invariant carried from PR #86: only DEVSEL reads drive. */
    CHECK(!wpu_a2pico2_slot1_should_drive(WPU_A2P2_WIN_DEVSEL, 0));
    CHECK(!wpu_a2pico2_slot1_should_drive(WPU_A2P2_WIN_IOSEL, 1));
    CHECK(!wpu_a2pico2_slot1_should_drive(WPU_A2P2_WIN_IOSEL, 0));
    CHECK(!wpu_a2pico2_slot1_should_drive(WPU_A2P2_WIN_IOSTROBE, 1));
    CHECK(!wpu_a2pico2_slot1_should_drive(WPU_A2P2_WIN_NONE, 1));
    CHECK(wpu_a2pico2_slot1_should_drive(WPU_A2P2_WIN_DEVSEL, 1));
    CHECK(wpu_a2pico2_slot1_window(0x100, 1) == WPU_A2P2_WIN_IOSEL);
    CHECK(wpu_a2pico2_slot1_window(0x800, 1) == WPU_A2P2_WIN_IOSTROBE);
}

static void test_busy_visible_and_locked(void)
{
    static wpu_a2pico2_slot1_fast_t f;
    static uint8_t payload[256];
    static uint8_t out[32];
    uint16_t out_len = 0;
    uint8_t expect[32];
    unsigned i;
    uint16_t staged_before;
    wpu_a2pico2_slot1_fast_reset(&f);
    for (i = 0; i < sizeof payload; i++)
        payload[i] = (uint8_t)(i * 7u + 3u);
    CHECK(uov_digest(payload, sizeof payload, expect, 32) == 0);
    wpu_a2pico2_slot1_fast_write(&f, WPU_S1F_REG_CTRL, WPU_S1F_CTRL_CLEAR);
    for (i = 0; i < sizeof payload; i++)
        wpu_a2pico2_slot1_fast_write(&f, WPU_S1F_REG_FIFO, payload[i]);
    wpu_a2pico2_slot1_fast_write(&f, WPU_S1F_REG_OP, WPU_S1F_OP_SHA256);
    wpu_a2pico2_slot1_fast_write(&f, WPU_S1F_REG_LENLO, (uint8_t)sizeof payload);
    wpu_a2pico2_slot1_fast_write(&f, WPU_S1F_REG_LENHI, (uint8_t)(sizeof payload >> 8));
    staged_before = f.in_staged;
    wpu_a2pico2_slot1_fast_write(&f, WPU_S1F_REG_CTRL, WPU_S1F_CTRL_START);
    /* BUSY readable immediately, DONE clear, no output published. */
    CHECK(wpu_a2pico2_slot1_fast_busy(&f));
    CHECK(wpu_a2pico2_slot1_fast_read(&f, WPU_S1F_REG_STATUS) == WPU_S1F_STATUS_BUSY);
    CHECK(wpu_a2pico2_slot1_fast_read(&f, WPU_S1F_REG_FIFO) == 0);
    CHECK(wpu_a2pico2_slot1_fast_read(&f, 0xEu) == 0);
    /* Partial slice: still BUSY, still served. */
    wpu_a2pico2_slot1_fast_step(&f, 32u);
    CHECK(wpu_a2pico2_slot1_fast_read(&f, WPU_S1F_REG_STATUS) == WPU_S1F_STATUS_BUSY);
    /* Writes while BUSY are ignored: input locked, op/len unchanged. */
    wpu_a2pico2_slot1_fast_write(&f, WPU_S1F_REG_FIFO, 0xFF);
    wpu_a2pico2_slot1_fast_write(&f, WPU_S1F_REG_OP, WPU_S1F_OP_CRC32);
    wpu_a2pico2_slot1_fast_write(&f, WPU_S1F_REG_LENLO, 1);
    wpu_a2pico2_slot1_fast_write(&f, WPU_S1F_REG_CTRL, WPU_S1F_CTRL_CLEAR);
    wpu_a2pico2_slot1_fast_write(&f, WPU_S1F_REG_CTRL, WPU_S1F_CTRL_START);
    CHECK(f.in_staged == staged_before);
    CHECK(f.op == WPU_S1F_OP_SHA256);
    CHECK(f.in_len == sizeof payload);
    CHECK(wpu_a2pico2_slot1_fast_busy(&f));
    /* Reset abort mid-job: BUSY/DONE cleared, nothing published. */
    wpu_a2pico2_slot1_fast_abort(&f);
    CHECK(!wpu_a2pico2_slot1_fast_busy(&f));
    CHECK(wpu_a2pico2_slot1_fast_read(&f, WPU_S1F_REG_STATUS) == 0);
    CHECK(f.in_staged == 0 && f.out_len == 0);
    /* Re-run to completion: digest matches the independent oracle. */
    guest_run(&f, WPU_S1F_OP_SHA256, payload, (uint16_t)sizeof payload,
              out, &out_len);
    CHECK(out_len == 32u);
    CHECK(memcmp(out, expect, 32) == 0);
}

int main(void)
{
    test_descriptors();
    test_busy_visible_and_locked();
    test_discovery_and_errors();
    test_payloads();
    test_no_drive_windows();
    printf("test_wpu_a2pico2_slot1_fast: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
