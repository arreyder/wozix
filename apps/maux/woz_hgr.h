/* woz_hgr.h -- Native Apple //e 280x192 Hi-Res graphics presentation layer.
 *
 * A2-4285 (gh#110/gh#118/gh#70): pure C99 / LLVM-MOS header shared by the
 * host reference and real 65C02 builds.  It is deliberately compute-free:
 * a caller (CPU WozGL, future Slot-1 Pico geometry, future RP2350 FIFO dirty
 * spans) owns pixels/spans; this header owns the exact Apple //e HGR address
 * geometry, byte/bit tables, clipping-safe Bresenham lines, page clear, the
 * A2-4243/A2-4249 dirty-span stream decoder, and the fail-closed hardware
 * display guard.
 *
 * Memory map:
 *   Page 1: $2000-$3FFF (8192 bytes)    Page 2: $4000-$5FFF (8192 bytes)
 *   Visible rows: 192, 40 visible bytes per row = 7680 bytes.
 *   Row base offset (exact Apple //e interleave, precomputed in
 *   woz_hgr_row_off[192]):
 *     ((y & 7) << 10) | (((y >> 3) & 7) << 7) | ((y >> 6) * 40)
 *   Each 128-byte block has 8 screen-hole bytes at +$78..+$7F (64 blocks =
 *   512 holes).  NO function here ever writes a hole byte.
 *
 * Pixels: 280 horizontal pixels, 7 per byte on a 1-bit boundary.  x = 0..279
 * maps via precomputed woz_hgr_x_byte[280] (= x/7) and woz_hgr_x_bit[280]
 * (= 1 << (x % 7)); there is ZERO runtime division in the pixel path.
 * x=255 is byte 36 bit 3, x=256 is byte 36 bit 4, and x=279 is byte 39
 * bit 6; all three are explicit hgrtest markers.  Bit 7 is preserved by
 * default (WOZ_HGR_BIT7_KEEP) and can be forced with SET/CLEAR.
 *
 * Fail-closed HGR memory/display guard (CRITICAL):
 *   On Profile-0 Wozix kernels the flat kernel occupies $2000-$A3E4, so
 *   writing $2000-$5FFF or touching the HGR switches would corrupt live
 *   kernel memory.  NEVER enter HGR unless either:
 *     (a) the kernel reports Profile-1 HGR memory free, or
 *     (b) an explicit synthetic/offline test mode (--buffer) is selected.
 *   The default capability probe reads /boot/cmdline on 65C02 and recognizes
 *   only the whitespace-separated marker token `hgr_profile=1` (a kernel-
 *   controlled marker for the future Option-C Profile-1 image).  On HOST,
 *   where there is no kernel, the offline probe accepts the explicit test
 *   environment variable WOZ_HGR_PROFILE1=1; it too fails closed otherwise.
 *   A missing/unreadable/Profile-0 marker returns -WOZ_HGR_EOPNOTSUPP (-95)
 *   and woz_hgr_enter_bus() performs ZERO bus reads/writes in that case.
 *   Synthetic mode is only for host/emulator --buffer/offline tests.
 *
 * Hardware switches (woz_hgr_enter / flip / leave; caller keeps IRQs as
 * required by the kernel integration contract):
 *   enter: CLR80STORE ($C000) -> PAGE1 ($C054) -> HIRES ($C057) ->
 *          MIXCLR ($C052) -> TXTCLR ($C050)
 *   flip:  page 1 -> $C054, page 2 -> $C055 ONLY (no 80STORE; with 80STORE=0
 *          DISPLAY_PAGE2 = PAGE2, so Page-2 snap cannot happen)
 *   leave: PAGE1 ($C054) -> LORES ($C056) -> TXTON ($C051), then restore
 *          SET80STORE ($C001) if saved RD80STORE ($C018) bit 7 was set
 *          (after HIRES/PAGE2 are cleared, per kernel-abi softswitch restore)
 *   woz_hgr_leave_bus() writes nothing when enter failed or already left.
 *   hgrtest installs SIGINT/SIGTERM/SIGHUP handlers that set a stop flag;
 *   every normal/error/signal exit path calls woz_hgr_present_leave().
 *
 * Dirty-span stream (exact A2-4243/A2-4249 wire format), nspans back-to-back:
 *   header 4 bytes: row_lo, row_hi (0), byte_off (0..39), len (1..40-byte_off)
 *   payload: len bytes copied to page + row_off[row] + byte_off.
 *   A non-empty stream ends with the 4-byte EOF sentinel
 *   {0xFF, 0xFF, 0x00, 0x00} (row=0xFFFF, byte_off=0, len=0); it terminates
 *   woz_hgr_blit_spans()/woz_hgr_blit_spans_ram() cleanly with 0.  Legacy
 *   EOF-free streams ending exactly at the callback EOF or buffer len are
 *   still accepted.  Any other row >= 192 or len == 0 remains fail-closed
 *   -WOZ_HGR_EINVAL.
 *   woz_hgr_blit_spans(page, getc, ctx, bit7) consumes a callback stream
 *   (e.g. Slot-1 RP2350 FIFO $C090-$C09F later); woz_hgr_blit_spans_ram()
 *   consumes a memory buffer.  Invalid headers return -WOZ_HGR_EINVAL,
 *   premature bytes (truncated header/payload) return -WOZ_HGR_EIO; each
 *   span is buffered before write so a truncated span never leaves a partial
 *   row mutation.  Screen holes and bytes outside each span are untouched.
 *   bit7 is KEEP/SET/CLEAR.
 *
 * Page-grouped PG stream (A2-4318 frozen contract, wire_mode=1 control is
 * the V1 span format above): 1-byte group header with bit7=EOF (0x80
 * canonical sentinel, stops decoding cleanly), bit6 bank (HGR rejects 1),
 * bit5 reserved (rejects 1), bits0-4 page_idx (0..31 -> 256 B page); ops
 * until 0x00 end-group: cmd 0x01..0x18 = RUN k (y_start + k visible
 * payload bytes, k <= 24), cmd 0x81..0x90 = PAIRS n (n <= 16 (y,value)
 * pairs). RUN/PAIRS reject screen-hole offsets ((y & 0x7F) >= 0x78) and
 * page wrap/overflow with -WOZ_HGR_EINVAL and write no partial op;
 * truncated ops/missing EOF return -WOZ_HGR_EIO; invalid cmd/bit6/bit5
 * return -WOZ_HGR_EINVAL. woz_hgr_blit_pg() consumes a callback stream and
 * woz_hgr_blit_pg_ram() a complete RAM stream; both return the number of
 * RUN/PAIRS ops applied (>= 0) or a negative error.
 *
 * Userland page buffers / presentation decoupling (A2-4288):
 *   On Wozix, userland executes in its own RamWorks aux bank with
 *   RAMRDON/RAMWRTON=1; $2000-$5FFF in that bank is userland code/data/heap,
 *   NOT Main RAM HGR video memory.  Therefore NO helper here dereferences
 *   hardcoded $2000/$4000.  Every raster/pattern/line/span helper writes
 *   only into a caller-owned uint8_t *page_buf (8,192 bytes in normal
 *   userland BSS/heap).  Presentation into Main RAM $2000-$5FFF plus
 *   $C054/$C055 page flip is decoupled behind woz_hgr_present_ops_t:
 *     - woz_hgr_switch_ops_init() backs enter/flip/leave with canonical
 *       woz_hgr_enter_bus/flip_bus/leave_bus switch sequences over a mock
 *       or real $C0xx bus (guard still fail-closed EOPNOTSUPP, zero bus
 *       accesses when Profile-1/synthetic caps absent);
 *     - woz_hgr_buffer_ops_init() backs presentation with two caller-owned
 *       RAM buffers (host tests and 65C02 --buffer mode; ZERO $C0xx/
 *       $2000/$4000 accesses);
 *     - Option C PR3 supplies its own ops whose present_spans callback uses
 *       the kernel HGR present/span-blit syscall to copy into Main RAM.
 *   woz_hgr_hole_init()/woz_hgr_holes_intact() initialize/check the 512
 *   screen-hole sentinel bytes (0xA5 ^ off_lo) on a caller-owned buffer.
 */
#ifndef MAUX_WOZ_HGR_H
#define MAUX_WOZ_HGR_H

#include <stdint.h>
#include <stddef.h>
#include <string.h>

#if defined(__GNUC__) || defined(__clang__)
#define WOZ_HGR_UNUSED __attribute__((unused))
#define WOZ_HGR_INLINE static inline __attribute__((unused))
#define WOZ_HGR_NOINLINE static __attribute__((noinline, unused))
#else
#define WOZ_HGR_UNUSED
#define WOZ_HGR_INLINE static inline
#define WOZ_HGR_NOINLINE static
#endif

#if defined(__mos__)
#include <fcntl.h>
#include <unistd.h>
#include <maux.h>
#else
#include <stdlib.h>
#endif

#define WOZ_HGR_ROWS       192u
#define WOZ_HGR_ROW_BYTES  40u
#define WOZ_HGR_BYTES      8192u
#define WOZ_HGR_PIXELS_X   280u
#define WOZ_HGR_SPAN_HDR   4u
#define WOZ_HGR_SPAN_MAX   255u
#define WOZ_HGR_PG_MAX_RUN   24u
#define WOZ_HGR_PG_MAX_PAIRS 16u

#define WOZ_HGR_PAGE1_ADDR 0x2000u
#define WOZ_HGR_PAGE2_ADDR 0x4000u
#define WOZ_HGR_PROFILE1_TOKEN "hgr_profile=1"
#define WOZ_HGR_PROFILE1_ENV   "WOZ_HGR_PROFILE1"

/* Negative errno-style return codes.  WOZ_HGR_EOPNOTSUPP is the Linux value
 * (95), used on both host and 65C02 so guests/hosts print the same guard. */
#define WOZ_HGR_EIO        5
#define WOZ_HGR_EINVAL     22
#define WOZ_HGR_EOPNOTSUPP 95

#define WOZ_HGR_BIT7_KEEP  0u
#define WOZ_HGR_BIT7_SET   1u
#define WOZ_HGR_BIT7_CLEAR 2u

#define WOZ_HGR_HOLE_BASE  0x78
#define WOZ_HGR_HOLE_BYTES 8
#define WOZ_HGR_HOLE_BLOCKS 64

/* Precomputed 192-entry Apple //e HGR row base offsets. */
static const uint16_t woz_hgr_row_off[WOZ_HGR_ROWS] WOZ_HGR_UNUSED = {
    0x0000u, 0x0400u, 0x0800u, 0x0C00u, 0x1000u, 0x1400u, 0x1800u, 0x1C00u,
    0x0080u, 0x0480u, 0x0880u, 0x0C80u, 0x1080u, 0x1480u, 0x1880u, 0x1C80u,
    0x0100u, 0x0500u, 0x0900u, 0x0D00u, 0x1100u, 0x1500u, 0x1900u, 0x1D00u,
    0x0180u, 0x0580u, 0x0980u, 0x0D80u, 0x1180u, 0x1580u, 0x1980u, 0x1D80u,
    0x0200u, 0x0600u, 0x0A00u, 0x0E00u, 0x1200u, 0x1600u, 0x1A00u, 0x1E00u,
    0x0280u, 0x0680u, 0x0A80u, 0x0E80u, 0x1280u, 0x1680u, 0x1A80u, 0x1E80u,
    0x0300u, 0x0700u, 0x0B00u, 0x0F00u, 0x1300u, 0x1700u, 0x1B00u, 0x1F00u,
    0x0380u, 0x0780u, 0x0B80u, 0x0F80u, 0x1380u, 0x1780u, 0x1B80u, 0x1F80u,
    0x0028u, 0x0428u, 0x0828u, 0x0C28u, 0x1028u, 0x1428u, 0x1828u, 0x1C28u,
    0x00A8u, 0x04A8u, 0x08A8u, 0x0CA8u, 0x10A8u, 0x14A8u, 0x18A8u, 0x1CA8u,
    0x0128u, 0x0528u, 0x0928u, 0x0D28u, 0x1128u, 0x1528u, 0x1928u, 0x1D28u,
    0x01A8u, 0x05A8u, 0x09A8u, 0x0DA8u, 0x11A8u, 0x15A8u, 0x19A8u, 0x1DA8u,
    0x0228u, 0x0628u, 0x0A28u, 0x0E28u, 0x1228u, 0x1628u, 0x1A28u, 0x1E28u,
    0x02A8u, 0x06A8u, 0x0AA8u, 0x0EA8u, 0x12A8u, 0x16A8u, 0x1AA8u, 0x1EA8u,
    0x0328u, 0x0728u, 0x0B28u, 0x0F28u, 0x1328u, 0x1728u, 0x1B28u, 0x1F28u,
    0x03A8u, 0x07A8u, 0x0BA8u, 0x0FA8u, 0x13A8u, 0x17A8u, 0x1BA8u, 0x1FA8u,
    0x0050u, 0x0450u, 0x0850u, 0x0C50u, 0x1050u, 0x1450u, 0x1850u, 0x1C50u,
    0x00D0u, 0x04D0u, 0x08D0u, 0x0CD0u, 0x10D0u, 0x14D0u, 0x18D0u, 0x1CD0u,
    0x0150u, 0x0550u, 0x0950u, 0x0D50u, 0x1150u, 0x1550u, 0x1950u, 0x1D50u,
    0x01D0u, 0x05D0u, 0x09D0u, 0x0DD0u, 0x11D0u, 0x15D0u, 0x19D0u, 0x1DD0u,
    0x0250u, 0x0650u, 0x0A50u, 0x0E50u, 0x1250u, 0x1650u, 0x1A50u, 0x1E50u,
    0x02D0u, 0x06D0u, 0x0AD0u, 0x0ED0u, 0x12D0u, 0x16D0u, 0x1AD0u, 0x1ED0u,
    0x0350u, 0x0750u, 0x0B50u, 0x0F50u, 0x1350u, 0x1750u, 0x1B50u, 0x1F50u,
    0x03D0u, 0x07D0u, 0x0BD0u, 0x0FD0u, 0x13D0u, 0x17D0u, 0x1BD0u, 0x1FD0u
};

/* Precomputed byte index x/7 (no runtime division on 65C02). */
static const uint8_t woz_hgr_x_byte[WOZ_HGR_PIXELS_X] WOZ_HGR_UNUSED = {
    0u, 0u, 0u, 0u, 0u, 0u, 0u, 1u, 1u, 1u, 1u, 1u, 1u, 1u,
    2u, 2u, 2u, 2u, 2u, 2u, 2u, 3u, 3u, 3u, 3u, 3u, 3u, 3u,
    4u, 4u, 4u, 4u, 4u, 4u, 4u, 5u, 5u, 5u, 5u, 5u, 5u, 5u,
    6u, 6u, 6u, 6u, 6u, 6u, 6u, 7u, 7u, 7u, 7u, 7u, 7u, 7u,
    8u, 8u, 8u, 8u, 8u, 8u, 8u, 9u, 9u, 9u, 9u, 9u, 9u, 9u,
    10u, 10u, 10u, 10u, 10u, 10u, 10u, 11u, 11u, 11u, 11u, 11u, 11u, 11u,
    12u, 12u, 12u, 12u, 12u, 12u, 12u, 13u, 13u, 13u, 13u, 13u, 13u, 13u,
    14u, 14u, 14u, 14u, 14u, 14u, 14u, 15u, 15u, 15u, 15u, 15u, 15u, 15u,
    16u, 16u, 16u, 16u, 16u, 16u, 16u, 17u, 17u, 17u, 17u, 17u, 17u, 17u,
    18u, 18u, 18u, 18u, 18u, 18u, 18u, 19u, 19u, 19u, 19u, 19u, 19u, 19u,
    20u, 20u, 20u, 20u, 20u, 20u, 20u, 21u, 21u, 21u, 21u, 21u, 21u, 21u,
    22u, 22u, 22u, 22u, 22u, 22u, 22u, 23u, 23u, 23u, 23u, 23u, 23u, 23u,
    24u, 24u, 24u, 24u, 24u, 24u, 24u, 25u, 25u, 25u, 25u, 25u, 25u, 25u,
    26u, 26u, 26u, 26u, 26u, 26u, 26u, 27u, 27u, 27u, 27u, 27u, 27u, 27u,
    28u, 28u, 28u, 28u, 28u, 28u, 28u, 29u, 29u, 29u, 29u, 29u, 29u, 29u,
    30u, 30u, 30u, 30u, 30u, 30u, 30u, 31u, 31u, 31u, 31u, 31u, 31u, 31u,
    32u, 32u, 32u, 32u, 32u, 32u, 32u, 33u, 33u, 33u, 33u, 33u, 33u, 33u,
    34u, 34u, 34u, 34u, 34u, 34u, 34u, 35u, 35u, 35u, 35u, 35u, 35u, 35u,
    36u, 36u, 36u, 36u, 36u, 36u, 36u, 37u, 37u, 37u, 37u, 37u, 37u, 37u,
    38u, 38u, 38u, 38u, 38u, 38u, 38u, 39u, 39u, 39u, 39u, 39u, 39u, 39u
};

/* Precomputed pixel mask 1 << (x % 7). */
static const uint8_t woz_hgr_x_bit[WOZ_HGR_PIXELS_X] WOZ_HGR_UNUSED = {
    0x01u, 0x02u, 0x04u, 0x08u, 0x10u, 0x20u, 0x40u, 0x01u, 0x02u, 0x04u, 0x08u, 0x10u, 0x20u, 0x40u,
    0x01u, 0x02u, 0x04u, 0x08u, 0x10u, 0x20u, 0x40u, 0x01u, 0x02u, 0x04u, 0x08u, 0x10u, 0x20u, 0x40u,
    0x01u, 0x02u, 0x04u, 0x08u, 0x10u, 0x20u, 0x40u, 0x01u, 0x02u, 0x04u, 0x08u, 0x10u, 0x20u, 0x40u,
    0x01u, 0x02u, 0x04u, 0x08u, 0x10u, 0x20u, 0x40u, 0x01u, 0x02u, 0x04u, 0x08u, 0x10u, 0x20u, 0x40u,
    0x01u, 0x02u, 0x04u, 0x08u, 0x10u, 0x20u, 0x40u, 0x01u, 0x02u, 0x04u, 0x08u, 0x10u, 0x20u, 0x40u,
    0x01u, 0x02u, 0x04u, 0x08u, 0x10u, 0x20u, 0x40u, 0x01u, 0x02u, 0x04u, 0x08u, 0x10u, 0x20u, 0x40u,
    0x01u, 0x02u, 0x04u, 0x08u, 0x10u, 0x20u, 0x40u, 0x01u, 0x02u, 0x04u, 0x08u, 0x10u, 0x20u, 0x40u,
    0x01u, 0x02u, 0x04u, 0x08u, 0x10u, 0x20u, 0x40u, 0x01u, 0x02u, 0x04u, 0x08u, 0x10u, 0x20u, 0x40u,
    0x01u, 0x02u, 0x04u, 0x08u, 0x10u, 0x20u, 0x40u, 0x01u, 0x02u, 0x04u, 0x08u, 0x10u, 0x20u, 0x40u,
    0x01u, 0x02u, 0x04u, 0x08u, 0x10u, 0x20u, 0x40u, 0x01u, 0x02u, 0x04u, 0x08u, 0x10u, 0x20u, 0x40u,
    0x01u, 0x02u, 0x04u, 0x08u, 0x10u, 0x20u, 0x40u, 0x01u, 0x02u, 0x04u, 0x08u, 0x10u, 0x20u, 0x40u,
    0x01u, 0x02u, 0x04u, 0x08u, 0x10u, 0x20u, 0x40u, 0x01u, 0x02u, 0x04u, 0x08u, 0x10u, 0x20u, 0x40u,
    0x01u, 0x02u, 0x04u, 0x08u, 0x10u, 0x20u, 0x40u, 0x01u, 0x02u, 0x04u, 0x08u, 0x10u, 0x20u, 0x40u,
    0x01u, 0x02u, 0x04u, 0x08u, 0x10u, 0x20u, 0x40u, 0x01u, 0x02u, 0x04u, 0x08u, 0x10u, 0x20u, 0x40u,
    0x01u, 0x02u, 0x04u, 0x08u, 0x10u, 0x20u, 0x40u, 0x01u, 0x02u, 0x04u, 0x08u, 0x10u, 0x20u, 0x40u,
    0x01u, 0x02u, 0x04u, 0x08u, 0x10u, 0x20u, 0x40u, 0x01u, 0x02u, 0x04u, 0x08u, 0x10u, 0x20u, 0x40u,
    0x01u, 0x02u, 0x04u, 0x08u, 0x10u, 0x20u, 0x40u, 0x01u, 0x02u, 0x04u, 0x08u, 0x10u, 0x20u, 0x40u,
    0x01u, 0x02u, 0x04u, 0x08u, 0x10u, 0x20u, 0x40u, 0x01u, 0x02u, 0x04u, 0x08u, 0x10u, 0x20u, 0x40u,
    0x01u, 0x02u, 0x04u, 0x08u, 0x10u, 0x20u, 0x40u, 0x01u, 0x02u, 0x04u, 0x08u, 0x10u, 0x20u, 0x40u,
    0x01u, 0x02u, 0x04u, 0x08u, 0x10u, 0x20u, 0x40u, 0x01u, 0x02u, 0x04u, 0x08u, 0x10u, 0x20u, 0x40u
};

/* ---- capabilities / fail-closed guard ---- */

typedef struct {
    uint8_t profile1;   /* kernel Profile-1 HGR free marker observed */
    uint8_t synthetic;  /* explicit host/emulator --buffer/offline synthetic mode */
} woz_hgr_caps_t;

WOZ_HGR_INLINE int woz_hgr_caps_ok(const woz_hgr_caps_t *caps)
{
    return caps != NULL && (caps->profile1 || caps->synthetic);
}

WOZ_HGR_INLINE void woz_hgr_caps_synthetic(woz_hgr_caps_t *caps)
{
    if (caps) {
        caps->profile1 = 0;
        caps->synthetic = 1;
    }
}

/* Whitespace-token scan for the exact kernel marker `hgr_profile=1`. */
WOZ_HGR_INLINE int woz_hgr_marker_profile1(const char *line)
{
    static const char tok[] = WOZ_HGR_PROFILE1_TOKEN;
    const char *p = line;

    if (!p)
        return 0;
    while (*p) {
        const char *t;
        const char *q;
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

/* Default fail-closed probe.
 * 65C02: reads /boot/cmdline (bounded 96 bytes), accepts only token
 *        `hgr_profile=1`; missing/Profile-0 -> -WOZ_HGR_EOPNOTSUPP.
 * HOST:  explicit offline test env WOZ_HGR_PROFILE1=1 only; otherwise
 *        -WOZ_HGR_EOPNOTSUPP.  (No host kernel exists; never trust defaults.) */
WOZ_HGR_INLINE int woz_hgr_probe_caps(woz_hgr_caps_t *caps)
{
    if (!caps)
        return -WOZ_HGR_EINVAL;
    caps->profile1 = 0;
    caps->synthetic = 0;
#if defined(__mos__)
    {
        char buf[96];
        int fd = open("/boot/cmdline", O_RDONLY);
        int n = -1;
        if (fd >= 0) {
            n = (int)read(fd, buf, sizeof(buf) - 1u);
            (void)close(fd);
        }
        if (n > 0) {
            buf[n] = '\0';
            if (woz_hgr_marker_profile1(buf)) {
                caps->profile1 = 1;
                return 0;
            }
        }
    }
#else
    {
        const char *v = getenv(WOZ_HGR_PROFILE1_ENV);
        if (v && v[0] == '1' && v[1] == '\0') {
            caps->profile1 = 1;
            return 0;
        }
    }
#endif
    return -WOZ_HGR_EOPNOTSUPP;
}

/* ---- caller-owned page buffer hole helpers / sentinels ---- */

WOZ_HGR_INLINE int woz_hgr_hole_offset(int block, int i)
{
    return block * 0x80 + WOZ_HGR_HOLE_BASE + i;
}

WOZ_HGR_INLINE uint8_t woz_hgr_hole_sentinel(int off)
{
    return (uint8_t)(0xA5u ^ (uint8_t)(off & 0xFF));
}

/* Fill visible bytes with visible_fill and place deterministic sentinels in
 * all 512 screen-hole bytes.  Operates only on the caller-owned page_buf. */
WOZ_HGR_INLINE void woz_hgr_hole_init(uint8_t *page, uint8_t visible_fill)
{
    int i, b, j;

    if (!page)
        return;
    for (i = 0; i < (int)WOZ_HGR_BYTES; ++i)
        page[i] = visible_fill;
    for (b = 0; b < WOZ_HGR_HOLE_BLOCKS; ++b)
        for (j = 0; j < WOZ_HGR_HOLE_BYTES; ++j) {
            int off = woz_hgr_hole_offset(b, j);
            page[off] = woz_hgr_hole_sentinel(off);
        }
}

WOZ_HGR_INLINE int woz_hgr_holes_intact(const uint8_t *page)
{
    int b, j;

    if (!page)
        return 0;
    for (b = 0; b < WOZ_HGR_HOLE_BLOCKS; ++b)
        for (j = 0; j < WOZ_HGR_HOLE_BYTES; ++j) {
            int off = woz_hgr_hole_offset(b, j);
            if (page[off] != woz_hgr_hole_sentinel(off))
                return 0;
        }
    return 1;
}

/* ---- display switch control (guard + exact canonical sequences) ---- */

typedef struct {
    uint8_t entered;
    uint8_t profile1;
    uint8_t synthetic;
    uint8_t page;      /* last presented page 1/2 */
    uint8_t text;      /* raw status reads saved before enter */
    uint8_t mixed;
    uint8_t page2;
    uint8_t hires;
    uint8_t store80;
} woz_hgr_saved_t;

typedef struct {
    uint8_t (*read)(uint16_t addr, void *ctx);
    void (*write)(uint16_t addr, uint8_t value, void *ctx);
    void *ctx;
} woz_hgr_bus_t;

WOZ_HGR_INLINE int woz_hgr_enter_bus(woz_hgr_saved_t *st,
                                     const woz_hgr_caps_t *caps,
                                     const woz_hgr_bus_t *bus)
{
    if (!st)
        return -WOZ_HGR_EINVAL;
    memset(st, 0, sizeof(*st));
    if (!caps || !bus || !bus->write)
        return -WOZ_HGR_EINVAL;
    /* CRITICAL fail-closed guard: zero bus accesses before capability proof. */
    if (!woz_hgr_caps_ok(caps))
        return -WOZ_HGR_EOPNOTSUPP;

    if (bus->read) {
        st->text   = bus->read(0xC01Au, bus->ctx);
        st->mixed  = bus->read(0xC01Bu, bus->ctx);
        st->page2  = bus->read(0xC01Cu, bus->ctx);
        st->hires  = bus->read(0xC01Du, bus->ctx);
        st->store80 = bus->read(0xC018u, bus->ctx);
    }
    /* Canonical HGR enter order. */
    bus->write(0xC000u, 0u, bus->ctx);  /* CLR80STORE */
    bus->write(0xC054u, 0u, bus->ctx);  /* PAGE1 / LOWSCR */
    bus->write(0xC057u, 0u, bus->ctx);  /* HIRESON */
    bus->write(0xC052u, 0u, bus->ctx);  /* MIXCLR */
    bus->write(0xC050u, 0u, bus->ctx);  /* TXTCLR (graphics) */
    st->entered = 1u;
    st->profile1 = caps->profile1 ? 1u : 0u;
    st->synthetic = caps->synthetic ? 1u : 0u;
    st->page = 1u;
    return 0;
}

WOZ_HGR_INLINE int woz_hgr_flip_bus(woz_hgr_saved_t *st, uint8_t page,
                                    const woz_hgr_bus_t *bus)
{
    if (!st || !bus || !bus->write)
        return -WOZ_HGR_EINVAL;
    if (!st->entered || !(st->profile1 || st->synthetic))
        return -WOZ_HGR_EOPNOTSUPP;
    if (page != 1u && page != 2u)
        return -WOZ_HGR_EINVAL;
    /* 80STORE is clear, so DISPLAY_PAGE2 = PAGE2; exactly one strobe. */
    bus->write(page == 2u ? 0xC055u : 0xC054u, 0u, bus->ctx);
    st->page = page;
    return 0;
}

WOZ_HGR_INLINE void woz_hgr_leave_bus(woz_hgr_saved_t *st,
                                      const woz_hgr_bus_t *bus)
{
    if (!st || !bus || !bus->write)
        return;
    if (!st->entered || !(st->profile1 || st->synthetic))
        return;
    /* Canonical clean console restore: PAGE1 -> LORES -> TXTON.  Restore
     * 80STORE ($C001 SET80STORE) only after HIRES and PAGE2 are clear so an
     * 80-column console does not come back with 80STORE left disabled. */
    bus->write(0xC054u, 0u, bus->ctx);  /* PAGE1 / LOWSCR */
    bus->write(0xC056u, 0u, bus->ctx);  /* LORES */
    bus->write(0xC051u, 0u, bus->ctx);  /* TXTSET */
    if (st->store80 & 0x80u)
        bus->write(0xC001u, 0u, bus->ctx);  /* SET80STORE (restore saved) */
    st->entered = 0u;
    st->page = 0u;
}

#if defined(__mos__)
WOZ_HGR_INLINE uint8_t woz_hgr_hw_read(uint16_t addr, void *ctx)
{
    (void)ctx;
    return *(volatile uint8_t *)addr;
}

WOZ_HGR_INLINE void woz_hgr_hw_write(uint16_t addr, uint8_t value, void *ctx)
{
    (void)ctx;
    *(volatile uint8_t *)addr = value;
}

static const woz_hgr_bus_t woz_hgr_hw_bus WOZ_HGR_UNUSED = {
    woz_hgr_hw_read, woz_hgr_hw_write, NULL
};

WOZ_HGR_INLINE int woz_hgr_stdout_is_local_console(void)
{
    int k = maux_fdstat(1);
    return k >= 0x80 && k <= 0x83;
}
#endif

/* ---- pixel plotting / clear ---- */

/* Plot/erase a single 280x192 pixel with bit7 KEEP/SET/CLEAR. */
WOZ_HGR_INLINE void woz_hgr_plot_ex(uint8_t *page, int x, int y, int on,
                                    uint8_t bit7)
{
    uint8_t *p;
    uint8_t bit;
    uint8_t b;

    if (!page || x < 0 || x >= (int)WOZ_HGR_PIXELS_X ||
        y < 0 || y >= (int)WOZ_HGR_ROWS)
        return;
    p = page + woz_hgr_row_off[y] + woz_hgr_x_byte[x];
    bit = woz_hgr_x_bit[x];
    b = *p;
    if (on)
        b = (uint8_t)(b | bit);
    else
        b = (uint8_t)(b & (uint8_t)~bit);
    if (bit7 == WOZ_HGR_BIT7_SET)
        b = (uint8_t)(b | 0x80u);
    else if (bit7 == WOZ_HGR_BIT7_CLEAR)
        b = (uint8_t)(b & 0x7Fu);
    *p = b;
}

WOZ_HGR_INLINE void woz_hgr_plot(uint8_t *page, int x, int y)
{
    woz_hgr_plot_ex(page, x, y, 1, WOZ_HGR_BIT7_KEEP);
}

/* Clear all 192x40 visible bytes; the 512 screen-hole bytes stay untouched. */
WOZ_HGR_INLINE void woz_hgr_clear_page(uint8_t *page)
{
    int y, x;

    if (!page)
        return;
    for (y = 0; y < (int)WOZ_HGR_ROWS; ++y) {
        uint8_t *row = page + woz_hgr_row_off[y];
        for (x = 0; x < (int)WOZ_HGR_ROW_BYTES; ++x)
            row[x] = 0u;
    }
}

/* Fast 16-bit Bresenham line across all 8 octants.  Pixel addressing uses
 * only tables (no runtime division).  Endpoints may be slightly outside the
 * viewport; woz_hgr_plot_ex() clips each pixel, and a conservative coordinate
 * bound keeps 16-bit int arithmetic/loop length safe on 65C02. */
WOZ_HGR_INLINE void woz_hgr_line_ex(uint8_t *page, int x0, int y0,
                                    int x1, int y1, int on, uint8_t bit7)
{
    int dx, dy, sx, sy, err;

    if (!page)
        return;
    if (x0 < -1024 || x0 > 1303 || x1 < -1024 || x1 > 1303 ||
        y0 < -1024 || y0 > 1215 || y1 < -1024 || y1 > 1215)
        return;
    dx = x1 - x0;
    dy = y1 - y0;
    sx = dx < 0 ? -1 : 1;
    sy = dy < 0 ? -1 : 1;
    if (dx < 0) dx = -dx;
    if (dy < 0) dy = -dy;
    err = dx - dy;
    for (;;) {
        int e2;
        woz_hgr_plot_ex(page, x0, y0, on, bit7);
        if (x0 == x1 && y0 == y1)
            break;
        e2 = err * 2;
        if (e2 > -dy) {
            err -= dy;
            x0 += sx;
        }
        if (e2 < dx) {
            err += dx;
            y0 += sy;
        }
    }
}

WOZ_HGR_INLINE void woz_hgr_line(uint8_t *page, int x0, int y0,
                                 int x1, int y1)
{
    woz_hgr_line_ex(page, x0, y0, x1, y1, 1, WOZ_HGR_BIT7_KEEP);
}

/* ---- dirty-span HGR blitter (A2-4243 / A2-4249 wire format) ---- */

typedef int (*woz_hgr_getc_t)(void *ctx);

/* Consume nspans back-to-back 4-byte-header spans from getc() until it
 * returns < 0 (EOF).  Returns number of spans applied (>=0) or a negative
 * -WOZ_HGR_EINVAL/-WOZ_HGR_EIO.  Each span payload is buffered (<=40 B)
 * before copying so an invalid/truncated span never partially mutates a row;
 * earlier valid spans remain applied (streaming semantics). */
WOZ_HGR_NOINLINE int woz_hgr_blit_spans(uint8_t *page, woz_hgr_getc_t getc,
                                        void *ctx, uint8_t bit7)
{
    int nspans = 0;

    if (!page || !getc)
        return -WOZ_HGR_EINVAL;
    if (bit7 != WOZ_HGR_BIT7_KEEP && bit7 != WOZ_HGR_BIT7_SET &&
        bit7 != WOZ_HGR_BIT7_CLEAR)
        return -WOZ_HGR_EINVAL;
    for (;;) {
        int b0 = getc(ctx);
        int b1, b2, b3;
        uint8_t row, boff, len, i;
        uint8_t buf[WOZ_HGR_ROW_BYTES];
        uint8_t *dst;

        if (b0 < 0)
            return nspans;
        b1 = getc(ctx);
        if (b1 < 0) return -WOZ_HGR_EIO;
        b2 = getc(ctx);
        if (b2 < 0) return -WOZ_HGR_EIO;
        b3 = getc(ctx);
        if (b3 < 0) return -WOZ_HGR_EIO;
        if (b0 == 0xFF && b1 == 0xFF && b2 == 0 && b3 == 0)
            return nspans; /* explicit end-of-frame sentinel */
        if (b0 >= (int)WOZ_HGR_ROWS || b1 != 0 || b2 >= (int)WOZ_HGR_ROW_BYTES ||
            b3 < 1 || b3 > (int)WOZ_HGR_ROW_BYTES - b2)
            return -WOZ_HGR_EINVAL;
        row = (uint8_t)b0;
        boff = (uint8_t)b2;
        len = (uint8_t)b3;
        for (i = 0u; i < len; ++i) {
            int c = getc(ctx);
            if (c < 0)
                return -WOZ_HGR_EIO;
            buf[i] = (uint8_t)c;
        }
        dst = page + woz_hgr_row_off[row] + boff;
        for (i = 0u; i < len; ++i) {
            uint8_t v = buf[i];
            if (bit7 == WOZ_HGR_BIT7_SET)
                v = (uint8_t)(v | 0x80u);
            else if (bit7 == WOZ_HGR_BIT7_CLEAR)
                v = (uint8_t)(v & 0x7Fu);
            dst[i] = v;
        }
        ++nspans;
    }
}

typedef struct {
    const uint8_t *p;
    size_t len;
    size_t pos;
} woz_hgr_ram_src_t;

WOZ_HGR_INLINE int woz_hgr_ram_getc(void *ctx)
{
    woz_hgr_ram_src_t *s = (woz_hgr_ram_src_t *)ctx;
    if (!s || s->pos >= s->len)
        return -1;
    return (int)s->p[s->pos++];
}

/* Apply a complete RAM dirty-span stream; *used (optional) receives bytes
 * consumed (on success == len).  Returns nspans or negative error. */
WOZ_HGR_INLINE int woz_hgr_blit_spans_ram(uint8_t *page, const uint8_t *stream,
                                          size_t len, uint8_t bit7,
                                          size_t *used)
{
    woz_hgr_ram_src_t src;
    int n;

    if (used)
        *used = 0;
    if (!page || (len != 0u && !stream))
        return -WOZ_HGR_EINVAL;
    src.p = stream;
    src.len = len;
    src.pos = 0u;
    n = woz_hgr_blit_spans(page, woz_hgr_ram_getc, &src, bit7);
    if (used)
        *used = src.pos;
    return n;
}

/* ---- A2-4318 frozen PG page-grouped RUN+PAIRS decoder ---- */

WOZ_HGR_INLINE uint8_t woz_hgr_pg_bit7(uint8_t v, uint8_t bit7)
{
    if (bit7 == WOZ_HGR_BIT7_SET)
        v = (uint8_t)(v | 0x80u);
    else if (bit7 == WOZ_HGR_BIT7_CLEAR)
        v = (uint8_t)(v & 0x7Fu);
    return v;
}

/* Consume a PG stream from getc() until the bit7 EOF sentinel (0x80).
 * Returns RUN/PAIRS op count (>= 0) or -WOZ_HGR_EINVAL/-WOZ_HGR_EIO.
 * Every op is fully read/validated before any write (screen holes and
 * truncation never partially mutate a page). */
WOZ_HGR_NOINLINE int woz_hgr_blit_pg(uint8_t *page, woz_hgr_getc_t getc,
                                     void *ctx, uint8_t bit7)
{
    int nops = 0;

    if (!page || !getc)
        return -WOZ_HGR_EINVAL;
    if (bit7 != WOZ_HGR_BIT7_KEEP && bit7 != WOZ_HGR_BIT7_SET &&
        bit7 != WOZ_HGR_BIT7_CLEAR)
        return -WOZ_HGR_EINVAL;
    for (;;) {
        int h = getc(ctx);
        uint8_t hdr, cmd;
        uint16_t base;

        if (h < 0)
            return -WOZ_HGR_EIO;
        hdr = (uint8_t)h;
        if (hdr & 0x80u)
            return nops; /* end-of-frame sentinel, stops cleanly */
        if (hdr & 0x60u)
            return -WOZ_HGR_EINVAL; /* bank bit6 / reserved bit5 */
        base = (uint16_t)((hdr & 0x1Fu) * 256u);
        for (;;) {
            int c = getc(ctx);
            uint8_t buf[WOZ_HGR_PG_MAX_PAIRS * 2u];
            uint8_t cbyte;
            uint16_t n, t;

            if (c < 0)
                return -WOZ_HGR_EIO; /* truncated EOF / group */
            cmd = (uint8_t)c;
            if (cmd == 0x00u)
                break; /* end group; next byte is next header/0x80 */
            if (cmd >= 0x01u && cmd <= WOZ_HGR_PG_MAX_RUN) {
                uint16_t k = cmd, y, yy;
                int yb = getc(ctx);

                if (yb < 0)
                    return -WOZ_HGR_EIO;
                y = (uint8_t)yb;
                if ((unsigned)(y + k) > 256u ||
                    (unsigned)(base + y + k) > WOZ_HGR_BYTES)
                    return -WOZ_HGR_EINVAL;
                for (t = 0u; t < k; ++t)
                    if (((y + t) & 0x7Fu) >= WOZ_HGR_HOLE_BASE)
                        return -WOZ_HGR_EINVAL; /* screen-hole write */
                for (t = 0u; t < k; ++t) {
                    int pb = getc(ctx);
                    if (pb < 0)
                        return -WOZ_HGR_EIO;
                    buf[t] = (uint8_t)pb;
                }
                for (t = 0u; t < k; ++t) {
                    yy = y + t;
                    page[base + yy] = woz_hgr_pg_bit7(buf[t], bit7);
                }
                ++nops;
            } else if (cmd >= 0x81u &&
                       cmd <= (uint8_t)(0x80u | WOZ_HGR_PG_MAX_PAIRS)) {
                n = cmd & 0x7Fu;
                for (t = 0u; t < n * 2u; ++t) {
                    int pb = getc(ctx);
                    if (pb < 0)
                        return -WOZ_HGR_EIO;
                    buf[t] = (uint8_t)pb;
                }
                for (t = 0u; t < n; ++t) {
                    uint16_t y = buf[t * 2u];
                    if ((y & 0x7Fu) >= WOZ_HGR_HOLE_BASE ||
                        (unsigned)(base + y) >= WOZ_HGR_BYTES)
                        return -WOZ_HGR_EINVAL; /* screen-hole write */
                }
                for (t = 0u; t < n; ++t) {
                    uint16_t y = buf[t * 2u];
                    cbyte = woz_hgr_pg_bit7(buf[t * 2u + 1u], bit7);
                    page[base + y] = cbyte;
                }
                ++nops;
            } else {
                return -WOZ_HGR_EINVAL; /* invalid PG opcode */
            }
        }
    }
}

/* Apply a complete RAM PG stream; *used (optional) receives bytes consumed
 * (on success == len for canonical streams). Returns ops or negative error. */
WOZ_HGR_INLINE int woz_hgr_blit_pg_ram(uint8_t *page, const uint8_t *stream,
                                       size_t len, uint8_t bit7,
                                       size_t *used)
{
    woz_hgr_ram_src_t src;
    int n;

    if (used)
        *used = 0;
    if (!page || (len != 0u && !stream))
        return -WOZ_HGR_EINVAL;
    src.p = stream;
    src.len = len;
    src.pos = 0u;
    n = woz_hgr_blit_pg(page, woz_hgr_ram_getc, &src, bit7);
    if (used)
        *used = src.pos;
    return n;
}

/* ---- presentation ops interface (Option C PR3 kernel integration) ---- */

typedef struct {
    void *ctx;
    uint8_t *(*page_buf)(void *ctx, uint8_t page);
    int (*enter)(void *ctx, const woz_hgr_caps_t *caps);
    int (*flip)(void *ctx, uint8_t page);
    void (*leave)(void *ctx);
    int (*present_spans)(void *ctx, uint8_t page, const uint8_t *stream,
                         size_t len, uint8_t bit7, size_t *used);
} woz_hgr_present_ops_t;

/* Fail-closed wrapper: no ops->enter (and therefore no bus/present write)
 * is called unless caps prove Profile-1 or explicit synthetic mode. */
WOZ_HGR_INLINE int woz_hgr_present_enter(const woz_hgr_present_ops_t *ops,
                                         const woz_hgr_caps_t *caps)
{
    if (!ops || !ops->enter || !caps)
        return -WOZ_HGR_EINVAL;
    if (!woz_hgr_caps_ok(caps))
        return -WOZ_HGR_EOPNOTSUPP;
    return ops->enter(ops->ctx, caps);
}

WOZ_HGR_INLINE uint8_t *woz_hgr_present_page_buf(const woz_hgr_present_ops_t *ops,
                                                 uint8_t page)
{
    if (!ops || !ops->page_buf || (page != 1u && page != 2u))
        return NULL;
    return ops->page_buf(ops->ctx, page);
}

WOZ_HGR_INLINE int woz_hgr_present_flip(const woz_hgr_present_ops_t *ops,
                                        uint8_t page)
{
    if (!ops || !ops->flip)
        return -WOZ_HGR_EINVAL;
    if (page != 1u && page != 2u)
        return -WOZ_HGR_EINVAL;
    return ops->flip(ops->ctx, page);
}

WOZ_HGR_INLINE void woz_hgr_present_leave(const woz_hgr_present_ops_t *ops)
{
    if (ops && ops->leave)
        ops->leave(ops->ctx);
}

WOZ_HGR_INLINE int woz_hgr_present_spans(const woz_hgr_present_ops_t *ops,
                                         uint8_t page, const uint8_t *stream,
                                         size_t len, uint8_t bit7, size_t *used)
{
    if (used)
        *used = 0;
    if (!ops || (page != 1u && page != 2u) ||
        (len != 0u && !stream))
        return -WOZ_HGR_EINVAL;
    if (!ops->present_spans)
        return -WOZ_HGR_EOPNOTSUPP;
    return ops->present_spans(ops->ctx, page, stream, len, bit7, used);
}

/* Canonical switch-backed presentation ops (mock/host bus or 65C02 bus).
 * enter/flip/leave delegate to woz_hgr_enter_bus/flip_bus/leave_bus and
 * never dereference page memory; drawing stays in caller-owned pages. */
typedef struct {
    woz_hgr_saved_t saved;
    woz_hgr_bus_t bus;
    uint8_t *pages[2];
    uint8_t entered;
    uint8_t page;
} woz_hgr_switch_present_t;

WOZ_HGR_INLINE uint8_t *woz_hgr_switch_page_buf_cb(void *ctx, uint8_t page)
{
    woz_hgr_switch_present_t *s = (woz_hgr_switch_present_t *)ctx;

    if (!s || (page != 1u && page != 2u))
        return NULL;
    return s->pages[page - 1u];
}

WOZ_HGR_INLINE int woz_hgr_switch_enter_cb(void *ctx,
                                           const woz_hgr_caps_t *caps)
{
    woz_hgr_switch_present_t *s = (woz_hgr_switch_present_t *)ctx;
    int rc;

    if (!s)
        return -WOZ_HGR_EINVAL;
    rc = woz_hgr_enter_bus(&s->saved, caps, &s->bus);
    if (rc != 0) {
        s->entered = 0u;
        return rc;
    }
    s->entered = 1u;
    s->page = 1u;
    return 0;
}

WOZ_HGR_INLINE int woz_hgr_switch_flip_cb(void *ctx, uint8_t page)
{
    woz_hgr_switch_present_t *s = (woz_hgr_switch_present_t *)ctx;
    int rc;

    if (!s)
        return -WOZ_HGR_EINVAL;
    rc = woz_hgr_flip_bus(&s->saved, page, &s->bus);
    if (rc == 0)
        s->page = page;
    return rc;
}

WOZ_HGR_INLINE void woz_hgr_switch_leave_cb(void *ctx)
{
    woz_hgr_switch_present_t *s = (woz_hgr_switch_present_t *)ctx;

    if (!s)
        return;
    woz_hgr_leave_bus(&s->saved, &s->bus);
    s->entered = 0u;
    s->page = 0u;
}

WOZ_HGR_INLINE int woz_hgr_switch_ops_init(woz_hgr_present_ops_t *ops,
                                           woz_hgr_switch_present_t *ctx,
                                           const woz_hgr_bus_t *bus,
                                           uint8_t *page1_buf,
                                           uint8_t *page2_buf)
{
    if (!ops || !ctx || !bus || !bus->write)
        return -WOZ_HGR_EINVAL;
    memset(ctx, 0, sizeof(*ctx));
    ctx->bus = *bus;
    ctx->pages[0] = page1_buf;
    ctx->pages[1] = page2_buf;
    memset(ops, 0, sizeof(*ops));
    ops->ctx = ctx;
    ops->page_buf = woz_hgr_switch_page_buf_cb;
    ops->enter = woz_hgr_switch_enter_cb;
    ops->flip = woz_hgr_switch_flip_cb;
    ops->leave = woz_hgr_switch_leave_cb;
    ops->present_spans = NULL;
    return 0;
}

/* Caller-owned RAM-buffer presentation ops for --buffer/host tests.
 * Performs ZERO $C0xx or hardcoded $2000/$4000 accesses. */
typedef struct {
    uint8_t *pages[2];
    uint8_t entered;
    uint8_t page;
} woz_hgr_buffer_present_t;

WOZ_HGR_INLINE uint8_t *woz_hgr_buffer_page_buf_cb(void *ctx, uint8_t page)
{
    woz_hgr_buffer_present_t *s = (woz_hgr_buffer_present_t *)ctx;

    if (!s || (page != 1u && page != 2u))
        return NULL;
    return s->pages[page - 1u];
}

WOZ_HGR_INLINE int woz_hgr_buffer_enter_cb(void *ctx,
                                           const woz_hgr_caps_t *caps)
{
    woz_hgr_buffer_present_t *s = (woz_hgr_buffer_present_t *)ctx;

    if (!s || !s->pages[0] || !s->pages[1])
        return -WOZ_HGR_EINVAL;
    if (!woz_hgr_caps_ok(caps))
        return -WOZ_HGR_EOPNOTSUPP;
    s->entered = 1u;
    s->page = 1u;
    return 0;
}

WOZ_HGR_INLINE int woz_hgr_buffer_flip_cb(void *ctx, uint8_t page)
{
    woz_hgr_buffer_present_t *s = (woz_hgr_buffer_present_t *)ctx;

    if (!s)
        return -WOZ_HGR_EINVAL;
    if (!s->entered)
        return -WOZ_HGR_EOPNOTSUPP;
    if (page != 1u && page != 2u)
        return -WOZ_HGR_EINVAL;
    if (!s->pages[page - 1u])
        return -WOZ_HGR_EINVAL;
    s->page = page;
    return 0;
}

WOZ_HGR_INLINE void woz_hgr_buffer_leave_cb(void *ctx)
{
    woz_hgr_buffer_present_t *s = (woz_hgr_buffer_present_t *)ctx;

    if (!s)
        return;
    s->entered = 0u;
    s->page = 0u;
}

WOZ_HGR_INLINE int woz_hgr_buffer_present_spans_cb(void *ctx, uint8_t page,
                                                   const uint8_t *stream,
                                                   size_t len, uint8_t bit7,
                                                   size_t *used)
{
    woz_hgr_buffer_present_t *s = (woz_hgr_buffer_present_t *)ctx;
    uint8_t *buf;

    if (!s || (page != 1u && page != 2u))
        return -WOZ_HGR_EINVAL;
    buf = s->pages[page - 1u];
    if (!buf || (len != 0u && !stream))
        return -WOZ_HGR_EINVAL;
    return woz_hgr_blit_spans_ram(buf, stream, len, bit7, used);
}

WOZ_HGR_INLINE int woz_hgr_buffer_ops_init(woz_hgr_present_ops_t *ops,
                                           woz_hgr_buffer_present_t *ctx,
                                           uint8_t *page1_buf,
                                           uint8_t *page2_buf)
{
    if (!ops || !ctx)
        return -WOZ_HGR_EINVAL;
    memset(ctx, 0, sizeof(*ctx));
    ctx->pages[0] = page1_buf;
    ctx->pages[1] = page2_buf;
    memset(ops, 0, sizeof(*ops));
    ops->ctx = ctx;
    ops->page_buf = woz_hgr_buffer_page_buf_cb;
    ops->enter = woz_hgr_buffer_enter_cb;
    ops->flip = woz_hgr_buffer_flip_cb;
    ops->leave = woz_hgr_buffer_leave_cb;
    ops->present_spans = woz_hgr_buffer_present_spans_cb;
    return 0;
}

#endif /* MAUX_WOZ_HGR_H */
