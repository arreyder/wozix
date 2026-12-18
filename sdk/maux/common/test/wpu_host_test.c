/* Host unit tests for A2-1650 sdk/maux wpu_offload.c dispatch.
 *
 *   gcc -std=c99 -Wall -Wextra -Werror -DWPU_HOST_TEST \
 *       -I sdk/maux/include -I firmware/wpu-rp2350 \
 *       sdk/maux/common/wpu_offload.c sdk/maux/common/offload.c sdk/maux/common/hwcap.c \
 *       firmware/wpu-rp2350/wpu_mmio.c \
 *       sdk/maux/common/test/wpu_host_test.c -o /tmp/wpu_host_test
 *   (repeat with -fsanitize=address,undefined)
 *   scripts/test-wpu-host.sh runs both.
 *
 * The window is backed by the firmware model; the SYS_KSTAT gate is
 * stubbed (maux_kstat_hw below) so the test proves: cap bit admits
 * MMIO, env overrides force software, absent cap forces software,
 * small operands / short buffers stay software (break-even rule) --
 * and every route returns bit-identical results, div0 included. */
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <kstat.h>
#include <wpu.h>
#include "wpu_mmio.h"

static int checks, fails;
static void check(int cond, const char *what)
{
    ++checks;
    if (!cond) { ++fails; printf("FAIL: %s\n", what); }
}

/* --- host MMIO backing + KSTAT stub --- */
static wpu_mmio_t win;
static void *fake_base = &win;
static int hw_caps;                 /* stub SYS_KSTAT op-3 caps */

/* A2-1824 failure injection: after a CTRL write the fake can stop
 * asserting READY (timeout), return a wrong CTRL readback (stale), or
 * answer as a framed wpu_abi.h card (must never be written). */
static int g_fail_after_ctrl;
static int g_no_ready;
static int g_bad_ctrl;
static int g_framed;
static unsigned g_framed_writes;

void wpu_set_mmio_base(void *base) { fake_base = base; }
void *wpu_mmio_base(void) { return fake_base; }
uint8_t wpu_reg_read(unsigned reg)
{
    static const uint8_t framed[4] = {0x57u, 0x50u, 0x01u, 0x00u};
    if (g_framed)
        return reg < 4u ? framed[reg] : 0x00u;
    if (g_no_ready && reg == 1u)
        return 0x00u;
    if (g_bad_ctrl && reg == 2u)
        return 0x00u;
    return wpu_mmio_read(&win, reg);
}
void wpu_reg_write(unsigned reg, uint8_t val)
{
    if (g_framed) {
        g_framed_writes++;
        return;
    }
    wpu_mmio_write(&win, reg, val);
    if (g_fail_after_ctrl && reg == 2u)
        g_no_ready = 1;
}

int maux_kstat_hw(struct maux_kstat_hw *out)
{
    memset(out, 0, sizeof *out);
    out->ver = MAUX_HW_VER;
    out->caps = (unsigned char)hw_caps;
    return 0;
}

int main(void)
{
    static const uint8_t msg[] = "12345678901234567890";    /* 20 bytes */
    uint8_t big[512];
    uint32_t rem, exp_rem, i;
    for (i = 0; i < sizeof big; ++i) big[i] = (uint8_t)(i * 37 + 11);
    wpu_mmio_reset(&win);

    /* env gate */
    unsetenv("WOZIX_NO_OFFLOAD"); unsetenv("WOZIX_OFFLOAD");
    check(maux_offload_enabled() == 1, "offload on by default");
    setenv("WOZIX_NO_OFFLOAD", "1", 1);
    check(maux_offload_enabled() == 0, "WOZIX_NO_OFFLOAD=1 disables");
    unsetenv("WOZIX_NO_OFFLOAD");
    setenv("WOZIX_OFFLOAD", "0", 1);
    check(maux_offload_enabled() == 0, "WOZIX_OFFLOAD=0 disables");
    setenv("WOZIX_OFFLOAD", "1", 1);
    check(maux_offload_enabled() == 1, "WOZIX_OFFLOAD=1 keeps on");
    unsetenv("WOZIX_OFFLOAD");

    /* capability gate */
    hw_caps = 0;
    check(maux_wpu_available() == 0, "no cap bit -> unavailable");
    hw_caps = MAUX_CAP_WPU;
    check(maux_wpu_available() == 1, "cap bit -> available");
    setenv("WOZIX_NO_OFFLOAD", "1", 1);
    check(maux_wpu_available() == 0, "env override beats cap bit");
    unsetenv("WOZIX_NO_OFFLOAD");

    /* math: MMIO route (wide) and SW route (small / no cap) agree */
    check(wpu_mul32(0xFFFFFFFFu, 0xFFFFFFFFu) ==
          wpu_mul32_sw(0xFFFFFFFFu, 0xFFFFFFFFu), "mul max == sw");
    check(wpu_mul32(3, 4) == 12u, "mul small == 12");
    check(wpu_udivmod32(0xFFFFFFFFu, 0x12345u, &rem) ==
          wpu_udivmod32_sw(0xFFFFFFFFu, 0x12345u, &exp_rem) && rem == exp_rem,
          "divmod wide == sw");
    check(wpu_udivmod32(100, 7, &rem) == 14u && rem == 2u, "divmod small");
    check(wpu_udivmod32(0xFFFFFFFFu, 0, &rem) == 0xFFFFFFFFu &&
          rem == 0xFFFFFFFFu, "div0 contract");
    hw_caps = 0;
    check(wpu_mul32(0xFFFFFFFFu, 3) == wpu_mul32_sw(0xFFFFFFFFu, 3),
          "no-cap mul falls back");
    hw_caps = MAUX_CAP_WPU;

    /* CRC: fresh-stream MMIO (>=16B), then SW continuation, equals sw */
    { uint32_t crc = wpu_crc32_update(0xFFFFFFFFu, msg, sizeof msg - 1);
      uint32_t sw = wpu_crc32_update_sw(0xFFFFFFFFu, msg, sizeof msg - 1);
      check(crc == sw, "crc32 20B mmio == sw");
      check(wpu_crc32_final(crc) == wpu_crc32_final(sw), "crc32 final == sw");
      crc = wpu_crc32_update(crc, msg, 5);      /* short: SW continues */
      sw = wpu_crc32_update_sw(sw, msg, 5);
      check(crc == sw, "crc32 chunked continuation == sw"); }
    { uint16_t crc = wpu_crc16_update(0xFFFF, big, sizeof big);
      uint16_t sw = wpu_sw_crc16_update(0xFFFF, big, sizeof big);
      check(crc == sw, "crc16 512B mmio == sw"); }
    check(wpu_crc32_update(0xFFFFFFFFu, (const uint8_t *)"123456789", 9) ==
          wpu_crc32_update_sw(0xFFFFFFFFu, (const uint8_t *)"123456789", 9),
          "crc32 short buffer == sw");

    /* --- A2-1824: explicit status, fail-safe fallback, serialization --- */
    {
        uint32_t v = 0, vq = 0;
        uint16_t v16 = 0;

        /* Normal MMIO routes report OK and match software. */
        wpu_mmio_reset(&win);
        g_fail_after_ctrl = g_no_ready = g_bad_ctrl = g_framed = 0;
        check(wpu_mul32_st(0xFFFFFFFFu, 0xFFFFFFFFu, &v) == WPU_OFFLOAD_OK &&
              v == wpu_mul32_sw(0xFFFFFFFFu, 0xFFFFFFFFu),
              "mul_st OK == sw");
        check(wpu_udivmod32_st(0xFFFFFFFFu, 0x12345u, &vq, &rem) == WPU_OFFLOAD_OK &&
              vq == wpu_udivmod32_sw(0xFFFFFFFFu, 0x12345u, &exp_rem) &&
              rem == exp_rem, "divmod_st OK == sw");
        check(wpu_crc32_update_st(0xFFFFFFFFu, big, sizeof big, &v) == WPU_OFFLOAD_OK &&
              v == wpu_crc32_update_sw(0xFFFFFFFFu, big, sizeof big),
              "crc32_st OK == sw");
        check(wpu_crc16_update_st(0xFFFFu, big, sizeof big, &v16) == WPU_OFFLOAD_OK &&
              v16 == wpu_sw_crc16_update(0xFFFFu, big, sizeof big),
              "crc16_st OK == sw");
        /* Small operands / short buffers stay on the software route. */
        check(wpu_mul32_st(3, 4, &v) == WPU_OFFLOAD_SW && v == 12u,
              "mul_st small -> SW");
        check(wpu_crc16_update_st(0xFFFFu, msg, 5, &v16) == WPU_OFFLOAD_SW,
              "crc16_st short -> SW");

        /* Timeout: READY never comes after CTRL; result is software. */
        wpu_mmio_reset(&win);
        g_fail_after_ctrl = 1;
        v = 0;
        check(wpu_mul32_st(0x10001u, 0x10003u, &v) == WPU_OFFLOAD_TIMEOUT &&
              v == wpu_mul32_sw(0x10001u, 0x10003u),
              "mul_st timeout -> SW result");
        g_fail_after_ctrl = 0;
        g_no_ready = 0;
        wpu_mmio_reset(&win);
        check(wpu_mul32_st(0x10001u, 0x10003u, &v) == WPU_OFFLOAD_OK,
              "recover after timeout");

        /* Stale: CTRL readback never matches; result is software. */
        wpu_mmio_reset(&win);
        g_bad_ctrl = 1;
        check(wpu_mul32_st(0x10001u, 0x10003u, &v) == WPU_OFFLOAD_STALE &&
              v == wpu_mul32_sw(0x10001u, 0x10003u),
              "mul_st stale -> SW result");
        g_bad_ctrl = 0;
        wpu_mmio_reset(&win);
        check(wpu_mul32_st(0x10001u, 0x10003u, &v) == WPU_OFFLOAD_OK,
              "recover after stale");

        /* Contention: the transaction gate serializes. */
        {
            int rc1 = (int)wpu_offload_txn_begin();
            int rc2 = (int)wpu_offload_txn_begin();
            uint32_t sw = wpu_udivmod32_sw(0xFFFFFFFFu, 7u, &exp_rem);
            check(rc1 == WPU_OFFLOAD_OK && rc2 == WPU_OFFLOAD_CONTENTION,
                  "txn begin contention");
            vq = 0; rem = 0;
            check(wpu_udivmod32_st(0xFFFFFFFFu, 7u, &vq, &rem) == WPU_OFFLOAD_CONTENTION &&
                  vq == sw && rem == exp_rem,
                  "contended call -> SW result");
            wpu_offload_txn_end();
            check(wpu_udivmod32_st(0xFFFFFFFFu, 7u, &vq, &rem) == WPU_OFFLOAD_OK &&
                  vq == sw, "txn release -> OK");
        }

        /* Framed (wpu_abi.h) card: never written, always software. */
        g_framed = 1;
        g_framed_writes = 0;
        check(wpu_mul32_st(0x10001u, 0x10003u, &v) == WPU_OFFLOAD_NOT_MMIO &&
              v == wpu_mul32_sw(0x10001u, 0x10003u),
              "framed -> NOT_MMIO + SW result");
        check(wpu_crc32_update_st(0xFFFFFFFFu, big, sizeof big, &v) ==
              WPU_OFFLOAD_NOT_MMIO, "framed crc -> NOT_MMIO");
        check(g_framed_writes == 0, "framed card received no writes");
        g_framed = 0;

        /* No MMIO base: software, no window traffic. */
        wpu_set_mmio_base(NULL);
        check(wpu_mul32_st(0x10001u, 0x10003u, &v) == WPU_OFFLOAD_SW,
              "no base -> SW");
        wpu_set_mmio_base(&win);
    }

    printf("wpu_host_test: %d checks, %d fails\n", checks, fails);
    return fails != 0;
}
