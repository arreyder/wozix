/* lsblk_core.h -- classify a volume from its first 2 KiB (A2-648).
 *
 * Two on-disk formats matter here and both identify themselves near offset
 * 1024: Minix v2 puts its superblock there (magic at +16, LE), and
 * ProDOS puts its volume directory at blocks 2..4, whose header block starts
 * at the same offset. The ProDOS offsets are the ones os/maux/vfs/prodos_ro.c
 * uses: entry length at +4+0x1F ($27), bitmap block at +4+0x23, total blocks
 * at +4+0x25. Pure C, host-testable. */
#ifndef LSBLK_CORE_H
#define LSBLK_CORE_H

#include <stdint.h>

#define LSBK_UNKNOWN 0
#define LSBK_MINIX   1
#define LSBK_PRODOS  2

struct lsblk_info {
    unsigned kind;      /* LSBK_* */
    char name[17];      /* volume label when the format has one */
    uint32_t blocks;    /* 512-byte blocks (0 = unknown) */
};

static inline uint16_t lsbk_u16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static inline uint32_t lsbk_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline int lsblk_classify(const uint8_t *b, unsigned len, struct lsblk_info *o)
{
    unsigned i;

    o->name[0] = '\0';
    o->blocks = 0;
    o->kind = LSBK_UNKNOWN;

    if (len >= 1024 + 24 && lsbk_u16(b + 1024 + 16) == 0x2478) {
        /* Minix v2: magic 0x2478, 1 KiB zones; s_zones is at +20 (v2). */
        uint32_t zones = lsbk_u32(b + 1024 + 20);
        o->kind = LSBK_MINIX;
        o->blocks = zones * 2u;
        return 1;
    }
    if (len >= 1028 + 0x27 && (b[1028] & 0xF0u) == 0xF0u && b[1028 + 0x1F] == 0x27u) {
        unsigned nl = b[1028] & 0x0Fu;
        o->kind = LSBK_PRODOS;
        o->blocks = lsbk_u16(b + 1028 + 0x25);
        if (nl > 15u)
            nl = 15u;
        for (i = 0; i < nl; ++i)
            o->name[i] = (char)(b[1029 + i] & 0x7Fu);
        o->name[nl] = '\0';
        return 1;
    }
    return 0;
}

/* Human size of a 512-byte-block count into buf (never overflows). */
static inline unsigned lsblk_size(char *buf, unsigned cap, uint32_t blocks)
{
    uint32_t kb = blocks / 2u, whole;
    unsigned len = 0, i = 0, n;
    char d[12];

    if (kb >= 1024u)
        whole = kb / 1024u;
    else
        whole = kb;
    if (blocks == 0) {
        const char *z = "-";
        while (z[len] && len + 1u < cap) buf[len] = z[len], ++len;
        buf[len] = '\0';
        return len;
    }
    /* A2-1783: two digits per /100 (pair table) instead of %10 per digit */
    {
        static const char lbk_dec2[] =
            "00010203040506070809" "10111213141516171819"
            "20212223242526272829" "30313233343536373839"
            "40414243444546474849" "50515253545556575859"
            "60616263646566676869" "70717273747576777879"
            "80818283848586878889" "90919293949596979899";
        while (whole >= 100u && i + 2u <= sizeof d) {
            uint32_t qq = whole / 100u;
            unsigned r = whole - qq * 100u;
            d[i++] = lbk_dec2[r * 2 + 1];
            d[i++] = lbk_dec2[r * 2];
            whole = qq;
        }
        if (whole >= 10u && i + 2u <= sizeof d) {
            d[i++] = lbk_dec2[whole * 2 + 1];
            d[i++] = lbk_dec2[whole * 2];
            whole = 0;
        }
    }
    if (whole || !i)
        do { d[n = i++] = (char)('0' + (whole % 10u)); whole /= 10u; } while (whole && i < sizeof d);
    while (i && len + 1u < cap) buf[len++] = d[--i];
    {
        const char *u = (kb >= 1024u) ? " MiB" : " KiB";
        while (*u && len + 1u < cap) buf[len++] = *u++;
    }
    buf[len] = '\0';
    return len;
}

#endif
