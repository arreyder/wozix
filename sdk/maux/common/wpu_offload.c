/* A2-1650: see wpu.h. Split for host testing: the software paths and
 * the env gate are pure C; register access is indirected through
 * wpu_reg_read/wpu_reg_write so the HOST test can back the window
 * with firmware/wpu-rp2350/wpu_mmio.c. The guest build defines them
 * here as volatile MMIO; a HOST build (-DWPU_HOST_TEST) must define
 * its own (the test does). */
#include <stdlib.h>
#include <string.h>

#include <kstat.h>
#include <wpu.h>

#ifndef WPU_HOST_TEST
static void *wpu_base;              /* default: none until proven */
void wpu_set_mmio_base(void *base) { wpu_base = base; }
void *wpu_mmio_base(void) { return wpu_base; }
uint8_t wpu_reg_read(unsigned reg)
{
    return *(volatile uint8_t *)((uint8_t *)wpu_base + reg);
}
void wpu_reg_write(unsigned reg, uint8_t val)
{
    *(volatile uint8_t *)((uint8_t *)wpu_base + reg) = val;
}
#endif

int maux_offload_enabled(void)
{
    const char *v = getenv("WOZIX_NO_OFFLOAD");
    if (v && v[0] == '1' && v[1] == '\0')
        return 0;
    v = getenv("WOZIX_OFFLOAD");
    if (v && v[0] == '0' && v[1] == '\0')
        return 0;
    return 1;
}

int maux_wpu_available(void)
{
    struct maux_kstat_hw hw;
    if (!maux_offload_enabled())
        return 0;
    if (maux_kstat_hw(&hw) != 0)
        return 0;                   /* ENOSYS etc: fall back */
    if (!wpu_mmio_base())
        return 0;
    if (maux_hw_has(&hw, MAUX_CAP_WPU))
        return 1;
    return maux_hw_slot_of(&hw, MAUX_HW_SLOT_WPU) >= 0;
}

/* --- software fallback (bit-identical to the firmware model) --- */

uint32_t wpu_mul32_sw(uint32_t a, uint32_t b) { return a * b; }

uint32_t wpu_udivmod32_sw(uint32_t a, uint32_t b, uint32_t *rem)
{
    if (b == 0) { *rem = a; return 0xFFFFFFFFu; }
    *rem = a % b;
    return a / b;
}

uint16_t wpu_crc16_update_sw(uint16_t crc, const uint8_t *buf, size_t len)
{
    size_t i; int bit;
    for (i = 0; i < len; ++i) {
        crc = (uint16_t)(crc ^ ((uint16_t)buf[i] << 8));
        for (bit = 0; bit < 8; ++bit)
            crc = (crc & 0x8000) ? (uint16_t)((crc << 1) ^ 0x1021)
                                 : (uint16_t)(crc << 1);
    }
    return crc;
}

uint32_t wpu_crc32_update_sw(uint32_t crc, const uint8_t *buf, size_t len)
{
    size_t i; int bit;
    for (i = 0; i < len; ++i) {
        crc ^= buf[i];
        for (bit = 0; bit < 8; ++bit)
            crc = (crc & 1) ? (crc >> 1) ^ 0xEDB88320UL : (crc >> 1);
    }
    return crc;
}

uint32_t wpu_crcposix_update_sw(uint32_t crc, const uint8_t *buf, size_t len)
{
    size_t i; int bit;
    for (i = 0; i < len; ++i) {
        crc ^= (uint32_t)buf[i] << 24;
        for (bit = 0; bit < 8; ++bit)
            crc = (crc & 0x80000000UL) ? (crc << 1) ^ 0x04C11DB7UL : (crc << 1);
    }
    return crc;
}

/* --- MMIO helpers (offsets mirror firmware/wpu-rp2350/wpu_mmio.h) --- */

#define WPU_R_ID       0x0
#define WPU_R_STATUS   0x1
#define WPU_R_CTRL     0x2
#define WPU_R_FEED     0x3
#define WPU_R_A0       0x4
#define WPU_R_B0       0x8
#define WPU_R_R0       0xC
#define WPU_ST_READY   0x80
#define WPU_CTL_START  0x80
#define WPU_OP_MUL     1
#define WPU_OP_DIVMOD  2
#define WPU_OP_CRC16_INIT 3
#define WPU_OP_CRC32_INIT 4
#define WPU_OP_CRC_FINAL  5
#define WPU_CRC_MIN_LEN 16

static void wr32(unsigned reg, uint32_t v)
{
    wpu_reg_write(reg,     (uint8_t)v);
    wpu_reg_write(reg + 1, (uint8_t)(v >> 8));
    wpu_reg_write(reg + 2, (uint8_t)(v >> 16));
    wpu_reg_write(reg + 3, (uint8_t)(v >> 24));
}

static uint32_t rd32(unsigned reg)
{
    return (uint32_t)wpu_reg_read(reg) |
           ((uint32_t)wpu_reg_read(reg + 1) << 8) |
           ((uint32_t)wpu_reg_read(reg + 2) << 16) |
           ((uint32_t)wpu_reg_read(reg + 3) << 24);
}

static void exec(unsigned op)
{
    unsigned spins = 0;
    wpu_reg_write(WPU_R_CTRL, (uint8_t)(WPU_CTL_START | op));
    while (!(wpu_reg_read(WPU_R_STATUS) & WPU_ST_READY) && ++spins < 60000)
        ;
}

static int math_wide(uint32_t a, uint32_t b)
{
    return (a > 0xFFFFu || b > 0xFFFFu);
}

uint32_t wpu_mul32(uint32_t a, uint32_t b)
{
    if (maux_wpu_available() && math_wide(a, b) &&
        wpu_reg_read(WPU_R_ID) == 0x57) {
        wr32(WPU_R_A0, a); wr32(WPU_R_B0, b);
        exec(WPU_OP_MUL);
        return rd32(WPU_R_R0);
    }
    return wpu_mul32_sw(a, b);
}

uint32_t wpu_udivmod32(uint32_t a, uint32_t b, uint32_t *rem)
{
    if (maux_wpu_available() && math_wide(a, b) &&
        wpu_reg_read(WPU_R_ID) == 0x57) {
        wr32(WPU_R_A0, a); wr32(WPU_R_B0, b);
        exec(WPU_OP_DIVMOD);
        *rem = rd32(WPU_R_B0);      /* remainder reuses B */
        return rd32(WPU_R_R0);
    }
    return wpu_udivmod32_sw(a, b, rem);
}

uint16_t wpu_crc16_update(uint16_t crc, const uint8_t *buf, size_t len)
{
    size_t i;
    if (maux_wpu_available() && len >= WPU_CRC_MIN_LEN &&
        wpu_reg_read(WPU_R_ID) == 0x57) {
        /* The window has one stream state: (re)seed it from the
         * caller's running crc by INIT + replay is impossible, so
         * MMIO is used only for a fresh stream (crc == init). A
         * mid-stream chunk continues in software -- identical
         * results, and Phase 3 callers stream from init. */
        if (crc == 0xFFFF) {
            exec(WPU_OP_CRC16_INIT);
            for (i = 0; i < len; ++i)
                wpu_reg_write(WPU_R_FEED, buf[i]);
            exec(WPU_OP_CRC_FINAL);
            return (uint16_t)rd32(WPU_R_R0);
        }
    }
    return wpu_crc16_update_sw(crc, buf, len);
}

uint32_t wpu_crc32_update(uint32_t crc, const uint8_t *buf, size_t len)
{
    size_t i;
    if (maux_wpu_available() && len >= WPU_CRC_MIN_LEN &&
        wpu_reg_read(WPU_R_ID) == 0x57) {
        if (crc == 0xFFFFFFFFu) {
            exec(WPU_OP_CRC32_INIT);
            for (i = 0; i < len; ++i)
                wpu_reg_write(WPU_R_FEED, buf[i]);
            exec(WPU_OP_CRC_FINAL);
            return rd32(WPU_R_R0) ^ 0xFFFFFFFFu;  /* un-finalize */
        }
    }
    return wpu_crc32_update_sw(crc, buf, len);
}

uint16_t wpu_crc16_final(uint16_t crc) { return crc; }
uint32_t wpu_crc32_final(uint32_t crc) { return crc ^ 0xFFFFFFFFu; }
