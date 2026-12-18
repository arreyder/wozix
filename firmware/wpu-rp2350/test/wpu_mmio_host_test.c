/* HOST test for the A2-1650 wpu-rp2350 $C0nX MMIO model.
 *
 *   gcc -std=c99 -Wall -Wextra -Werror -I firmware/wpu-rp2350 \
 *       firmware/wpu-rp2350/wpu_mmio.c \
 *       firmware/wpu-rp2350/test/wpu_mmio_host_test.c -o /tmp/wpu_test
 *   gcc -fsanitize=address,undefined ... (same files)
 *
 * Proves MMIO == software reference bit-for-bit: mul/divmod edge cases
 * (0, max uint32, div-by-zero), streaming CRC16/CRC32 across chunked
 * feeds (multi-block), and the register contract (ID, READY, ERR,
 * remainder reuse of B). */
#include <stdio.h>
#include <string.h>
#include "wpu_mmio.h"

static int checks, fails;
static void check(int cond, const char *what)
{
    ++checks;
    if (!cond) { ++fails; printf("FAIL: %s\n", what); }
}

static uint32_t rd32(const wpu_mmio_t *m, unsigned reg)
{
    return (uint32_t)wpu_mmio_read(m, reg) |
           ((uint32_t)wpu_mmio_read(m, reg + 1) << 8) |
           ((uint32_t)wpu_mmio_read(m, reg + 2) << 16) |
           ((uint32_t)wpu_mmio_read(m, reg + 3) << 24);
}

static void wr32(wpu_mmio_t *m, unsigned reg, uint32_t v)
{
    wpu_mmio_write(m, reg,     (uint8_t)v);
    wpu_mmio_write(m, reg + 1, (uint8_t)(v >> 8));
    wpu_mmio_write(m, reg + 2, (uint8_t)(v >> 16));
    wpu_mmio_write(m, reg + 3, (uint8_t)(v >> 24));
}

static uint32_t mmio_mul(wpu_mmio_t *m, uint32_t a, uint32_t b)
{
    wr32(m, WPU_MMIO_REG_A0, a); wr32(m, WPU_MMIO_REG_B0, b);
    wpu_mmio_write(m, WPU_MMIO_REG_CTRL, WPU_CTRL_START | WPU_OP_MUL);
    return rd32(m, WPU_MMIO_REG_R0);
}

static uint32_t mmio_divmod(wpu_mmio_t *m, uint32_t a, uint32_t b, uint32_t *rem)
{
    wr32(m, WPU_MMIO_REG_A0, a); wr32(m, WPU_MMIO_REG_B0, b);
    wpu_mmio_write(m, WPU_MMIO_REG_CTRL, WPU_CTRL_START | WPU_OP_DIVMOD);
    *rem = rd32(m, WPU_MMIO_REG_B0);
    return rd32(m, WPU_MMIO_REG_R0);
}

static uint32_t mmio_crc32(const uint8_t *buf, unsigned len, const unsigned *chunks, unsigned nch)
{
    wpu_mmio_t m; unsigned off = 0, i, j;
    (void)len;
    wpu_mmio_reset(&m);
    wpu_mmio_write(&m, WPU_MMIO_REG_CTRL, WPU_CTRL_START | WPU_OP_CRC32_INIT);
    for (i = 0; i < nch; ++i)
        for (j = 0; j < chunks[i]; ++j)
            wpu_mmio_write(&m, WPU_MMIO_REG_FEED, buf[off++]);
    wpu_mmio_write(&m, WPU_MMIO_REG_CTRL, WPU_CTRL_START | WPU_OP_CRC_FINAL);
    return rd32(&m, WPU_MMIO_REG_R0);
}

static uint32_t mmio_crc16(const uint8_t *buf, unsigned len, const unsigned *chunks, unsigned nch)
{
    wpu_mmio_t m; unsigned off = 0, i, j;
    wpu_mmio_reset(&m);
    wpu_mmio_write(&m, WPU_MMIO_REG_CTRL, WPU_CTRL_START | WPU_OP_CRC16_INIT);
    for (i = 0; i < nch; ++i)
        for (j = 0; j < chunks[i]; ++j)
            wpu_mmio_write(&m, WPU_MMIO_REG_FEED, buf[off++]);
    (void)len;
    wpu_mmio_write(&m, WPU_MMIO_REG_CTRL, WPU_CTRL_START | WPU_OP_CRC_FINAL);
    return rd32(&m, WPU_MMIO_REG_R0);
}

int main(void)
{
    static const uint32_t cases[][2] = {
        {0, 0}, {0, 5}, {5, 0}, {1, 1}, {0xFFFF, 0xFFFF},
        {0xFFFFFFFFu, 0xFFFFFFFFu}, {0xFFFFFFFFu, 2}, {123456789u, 987654321u},
        {0x80000000u, 3}, {65535, 65537}, {0xDEADBEEFu, 0x12345u},
    };
    static const uint8_t msg[] = "123456789";
    static const uint8_t big[512] = {0};
    unsigned i;
    wpu_mmio_t m;
    uint32_t rem, exp_rem;

    wpu_mmio_reset(&m);
    check(wpu_mmio_read(&m, WPU_MMIO_REG_ID) == WPU_ID_VALUE, "ID reads 'W'");
    check(wpu_mmio_read(&m, WPU_MMIO_REG_STATUS) & WPU_STATUS_READY, "READY after reset");
    wpu_mmio_write(&m, WPU_MMIO_REG_ID, 0x00);
    check(wpu_mmio_read(&m, WPU_MMIO_REG_ID) == WPU_ID_VALUE, "ID is read-only");
    check(wpu_mmio_read(&m, 99) == 0, "out-of-window read is 0");
    wpu_mmio_write(&m, 99, 0xFF);   /* must be a harmless no-op */

    for (i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        char what[64];
        snprintf(what, sizeof what, "mul %u x %u", cases[i][0], cases[i][1]);
        check(mmio_mul(&m, cases[i][0], cases[i][1]) ==
              wpu_sw_mul32(cases[i][0], cases[i][1]), what);
        snprintf(what, sizeof what, "divmod %u / %u", cases[i][0], cases[i][1]);
        check(mmio_divmod(&m, cases[i][0], cases[i][1], &rem) ==
              wpu_sw_divmod32(cases[i][0], cases[i][1], &exp_rem) &&
              rem == exp_rem, what);
    }

    /* div-by-zero contract: q=0xFFFFFFFF, r=a, ERR set; next op clears ERR */
    check(mmio_divmod(&m, 42, 0, &rem) == 0xFFFFFFFFu && rem == 42, "div0 q/r");
    check(wpu_mmio_read(&m, WPU_MMIO_REG_STATUS) & WPU_STATUS_ERR, "div0 ERR set");
    (void)mmio_mul(&m, 2, 3);
    check(!(wpu_mmio_read(&m, WPU_MMIO_REG_STATUS) & WPU_STATUS_ERR), "ERR cleared by mul");

    /* CRC32 of "123456789" is the canonical 0xCBF43926; CRC16-CCITT
     * (init FFFF) of the same string is 0x29B1. Chunked feeds must
     * equal one-shot feeds (streaming / multi-block). */
    { static const unsigned one[] = {9}, split[] = {1, 2, 3, 3};
      check(mmio_crc32(msg, 9, one, 1) == 0xCBF43926u, "crc32 canonical");
      check(mmio_crc32(msg, 9, split, 4) == 0xCBF43926u, "crc32 chunked == one-shot");
      check(mmio_crc16(msg, 9, one, 1) == 0x29B1u, "crc16 canonical");
      check(mmio_crc16(msg, 9, split, 4) == 0x29B1u, "crc16 chunked == one-shot"); }

    /* 512 zero bytes in 64-byte blocks == software, both engines. */
    { unsigned chunks[8]; uint32_t s32; uint16_t s16; unsigned k;
      for (k = 0; k < 8; ++k) chunks[k] = 64;
      s32 = wpu_sw_crc32_update(0xFFFFFFFFu, big, 512) ^ 0xFFFFFFFFu;
      s16 = wpu_sw_crc16_update(0xFFFF, big, 512);
      check(mmio_crc32(big, 512, chunks, 8) == s32, "crc32 512B blocks == sw");
      check(mmio_crc16(big, 512, chunks, 8) == s16, "crc16 512B blocks == sw");
      check(mmio_crc32(big, 0, chunks, 0) == 0u, "crc32 empty == 0"); }

    /* A2-1653 POSIX cksum CRC (MSB-first, length fold, complement):
     * canonical values from upstream cksum.s (verified vs BSD cksum). */
    { static const struct { const uint8_t *s; unsigned len; uint32_t want; } pv[] = {
          {(const uint8_t *)"", 0, 4294967295u},
          {(const uint8_t *)"a", 1, 1220704766u},
          {(const uint8_t *)"abc", 3, 1219131554u},
          {(const uint8_t *)"123456789", 9, 930766865u} };
      unsigned k;
      for (k = 0; k < sizeof pv / sizeof pv[0]; ++k) {
          wpu_mmio_t pm; uint32_t len = pv[k].len, crc;
          wpu_mmio_reset(&pm);
          wpu_mmio_write(&pm, WPU_MMIO_REG_CTRL, WPU_CTRL_START | WPU_OP_CRC32_POSIX_INIT);
          { unsigned j; for (j = 0; j < pv[k].len; ++j)
                wpu_mmio_write(&pm, WPU_MMIO_REG_FEED, pv[k].s[j]); }
          while (len) { wpu_mmio_write(&pm, WPU_MMIO_REG_FEED, (uint8_t)len); len >>= 8; }
          wpu_mmio_write(&pm, WPU_MMIO_REG_CTRL, WPU_CTRL_START | WPU_OP_CRC_FINAL);
          crc = rd32(&pm, WPU_MMIO_REG_R0);
          check(crc == pv[k].want, "posix cksum canonical");
          crc = wpu_sw_crcposix_update(0, pv[k].s, pv[k].len);
          { uint32_t l2 = pv[k].len; while (l2) { uint8_t b = (uint8_t)l2;
                crc = wpu_sw_crcposix_update(crc, &b, 1); l2 >>= 8; } }
          check(~crc == pv[k].want, "posix sw canonical");
      } }

    printf("wpu_mmio_host_test: %d checks, %d fails\n", checks, fails);
    return fails != 0;
}
