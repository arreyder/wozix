/*
 * a2fpga_sdk.h — portable client SDK for the A2FPGA bulk-I/O engine
 * (A2-1652) and the streaming reducer (A2-1656), v1.0.
 *
 * The SDK is C99/65C02-portable: it never allocates, uses only
 * uint8_t/uint16_t/uint32_t, and reaches the card through a caller-
 * supplied byte transport. On a maux guest the transport reads/writes
 * the slot-4 window with volatile pointers and `getenv` is libc's (see
 * a2fpga_maux.h for the userland-safe one); on the host it wraps the
 * executable models (the unit suite does exactly that), so the same
 * source drives the real card and the test harness.
 *
 * Policy:
 *   - probe the card once (bulkio ID/CAPS, reducer 0x52 side-port ID);
 *   - force the software path when WOZIX_NO_OFFLOAD=1 or
 *     WOZIX_OFFLOAD=0 (exact values, A2-1645 semantics);
 *   - gate on break-even thresholds per operation: below them, or on any
 *     refusal (ERR, LC bank mismatch, unsupported op), fall back to the
 *     software path with identical results;
 *   - every fallback reads/writes RAM through the same transport, so a
 *     caller sees one memory model either way.
 *
 * maux userland softswitch rule (A2-1674/A2-1679):
 *   A maux user process runs in AUX RAM -- RAMRD ($C013) and RAMWRT
 *   ($C014) read $80 at entry -- so its code and data live in the selected
 *   aux bank.  The a2f_sdk_sw_* paths toggle RAMRD/RAMWRT for their data
 *   accesses; from a process whose code is in $0200-$BFFF a toggle to MAIN
 *   also redirects the CPU's own instruction fetch and the process executes
 *   garbage.  The bulkio/reducer engines are safe (they own the switches
 *   only while BUSY and the caller polls from LC/ROM or main with the
 *   switches at their saved values), but the software fallback must either
 *   run from $D000-$FFFF (LC/ROM) or keep the caller's mapping.  Wozix
 *   userland should use a2fpga_maux.h (a2f_maux_io_init / a2f_maux_sdk_init),
 *   whose transport drops the RAMRD/RAMWRT writes and lets the SDK's
 *   MAIN-space accesses read/write the process's own aux memory while the
 *   status reads still report the real switch state.
 */
#ifndef A2FPGA_SDK_H
#define A2FPGA_SDK_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------------------------------------------------ */
/* Transport                                                           */
/* ------------------------------------------------------------------ */

typedef struct {
    void *ctx;
    uint8_t (*read)(void *ctx, uint16_t addr);      /* any address space */
    void (*write)(void *ctx, uint16_t addr, uint8_t value);
    const char *(*getenv)(void *ctx, const char *name); /* NULL = none */
} a2f_sdk_io_t;

/* ------------------------------------------------------------------ */
/* Card facts and policy state                                         */
/* ------------------------------------------------------------------ */

#define A2F_SDK_BULKIO_ID   0xB1u
#define A2F_SDK_REDUCER_ID  0x52u

/* Break-even defaults (bytes) from the measured A/B tables: below them
 * the engine's setup dominates, so the SDK runs software. */
#define A2F_SDK_MIN_COPY    1u
#define A2F_SDK_MIN_FILL    4u
#define A2F_SDK_MIN_SCROLL  1u
#define A2F_SDK_MIN_SUM32   4u
#define A2F_SDK_MIN_MINMAX  2u
#define A2F_SDK_MIN_MATCH   7u
#define A2F_SDK_MIN_HIST    4u
#define A2F_SDK_MIN_HASH    1u

typedef enum {
    A2F_SDK_SPACE_MAIN = 0,
    A2F_SDK_SPACE_AUX = 1,
    A2F_SDK_SPACE_LC1 = 2
} a2f_sdk_space_t;

typedef struct {
    const a2f_sdk_io_t *io;
    uint8_t bulkio_present;   /* ID/VER/CAPS answered */
    uint8_t reducer_present;  /* EXT_IDX answered 0x52 */
    uint8_t bulkio_caps;
    uint8_t reducer_caps;
    uint8_t offload_disabled; /* env override active */
    /* thresholds (bytes); override any field after init if desired */
    uint16_t min_copy;
    uint16_t min_fill;
    uint16_t min_scroll;
    uint16_t min_sum32;
    uint16_t min_minmax;
    uint16_t min_match;
    uint16_t min_hist;
    uint16_t min_hash;
    uint8_t lanes;            /* reducer lane encoding (A2F_RDC_LANES_*) */
} a2f_sdk_t;

/* Probe the card and read the environment override. Returns 0 on
 * success (the probe result may be "absent"), -1 on NULL arguments. */
int a2f_sdk_init(a2f_sdk_t *s, const a2f_sdk_io_t *io);

/* A2-1674: select the reducer lane count. `lanes` is an A2F_RDC_LANES_*
 * encoding (0 = 1 lane, 1 = 2, 2 = 4); anything else fails with -1 and
 * leaves the field unchanged. CRC32/FNV1A are serial and stay on lane 0
 * regardless. Default after init is A2F_RDC_LANES_4. */
int a2f_sdk_set_lanes(a2f_sdk_t *s, uint8_t lanes);

/* 1 when the HW path is eligible for an operation of `len` bytes. */
int a2f_sdk_hw_ok(const a2f_sdk_t *s, uint16_t min_len, uint16_t len);

/* ------------------------------------------------------------------ */
/* Bulk I/O (A2-1652 semantics)                                        */
/* ------------------------------------------------------------------ */

/* Copy/fill/scroll with the hardware when eligible, otherwise the exact
 * software path. `dst_aux`/`src_aux` select the RAM spaces;
 * `ovl_safe` requests memmove overlap handling. Returns the number of
 * destination bytes written, or -1 on bad arguments. */
int32_t a2f_sdk_copy(a2f_sdk_t *s, uint16_t src, uint16_t dst, uint16_t len,
                     uint8_t src_aux, uint8_t dst_aux, uint8_t ovl_safe);
int32_t a2f_sdk_fill(a2f_sdk_t *s, uint16_t dst, uint16_t len, uint8_t dst_aux,
                     uint8_t pat);
/* Scroll the //e 80-column text page (base $0400/$0800) up one line. */
int32_t a2f_sdk_scroll(a2f_sdk_t *s, uint16_t base, uint8_t pat);

/* ------------------------------------------------------------------ */
/* Reducer (A2-1656 semantics)                                         */
/* ------------------------------------------------------------------ */

/* Each returns 0 and stores the merged result, or -1 on bad arguments.
 * The results are bit-identical between the hardware and software paths
 * (the unit suite proves it against the model oracles). */
int a2f_sdk_sum32(a2f_sdk_t *s, uint16_t addr, uint16_t len,
                  a2f_sdk_space_t space, uint32_t *out);
int a2f_sdk_minmax(a2f_sdk_t *s, uint16_t addr, uint16_t len,
                   a2f_sdk_space_t space, uint8_t *min_out, uint8_t *max_out);
int a2f_sdk_match(a2f_sdk_t *s, uint16_t addr, uint16_t len,
                  a2f_sdk_space_t space, const uint8_t pat[4],
                  const uint8_t mask[4], uint8_t patlen, uint32_t *out);
int a2f_sdk_hist_bin(a2f_sdk_t *s, uint16_t addr, uint16_t len,
                     a2f_sdk_space_t space, uint8_t bin, uint16_t *out);
int a2f_sdk_crc32(a2f_sdk_t *s, uint16_t addr, uint16_t len,
                  a2f_sdk_space_t space, uint32_t *out);

/* A2-1683: CRC-32 with a caller-supplied running state (the pre-final-xor
 * seed; 0xFFFFFFFF starts a fresh digest).  Stream a file through the
 * reducer one RAM window at a time: seed window 0 with 0xFFFFFFFF, then
 * seed window k with `out_{k-1} ^ 0xFFFFFFFF`.  Uses the reducer's
 * CRC_SEED register when the card is present (no crc32_combine on the hot
 * path) and the identical 65C02 software loop otherwise.  Returns 0 and
 * stores the window's final CRC, or -1 on bad arguments. */
int a2f_sdk_crc32_seed(a2f_sdk_t *s, uint16_t addr, uint16_t len,
                       a2f_sdk_space_t space, uint32_t seed, uint32_t *out);

/* A2-1688: seeded Adler-32 (the reducer's ADLER32 op).  `seed` is
 * A | B<<16; 1 starts a fresh digest.  Returns 0/-1. */
int a2f_sdk_adler32(a2f_sdk_t *s, uint16_t addr, uint16_t len,
                    a2f_sdk_space_t space, uint32_t *out);
int a2f_sdk_adler32_seed(a2f_sdk_t *s, uint16_t addr, uint16_t len,
                         a2f_sdk_space_t space, uint32_t seed, uint32_t *out);

/* A2-1688: two configurable streaming lanes in ONE pass.  Lane 0 runs
 * CRC-32 (seed_crc is the pre-xor state) and lane 1 runs Adler-32
 * (seed_adler is A|B<<16).  Stores the CRC in *crc_out and the Adler in
 * *adler_out.  Returns 0/-1. */
int a2f_sdk_dual(a2f_sdk_t *s, uint16_t addr, uint16_t len,
                 a2f_sdk_space_t space, uint32_t seed_crc,
                 uint32_t seed_adler, uint32_t *crc_out, uint32_t *adler_out);
int a2f_sdk_fnv1a(a2f_sdk_t *s, uint16_t addr, uint16_t len,
                  a2f_sdk_space_t space, uint32_t *out);

/* ------------------------------------------------------------------ */
/* Software primitives (transport-based; also the fallback paths)      */
/* ------------------------------------------------------------------ */

int32_t a2f_sdk_sw_copy(a2f_sdk_t *s, uint16_t src, uint16_t dst, uint16_t len,
                        uint8_t src_aux, uint8_t dst_aux, uint8_t ovl_safe);
int32_t a2f_sdk_sw_fill(a2f_sdk_t *s, uint16_t dst, uint16_t len,
                        uint8_t dst_aux, uint8_t pat);
int32_t a2f_sdk_sw_scroll(a2f_sdk_t *s, uint16_t base, uint8_t pat);
int a2f_sdk_sw_sum32(a2f_sdk_t *s, uint16_t addr, uint16_t len,
                     a2f_sdk_space_t space, uint32_t *out);
int a2f_sdk_sw_minmax(a2f_sdk_t *s, uint16_t addr, uint16_t len,
                      a2f_sdk_space_t space, uint8_t *min_out,
                      uint8_t *max_out);
int a2f_sdk_sw_match(a2f_sdk_t *s, uint16_t addr, uint16_t len,
                     a2f_sdk_space_t space, const uint8_t pat[4],
                     const uint8_t mask[4], uint8_t patlen, uint32_t *out);
int a2f_sdk_sw_hist_bin(a2f_sdk_t *s, uint16_t addr, uint16_t len,
                        a2f_sdk_space_t space, uint8_t bin, uint16_t *out);
int a2f_sdk_sw_crc32(a2f_sdk_t *s, uint16_t addr, uint16_t len,
                     a2f_sdk_space_t space, uint32_t *out);
int a2f_sdk_sw_crc32_seed(a2f_sdk_t *s, uint16_t addr, uint16_t len,
                          a2f_sdk_space_t space, uint32_t seed,
                          uint32_t *out);
int a2f_sdk_sw_adler32_seed(a2f_sdk_t *s, uint16_t addr, uint16_t len,
                            a2f_sdk_space_t space, uint32_t seed,
                            uint32_t *out);
int a2f_sdk_sw_dual(a2f_sdk_t *s, uint16_t addr, uint16_t len,
                    a2f_sdk_space_t space, uint32_t seed_crc,
                    uint32_t seed_adler, uint32_t *crc_out,
                    uint32_t *adler_out);
int a2f_sdk_sw_fnv1a(a2f_sdk_t *s, uint16_t addr, uint16_t len,
                     a2f_sdk_space_t space, uint32_t *out);

#ifdef __cplusplus
}
#endif

#endif /* A2FPGA_SDK_H */
