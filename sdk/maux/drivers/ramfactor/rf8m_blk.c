/* RamFactor 8M 512-byte block driver prototype (GH #78 / A2-4047). */
#include "rf8m_blk.h"

/* CRC-16/CCITT-FALSE: poly 0x1021, init 0xFFFF, no reflection, xorout 0. */
static uint16_t crc16_byte(uint16_t crc, uint8_t b)
{
    uint8_t i;

    crc ^= (uint16_t)b << 8;
    for (i = 0; i < 8; ++i) {
        if (crc & 0x8000u)
            crc = (uint16_t)((crc << 1) ^ 0x1021u);
        else
            crc = (uint16_t)(crc << 1);
    }
    return crc;
}

uint16_t rf8m_rom_crc16(const rf8m_bus *bus)
{
    uint16_t crc = 0xFFFFu;
    unsigned i;

    if (!bus || !bus->rom_read)
        return 0;
    for (i = 0; i < 256u; ++i)
        crc = crc16_byte(crc, bus->rom_read(bus->ctx, (uint8_t)i));
    return crc;
}

/* Advance a streaming tag matcher by one byte, falling back to the longest
 * pattern prefix that is also a suffix of the matched prefix + c (handles
 * overlaps such as "SoftSoftSP").  Tags are short; no 256-byte buffer. */
static uint8_t tag_advance(const char *tag, uint8_t len, uint8_t matched,
                           uint8_t c)
{
    uint8_t k;

    for (k = (uint8_t)(matched + 1u); k > 0u; --k) {
        uint8_t j;
        int ok = 1;

        if (k > len)
            continue;
        for (j = 0; j + 1u < k; ++j) {
            if ((uint8_t)tag[j] !=
                (uint8_t)tag[matched - (k - 1u) + j]) {
                ok = 0;
                break;
            }
        }
        if (ok && c == (uint8_t)tag[k - 1u])
            return k;
    }
    return 0u;
}

/* Full 256-byte slot-ROM scan ($Cn00..$CnFF) for softSP / A2Pico2 family
 * markers, matching apps/maux/lsslot_core.h (tags "SoftSP", "A2Pico",
 * "A2retro").  Streaming matcher needs no 256-byte stack buffer. */
static int rom_has_marker(const rf8m_bus *bus)
{
    static const char *const tags[3] = { "SoftSP", "A2Pico", "A2retro" };
    static const uint8_t lens[3] = { 6u, 6u, 7u };
    uint8_t prog[3] = { 0u, 0u, 0u };
    unsigned i, t;

    for (i = 0; i < 256u; ++i) {
        uint8_t c = bus->rom_read(bus->ctx, (uint8_t)i);
        for (t = 0; t < 3u; ++t) {
            uint8_t next = tag_advance(tags[t], lens[t], prog[t], c);
            if (next == lens[t])
                return 1;
            prog[t] = next;
        }
    }
    return 0;
}

const char *rf8m_strerror(int rc)
{
    switch (rc) {
    case RF8M_OK:         return "ok";
    case RF8M_ERR_INVAL:  return "-EINVAL";
    case RF8M_ERR_NODEV:  return "-ENODEV";
    case RF8M_ERR_ROFS:   return "-EROFS";
    case RF8M_ERR_RANGE:  return "-ERANGE";
    case RF8M_ERR_LAYOUT: return "-EOPNOTSUPP";
    case RF8M_ERR_IO:     return "-EIO";
    default:              return "error";
    }
}

int rf8m_open(rf8m_card *card, uint8_t slot, uint32_t start_block,
              uint32_t num_blocks, int writable, uint8_t shape,
              const rf8m_bus *bus)
{
    uint8_t h01, h03, h05, h07;
    uint8_t fa, fb, fe, ff;
    uint16_t crc;
    int id_on, id_off;

    if (!card || !bus)
        return RF8M_ERR_INVAL;
    if (!bus->rom_read || !bus->reg_read || !bus->reg_write)
        return RF8M_ERR_IO;
    if (slot < RF8M_SLOT_FIRST || slot > RF8M_SLOT_LAST ||
        slot == RF8M_SLOT_BLOCKED)
        return RF8M_ERR_INVAL;
    if (shape != RF8M_SHAPE_SIMPLE && shape != RF8M_SHAPE_UNROLL4 &&
        shape != RF8M_SHAPE_UNROLL8)
        return RF8M_ERR_INVAL;

    /* Extent validation happens before any probe or register access. */
    if (num_blocks == 0u || start_block >= RF8M_MAX_BLOCKS)
        return RF8M_ERR_RANGE;
    if (num_blocks > RF8M_MAX_BLOCKS)
        return RF8M_ERR_RANGE;
    if (start_block + num_blocks > RF8M_MAX_BLOCKS)
        return RF8M_ERR_RANGE;

    /* Zero-register-write read-only ROM probe. */
    h01 = bus->rom_read(bus->ctx, 0x01u);
    h03 = bus->rom_read(bus->ctx, 0x03u);
    h05 = bus->rom_read(bus->ctx, 0x05u);
    h07 = bus->rom_read(bus->ctx, 0x07u);
    if (h01 == 0xFFu && h03 == 0xFFu && h05 == 0xFFu && h07 == 0xFFu)
        return RF8M_ERR_NODEV;               /* absent card / open bus */
    if (h01 != 0x20u || h03 != 0x00u || h05 != 0x03u || h07 != 0x00u)
        return RF8M_ERR_NODEV;               /* not a SmartPort block ROM */
    if (rom_has_marker(bus))
        return RF8M_ERR_NODEV;               /* softSP/A2Pico2 wrong family */

    crc = rf8m_rom_crc16(bus);
    if (crc == 0xB67Eu)
        return RF8M_ERR_NODEV;               /* A2Pico2 SmartPort ROM CRC */

    fa = bus->rom_read(bus->ctx, 0xFAu);
    fb = bus->rom_read(bus->ctx, 0xFBu);
    fe = bus->rom_read(bus->ctx, 0xFEu);
    ff = bus->rom_read(bus->ctx, 0xFFu);
    id_on = (fa == 0x11u && fb == 0x01u && fe == 0x4Fu && ff == 0x4Eu);
    id_off = (fa == 0xAEu && fb == 0x01u && fe == 0x4Fu);

    if (id_on || crc == 0x853Fu) {
        card->rom_id = RF8M_ROMID_DIP1_ON;
        card->rom_match = id_on ? RF8M_ROMID_BY_BYTES : RF8M_ROMID_BY_CRC16;
    } else if (id_off || crc == 0x945Au) {
        card->rom_id = RF8M_ROMID_DIP1_OFF;
        card->rom_match = id_off ? RF8M_ROMID_BY_BYTES : RF8M_ROMID_BY_CRC16;
    } else {
        return RF8M_ERR_NODEV;
    }

    card->slot = slot;
    card->present = 1u;
    card->writable = writable ? 1u : 0u;
    card->shape = shape;
    card->start_block = start_block;
    card->num_blocks = num_blocks;
    card->bus = bus;
    return RF8M_OK;
}

static void seek_abs(rf8m_card *card, uint32_t byte_addr)
{
    const rf8m_bus *bus = card->bus;

    /* byte_addr is validated < 0x800000, so ADDRH bit 7 stays clear. */
    bus->reg_write(bus->ctx, 0u, (uint8_t)(byte_addr & 0xFFu));
    bus->reg_write(bus->ctx, 1u, (uint8_t)((byte_addr >> 8) & 0xFFu));
    bus->reg_write(bus->ctx, 2u, (uint8_t)((byte_addr >> 16) & 0xFFu));
}

static void copy_in_c(rf8m_card *card, uint8_t *dst, uint32_t len)
{
    const rf8m_bus *bus = card->bus;
    uint32_t i;

    switch (card->shape) {
    case RF8M_SHAPE_UNROLL8:
        for (i = 0; i + 8u <= len; i += 8u) {
            dst[i + 0] = bus->reg_read(bus->ctx, 3u);
            dst[i + 1] = bus->reg_read(bus->ctx, 3u);
            dst[i + 2] = bus->reg_read(bus->ctx, 3u);
            dst[i + 3] = bus->reg_read(bus->ctx, 3u);
            dst[i + 4] = bus->reg_read(bus->ctx, 3u);
            dst[i + 5] = bus->reg_read(bus->ctx, 3u);
            dst[i + 6] = bus->reg_read(bus->ctx, 3u);
            dst[i + 7] = bus->reg_read(bus->ctx, 3u);
        }
        break;
    case RF8M_SHAPE_UNROLL4:
        for (i = 0; i + 4u <= len; i += 4u) {
            dst[i + 0] = bus->reg_read(bus->ctx, 3u);
            dst[i + 1] = bus->reg_read(bus->ctx, 3u);
            dst[i + 2] = bus->reg_read(bus->ctx, 3u);
            dst[i + 3] = bus->reg_read(bus->ctx, 3u);
        }
        break;
    default:
        i = 0;
        break;
    }
    for (; i < len; ++i)
        dst[i] = bus->reg_read(bus->ctx, 3u);
}

static void copy_out_c(rf8m_card *card, const uint8_t *src, uint32_t len)
{
    const rf8m_bus *bus = card->bus;
    uint32_t i;

    switch (card->shape) {
    case RF8M_SHAPE_UNROLL8:
        for (i = 0; i + 8u <= len; i += 8u) {
            bus->reg_write(bus->ctx, 3u, src[i + 0]);
            bus->reg_write(bus->ctx, 3u, src[i + 1]);
            bus->reg_write(bus->ctx, 3u, src[i + 2]);
            bus->reg_write(bus->ctx, 3u, src[i + 3]);
            bus->reg_write(bus->ctx, 3u, src[i + 4]);
            bus->reg_write(bus->ctx, 3u, src[i + 5]);
            bus->reg_write(bus->ctx, 3u, src[i + 6]);
            bus->reg_write(bus->ctx, 3u, src[i + 7]);
        }
        break;
    case RF8M_SHAPE_UNROLL4:
        for (i = 0; i + 4u <= len; i += 4u) {
            bus->reg_write(bus->ctx, 3u, src[i + 0]);
            bus->reg_write(bus->ctx, 3u, src[i + 1]);
            bus->reg_write(bus->ctx, 3u, src[i + 2]);
            bus->reg_write(bus->ctx, 3u, src[i + 3]);
        }
        break;
    default:
        i = 0;
        break;
    }
    for (; i < len; ++i)
        bus->reg_write(bus->ctx, 3u, src[i]);
}

static int check_range(const rf8m_card *card, uint32_t block,
                       uint32_t count, uint32_t *abs_block)
{
    if (!card || !card->present || !card->bus)
        return RF8M_ERR_NODEV;
    if (count == 0u)
        return RF8M_OK;
    if (block >= card->num_blocks)
        return RF8M_ERR_RANGE;
    if (count > card->num_blocks - block)
        return RF8M_ERR_RANGE;           /* overflow-safe block+count check */
    if (card->start_block >= RF8M_MAX_BLOCKS ||
        card->num_blocks > RF8M_MAX_BLOCKS ||
        card->start_block + card->num_blocks > RF8M_MAX_BLOCKS)
        return RF8M_ERR_RANGE;
    if (card->start_block + block >= RF8M_MAX_BLOCKS)
        return RF8M_ERR_RANGE;
    *abs_block = card->start_block + block;
    return RF8M_OK;
}

static int transfer_blocks(rf8m_card *card, uint32_t block, uint8_t *buf,
                           uint32_t count, int is_write)
{
    const rf8m_bus *bus;
    uint32_t abs_block, b, chunk;
    uint8_t *p = buf;
    int rc;

    rc = check_range(card, block, count, &abs_block);
    if (rc != RF8M_OK)
        return rc;
    if (is_write && !card->writable)
        return RF8M_ERR_ROFS;
    if (count == 0u)
        return RF8M_OK;
    if (!buf)
        return RF8M_ERR_INVAL;
    bus = card->bus;

    for (b = 0; b < count; ++b) {
        uint32_t base = (abs_block + b) * RF8M_BLOCK_SIZE;
        for (chunk = 0; chunk < RF8M_BLOCK_SIZE; chunk += RF8M_CHUNK_SIZE) {
            uint32_t n = RF8M_BLOCK_SIZE - chunk;
            if (n > RF8M_CHUNK_SIZE)
                n = RF8M_CHUNK_SIZE;
            if (bus->crit_enter)
                bus->crit_enter(bus->ctx);
            seek_abs(card, base + chunk);
            if (is_write) {
                if (bus->copy_out)
                    bus->copy_out(bus->ctx, p, (uint8_t)(n & 0xFFu));
                else
                    copy_out_c(card, p, n);
            } else {
                if (bus->copy_in)
                    bus->copy_in(bus->ctx, p, (uint8_t)(n & 0xFFu));
                else
                    copy_in_c(card, p, n);
            }
            if (bus->crit_exit)
                bus->crit_exit(bus->ctx);
            p += n;
        }
    }
    return RF8M_OK;
}

int rf8m_read_blocks(rf8m_card *card, uint32_t block, uint8_t *buf,
                     uint32_t count)
{
    return transfer_blocks(card, block, buf, count, 0);
}

int rf8m_write_blocks(rf8m_card *card, uint32_t block, const uint8_t *buf,
                      uint32_t count)
{
    return transfer_blocks(card, block, (uint8_t *)buf, count, 1);
}

static int read_abs_range(rf8m_card *card, uint32_t byte_addr, uint8_t *buf,
                          uint32_t len)
{
    const rf8m_bus *bus = card->bus;
    uint32_t off = 0;

    if (!bus || byte_addr >= RF8M_MEM_BYTES ||
        len > RF8M_MEM_BYTES - byte_addr)
        return RF8M_ERR_RANGE;
    while (off < len) {
        uint32_t n = len - off;
        if (n > RF8M_CHUNK_SIZE)
            n = RF8M_CHUNK_SIZE;
        if (bus->crit_enter)
            bus->crit_enter(bus->ctx);
        seek_abs(card, byte_addr + off);
        if (bus->copy_in)
            bus->copy_in(bus->ctx, buf + off, (uint8_t)(n & 0xFFu));
        else
            copy_in_c(card, buf + off, n);
        if (bus->crit_exit)
            bus->crit_exit(bus->ctx);
        off += n;
    }
    return RF8M_OK;
}

/* SRAM media layout guard (A2-4048): RPM partition metadata and ProDOS-like
 * volume signatures live in the RamFactor first 1 KiB (SRAM blocks 0..1),
 * never in slot-ROM byte $F8.  This read-only probe classifies those 1024
 * bytes as raw/erased (all $00 or all $FF) vs unrecognized non-zero metadata.
 * Read-only cards are always allowed; a writable extent that starts at block
 * >= 2 is explicitly non-overlapping and allowed; a writable extent that
 * overlaps blocks 0..1 is refused with -EOPNOTSUPP on non-raw metadata unless
 * allow_raw_disposable is set.  Issues zero DATA writes. */
int rf8m_layout_check(rf8m_card *card, int allow_raw_disposable)
{
    uint8_t buf[64];
    uint32_t off;
    int all_zero = 1, all_ff = 1, raw;

    if (!card || !card->present || !card->bus)
        return RF8M_ERR_NODEV;
    for (off = 0; off < 1024u; off += sizeof buf) {
        unsigned i;
        int rc = read_abs_range(card, off, buf, (uint32_t)sizeof buf);
        if (rc != RF8M_OK)
            return rc;
        for (i = 0; i < sizeof buf; ++i) {
            if (buf[i] != 0x00u)
                all_zero = 0;
            if (buf[i] != 0xFFu)
                all_ff = 0;
        }
    }
    raw = all_zero || all_ff;
    if (!card->writable)
        return RF8M_OK;              /* read-only inspection allowed */
    if (card->start_block >= 2u)
        return RF8M_OK;              /* non-overlapping disposable extent */
    if (raw)
        return RF8M_OK;              /* erased raw media */
    if (allow_raw_disposable)
        return RF8M_OK;              /* explicit opt-in override */
    return RF8M_ERR_LAYOUT;
}
