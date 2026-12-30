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

#include <string.h>

#include "df_core.h"

#define FSCK_MAX_INODES 8192u
#define FSCK_MAX_ZONES  8192u
/* How deep a directory chain fc_walk() follows. fc_walk recurses with a
 * 244-byte soft-stack frame per level, so the depth is a stack budget, not a
 * format limit: the host build keeps 32, the 65C02 build sets its own in fsck.c
 * (A2-924) and scripts/check-tool-stack.py proves it fits the room. */
#ifndef FSCK_MAX_DEPTH
#define FSCK_MAX_DEPTH  32
#endif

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
#define FSCK_F_DEPTH     0x40000u /* directory chain deeper than FSCK_MAX_DEPTH */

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

/* Write one 1 KiB zone (repair mode). 0 ok, -1 error. */
typedef int (*fsck_write_zone_fn)(void *ctx, unsigned long zone,
                                  const unsigned char *buf);

struct fsck_ctx {
    fsck_read_zone_fn read_zone;
    void *io_ctx;
    struct df_sb sb;
    unsigned char imap[FSCK_MAX_INODES / 8];
    unsigned char zmap[FSCK_MAX_ZONES / 8];
    unsigned char refs[FSCK_MAX_INODES];       /* saturating, 255 max */
    /* How many inodes reference each zone, in two bitsets: zone_ref1 = at
     * least once, zone_ref2 = more than once. The checks only ever ask for 0,
     * exactly 1, or more (dup), so this is the old saturating byte per zone
     * (8,192 B) in 2,048 B: A2-924 took the 6,144 B back for the soft stack. */
    unsigned char zone_ref1[FSCK_MAX_ZONES / 8];
    unsigned char zone_ref2[FSCK_MAX_ZONES / 8];
    unsigned char seen[FSCK_MAX_INODES / 8];   /* bitset */
    unsigned char zone_buf[1024];
    unsigned char dir_buf[1024];
    /* A2-1809: indirect-block caches so repeated reads of the same
     * zone hit memory instead of the callback. fc_zone_at's
     * single-indirect block lives in zone_buf under ind_key and its
     * double-indirect master under ind_key2 (both zone_buf: writing
     * one invalidates the other), and the current double-indirect
     * sub-block lives in dir_buf under ind_key3 (0 = invalid; cached
     * zones are never 0). Every other writer of zone_buf/dir_buf
     * clears the affected keys first. Key fields only -- no new
     * buffers -- because the stack gate counts every ctx byte against
     * fc_walk's recursion room. All reset at the top of every
     * fsck_run. (An inode-table zone cache was tried first and
     * dropped: it cost more text than the gate's spare room.) */
    unsigned long ind_key, ind_key2, ind_key3;
    /* repair mode only (A2-710): set by fsck_repair, NULL in read-only runs */
    fsck_write_zone_fn repair_write;
    void *repair_io_ctx;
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
    c->ind_key = 0;    /* zone_buf overwritten (A2-1809 cache keys) */
    c->ind_key2 = 0;
    fsck_parse_inode(c->zone_buf + off, out);
    return 0;
}

static unsigned long fc_rd32(const unsigned char *b, int off)
{
    return df_rd32(b, off);
}

/* Logical block -> absolute zone (0 = hole). Mirrors Go zoneAt (direct,
 * single-, double-indirect; triple-indirect reads as a hole here too).
 * noinline: inlining it into fc_walk grew that frame past the stack
 * gate (A2-1809). */
__attribute__((noinline))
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
        /* A2-1809 cache: consecutive blocks of one inode usually hit
         * the same single-indirect block; zone_buf still holds it. */
        if (c->ind_key != in->zone[7]) {
            if (c->read_zone(c->io_ctx, in->zone[7], b) != 0)
                return 0;
            c->ind_key = in->zone[7];
            c->ind_key2 = 0;
        }
        return fc_rd32(b, (int)(idx - 7) * 4);
    }
    if (idx < 7 + 256 + 256UL * 256UL) {
        unsigned long d = (idx - 7 - 256) / 256UL;
        if (in->zone[8] == 0)
            return 0;
        if (c->ind_key2 != in->zone[8]) {
            if (c->read_zone(c->io_ctx, in->zone[8], b) != 0)
                return 0;
            c->ind_key2 = in->zone[8];
            c->ind_key = 0;
        }
        sub = fc_rd32(b, (int)d * 4);
        if (sub == 0)
            return 0;
        if (c->ind_key3 != sub) {
            if (c->read_zone(c->io_ctx, sub, c->dir_buf) != 0)
                return 0;
            c->ind_key3 = sub;
        }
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
    if (fc_bit(c->zone_ref1, z))
        fc_set_bit(c->zone_ref2, z);
    else
        fc_set_bit(c->zone_ref1, z);
}

/* Tally every zone an inode references (Go countInodeZones, plus the
 * range check on indirect blocks the brief asks for). The tally itself
 * is unchanged from the original; the A2-1809 indirect-block caches in
 * fc_zone_at are what cut the repeated zone reads. */
/* noinline: two call sites in fc_walk; inlining duplicated this body
 * per site and grew fc_walk's frame past the stack gate (A2-1809). */
__attribute__((noinline))
static void fc_count_inode_zones(struct fsck_ctx *c, const struct fsck_inode *in)
{
    unsigned long nblocks = (in->size + 1023UL) / 1024UL;
    unsigned long i;
    for (i = 0; i < nblocks; i++)
        fc_count_zone(c, fc_zone_at(c, in, i));
    fc_count_zone(c, in->zone[7]);
    if (in->zone[8] != 0) {
        fc_count_zone(c, in->zone[8]);
        if (fc_zone_in_range(c, in->zone[8])) {
            int rd = c->read_zone(c->io_ctx, in->zone[8], c->zone_buf);
            /* zone_buf now holds the master (or is unreliable): the
             * cached indirect blocks are gone either way. */
            c->ind_key = 0;
            c->ind_key2 = 0;
            if (rd == 0) {
                int k;
                for (k = 0; k < 256; k++)
                    fc_count_zone(c, fc_rd32(c->zone_buf, k * 4));
            }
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
    if (z == 0) {
        memset(c->dir_buf, 0, 1024);
        c->ind_key3 = 0;
        return 0;
    }
    if (!fc_zone_in_range(c, z))
        return -1;                        /* already faulted by the counter */
    {
        int rc = c->read_zone(c->io_ctx, z, c->dir_buf) == 0 ? 0 : -1;
        c->ind_key3 = 0;
        return rc;
    }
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
                        fc_fault(c, FSCK_F_DEPTH);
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
    memset(c->imap, 0, sizeof c->imap);
    memset(c->zmap, 0, sizeof c->zmap);
    memset(c->refs, 0, sizeof c->refs);
    memset(c->zone_ref1, 0, sizeof c->zone_ref1);
    memset(c->zone_ref2, 0, sizeof c->zone_ref2);
    memset(c->seen, 0, sizeof c->seen);
    c->ind_key = 0;
    c->ind_key2 = 0;
    c->ind_key3 = 0;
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
                unsigned n = room < 1024u ? room : 1024u;
                memcpy(dst, c->zone_buf, n);
            }
        }
        for (b = 0; b < c->sb.zmap_blocks; b++) {
            unsigned char *dst = c->zmap + (b * 1024u);
            unsigned room = (unsigned)sizeof c->zmap - b * 1024u;
            unsigned n;
            if (room == 0)
                break;
            if (c->read_zone(c->io_ctx, 2UL + c->sb.imap_blocks + b,
                             c->zone_buf) != 0) {
                fc_fault(c, FSCK_F_IO);
                break;
            }
            n = room < 1024u ? room : 1024u;
            memcpy(dst, c->zone_buf, n);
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
            unsigned n = fc_bit(c->zone_ref2, abs_zone) ? 2u
                       : (unsigned)fc_bit(c->zone_ref1, abs_zone);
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


/* ---- Safe auto-repair (A2-710): -p/-y fail-closed preen ---- */


/* Repair classes actually applied (result bitmask, separate namespace). */
#define FSCK_R_STATE  0x01u   /* s_state written clean at the end */
#define FSCK_R_IMAP   0x02u   /* imap bits reconciled (incl. orphans) */
#define FSCK_R_ZMAP   0x04u   /* zmap bits reconciled */
#define FSCK_R_NLINKS 0x08u   /* an inode nlinks field rewritten */
#define FSCK_R_ORPHAN 0x10u   /* an orphan inode zeroed + released */

/* fsck_run() exit-code equivalents for repair outcomes. */
#define FSCK_RC_CLEAN  0      /* already clean (no writes) */
#define FSCK_RC_FIXED  1      /* faults found and repaired */
#define FSCK_RC_UNFIX  4      /* unfixed / fail-closed (no writes if precheck tripped) */
#define FSCK_RC_OPER   8      /* operational error (I/O, bad args) */

/* Fault bits that safe repair may fix. Anything else outside this set
 * (bad magic/geometry, duplicate zones, corrupt directories, bad zone
 * pointers, unknown modes, I/O) fails closed BEFORE any write. */
#define FSCK_REPAIRABLE_MASK \
    (FSCK_F_STATE | FSCK_F_IMAP | FSCK_F_ZMAP | FSCK_F_NLINKS | FSCK_F_RESERVED)

/* Patch inode-tab zones in place: nlinks rewrite for seen inodes whose
 * counted refs differ, zeroing for allocated-but-unreachable orphans.
 * Returns 0 ok (sets *repaired bits), -1 on I/O error. */
static int fc_repair_inodes(struct fsck_ctx *c, unsigned *repaired)
{
    unsigned long tab = fc_inode_tab_zone(c);
    unsigned long zslot, nzones = df_inode_tab_zones(c->sb.ninodes);
    for (zslot = 0; zslot < nzones; zslot++) {
        unsigned char *z = c->zone_buf;
        int changed = 0;
        unsigned slot;
        if (c->read_zone(c->io_ctx, tab + zslot, z) != 0)
            return -1;
        for (slot = 0; slot < 16; slot++) {
            unsigned long ino = zslot * 16UL + slot + 1UL;
            unsigned char *ip;
            if (ino > c->sb.ninodes)
                break;
            ip = z + slot * 64U;
            if (fc_bit(c->seen, ino)) {
                unsigned want = c->refs[ino];
                unsigned have = df_rd16(ip, 2);
                if (want != have) {
                    ip[2] = (unsigned char)want;
                    ip[3] = (unsigned char)(want >> 8);
                    changed = 1;
                    *repaired |= FSCK_R_NLINKS;
                }
            } else if (fc_bit(c->imap, ino)) {
                /* Orphan: allocated, unreachable. Zero it; its zones are
                 * released by the zmap reconciliation (refs stay 0 here,
                 * and a live inode sharing a zone keeps refs==1). */
                int i, nonzero = 0;
                for (i = 0; i < 64; i++)
                    if (ip[i] != 0)
                        nonzero = 1;
                if (nonzero) {
                    for (i = 0; i < 64; i++)
                        ip[i] = 0;
                    changed = 1;
                }
                *repaired |= FSCK_R_ORPHAN;
            }
        }
        if (changed && c->repair_write(c->repair_io_ctx, tab + zslot, z) != 0)
            return -1;
    }
    return 0;
}

/* Reconcile one bitmap family (imap: bit=seen, bit0=1; zmap: bit=refs==1,
 * bit0=1; inode bits are 1..ninodes + reserved 0; zone bits are
 * 1..zones-firstdatazone + reserved 0). Writes only changed zones. */
static int fc_repair_bitmap(struct fsck_ctx *c, int is_zmap, unsigned *repaired)
{
    unsigned long first_zone = is_zmap ? 2UL + c->sb.imap_blocks : 2UL;
    unsigned long nblocks = is_zmap ? c->sb.zmap_blocks : c->sb.imap_blocks;
    unsigned long valid_bits = is_zmap
        ? (c->sb.zones - c->sb.firstdatazone)
        : (unsigned long)c->sb.ninodes;
    unsigned long zb;
    for (zb = 0; zb < nblocks; zb++) {
        unsigned char *z = c->zone_buf;
        int changed = 0;
        unsigned b;
        if (c->read_zone(c->io_ctx, first_zone + zb, z) != 0)
            return -1;
        for (b = 0; b < 1024u; b++) {
            unsigned long bit_index = zb * 1024UL + b * 8UL;
            unsigned k;
            for (k = 0; k < 8; k++) {
                unsigned long bit = bit_index + k;
                int want;
                if (bit == 0) {
                    want = 1;
                } else if (bit > valid_bits) {
                    continue;             /* padding bits: leave as-is */
                } else if (is_zmap) {
                    unsigned long abs_zone = c->sb.firstdatazone + bit - 1;
                    want = fc_bit(c->zone_ref1, abs_zone) &&
                           !fc_bit(c->zone_ref2, abs_zone);
                } else {
                    want = fc_bit(c->seen, bit) != 0;
                }
                if (want) {
                    if ((z[b] & (unsigned char)(1u << k)) == 0) {
                        z[b] |= (unsigned char)(1u << k);
                        changed = 1;
                    }
                } else {
                    if ((z[b] & (unsigned char)(1u << k)) != 0) {
                        z[b] &= (unsigned char)~(1u << k);
                        changed = 1;
                    }
                }
            }
        }
        if (changed) {
            if (c->repair_write(c->repair_io_ctx, first_zone + zb, z) != 0)
                return -1;
            *repaired |= is_zmap ? FSCK_R_ZMAP : FSCK_R_IMAP;
        }
    }
    return 0;
}

/* Safe repair run. *out receives the first-pass result; *repaired_out
 * the classes actually applied (0 when fail-closed or already clean).
 * Returns FSCK_RC_*. No write happens unless every fault found is in
 * FSCK_REPAIRABLE_MASK; MINIX VALID is written only after a full
 * re-check of the repaired image comes back clean (modulo s_state). */
int fsck_repair(struct fsck_ctx *c, fsck_read_zone_fn read_zone, void *io_ctx,
                fsck_write_zone_fn write_zone, void *write_io_ctx,
                const unsigned char *sb_bytes, struct fsck_result *out,
                unsigned *repaired_out)
{
    struct fsck_result first, again;
    unsigned repaired = 0;
    /* The rewritten superblock is built in c->zone_buf (A2-924: it was a
     * 1,024-byte array on the soft stack, inlined into fsck's main()). Both
     * passes are over by the time it is filled, so nothing else holds the
     * buffer; sb_bytes is the caller's own copy and must not alias it, as
     * fsck_run() already requires while it reads zones through zone_buf. */
    unsigned char *sb2 = c->zone_buf;

    if (!c || !read_zone || !write_zone || !sb_bytes || !out || !repaired_out)
        return FSCK_RC_OPER;
    *repaired_out = 0;
    c->repair_write = write_zone;
    c->repair_io_ctx = write_io_ctx;
    if (fsck_run(c, read_zone, io_ctx, sb_bytes, &first) != 0)
        return FSCK_RC_OPER;
    *out = first;
    if (first.mask == 0)
        return FSCK_RC_CLEAN;
    if (first.mask & ~(unsigned long)FSCK_REPAIRABLE_MASK)
        return FSCK_RC_UNFIX;             /* fail closed: zero writes */

    if (fc_repair_inodes(c, &repaired) != 0)
        return FSCK_RC_OPER;
    if (fc_repair_bitmap(c, 0, &repaired) != 0)
        return FSCK_RC_OPER;
    if (fc_repair_bitmap(c, 1, &repaired) != 0)
        return FSCK_RC_OPER;
    if (repaired & FSCK_R_ORPHAN)
        repaired |= FSCK_R_IMAP;          /* orphan release clears its imap bit via the map */

    /* Re-check the repaired image through the same callbacks (a file
     * writer has already persisted the zones). Only s_state may remain. */
    if (fsck_run(c, read_zone, io_ctx, sb_bytes, &again) != 0)
        return FSCK_RC_OPER;
    if (again.mask & ~(unsigned long)FSCK_F_STATE) {
        *out = again;
        return FSCK_RC_UNFIX;             /* repairs applied but not clean; never mark VALID */
    }
    memcpy(sb2, sb_bytes, 1024);
    sb2[18] = 1;
    sb2[19] = 0;
    if (write_zone(write_io_ctx, 1UL, sb2) != 0)
        return FSCK_RC_OPER;
    if (first.mask & FSCK_F_STATE)
        repaired |= FSCK_R_STATE;
    *repaired_out = repaired;
    return FSCK_RC_FIXED;
}

#endif /* FSCK_CORE_H */
