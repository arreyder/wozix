/* w5500_spi_mock.h - host W5500 SPI device model for the A2-1900 tests.
 *
 * Implements the `w5500_spi_ops_t` seam against a small register model
 * (common block + 8 socket-register blocks) and records the exact traffic:
 * CS discipline, transfer count, raw bytes and injected faults.  The model
 * decodes the real W5500 frame shape (BSB<<3 | RWB, big-endian address,
 * auto-incrementing data) so a host test sees the same bytes the silicon
 * would clock.  Header-only; used by test_w5500_spi.c and
 * test_w5500_independence.c.
 */
#ifndef W5500_SPI_MOCK_H
#define W5500_SPI_MOCK_H

#include <stdint.h>
#include <string.h>

#include "w5500_spi_iface.h"

typedef struct {
    uint8_t common[0x40]; /* BSB_COMMON storage */
    uint8_t sreg[W5500_SOCKETS][0x30]; /* per-socket register storage */
    int cs_asserted;
    int cs_asserts;
    int cs_releases;
    int cs_errors;   /* transfer() seen while CS was not asserted */
    int transfers;   /* transfer() calls */
    uint8_t bsb;     /* decoded block select of the current frame */
    uint16_t addr;   /* current (auto-incrementing) address */
    int write;       /* current frame is a write */
    int hdr_fill;    /* header bytes consumed in the current CS frame */
    int fail_at;     /* fail transfer() calls with ordinal > fail_at; -1 off */
    int force_miso;  /* -1 = model; else constant MISO byte (absent device) */
    uint8_t tx_log[128]; /* raw MOSI bytes of the last frame */
    int tx_log_len;
} w5500_mock_t;

/* Decoded register helpers: which storage location does (bsb, addr) map to?
 * Returns a pointer or NULL for unmodeled space (TX/RX buffers). */
static inline uint8_t *w5500_mock_slot(w5500_mock_t *m, uint8_t bsb,
                                       uint16_t addr)
{
    unsigned n;

    if (bsb == W5500_BSB_COMMON && addr < sizeof m->common)
        return &m->common[addr];
    for (n = 0; n < W5500_SOCKETS; n++) {
        if (bsb == W5500_BSB_SOCKET_REG(n) && addr < sizeof m->sreg[n])
            return &m->sreg[n][addr];
    }
    return NULL;
}

static inline void w5500_mock_init(w5500_mock_t *m)
{
    memset(m, 0, sizeof *m);
    m->fail_at = -1;
    m->force_miso = -1;
    m->common[W5500_REG_VERSIONR] = W5500_VERSION;
    m->common[W5500_REG_PHYCFGR] = 0x78u; /* link up, 100 Mbps model */
}

static inline void w5500_mock_cs_assert(void *ctx)
{
    w5500_mock_t *m = (w5500_mock_t *)ctx;

    m->cs_asserted = 1;
    m->cs_asserts++;
    m->hdr_fill = 0;
    m->tx_log_len = 0;
}

static inline void w5500_mock_cs_release(void *ctx)
{
    w5500_mock_t *m = (w5500_mock_t *)ctx;

    m->cs_asserted = 0;
    m->cs_releases++;
}

static inline int w5500_mock_transfer(void *ctx, const uint8_t *tx,
                                      uint8_t *rx, uint16_t len)
{
    w5500_mock_t *m = (w5500_mock_t *)ctx;
    uint16_t i;

    if (!m->cs_asserted)
        m->cs_errors++;
    m->transfers++;
    if (m->fail_at >= 0 && m->transfers > m->fail_at)
        return -1;

    for (i = 0; i < len; i++) {
        uint8_t out = (m->force_miso >= 0) ? (uint8_t)m->force_miso : 0xFFu;
        uint8_t b = (tx != NULL) ? tx[i] : 0u;

        if (m->tx_log_len < (int)sizeof m->tx_log)
            m->tx_log[m->tx_log_len++] = b;

        if (m->hdr_fill < 3) {
            if (m->hdr_fill == 0) {
                m->bsb = (uint8_t)(b >> 3);
                m->write = (b & 0x04u) != 0;
            } else if (m->hdr_fill == 1) {
                m->addr = (uint16_t)((uint16_t)b << 8);
            } else {
                m->addr = (uint16_t)(m->addr | b);
            }
            m->hdr_fill++;
        } else {
            uint8_t *slot = w5500_mock_slot(m, m->bsb, m->addr);

            if (m->write) {
                if (slot != NULL)
                    *slot = b;
            } else if (m->force_miso >= 0) {
                out = (uint8_t)m->force_miso; /* absent/floating bus */
            } else if (slot != NULL) {
                out = *slot;
            }
            m->addr = (uint16_t)(m->addr + 1u);
        }
        if (rx != NULL)
            rx[i] = out;
    }
    return 0;
}

static inline void w5500_mock_bind(w5500_spi_ops_t *ops, w5500_mock_t *m)
{
    ops->transfer = w5500_mock_transfer;
    ops->cs_assert = w5500_mock_cs_assert;
    ops->cs_release = w5500_mock_cs_release;
    (void)m;
}

#endif /* W5500_SPI_MOCK_H */
