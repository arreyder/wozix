/* fsck_core.h -- read-only Minix v2 checker core (A2-699).
 * Pure C over a zone-read callback: the CLI backs it with lseek+read on an
 * image opened O_RDONLY (fsck never writes), the host differential test
 * backs it with pread. The walk mirrors internal/a2minix/fsck.go (the Go
 * oracle) check for check, so clean/dirty verdicts agree on images both
 * tools can read:
 *   superblock magic/geometry, reserved bitmap bits, inode size bound,
 *   zone-pointer ranges (direct/single/double-indirect data zones, the
 *   indirect blocks themselves, and the double-indirect master children),
 *   directory size multiple of 32, '.'/'..' targets, dirent name sanity
 *   (non-empty, no '/', <=30 chars), dirent inode range, imap/zmap versus
 *   reachability, double-allocation, and nlinks versus counted references.
 * Deliberate differences from the Go oracle, all stricter or documented:
 *   - s_state != 1 (clean) is a fault (brief requirement; mkfs writes 1).
 *   - firstdatazone must equal the computed metadata end exactly.
 *   - triple-indirect (zone[9]) data blocks are not counted, as in Go.
 * Allocation bounds (fixed-size ctx, no heap): ninodes <= FSCK_MAX_INODES,
 * zones <= FSCK_MAX_ZONES; larger volumes report FSCK_F_TOO_LARGE. An
 * 8 MiB card volume (8192 zones, ~2730 inodes) fits; the caps are set by
 * the $0800-$BE00 target window, not by the format.
 */
#ifndef FSCK_CORE_H
#define FSCK_CORE_H

#include "df_core.h"

#define FSCK_MAX_INODES 8192u
#define FSCK_MAX_ZONES  8192u
#define FSCK_MAX_DEPTH  32

/* Fault classes (result mask bits). Verdict: mask != 0 means dirty. */
#define FSCK_F_MAGIC     0x0001u  /* superblock magic != 0x2478 */
#define FSCK_F_GEOMETRY  0x0002u  /* log_zone_size, zones==0, metadata fit */
#define FSCK_F_RESERVED  0x0004u  /* bitmap bit 0 clear */
#define FSCK_F_INODE     0x0008u  /* inode out of range / unreadable */
#define FSCK_F_SIZE      0x0010u  /* size exceeds volume */
#define FSCK_F_ZONE      0x0020u  /* zone pointer out of [firstdata, zones) */
#define FSCK_F_ZONEDUP   0x0040u  /* zone referenced more than once */
#define FSCK_F_DIRSIZE   0x0080u  /* dir size not multiple of 32 / too short */
#define FSCK_F_DOT       0x0100u  /* '.' does not point at its directory */
#define FSCK_F_DOTDOT    0x0200u  /* root '..' does not point at root */
#define FSCK_F_DIRENT    0x0400u  /* bad dirent name or dangling reference */
#define FSCK_F_MODE      0x0800u  /* unsupported inode mode */
#define FSCK_F_NLINKS    0x1000u  /* nlinks != counted directory references */
#define FSCK_F_IMAP      0x2000u  /* imap vs reachable inodes mismatch */
#define FSCK_F_ZMAP      0x4000u  /* zmap vs reachable zones mismatch */
#define FSCK_F_STATE     0x8000u  /* s_state != clean (1) */
#define FSCK_F_TOO_LARGE 0x10000u /* volume beyond this build's fixed bounds */
#define FSCK_F_IO        0x20000u /* zone read callback failed */

struct fsck_inode {
    unsigned mode, nlinks, uid, gid;
    unsigned long size;
    unsigned long atime, mtime, ctime;
    unsigned long zone[10];
};

struct fsck_result {
    unsigned long mask;   /* long: fault bits go past 16 bits on the 6502 */
    unsigned faults;
    unsigned long inodes_seen;
    unsigned long zones_used;
    unsigned state;
};

/* Read one 1 KiB zone (zone number -> buf[1024]). 0 ok, -1 error. */
typedef int (*fsck_read_zone_fn)(void *ctx, unsigned long zone,
                                 unsigned char *buf);

struct fsck_ctx {
    fsck_read_zone_fn read_zone;
    void *io_ctx;
    struct df_sb sb;
    unsigned char imap[FSCK_MAX_INODES / 8];
    unsigned char zmap[FSCK_MAX_ZONES / 8];
    unsigned char refs[FSCK_MAX_INODES];       /* saturating, 255 max */
    unsigned char zone_refs[FSCK_MAX_ZONES];   /* saturating */
    unsigned char seen[FSCK_MAX_INODES / 8];   /* bitset */
    unsigned char zone_buf[1024];
    unsigned char dir_buf[1024];
    struct fsck_result res;
};

void fsck_parse_inode(const unsigned char *b, struct fsck_inode *out)
{
    int i;
    if (!b || !out)
        return;
    out->mode = df_rd16(b, 0);
    out->nlinks = df_rd16(b, 2);
    out->uid = df_rd16(b, 4);
    out->gid = df_rd16(b, 6);
    out->size = df_rd32(b, 8);
    out->atime = df_rd32(b, 12);
    out->mtime = df_rd32(b, 16);
    out->ctime = df_rd32(b, 20);
    for (i = 0; i < 10; i++)
        out->zone[i] = df_rd32(b, 24 + 4 * i);
}

static void fc_fault(struct fsck_ctx *c, unsigned long bit)
{
    c->res.mask |= bit;
    c->res.faults++;
}

static int fc_bit(const unsigned char *m, unsigned long idx)
{
    return (m[idx >> 3] >> (idx & 7u)) & 1u;
}

static void fc_set_bit(unsigned char *m, unsigned long idx)
{
    m[idx >> 3] |= (unsigned char)(1u << (idx & 7u));
}

/* Inode table starts after boot+superblock zones and both bitmaps. */
static unsigned long fc_inode_tab_zone(const struct fsck_ctx *c)
{
    return 2UL + c->sb.imap_blocks + c->sb.zmap_blocks;
}

static int fc_read_inode(struct fsck_ctx *c, unsigned long ino,
                         struct fsck_inode *out)
{
    unsigned long zslot, off;
    if (ino < 1 || ino > c->sb.ninodes)
        return -1;
    zslot = (ino - 1) / 16UL;
    off = ((ino - 1) % 16UL) * 64UL;
    if (c->read_zone(c->io_ctx, fc_inode_tab_zone(c) + zslot,
                     c->zone_buf) != 0)
        return -1;
    fsck_parse_inode(c->zone_buf + off, out);
    return 0;
}

static unsigned long fc_rd32(const unsigned char *b, int off)
{
    return df_rd32(b, off);
}

/* Logical block -> absolute zone (0 = hole). Mirrors Go zoneAt (direct,
 * single-, double-indirect; triple-indirect reads as a hole here too). */
static unsigned long fc_zone_at(struct fsck_ctx *c, const struct fsck_inode *in,
                                unsigned long idx)
{
    unsigned char *b = c->zone_buf;
    unsigned long sub;
    if (idx < 7)
        return in->zone[idx];
    if (idx < 7 + 256) {
        if (in->zone[7] == 0)
            return 0;
        if (c->read_zone(c->io_ctx, in->zone[7], b) != 0)
            return 0;
        return fc_rd32(b, (int)(idx - 7) * 4);
    }
    if (idx < 7 + 256 + 256UL * 256UL) {
        unsigned long d = (idx - 7 - 256) / 256UL;
        if (in->zone[8] == 0)
            return 0;
        if (c->read_zone(c->io_ctx, in->zone[8], b) != 0)
            return 0;
        sub = fc_rd32(b, (int)d * 4);
        if (sub == 0)
            return 0;
        if (c->read_zone(c->io_ctx, sub, c->dir_buf) != 0)
            return 0;
        return fc_rd32(c->dir_buf, (int)((idx - 7 - 256) % 256UL) * 4);
    }
    return 0;
}

static int fc_zone_in_range(const struct fsck_ctx *c, unsigned long z)
{
    return z >= c->sb.firstdatazone && z < c->sb.zones;
}

static void fc_count_zone(struct fsck_ctx *c, unsigned long z)
{
    if (z == 0)
        return;
    if (!fc_zone_in_range(c, z)) {
        fc_fault(c, FSCK_F_ZONE);
        return;
    }
    if (c->zone_refs[z] < 255)
        c->zone_refs[z]++;
}

/* Tally every zone an inode references (Go countInodeZones, plus the
 * range check on indirect blocks the brief asks for). */
static void fc_count_inode_zones(struct fsck_ctx *c, const struct fsck_inode *in)
{
    unsigned long nblocks = (in->size + 1023UL) / 1024UL;
    unsigned long i;
    for (i = 0; i < nblocks; i++)
        fc_count_zone(c, fc_zone_at(c, in, i));
    fc_count_zone(c, in->zone[7]);
    if (in->zone[8] != 0) {
        fc_count_zone(c, in->zone[8]);
        if (fc_zone_in_range(c, in->zone[8]) &&
            c->read_zone(c->io_ctx, in->zone[8], c->zone_buf) == 0) {
            int k;
            for (k = 0; k < 256; k++)
                fc_count_zone(c, fc_rd32(c->zone_buf, k * 4));
        }
    }
}

static void fc_walk(struct fsck_ctx *c, unsigned long ino, int depth);

/* Read logical block `blk` of a directory inode into c->dir_buf via
 * fc_zone_at. Zero-fills holes. Returns 0 ok, -1 on IO error. */
static int fc_read_dir_block(struct fsck_ctx *c, const struct fsck_inode *in,
                             unsigned long blk)
{
    unsigned long z = fc_zone_at(c, in, blk);
    int i;
    if (z == 0) {
        for (i = 0; i < 1024; i++)
            c->dir_buf[i] = 0;
        return 0;
    }
    if (!fc_zone_in_range(c, z))
        return -1;                        /* already faulted by the counter */
    return c->read_zone(c->io_ctx, z, c->dir_buf) == 0 ? 0 : -1;
}

static void fc_walk(struct fsck_ctx *c, unsigned long ino, int depth)
{
    struct fsck_inode in;
    unsigned long nblocks, blk;
    int off;

    if (ino < 1 || ino > c->sb.ninodes) {
        fc_fault(c, FSCK_F_INODE);
        return;
    }
    if (fc_bit(c->seen, ino)) {
        fc_fault(c, FSCK_F_INODE);
        return;
    }
    fc_set_bit(c->seen, ino);
    c->res.inodes_seen++;
    if (fc_read_inode(c, ino, &in) != 0) {
        fc_fault(c, FSCK_F_IO);
        return;
    }
    if (in.size > c->sb.zones * 1024UL) {
        fc_fault(c, FSCK_F_SIZE);
        return;
    }
    fc_count_inode_zones(c, &in);

    if ((in.mode & 0170000u) == 0040000u) {          /* directory */
        unsigned long total_bytes;
        if (in.size % 32UL != 0)
            fc_fault(c, FSCK_F_DIRSIZE);
        if (in.size < 64UL) {
            fc_fault(c, FSCK_F_DIRSIZE);
            return;
        }
        total_bytes = in.size;
        nblocks = (total_bytes + 1023UL) / 1024UL;
        for (blk = 0; blk < nblocks; blk++) {
            /* Collect this block's regular children first: recursing into
             * a child directory reuses dir_buf, so acting on entries
             * mid-scan would corrupt the rest of the parent block. */
            unsigned kids[32];
            int nkids = 0;
            if (fc_read_dir_block(c, &in, blk) != 0) {
                fc_fault(c, FSCK_F_IO);
                return;
            }
            for (off = 0; off < 1024; off += 32) {
                unsigned long pos = blk * 1024UL + (unsigned long)off;
                unsigned child;
                int nlen, bad, i;
                if (pos + 32UL > total_bytes)
                    break;
                child = df_rd16(c->dir_buf, off);
                if (pos == 0) {                       /* '.' */
                    if (child != ino)
                        fc_fault(c, FSCK_F_DOT);
                    if (child >= 1 && child <= c->sb.ninodes &&
                        c->refs[child] < 255)
                        c->refs[child]++;
                    continue;
                }
                if (pos == 32UL) {                    /* '..' */
                    if (ino == 1 && child != 1)
                        fc_fault(c, FSCK_F_DOTDOT);
                    if (child >= 1 && child <= c->sb.ninodes &&
                        c->refs[child] < 255)
                        c->refs[child]++;
                    continue;
                }
                if (child == 0)
                    continue;
                nlen = 0;
                while (nlen < 30 && c->dir_buf[off + 2 + nlen] != 0)
                    nlen++;
                bad = nlen == 0 || nlen > 30;
                for (i = 0; i < nlen; i++)
                    if (c->dir_buf[off + 2 + i] == '/')
                        bad = 1;
                if (bad)
                    fc_fault(c, FSCK_F_DIRENT);
                if (child > c->sb.ninodes) {
                    fc_fault(c, FSCK_F_DIRENT);
                    continue;
                }
                if (c->refs[child] < 255)
                    c->refs[child]++;
                if (nkids < 32)
                    kids[nkids++] = child;
            }
            for (off = 0; off < nkids; off++) {
                unsigned long child = kids[off];
                struct fsck_inode ch;
                if (fc_bit(c->seen, child))
                    continue;             /* duplicate ref: nlinks covers it */
                if (fc_read_inode(c, child, &ch) != 0) {
                    fc_fault(c, FSCK_F_DIRENT);
                    continue;
                }
                if ((ch.mode & 0170000u) == 0040000u) {
                    if (depth >= FSCK_MAX_DEPTH) {
                        fc_fault(c, FSCK_F_DIRSIZE);
                        fc_set_bit(c->seen, child);
                        c->res.inodes_seen++;
                        continue;
                    }
                    fc_walk(c, child, depth + 1);
                } else {
                    fc_set_bit(c->seen, child);
                    c->res.inodes_seen++;
                    fc_count_inode_zones(c, &ch);
                    if ((ch.mode & 0170000u) != 0100000u &&
                        (ch.mode & 0170000u) != 0120000u)
                        fc_fault(c, FSCK_F_MODE);
                }
            }
        }
        return;
    }
    if ((in.mode & 0170000u) != 0100000u && (in.mode & 0170000u) != 0120000u)
        fc_fault(c, FSCK_F_MODE);
}

/* Run the whole check. sb_bytes points at the 1024-byte superblock zone.
 * Returns 0 when the run completed (verdict in *out), -1 on bad args. */
int fsck_run(struct fsck_ctx *c, fsck_read_zone_fn read_zone, void *io_ctx,
             const unsigned char *sb_bytes, struct fsck_result *out)
{
    unsigned long ino;
    unsigned blocks_to_read;
    unsigned long expect_first;

    if (!c || !read_zone || !sb_bytes || !out)
        return -1;
    {
        int i;
        for (i = 0; i < (int)sizeof c->imap; i++) c->imap[i] = 0;
        for (i = 0; i < (int)sizeof c->zmap; i++) c->zmap[i] = 0;
        for (i = 0; i < (int)sizeof c->refs; i++) c->refs[i] = 0;
        for (i = 0; i < (int)sizeof c->zone_refs; i++) c->zone_refs[i] = 0;
        for (i = 0; i < (int)sizeof c->seen; i++) c->seen[i] = 0;
    }
    c->read_zone = read_zone;
    c->io_ctx = io_ctx;
    c->res.mask = 0;
    c->res.faults = 0;
    c->res.inodes_seen = 0;
    c->res.zones_used = 0;
    c->res.state = 0;

    if (df_parse_sb(sb_bytes, 1024, &c->sb) != 0) {
        *out = c->res;
        out->mask |= FSCK_F_MAGIC;
        out->faults++;
        return 0;
    }
    c->res.state = c->sb.state;
    if (c->sb.magic != 0x2478u)
        fc_fault(c, FSCK_F_MAGIC);
    if (c->sb.log_zone_size != 0 || c->sb.zones == 0 || c->sb.ninodes < 2)
        fc_fault(c, FSCK_F_GEOMETRY);
    expect_first = 2UL + c->sb.imap_blocks + c->sb.zmap_blocks +
                   df_inode_tab_zones(c->sb.ninodes);
    if ((unsigned long)c->sb.firstdatazone != expect_first ||
        (unsigned long)c->sb.firstdatazone >= c->sb.zones)
        fc_fault(c, FSCK_F_GEOMETRY);
    if (c->sb.state != 1)
        fc_fault(c, FSCK_F_STATE);
    if (c->sb.ninodes > FSCK_MAX_INODES || c->sb.zones > FSCK_MAX_ZONES ||
        c->sb.firstdatazone >= c->sb.zones) {
        fc_fault(c, FSCK_F_TOO_LARGE);
        *out = c->res;
        return 0;
    }

    /* Load bitmaps through the zone callback. */
    blocks_to_read = c->sb.imap_blocks;
    {
        unsigned b;
        for (b = 0; b < blocks_to_read; b++) {
            unsigned char *dst = c->imap + (b * 1024u);
            unsigned room = (unsigned)sizeof c->imap - b * 1024u;
            if (room == 0)
                break;
            if (c->read_zone(c->io_ctx, 2UL + b, c->zone_buf) != 0) {
                fc_fault(c, FSCK_F_IO);
                break;
            }
            {
                unsigned k, n = room < 1024u ? room : 1024u;
                for (k = 0; k < n; k++)
                    dst[k] = c->zone_buf[k];
            }
        }
        for (b = 0; b < c->sb.zmap_blocks; b++) {
            unsigned char *dst = c->zmap + (b * 1024u);
            unsigned room = (unsigned)sizeof c->zmap - b * 1024u;
            unsigned k, n;
            if (room == 0)
                break;
            if (c->read_zone(c->io_ctx, 2UL + c->sb.imap_blocks + b,
                             c->zone_buf) != 0) {
                fc_fault(c, FSCK_F_IO);
                break;
            }
            n = room < 1024u ? room : 1024u;
            for (k = 0; k < n; k++)
                dst[k] = c->zone_buf[k];
        }
    }
    if (!fc_bit(c->imap, 0))
        fc_fault(c, FSCK_F_RESERVED);
    if (!fc_bit(c->zmap, 0))
        fc_fault(c, FSCK_F_RESERVED);

    fc_walk(c, 1, 0);

    for (ino = 1; ino <= c->sb.ninodes; ino++) {
        int marked = fc_bit(c->imap, ino);
        int seen = fc_bit(c->seen, ino) != 0;
        if (seen && !marked)
            fc_fault(c, FSCK_F_IMAP);
        if (marked && !seen)
            fc_fault(c, FSCK_F_IMAP);
    }
    for (ino = 1; ino <= c->sb.ninodes; ino++) {
        if (c->refs[ino] > 0) {
            struct fsck_inode in;
            if (fc_read_inode(c, ino, &in) == 0 &&
                (unsigned)c->refs[ino] != in.nlinks)
                fc_fault(c, FSCK_F_NLINKS);
        }
    }
    {
        unsigned long max_bit = c->sb.zones - c->sb.firstdatazone;
        unsigned long bit;
        for (bit = 1; bit <= max_bit; bit++) {
            unsigned long abs_zone = c->sb.firstdatazone + bit - 1;
            int marked = fc_bit(c->zmap, bit);
            unsigned n = c->zone_refs[abs_zone];
            if (n > 1)
                fc_fault(c, FSCK_F_ZONEDUP);
            if (n == 1 && !marked)
                fc_fault(c, FSCK_F_ZMAP);
            if (marked && n == 0)
                fc_fault(c, FSCK_F_ZMAP);
            if (n == 1)
                c->res.zones_used++;
        }
    }

    *out = c->res;
    return 0;
}

#endif /* FSCK_CORE_H */
