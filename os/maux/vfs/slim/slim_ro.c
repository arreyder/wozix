/* slim_ro.c -- trimmed RO Minix v2 core for Wozix-128 (A2-1118).
 * Copy of ../minix_ro.c (production file unchanged) with: single-slot
 * direct cache (no LRU victim search; MX_CACHE_SLOTS must be 1),
 * direct+single-indirect zone mapping only (blocks >= 263 zones read
 * as MX_EFBIG, surfacing as MX_EIO from mx_read), and a plain copy
 * loop. Same mx_* symbols/signatures as minix_ro.h. */
#if MX_CACHE_SLOTS != 1
#error slim_ro.c requires MX_CACHE_SLOTS=1
#endif
#define MX_EFBIG (-27)
#include "minix_ro.h"
#include <string.h>
#if defined(__CC65__)
#define MX_NOINLINE
#else
#define MX_NOINLINE __attribute__((noinline))
#endif

static uint16_t rd16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | (uint16_t)((uint16_t)p[1] << 8));
}

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0]
         | ((uint32_t)p[1] << 8)
         | ((uint32_t)p[2] << 16)
         | ((uint32_t)p[3] << 24);
}

/* Flush one dirty slot via the pair-write ordering rule (2z, then 2z+1). */
static int mx_flush_slot(mx_fs_t *fs, mx_cache_slot_t *s)
{
    if (!s->valid || !s->dirty)
        return MX_OK;
    if (!fs->write_blk512)
        return MX_EROFS;
    if (fs->write_blk512(fs->ctx, s->zone * (uint32_t)2, s->data) != 0)
        return MX_EIO;
    if (fs->write_blk512(fs->ctx, s->zone * (uint32_t)2 + (uint32_t)1,
                         s->data + MX_BLOCK512) != 0)
        return MX_EIO;
    s->dirty = 0;
    return MX_OK;
}

int mx_flush(mx_fs_t *fs)
{
    int i, rc = MX_OK;
    if (!fs)
        return MX_EINVAL;
    for (i = 0; i < (int)MX_CACHE_SLOTS; ++i) {
        int e = mx_flush_slot(fs, &fs->cache[i]);
        if (e != MX_OK)
            rc = e;
    }
    return rc;
}

/* Load `zone` into the single cache slot, flushing it first if dirty. */
static MX_NOINLINE int mx_load_slot(mx_fs_t *fs, uint32_t zone)
{
    mx_cache_slot_t *s = &fs->cache[0];
#ifndef SLIM_RO_ONLY
    {
        int e = mx_flush_slot(fs, s);
        if (e != MX_OK)
            return e;
    }
#endif
    if (fs->read_blk512(fs->ctx, zone * (uint32_t)2, s->data) != 0)
        return MX_EIO;
    if (fs->read_blk512(fs->ctx, zone * (uint32_t)2 + (uint32_t)1,
                        s->data + MX_BLOCK512) != 0)
        return MX_EIO;
    s->zone = zone;
    s->valid = 1;
    s->dirty = 0;
    return MX_OK;
}

MX_NOINLINE const uint8_t *mx_cache_get(mx_fs_t *fs, uint32_t zone)
{
    mx_cache_slot_t *s = &fs->cache[0];
    if (s->valid && s->zone == zone) {
        return s->data;
    }
    if (mx_load_slot(fs, zone) != MX_OK)
        return (const uint8_t *)0;
    return s->data;
}

#ifndef SLIM_RO_ONLY
uint8_t *mx_cache_get_mut(mx_fs_t *fs, uint32_t zone)
{
    mx_cache_slot_t *s = &fs->cache[0];
    if (s->valid && s->zone == zone) {
        s->dirty = 1;
        return s->data;
    }
    if (mx_load_slot(fs, zone) != MX_OK)
        return (uint8_t *)0;
    s->dirty = 1;
    return s->data;
}
#endif /* !SLIM_RO_ONLY */

int mx_mount(mx_fs_t *fs, mx_read_blk512_fn read_fn, void *ctx, uint32_t dev_blocks)
{
    const uint8_t *sb;
    int i;

    if (!fs || !read_fn)
        return MX_EINVAL;
    fs->read_blk512 = read_fn;
    fs->write_blk512 = (mx_write_blk512_fn)0;
    fs->ctx = ctx;
    fs->dev_blocks = dev_blocks;
    for (i = 0; i < (int)MX_CACHE_SLOTS; ++i) {
        fs->cache[i].valid = 0;
        fs->cache[i].dirty = 0;
    }
    /* slim: cache_hits/misses/lru_tick counters dropped (fields stay zero). */

    sb = mx_cache_get(fs, (uint32_t)1); /* zone 1 holds the superblock */
    if (!sb)
        return MX_EIO;
    fs->s_ninodes       = rd16(sb + 0);
    fs->s_imap_blocks   = rd16(sb + 4);
    fs->s_zmap_blocks   = rd16(sb + 6);
    fs->s_firstdatazone = rd16(sb + 8);
    fs->s_log_zone_size = rd16(sb + 10);
    fs->s_magic         = rd16(sb + 16);
    /* slim: s_state not copied (unused by slim cores). */
    fs->s_zones         = rd32(sb + 20);

    /* Validation gate (same reject set as the production core). Zones
     * claims above 65535 are rejected outright (16-bit volumes), which
     * keeps the remaining compares 16-bit. */
    if (rd16(sb + 16) != MX_MAGIC || fs->s_log_zone_size != 0 ||
        fs->s_ninodes < 2 ||
        fs->s_imap_blocks == 0 || fs->s_zmap_blocks == 0 ||
        (fs->s_zones >> 16) != 0)
        return MX_EINVAL;
    if (fs->s_firstdatazone >= (uint16_t)fs->s_zones)
        return MX_EINVAL;
    if (fs->dev_blocks != 0 && fs->dev_blocks < 131072u &&
        (uint16_t)fs->s_zones > (uint16_t)(fs->dev_blocks / 2u))
        return MX_EINVAL;
    fs->imap_bits = (uint32_t)fs->s_imap_blocks * (uint32_t)MX_ZONE_SIZE * 8u;
    fs->zmap_bits = (uint32_t)fs->s_zmap_blocks * (uint32_t)MX_ZONE_SIZE * 8u;
    fs->inode_tab_zone = (uint32_t)2 + (uint32_t)fs->s_imap_blocks + (uint32_t)fs->s_zmap_blocks;
    return MX_OK;
}

int mx_read_inode(mx_fs_t *fs, uint16_t ino, mx_inode_t *out)
{
    uint32_t zoff, off;
    const uint8_t *z;
    const uint8_t *p;

    if (!fs || !out)
        return MX_EINVAL;
    if (ino < 1 || ino > fs->s_ninodes)
        return MX_EINVAL;
    zoff = (uint32_t)(ino - 1) / MX_INODES_PER_ZONE;
    off = ((uint32_t)(ino - 1) % MX_INODES_PER_ZONE) * MX_INODE_SIZE;
    z = mx_cache_get(fs, fs->inode_tab_zone + zoff);
    if (!z)
        return MX_EIO;
    p = z + off;
    /* mx_inode_t layout matches the on-disk 64-byte inode exactly, so one
     * memcpy restores every field (RW writeback depends on nlinks etc.
     * surviving a read-modify-write round trip). */
    memcpy(out, p, sizeof(mx_inode_t));
    return MX_OK;
}

/* 0 = hole (allowed); everything else must lie in [firstdatazone, s_zones). */
int mx_zone_valid(const mx_fs_t *fs, uint32_t z)
{
    return z == 0 || (z >= (uint32_t)fs->s_firstdatazone && z < fs->s_zones);
}

int mx_zone_at(mx_fs_t *fs, const mx_inode_t *ino, uint32_t block, uint32_t *z_out)
{
    uint32_t z;
    if (!fs || !ino || !z_out)
        return MX_EINVAL;
    if (block < MX_DIRECT_ZONES) {
        z = ino->zone[block];
        if (!mx_zone_valid(fs, z))
            return MX_EIO;
        *z_out = z;
        return MX_OK;
    }
    block -= MX_DIRECT_ZONES;
    if (block < MX_INDIRECT_PER) {
        uint32_t ind = ino->zone[7];
        const uint8_t *p;
        if (ind == 0) {
            *z_out = 0;
            return MX_OK;
        }
        if (!mx_zone_valid(fs, ind))
            return MX_EIO;
        p = mx_cache_get(fs, ind);
        if (!p)
            return MX_EIO;
        z = rd32(p + block * 4u);
        if (!mx_zone_valid(fs, z))
            return MX_EIO;
        *z_out = z;
        return MX_OK;
    }
    return MX_EFBIG; /* slim ceiling: block beyond single-indirect */
}

int32_t mx_read(mx_fs_t *fs, const mx_inode_t *ino, uint32_t offset, void *buf, uint32_t len)
{
    uint8_t *out = (uint8_t *)buf;
    uint32_t done = 0;

    if (!fs || !ino || (!buf && len != 0))
        return MX_EINVAL;
    if (offset >= ino->size)
        return 0;
    if (len > ino->size - offset)
        len = ino->size - offset;

    while (done < len) {
        uint32_t pos = offset + done;
        uint32_t block = pos / MX_ZONE_SIZE;
        uint32_t inblk = pos % MX_ZONE_SIZE;
        uint32_t n = MX_ZONE_SIZE - inblk;
        uint32_t z;

        if (n > len - done)
            n = len - done;
        if (mx_zone_at(fs, ino, block, &z) != MX_OK)
            return MX_EIO;
        {
            uint8_t *o = out + done;
            unsigned k = (unsigned)n; /* n <= 1024: 16-bit counter is exact */
            if (z == 0) {
                while (k--)
                    *o++ = 0;        /* sparse hole */
            } else {
                const uint8_t *p = mx_cache_get(fs, z);
                const uint8_t *q;
                if (!p)
                    return MX_EIO;
                q = p + inblk;
                while (k--)
                    *o++ = *q++;
            }
        }
        done += n;
    }
    return (int32_t)done;
}

int mx_dir_step(mx_fs_t *fs, const mx_inode_t *dir, uint32_t *pos, uint8_t *raw);

int mx_readdir(mx_fs_t *fs, const mx_inode_t *dir, uint32_t *pos, mx_dirent_t *out)
{
    uint8_t raw[MX_DIRENT_SIZE];
    int r;
    if (!fs || !dir || !pos || !out)
        return MX_EINVAL;
    while ((r = mx_dir_step(fs, dir, pos, raw)) == 1) {
        uint16_t ino = rd16(raw);
        uint8_t n;
        if (ino == 0)
            continue;
        n = 0;
        while (n < MX_NAME_MAX && raw[2 + n] != 0)
            ++n;
        memcpy(out->name, raw + 2, n);
        out->name[n] = '\0';
        out->name_len = n;
        out->ino = ino;
        return 1;
    }
    return r < 0 ? r : 0;
}

/* Shared dirent scan: raw 32-byte reads, one body for the RO lookup and the
 * RW insert/remove/rename paths (A2-572 size reduction). */
MX_NOINLINE int mx_dir_step(mx_fs_t *fs, const mx_inode_t *dir, uint32_t *pos, uint8_t *raw)
{
    int32_t r;
    if (!(*pos <= dir->size && dir->size - *pos >= MX_DIRENT_SIZE))
        return 0;
    r = mx_read(fs, dir, *pos, raw, MX_DIRENT_SIZE);
    if (r != (int32_t)MX_DIRENT_SIZE)
        return r < 0 ? (int)r : MX_EIO;
    *pos += MX_DIRENT_SIZE;
    return 1;
}

int mx_dir_scan(mx_fs_t *fs, const mx_inode_t *dir, const char *name, unsigned nlen,
                uint32_t *pos_out, uint16_t *ino_out)
{
    uint32_t pos = 0;
    uint8_t raw[MX_DIRENT_SIZE];
    int32_t r;
    while ((r = mx_dir_step(fs, dir, &pos, raw)) == 1) {
        uint16_t ino = rd16(raw);
        if (ino != 0) {
            uint8_t n = 0, i;
            int eq;
            while (n < MX_NAME_MAX && raw[2 + n])
                ++n;
            eq = (n == nlen);
            if (eq)
                for (i = 0; i < nlen; ++i)
                    if (raw[2 + i] != (uint8_t)name[i]) { eq = 0; break; }
            if (eq) {
                if (pos_out)
                    *pos_out = pos - MX_DIRENT_SIZE;
                if (ino_out)
                    *ino_out = ino;
                return MX_OK;
            }
        }
    }
    if (r < 0)
        return (int)r;
    return MX_ENOENT;
}

static int mx_scan_inode(mx_fs_t *fs, const mx_inode_t *dir, const char *name,
                         unsigned nlen, uint16_t *ino_out, mx_inode_t *inode_out)
{
    uint16_t ino = 0;
    int e = mx_dir_scan(fs, dir, name, nlen, (uint32_t *)0, &ino);
    if (e != MX_OK)
        return e;
    if (ino_out)
        *ino_out = ino;
    if (inode_out)
        return mx_read_inode(fs, ino, inode_out);
    return MX_OK;
}

int mx_lookup(mx_fs_t *fs, const char *path, uint16_t *ino_out, mx_inode_t *inode_out)
{
    const char *p;
    uint16_t cur;
    mx_inode_t curin;
    int e;

    if (!fs || !path || path[0] != '/')
        return MX_EINVAL;
    cur = 1;
    e = mx_read_inode(fs, cur, &curin);
    if (e)
        return e;

    p = path;
    while (*p == '/')
        ++p;
    while (*p) {
        const char *comp;
        unsigned nlen = 0; /* unsigned: a 256-byte component must not wrap */

        while (*p == '/')
            ++p;
        if (*p == 0)
            break;
        comp = p;
        while (*p && *p != '/') {
            ++nlen;
            ++p;
        }
        if (nlen > MX_NAME_MAX)
            return MX_ENOENT;
        if (nlen == 0)
            continue;
        /* Any directory component (including "." and "..") must traverse a
         * directory -- reject a regular file before its data can be scanned. */
        if (!mx_is_dir(&curin))
            return MX_ENOTDIR;
        /* "." and ".." ride the generic scan: Minix directories carry
         * real dot entries (".." of the root points at the root). */
        e = mx_scan_inode(fs, &curin, comp, nlen, &cur, &curin);
        if (e)
            return e;
    }
    if (ino_out)
        *ino_out = cur;
    if (inode_out)
        *inode_out = curin;
    return MX_OK;
}
