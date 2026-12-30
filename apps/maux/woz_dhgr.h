/* woz_dhgr.h -- Native Apple //e single-page Double Hi-Res reference layer.
 *
 * A2-4331 (gh#110): clean-room, pure integer C99 / LLVM-MOS header shared by
 * host reference tests and 65C02 userland.  Geometry is single-page DHGR
 * page 1: Main $2000-$3FFF + Aux Bank 0 $2000-$3FFF, Apple //e HGR row
 * interleave, 40 visible bytes per bank per row, 512 screen-hole bytes per
 * bank NEVER touched.  Display byte interleave is 4g+0 aux, 4g+1 main,
 * 4g+2 aux, 4g+3 main (20 groups = 80 bytes = 560 mono pixels, 7 bits/byte,
 * bit 7 unused and kept 0).
 *
 * Modes:
 *   560x192 monochrome: pixel x -> screen byte b=x/7 (aux when b even, main
 *     when b odd), in-bank byte b/2, bit x%7 (LSB first).
 *   140x192 16-colour: the 28-bit little-endian stream of each 4-byte group
 *     [aux0,main0,aux1,main1] concatenated LSB-first per byte holds seven
 *     4-bit colours (bits 4j..4j+3 = pixel within group j).  The canonical
 *     16-colour uniform bar bytes match apps/video/dhgr.s and the 16-entry
 *     palette order in cmd/a2test/dhgrcolour.go.
 *
 * Memory model: no hardcoded $2000/$4000 dereference.  All primitives write
 * caller-owned 8192-byte Main/Aux buffers (woz_dhgr_t).  Hardware softswitch
 * enter/leave takes an explicit bus and is fail-closed unless capability
 * bits prove Enhanced //e + 80-col/Aux-0 + kernel DHGR capability/lease.
 * Default probe returns -WOZ_DHGR_EOPNOTSUPP in hosted/unsupported mode and
 * performs ZERO switch writes.  --sim-buf/offline tests use synthetic caps
 * and host buffers (zero hardware accesses).
 */
#ifndef MAUX_WOZ_DHGR_H
#define MAUX_WOZ_DHGR_H

#include <stdint.h>
#include <stddef.h>
#include <string.h>

#if defined(__GNUC__) || defined(__clang__)
#define WOZ_DHGR_UNUSED __attribute__((unused))
#define WOZ_DHGR_INLINE static inline __attribute__((unused))
#else
#define WOZ_DHGR_UNUSED
#define WOZ_DHGR_INLINE static inline
#endif

#if defined(__mos__)
#include <fcntl.h>
#include <unistd.h>
#include <maux.h>
#else
#include <stdlib.h>
#endif

#include "../../firmware/wpu-runtime/include/wpu_geom_ref.h"

#define WOZ_DHGR_ROWS        192u
#define WOZ_DHGR_ROW_BYTES   40u
#define WOZ_DHGR_BYTES       8192u
#define WOZ_DHGR_PIXELS_X    560u
#define WOZ_DHGR_COLOR_X     140u
#define WOZ_DHGR_COLORS      16u
#define WOZ_DHGR_HOLE_BASE   0x78u
#define WOZ_DHGR_HOLE_BYTES  8u
#define WOZ_DHGR_HOLE_BLOCKS 64u

#define WOZ_DHGR_PAGE1_ADDR  0x2000u
#define WOZ_DHGR_PROFILE1_TOKEN "dhgr_profile=1"
#define WOZ_DHGR_PROFILE1_ENV   "WOZ_DHGR_PROFILE1"

#define WOZ_DHGR_EIO        5
#define WOZ_DHGR_EINVAL     22
#define WOZ_DHGR_EOPNOTSUPP 95

#define WOZ_DHGR_MESH_CUBE    0u
#define WOZ_DHGR_MESH_TORUS32 2u

typedef struct {
    uint8_t *main;   /* 8192-byte Main page 1 view (caller-owned) */
    uint8_t *aux;    /* 8192-byte Aux Bank 0 page 1 view (caller-owned) */
} woz_dhgr_t;

typedef struct {
    uint8_t enhanced_iie; /* Enhanced //e / Rev B AN3 DHGR path */
    uint8_t aux0_80col;   /* Aux RAM / 80-col path present and usable */
    uint8_t kernel_dhgr;  /* kernel DHGR capability + lease/profile marker */
    uint8_t synthetic;    /* explicit offline --sim-buf synthetic mode */
} woz_dhgr_caps_t;

static const uint16_t woz_dhgr_row_off[WOZ_DHGR_ROWS] WOZ_DHGR_UNUSED = {
    0x0000u, 0x0400u, 0x0800u, 0x0C00u, 0x1000u, 0x1400u, 0x1800u, 0x1C00u, 0x0080u, 0x0480u, 0x0880u, 0x0C80u,
    0x1080u, 0x1480u, 0x1880u, 0x1C80u, 0x0100u, 0x0500u, 0x0900u, 0x0D00u, 0x1100u, 0x1500u, 0x1900u, 0x1D00u,
    0x0180u, 0x0580u, 0x0980u, 0x0D80u, 0x1180u, 0x1580u, 0x1980u, 0x1D80u, 0x0200u, 0x0600u, 0x0A00u, 0x0E00u,
    0x1200u, 0x1600u, 0x1A00u, 0x1E00u, 0x0280u, 0x0680u, 0x0A80u, 0x0E80u, 0x1280u, 0x1680u, 0x1A80u, 0x1E80u,
    0x0300u, 0x0700u, 0x0B00u, 0x0F00u, 0x1300u, 0x1700u, 0x1B00u, 0x1F00u, 0x0380u, 0x0780u, 0x0B80u, 0x0F80u,
    0x1380u, 0x1780u, 0x1B80u, 0x1F80u, 0x0028u, 0x0428u, 0x0828u, 0x0C28u, 0x1028u, 0x1428u, 0x1828u, 0x1C28u,
    0x00A8u, 0x04A8u, 0x08A8u, 0x0CA8u, 0x10A8u, 0x14A8u, 0x18A8u, 0x1CA8u, 0x0128u, 0x0528u, 0x0928u, 0x0D28u,
    0x1128u, 0x1528u, 0x1928u, 0x1D28u, 0x01A8u, 0x05A8u, 0x09A8u, 0x0DA8u, 0x11A8u, 0x15A8u, 0x19A8u, 0x1DA8u,
    0x0228u, 0x0628u, 0x0A28u, 0x0E28u, 0x1228u, 0x1628u, 0x1A28u, 0x1E28u, 0x02A8u, 0x06A8u, 0x0AA8u, 0x0EA8u,
    0x12A8u, 0x16A8u, 0x1AA8u, 0x1EA8u, 0x0328u, 0x0728u, 0x0B28u, 0x0F28u, 0x1328u, 0x1728u, 0x1B28u, 0x1F28u,
    0x03A8u, 0x07A8u, 0x0BA8u, 0x0FA8u, 0x13A8u, 0x17A8u, 0x1BA8u, 0x1FA8u, 0x0050u, 0x0450u, 0x0850u, 0x0C50u,
    0x1050u, 0x1450u, 0x1850u, 0x1C50u, 0x00D0u, 0x04D0u, 0x08D0u, 0x0CD0u, 0x10D0u, 0x14D0u, 0x18D0u, 0x1CD0u,
    0x0150u, 0x0550u, 0x0950u, 0x0D50u, 0x1150u, 0x1550u, 0x1950u, 0x1D50u, 0x01D0u, 0x05D0u, 0x09D0u, 0x0DD0u,
    0x11D0u, 0x15D0u, 0x19D0u, 0x1DD0u, 0x0250u, 0x0650u, 0x0A50u, 0x0E50u, 0x1250u, 0x1650u, 0x1A50u, 0x1E50u,
    0x02D0u, 0x06D0u, 0x0AD0u, 0x0ED0u, 0x12D0u, 0x16D0u, 0x1AD0u, 0x1ED0u, 0x0350u, 0x0750u, 0x0B50u, 0x0F50u,
    0x1350u, 0x1750u, 0x1B50u, 0x1F50u, 0x03D0u, 0x07D0u, 0x0BD0u, 0x0FD0u, 0x13D0u, 0x17D0u, 0x1BD0u, 0x1FD0u,
};

/* Canonical 16-colour uniform bar group: {aux0, main0, aux1, main1}.
 * Matches apps/video/dhgr.s pat table; order matches dhgrcolour.go. */
static const uint8_t woz_dhgr_color_pat[WOZ_DHGR_COLORS][4] WOZ_DHGR_UNUSED = {
    {0x00u, 0x00u, 0x00u, 0x00u},
    {0x08u, 0x11u, 0x22u, 0x44u},
    {0x44u, 0x08u, 0x11u, 0x22u},
    {0x4Cu, 0x19u, 0x33u, 0x66u},
    {0x22u, 0x44u, 0x08u, 0x11u},
    {0x2Au, 0x55u, 0x2Au, 0x55u},
    {0x66u, 0x4Cu, 0x19u, 0x33u},
    {0x6Eu, 0x5Du, 0x3Bu, 0x77u},
    {0x11u, 0x22u, 0x44u, 0x08u},
    {0x19u, 0x33u, 0x66u, 0x4Cu},
    {0x55u, 0x2Au, 0x55u, 0x2Au},
    {0x5Du, 0x3Bu, 0x77u, 0x6Eu},
    {0x33u, 0x66u, 0x4Cu, 0x19u},
    {0x3Bu, 0x77u, 0x6Eu, 0x5Du},
    {0x77u, 0x6Eu, 0x5Du, 0x3Bu},
    {0x7Fu, 0x7Fu, 0x7Fu, 0x7Fu},
};

static const uint8_t woz_dhgr_x_byte[WOZ_DHGR_PIXELS_X] WOZ_DHGR_UNUSED = {
    0u, 0u, 0u, 0u, 0u, 0u, 0u, 1u, 1u, 1u, 1u, 1u, 1u, 1u, 2u, 2u, 2u, 2u, 2u, 2u,
    2u, 3u, 3u, 3u, 3u, 3u, 3u, 3u, 4u, 4u, 4u, 4u, 4u, 4u, 4u, 5u, 5u, 5u, 5u, 5u,
    5u, 5u, 6u, 6u, 6u, 6u, 6u, 6u, 6u, 7u, 7u, 7u, 7u, 7u, 7u, 7u, 8u, 8u, 8u, 8u,
    8u, 8u, 8u, 9u, 9u, 9u, 9u, 9u, 9u, 9u, 10u, 10u, 10u, 10u, 10u, 10u, 10u, 11u, 11u, 11u,
    11u, 11u, 11u, 11u, 12u, 12u, 12u, 12u, 12u, 12u, 12u, 13u, 13u, 13u, 13u, 13u, 13u, 13u, 14u, 14u,
    14u, 14u, 14u, 14u, 14u, 15u, 15u, 15u, 15u, 15u, 15u, 15u, 16u, 16u, 16u, 16u, 16u, 16u, 16u, 17u,
    17u, 17u, 17u, 17u, 17u, 17u, 18u, 18u, 18u, 18u, 18u, 18u, 18u, 19u, 19u, 19u, 19u, 19u, 19u, 19u,
    20u, 20u, 20u, 20u, 20u, 20u, 20u, 21u, 21u, 21u, 21u, 21u, 21u, 21u, 22u, 22u, 22u, 22u, 22u, 22u,
    22u, 23u, 23u, 23u, 23u, 23u, 23u, 23u, 24u, 24u, 24u, 24u, 24u, 24u, 24u, 25u, 25u, 25u, 25u, 25u,
    25u, 25u, 26u, 26u, 26u, 26u, 26u, 26u, 26u, 27u, 27u, 27u, 27u, 27u, 27u, 27u, 28u, 28u, 28u, 28u,
    28u, 28u, 28u, 29u, 29u, 29u, 29u, 29u, 29u, 29u, 30u, 30u, 30u, 30u, 30u, 30u, 30u, 31u, 31u, 31u,
    31u, 31u, 31u, 31u, 32u, 32u, 32u, 32u, 32u, 32u, 32u, 33u, 33u, 33u, 33u, 33u, 33u, 33u, 34u, 34u,
    34u, 34u, 34u, 34u, 34u, 35u, 35u, 35u, 35u, 35u, 35u, 35u, 36u, 36u, 36u, 36u, 36u, 36u, 36u, 37u,
    37u, 37u, 37u, 37u, 37u, 37u, 38u, 38u, 38u, 38u, 38u, 38u, 38u, 39u, 39u, 39u, 39u, 39u, 39u, 39u,
    40u, 40u, 40u, 40u, 40u, 40u, 40u, 41u, 41u, 41u, 41u, 41u, 41u, 41u, 42u, 42u, 42u, 42u, 42u, 42u,
    42u, 43u, 43u, 43u, 43u, 43u, 43u, 43u, 44u, 44u, 44u, 44u, 44u, 44u, 44u, 45u, 45u, 45u, 45u, 45u,
    45u, 45u, 46u, 46u, 46u, 46u, 46u, 46u, 46u, 47u, 47u, 47u, 47u, 47u, 47u, 47u, 48u, 48u, 48u, 48u,
    48u, 48u, 48u, 49u, 49u, 49u, 49u, 49u, 49u, 49u, 50u, 50u, 50u, 50u, 50u, 50u, 50u, 51u, 51u, 51u,
    51u, 51u, 51u, 51u, 52u, 52u, 52u, 52u, 52u, 52u, 52u, 53u, 53u, 53u, 53u, 53u, 53u, 53u, 54u, 54u,
    54u, 54u, 54u, 54u, 54u, 55u, 55u, 55u, 55u, 55u, 55u, 55u, 56u, 56u, 56u, 56u, 56u, 56u, 56u, 57u,
    57u, 57u, 57u, 57u, 57u, 57u, 58u, 58u, 58u, 58u, 58u, 58u, 58u, 59u, 59u, 59u, 59u, 59u, 59u, 59u,
    60u, 60u, 60u, 60u, 60u, 60u, 60u, 61u, 61u, 61u, 61u, 61u, 61u, 61u, 62u, 62u, 62u, 62u, 62u, 62u,
    62u, 63u, 63u, 63u, 63u, 63u, 63u, 63u, 64u, 64u, 64u, 64u, 64u, 64u, 64u, 65u, 65u, 65u, 65u, 65u,
    65u, 65u, 66u, 66u, 66u, 66u, 66u, 66u, 66u, 67u, 67u, 67u, 67u, 67u, 67u, 67u, 68u, 68u, 68u, 68u,
    68u, 68u, 68u, 69u, 69u, 69u, 69u, 69u, 69u, 69u, 70u, 70u, 70u, 70u, 70u, 70u, 70u, 71u, 71u, 71u,
    71u, 71u, 71u, 71u, 72u, 72u, 72u, 72u, 72u, 72u, 72u, 73u, 73u, 73u, 73u, 73u, 73u, 73u, 74u, 74u,
    74u, 74u, 74u, 74u, 74u, 75u, 75u, 75u, 75u, 75u, 75u, 75u, 76u, 76u, 76u, 76u, 76u, 76u, 76u, 77u,
    77u, 77u, 77u, 77u, 77u, 77u, 78u, 78u, 78u, 78u, 78u, 78u, 78u, 79u, 79u, 79u, 79u, 79u, 79u, 79u,
};
static const uint8_t woz_dhgr_x_bit[WOZ_DHGR_PIXELS_X] WOZ_DHGR_UNUSED = {
    1u, 2u, 4u, 8u, 16u, 32u, 64u, 1u, 2u, 4u, 8u, 16u, 32u, 64u, 1u, 2u, 4u, 8u, 16u, 32u,
    64u, 1u, 2u, 4u, 8u, 16u, 32u, 64u, 1u, 2u, 4u, 8u, 16u, 32u, 64u, 1u, 2u, 4u, 8u, 16u,
    32u, 64u, 1u, 2u, 4u, 8u, 16u, 32u, 64u, 1u, 2u, 4u, 8u, 16u, 32u, 64u, 1u, 2u, 4u, 8u,
    16u, 32u, 64u, 1u, 2u, 4u, 8u, 16u, 32u, 64u, 1u, 2u, 4u, 8u, 16u, 32u, 64u, 1u, 2u, 4u,
    8u, 16u, 32u, 64u, 1u, 2u, 4u, 8u, 16u, 32u, 64u, 1u, 2u, 4u, 8u, 16u, 32u, 64u, 1u, 2u,
    4u, 8u, 16u, 32u, 64u, 1u, 2u, 4u, 8u, 16u, 32u, 64u, 1u, 2u, 4u, 8u, 16u, 32u, 64u, 1u,
    2u, 4u, 8u, 16u, 32u, 64u, 1u, 2u, 4u, 8u, 16u, 32u, 64u, 1u, 2u, 4u, 8u, 16u, 32u, 64u,
    1u, 2u, 4u, 8u, 16u, 32u, 64u, 1u, 2u, 4u, 8u, 16u, 32u, 64u, 1u, 2u, 4u, 8u, 16u, 32u,
    64u, 1u, 2u, 4u, 8u, 16u, 32u, 64u, 1u, 2u, 4u, 8u, 16u, 32u, 64u, 1u, 2u, 4u, 8u, 16u,
    32u, 64u, 1u, 2u, 4u, 8u, 16u, 32u, 64u, 1u, 2u, 4u, 8u, 16u, 32u, 64u, 1u, 2u, 4u, 8u,
    16u, 32u, 64u, 1u, 2u, 4u, 8u, 16u, 32u, 64u, 1u, 2u, 4u, 8u, 16u, 32u, 64u, 1u, 2u, 4u,
    8u, 16u, 32u, 64u, 1u, 2u, 4u, 8u, 16u, 32u, 64u, 1u, 2u, 4u, 8u, 16u, 32u, 64u, 1u, 2u,
    4u, 8u, 16u, 32u, 64u, 1u, 2u, 4u, 8u, 16u, 32u, 64u, 1u, 2u, 4u, 8u, 16u, 32u, 64u, 1u,
    2u, 4u, 8u, 16u, 32u, 64u, 1u, 2u, 4u, 8u, 16u, 32u, 64u, 1u, 2u, 4u, 8u, 16u, 32u, 64u,
    1u, 2u, 4u, 8u, 16u, 32u, 64u, 1u, 2u, 4u, 8u, 16u, 32u, 64u, 1u, 2u, 4u, 8u, 16u, 32u,
    64u, 1u, 2u, 4u, 8u, 16u, 32u, 64u, 1u, 2u, 4u, 8u, 16u, 32u, 64u, 1u, 2u, 4u, 8u, 16u,
    32u, 64u, 1u, 2u, 4u, 8u, 16u, 32u, 64u, 1u, 2u, 4u, 8u, 16u, 32u, 64u, 1u, 2u, 4u, 8u,
    16u, 32u, 64u, 1u, 2u, 4u, 8u, 16u, 32u, 64u, 1u, 2u, 4u, 8u, 16u, 32u, 64u, 1u, 2u, 4u,
    8u, 16u, 32u, 64u, 1u, 2u, 4u, 8u, 16u, 32u, 64u, 1u, 2u, 4u, 8u, 16u, 32u, 64u, 1u, 2u,
    4u, 8u, 16u, 32u, 64u, 1u, 2u, 4u, 8u, 16u, 32u, 64u, 1u, 2u, 4u, 8u, 16u, 32u, 64u, 1u,
    2u, 4u, 8u, 16u, 32u, 64u, 1u, 2u, 4u, 8u, 16u, 32u, 64u, 1u, 2u, 4u, 8u, 16u, 32u, 64u,
    1u, 2u, 4u, 8u, 16u, 32u, 64u, 1u, 2u, 4u, 8u, 16u, 32u, 64u, 1u, 2u, 4u, 8u, 16u, 32u,
    64u, 1u, 2u, 4u, 8u, 16u, 32u, 64u, 1u, 2u, 4u, 8u, 16u, 32u, 64u, 1u, 2u, 4u, 8u, 16u,
    32u, 64u, 1u, 2u, 4u, 8u, 16u, 32u, 64u, 1u, 2u, 4u, 8u, 16u, 32u, 64u, 1u, 2u, 4u, 8u,
    16u, 32u, 64u, 1u, 2u, 4u, 8u, 16u, 32u, 64u, 1u, 2u, 4u, 8u, 16u, 32u, 64u, 1u, 2u, 4u,
    8u, 16u, 32u, 64u, 1u, 2u, 4u, 8u, 16u, 32u, 64u, 1u, 2u, 4u, 8u, 16u, 32u, 64u, 1u, 2u,
    4u, 8u, 16u, 32u, 64u, 1u, 2u, 4u, 8u, 16u, 32u, 64u, 1u, 2u, 4u, 8u, 16u, 32u, 64u, 1u,
    2u, 4u, 8u, 16u, 32u, 64u, 1u, 2u, 4u, 8u, 16u, 32u, 64u, 1u, 2u, 4u, 8u, 16u, 32u, 64u,
};
static const uint8_t woz_dhgr_color_group[WOZ_DHGR_COLOR_X] WOZ_DHGR_UNUSED = {
    0u, 0u, 0u, 0u, 0u, 0u, 0u, 1u, 1u, 1u, 1u, 1u, 1u, 1u, 2u, 2u, 2u, 2u, 2u, 2u,
    2u, 3u, 3u, 3u, 3u, 3u, 3u, 3u, 4u, 4u, 4u, 4u, 4u, 4u, 4u, 5u, 5u, 5u, 5u, 5u,
    5u, 5u, 6u, 6u, 6u, 6u, 6u, 6u, 6u, 7u, 7u, 7u, 7u, 7u, 7u, 7u, 8u, 8u, 8u, 8u,
    8u, 8u, 8u, 9u, 9u, 9u, 9u, 9u, 9u, 9u, 10u, 10u, 10u, 10u, 10u, 10u, 10u, 11u, 11u, 11u,
    11u, 11u, 11u, 11u, 12u, 12u, 12u, 12u, 12u, 12u, 12u, 13u, 13u, 13u, 13u, 13u, 13u, 13u, 14u, 14u,
    14u, 14u, 14u, 14u, 14u, 15u, 15u, 15u, 15u, 15u, 15u, 15u, 16u, 16u, 16u, 16u, 16u, 16u, 16u, 17u,
    17u, 17u, 17u, 17u, 17u, 17u, 18u, 18u, 18u, 18u, 18u, 18u, 18u, 19u, 19u, 19u, 19u, 19u, 19u, 19u,
};
static const uint8_t woz_dhgr_color_j[WOZ_DHGR_COLOR_X] WOZ_DHGR_UNUSED = {
    0u, 1u, 2u, 3u, 4u, 5u, 6u, 0u, 1u, 2u, 3u, 4u, 5u, 6u, 0u, 1u, 2u, 3u, 4u, 5u,
    6u, 0u, 1u, 2u, 3u, 4u, 5u, 6u, 0u, 1u, 2u, 3u, 4u, 5u, 6u, 0u, 1u, 2u, 3u, 4u,
    5u, 6u, 0u, 1u, 2u, 3u, 4u, 5u, 6u, 0u, 1u, 2u, 3u, 4u, 5u, 6u, 0u, 1u, 2u, 3u,
    4u, 5u, 6u, 0u, 1u, 2u, 3u, 4u, 5u, 6u, 0u, 1u, 2u, 3u, 4u, 5u, 6u, 0u, 1u, 2u,
    3u, 4u, 5u, 6u, 0u, 1u, 2u, 3u, 4u, 5u, 6u, 0u, 1u, 2u, 3u, 4u, 5u, 6u, 0u, 1u,
    2u, 3u, 4u, 5u, 6u, 0u, 1u, 2u, 3u, 4u, 5u, 6u, 0u, 1u, 2u, 3u, 4u, 5u, 6u, 0u,
    1u, 2u, 3u, 4u, 5u, 6u, 0u, 1u, 2u, 3u, 4u, 5u, 6u, 0u, 1u, 2u, 3u, 4u, 5u, 6u,
};
static const uint8_t woz_dhgr_color_lane[28] WOZ_DHGR_UNUSED = {
    0u, 0u, 0u, 0u, 0u, 0u, 0u, 1u, 1u, 1u, 1u, 1u, 1u, 1u, 2u, 2u, 2u, 2u, 2u, 2u, 2u, 3u, 3u, 3u, 3u, 3u, 3u, 3u,
};
static const uint8_t woz_dhgr_color_mask[28] WOZ_DHGR_UNUSED = {
    1u, 2u, 4u, 8u, 16u, 32u, 64u, 1u, 2u, 4u, 8u, 16u, 32u, 64u,
    1u, 2u, 4u, 8u, 16u, 32u, 64u, 1u, 2u, 4u, 8u, 16u, 32u, 64u,
};

/* ---- fail-closed capability contract ---- */

WOZ_DHGR_INLINE int woz_dhgr_caps_ok(const woz_dhgr_caps_t *caps)
{
    return caps != NULL && caps->enhanced_iie && caps->aux0_80col &&
           caps->kernel_dhgr;
}

WOZ_DHGR_INLINE void woz_dhgr_caps_synthetic(woz_dhgr_caps_t *caps)
{
    if (caps) {
        memset(caps, 0, sizeof(*caps));
        caps->synthetic = 1u;
    }
}

WOZ_DHGR_INLINE int woz_dhgr_marker_profile1(const char *line)
{
    static const char tok[] = WOZ_DHGR_PROFILE1_TOKEN;
    const char *p = line;
    if (!p)
        return 0;
    while (*p) {
        const char *t, *q;
        while (*p && (unsigned char)*p <= ' ')
            ++p;
        if (!*p)
            break;
        q = p;
        t = tok;
        while (*t && *q == *t) {
            ++q;
            ++t;
        }
        if (*t == '\0' && (unsigned char)*q <= ' ')
            return 1;
        while (*p && (unsigned char)*p > ' ')
            ++p;
    }
    return 0;
}

/* Default probe: Enhanced //e + Aux-0/80col + kernel DHGR lease/capability
 * are all kernel-advertised via the token `dhgr_profile=1` in /boot/cmdline
 * (65C02) or explicit WOZ_DHGR_PROFILE1=1 on HOST.  Absent -> EOPNOTSUPP;
 * no hardware switch is touched. */
WOZ_DHGR_INLINE int woz_dhgr_probe_caps(woz_dhgr_caps_t *caps)
{
    if (!caps)
        return -WOZ_DHGR_EINVAL;
    memset(caps, 0, sizeof(*caps));
#if defined(__mos__)
    {
        char buf[128];
        int fd = open("/boot/cmdline", O_RDONLY);
        int n = -1;
        if (fd >= 0) {
            n = (int)read(fd, buf, sizeof(buf) - 1u);
            (void)close(fd);
        }
        if (n > 0) {
            buf[n] = '\0';
            if (woz_dhgr_marker_profile1(buf)) {
                caps->enhanced_iie = 1u;
                caps->aux0_80col = 1u;
                caps->kernel_dhgr = 1u;
                return 0;
            }
        }
    }
#else
    {
        const char *v = getenv(WOZ_DHGR_PROFILE1_ENV);
        if (v && v[0] == '1' && v[1] == '\0') {
            caps->enhanced_iie = 1u;
            caps->aux0_80col = 1u;
            caps->kernel_dhgr = 1u;
            return 0;
        }
    }
#endif
    return -WOZ_DHGR_EOPNOTSUPP;
}

/* ---- hole / buffer helpers ---- */

WOZ_DHGR_INLINE int woz_dhgr_hole_offset(int block, int i)
{
    return block * 0x80 + (int)WOZ_DHGR_HOLE_BASE + i;
}

WOZ_DHGR_INLINE uint8_t woz_dhgr_hole_sentinel(int off)
{
    return (uint8_t)(0xA5u ^ (uint8_t)(off & 0xFF));
}

WOZ_DHGR_INLINE int woz_dhgr_buf_ok(const woz_dhgr_t *d)
{
    return d != NULL && d->main != NULL && d->aux != NULL;
}

WOZ_DHGR_INLINE void woz_dhgr_hole_init_bank(uint8_t *page, uint8_t visible_fill)
{
    int i, b, j;
    if (!page)
        return;
    for (i = 0; i < (int)WOZ_DHGR_BYTES; ++i)
        page[i] = visible_fill;
    for (b = 0; b < (int)WOZ_DHGR_HOLE_BLOCKS; ++b)
        for (j = 0; j < (int)WOZ_DHGR_HOLE_BYTES; ++j) {
            int off = woz_dhgr_hole_offset(b, j);
            page[off] = woz_dhgr_hole_sentinel(off);
        }
}

WOZ_DHGR_INLINE int woz_dhgr_holes_intact_bank(const uint8_t *page)
{
    int b, j;
    if (!page)
        return 0;
    for (b = 0; b < (int)WOZ_DHGR_HOLE_BLOCKS; ++b)
        for (j = 0; j < (int)WOZ_DHGR_HOLE_BYTES; ++j) {
            int off = woz_dhgr_hole_offset(b, j);
            if (page[off] != woz_dhgr_hole_sentinel(off))
                return 0;
        }
    return 1;
}

WOZ_DHGR_INLINE int woz_dhgr_holes_zero_bank(const uint8_t *page)
{
    int b, j;
    if (!page)
        return 0;
    for (b = 0; b < (int)WOZ_DHGR_HOLE_BLOCKS; ++b)
        for (j = 0; j < (int)WOZ_DHGR_HOLE_BYTES; ++j)
            if (page[woz_dhgr_hole_offset(b, j)] != 0u)
                return 0;
    return 1;
}

/* Clear all visible bytes in both banks; screen holes are NEVER written. */
WOZ_DHGR_INLINE int woz_dhgr_clear(woz_dhgr_t *d)
{
    int y, x;
    if (!woz_dhgr_buf_ok(d))
        return -WOZ_DHGR_EINVAL;
    for (y = 0; y < (int)WOZ_DHGR_ROWS; ++y) {
        uint16_t off = woz_dhgr_row_off[y];
        for (x = 0; x < (int)WOZ_DHGR_ROW_BYTES; ++x) {
            d->main[off + (uint16_t)x] = 0u;
            d->aux[off + (uint16_t)x] = 0u;
        }
    }
    return 0;
}

/* ---- monochrome 560x192 primitives ---- */

WOZ_DHGR_INLINE int woz_dhgr_putpixel_mono(woz_dhgr_t *d, int x, int y, int on)
{
    uint16_t row, off;
    uint8_t b, bit;
    uint8_t *p;
    if (!woz_dhgr_buf_ok(d))
        return -WOZ_DHGR_EINVAL;
    if (x < 0 || x >= (int)WOZ_DHGR_PIXELS_X ||
        y < 0 || y >= (int)WOZ_DHGR_ROWS)
        return -WOZ_DHGR_EINVAL;
    row = woz_dhgr_row_off[y];
    b = woz_dhgr_x_byte[x];
    bit = woz_dhgr_x_bit[x];
    off = (uint16_t)(row + (uint16_t)(b >> 1));
    p = ((b & 1u) == 0u) ? &d->aux[off] : &d->main[off];
    if (on)
        *p = (uint8_t)((*p | bit) & 0x7Fu);
    else
        *p = (uint8_t)(*p & (uint8_t)(~bit) & 0x7Fu);
    return 0;
}

WOZ_DHGR_INLINE int woz_dhgr_line_mono(woz_dhgr_t *d, int x0, int y0,
                                       int x1, int y1)
{
    int dx, dy, sx, sy, err;
    if (!woz_dhgr_buf_ok(d))
        return -WOZ_DHGR_EINVAL;
    if (x0 < -1024 || x0 > 1583 || x1 < -1024 || x1 > 1583 ||
        y0 < -1024 || y0 > 1215 || y1 < -1024 || y1 > 1215)
        return -WOZ_DHGR_EINVAL;
    dx = x1 - x0; dy = y1 - y0;
    sx = dx < 0 ? -1 : 1;
    sy = dy < 0 ? -1 : 1;
    if (dx < 0) dx = -dx;
    if (dy < 0) dy = -dy;
    err = dx - dy;
    for (;;) {
        (void)woz_dhgr_putpixel_mono(d, x0, y0, 1);
        if (x0 == x1 && y0 == y1)
            break;
        {
            int e2 = err * 2;
            if (e2 > -dy) { err -= dy; x0 += sx; }
            if (e2 < dx) { err += dx; y0 += sy; }
        }
    }
    return 0;
}

/* ---- 140x192 16-colour primitives ---- */

WOZ_DHGR_INLINE int woz_dhgr_putpixel_color16(woz_dhgr_t *d, int x, int y, int c)
{
    uint16_t row;
    uint8_t g, j, b, lane, mask;
    int bit;
    if (!woz_dhgr_buf_ok(d))
        return -WOZ_DHGR_EINVAL;
    if (x < 0 || x >= (int)WOZ_DHGR_COLOR_X ||
        y < 0 || y >= (int)WOZ_DHGR_ROWS || c < 0 || c >= (int)WOZ_DHGR_COLORS)
        return -WOZ_DHGR_EINVAL;
    row = woz_dhgr_row_off[y];
    g = woz_dhgr_color_group[x];
    j = woz_dhgr_color_j[x];
    for (bit = 0; bit < 4; ++bit) {
        uint16_t off;
        uint8_t *p;
        int pb = (int)j * 4 + bit;
        lane = woz_dhgr_color_lane[pb];
        mask = woz_dhgr_color_mask[pb];
        off = (uint16_t)(row + (uint16_t)((g << 1) + ((lane >= 2u) ? 1u : 0u)));
        p = ((lane == 0u || lane == 2u)) ? &d->aux[off] : &d->main[off];
        b = (uint8_t)(((unsigned)c >> (3 - bit)) & 1u);
        if (b)
            *p = (uint8_t)(*p | mask);
        else
            *p = (uint8_t)(*p & (uint8_t)~mask);
        *p &= 0x7Fu; /* bit 7 unused/0 */
    }
    return 0;
}

/* ---- deterministic test patterns ---- */

WOZ_DHGR_INLINE int woz_dhgr_pattern_mono_alt(woz_dhgr_t *d)
{
    int y, i, rc;
    if (!woz_dhgr_buf_ok(d))
        return -WOZ_DHGR_EINVAL;
    rc = woz_dhgr_clear(d);
    if (rc != 0)
        return rc;
    for (y = 0; y < (int)WOZ_DHGR_ROWS; ++y) {
        uint16_t row = woz_dhgr_row_off[y];
        for (i = 0; i < (int)WOZ_DHGR_ROW_BYTES; ++i) {
            int odd = (i + y) & 1;
            uint8_t auxv = odd ? 0x2Au : 0x55u;
            uint8_t mainv = odd ? 0x55u : 0x2Au;
            d->aux[row + (uint16_t)i] = auxv;
            d->main[row + (uint16_t)i] = mainv;
        }
    }
    return 0;
}

WOZ_DHGR_INLINE int woz_dhgr_pattern_color16_bars(woz_dhgr_t *d)
{
    int y, g, rc;
    if (!woz_dhgr_buf_ok(d))
        return -WOZ_DHGR_EINVAL;
    rc = woz_dhgr_clear(d);
    if (rc != 0)
        return rc;
    for (y = 0; y < (int)WOZ_DHGR_ROWS; ++y) {
        uint16_t row = woz_dhgr_row_off[y];
        for (g = 0; g < 20; ++g) {
            int c = (4 * g) / 5;
            uint16_t off = (uint16_t)(row + (uint16_t)(g * 2));
            d->aux[off] = woz_dhgr_color_pat[c][0];
            d->main[off] = woz_dhgr_color_pat[c][1];
            d->aux[off + 1u] = woz_dhgr_color_pat[c][2];
            d->main[off + 1u] = woz_dhgr_color_pat[c][3];
        }
    }
    return 0;
}

/* Rotating deterministic WozGL CPU-reference wireframe onto 560x192 mono.
 * mesh: WOZ_DHGR_MESH_CUBE (0) or WOZ_DHGR_MESH_TORUS32 (2).  Angles in
 * 1/256 turns; projection is wpu_geom_ref_project at 560x192, 1:1. */
WOZ_DHGR_INLINE int woz_dhgr_wireframe_mesh(woz_dhgr_t *d, uint8_t mesh,
                                            uint8_t ax, uint8_t ay, uint8_t az)
{
    uint8_t pts[WPU_GEOM_MAX_VERTS * 4u];
    uint8_t mi, i;
    int rc;
    const wpu_geom_mesh_t *m;
    if (!woz_dhgr_buf_ok(d))
        return -WOZ_DHGR_EINVAL;
    if (mesh == WOZ_DHGR_MESH_CUBE)
        mi = 0u;
    else if (mesh == WOZ_DHGR_MESH_TORUS32)
        mi = 2u;
    else
        return -WOZ_DHGR_EINVAL;
    rc = woz_dhgr_clear(d);
    if (rc != 0)
        return rc;
    m = &wpu_geom_meshes[mi];
    wpu_geom_ref_project(m->v, m->nv, ax, ay, az,
                         (int)WOZ_DHGR_PIXELS_X, (int)WOZ_DHGR_ROWS, 1, 1, pts);
    for (i = 0; i < m->ne; ++i) {
        const uint8_t *a = &pts[(unsigned)m->e[i][0] * 4u];
        const uint8_t *b = &pts[(unsigned)m->e[i][1] * 4u];
        int x0 = (int)(a[0] | ((unsigned)(a[3] & 3u) << 8));
        int y0 = (int)a[1];
        int x1 = (int)(b[0] | ((unsigned)(b[3] & 3u) << 8));
        int y1 = (int)b[1];
        (void)woz_dhgr_line_mono(d, x0, y0, x1, y1);
    }
    for (i = 0; i < m->nv; ++i) {
        const uint8_t *a = &pts[(unsigned)i * 4u];
        int x0 = (int)(a[0] | ((unsigned)(a[3] & 3u) << 8));
        int y0 = (int)a[1];
        (void)woz_dhgr_putpixel_mono(d, x0, y0, 1);
    }
    return 0;
}

/* ---- deterministic visible CRC32 (holes excluded) ---- */

WOZ_DHGR_INLINE uint32_t woz_dhgr_crc32_update(uint32_t crc, const uint8_t *p,
                                               size_t n)
{
    size_t i;
    int k;
    crc = ~crc;
    for (i = 0; i < n; ++i) {
        crc ^= (uint32_t)p[i];
        for (k = 0; k < 8; ++k)
            crc = (crc >> 1) ^ (0xEDB88320u & (uint32_t)(-(int32_t)(crc & 1u)));
    }
    return ~crc;
}

WOZ_DHGR_INLINE uint32_t woz_dhgr_crc32_visible_bank(const uint8_t *page)
{
    uint32_t crc = 0u;
    int y;
    if (!page)
        return 0u;
    for (y = 0; y < (int)WOZ_DHGR_ROWS; ++y) {
        const uint8_t *row = page + woz_dhgr_row_off[y];
        crc = woz_dhgr_crc32_update(crc, row, WOZ_DHGR_ROW_BYTES);
    }
    return crc;
}

/* ---- guarded hardware switch sequences (kernel lease required) ----
 *
 * Enter writes (7): PAGE2OFF ($C054), CLR80STORE ($C000), HIRESON ($C057),
 * 80COL on ($C00D), AN3 low / DHGR ($C05E), TXTCLR ($C050), MIXCLR ($C052).
 * Leave writes (8): PAGE2OFF, CLR80STORE, AN3 high ($C05F), TXTSET ($C051),
 * MIXCLR, HIRESOFF ($C056), CLR/SET80COL ($C00C/$C00D), then CLR/SET80STORE
 * ($C000/$C001). Only RD80STORE ($C018) and RD80COL ($C01F) are saved and
 * restored by leave. If bus->read is NULL, enter saves no state (saved80 and
 * saved_col80 stay 0), so leave restores the canonical 40-column CLR80STORE
 * text state. Leave is idempotent after clearing entered/caps_ok.
 */

typedef struct {
    uint8_t entered;
    uint8_t saved80;
    uint8_t saved_col80;
    uint8_t caps_ok;
} woz_dhgr_saved_t;

typedef struct {
    uint8_t (*read)(uint16_t addr, void *ctx);
    void (*write)(uint16_t addr, uint8_t value, void *ctx);
    void *ctx;
} woz_dhgr_bus_t;

WOZ_DHGR_INLINE int woz_dhgr_enter_bus(woz_dhgr_saved_t *st,
                                       const woz_dhgr_caps_t *caps,
                                       const woz_dhgr_bus_t *bus)
{
    if (!st)
        return -WOZ_DHGR_EINVAL;
    memset(st, 0, sizeof(*st));
    if (!bus || !bus->write)
        return -WOZ_DHGR_EINVAL;
    if (!woz_dhgr_caps_ok(caps))
        return -WOZ_DHGR_EOPNOTSUPP; /* zero switch writes */
    if (bus->read) {
        st->saved80 = bus->read(0xC018u, bus->ctx);
        st->saved_col80 = bus->read(0xC01Fu, bus->ctx);
    }
    bus->write(0xC054u, 0u, bus->ctx); /* PAGE2OFF before CLR80STORE */
    bus->write(0xC000u, 0u, bus->ctx); /* CLR80STORE */
    bus->write(0xC057u, 0u, bus->ctx); /* HIRESON */
    bus->write(0xC00Du, 0u, bus->ctx); /* 80COL on */
    bus->write(0xC05Eu, 0u, bus->ctx); /* AN3 low -> DHGR */
    bus->write(0xC050u, 0u, bus->ctx); /* TXTCLR */
    bus->write(0xC052u, 0u, bus->ctx); /* MIXCLR */
    st->entered = 1u;
    st->caps_ok = 1u;
    return 0;
}

WOZ_DHGR_INLINE void woz_dhgr_leave_bus(woz_dhgr_saved_t *st,
                                        const woz_dhgr_bus_t *bus)
{
    if (!st || !bus || !bus->write || !st->entered || !st->caps_ok)
        return;
    bus->write(0xC054u, 0u, bus->ctx); /* PAGE2OFF */
    bus->write(0xC000u, 0u, bus->ctx); /* CLR80STORE */
    bus->write(0xC05Fu, 0u, bus->ctx); /* AN3 high */
    bus->write(0xC051u, 0u, bus->ctx); /* TXTSET */
    bus->write(0xC052u, 0u, bus->ctx); /* MIXCLR */
    bus->write(0xC056u, 0u, bus->ctx); /* HIRESOFF */
    bus->write((st->saved_col80 & 0x80u) ? 0xC00Du : 0xC00Cu, 0u, bus->ctx);
    bus->write((st->saved80 & 0x80u) ? 0xC001u : 0xC000u, 0u, bus->ctx);
    st->entered = 0u;
}

#endif /* MAUX_WOZ_DHGR_H */
