/* RamFactor 8M 512-byte block driver prototype (GH #78 / A2-4047).
 *
 * HOST-only staged prototype: 0 bytes added to the resident kernel.  The
 * driver is deliberately self-contained and bus-injected so the exact same
 * validation and transfer logic runs against the host hardware mock and,
 * in a future task, a 65C02 slot-7 build.
 *
 * Hardware facts proven on development hardware (gh#79):
 *   slot s in 1..7 (never slot 3), registers at $C080 + s*16:
 *     +0 ADDRL, +1 ADDRM, +2 ADDRH (full 8-bit), +3 DATA (auto-increment)
 *   DATA auto-increments the 24-bit pointer across every boundary, and the
 *   SRAM decodes only the low 23 bits, so $800000 aliases $000000.  The
 *   driver therefore rejects every extent, block or byte address that could
 *   reach >= 16384 blocks (0x800000) BEFORE issuing any register access.
 *
 * Read-only by default: writes return -EROFS unless rf8m_open(..., writable)
 * was explicitly requested for a validated disposable extent.
 */
#ifndef _RF8M_BLK_H
#define _RF8M_BLK_H

#include <stdint.h>
#include <stddef.h>

#define RF8M_BLOCK_SIZE   512u
#define RF8M_MAX_BLOCKS   16384u
#define RF8M_MEM_BYTES    0x800000UL
#define RF8M_CHUNK_SIZE   256u

#define RF8M_SLOT_FIRST   1u
#define RF8M_SLOT_LAST    7u
#define RF8M_SLOT_BLOCKED 3u

/* Negative errno-style return codes (plain -EXXX values).  ROM probe is
 * zero-register-write; SRAM layout guard is a separate explicit call. */
#define RF8M_OK              0
#define RF8M_ERR_INVAL     (-22)  /* -EINVAL */
#define RF8M_ERR_NODEV     (-19)  /* -ENODEV: absent card / not a RamFactor */
#define RF8M_ERR_ROFS      (-30)  /* -EROFS: write on read-only card */
#define RF8M_ERR_RANGE     (-34)  /* -ERANGE: extent/block overflow or wrap */
#define RF8M_ERR_LAYOUT    (-95)  /* -EOPNOTSUPP: SRAM media layout guard */
#define RF8M_ERR_IO         (-5)  /* -EIO: bus callback missing */

/* Recognized ROM identification modes (both DIP-1 positions). */
#define RF8M_ROMID_NONE         0u
#define RF8M_ROMID_DIP1_ON      1u  /* AE RamFactor 1.04 (DIP-1 ON) */
#define RF8M_ROMID_DIP1_OFF     2u  /* Slinky (DIP-1 OFF) */
#define RF8M_ROMID_BY_BYTES     1u  /* matched $FA/$FB/$FE/$FF signature */
#define RF8M_ROMID_BY_CRC16     2u  /* matched CRC-16 fallback */

/* Transfer loop shape selection.  The 65C02 build maps FAST to the ca65
 * unrolled loop in rf8m_blk_fast.s (0 bytes of kernel code). */
#define RF8M_SHAPE_SIMPLE  0u
#define RF8M_SHAPE_UNROLL4 1u
#define RF8M_SHAPE_UNROLL8 2u

/* Bus abstraction.  reg_read/write use register offsets 0..3 only; the bus
 * implementation owns the absolute $C080 + slot*16 decode and the SEI/PLP
 * critical section around each <=256 B chunk. */
typedef struct rf8m_bus {
    void *ctx;
    uint8_t (*rom_read)(void *ctx, uint8_t offset);
    uint8_t (*reg_read)(void *ctx, uint8_t reg);
    void (*reg_write)(void *ctx, uint8_t reg, uint8_t val);
    void (*crit_enter)(void *ctx);   /* optional: IRQ mask for one chunk */
    void (*crit_exit)(void *ctx);    /* optional: restore IRQ state */
    /* Optional fast copy hooks (len 0 means 256); NULL uses the portable
     * byte loop with exactly one DATA access per byte (no RMW/double read). */
    uint8_t (*copy_in)(void *ctx, uint8_t *dst, uint8_t len);
    uint8_t (*copy_out)(void *ctx, const uint8_t *src, uint8_t len);
} rf8m_bus;

typedef struct rf8m_card {
    uint8_t slot;
    uint8_t present;
    uint8_t writable;
    uint8_t rom_id;
    uint8_t rom_match;   /* RF8M_ROMID_BY_BYTES or RF8M_ROMID_BY_CRC16 */
    uint8_t shape;
    uint32_t start_block;
    uint32_t num_blocks;
    const rf8m_bus *bus;
} rf8m_card;

/* Probe slot ROM (zero register/data accesses), validate slot/extent and
 * open the card.  start_block + num_blocks must stay inside [0, 16384). */
int rf8m_open(rf8m_card *card, uint8_t slot, uint32_t start_block,
              uint32_t num_blocks, int writable, uint8_t shape,
              const rf8m_bus *bus);

/* Read/write count 512-byte blocks starting at extent-relative block.
 * Every absolute byte address is checked against 16384 blocks (0x800000)
 * before any hardware access.  Transfers are chunked at 256 bytes with a
 * fresh ADDRL/ADDRM/ADDRH seek inside each IRQ-masked chunk, so an ISR or
 * interleaved caller that clobbers the address registers between chunks
 * cannot corrupt the transfer. */
int rf8m_read_blocks(rf8m_card *card, uint32_t block, uint8_t *buf,
                     uint32_t count);
int rf8m_write_blocks(rf8m_card *card, uint32_t block, const uint8_t *buf,
                      uint32_t count);

/* SRAM media layout guard for the RamFactor first 1 KiB (blocks 0..1):
 * read-only inspection is always allowed; writable non-overlapping extents
 * (start_block >= 2) are allowed; writable extents overlapping blocks 0..1
 * are accepted only when those blocks are uniformly raw ($00 or $FF) or when
 * allow_raw_disposable is explicitly set, else -EOPNOTSUPP.  Zero DATA writes. */
int rf8m_layout_check(rf8m_card *card, int allow_raw_disposable);

/* Streamed ROM CRC-16/CCITT-FALSE over the 256-byte slot ROM page. */
uint16_t rf8m_rom_crc16(const rf8m_bus *bus);

const char *rf8m_strerror(int rc);

#endif /* _RF8M_BLK_H */
