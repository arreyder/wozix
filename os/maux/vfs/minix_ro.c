/* minix_ro.c -- see minix_ro.h. Zero-malloc, freestanding, 16-bit-safe. */
#include "minix_ro.h"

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

static int mx_pick_victim(mx_fs_t *fs)
{
    int i, victim = -1;
    uint8_t lo = 0xFF;
    mx_cache_slot_t *s = fs->cache;
    for (i = 0; i < (int)MX_CACHE_SLOTS; ++i, ++s)
        if (!s->valid)
            return i;
    s = fs->cache;
    for (i = 0; i < (int)MX_CACHE_SLOTS; ++i, ++s)
        if (s->age <= lo) { /* <= guarantees a victim even at all-0xFF */
            lo = s->age;
            victim = i;
        }
    return victim;
}

static int mx_evict(mx_fs_t *fs, int victim, uint32_t zone)
{
    mx_cache_slot_t *s = &fs->cache[victim];
    int e = mx_flush_slot(fs, s);
    if (e != MX_OK)
        return e;
    if (fs->read_blk512(fs->ctx, zone * (uint32_t)2, s->data) != 0)
        return MX_EIO;
    if (fs->read_blk512(fs->ctx, zone * (uint32_t)2 + (uint32_t)1,
                        s->data + MX_BLOCK512) != 0)
        return MX_EIO;
    s->zone = zone;
    s->valid = 1;
    s->dirty = 0;
    s->age = ++fs->lru_tick;
    fs->cache_misses++;
    return MX_OK;
}

/* Load zone into the cache (or hit); returns the 1 KiB slot data or NULL. */
const uint8_t *mx_cache_get(mx_fs_t *fs, uint32_t zone)
{
    int i;
    mx_cache_slot_t *s = fs->cache; /* pointer walk: no i*sizeof indexing */
    for (i = 0; i < (int)MX_CACHE_SLOTS; ++i, ++s) {
        if (s->valid && s->zone == zone) {
            s->age = ++fs->lru_tick;
            fs->cache_hits++;
            return s->data;
        }
    }
    {
        int v = mx_pick_victim(fs);
        if (v < 0 || mx_evict(fs, v, zone) != MX_OK)
            return (const uint8_t *)0;
        return fs->cache[v].data;
    }
}

/* Writable variant: marks the slot dirty so mx_flush writes it back. */
uint8_t *mx_cache_get_mut(mx_fs_t *fs, uint32_t zone)
{
    int i;
    mx_cache_slot_t *s = fs->cache;
    for (i = 0; i < (int)MX_CACHE_SLOTS; ++i, ++s) {
        if (s->valid && s->zone == zone) {
            s->age = ++fs->lru_tick;
            s->dirty = 1;
            fs->cache_hits++;
            return s->data;
        }
    }
    {
        int v = mx_pick_victim(fs);
        if (v < 0 || mx_evict(fs, v, zone) != MX_OK)
            return (uint8_t *)0;
        fs->cache[v].dirty = 1;
        return fs->cache[v].data;
    }
}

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
    fs->lru_tick = 0;
    fs->cache_hits = 0;
    fs->cache_misses = 0;

    sb = mx_cache_get(fs, (uint32_t)1); /* zone 1 holds the superblock */
    if (!sb)
        return MX_EIO;
    fs->s_ninodes       = rd16(sb + 0);
    fs->s_imap_blocks   = rd16(sb + 4);
    fs->s_zmap_blocks   = rd16(sb + 6);
    fs->s_firstdatazone = rd16(sb + 8);
    fs->s_log_zone_size = rd16(sb + 10);
    fs->s_magic         = rd16(sb + 16);
    fs->s_state         = rd16(sb + 18);
    fs->s_zones         = rd32(sb + 20);

    if (fs->s_magic != MX_MAGIC)
        return MX_EINVAL;
    if (fs->s_log_zone_size != 0)
        return MX_EINVAL;
    if (fs->s_ninodes < 2)
        return MX_EINVAL;
    if ((uint32_t)fs->s_firstdatazone >= fs->s_zones)
        return MX_EINVAL;
    if (fs->s_imap_blocks == 0 || fs->s_zmap_blocks == 0)
        return MX_EINVAL;
    /* A superblock must not claim more 1 KiB zones (2 x 512 B blocks each) than
     * the device has; reject before any further I/O. */
    if (fs->dev_blocks != 0 && fs->s_zones > fs->dev_blocks / 2u)
        return MX_EINVAL;
    /* Bitmap capacities: a hostile superblock must not index past them. */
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
    int k;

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
    out->mode   = rd16(p + 0);
    out->nlinks = rd16(p + 2);
    out->uid    = rd16(p + 4);
    out->gid    = rd16(p + 6);
    out->size   = rd32(p + 8);
    out->atime  = rd32(p + 12);
    out->mtime  = rd32(p + 16);
    out->ctime  = rd32(p + 20);
    for (k = 0; k < 10; ++k)
        out->zone[k] = rd32(p + 24 + k * 4);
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
    block -= MX_INDIRECT_PER;
    if (block < (uint32_t)MX_INDIRECT_PER * (uint32_t)MX_INDIRECT_PER) {
        uint32_t dbl = ino->zone[8];
        uint32_t sub, idx;
        const uint8_t *p;
        if (dbl == 0) {
            *z_out = 0;
            return MX_OK;
        }
        if (!mx_zone_valid(fs, dbl))
            return MX_EIO;
        p = mx_cache_get(fs, dbl);
        if (!p)
            return MX_EIO;
        idx = block / MX_INDIRECT_PER;
        sub = rd32(p + idx * 4u);
        if (sub == 0) {
            *z_out = 0;
            return MX_OK;
        }
        if (!mx_zone_valid(fs, sub))
            return MX_EIO;
        p = mx_cache_get(fs, sub);
        if (!p)
            return MX_EIO;
        z = rd32(p + (block % MX_INDIRECT_PER) * 4u);
        if (!mx_zone_valid(fs, z))
            return MX_EIO;
        *z_out = z;
        return MX_OK;
    }
    *z_out = 0; /* triple-indirect: never allocated by our mkfs */
    return MX_OK;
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
            unsigned k8 = k >> 3, kr = k & 7u;
            if (z == 0) {
                while (k--)
                    *o++ = 0;        /* sparse hole */
            } else {
                const uint8_t *p = mx_cache_get(fs, z);
                const uint8_t *q;
                if (!p)
                    return MX_EIO;
                q = p + inblk;
                while (k8--) { /* 8x unroll: ~2x faster than a per-byte loop */
                    *o++ = *q++; *o++ = *q++; *o++ = *q++; *o++ = *q++;
                    *o++ = *q++; *o++ = *q++; *o++ = *q++; *o++ = *q++;
                }
                while (kr--)
                    *o++ = *q++;
            }
        }
        done += n;
    }
    return (int32_t)done;
}

int mx_readdir(mx_fs_t *fs, const mx_inode_t *dir, uint32_t *pos, mx_dirent_t *out)
{
    if (!fs || !dir || !pos || !out)
        return MX_EINVAL;
    while (*pos <= dir->size && dir->size - *pos >= MX_DIRENT_SIZE) {
        uint8_t raw[MX_DIRENT_SIZE];
        uint16_t ino;
        uint8_t i, n;
        int32_t r = mx_read(fs, dir, *pos, raw, MX_DIRENT_SIZE);
        if (r < 0)
            return (int)r;
        if (r != (int32_t)MX_DIRENT_SIZE)
            return MX_EIO;
        *pos += MX_DIRENT_SIZE;
        ino = rd16(raw);
        if (ino == 0)
            continue;
        n = 0;
        for (i = 0; i < MX_NAME_MAX; ++i) {
            if (raw[2 + i] == 0)
                break;
            out->name[n++] = (char)raw[2 + i];
        }
        out->name[n] = '\0';
        out->name_len = n;
        out->ino = ino;
        return 1;
    }
    return 0;
}

int mx_readdir_names(mx_fs_t *fs, const mx_inode_t *dir, mx_dirent_fn cb, void *ctx)
{
    uint32_t nblocks, b;
    int delivered = 0;

    if (!fs || !dir || !cb)
        return MX_EINVAL;
    if (!mx_is_dir(dir))
        return MX_ENOTDIR;
    nblocks = (dir->size + MX_ZONE_SIZE - 1u) / MX_ZONE_SIZE;
    for (b = 0; b < nblocks; ++b) {
        uint32_t z, inzone, base = b * MX_ZONE_SIZE;
        const uint8_t *p;
        if (mx_zone_at(fs, dir, b, &z) != MX_OK)
            return MX_EIO;
        if (z == 0)
            continue; /* sparse hole: no entries */
        p = mx_cache_get(fs, z);
        if (!p)
            return MX_EIO;
        inzone = dir->size - base;
        if (inzone > MX_ZONE_SIZE)
            inzone = MX_ZONE_SIZE;
        {
            uint32_t off;
            for (off = 0; off + MX_DIRENT_SIZE <= inzone; off += MX_DIRENT_SIZE) {
                const uint8_t *raw = p + off;
                mx_dirent_t ent;
                uint16_t ino = rd16(raw);
                uint8_t i, n = 0;
                if (ino == 0)
                    continue;
                for (i = 0; i < MX_NAME_MAX; ++i) {
                    if (raw[2 + i] == 0)
                        break;
                    ent.name[n++] = (char)raw[2 + i];
                }
                ent.name[n] = '\0';
                ent.name_len = n;
                ent.ino = ino;
                ++delivered;
                if (cb(ctx, &ent) != 0)
                    return delivered; /* early stop: caller saw enough */
            }
        }
    }
    return delivered;
}

/* Shared dirent scan: raw 32-byte reads, one body for the RO lookup and the
 * RW insert/remove/rename paths (A2-572 size reduction). */
int mx_dir_step(mx_fs_t *fs, const mx_inode_t *dir, uint32_t *pos, uint8_t *raw)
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

static int mx_dir_lookup(mx_fs_t *fs, const mx_inode_t *dir, const char *name,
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
        char name[MX_NAME_MAX + 1];
        unsigned nlen = 0; /* unsigned: a 256-byte component must not wrap */

        while (*p && *p != '/') {
            if (nlen < MX_NAME_MAX)
                name[nlen] = *p;
            ++nlen;
            ++p;
        }
        if (nlen > MX_NAME_MAX)
            return MX_ENOENT;
        name[nlen] = '\0';
        while (*p == '/')
            ++p;
        if (nlen == 0)
            continue;
        /* Any directory component (including "." and "..") must traverse a
         * directory -- reject a regular file before its data can be scanned. */
        if (!mx_is_dir(&curin))
            return MX_ENOTDIR;
        if (nlen == 1 && name[0] == '.')
            continue;
        if (nlen == 2 && name[0] == '.' && name[1] == '.') {
            if (cur != 1) {
                uint16_t pino;
                e = mx_dir_lookup(fs, &curin, "..", 2, &pino, &curin);
                if (e)
                    return e;
                cur = pino;
            }
            continue;
        }
        e = mx_dir_lookup(fs, &curin, name, nlen, &cur, &curin);
        if (e)
            return e;
    }
    if (ino_out)
        *ino_out = cur;
    if (inode_out)
        *inode_out = curin;
    return MX_OK;
}
