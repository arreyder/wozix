/* A2-1650: portable model of the wpu-rp2350 $C0nX MMIO window.
 * Pure C99, no dependencies: compiled into the RP2350 firmware and
 * into the HOST tests (firmware/test, sdk wpu_host_test) unchanged.
 * See wpu_mmio.h for the register map and contracts. */
#include "wpu_mmio.h"

#include <string.h>

static uint32_t get32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;         p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

uint32_t wpu_sw_mul32(uint32_t a, uint32_t b) { return a * b; }

uint32_t wpu_sw_divmod32(uint32_t a, uint32_t b, uint32_t *rem)
{
    if (b == 0) { *rem = a; return 0xFFFFFFFFu; }
    *rem = a % b;
    return a / b;
}

uint16_t wpu_sw_crc16_update(uint16_t crc, const uint8_t *buf, unsigned len)
{
    unsigned i;
    int bit;
    for (i = 0; i < len; ++i) {
        crc = (uint16_t)(crc ^ ((uint16_t)buf[i] << 8));
        for (bit = 0; bit < 8; ++bit)
            crc = (crc & 0x8000) ? (uint16_t)((crc << 1) ^ 0x1021)
                                 : (uint16_t)(crc << 1);
    }
    return crc;
}

uint32_t wpu_sw_crc32_update(uint32_t crc, const uint8_t *buf, unsigned len)
{
    unsigned i;
    int bit;
    for (i = 0; i < len; ++i) {
        crc ^= buf[i];
        for (bit = 0; bit < 8; ++bit)
            crc = (crc & 1) ? (crc >> 1) ^ 0xEDB88320u : (crc >> 1);
    }
    return crc;
}

uint32_t wpu_sw_crcposix_update(uint32_t crc, const uint8_t *buf, unsigned len)
{
    unsigned i;
    int bit;
    for (i = 0; i < len; ++i) {
        crc ^= (uint32_t)buf[i] << 24;
        for (bit = 0; bit < 8; ++bit)
            crc = (crc & 0x80000000u) ? (crc << 1) ^ 0x04C11DB7u : (crc << 1);
    }
    return crc;
}

void wpu_mmio_attach_predict(wpu_mmio_t *m, wpu_predict_t *pred)
{
    m->predict = pred;
    m->predict_magic = WPU_PREDICT_MAGIC;
}

void wpu_mmio_reset(wpu_mmio_t *m)
{
    /* Only an attached (magic-tagged) predictor is touched: callers
     * may reset a not-yet-initialized struct. Attachment survives. */
    wpu_predict_t *pred = (m->predict_magic == WPU_PREDICT_MAGIC) ? m->predict : NULL;
    memset(m, 0, sizeof *m);
    if (pred) {
        m->predict = pred;
        m->predict_magic = WPU_PREDICT_MAGIC;
        wpu_predict_invalidate_all(pred, WPU_PRED_INV_RESET);
    }
    m->regs[WPU_REG_ID] = WPU_ID_VALUE;
    m->regs[WPU_REG_STATUS] = WPU_STATUS_READY;
    m->crc16 = 0xFFFF;
    m->crc32 = 0xFFFFFFFFu;
    m->crc_engine = 32;
}

static void mmio_feed(wpu_mmio_t *m, uint8_t byte)
{
    /* Feed both stream engines; the guest picked one with CRC*-INIT
     * and reads only that one's final value. Feeding both costs the
     * RP2350 nothing measurable and keeps the model branch-free. */
    m->crc16 = wpu_sw_crc16_update(m->crc16, &byte, 1);
    m->crc32 = wpu_sw_crc32_update(m->crc32, &byte, 1);
    m->crcposix = wpu_sw_crcposix_update(m->crcposix, &byte, 1);
}

static void mmio_exec(wpu_mmio_t *m, unsigned op)
{
    uint32_t a = get32(&m->regs[WPU_REG_A0]);
    uint32_t b = get32(&m->regs[WPU_REG_B0]);
    uint32_t rem = 0;
    m->last_op = (uint8_t)op;
    m->regs[WPU_REG_STATUS] &= (uint8_t)~WPU_STATUS_ERR;
    switch (op) {
    case WPU_OP_MUL:
        put32(&m->regs[WPU_REG_R0], wpu_sw_mul32(a, b));
        break;
    case WPU_OP_DIVMOD: {
        uint32_t q = wpu_sw_divmod32(a, b, &rem);
        if (b == 0)
            m->regs[WPU_REG_STATUS] |= WPU_STATUS_ERR;
        put32(&m->regs[WPU_REG_R0], q);
        put32(&m->regs[WPU_REG_B0], rem);   /* remainder reuses B */
        break; }
    case WPU_OP_CRC16_INIT:
        m->crc16 = 0xFFFF; m->crc_engine = 16; break;
    case WPU_OP_CRC32_INIT:
        m->crc32 = 0xFFFFFFFFu; m->crc_engine = 32; break;
    case WPU_OP_CRC32_POSIX_INIT:
        m->crcposix = 0; m->crc_engine = 33; break;
    case WPU_OP_UOV_BEGIN:
        if (wpu_uov_svc_begin(&m->uov, a & 0xFF, b & 0xFF) != 0)
            m->regs[WPU_REG_STATUS] |= WPU_STATUS_ERR;
        break;
    case WPU_OP_UOV_FINAL: {
        int r = wpu_uov_svc_final(&m->uov);
        put32(&m->regs[WPU_REG_R0], r == 1 ? 1u : r == 0 ? 0u : 0xFFFFFFFFu);
        if (r < 0)
            m->regs[WPU_REG_STATUS] |= WPU_STATUS_ERR;
        break; }
    case WPU_OP_CRC_FINAL:
        if (m->crc_engine == 16)
            put32(&m->regs[WPU_REG_R0], m->crc16);
        else if (m->crc_engine == 33)
            put32(&m->regs[WPU_REG_R0], ~m->crcposix);
        else
            put32(&m->regs[WPU_REG_R0], m->crc32 ^ 0xFFFFFFFFu);
        break;
    default: break;
    }
    m->regs[WPU_REG_STATUS] |= WPU_STATUS_READY;
}

void wpu_mmio_write(wpu_mmio_t *m, unsigned reg, uint8_t val)
{
    if (reg >= WPU_WINDOW_LEN)
        return;
    if (reg == WPU_REG_CTRL) {
        m->regs[reg] = (uint8_t)(val & 0x0F);
        if (val & WPU_CTRL_START)
            mmio_exec(m, val & 0x0F);
        return;
    }
    if (reg == WPU_REG_FEED) {
        if (m->uov.active) {
            if (wpu_uov_svc_feed(&m->uov, val) != 0)
                m->regs[WPU_REG_STATUS] |= WPU_STATUS_ERR;
        } else {
            mmio_feed(m, val);
        }
        return;
    }
    if (reg == WPU_REG_ID || reg == WPU_REG_STATUS)
        return;                 /* read-only */
    m->regs[reg] = val;
}

uint8_t wpu_mmio_read(const wpu_mmio_t *m, unsigned reg)
{
    if (reg >= WPU_WINDOW_LEN)
        return 0;
    if (reg == WPU_REG_CTRL)
        return m->last_op;
    if (reg == WPU_REG_FEED)
        return 0;
    return m->regs[reg];
}
