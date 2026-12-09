/* df_core.h -- Minix v2 superblock/bitmap usage + df formatting (A2-697).
 * Pure C over in-memory bytes, so the same counter serves an image file the
 * CLI reads at offset 1024 and the host tests. Also the minimal fsck check
 * (df_sb_validate) the future /bin/fsck will reuse: magic, geometry, and
 * firstdatazone agreement with imap+zmap+inode-table size (mirrors the
 * mount-time checks in os/maux/vfs/minix_ro.c).
 *
 * Superblock (zone 1, little-endian): ninodes@0 u16, nzones@2 u16 (0 in v2),
 * imap_blocks@4, zmap_blocks@6, firstdatazone@8, log_zone_size@10 (0 = 1KiB),
 * max_size@12 u32, magic@16 (0x2478), state@18, zones@20 u32.
 * Bitmap convention (mkfs.minix): bit 0 reserved; imap bit n = inode n;
 * zmap bit (zone - firstdatazone + 1) = absolute data zone.
 */
#ifndef DF_CORE_H
#define DF_CORE_H

#define DF_MAGIC      0x2478u
#define DF_SB_LEN     28
#define DF_ZONE_BYTES 1024UL

struct df_sb {
    unsigned ninodes, imap_blocks, zmap_blocks, firstdatazone;
    unsigned log_zone_size, magic, state;
    unsigned long zones;                  /* total 1 KiB zones */
};

static unsigned df_rd16(const unsigned char *b, int off)
{
    return (unsigned)b[off] | ((unsigned)b[off + 1] << 8);
}

static unsigned long df_rd32(const unsigned char *b, int off)
{
    return (unsigned long)df_rd16(b, off) |
           ((unsigned long)df_rd16(b, off + 2) << 16);
}

int df_parse_sb(const unsigned char *buf, unsigned len, struct df_sb *out)
{
    if (!buf || !out || len < DF_SB_LEN)
        return -1;
    out->ninodes = df_rd16(buf, 0);
    out->imap_blocks = df_rd16(buf, 4);
    out->zmap_blocks = df_rd16(buf, 6);
    out->firstdatazone = df_rd16(buf, 8);
    out->log_zone_size = df_rd16(buf, 10);
    out->magic = df_rd16(buf, 16);
    out->state = df_rd16(buf, 18);
    out->zones = df_rd32(buf, 20);
    return 0;
}

/* Inode-table zones for ninodes 64-byte inodes (zone 1 + bitmaps precede). */
unsigned long df_inode_tab_zones(unsigned ninodes)
{
    return ((unsigned long)ninodes * 64UL + DF_ZONE_BYTES - 1UL) / DF_ZONE_BYTES;
}

/* 0 = structurally sound (fsck-lite), -1 = corrupt/inconsistent. */
int df_sb_validate(const struct df_sb *sb)
{
    unsigned long expect;
    if (!sb)
        return -1;
    if (sb->magic != DF_MAGIC)
        return -1;
    if (sb->ninodes < 2 || sb->zones == 0)
        return -1;
    if (sb->log_zone_size != 0)
        return -1;                        /* only 1 KiB zones in this lab */
    if (sb->imap_blocks == 0 || sb->zmap_blocks == 0)
        return -1;
    expect = 2UL + sb->imap_blocks + sb->zmap_blocks +
             df_inode_tab_zones(sb->ninodes);
    if ((unsigned long)sb->firstdatazone != expect)
        return -1;
    if ((unsigned long)sb->firstdatazone >= sb->zones)
        return -1;
    return 0;
}

int df_bmap_bit(const unsigned char *map, unsigned long idx)
{
    if (!map)
        return -1;
    return (map[idx >> 3] >> (idx & 7u)) & 1u;
}

/* Free (zero) bits among the first nvalid bits; padding bits are ignored. */
unsigned long df_count_free(const unsigned char *map, unsigned long nvalid)
{
    unsigned long i, free_n = 0;
    if (!map)
        return 0;
    for (i = 0; i < nvalid; i++)
        if (df_bmap_bit(map, i) == 0)
            free_n++;
    return free_n;
}

/* Data zones are zones[firstdatazone, zones); zmap bit for zone z is
 * (z - firstdatazone + 1), so valid zmap bits = 1 + (zones-firstdatazone). */
unsigned long df_free_zones(const struct df_sb *sb, const unsigned char *zmap)
{
    unsigned long nvalid;
    if (!sb || !zmap || df_sb_validate(sb) != 0)
        return 0;
    nvalid = 1UL + (sb->zones - sb->firstdatazone);
    return df_count_free(zmap, nvalid);
}

/* Free inodes: imap bits 1..ninodes (bit 0 reserved, bit ninodes may exist
 * as padding for inode ninodes itself since inodes are 1-based up to ninodes;
 * valid count = ninodes+1). */
unsigned long df_free_inodes(const struct df_sb *sb, const unsigned char *imap)
{
    if (!sb || !imap || df_sb_validate(sb) != 0)
        return 0;
    return df_count_free(imap, (unsigned long)sb->ninodes + 1UL);
}

struct df_usage {
    unsigned long total;     /* 1 KiB zones, or inodes */
    unsigned long free_n;
    unsigned long used;
    unsigned pct;            /* ceil(100*used/total), 0 when total==0 */
};

void df_make_usage(unsigned long total, unsigned long free_n, struct df_usage *u)
{
    if (!u)
        return;
    u->total = total;
    u->free_n = free_n > total ? total : free_n;
    u->used = total - u->free_n;
    u->pct = total ? (unsigned)((u->used * 100UL + total - 1UL) / total) : 0;
}

/* Human size for a KiB count: "512", "1.5K", "2.0M", "1.2G". Writes into
 * out[cap]; returns length or -1. One decimal, truncated (not rounded) so
 * the parts always sum sanely on a 6502. */
static int df_put_ulong(char *out, int cap, int *len, unsigned long v)
{
    char rev[20];
    int r = 0;
    if (v == 0)
        rev[r++] = '0';
    while (v > 0 && r < (int)sizeof rev) {
        rev[r++] = (char)('0' + (int)(v % 10UL));
        v /= 10UL;
    }
    while (r > 0 && *len < cap - 1)
        out[(*len)++] = rev[--r];
    return *len < cap - 1 || r == 0 ? 0 : -1;
}

int df_human(unsigned long kib, char *out, int cap)
{
    unsigned long unit = 1024UL;
    char suffix = 'K';
    int len = 0;

    if (!out || cap < 2)
        return -1;
    out[0] = '\0';
    if (kib >= 1024UL * 1024UL) {
        unit = 1024UL * 1024UL;
        suffix = 'M';
        if (kib >= 1024UL * 1024UL * 1024UL) {
            unit *= 1024UL;
            suffix = 'G';
        }
    }
    if (kib < 1024UL) {
        if (df_put_ulong(out, cap, &len, kib) != 0)
            return -1;
        out[len] = '\0';
        return len;
    }
    if (df_put_ulong(out, cap, &len, kib / unit) != 0)
        return -1;
    if (len < cap - 1) out[len++] = '.';
    if (len < cap - 1) out[len++] = (char)('0' + (int)(((kib % unit) * 10UL) / unit));
    if (len < cap - 1) out[len++] = suffix;
    out[len] = '\0';
    return len;
}

struct df_opts {
    int human;
    int inodes_only;
    const char *path;                     /* NULL = default /mnt/MINIX */
};

/* Parse [-h] [-i] [--] [path]; operands after the first are rejected by the
 * caller-visible count in *nops. Returns operand index or -1 on bad flag. */
int df_parse(int argc, char **argv, struct df_opts *out, int *nops)
{
    int i = 1, ops = 0;
    if (!out || !nops)
        return -1;
    out->human = 0;
    out->inodes_only = 0;
    out->path = (const char *)0;
    while (i < argc) {
        const char *a = argv[i];
        if (a[0] == '-' && a[1] && a[1] != '-') {
            int j;
            for (j = 1; a[j]; j++) {
                if (a[j] == 'h') out->human = 1;
                else if (a[j] == 'i') out->inodes_only = 1;
                else return -1;
            }
            i++;
        } else if (a[0] == '-' && a[1] == '-' && a[2] == '\0') {
            i++;
            break;
        } else if (a[0] == '-' && a[1]) {
            return -1;                    /* unknown long flag */
        } else {
            if (ops == 0)
                out->path = a;
            ops++;
            i++;
        }
    }
    while (i < argc) {                    /* operands after -- */
        if (ops == 0)
            out->path = argv[i];
        ops++;
        i++;
    }
    *nops = ops;
    return 0;
}

#endif /* DF_CORE_H */
