/*
 * wpu_e2e_client.c — portable C99/65C02 client for the end-to-end
 * predictive offload window. See include/wpu_e2e_client.h.
 */
#include "wpu_e2e_client.h"

static int cl_streq(const char *a, const char *b)
{
    if (a == 0 || b == 0) {
        return 0;
    }
    while (*a != '\0' && *a == *b) {
        a++;
        b++;
    }
    return (*a == *b) ? 1 : 0;
}

int wpu_e2e_client_offload_enabled(const char *no_offload,
                                   const char *offload)
{
    if (cl_streq(no_offload, "1") || cl_streq(offload, "0")) {
        return 0;
    }
    return 1;
}

uint32_t wpu_e2e_client_sw_crc32_seeded(const uint8_t *p, uint16_t len,
                                        uint32_t seed)
{
    uint32_t crc = seed ^ 0xFFFFFFFFu;
    uint16_t i;
    if (p == 0) {
        return 0u;
    }
    for (i = 0; i < len; i++) {
        uint8_t k;
        crc ^= p[i];
        for (k = 0; k < 8u; k++) {
            crc = (crc >> 1) ^ (0xEDB88320u & (uint32_t)(0u - (crc & 1u)));
        }
    }
    return crc ^ 0xFFFFFFFFu;
}

uint32_t wpu_e2e_client_sw_crc32(const uint8_t *p, uint16_t len)
{
    return wpu_e2e_client_sw_crc32_seeded(p, len, 0u);
}

int wpu_e2e_client_init(wpu_e2e_client_t *c, const wpu_e2e_client_io_t *io)
{
    if (c == 0 || io == 0 || io->rd == 0 || io->wr == 0) {
        return -1;
    }
    c->io = io;
    c->present = 0u;
    c->bypass = 0u;
    c->hw_used = 0u;
    c->last_cached = 0u;
    c->last_status = 0u;
    c->last_polls = 0u;
    if (io->rd(io->ctx, WPU_E2E_REG_ID) == WPU_E2E_ID_VALUE) {
        c->present = 1u;
    }
    if (io->getenv != 0) {
        const char *no = io->getenv(io->ctx, "WOZIX_NO_OFFLOAD");
        const char *off = io->getenv(io->ctx, "WOZIX_OFFLOAD");
        if (wpu_e2e_client_offload_enabled(no, off) == 0) {
            c->bypass = 1u;
        }
    }
    return 0;
}

int wpu_e2e_client_ready(const wpu_e2e_client_t *c)
{
    if (c == 0 || c->io == 0) {
        return 0;
    }
    return (c->present && !c->bypass) ? 1 : 0;
}

/* One MMIO demand; 0 = READY result in *out, -1 = timeout/bad. The
 * seeded op carries the running seed in R0..R3 before the strobe. */
static int cl_hw_crc32_seeded(wpu_e2e_client_t *c, uint16_t addr,
                              uint16_t len, uint32_t seed, uint8_t op,
                              uint32_t *out)
{
    const wpu_e2e_client_io_t *io = c->io;
    uint16_t polls = 0u;
    uint8_t status = 0u;
    uint8_t ctrl;

    io->wr(io->ctx, WPU_E2E_REG_A0, (uint8_t)(addr & 0xFFu));
    io->wr(io->ctx, WPU_E2E_REG_A0 + 1u, (uint8_t)(addr >> 8));
    io->wr(io->ctx, WPU_E2E_REG_B0, (uint8_t)(len & 0xFFu));
    io->wr(io->ctx, WPU_E2E_REG_B0 + 1u, (uint8_t)(len >> 8));
    if (op == WPU_E2E_OP_CRC32_SEEDED) {
        io->wr(io->ctx, WPU_E2E_REG_R0, (uint8_t)(seed & 0xFFu));
        io->wr(io->ctx, WPU_E2E_REG_R0 + 1u, (uint8_t)(seed >> 8));
        io->wr(io->ctx, WPU_E2E_REG_R0 + 2u, (uint8_t)(seed >> 16));
        io->wr(io->ctx, WPU_E2E_REG_R0 + 3u, (uint8_t)(seed >> 24));
    }
    io->wr(io->ctx, WPU_E2E_REG_CTRL,
           (uint8_t)(WPU_E2E_CTRL_START | op));
    while (polls < WPU_E2E_CLIENT_POLL_LIMIT) {
        status = io->rd(io->ctx, WPU_E2E_REG_STATUS);
        polls++;
        if (status & WPU_E2E_STATUS_READY) {
            break;
        }
    }
    c->last_polls = polls;
    c->last_status = status;
    if ((status & WPU_E2E_STATUS_READY) == 0u) {
        return -1;
    }
    ctrl = io->rd(io->ctx, WPU_E2E_REG_CTRL);
    c->last_cached = (uint8_t)((ctrl & WPU_E2E_CTRL_CACHED) ? 1u : 0u);
    *out = (uint32_t)io->rd(io->ctx, WPU_E2E_REG_R0) |
           ((uint32_t)io->rd(io->ctx, WPU_E2E_REG_R0 + 1u) << 8) |
           ((uint32_t)io->rd(io->ctx, WPU_E2E_REG_R0 + 2u) << 16) |
           ((uint32_t)io->rd(io->ctx, WPU_E2E_REG_R0 + 3u) << 24);
    return 0;
}

/* Software fallback over a byte source. */
typedef uint8_t (*cl_byte_fn)(const wpu_e2e_client_t *c, uint16_t addr);

static uint8_t cl_byte_peek(const wpu_e2e_client_t *c, uint16_t addr)
{
    if (c->io->peek != 0) {
        return c->io->peek(c->io->ctx, addr);
    }
    return *((const uint8_t *)(uintptr_t)addr);
}

static uint32_t cl_sw_crc32_at(const wpu_e2e_client_t *c, uint16_t addr,
                               uint16_t len, uint32_t seed)
{
    uint32_t crc = seed ^ 0xFFFFFFFFu;
    uint16_t i;
    for (i = 0; i < len; i++) {
        uint8_t k;
        crc ^= cl_byte_peek(c, (uint16_t)(addr + i));
        for (k = 0; k < 8u; k++) {
            crc = (crc >> 1) ^ (0xEDB88320u & (uint32_t)(0u - (crc & 1u)));
        }
    }
    return crc ^ 0xFFFFFFFFu;
}

int wpu_e2e_client_crc32(wpu_e2e_client_t *c, uint16_t addr, uint16_t len,
                         uint32_t *out)
{
    if (c == 0 || c->io == 0 || out == 0 || len == 0u) {
        return -1;
    }
    if (wpu_e2e_client_ready(c)) {
        if (cl_hw_crc32_seeded(c, addr, len, 0u, WPU_E2E_OP_CRC32, out) == 0) {
            c->hw_used = 1u;
            return 0;
        }
    }
    c->hw_used = 0u;
    *out = cl_sw_crc32_at(c, addr, len, 0u);
    return 0;
}

int wpu_e2e_client_crc32_seeded(wpu_e2e_client_t *c, uint16_t addr,
                                uint16_t len, uint32_t seed, uint32_t *out)
{
    if (c == 0 || c->io == 0 || out == 0 || len == 0u) {
        return -1;
    }
    if (wpu_e2e_client_ready(c)) {
        if (cl_hw_crc32_seeded(c, addr, len, seed, WPU_E2E_OP_CRC32_SEEDED,
                               out) == 0) {
            c->hw_used = 1u;
            return 0;
        }
    }
    c->hw_used = 0u;
    *out = cl_sw_crc32_at(c, addr, len, seed);
    return 0;
}

int wpu_e2e_client_crc32_buf(wpu_e2e_client_t *c, const uint8_t *p,
                             uint16_t len, uint32_t *out)
{
    uint16_t addr;
    if (c == 0 || c->io == 0 || p == 0 || out == 0 || len == 0u) {
        return -1;
    }
    if (wpu_e2e_client_ready(c)) {
        if (c->io->addr_of != 0) {
            addr = c->io->addr_of(c->io->ctx, p);
        } else {
            addr = (uint16_t)(uintptr_t)p;
        }
        if (cl_hw_crc32_seeded(c, addr, len, 0u, WPU_E2E_OP_CRC32, out) == 0) {
            c->hw_used = 1u;
            return 0;
        }
    }
    c->hw_used = 0u;
    *out = wpu_e2e_client_sw_crc32(p, len);
    return 0;
}

int wpu_e2e_client_crc32_buf_seeded(wpu_e2e_client_t *c, const uint8_t *p,
                                    uint16_t len, uint32_t seed,
                                    uint32_t *out)
{
    uint16_t addr;
    if (c == 0 || c->io == 0 || p == 0 || out == 0 || len == 0u) {
        return -1;
    }
    if (wpu_e2e_client_ready(c)) {
        if (c->io->addr_of != 0) {
            addr = c->io->addr_of(c->io->ctx, p);
        } else {
            addr = (uint16_t)(uintptr_t)p;
        }
        if (cl_hw_crc32_seeded(c, addr, len, seed, WPU_E2E_OP_CRC32_SEEDED,
                               out) == 0) {
            c->hw_used = 1u;
            return 0;
        }
    }
    c->hw_used = 0u;
    *out = wpu_e2e_client_sw_crc32_seeded(p, len, seed);
    return 0;
}
