/* test_wpu_a2pico2_slot1_fast.c - A2-3627/A2-3630 armed Slot-1 fast plane.
 * HOST only, fake-pico window semantics: guest pushes payloads through
 * the $C096 FIFO port, sets OP/IN_LEN/START, drains digest bytes.
 * Core-1 bus service (read/write/poll) and Core-0 worker are stepped
 * explicitly to model the split-core generation handoff and abort races.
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

/* Drive one complete guest transaction through the split-core model. */
static void guest_run(wpu_a2pico2_slot1_fast_t *f, uint8_t op,
                      const uint8_t *payload, uint16_t len,
                      uint8_t *out, uint16_t *out_len)
{
    uint16_t i;
    unsigned guard = 0;
    uint8_t st;

    wpu_a2pico2_slot1_fast_write(f, WPU_S1F_REG_CTRL, WPU_S1F_CTRL_CLEAR);
    for (i = 0; i < len; i++)
        wpu_a2pico2_slot1_fast_write(f, WPU_S1F_REG_FIFO, payload[i]);
    wpu_a2pico2_slot1_fast_write(f, WPU_S1F_REG_OP, op);
    wpu_a2pico2_slot1_fast_write(f, WPU_S1F_REG_LENLO, (uint8_t)len);
    wpu_a2pico2_slot1_fast_write(f, WPU_S1F_REG_LENHI, (uint8_t)(len >> 8));
    wpu_a2pico2_slot1_fast_write(f, WPU_S1F_REG_CTRL, WPU_S1F_CTRL_START);
    /* A2-3628 FW-01: BUSY must be observable before completion. */
    st = wpu_a2pico2_slot1_fast_read(f, WPU_S1F_REG_STATUS);
    CHECK((st & WPU_S1F_STATUS_BUSY) != 0);
    CHECK((st & WPU_S1F_STATUS_DONE) == 0);
    while (guard++ < 100000u) {
        wpu_a2pico2_slot1_fast_poll(f);
        st = wpu_a2pico2_slot1_fast_read(f, WPU_S1F_REG_STATUS);
        if ((st & (WPU_S1F_STATUS_DONE | WPU_S1F_STATUS_ERR)) != 0)
            break;
        (void)wpu_a2pico2_slot1_fast_worker_step(f, 64u);
        wpu_a2pico2_slot1_fast_poll(f);
        st = wpu_a2pico2_slot1_fast_read(f, WPU_S1F_REG_STATUS);
        if ((st & (WPU_S1F_STATUS_DONE | WPU_S1F_STATUS_ERR)) != 0)
            break;
    }
    CHECK(guard < 100000u);
    st = wpu_a2pico2_slot1_fast_read(f, WPU_S1F_REG_STATUS);
    CHECK((st & WPU_S1F_STATUS_ERR) == 0);
    CHECK((st & WPU_S1F_STATUS_DONE) != 0);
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
    CHECK(wpu_a2pico2_slot1_fast_read(&f, 3) == WPU_S1F_CAPS_RUNTIME); /* A2-3971 */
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
    uint32_t resets_before;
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
    wpu_a2pico2_slot1_fast_write(&f, WPU_S1F_REG_CTRL, WPU_S1F_CTRL_START);
    /* BUSY readable immediately, DONE clear, no output published. */
    CHECK(wpu_a2pico2_slot1_fast_busy(&f));
    CHECK(wpu_a2pico2_slot1_fast_read(&f, WPU_S1F_REG_STATUS) == WPU_S1F_STATUS_BUSY);
    CHECK(wpu_a2pico2_slot1_fast_read(&f, WPU_S1F_REG_FIFO) == 0);
    CHECK(wpu_a2pico2_slot1_fast_read(&f, 0xEu) == 0);
    /* Partial Core-0 slice: still BUSY, still served on Core 1. */
    CHECK(wpu_a2pico2_slot1_fast_worker_step(&f, 32u) != 0);
    wpu_a2pico2_slot1_fast_poll(&f);
    CHECK(wpu_a2pico2_slot1_fast_read(&f, WPU_S1F_REG_STATUS) == WPU_S1F_STATUS_BUSY);
    /* Writes while BUSY are ignored: input locked, op/len unchanged. */
    wpu_a2pico2_slot1_fast_write(&f, WPU_S1F_REG_FIFO, 0xFF);
    wpu_a2pico2_slot1_fast_write(&f, WPU_S1F_REG_OP, WPU_S1F_OP_CRC32);
    wpu_a2pico2_slot1_fast_write(&f, WPU_S1F_REG_LENLO, 1);
    wpu_a2pico2_slot1_fast_write(&f, WPU_S1F_REG_CTRL, WPU_S1F_CTRL_CLEAR);
    wpu_a2pico2_slot1_fast_write(&f, WPU_S1F_REG_CTRL, WPU_S1F_CTRL_START);
    /* Accepted START consumed the staged input (FAST-01); BUSY writes
     * are ignored, so the count stays 0 until DONE. */
    CHECK(f.in_staged == 0);
    CHECK(f.op == WPU_S1F_OP_SHA256);
    CHECK(f.in_len == sizeof payload);
    CHECK(wpu_a2pico2_slot1_fast_busy(&f));
    /* Reset-IRQ abort mid-job: ISR only flags/generation; poll applies
     * in the publishing context, worker releases its bank, nothing is
     * published. */
    resets_before = f.resets;
    wpu_a2pico2_slot1_fast_irq_abort(&f);
    (void)wpu_a2pico2_slot1_fast_worker_step(&f, 64u);
    wpu_a2pico2_slot1_fast_poll(&f);
    CHECK(!wpu_a2pico2_slot1_fast_busy(&f));
    CHECK(wpu_a2pico2_slot1_fast_read(&f, WPU_S1F_REG_STATUS) == 0);
    CHECK(f.in_staged == 0 && f.out_len == 0 && f.result == 0);
    CHECK(f.resets == resets_before + 1u);
    /* Re-run to completion: digest matches the independent oracle. */
    guest_run(&f, WPU_S1F_OP_SHA256, payload, (uint16_t)sizeof payload,
              out, &out_len);
    CHECK(out_len == 32u);
    CHECK(memcmp(out, expect, 32) == 0);
}

/* A2-3630 IRQ-01: an abort injected after the last input byte has been
 * hashed (worker result ready) but before Core-1 publication must never
 * publish DONE/digest. */
static void test_abort_between_last_byte_and_publication(void)
{
    static wpu_a2pico2_slot1_fast_t f;
    static uint8_t payload[128];
    static uint8_t out[32];
    uint8_t expect[32];
    uint16_t out_len = 0;
    uint32_t resets_before;
    unsigned i;

    wpu_a2pico2_slot1_fast_reset(&f);
    for (i = 0; i < sizeof payload; i++)
        payload[i] = (uint8_t)(i * 13u + 5u);
    wpu_a2pico2_slot1_fast_write(&f, WPU_S1F_REG_CTRL, WPU_S1F_CTRL_CLEAR);
    for (i = 0; i < sizeof payload; i++)
        wpu_a2pico2_slot1_fast_write(&f, WPU_S1F_REG_FIFO, payload[i]);
    wpu_a2pico2_slot1_fast_write(&f, WPU_S1F_REG_OP, WPU_S1F_OP_SHA256);
    wpu_a2pico2_slot1_fast_write(&f, WPU_S1F_REG_LENLO, (uint8_t)sizeof payload);
    wpu_a2pico2_slot1_fast_write(&f, WPU_S1F_REG_LENHI, (uint8_t)(sizeof payload >> 8));
    wpu_a2pico2_slot1_fast_write(&f, WPU_S1F_REG_CTRL, WPU_S1F_CTRL_START);
    /* Worker consumes every byte and parks the result, but Core 1 has
     * not polled/published DONE yet. */
    CHECK(wpu_a2pico2_slot1_fast_worker_step(&f, (uint16_t)sizeof payload) != 0);
    CHECK(f.result_gen == f.generation);
    CHECK(wpu_a2pico2_slot1_fast_read(&f, WPU_S1F_REG_STATUS) ==
          WPU_S1F_STATUS_BUSY);
    CHECK(wpu_a2pico2_slot1_fast_read(&f, WPU_S1F_REG_FIFO) == 0);
    /* Abort lands between hashing and publication. */
    resets_before = f.resets;
    wpu_a2pico2_slot1_fast_irq_abort(&f);
    wpu_a2pico2_slot1_fast_poll(&f);
    CHECK(wpu_a2pico2_slot1_fast_read(&f, WPU_S1F_REG_STATUS) == 0);
    CHECK((wpu_a2pico2_slot1_fast_read(&f, WPU_S1F_REG_STATUS) &
           WPU_S1F_STATUS_DONE) == 0);
    CHECK(!wpu_a2pico2_slot1_fast_busy(&f));
    CHECK(f.out_len == 0 && f.result == 0 && f.in_staged == 0);
    CHECK(wpu_a2pico2_slot1_fast_read(&f, WPU_S1F_REG_FIFO) == 0);
    CHECK(f.resets == resets_before + 1u);
    /* And the bank/recovery path still works for a fresh job. Oracle
     * goes in its own buffer so the memcmp really compares (EVID-01). */
    guest_run(&f, WPU_S1F_OP_SHA256, payload, (uint16_t)sizeof payload,
              out, &out_len);
    CHECK(out_len == 32u);
    CHECK(uov_digest(payload, sizeof payload, expect, 32) == 0);
    CHECK(memcmp(out, expect, 32) == 0);
}

/* A2-3630 BUS-01: CTRL RESET must not memset in_buf and must not publish
 * a result for the aborted job. */
static void test_ctrl_reset_preserves_in_buf(void)
{
    static wpu_a2pico2_slot1_fast_t f;
    static uint8_t before[WPU_S1F_MAX_INPUT];
    static uint8_t payload[64];
    uint8_t bank;
    unsigned i;
    uint32_t resets_before;

    wpu_a2pico2_slot1_fast_reset(&f);
    for (i = 0; i < sizeof payload; i++)
        payload[i] = (uint8_t)(i * 3u + 1u);
    for (i = 0; i < sizeof payload; i++)
        wpu_a2pico2_slot1_fast_write(&f, WPU_S1F_REG_FIFO, payload[i]);
    bank = f.stage_bank;
    memcpy(before, f.in_buf[bank], sizeof before);
    f.in_buf[bank][WPU_S1F_MAX_INPUT - 1u] = 0xA5u;
    before[WPU_S1F_MAX_INPUT - 1u] = 0xA5u;
    wpu_a2pico2_slot1_fast_write(&f, WPU_S1F_REG_OP, WPU_S1F_OP_CRC32);
    wpu_a2pico2_slot1_fast_write(&f, WPU_S1F_REG_LENLO, (uint8_t)sizeof payload);
    wpu_a2pico2_slot1_fast_write(&f, WPU_S1F_REG_LENHI, 0);
    wpu_a2pico2_slot1_fast_write(&f, WPU_S1F_REG_CTRL, WPU_S1F_CTRL_START);
    CHECK(wpu_a2pico2_slot1_fast_worker_step(&f, 16u) != 0);
    resets_before = f.resets;
    wpu_a2pico2_slot1_fast_write(&f, WPU_S1F_REG_CTRL, WPU_S1F_CTRL_RESET);
    CHECK(wpu_a2pico2_slot1_fast_read(&f, WPU_S1F_REG_STATUS) == 0);
    CHECK(!wpu_a2pico2_slot1_fast_busy(&f));
    CHECK(f.in_staged == 0 && f.in_len == 0 && f.out_len == 0);
    CHECK(f.result == 0 && f.op == 0);
    CHECK(f.job_gen != 0 && f.job_gen != f.generation);
    CHECK(f.resets == resets_before + 1u);
    CHECK(memcmp(f.in_buf[bank], before, sizeof before) == 0);
    /* No late publication from the aborted worker; it acknowledges the
     * superseded generation so the bank can be reused. */
    (void)wpu_a2pico2_slot1_fast_worker_step(&f, 64u);
    wpu_a2pico2_slot1_fast_poll(&f);
    CHECK(f.worker_ack_gen == f.job_gen);
    CHECK(wpu_a2pico2_slot1_fast_read(&f, WPU_S1F_REG_STATUS) == 0);
    CHECK(f.out_len == 0 && f.result == 0);
}

/* Two-bank handoff: a fresh job staged and started after a reset must
 * wait for the old worker's bank release without corrupting either. */
static void test_two_bank_abort_recovery(void)
{
    static wpu_a2pico2_slot1_fast_t f;
    static uint8_t payload1[128];
    static uint8_t payload2[64];
    uint32_t crc2;
    uint16_t out_len = 0;
    uint8_t out[32];
    unsigned i;

    wpu_a2pico2_slot1_fast_reset(&f);
    for (i = 0; i < sizeof payload1; i++)
        payload1[i] = (uint8_t)(i + 0x11u);
    for (i = 0; i < sizeof payload2; i++)
        payload2[i] = (uint8_t)(i * 9u + 7u);
    crc2 = wpu_sw_crc32_update(0xFFFFFFFFu, payload2, sizeof payload2) ^
           0xFFFFFFFFu;
    /* Start job 1 and let the worker take part of it. */
    for (i = 0; i < sizeof payload1; i++)
        wpu_a2pico2_slot1_fast_write(&f, WPU_S1F_REG_FIFO, payload1[i]);
    wpu_a2pico2_slot1_fast_write(&f, WPU_S1F_REG_OP, WPU_S1F_OP_CRC32);
    wpu_a2pico2_slot1_fast_write(&f, WPU_S1F_REG_LENLO, (uint8_t)sizeof payload1);
    wpu_a2pico2_slot1_fast_write(&f, WPU_S1F_REG_LENHI, 0);
    wpu_a2pico2_slot1_fast_write(&f, WPU_S1F_REG_CTRL, WPU_S1F_CTRL_START);
    CHECK(wpu_a2pico2_slot1_fast_worker_step(&f, 64u) != 0);
    CHECK(f.w_active != 0);
    /* Abort job 1, stage/start job 2 into the other bank while the
     * worker still owns job 1's bank. */
    wpu_a2pico2_slot1_fast_write(&f, WPU_S1F_REG_CTRL, WPU_S1F_CTRL_RESET);
    for (i = 0; i < sizeof payload2; i++)
        wpu_a2pico2_slot1_fast_write(&f, WPU_S1F_REG_FIFO, payload2[i]);
    wpu_a2pico2_slot1_fast_write(&f, WPU_S1F_REG_OP, WPU_S1F_OP_CRC32);
    wpu_a2pico2_slot1_fast_write(&f, WPU_S1F_REG_LENLO, (uint8_t)sizeof payload2);
    wpu_a2pico2_slot1_fast_write(&f, WPU_S1F_REG_LENHI, 0);
    wpu_a2pico2_slot1_fast_write(&f, WPU_S1F_REG_CTRL, WPU_S1F_CTRL_START);
    CHECK(wpu_a2pico2_slot1_fast_busy(&f));
    for (i = 0; i < 100u; i++) {
        (void)wpu_a2pico2_slot1_fast_worker_step(&f, 64u);
        wpu_a2pico2_slot1_fast_poll(&f);
        if ((wpu_a2pico2_slot1_fast_read(&f, WPU_S1F_REG_STATUS) &
             WPU_S1F_STATUS_DONE) != 0)
            break;
    }
    CHECK((wpu_a2pico2_slot1_fast_read(&f, WPU_S1F_REG_STATUS) &
           WPU_S1F_STATUS_DONE) != 0);
    out_len = (uint16_t)(wpu_a2pico2_slot1_fast_read(&f, 0xEu) |
                         (wpu_a2pico2_slot1_fast_read(&f, 0xFu) << 8));
    CHECK(out_len == 4u);
    for (i = 0; i < out_len; i++)
        out[i] = wpu_a2pico2_slot1_fast_read(&f, WPU_S1F_REG_FIFO);
    CHECK(((uint32_t)out[0] | ((uint32_t)out[1] << 8) |
           ((uint32_t)out[2] << 16) | ((uint32_t)out[3] << 24)) == crc2);
}

/* Start/abort a job before Core 0 ever picks it up, then run two fresh
 * jobs so both banks are exercised: the superseded bank must not stay
 * permanently assigned/busy. */
static void test_superseded_before_worker_pickup(void)
{
    static wpu_a2pico2_slot1_fast_t f;
    static uint8_t payload[32];
    static uint8_t out[32];
    uint8_t expect[32];
    uint16_t out_len;
    unsigned i;

    wpu_a2pico2_slot1_fast_reset(&f);
    for (i = 0; i < sizeof payload; i++)
        payload[i] = (uint8_t)(i * 5u + 2u);
    for (i = 0; i < sizeof payload; i++)
        wpu_a2pico2_slot1_fast_write(&f, WPU_S1F_REG_FIFO, payload[i]);
    wpu_a2pico2_slot1_fast_write(&f, WPU_S1F_REG_OP, WPU_S1F_OP_SHA256);
    wpu_a2pico2_slot1_fast_write(&f, WPU_S1F_REG_LENLO, (uint8_t)sizeof payload);
    wpu_a2pico2_slot1_fast_write(&f, WPU_S1F_REG_LENHI, 0);
    wpu_a2pico2_slot1_fast_write(&f, WPU_S1F_REG_CTRL, WPU_S1F_CTRL_START);
    /* Worker has not started this job when CTRL RESET supersedes it. */
    CHECK(f.job_gen != 0 && !f.w_active);
    wpu_a2pico2_slot1_fast_write(&f, WPU_S1F_REG_CTRL, WPU_S1F_CTRL_RESET);
    /* Fresh job 2 (other bank), then wait for both ack and completion.
     * Oracle in its own buffer so the memcmps really compare (EVID-01). */
    CHECK(uov_digest(payload, sizeof payload, expect, 32) == 0);
    guest_run(&f, WPU_S1F_OP_SHA256, payload, (uint16_t)sizeof payload,
              out, &out_len);
    CHECK(out_len == 32u);
    CHECK(memcmp(out, expect, 32) == 0);
    /* Fresh job 3 reuses the superseded bank. */
    guest_run(&f, WPU_S1F_OP_SHA256, payload, (uint16_t)sizeof payload,
              out, &out_len);
    CHECK(out_len == 32u);
    CHECK(memcmp(out, expect, 32) == 0);
    /* The last accepted START consumed the staged input (FAST-01). */
    CHECK(f.in_staged == 0);
}

/* FAST-01 (A2-3631): an accepted START consumes the staged input.
 * Re-STARTing with nonzero IN_LEN and no restaging must fail
 * ERR_LENGTH (never hash the previous bank again), and FIFO bytes
 * appended without CLEAR must hash exactly the new bytes. */
static void test_restart_and_append_without_clear(void)
{
    static wpu_a2pico2_slot1_fast_t f;
    static uint8_t payload_a[32];
    static uint8_t payload_b[48];
    static uint8_t out[32];
    uint8_t expect[32];
    uint16_t out_len = 0;
    uint32_t crc_b;
    unsigned i, guard;

    wpu_a2pico2_slot1_fast_reset(&f);
    for (i = 0; i < sizeof payload_a; i++)
        payload_a[i] = (uint8_t)(i * 3u + 0x40u);
    for (i = 0; i < sizeof payload_b; i++)
        payload_b[i] = (uint8_t)(i * 7u + 0x21u);
    crc_b = wpu_sw_crc32_update(0xFFFFFFFFu, payload_b, sizeof payload_b) ^
            0xFFFFFFFFu;

    /* Job 1 completes normally (guest_run CLEARs first). */
    CHECK(uov_digest(payload_a, sizeof payload_a, expect, 32) == 0);
    guest_run(&f, WPU_S1F_OP_SHA256, payload_a, (uint16_t)sizeof payload_a,
              out, &out_len);
    CHECK(out_len == 32u);
    CHECK(memcmp(out, expect, 32) == 0);
    CHECK(f.in_staged == 0);

    /* Re-START without CLEAR or restaging: ERR_LENGTH, never DONE
     * with a digest of the wrong (previous/other) bank. */
    wpu_a2pico2_slot1_fast_write(&f, WPU_S1F_REG_OP, WPU_S1F_OP_CRC32);
    wpu_a2pico2_slot1_fast_write(&f, WPU_S1F_REG_CTRL, WPU_S1F_CTRL_START);
    CHECK((wpu_a2pico2_slot1_fast_read(&f, WPU_S1F_REG_STATUS) &
           (WPU_S1F_STATUS_ERR | WPU_S1F_STATUS_CODE_MASK)) ==
          (WPU_S1F_STATUS_ERR | WPU_S1F_ERR_LENGTH));

    /* Append without CLEAR: fresh payload at offset 0 of the other
     * bank; START publishes exactly CRC32(payload_b). */
    for (i = 0; i < sizeof payload_b; i++)
        wpu_a2pico2_slot1_fast_write(&f, WPU_S1F_REG_FIFO, payload_b[i]);
    wpu_a2pico2_slot1_fast_write(&f, WPU_S1F_REG_OP, WPU_S1F_OP_CRC32);
    wpu_a2pico2_slot1_fast_write(&f, WPU_S1F_REG_LENLO, (uint8_t)sizeof payload_b);
    wpu_a2pico2_slot1_fast_write(&f, WPU_S1F_REG_LENHI, 0);
    wpu_a2pico2_slot1_fast_write(&f, WPU_S1F_REG_CTRL, WPU_S1F_CTRL_START);
    CHECK(wpu_a2pico2_slot1_fast_busy(&f));
    for (guard = 0; guard < 100000u; guard++) {
        (void)wpu_a2pico2_slot1_fast_worker_step(&f, 64u);
        wpu_a2pico2_slot1_fast_poll(&f);
        if ((wpu_a2pico2_slot1_fast_read(&f, WPU_S1F_REG_STATUS) &
             (WPU_S1F_STATUS_DONE | WPU_S1F_STATUS_ERR)) != 0)
            break;
    }
    CHECK((wpu_a2pico2_slot1_fast_read(&f, WPU_S1F_REG_STATUS) &
           WPU_S1F_STATUS_DONE) != 0);
    CHECK(f.result == crc_b);
    out_len = (uint16_t)(wpu_a2pico2_slot1_fast_read(&f, 0xEu) |
                         (wpu_a2pico2_slot1_fast_read(&f, 0xFu) << 8));
    CHECK(out_len == 4u);
    for (i = 0; i < out_len; i++)
        out[i] = wpu_a2pico2_slot1_fast_read(&f, WPU_S1F_REG_FIFO);
    CHECK(((uint32_t)out[0] | ((uint32_t)out[1] << 8) |
           ((uint32_t)out[2] << 16) | ((uint32_t)out[3] << 24)) == crc_b);
    CHECK(f.in_staged == 0);
}

/* --- A2-3684 streaming SHA-256 / CRC-32 -------------------------------- */

/* Drive one streaming job (no CLEAR: staged input was consumed by
 * the previous accepted START, exactly as a guest would stage
 * chunks back-to-back). */
static void stream_job(wpu_a2pico2_slot1_fast_t *f, uint8_t op,
                       const uint8_t *chunk, uint16_t len,
                       uint8_t *out, uint16_t *out_len)
{
    uint16_t i;
    unsigned guard = 0;
    uint8_t st;

    for (i = 0; i < len; i++)
        wpu_a2pico2_slot1_fast_write(f, WPU_S1F_REG_FIFO, chunk[i]);
    wpu_a2pico2_slot1_fast_write(f, WPU_S1F_REG_OP, op);
    wpu_a2pico2_slot1_fast_write(f, WPU_S1F_REG_LENLO, (uint8_t)len);
    wpu_a2pico2_slot1_fast_write(f, WPU_S1F_REG_LENHI, (uint8_t)(len >> 8));
    wpu_a2pico2_slot1_fast_write(f, WPU_S1F_REG_CTRL, WPU_S1F_CTRL_START);
    st = wpu_a2pico2_slot1_fast_read(f, WPU_S1F_REG_STATUS);
    CHECK((st & WPU_S1F_STATUS_BUSY) != 0);
    while (guard++ < 100000u) {
        wpu_a2pico2_slot1_fast_poll(f);
        st = wpu_a2pico2_slot1_fast_read(f, WPU_S1F_REG_STATUS);
        if ((st & (WPU_S1F_STATUS_DONE | WPU_S1F_STATUS_ERR)) != 0)
            break;
        (void)wpu_a2pico2_slot1_fast_worker_step(f, 64u);
        wpu_a2pico2_slot1_fast_poll(f);
        st = wpu_a2pico2_slot1_fast_read(f, WPU_S1F_REG_STATUS);
        if ((st & (WPU_S1F_STATUS_DONE | WPU_S1F_STATUS_ERR)) != 0)
            break;
    }
    CHECK(guard < 100000u);
    st = wpu_a2pico2_slot1_fast_read(f, WPU_S1F_REG_STATUS);
    CHECK((st & WPU_S1F_STATUS_ERR) == 0);
    CHECK((st & WPU_S1F_STATUS_DONE) != 0);
    *out_len = (uint16_t)(wpu_a2pico2_slot1_fast_read(f, 0xEu) |
                 (wpu_a2pico2_slot1_fast_read(f, 0xFu) << 8));
    for (i = 0; i < *out_len; i++)
        out[i] = wpu_a2pico2_slot1_fast_read(f, WPU_S1F_REG_FIFO);
}

/* Stage + START expecting a synchronous ERR|code. */
static void stream_expect_err(wpu_a2pico2_slot1_fast_t *f, uint8_t op,
                              const uint8_t *chunk, uint16_t staged,
                              uint16_t in_len, uint8_t code)
{
    uint16_t i;
    for (i = 0; i < staged; i++)
        wpu_a2pico2_slot1_fast_write(f, WPU_S1F_REG_FIFO, chunk[i]);
    wpu_a2pico2_slot1_fast_write(f, WPU_S1F_REG_OP, op);
    wpu_a2pico2_slot1_fast_write(f, WPU_S1F_REG_LENLO, (uint8_t)in_len);
    wpu_a2pico2_slot1_fast_write(f, WPU_S1F_REG_LENHI, (uint8_t)(in_len >> 8));
    wpu_a2pico2_slot1_fast_write(f, WPU_S1F_REG_CTRL, WPU_S1F_CTRL_START);
    CHECK((wpu_a2pico2_slot1_fast_read(f, WPU_S1F_REG_STATUS) &
           (WPU_S1F_STATUS_ERR | WPU_S1F_STATUS_CODE_MASK)) ==
          (WPU_S1F_STATUS_ERR | code));
    CHECK(!wpu_a2pico2_slot1_fast_busy(f));
    /* Drop any staged-but-unstarted bytes for the next sequence. */
    wpu_a2pico2_slot1_fast_write(f, WPU_S1F_REG_CTRL, WPU_S1F_CTRL_CLEAR);
}

static const uint16_t stream_chunk_cycle[] = {1u, 7u, 63u, 64u, 65u, 512u, 4096u};

/* Stream `data[0..len)` through INIT, UPDATEs, FINAL with the chunk
 * cycle above; returns the final digest length via out_len. */
static void stream_sha(wpu_a2pico2_slot1_fast_t *f, const uint8_t *data,
                       size_t len, uint8_t *out, uint16_t *out_len)
{
    size_t off = 0;
    unsigned ci = 0;
    uint8_t scratch[32];
    uint16_t sl = 0;
    int first = 1;

    if (len == 0) {
        stream_job(f, WPU_S1F_OP_SHA256_INIT, data, 0, scratch, &sl);
        CHECK(sl == 0u);
        stream_job(f, WPU_S1F_OP_SHA256_FINAL, data, 0, out, out_len);
        return;
    }
    while (off < len) {
        size_t chunk = stream_chunk_cycle[ci++ % 7];
        int last;
        if (chunk > len - off)
            chunk = len - off;
        last = (off + chunk == len);
        if (first && last) {
            /* single-chunk stream: INIT absorbs it, FINAL(0) closes */
            stream_job(f, WPU_S1F_OP_SHA256_INIT, data + off, (uint16_t)chunk, scratch, &sl);
            CHECK(sl == 0u);
            stream_job(f, WPU_S1F_OP_SHA256_FINAL, data, 0, out, out_len);
        } else {
            stream_job(f, first ? WPU_S1F_OP_SHA256_INIT :
                                (last ? WPU_S1F_OP_SHA256_FINAL : WPU_S1F_OP_SHA256_UPDATE),
                       data + off, (uint16_t)chunk,
                       last ? out : scratch, last ? out_len : &sl);
            if (!last)
                CHECK(sl == 0u);
        }
        first = 0;
        off += chunk;
    }
}

static void stream_crc(wpu_a2pico2_slot1_fast_t *f, const uint8_t *data,
                       size_t len, uint8_t *out, uint16_t *out_len)
{
    size_t off = 0;
    unsigned ci = 0;
    uint8_t scratch[32];
    uint16_t sl = 0;
    int first = 1;

    if (len == 0) {
        stream_job(f, WPU_S1F_OP_CRC32_INIT, data, 0, scratch, &sl);
        CHECK(sl == 0u);
        stream_job(f, WPU_S1F_OP_CRC32_FINAL, data, 0, out, out_len);
        return;
    }
    while (off < len) {
        size_t chunk = stream_chunk_cycle[ci++ % 7];
        int last;
        if (chunk > len - off)
            chunk = len - off;
        last = (off + chunk == len);
        if (first && last) {
            /* single-chunk stream: INIT absorbs it, FINAL(0) closes */
            stream_job(f, WPU_S1F_OP_CRC32_INIT, data + off, (uint16_t)chunk, scratch, &sl);
            CHECK(sl == 0u);
            stream_job(f, WPU_S1F_OP_CRC32_FINAL, data, 0, out, out_len);
        } else {
            stream_job(f, first ? WPU_S1F_OP_CRC32_INIT :
                                (last ? WPU_S1F_OP_CRC32_FINAL : WPU_S1F_OP_CRC32_UPDATE),
                       data + off, (uint16_t)chunk,
                       last ? out : scratch, last ? out_len : &sl);
            if (!last)
                CHECK(sl == 0u);
        }
        first = 0;
        off += chunk;
    }
}

static void test_streaming_matrix(void)
{
    static wpu_a2pico2_slot1_fast_t f;
    static uint8_t payload[65536];
    static uint8_t out[32];
    static uint8_t expect[32];
    uint16_t out_len = 0;
    unsigned k;
    const unsigned lens[] = {0u, 1u, 55u, 56u, 63u, 64u, 65u,
                             4096u, 4097u, 16384u, 65536u};

    wpu_a2pico2_slot1_fast_reset(&f);
    CHECK(wpu_a2pico2_slot1_fast_read(&f, WPU_S1F_REG_CAPS) == WPU_S1F_CAPS_RUNTIME); /* A2-3971: runtime linked in this binary */
    for (k = 0; k < sizeof lens / sizeof lens[0]; k++) {
        unsigned len = lens[k];
        unsigned i;
        uint32_t expect_crc;
        for (i = 0; i < len; i++)
            payload[i] = (uint8_t)(i * 31u + len + (i >> 3));
        CHECK(uov_digest(payload, len, expect, 32) == 0);
        expect_crc = wpu_sw_crc32_update(0xFFFFFFFFu, payload, len) ^
                     0xFFFFFFFFu;
        /* arbitrary chunking: 1/7/63/64/65/512/4096 cycle */
        stream_sha(&f, payload, len, out, &out_len);
        CHECK(out_len == 32u);
        CHECK(memcmp(out, expect, 32) == 0);
        CHECK(f.result == ((uint32_t)expect[0] | ((uint32_t)expect[1] << 8) |
                           ((uint32_t)expect[2] << 16) |
                           ((uint32_t)expect[3] << 24)));
        stream_crc(&f, payload, len, out, &out_len);
        CHECK(out_len == 4u);
        CHECK(((uint32_t)out[0] | ((uint32_t)out[1] << 8) |
               ((uint32_t)out[2] << 16) | ((uint32_t)out[3] << 24)) == expect_crc);
        CHECK(f.result == expect_crc);
        /* single-chunk INIT+FINAL and INIT(0)+UPDATEs+FINAL(0) shapes */
        if (len > 0u && len <= 4096u) {
            stream_job(&f, WPU_S1F_OP_SHA256_INIT, payload, 0, out, &out_len);
            CHECK(out_len == 0u);
            stream_job(&f, WPU_S1F_OP_SHA256_UPDATE, payload,
                       (uint16_t)len, out, &out_len);
            CHECK(out_len == 0u);
            stream_job(&f, WPU_S1F_OP_SHA256_FINAL, payload, 0, out, &out_len);
            CHECK(out_len == 32u);
            CHECK(memcmp(out, expect, 32) == 0);
        }
    }
}

static void test_streaming_errors(void)
{
    static wpu_a2pico2_slot1_fast_t f;
    static uint8_t payload[128];
    static uint8_t out[32];
    uint8_t expect[32];
    uint16_t out_len = 0;
    unsigned i;

    wpu_a2pico2_slot1_fast_reset(&f);
    for (i = 0; i < sizeof payload; i++)
        payload[i] = (uint8_t)(i * 17u + 3u);
    CHECK(uov_digest(payload, sizeof payload, expect, 32) == 0);

    /* UPDATE/FINAL before INIT: ERR_NO_STREAM, both algorithms. */
    stream_expect_err(&f, WPU_S1F_OP_SHA256_UPDATE, payload, 4, 4,
                      WPU_S1F_ERR_NO_STREAM);
    stream_expect_err(&f, WPU_S1F_OP_SHA256_FINAL, payload, 4, 4,
                      WPU_S1F_ERR_NO_STREAM);
    stream_expect_err(&f, WPU_S1F_OP_CRC32_UPDATE, payload, 4, 4,
                      WPU_S1F_ERR_NO_STREAM);
    stream_expect_err(&f, WPU_S1F_OP_CRC32_FINAL, payload, 0, 0,
                      WPU_S1F_ERR_NO_STREAM);

    /* Cross-algorithm: SHA UPDATE during a CRC stream refuses and
     * the CRC stream still finalizes exactly. */
    stream_job(&f, WPU_S1F_OP_CRC32_INIT, payload, 16, out, &out_len);
    CHECK(out_len == 0u);
    stream_expect_err(&f, WPU_S1F_OP_SHA256_UPDATE, payload, 4, 4,
                      WPU_S1F_ERR_NO_STREAM);
    stream_job(&f, WPU_S1F_OP_CRC32_FINAL, payload + 16,
               (uint16_t)(sizeof payload - 16u), out, &out_len);
    CHECK(out_len == 4u);
    CHECK(f.result == (wpu_sw_crc32_update(0xFFFFFFFFu, payload,
                                            sizeof payload) ^ 0xFFFFFFFFu));

    /* Double FINAL: second FINAL has no stream. */
    stream_job(&f, WPU_S1F_OP_SHA256_INIT, payload, 8, out, &out_len);
    stream_job(&f, WPU_S1F_OP_SHA256_FINAL, payload + 8, 0, out, &out_len);
    CHECK(out_len == 32u);
    stream_expect_err(&f, WPU_S1F_OP_SHA256_FINAL, payload, 0, 0,
                      WPU_S1F_ERR_NO_STREAM);
    stream_expect_err(&f, WPU_S1F_OP_SHA256_UPDATE, payload, 2, 2,
                      WPU_S1F_ERR_NO_STREAM);

    /* Length discipline on streaming ops. */
    stream_expect_err(&f, WPU_S1F_OP_SHA256_INIT, payload, 3, 4,
                      WPU_S1F_ERR_LENGTH);
    stream_expect_err(&f, WPU_S1F_OP_CRC32_INIT, payload, 0, 4097,
                      WPU_S1F_ERR_TOO_BIG);
    /* unknown op still NO_OP */
    stream_expect_err(&f, 9, payload, 0, 0, WPU_S1F_ERR_NO_OP);
}

static void test_streaming_reset_abort(void)
{
    static wpu_a2pico2_slot1_fast_t f;
    static uint8_t payload[256];
    static uint8_t out[32];
    uint8_t expect[32];
    uint16_t out_len = 0;
    unsigned i, guard;

    wpu_a2pico2_slot1_fast_reset(&f);
    for (i = 0; i < sizeof payload; i++)
        payload[i] = (uint8_t)(i * 11u + 7u);
    CHECK(uov_digest(payload, sizeof payload, expect, 32) == 0);

    /* CTRL.RESET mid-stream: UPDATE must fail NO_STREAM, fresh
     * INIT..FINAL reproduces the exact digest. */
    stream_job(&f, WPU_S1F_OP_SHA256_INIT, payload, 64, out, &out_len);
    stream_job(&f, WPU_S1F_OP_SHA256_UPDATE, payload + 64, 64, out, &out_len);
    wpu_a2pico2_slot1_fast_write(&f, WPU_S1F_REG_CTRL, WPU_S1F_CTRL_RESET);
    stream_expect_err(&f, WPU_S1F_OP_SHA256_UPDATE, payload, 4, 4,
                      WPU_S1F_ERR_NO_STREAM);
    stream_sha(&f, payload, sizeof payload, out, &out_len);
    CHECK(out_len == 32u && memcmp(out, expect, 32) == 0);

    /* irq_abort during an in-flight UPDATE: worker may be partway
     * through the chunk; afterwards the stream is gone. */
    stream_job(&f, WPU_S1F_OP_SHA256_INIT, payload, 32, out, &out_len);
    for (i = 0; i < 128u; i++)
        wpu_a2pico2_slot1_fast_write(&f, WPU_S1F_REG_FIFO, payload[32u + i]);
    wpu_a2pico2_slot1_fast_write(&f, WPU_S1F_REG_OP, WPU_S1F_OP_SHA256_UPDATE);
    wpu_a2pico2_slot1_fast_write(&f, WPU_S1F_REG_LENLO, 128);
    wpu_a2pico2_slot1_fast_write(&f, WPU_S1F_REG_LENHI, 0);
    wpu_a2pico2_slot1_fast_write(&f, WPU_S1F_REG_CTRL, WPU_S1F_CTRL_START);
    CHECK(wpu_a2pico2_slot1_fast_worker_step(&f, 16u) != 0);
    wpu_a2pico2_slot1_fast_irq_abort(&f);
    for (guard = 0; guard < 1000u && wpu_a2pico2_slot1_fast_busy(&f); guard++) {
        (void)wpu_a2pico2_slot1_fast_worker_step(&f, 64u);
        wpu_a2pico2_slot1_fast_poll(&f);
    }
    CHECK(!wpu_a2pico2_slot1_fast_busy(&f));
    CHECK((wpu_a2pico2_slot1_fast_read(&f, WPU_S1F_REG_STATUS) &
           WPU_S1F_STATUS_DONE) == 0);
    stream_expect_err(&f, WPU_S1F_OP_SHA256_FINAL, payload, 0, 0,
                      WPU_S1F_ERR_NO_STREAM);
    stream_crc(&f, payload, sizeof payload, out, &out_len);
    CHECK(out_len == 4u);
    CHECK(f.result == (wpu_sw_crc32_update(0xFFFFFFFFu, payload,
                                            sizeof payload) ^ 0xFFFFFFFFu));

    /* irq_abort during FINAL: no digest is published. */
    stream_job(&f, WPU_S1F_OP_SHA256_INIT, payload, sizeof payload, out, &out_len);
    for (i = 0; i < 16u; i++)
        wpu_a2pico2_slot1_fast_write(&f, WPU_S1F_REG_FIFO, payload[i]);
    wpu_a2pico2_slot1_fast_write(&f, WPU_S1F_REG_OP, WPU_S1F_OP_SHA256_FINAL);
    wpu_a2pico2_slot1_fast_write(&f, WPU_S1F_REG_LENLO, 16);
    wpu_a2pico2_slot1_fast_write(&f, WPU_S1F_REG_LENHI, 0);
    wpu_a2pico2_slot1_fast_write(&f, WPU_S1F_REG_CTRL, WPU_S1F_CTRL_START);
    CHECK(wpu_a2pico2_slot1_fast_worker_step(&f, 4096u) != 0);
    wpu_a2pico2_slot1_fast_irq_abort(&f);
    wpu_a2pico2_slot1_fast_poll(&f);
    CHECK((wpu_a2pico2_slot1_fast_read(&f, WPU_S1F_REG_STATUS) &
           WPU_S1F_STATUS_DONE) == 0);
    CHECK(f.out_len == 0 && f.result == 0);
    stream_expect_err(&f, WPU_S1F_OP_SHA256_UPDATE, payload, 2, 2,
                      WPU_S1F_ERR_NO_STREAM);
}

static void test_streaming_oneshot_interleave(void)
{
    static wpu_a2pico2_slot1_fast_t f;
    static uint8_t payload[300];
    static uint8_t out[32];
    uint8_t expect[32];
    uint16_t out_len = 0;
    unsigned i;
    uint32_t expect_crc;

    wpu_a2pico2_slot1_fast_reset(&f);
    for (i = 0; i < sizeof payload; i++)
        payload[i] = (uint8_t)(i * 23u + 1u);
    CHECK(uov_digest(payload, sizeof payload, expect, 32) == 0);
    expect_crc = wpu_sw_crc32_update(0xFFFFFFFFu, payload, sizeof payload) ^
                 0xFFFFFFFFu;

    /* One-shot jobs between stream chunks (no CTRL.CLEAR anywhere
     * in this sequence) must not disturb either stream. */
    stream_job(&f, WPU_S1F_OP_SHA256_INIT, payload, 100, out, &out_len);
    guest_run(&f, WPU_S1F_OP_CRC32, payload, (uint16_t)sizeof payload,
              out, &out_len);
    CHECK(out_len == 4u && f.result == expect_crc);
    stream_job(&f, WPU_S1F_OP_SHA256_UPDATE, payload + 100, 100, out, &out_len);
    guest_run(&f, WPU_S1F_OP_SHA256, payload, (uint16_t)sizeof payload,
              out, &out_len);
    CHECK(out_len == 32u && memcmp(out, expect, 32) == 0);
    stream_job(&f, WPU_S1F_OP_SHA256_FINAL, payload + 200, 100, out, &out_len);
    CHECK(out_len == 32u && memcmp(out, expect, 32) == 0);

    /* Back-to-back CRC stream immediately, still no CLEAR. */
    stream_job(&f, WPU_S1F_OP_CRC32_INIT, payload, 0, out, &out_len);
    stream_job(&f, WPU_S1F_OP_CRC32_UPDATE, payload, 150, out, &out_len);
    stream_job(&f, WPU_S1F_OP_CRC32_FINAL, payload + 150, 150, out, &out_len);
    CHECK(out_len == 4u && f.result == expect_crc);

    /* INIT replaces an open stream of the other algorithm. */
    stream_job(&f, WPU_S1F_OP_SHA256_INIT, payload, 10, out, &out_len);
    stream_job(&f, WPU_S1F_OP_CRC32_INIT, payload, 10, out, &out_len);
    stream_expect_err(&f, WPU_S1F_OP_SHA256_UPDATE, payload, 2, 2,
                      WPU_S1F_ERR_NO_STREAM);
    stream_job(&f, WPU_S1F_OP_CRC32_FINAL, payload + 10, 0, out, &out_len);
    CHECK(out_len == 4u);
    CHECK(f.result == (wpu_sw_crc32_update(0xFFFFFFFFu, payload, 10) ^
                       0xFFFFFFFFu));
}

/* --- A2-3688 FW-STREAM-01: START while BUSY + fail-closed bad path --- */

static void drive_until_done(wpu_a2pico2_slot1_fast_t *f)
{
    unsigned guard = 0;
    uint8_t st = 0;
    while (guard++ < 100000u) {
        (void)wpu_a2pico2_slot1_fast_worker_step(f, 64u);
        wpu_a2pico2_slot1_fast_poll(f);
        st = wpu_a2pico2_slot1_fast_read(f, WPU_S1F_REG_STATUS);
        if ((st & (WPU_S1F_STATUS_DONE | WPU_S1F_STATUS_ERR)) != 0)
            break;
    }
    CHECK(guard < 100000u);
}

/* Stage bytes and START without driving (for BUSY-window pokes). */
static void guest_stage_start(wpu_a2pico2_slot1_fast_t *f, uint8_t op,
                              const uint8_t *chunk, uint16_t len)
{
    uint16_t i;
    for (i = 0; i < len; i++)
        wpu_a2pico2_slot1_fast_write(f, WPU_S1F_REG_FIFO, chunk[i]);
    wpu_a2pico2_slot1_fast_write(f, WPU_S1F_REG_OP, op);
    wpu_a2pico2_slot1_fast_write(f, WPU_S1F_REG_LENLO, (uint8_t)len);
    wpu_a2pico2_slot1_fast_write(f, WPU_S1F_REG_LENHI, (uint8_t)(len >> 8));
    wpu_a2pico2_slot1_fast_write(f, WPU_S1F_REG_CTRL, WPU_S1F_CTRL_START);
}

static void test_stream_start_while_busy(void)
{
    static wpu_a2pico2_slot1_fast_t f;
    static uint8_t payload[256];
    static uint8_t out[32];
    uint8_t expect_a[32], expect_full[32], expect_32[32];
    uint16_t out_len = 0;
    unsigned i;

    wpu_a2pico2_slot1_fast_reset(&f);
    for (i = 0; i < sizeof payload; i++)
        payload[i] = (uint8_t)(i * 13u + 5u);
    CHECK(uov_digest(payload, 32, expect_32, 32) == 0);
    CHECK(uov_digest(payload, sizeof payload, expect_full, 32) == 0);
    CHECK(uov_digest(payload, 128, expect_a, 32) == 0);

    /* (1) Before pickup: INIT(32) STARTed, then UPDATE/FINAL/one-shot
     * START attempts while BUSY must be ignored (fast_write gates
     * START on !computing): no chunk absorbed, no ERR, no DONE. The
     * INIT then finalizes to sha256(first 32 B) exactly. */
    guest_stage_start(&f, WPU_S1F_OP_SHA256_INIT, payload, 32);
    CHECK(wpu_a2pico2_slot1_fast_busy(&f));
    CHECK(wpu_a2pico2_slot1_fast_read(&f, WPU_S1F_REG_STATUS) ==
          WPU_S1F_STATUS_BUSY);
    guest_stage_start(&f, WPU_S1F_OP_SHA256_UPDATE, payload + 32, 64);
    CHECK(wpu_a2pico2_slot1_fast_read(&f, WPU_S1F_REG_STATUS) ==
          WPU_S1F_STATUS_BUSY);
    guest_stage_start(&f, WPU_S1F_OP_SHA256_FINAL, payload, 0);
    guest_stage_start(&f, WPU_S1F_OP_SHA256, payload, 64);
    CHECK(wpu_a2pico2_slot1_fast_read(&f, WPU_S1F_REG_STATUS) ==
          WPU_S1F_STATUS_BUSY);
    drive_until_done(&f);
    CHECK((wpu_a2pico2_slot1_fast_read(&f, WPU_S1F_REG_STATUS) &
           WPU_S1F_STATUS_DONE) != 0);
    stream_job(&f, WPU_S1F_OP_SHA256_FINAL, payload, 0, out, &out_len);
    CHECK(out_len == 32u && memcmp(out, expect_32, 32) == 0);

    /* (2) Mid-absorb (budget-16 steps): START attempts while the INIT
     * is partially absorbed are ignored; the stream then completes
     * exactly over all 256 bytes. */
    guest_stage_start(&f, WPU_S1F_OP_SHA256_INIT, payload, 128);
    CHECK(wpu_a2pico2_slot1_fast_worker_step(&f, 16u) != 0);
    CHECK(wpu_a2pico2_slot1_fast_busy(&f));
    guest_stage_start(&f, WPU_S1F_OP_SHA256_FINAL, payload, 0);
    guest_stage_start(&f, WPU_S1F_OP_CRC32, payload, 32);
    CHECK(wpu_a2pico2_slot1_fast_read(&f, WPU_S1F_REG_STATUS) ==
          WPU_S1F_STATUS_BUSY);
    drive_until_done(&f);
    stream_job(&f, WPU_S1F_OP_SHA256_UPDATE, payload + 128, 128, out, &out_len);
    CHECK(out_len == 0u);
    stream_job(&f, WPU_S1F_OP_SHA256_FINAL, payload, 0, out, &out_len);
    CHECK(out_len == 32u && memcmp(out, expect_full, 32) == 0);

    /* (3) One-shot START while a stream UPDATE is mid-absorb: ignored;
     * stream completes exact, one-shot works immediately after. */
    stream_job(&f, WPU_S1F_OP_SHA256_INIT, payload, 128, out, &out_len);
    guest_stage_start(&f, WPU_S1F_OP_SHA256_UPDATE, payload + 128, 128);
    CHECK(wpu_a2pico2_slot1_fast_worker_step(&f, 16u) != 0);
    guest_stage_start(&f, WPU_S1F_OP_CRC32, payload, 64);
    guest_stage_start(&f, WPU_S1F_OP_SHA256_FINAL, payload, 0);
    CHECK(wpu_a2pico2_slot1_fast_read(&f, WPU_S1F_REG_STATUS) ==
          WPU_S1F_STATUS_BUSY);
    drive_until_done(&f);
    stream_job(&f, WPU_S1F_OP_SHA256_FINAL, payload, 0, out, &out_len);
    CHECK(out_len == 32u && memcmp(out, expect_full, 32) == 0);
    guest_run(&f, WPU_S1F_OP_SHA256, payload, (uint16_t)sizeof payload,
              out, &out_len);
    CHECK(out_len == 32u && memcmp(out, expect_full, 32) == 0);
    (void)expect_a;
}

static void test_stream_bad_publishes_err(void)
{
    static wpu_a2pico2_slot1_fast_t f;
    static uint8_t payload[128];
    static uint8_t out[32];
    uint8_t expect[32];
    uint16_t out_len = 0;
    unsigned i;
    uint8_t st;

    wpu_a2pico2_slot1_fast_reset(&f);
    for (i = 0; i < sizeof payload; i++)
        payload[i] = (uint8_t)(i * 19u + 2u);
    CHECK(uov_digest(payload, sizeof payload, expect, 32) == 0);

    /* White-box: Core-0 SHA context lost under a live Core-1 shadow
     * (the FW-STREAM-01 lost-chunk shape). The UPDATE must publish
     * ERR_NO_STREAM — never a clean DONE with OUT_LEN=0 — and poll
     * must clear the shadow so the following FINAL also fails at
     * begin instead of reaching the worker. */
    stream_job(&f, WPU_S1F_OP_SHA256_INIT, payload, 32, out, &out_len);
    f.s_sha_active = 0; /* simulate lost Core-0 context */
    guest_stage_start(&f, WPU_S1F_OP_SHA256_UPDATE, payload + 32, 32);
    CHECK(wpu_a2pico2_slot1_fast_busy(&f)); /* shadow accepted it */
    drive_until_done(&f);
    st = wpu_a2pico2_slot1_fast_read(&f, WPU_S1F_REG_STATUS);
    CHECK(st == (WPU_S1F_STATUS_ERR | WPU_S1F_ERR_NO_STREAM));
    CHECK((st & WPU_S1F_STATUS_DONE) == 0);
    CHECK(f.out_len == 0 && f.result == 0);
    stream_expect_err(&f, WPU_S1F_OP_SHA256_FINAL, payload, 0, 0,
                      WPU_S1F_ERR_NO_STREAM);
    /* Recovery: a fresh stream is exact. */
    stream_sha(&f, payload, sizeof payload, out, &out_len);
    CHECK(out_len == 32u && memcmp(out, expect, 32) == 0);

    /* CRC FINAL with lost context: ERR_NO_STREAM, not DONE/empty. */
    stream_job(&f, WPU_S1F_OP_CRC32_INIT, payload, 16, out, &out_len);
    f.s_crc_active = 0;
    guest_stage_start(&f, WPU_S1F_OP_CRC32_FINAL, payload, 0);
    drive_until_done(&f);
    st = wpu_a2pico2_slot1_fast_read(&f, WPU_S1F_REG_STATUS);
    CHECK(st == (WPU_S1F_STATUS_ERR | WPU_S1F_ERR_NO_STREAM));
    CHECK((st & WPU_S1F_STATUS_DONE) == 0);
    stream_expect_err(&f, WPU_S1F_OP_CRC32_UPDATE, payload, 2, 2,
                      WPU_S1F_ERR_NO_STREAM);
}

int main(void)
{
    test_descriptors();
    test_busy_visible_and_locked();
    test_abort_between_last_byte_and_publication();
    test_ctrl_reset_preserves_in_buf();
    test_two_bank_abort_recovery();
    test_superseded_before_worker_pickup();
    test_restart_and_append_without_clear();
    test_discovery_and_errors();
    test_payloads();
    test_no_drive_windows();
    test_streaming_matrix();
    test_streaming_errors();
    test_streaming_reset_abort();
    test_streaming_oneshot_interleave();
    test_stream_start_while_busy();
    test_stream_bad_publishes_err();
    {   /* A2-3971: dynamic runtime Slice 1 suite (test_wpu_rt_fast.c). */
        extern int wpu_rt_fast_test_run(void);
        failures += wpu_rt_fast_test_run();
    }
    printf("test_wpu_a2pico2_slot1_fast: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
