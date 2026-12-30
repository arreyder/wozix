/* swap128.c -- see swap128.h. Freestanding, zero-malloc, 16-bit-safe:
 * block/slot/offset arithmetic is uint16_t throughout (volumes >32 MiB
 * are out of scope for a stock //e SmartPort card). */
#include "swap128.h"
#include <string.h>


#define HDR_VERSION_OFF 8
#define HDR_SLOT_OFF    9
#define HDR_IMGBLK_OFF  10
#define HDR_IMGLEN_OFF  12
#define HDR_CKSUM_OFF   16
#define HDR_TOTAL_OFF   18
#define HDR_REGS_OFF    20
#define HDR_ZP_OFF      32

static uint16_t rd16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | (uint16_t)((uint16_t)p[1] << 8));
}
static void wr16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static int slot_base(const sw128_t *sw, uint8_t slot, uint16_t *base_out)
{
    uint16_t base;
    if (!sw ||
        !((uintptr_t)sw->blk_rd | (uintptr_t)sw->blk_wr |
          (uintptr_t)sw->mem_rd | (uintptr_t)sw->mem_wr |
          (uintptr_t)sw->buf))
        return SW_EINVAL;
    if (slot >= SW_MAX_SLOTS)
        return SW_ESLOT;
    /* bases are slot*94 = (slot<<6)+(slot<<5)-(slot<<1) (A2-1159) */
    base = (uint16_t)(((uint16_t)slot << 6) + ((uint16_t)slot << 5) - ((uint16_t)slot << 1));
    if (sw->dev_blocks == 0 ||
        ((uint16_t)(base + SW_TOTAL_BLOCKS) > sw->dev_blocks))
        return SW_ESLOT;
    *base_out = base;
    return SW_OK;
}

static __attribute__((noinline)) uint16_t sum_bytes(const uint8_t *p, uint16_t n)
{
    uint16_t sum = 0;
    while (n--)
        sum = (uint16_t)(sum + *p++);
    return sum;
}

static void zero512(uint8_t *p)
{
    uint16_t i;
    for (i = 0; i < 512; ++i)
        p[i] = 0;
}

/* Header block build + write, split out of sw128_store (A2-1129) so the
 * KSEG-resident store entry stays small: this helper falls through to the
 * arena in wozix.ld. noinline is load-bearing for the placement. */
static __attribute__((noinline)) int sw128_store_header(sw128_t *sw, uint16_t base,
                                                       uint8_t slot, const uint8_t regs[5],
                                                       uint16_t sum)
{
    uint8_t *buf = sw->buf;
    /* Header last: a torn store never leaves a valid-looking slot. */
    zero512(buf);
    memcpy(buf, SW_HDR_MAGIC, 8);
    wr16(buf + HDR_VERSION_OFF, (uint16_t)((uint16_t)SW_VERSION | ((uint16_t)slot << 8)));
    /* buf is zeroed: imgblk/total fit one byte each (92/94 < 256). */
    buf[HDR_IMGBLK_OFF] = (uint8_t)SW_IMG_BLOCKS;
    buf[HDR_CKSUM_OFF] = (uint8_t)(sum & 0xFFu);
    buf[HDR_CKSUM_OFF + 1] = (uint8_t)(sum >> 8);
    buf[HDR_TOTAL_OFF] = (uint8_t)SW_TOTAL_BLOCKS;
    memcpy(buf + HDR_REGS_OFF, regs, 5);
    sw->mem_rd(sw->ctx, 0x0000, buf + HDR_ZP_OFF, 256);
    if (sw->blk_wr(sw->ctx, base, buf) != 0)
        return SW_EIO;
    return SW_OK;
}

int sw128_store(sw128_t *sw, uint8_t slot, const uint8_t regs[5])
{
    uint16_t base, i, sum = 0, addr;
    uint8_t *buf;
    int rc;
    if (!regs)
        return SW_EINVAL;
    rc = slot_base(sw, slot, &base);
    if (rc != SW_OK)
        return rc;
    buf = sw->buf;

    /* Stack page first, accumulating the checksum. */
    zero512(buf);
    sw->mem_rd(sw->ctx, 0x0100, buf, 256);
    sum = (uint16_t)(sum + sum_bytes(buf, 256));
    if (sw->blk_wr(sw->ctx, (uint16_t)(base + 1), buf) != 0)
        return SW_EIO;

    /* Image blocks, checksum accumulated while streaming to disk. */
    addr = (uint16_t)SW_IMG_BASE;
    for (i = 0; i < SW_IMG_BLOCKS; ++i) {
        sw->mem_rd(sw->ctx, addr, buf, 512);
        addr = (uint16_t)(addr + 512);
        sum = (uint16_t)(sum + sum_bytes(buf, 512));
        if (sw->blk_wr(sw->ctx, (uint16_t)(base + 2 + i), buf) != 0)
            return SW_EIO;
    }

    return sw128_store_header(sw, base, slot, regs, sum);
}

int sw128_load(sw128_t *sw, uint8_t slot, uint8_t regs_out[5])
{
    uint16_t base, i, sum = 0, want, addr;
    uint8_t *buf;
    int rc;
    rc = slot_base(sw, slot, &base);
    if (rc != SW_OK)
        return rc;
    buf = sw->buf;
    if (sw->blk_rd(sw->ctx, base, buf) != 0)
        return SW_EIO;
    for (i = 0; i < 8; ++i)
        if (buf[i] != (uint8_t)SW_HDR_MAGIC[i])
            return SW_EBADMAGIC;
    if (buf[HDR_VERSION_OFF] != (uint8_t)SW_VERSION)
        return SW_EVERSION;
    if (buf[HDR_SLOT_OFF] != slot)
        return SW_ESLOT;
    if (buf[HDR_IMGBLK_OFF] != (uint8_t)SW_IMG_BLOCKS || buf[HDR_IMGBLK_OFF + 1] != 0 ||
        buf[HDR_TOTAL_OFF] != (uint8_t)SW_TOTAL_BLOCKS || buf[HDR_TOTAL_OFF + 1] != 0)
        return SW_EINVAL;
    want = rd16(buf + HDR_CKSUM_OFF);
    if (regs_out)
        for (i = 0; i < 5; ++i)
            regs_out[i] = buf[HDR_REGS_OFF + i];

    /* Single restore pass; checksum compared at the end (restore-then-fail). */
    sw->mem_wr(sw->ctx, 0x0000, buf + HDR_ZP_OFF, 256);
    if (sw->blk_rd(sw->ctx, (uint16_t)(base + 1), buf) != 0)
        return SW_EIO;
    sum = (uint16_t)(sum + sum_bytes(buf, 256));
    sw->mem_wr(sw->ctx, 0x0100, buf, 256);
    addr = (uint16_t)SW_IMG_BASE;
    for (i = 0; i < SW_IMG_BLOCKS; ++i) {
        if (sw->blk_rd(sw->ctx, (uint16_t)(base + 2 + i), buf) != 0)
            return SW_EIO;
        sum = (uint16_t)(sum + sum_bytes(buf, 512));
        sw->mem_wr(sw->ctx, addr, buf, 512);
        addr = (uint16_t)(addr + 512);
    }
    return sum == want ? SW_OK : SW_EBADCKSUM;
}
