/* wpu_abi.h — WPU Wire & Register ABI v0.1 (clean-room).
 *
 * The WPU (Wozix Peripheral Unit) ABI is the contract between the Apple IIe
 * guest and an RP2350-based slot peripheral.  v0.1 is deliberately tiny:
 * a 16-byte register window ($C0n0-$C0nF) for control/status/byte movement
 * and a bounded, CRC-framed byte protocol on top of it.
 *
 * Change rules (see docs/hardware/wpu/rp2350-bsp-architecture.md):
 *   - register offsets and status/type codes are append-only
 *   - capability bits may be added, never re-numbered
 *   - the wire version byte changes only for an incompatible frame layout
 *
 * A2-1824 (GH16): this framed map is ONE of two mutually exclusive
 * profiles at the same $C0n0-$C0nF slot window; the fast-MMIO map in
 * wpu_mmio.h reuses the same bytes with different meanings.  A guest
 * must identify the profile read-only (sdk/maux/include/wpu_profile.h)
 * before any write; MMIO traffic never reaches a framed card.
 */
#ifndef WPU_ABI_H
#define WPU_ABI_H

#include <stddef.h>
#include <stdint.h>

#define WPU_ABI_VERSION      0x0001u /* v0.1 */
#define WPU_ABI_WIRE_VERSION 0x01u   /* header byte 2 */

/* --- Frame layout ------------------------------------------------------
 *
 *   off  size
 *   0    1    magic0  = 'W'
 *   1    1    magic1  = 'P'
 *   2    1    version = WPU_ABI_WIRE_VERSION
 *   3    1    type    (WPU_T_*; bit 7 clear = request, set = response)
 *   4    1    seq     (sender sequence; responses echo the request seq)
 *   5    1    status  (WPU_ST_*; 0 in requests)
 *   6    2    payload_len, little-endian (0..WPU_PAYLOAD_MAX)
 *   8    n    payload
 *   8+n  2    CRC-16/CCITT-FALSE (init 0xFFFF, poly 0x1021) over bytes 0..7+n
 */
#define WPU_MAGIC0      0x57u /* 'W' */
#define WPU_MAGIC1      0x50u /* 'P' */
#define WPU_HDR_LEN     8u
#define WPU_CRC_LEN     2u
#define WPU_PAYLOAD_MAX 256u
#define WPU_FRAME_MAX   (WPU_HDR_LEN + WPU_PAYLOAD_MAX + WPU_CRC_LEN) /* 266 */

/* Frame header field offsets (pinned so tests can assert them). */
#define WPU_OFF_MAGIC0  0u
#define WPU_OFF_MAGIC1  1u
#define WPU_OFF_VERSION 2u
#define WPU_OFF_TYPE    3u
#define WPU_OFF_SEQ     4u
#define WPU_OFF_STATUS  5u
#define WPU_OFF_LEN     6u

/* --- Frame types ------------------------------------------------------ */
#define WPU_T_RSP_BIT   0x80u

#define WPU_T_PING      0x01u /* request: empty payload                */
#define WPU_T_CAPS      0x02u /* request: empty payload                */
#define WPU_T_ECHO      0x03u /* request: payload to mirror back       */
#define WPU_T_RESET     0x04u /* request: soft protocol reset          */

#define WPU_T_PONG      (WPU_T_RSP_BIT | WPU_T_PING)  /* 0x81 */
#define WPU_T_CAPS_RSP  (WPU_T_RSP_BIT | WPU_T_CAPS)  /* 0x82 */
#define WPU_T_ECHO_RSP  (WPU_T_RSP_BIT | WPU_T_ECHO)  /* 0x83 */
#define WPU_T_ACK       (WPU_T_RSP_BIT | WPU_T_RESET) /* 0x84 */
#define WPU_T_FAULT     0xF0u /* response: status says why the frame failed */

/* --- Status codes (header byte 5) ------------------------------------- */
#define WPU_ST_OK          0x00u
#define WPU_ST_BAD_MAGIC   0x01u /* reserved: leading garbage is rescanned */
#define WPU_ST_BAD_VERSION 0x02u
#define WPU_ST_BAD_TYPE    0x03u
#define WPU_ST_BAD_LEN     0x04u
#define WPU_ST_BAD_CRC     0x05u
#define WPU_ST_OVERFLOW    0x06u /* reserved: continuous-stream overflow   */
#define WPU_ST_TX_DROP     0x07u /* a response did not fit the TX ring     */
#define WPU_ST_RESET       0x08u /* ACK status for a completed soft reset  */

/* --- Capability bits (CAPS response payload) -------------------------- */
#define WPU_CAP_PING              (1u << 0)
#define WPU_CAP_CAPS              (1u << 1)
#define WPU_CAP_ECHO              (1u << 2)
#define WPU_CAP_RESET_SOFT        (1u << 3)
#define WPU_CAP_IRQ               (1u << 4)
#define WPU_CAP_DMA_BULK          (1u << 5)
#define WPU_CAP_UF2_RECOVERY      (1u << 6)
#define WPU_CAP_OWNER_GATED_RESET (1u << 7)
#define WPU_CAP_SLOT_ROM_SHADOW   (1u << 8)
#define WPU_CAP_SMARTPORT         (1u << 9)
#define WPU_CAP_TRACE             (1u << 10) /* WSP_SVC_TRACE relay (A2-1589) */
#define WPU_CAP_FAST_SLOT1        (1u << 11) /* armed Slot-1 fast plane (A2-3627) */

/* --- CAPS response payload (20 bytes, little-endian) ------------------- */
#define WPU_CAPS_PAYLOAD_LEN 20u
#define WPU_CAPS_OFF_BOARD_ID   0u  /* u16 */
#define WPU_CAPS_OFF_ABI        2u  /* u16 */
#define WPU_CAPS_OFF_CAPS       4u  /* u32 */
#define WPU_CAPS_OFF_MAX_FRAME  8u  /* u16 */
#define WPU_CAPS_OFF_TX_RING    10u /* u16 */
#define WPU_CAPS_OFF_RX_RING    12u /* u16 */
#define WPU_CAPS_OFF_SLOT       14u /* u8  */
#define WPU_CAPS_OFF_FLAGS      15u /* u8  */
#define WPU_CAPS_OFF_CLOCK_KHZ  16u /* u32 */

#define WPU_CAPS_FLAG_REVERSIBLE_BOOT 0x01u /* UF2/BootROM path documented */
#define WPU_CAPS_FLAG_OWNER_GATED     0x02u /* destructive ops need the owner */
#define WPU_CAPS_FLAG_PINMAP_PROBED   0x04u /* GPIO map bench-verified */

/* --- Slot register file ($C0n0-$C0nF, host view) ----------------------- *
 *
 * v0.1 uses one byte per register.  Reads of RX pop one byte; the count
 * registers are saturating so a host can poll without draining.
 */
#define WPU_REG_ID      0x0u /* r: 0x57 'W'; 0x1: 0x50 'P'            */
#define WPU_REG_ABI     0x2u /* r: u16 ABI version (LE)               */
#define WPU_REG_STATUS  0x4u /* r: last WPU_ST_*                      */
#define WPU_REG_CTRL    0x5u /* w: bit0 soft reset, bit1 IRQ enable   */
#define WPU_REG_TX      0x6u /* w: push one byte host -> device       */
#define WPU_REG_RX      0x7u /* r: pop one byte device -> host        */
#define WPU_REG_RXCNT   0x8u /* r: bytes available (saturating 255)   */
#define WPU_REG_TXFREE  0x9u /* r: bytes free (saturating 255)        */
#define WPU_REG_IRQ     0xAu /* r/w: IRQ enable / acknowledge         */
#define WPU_REG_SCRATCH 0xFu /* r/w: one byte, reset to 0             */

#define WPU_REG_CTRL_SOFT_RESET 0x01u
#define WPU_REG_CTRL_IRQ_ENABLE 0x02u

/* --- Small wire helpers (host and firmware share these) ---------------- */
static inline uint16_t wpu_rd16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static inline void wpu_wr16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)(v >> 8);
}

static inline uint32_t wpu_rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline void wpu_wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static inline uint64_t wpu_rd64(const uint8_t *p)
{
    return (uint64_t)wpu_rd32(p) | ((uint64_t)wpu_rd32(p + 4) << 32);
}

static inline void wpu_wr64(uint8_t *p, uint64_t v)
{
    wpu_wr32(p, (uint32_t)(v & 0xFFFFFFFFu));
    wpu_wr32(p + 4, (uint32_t)(v >> 32));
}

#endif /* WPU_ABI_H */
