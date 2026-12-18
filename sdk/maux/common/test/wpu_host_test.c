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

void wpu_set_mmio_base(void *base) { fake_base = base; }
void *wpu_mmio_base(void) { return fake_base; }
uint8_t wpu_reg_read(unsigned reg) { return wpu_mmio_read(&win, reg); }
void wpu_reg_write(unsigned reg, uint8_t val) { wpu_mmio_write(&win, reg, val); }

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

    printf("wpu_host_test: %d checks, %d fails\n", checks, fails);
    return fails != 0;
}
