/* wpu_profile.h — $C0nX slot-window profile decoder (A2-1824, GH16).
 *
 * Two mutually exclusive register maps exist for the WPU window
 * ($C080 + slot<<4 + reg, 16 bytes):
 *
 *   WPU_PROFILE_FRAMED_V1   firmware/wpu-rp2350/include/wpu_abi.h
 *       $0 ID0='W' $1 ID1='P' $2 ABI u16 $4 STATUS $5 CTRL $6 TX $7 RX
 *       $8 RXCNT $9 TXFREE $A IRQ $F SCRATCH   (bounded CRC frames)
 *
 *   WPU_PROFILE_MMIO_V1     firmware/wpu-rp2350/wpu_mmio.h
 *       $0 ID=0x57 $1 STATUS (bit7 READY, bit0 ERR) $2 CTRL (START|OP)
 *       $3 FEED $4..$7 A $8..$B B $C..$F R     (zero-framing math/CRC)
 *
 * The ID bytes overlap on purpose ('W' == 0x57), so a device that
 * answers byte 0 with 0x57 is NOT yet identified: an MMIO transaction
 * written to a framed card would land on ABI/STATUS/TX and corrupt the
 * frame stream.  Identification is therefore a read-only probe
 * (offsets 0..3 on both profiles) plus a hard write gate:
 *
 *   - probe:   byte 0 must be 'W'; byte 1 'P' plus ABI == 0x0001 means
 *              FRAMED_V1; byte 1 == 0x80/0x81 (READY set, only ERR
 *              allowed in the low bits) means MMIO_V1; anything else is
 *              NONE and the caller must fall back (no writes at all).
 *   - write:  rejected unless the offset is writable in the bound
 *              profile (framed: CTRL/TX/IRQ/SCRATCH; mmio: CTRL/FEED/
 *              A/B/R).  A framed card can never receive an MMIO write,
 *              and vice versa.
 *
 * Pure C99, header-only; pinned against both firmware headers by
 * firmware/wpu-rp2350/test/test_wpu_profile.c.
 */
#ifndef WPU_PROFILE_H
#define WPU_PROFILE_H

#include <stdint.h>

typedef enum {
    WPU_PROFILE_NONE = 0,      /* no card / unknown profile: no writes */
    WPU_PROFILE_FRAMED_V1 = 1,
    WPU_PROFILE_MMIO_V1 = 2
} wpu_profile_t;

/* Pinned discovery constants (checked against wpu_abi.h / wpu_mmio.h). */
#define WPU_PROF_MAGIC          0x57u /* 'W': byte 0 in both profiles    */
#define WPU_PROF_FRAMED_ID1     0x50u /* 'P': framed byte 1 only         */
#define WPU_PROF_FRAMED_ABI     0x0001u
#define WPU_PROF_MMIO_READY     0x80u
#define WPU_PROF_MMIO_ERR       0x01u

/* Framed profile offsets (framed-only; names distinct from wpu_abi.h
 * to keep this header self-contained). */
#define WPU_PROF_F_ID0     0x0u
#define WPU_PROF_F_ID1     0x1u
#define WPU_PROF_F_ABI     0x2u
#define WPU_PROF_F_STATUS  0x4u
#define WPU_PROF_F_CTRL    0x5u
#define WPU_PROF_F_TX      0x6u
#define WPU_PROF_F_IRQ     0xAu
#define WPU_PROF_F_SCRATCH 0xFu

/* MMIO profile offsets. */
#define WPU_PROF_M_ID      0x0u
#define WPU_PROF_M_STATUS  0x1u
#define WPU_PROF_M_CTRL    0x2u
#define WPU_PROF_M_FEED    0x3u
#define WPU_PROF_M_A0      0x4u
#define WPU_PROF_M_B0      0x8u
#define WPU_PROF_M_R0      0xCu

typedef uint8_t (*wpu_profile_rd_fn)(void *ctx, unsigned off);
typedef void (*wpu_profile_wr_fn)(void *ctx, unsigned off, uint8_t val);

/* Read-only, non-destructive discovery (no write is ever issued). */
static inline wpu_profile_t wpu_profile_probe(wpu_profile_rd_fn rd, void *ctx)
{
    uint8_t b0, b1;

    if (!rd)
        return WPU_PROFILE_NONE;
    b0 = rd(ctx, WPU_PROF_F_ID0);
    if (b0 != WPU_PROF_MAGIC)
        return WPU_PROFILE_NONE;
    b1 = rd(ctx, WPU_PROF_F_ID1);
    if (b1 == WPU_PROF_FRAMED_ID1) {
        uint16_t abi = (uint16_t)(rd(ctx, WPU_PROF_F_ABI) |
                                  ((uint16_t)rd(ctx, WPU_PROF_F_ABI + 1u) << 8));
        return abi == WPU_PROF_FRAMED_ABI ? WPU_PROFILE_FRAMED_V1
                                          : WPU_PROFILE_NONE;
    }
    if (b1 == WPU_PROF_MMIO_READY || b1 == (WPU_PROF_MMIO_READY | WPU_PROF_MMIO_ERR))
        return WPU_PROFILE_MMIO_V1;
    return WPU_PROFILE_NONE;
}

/* Writable offsets per map.  These tables overlap between the maps
 * (framed CTRL $5 is MMIO A1, framed TX $6 is MMIO A2, ...), which is
 * exactly why a bare offset is never enough: the accessor below also
 * takes the map the caller is speaking, and the bound device must
 * match it.  An MMIO write can therefore never reach a framed card. */
static inline int wpu_profile_framed_writable(unsigned off)
{
    return off == WPU_PROF_F_CTRL || off == WPU_PROF_F_TX ||
           off == WPU_PROF_F_IRQ || off == WPU_PROF_F_SCRATCH;
}

static inline int wpu_profile_mmio_writable(unsigned off)
{
    /* CTRL, FEED, A0..A3, B0..B3, R0..R3; ID/STATUS are read-only. */
    return off >= WPU_PROF_M_CTRL && off <= 15u;
}

/* A bound device: the decoder every caller goes through. */
typedef struct {
    wpu_profile_rd_fn rd;
    wpu_profile_wr_fn wr;
    void *ctx;
    wpu_profile_t profile;
} wpu_profile_dev_t;

/* Probe and bind.  Returns 0 (device usable) or -1 (profile NONE:
 * callers must fall back to software and issue no writes). */
static inline int wpu_profile_bind(wpu_profile_dev_t *d, wpu_profile_rd_fn rd,
                                   wpu_profile_wr_fn wr, void *ctx)
{
    d->rd = rd;
    d->wr = wr;
    d->ctx = ctx;
    d->profile = wpu_profile_probe(rd, ctx);
    return d->profile != WPU_PROFILE_NONE ? 0 : -1;
}

/* Map-declared accessors: the bound profile must equal the map the
 * caller is speaking AND the map's own offset rules must hold.
 * Reads/writes return 0 on success, -1 on refusal. */
static inline int wpu_profile_framed_read(const wpu_profile_dev_t *d,
                                          unsigned off, uint8_t *val)
{
    if (d->profile != WPU_PROFILE_FRAMED_V1 || off > 15u)
        return -1;
    *val = d->rd(d->ctx, off);
    return 0;
}

static inline int wpu_profile_framed_write(const wpu_profile_dev_t *d,
                                           unsigned off, uint8_t val)
{
    if (d->profile != WPU_PROFILE_FRAMED_V1 ||
        !wpu_profile_framed_writable(off))
        return -1;
    d->wr(d->ctx, off, val);
    return 0;
}

static inline int wpu_profile_mmio_read(const wpu_profile_dev_t *d,
                                        unsigned off, uint8_t *val)
{
    if (d->profile != WPU_PROFILE_MMIO_V1 || off > 15u)
        return -1;
    *val = d->rd(d->ctx, off);
    return 0;
}

static inline int wpu_profile_mmio_write(const wpu_profile_dev_t *d,
                                         unsigned off, uint8_t val)
{
    if (d->profile != WPU_PROFILE_MMIO_V1 ||
        !wpu_profile_mmio_writable(off))
        return -1;
    d->wr(d->ctx, off, val);
    return 0;
}

static inline const char *wpu_profile_name(wpu_profile_t p)
{
    switch (p) {
    case WPU_PROFILE_FRAMED_V1: return "framed-v1";
    case WPU_PROFILE_MMIO_V1:   return "mmio-v1";
    default:                    return "none";
    }
}

#endif /* WPU_PROFILE_H */
