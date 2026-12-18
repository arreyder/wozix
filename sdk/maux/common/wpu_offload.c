/* A2-1650: see wpu.h. Split for host testing: the software paths and
 * the env gate are pure C; register access is indirected through
 * wpu_reg_read/wpu_reg_write so the HOST test can back the window
 * with firmware/wpu-rp2350/wpu_mmio.c. The guest build defines them
 * here as volatile MMIO; a HOST build (-DWPU_HOST_TEST) must define
 * its own (the test does).
 *
 * A2-1824 (GH16): every MMIO transaction now goes through
 * wpu_profile.h -- a read-only probe selects the MMIO_V1 profile (a
 * framed wpu_abi.h card is refused, never written) -- and returns an
 * explicit wpu_offload_status_t: OK, or TIMEOUT/STALE/CONTENTION/
 * NOT_MMIO with the software result as the fallback.  A failed or
 * aborted hardware transaction never leaves partial state behind: the
 * CRC path recomputes from the caller's crc in software. */
#include <stdlib.h>
#include <string.h>

#include <kstat.h>
#include <wpu.h>
#include <wpu_profile.h>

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

/* A2-1658: maux_offload_enabled() lives in offload.c (A2-1645) only --
 * the fold had two definitions of the one global switch. */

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

/* --- MMIO transaction core (offsets via wpu_profile.h) --- */

#define WPU_OP_MUL     1
#define WPU_OP_DIVMOD  2
#define WPU_OP_CRC16_INIT 3
#define WPU_OP_CRC32_INIT 4
#define WPU_OP_CRC_FINAL  5
#define WPU_CRC_MIN_LEN 16
#define WPU_MMIO_MAX_SPINS 60000u

static int s_txn_open;                  /* one owner of the window */

static uint8_t offload_rd(void *ctx, unsigned off)
{
    (void)ctx;
    return wpu_reg_read(off);
}

static void offload_wr(void *ctx, unsigned off, uint8_t val)
{
    (void)ctx;
    wpu_reg_write(off, val);
}

/* Probe (read-only) and take the transaction gate.  Returns 1 with the
 * gate held, or 0 with *why set and nothing touched. */
static int mmio_begin(wpu_profile_dev_t *dev, wpu_offload_status_t *why)
{
    if (!maux_wpu_available() || !wpu_mmio_base()) {
        *why = WPU_OFFLOAD_SW;
        return 0;
    }
    if (s_txn_open) {
        *why = WPU_OFFLOAD_CONTENTION;
        return 0;
    }
    if (wpu_profile_bind(dev, offload_rd, offload_wr, NULL) != 0 ||
        dev->profile != WPU_PROFILE_MMIO_V1) {
        *why = WPU_OFFLOAD_NOT_MMIO;   /* framed/unknown: never written */
        return 0;
    }
    s_txn_open = 1;
    *why = WPU_OFFLOAD_OK;
    return 1;
}

static void mmio_end(void) { s_txn_open = 0; }

wpu_offload_status_t wpu_offload_txn_begin(void)
{
    if (s_txn_open)
        return WPU_OFFLOAD_CONTENTION;
    s_txn_open = 1;
    return WPU_OFFLOAD_OK;
}

void wpu_offload_txn_end(void) { s_txn_open = 0; }

static int mmio_wr32(wpu_profile_dev_t *dev, unsigned reg, uint32_t v)
{
    return wpu_profile_mmio_write(dev, reg, (uint8_t)v) == 0 &&
           wpu_profile_mmio_write(dev, reg + 1u, (uint8_t)(v >> 8)) == 0 &&
           wpu_profile_mmio_write(dev, reg + 2u, (uint8_t)(v >> 16)) == 0 &&
           wpu_profile_mmio_write(dev, reg + 3u, (uint8_t)(v >> 24)) == 0;
}

static int mmio_rd32(wpu_profile_dev_t *dev, unsigned reg, uint32_t *out)
{
    uint32_t v = 0;
    unsigned i;
    uint8_t b;
    for (i = 0; i < 4u; i++) {
        if (wpu_profile_mmio_read(dev, reg + i, &b) != 0)
            return -1;
        v |= (uint32_t)b << (8u * i);
    }
    *out = v;
    return 0;
}

static wpu_offload_status_t mmio_exec(wpu_profile_dev_t *dev, unsigned op)
{
    unsigned spins = 0;
    uint8_t v = 0;

    if (wpu_profile_mmio_write(dev, WPU_PROF_M_CTRL,
                               (uint8_t)(0x80u | op)) != 0)
        return WPU_OFFLOAD_STALE;
    for (;;) {
        if (wpu_profile_mmio_read(dev, WPU_PROF_M_STATUS, &v) != 0)
            return WPU_OFFLOAD_STALE;
        if ((v & 0x80u) != 0u)
            break;
        if (++spins >= WPU_MMIO_MAX_SPINS)
            return WPU_OFFLOAD_TIMEOUT;
    }
    /* CTRL reads back the last OP on a live MMIO window; a mismatch
     * means we are not looking at fresh state. */
    if (wpu_profile_mmio_read(dev, WPU_PROF_M_CTRL, &v) != 0 ||
        v != (uint8_t)op)
        return WPU_OFFLOAD_STALE;
    return WPU_OFFLOAD_OK;
}

static int math_wide(uint32_t a, uint32_t b)
{
    return (a > 0xFFFFu || b > 0xFFFFu);
}

wpu_offload_status_t wpu_mul32_st(uint32_t a, uint32_t b, uint32_t *out)
{
    wpu_profile_dev_t dev;
    wpu_offload_status_t why;
    uint32_t v = 0;

    if (!math_wide(a, b)) {
        *out = wpu_mul32_sw(a, b);
        return WPU_OFFLOAD_SW;
    }
    if (!mmio_begin(&dev, &why)) {
        *out = wpu_mul32_sw(a, b);
        return why;
    }
    why = WPU_OFFLOAD_STALE;
    if (mmio_wr32(&dev, WPU_PROF_M_A0, a) &&
        mmio_wr32(&dev, WPU_PROF_M_B0, b)) {
        why = mmio_exec(&dev, WPU_OP_MUL);
        if (why == WPU_OFFLOAD_OK && mmio_rd32(&dev, WPU_PROF_M_R0, &v) == 0) {
            mmio_end();
            *out = v;
            return WPU_OFFLOAD_OK;
        }
        if (why == WPU_OFFLOAD_OK)
            why = WPU_OFFLOAD_STALE;
    }
    mmio_end();
    *out = wpu_mul32_sw(a, b);
    return why;
}

wpu_offload_status_t wpu_udivmod32_st(uint32_t a, uint32_t b, uint32_t *quot,
                                      uint32_t *rem)
{
    wpu_profile_dev_t dev;
    wpu_offload_status_t why;
    uint32_t r = 0;

    if (!math_wide(a, b)) {
        *quot = wpu_udivmod32_sw(a, b, rem);
        return WPU_OFFLOAD_SW;
    }
    if (!mmio_begin(&dev, &why)) {
        *quot = wpu_udivmod32_sw(a, b, rem);
        return why;
    }
    why = WPU_OFFLOAD_STALE;
    if (mmio_wr32(&dev, WPU_PROF_M_A0, a) &&
        mmio_wr32(&dev, WPU_PROF_M_B0, b)) {
        why = mmio_exec(&dev, WPU_OP_DIVMOD);
        if (why == WPU_OFFLOAD_OK &&
            mmio_rd32(&dev, WPU_PROF_M_B0, &r) == 0 &&
            mmio_rd32(&dev, WPU_PROF_M_R0, quot) == 0) {
            mmio_end();
            *rem = r;                    /* remainder reuses B */
            return WPU_OFFLOAD_OK;
        }
        if (why == WPU_OFFLOAD_OK)
            why = WPU_OFFLOAD_STALE;
    }
    mmio_end();
    *quot = wpu_udivmod32_sw(a, b, rem);
    return why;
}

wpu_offload_status_t wpu_crc16_update_st(uint16_t crc, const uint8_t *buf,
                                         size_t len, uint16_t *out)
{
    wpu_profile_dev_t dev;
    wpu_offload_status_t why;
    uint32_t v = 0;
    size_t i;

    if (len < WPU_CRC_MIN_LEN || crc != 0xFFFFu) {
        *out = wpu_crc16_update_sw(crc, buf, len);
        return WPU_OFFLOAD_SW;
    }
    if (!mmio_begin(&dev, &why)) {
        *out = wpu_crc16_update_sw(crc, buf, len);
        return why;
    }
    why = mmio_exec(&dev, WPU_OP_CRC16_INIT);
    for (i = 0; why == WPU_OFFLOAD_OK && i < len; i++) {
        if (wpu_profile_mmio_write(&dev, WPU_PROF_M_FEED, buf[i]) != 0)
            why = WPU_OFFLOAD_STALE;
    }
    if (why == WPU_OFFLOAD_OK)
        why = mmio_exec(&dev, WPU_OP_CRC_FINAL);
    if (why == WPU_OFFLOAD_OK && mmio_rd32(&dev, WPU_PROF_M_R0, &v) == 0) {
        mmio_end();
        *out = (uint16_t)v;
        return WPU_OFFLOAD_OK;
    }
    if (why == WPU_OFFLOAD_OK)
        why = WPU_OFFLOAD_STALE;
    mmio_end();
    /* Partial hardware stream is discarded: recompute from the caller's
     * crc in software (identical result, no window state assumed). */
    *out = wpu_crc16_update_sw(crc, buf, len);
    return why;
}

wpu_offload_status_t wpu_crc32_update_st(uint32_t crc, const uint8_t *buf,
                                         size_t len, uint32_t *out)
{
    wpu_profile_dev_t dev;
    wpu_offload_status_t why;
    uint32_t v = 0;
    size_t i;

    if (len < WPU_CRC_MIN_LEN || crc != 0xFFFFFFFFu) {
        *out = wpu_crc32_update_sw(crc, buf, len);
        return WPU_OFFLOAD_SW;
    }
    if (!mmio_begin(&dev, &why)) {
        *out = wpu_crc32_update_sw(crc, buf, len);
        return why;
    }
    why = mmio_exec(&dev, WPU_OP_CRC32_INIT);
    for (i = 0; why == WPU_OFFLOAD_OK && i < len; i++) {
        if (wpu_profile_mmio_write(&dev, WPU_PROF_M_FEED, buf[i]) != 0)
            why = WPU_OFFLOAD_STALE;
    }
    if (why == WPU_OFFLOAD_OK)
        why = mmio_exec(&dev, WPU_OP_CRC_FINAL);
    if (why == WPU_OFFLOAD_OK && mmio_rd32(&dev, WPU_PROF_M_R0, &v) == 0) {
        mmio_end();
        *out = v ^ 0xFFFFFFFFu;          /* un-finalize (A2-1650) */
        return WPU_OFFLOAD_OK;
    }
    if (why == WPU_OFFLOAD_OK)
        why = WPU_OFFLOAD_STALE;
    mmio_end();
    *out = wpu_crc32_update_sw(crc, buf, len);
    return why;
}

/* --- source-compatible wrappers --------------------------------------- */

uint32_t wpu_mul32(uint32_t a, uint32_t b)
{
    uint32_t v;
    (void)wpu_mul32_st(a, b, &v);
    return v;
}

uint32_t wpu_udivmod32(uint32_t a, uint32_t b, uint32_t *rem)
{
    uint32_t q;
    (void)wpu_udivmod32_st(a, b, &q, rem);
    return q;
}

uint16_t wpu_crc16_update(uint16_t crc, const uint8_t *buf, size_t len)
{
    uint16_t v;
    (void)wpu_crc16_update_st(crc, buf, len, &v);
    return v;
}

uint32_t wpu_crc32_update(uint32_t crc, const uint8_t *buf, size_t len)
{
    uint32_t v;
    (void)wpu_crc32_update_st(crc, buf, len, &v);
    return v;
}

uint16_t wpu_crc16_final(uint16_t crc) { return crc; }
uint32_t wpu_crc32_final(uint32_t crc) { return crc ^ 0xFFFFFFFFu; }
