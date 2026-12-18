/*
 * wpu_e2e_client.h — portable C99/65C02 client for the end-to-end
 * predictive offload window (A2-1667, GitHub #21).
 *
 * A zero-heap, freestanding-safe helper for Wozix userland: demand a
 * coherent CRC32 over a RAM range from the RP2350 worker through the
 * WPU MMIO window, or fall back transparently to a local 65C02
 * software loop when
 *   - the card is absent (window ID != 0x57),
 *   - WOZIX_NO_OFFLOAD=1 / WOZIX_OFFLOAD=0 is set (exact values),
 *   - the window never signals READY within the poll budget, or
 *   - the request is malformed.
 *
 * The window op is the A2-1665 E2E-CRC32 demand:
 *   A0/A1 = buffer address (LE), B0/B1 = length (LE),
 *   CTRL = 0x80 | 0x0A, then poll STATUS bit 7; R0..R3 = CRC32 (LE).
 *   CTRL readback bit 6 reports "served from the precomputed cache".
 *
 * Both paths return the standard IEEE reflected CRC32 (init
 * 0xFFFFFFFF, xorout 0xFFFFFFFF) so results are bit-identical.
 * No libc is used: byte loops and string compares are local.
 */
#ifndef WPU_E2E_CLIENT_H
#define WPU_E2E_CLIENT_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Register offsets in the 16-byte WPU window. */
#define WPU_E2E_REG_ID     0x0u
#define WPU_E2E_REG_STATUS 0x1u
#define WPU_E2E_REG_CTRL   0x2u
#define WPU_E2E_REG_A0     0x4u
#define WPU_E2E_REG_B0     0x8u
#define WPU_E2E_REG_R0     0xCu

#define WPU_E2E_ID_VALUE     0x57u
#define WPU_E2E_STATUS_READY 0x80u
#define WPU_E2E_CTRL_START   0x80u
#define WPU_E2E_OP_CRC32     0x0Au /* A2-1665 E2E demand op */
#define WPU_E2E_OP_CRC32_SEEDED 0x0Bu /* A2-1685: running-digest demand;
                                         the seed is written to R0..R3
                                         before CTRL, the new running
                                         digest is read back from R0..R3 */
#define WPU_E2E_CTRL_CACHED  0x40u /* readback: served from the cache */

/* Bounded poll budget: the caller pays this many window reads before
 * falling back to software. */
#ifndef WPU_E2E_CLIENT_POLL_LIMIT
#define WPU_E2E_CLIENT_POLL_LIMIT 4096u
#endif

typedef struct {
    void *ctx;
    uint8_t (*rd)(void *ctx, uint8_t off);
    void (*wr)(void *ctx, uint8_t off, uint8_t val);
    /* Optional environment for the BYPASS switch (NULL = none). */
    const char *(*getenv)(void *ctx, const char *name);
    /* Optional byte peek for the software fallback; when NULL the
     * address is treated as a real 16-bit pointer (the 65C02 case). */
    uint8_t (*peek)(void *ctx, uint16_t addr);
    /* Optional pointer->address mapping for *_buf; when NULL the
     * pointer value is used directly (the 65C02 case). */
    uint16_t (*addr_of)(void *ctx, const void *p);
} wpu_e2e_client_io_t;

typedef struct {
    const wpu_e2e_client_io_t *io;
    uint8_t present;          /* the window answered ID 0x57 */
    uint8_t bypass;           /* WOZIX_NO_OFFLOAD=1 / WOZIX_OFFLOAD=0 */
    uint8_t hw_used;          /* last request went to the window */
    uint8_t last_cached;      /* last window result was cache-served */
    uint8_t last_status;      /* last STATUS byte read */
    uint16_t last_polls;      /* poll iterations of the last request */
} wpu_e2e_client_t;

/* Probe the window and read the bypass environment. Returns 0 ok,
 * -1 on NULL arguments. */
int wpu_e2e_client_init(wpu_e2e_client_t *c, const wpu_e2e_client_io_t *io);

/* 1 when the hardware path is eligible (present and not bypassed). */
int wpu_e2e_client_ready(const wpu_e2e_client_t *c);

/* CRC32 over `len` bytes at `addr` (bank-local, as the observer sees
 * it). Uses the window when ready, otherwise the software loop.
 * Returns 0 and stores the CRC, -1 on bad arguments. Telemetry fields
 * are updated. */
int wpu_e2e_client_crc32(wpu_e2e_client_t *c, uint16_t addr, uint16_t len,
                         uint32_t *out);

/* Chained/seeded CRC32 (A2-1685): `seed` is the finalized digest of the
 * bytes before this range (zlib crc32(seed, buf, len) semantics, 0 =
 * fresh). A multi-window stream chains 4 KiB windows with this call so
 * window N+1 can be prefetched while the caller consumes window N. The
 * window carries the op 0x0B with the seed in R0..R3. */
int wpu_e2e_client_crc32_seeded(wpu_e2e_client_t *c, uint16_t addr,
                                uint16_t len, uint32_t seed, uint32_t *out);

/* Seeded variant over a caller pointer (see crc32_buf). */
int wpu_e2e_client_crc32_buf_seeded(wpu_e2e_client_t *c, const uint8_t *p,
                                    uint16_t len, uint32_t seed,
                                    uint32_t *out);

/* CRC32 over a caller pointer; the software path reads the pointer
 * directly and the hardware path maps it through `addr_of` (or casts
 * it, which is the 65C02 layout). */
int wpu_e2e_client_crc32_buf(wpu_e2e_client_t *c, const uint8_t *p,
                             uint16_t len, uint32_t *out);

/* Freestanding standard CRC32 reference (same value as both paths). */
uint32_t wpu_e2e_client_sw_crc32(const uint8_t *p, uint16_t len);

/* Seeded freestanding reference: crc32(seed, p, len) with the standard
 * init/xorout applied around the running state, so chained calls equal
 * one call over the concatenation. */
uint32_t wpu_e2e_client_sw_crc32_seeded(const uint8_t *p, uint16_t len,
                                        uint32_t seed);

/* Exact-value BYPASS rule, NULL-safe. 1 = offload allowed. */
int wpu_e2e_client_offload_enabled(const char *no_offload,
                                   const char *offload);

#ifdef __cplusplus
}
#endif

#endif /* WPU_E2E_CLIENT_H */
