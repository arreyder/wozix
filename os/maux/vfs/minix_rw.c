/* minix_rw.c -- read-write Minix v2 VFS core (M7+ Phase 3a, A2-547).
 * Freestanding, zero-malloc, 16-bit-safe. See minix_rw.h. */
#include "minix_rw.h"

#define RW_PATH_MAX 256

static uint16_t rd16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | (uint16_t)((uint16_t)p[1] << 8));
}
static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static void wr16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}
static void wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}
static unsigned slen(const char *s)
{
    unsigned n = 0;
    while (s[n])
        ++n;
    return n;
}
static void inode_zero(mx_inode_t *in)
{
    int k;
    in->mode = 0; in->nlinks = 0; in->uid = 0; in->gid = 0; in->size = 0;
    in->atime = 0; in->mtime = 0; in->ctime = 0;
    for (k = 0; k < 10; ++k)
        in->zone[k] = 0;
}

/* --- bitmaps ------------------------------------------------------------- */

static uint16_t rw_alloc_inode(mx_fs_t *fs)
{
    uint8_t *m = mx_cache_get_mut(fs, (uint32_t)2);
    uint32_t n, max;
    if (!m)
        return 0;
    max = fs->s_ninodes;
    if (fs->imap_bits > 0 && max >= fs->imap_bits)
        max = fs->imap_bits - 1; /* never index past the inode bitmap */
    for (n = 1; n <= max; ++n) {
        if (!(m[n >> 3] & (uint8_t)(1u << (n & 7)))) {
            m[n >> 3] |= (uint8_t)(1u << (n & 7));
            return (uint16_t)n;
        }
    }
    return 0;
}

static void rw_free_inode(mx_fs_t *fs, uint16_t ino)
{
    uint8_t *m;
    if (ino < 1 || ino > fs->s_ninodes)
        return;
    if (fs->imap_bits > 0 && ino >= fs->imap_bits)
        return;
    m = mx_cache_get_mut(fs, (uint32_t)2);
    if (m)
        m[ino >> 3] &= (uint8_t)~(1u << (ino & 7));
}

static uint32_t rw_alloc_zone(mx_fs_t *fs)
{
    uint8_t *m = mx_cache_get_mut(fs, (uint32_t)2 + (uint32_t)fs->s_imap_blocks);
    uint32_t bit, maxbit;
    if (!m)
        return 0;
    maxbit = fs->s_zones - (uint32_t)fs->s_firstdatazone;
    if (fs->zmap_bits > 0 && maxbit >= fs->zmap_bits)
        maxbit = fs->zmap_bits - 1; /* never index past the zone bitmap */
    for (bit = 1; bit <= maxbit; ++bit) {
        if (!(m[bit >> 3] & (uint8_t)(1u << (bit & 7)))) {
            m[bit >> 3] |= (uint8_t)(1u << (bit & 7));
            return (uint32_t)fs->s_firstdatazone + bit - 1;
        }
    }
    return 0;
}

static void rw_free_zone(mx_fs_t *fs, uint32_t z)
{
    uint8_t *m;
    uint32_t bit;
    if (z < (uint32_t)fs->s_firstdatazone || z >= fs->s_zones)
        return;
    bit = z - (uint32_t)fs->s_firstdatazone + 1;
    if (fs->zmap_bits > 0 && bit >= fs->zmap_bits)
        return;
    m = mx_cache_get_mut(fs, (uint32_t)2 + (uint32_t)fs->s_imap_blocks);
    if (m)
        m[bit >> 3] &= (uint8_t)~(1u << (bit & 7));
}

/* --- inode / zone mapping ------------------------------------------------ */

static int rw_write_inode(mx_fs_t *fs, uint16_t ino, const mx_inode_t *in)
{
    uint32_t zoff, off;
    uint8_t *z, *p;
    int k;
    if (ino < 1 || ino > fs->s_ninodes)
        return MX_EINVAL;
    zoff = (uint32_t)(ino - 1) / MX_INODES_PER_ZONE;
    off = ((uint32_t)(ino - 1) % MX_INODES_PER_ZONE) * MX_INODE_SIZE;
    z = mx_cache_get_mut(fs, fs->inode_tab_zone + zoff);
    if (!z)
        return MX_EIO;
    p = z + off;
    wr16(p + 0, in->mode);
    wr16(p + 2, in->nlinks);
    wr16(p + 4, in->uid);
    wr16(p + 6, in->gid);
    wr32(p + 8, in->size);
    wr32(p + 12, in->atime);
    wr32(p + 16, in->mtime);
    wr32(p + 20, in->ctime);
    for (k = 0; k < 10; ++k)
        wr32(p + 24 + k * 4, in->zone[k]);
    return MX_OK;
}

/* Set the logical block -> zone mapping (allocating indirect blocks as needed). */
static int rw_set_zone(mx_fs_t *fs, mx_inode_t *in, uint32_t block, uint32_t z)
{
    uint8_t *p;
    uint32_t i;
    if (block < MX_DIRECT_ZONES) {
        in->zone[block] = z;
        return MX_OK;
    }
    block -= MX_DIRECT_ZONES;
    if (block < MX_INDIRECT_PER) {
        if (in->zone[7] == 0) {
            uint32_t ind = rw_alloc_zone(fs);
            if (!ind)
                return MX_ENOSPC;
            in->zone[7] = ind;
            p = mx_cache_get_mut(fs, ind);
            if (!p)
                return MX_EIO;
            for (i = 0; i < MX_ZONE_SIZE; ++i)
                p[i] = 0;
        } else {
            p = mx_cache_get_mut(fs, in->zone[7]);
            if (!p)
                return MX_EIO;
        }
        wr32(p + block * 4u, z);
        return MX_OK;
    }
    block -= MX_INDIRECT_PER;
    if (block < (uint32_t)MX_INDIRECT_PER * (uint32_t)MX_INDIRECT_PER) {
        uint32_t idx = block / MX_INDIRECT_PER;
        uint32_t sub;
        if (in->zone[8] == 0) {
            uint32_t d = rw_alloc_zone(fs);
            if (!d)
                return MX_ENOSPC;
            in->zone[8] = d;
            p = mx_cache_get_mut(fs, d);
            if (!p)
                return MX_EIO;
            for (i = 0; i < MX_ZONE_SIZE; ++i)
                p[i] = 0;
        } else {
            p = mx_cache_get_mut(fs, in->zone[8]);
            if (!p)
                return MX_EIO;
        }
        sub = rd32(p + idx * 4u);
        if (sub == 0) {
            sub = rw_alloc_zone(fs);
            if (!sub)
                return MX_ENOSPC;
            /* rw_alloc_zone dirtied the zmap slot and may have evicted
             * zone[8]'s slot: re-fetch before writing through p. */
            p = mx_cache_get_mut(fs, in->zone[8]);
            if (!p)
                return MX_EIO;
            wr32(p + idx * 4u, sub);
            p = mx_cache_get_mut(fs, sub);
            if (!p)
                return MX_EIO;
            for (i = 0; i < MX_ZONE_SIZE; ++i)
                p[i] = 0;
        } else {
            p = mx_cache_get_mut(fs, sub);
            if (!p)
                return MX_EIO;
        }
        wr32(p + (block % MX_INDIRECT_PER) * 4u, z);
        return MX_OK;
    }
    return MX_ENOSPC; /* triple-indirect unsupported */
}

static int32_t rw_write_data(mx_fs_t *fs, mx_inode_t *in, uint32_t offset,
                             const uint8_t *buf, uint32_t len)
{
    uint32_t done = 0;

    if (offset > in->size) {
        uint8_t zz[32];
        uint32_t base = in->size;
        uint32_t gap = offset - in->size;
        uint32_t i;
        for (i = 0; i < sizeof zz; ++i)
            zz[i] = 0;
        while (gap) {
            uint32_t n = gap > (uint32_t)sizeof zz ? (uint32_t)sizeof zz : gap;
            int32_t r = rw_write_data(fs, in, base, zz, n);
            if (r < 0)
                return r;
            base += n;
            gap -= n;
        }
    }
    while (done < len) {
        uint32_t pos = offset + done;
        uint32_t block = pos / MX_ZONE_SIZE;
        uint32_t inblk = pos % MX_ZONE_SIZE;
        uint32_t n = MX_ZONE_SIZE - inblk;
        uint32_t z;
        uint8_t *p;
        if (n > len - done)
            n = len - done;
        if (mx_zone_at(fs, in, block, &z) != MX_OK)
            return MX_EIO;
        if (z == 0) {
            z = rw_alloc_zone(fs);
            if (!z)
                return MX_ENOSPC;
            if (rw_set_zone(fs, in, block, z) != MX_OK)
                return MX_EIO;
        }
        p = mx_cache_get_mut(fs, z);
        if (!p)
            return MX_EIO;
        {
            uint8_t *d = p + inblk;
            const uint8_t *q = buf + done;
            unsigned k = (unsigned)n;
            unsigned k8 = k >> 3, kr = k & 7u;
            while (k8--) {
                *d++ = *q++; *d++ = *q++; *d++ = *q++; *d++ = *q++;
                *d++ = *q++; *d++ = *q++; *d++ = *q++; *d++ = *q++;
            }
            while (kr--)
                *d++ = *q++;
        }
        done += n;
    }
    if (offset + len > in->size)
        in->size = offset + len;
    return (int32_t)len;
}

int32_t mx_write(mx_fs_t *fs, uint16_t ino, uint32_t offset, const void *buf, uint32_t len)
{
    mx_inode_t in;
    int32_t r;
    if (!fs || (!buf && len != 0))
        return MX_EINVAL;
    if (!fs->write_blk512)
        return MX_EROFS;
    if (len == 0)
        return 0;
    if (mx_read_inode(fs, ino, &in) != MX_OK)
        return MX_EINVAL;
    if (!mx_is_reg(&in) && !mx_is_dir(&in))
        return MX_EINVAL;
    if (len > 0xFFFFFFFFu - offset) /* offset+len must not wrap */
        return MX_EINVAL;
    r = rw_write_data(fs, &in, offset, (const uint8_t *)buf, len);
    if (r < 0)
        return r;
    if (rw_write_inode(fs, ino, &in) != MX_OK)
        return MX_EIO;
    return r;
}

/* Free the single-indirect child blocks of a double-indirect master. The
 * master block is re-fetched each step because rw_free_zone dirties the zmap
 * slot and may evict the master's cache slot. */
static void rw_free_double_children(mx_fs_t *fs, uint32_t master)
{
    uint32_t k;
    if (!mx_zone_valid(fs, master))
        return; /* 0 = hole, or out-of-range: never touch it */
    for (k = 0; k < MX_INDIRECT_PER; ++k) {
        const uint8_t *p = mx_cache_get(fs, master);
        uint32_t sub;
        if (!p)
            break;
        sub = rd32(p + k * 4u); /* Minix index blocks: consecutive uint32 */
        if (sub)
            rw_free_zone(fs, sub);
    }
}

static void rw_free_all_zones(mx_fs_t *fs, mx_inode_t *in)
{
    uint32_t nblocks = (in->size + MX_ZONE_SIZE - 1) / MX_ZONE_SIZE;
    uint32_t b;
    for (b = 0; b < nblocks; ++b) {
        uint32_t z = 0;
        if (mx_zone_at(fs, in, b, &z) == MX_OK && z)
            rw_free_zone(fs, z);
    }
    if (in->zone[7])
        rw_free_zone(fs, in->zone[7]);
    if (mx_zone_valid(fs, in->zone[8])) {
        rw_free_double_children(fs, in->zone[8]);
        rw_free_zone(fs, in->zone[8]);
    }
    inode_zero(in);
}

/* --- path / directory helpers ------------------------------------------- */

static int rw_split(const char *path, char *parent, uint32_t pcap, char *name, uint32_t ncap)
{
    uint32_t len = 0, i, slash = 0;
    if (!path || path[0] != '/')
        return MX_EINVAL;
    while (path[len])
        ++len;
    while (len > 1 && path[len - 1] == '/')
        --len;
    for (i = 0; i < len; ++i)
        if (path[i] == '/')
            slash = i;
    {
        uint32_t nlen = len - slash - 1;
        if (nlen == 0 || nlen > MX_NAME_MAX)
            return MX_EINVAL;
        if (nlen + 1 > ncap)
            return MX_EINVAL;
        if (slash == 0) {
            if (pcap < 2)
                return MX_EINVAL;
            parent[0] = '/';
            parent[1] = '\0';
        } else {
            if (slash + 1 > pcap)
                return MX_EINVAL;
            for (i = 0; i < slash; ++i)
                parent[i] = path[i];
            parent[slash] = '\0';
        }
        for (i = 0; i < nlen; ++i)
            name[i] = path[slash + 1 + i];
        name[nlen] = '\0';
    }
    if ((name[0] == '.' && name[1] == '\0') ||
        (name[0] == '.' && name[1] == '.' && name[2] == '\0'))
        return MX_EINVAL;
    return MX_OK;
}

static int rw_dir_find(mx_fs_t *fs, const mx_inode_t *dir, const char *name,
                       unsigned nlen, uint32_t *pos_out, uint16_t *ino_out)
{
    uint32_t pos = 0;
    uint8_t raw[MX_DIRENT_SIZE];
    while (pos <= dir->size && dir->size - pos >= MX_DIRENT_SIZE) {
        int32_t r = mx_read(fs, dir, pos, raw, MX_DIRENT_SIZE);
        uint16_t ino;
        if (r != (int32_t)MX_DIRENT_SIZE)
            return r < 0 ? (int)r : MX_EIO;
        ino = rd16(raw);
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
                    *pos_out = pos;
                if (ino_out)
                    *ino_out = ino;
                return MX_OK;
            }
        }
        pos += MX_DIRENT_SIZE;
    }
    return MX_ENOENT;
}

static int rw_dir_add(mx_fs_t *fs, uint16_t parentIno, const char *name, uint16_t childIno)
{
    mx_inode_t dir;
    uint32_t pos = 0;
    uint8_t raw[MX_DIRENT_SIZE];
    unsigned nlen = slen(name);
    if (mx_read_inode(fs, parentIno, &dir) != MX_OK)
        return MX_EINVAL;
    while (pos <= dir.size && dir.size - pos >= MX_DIRENT_SIZE) {
        int32_t r = mx_read(fs, &dir, pos, raw, MX_DIRENT_SIZE);
        if (r != (int32_t)MX_DIRENT_SIZE)
            return MX_EIO;
        if (rd16(raw) == 0)
            break;
        pos += MX_DIRENT_SIZE;
    }
    {
        uint8_t e[MX_DIRENT_SIZE];
        uint8_t i;
        int32_t w;
        for (i = 0; i < MX_DIRENT_SIZE; ++i)
            e[i] = 0;
        wr16(e, childIno);
        for (i = 0; i < nlen; ++i)
            e[2 + i] = (uint8_t)name[i];
        w = mx_write(fs, parentIno, pos, e, MX_DIRENT_SIZE);
        if (w != (int32_t)MX_DIRENT_SIZE)
            return w < 0 ? (int)w : MX_EIO;
    }
    return MX_OK;
}

static int rw_dir_remove(mx_fs_t *fs, uint16_t parentIno, const char *name, uint16_t *ino_out)
{
    mx_inode_t dir;
    uint32_t pos = 0;
    int e;
    if (mx_read_inode(fs, parentIno, &dir) != MX_OK)
        return MX_EINVAL;
    e = rw_dir_find(fs, &dir, name, slen(name), &pos, ino_out);
    if (e != MX_OK)
        return e;
    {
        uint8_t z[MX_DIRENT_SIZE];
        uint8_t i;
        int32_t w;
        for (i = 0; i < MX_DIRENT_SIZE; ++i)
            z[i] = 0;
        w = mx_write(fs, parentIno, pos, z, MX_DIRENT_SIZE);
        if (w != (int32_t)MX_DIRENT_SIZE)
            return MX_EIO;
    }
    return MX_OK;
}

static int rw_dir_empty(mx_fs_t *fs, const mx_inode_t *dir)
{
    uint32_t pos = 0;
    uint8_t raw[MX_DIRENT_SIZE];
    while (pos <= dir->size && dir->size - pos >= MX_DIRENT_SIZE) {
        int32_t r = mx_read(fs, dir, pos, raw, MX_DIRENT_SIZE);
        if (r != (int32_t)MX_DIRENT_SIZE)
            return -1;
        if (rd16(raw) != 0) {
            uint8_t n = 0;
            while (n < MX_NAME_MAX && raw[2 + n])
                ++n;
            if (!(n == 1 && raw[2] == '.') &&
                !(n == 2 && raw[2] == '.' && raw[3] == '.'))
                return 0;
        }
        pos += MX_DIRENT_SIZE;
    }
    return 1;
}

/* --- public operations --------------------------------------------------- */

int mx_mount_rw(mx_fs_t *fs, mx_read_blk512_fn rfn, mx_write_blk512_fn wfn, void *ctx, uint32_t dev_blocks)
{
    int e;
    if (!wfn)
        return MX_EINVAL;
    e = mx_mount(fs, rfn, ctx, dev_blocks);
    if (e != MX_OK)
        return e;
    fs->write_blk512 = wfn;
    return MX_OK;
}

int mx_create(mx_fs_t *fs, const char *path, uint16_t mode, uint16_t *ino_out)
{
    char parent[RW_PATH_MAX], name[MX_NAME_MAX + 1];
    uint16_t pino = 0, nino = 0, xino = 0;
    mx_inode_t pin, tmp, ni;
    int e;

    if (!fs || !fs->write_blk512)
        return MX_EROFS;
    e = rw_split(path, parent, sizeof parent, name, sizeof name);
    if (e)
        return e;
    e = mx_lookup(fs, parent, &pino, &pin);
    if (e)
        return e;
    if (!mx_is_dir(&pin))
        return MX_ENOTDIR;
    if (mx_lookup(fs, path, &xino, &tmp) == MX_OK)
        return MX_EEXIST;
    nino = rw_alloc_inode(fs);
    if (!nino)
        return MX_ENOSPC;
    inode_zero(&ni);
    ni.mode = (uint16_t)(MX_IFREG | (mode & 07777u));
    ni.nlinks = 1;
    if (rw_write_inode(fs, nino, &ni) != MX_OK) {
        rw_free_inode(fs, nino);
        return MX_EIO;
    }
    e = rw_dir_add(fs, pino, name, nino);
    if (e) {
        rw_free_inode(fs, nino);
        return e;
    }
    if (ino_out)
        *ino_out = nino;
    return MX_OK;
}

int mx_mkdir(mx_fs_t *fs, const char *path, uint16_t mode, uint16_t *ino_out)
{
    char parent[RW_PATH_MAX], name[MX_NAME_MAX + 1];
    uint16_t pino = 0, nino = 0, xino = 0;
    mx_inode_t pin, tmp, ni, np;
    uint32_t z;
    int e;
    uint8_t *p;

    if (!fs || !fs->write_blk512)
        return MX_EROFS;
    e = rw_split(path, parent, sizeof parent, name, sizeof name);
    if (e)
        return e;
    e = mx_lookup(fs, parent, &pino, &pin);
    if (e)
        return e;
    if (!mx_is_dir(&pin))
        return MX_ENOTDIR;
    if (mx_lookup(fs, path, &xino, &tmp) == MX_OK)
        return MX_EEXIST;
    nino = rw_alloc_inode(fs);
    if (!nino)
        return MX_ENOSPC;
    z = rw_alloc_zone(fs);
    if (!z) {
        rw_free_inode(fs, nino);
        return MX_ENOSPC;
    }
    inode_zero(&ni);
    ni.mode = (uint16_t)(MX_IFDIR | (mode & 07777u));
    ni.nlinks = 2;
    ni.size = 2u * MX_DIRENT_SIZE;
    ni.zone[0] = z;
    if (rw_write_inode(fs, nino, &ni) != MX_OK) {
        rw_free_zone(fs, z);
        rw_free_inode(fs, nino);
        return MX_EIO;
    }
    p = mx_cache_get_mut(fs, z);
    if (!p) {
        rw_free_zone(fs, z);
        rw_free_inode(fs, nino);
        return MX_EIO;
    }
    {
        uint32_t i;
        for (i = 0; i < MX_ZONE_SIZE; ++i)
            p[i] = 0;
    }
    wr16(p + 0, nino);
    p[2] = '.';
    wr16(p + MX_DIRENT_SIZE, pino);
    p[MX_DIRENT_SIZE + 2] = '.';
    p[MX_DIRENT_SIZE + 3] = '.';

    e = rw_dir_add(fs, pino, name, nino);
    if (e) {
        rw_free_zone(fs, z);
        rw_free_inode(fs, nino);
        return e;
    }
    /* parent nlinks++ */
    if (mx_read_inode(fs, pino, &np) == MX_OK) {
        np.nlinks = (uint16_t)(np.nlinks + 1);
        rw_write_inode(fs, pino, &np);
    }
    if (ino_out)
        *ino_out = nino;
    return MX_OK;
}

int mx_truncate(mx_fs_t *fs, uint16_t ino, uint32_t new_size)
{
    mx_inode_t in;
    if (!fs || !fs->write_blk512)
        return MX_EROFS;
    if (mx_read_inode(fs, ino, &in) != MX_OK)
        return MX_EINVAL;
    if (!mx_is_reg(&in))
        return MX_EINVAL;

    if (new_size > in.size) {
        uint8_t zz[32];
        uint32_t base = in.size, gap = new_size - in.size, i;
        for (i = 0; i < sizeof zz; ++i)
            zz[i] = 0;
        while (gap) {
            uint32_t n = gap > (uint32_t)sizeof zz ? (uint32_t)sizeof zz : gap;
            int32_t r = rw_write_data(fs, &in, base, zz, n);
            if (r < 0)
                return (int)r;
            base += n;
            gap -= n;
        }
        /* rw_write_data already bumped size, but be explicit */
        if (in.size < new_size)
            in.size = new_size;
    } else if (new_size < in.size) {
        uint32_t keep = (new_size + MX_ZONE_SIZE - 1) / MX_ZONE_SIZE;
        uint32_t old = (in.size + MX_ZONE_SIZE - 1) / MX_ZONE_SIZE;
        uint32_t b;
        if ((new_size % MX_ZONE_SIZE) != 0) {
            uint32_t z = 0;
            (void)mx_zone_at(fs, &in, new_size / MX_ZONE_SIZE, &z);
            if (z) {
                uint8_t *p = mx_cache_get_mut(fs, z);
                if (p) {
                    for (b = new_size % MX_ZONE_SIZE; b < MX_ZONE_SIZE; ++b)
                        p[b] = 0;
                }
            }
        }
        for (b = keep; b < old; ++b) {
            uint32_t z = 0;
            if (mx_zone_at(fs, &in, b, &z) == MX_OK && z)
                rw_free_zone(fs, z);
            rw_set_zone(fs, &in, b, 0);
        }
        if (keep <= MX_DIRECT_ZONES && in.zone[7]) {
            rw_free_zone(fs, in.zone[7]);
            in.zone[7] = 0;
        }
        if (keep <= (uint32_t)MX_DIRECT_ZONES + MX_INDIRECT_PER && mx_zone_valid(fs, in.zone[8])) {
            rw_free_double_children(fs, in.zone[8]);
            rw_free_zone(fs, in.zone[8]);
            in.zone[8] = 0;
        }
        in.size = new_size;
    }
    if (rw_write_inode(fs, ino, &in) != MX_OK)
        return MX_EIO;
    return MX_OK;
}

int mx_unlink(mx_fs_t *fs, const char *path)
{
    char parent[RW_PATH_MAX], name[MX_NAME_MAX + 1];
    uint16_t pino = 0, cino = 0;
    mx_inode_t pin, ci;
    int e;

    if (!fs || !fs->write_blk512)
        return MX_EROFS;
    e = rw_split(path, parent, sizeof parent, name, sizeof name);
    if (e)
        return e;
    e = mx_lookup(fs, parent, &pino, &pin);
    if (e)
        return e;
    if (!mx_is_dir(&pin))
        return MX_ENOTDIR;
    e = rw_dir_remove(fs, pino, name, &cino);
    if (e)
        return e;
    if (mx_read_inode(fs, cino, &ci) != MX_OK)
        return MX_EIO;
    if (mx_is_dir(&ci)) {
        /* put the entry back: refuse directories (EISDIR) */
        rw_dir_add(fs, pino, name, cino);
        return MX_EISDIR;
    }
    if (ci.nlinks > 0)
        ci.nlinks = (uint16_t)(ci.nlinks - 1);
    if (ci.nlinks == 0) {
        rw_free_all_zones(fs, &ci);
        rw_write_inode(fs, cino, &ci);
        rw_free_inode(fs, cino);
    } else {
        rw_write_inode(fs, cino, &ci);
    }
    return MX_OK;
}

int mx_rmdir(mx_fs_t *fs, const char *path)
{
    char parent[RW_PATH_MAX], name[MX_NAME_MAX + 1];
    uint16_t pino = 0, cino = 0;
    mx_inode_t pin, ci, np;
    int e, empty;

    if (!fs || !fs->write_blk512)
        return MX_EROFS;
    e = rw_split(path, parent, sizeof parent, name, sizeof name);
    if (e)
        return e;
    e = mx_lookup(fs, path, &cino, &ci);
    if (e)
        return e;
    if (!mx_is_dir(&ci))
        return MX_ENOTDIR;
    if (cino == 1)
        return MX_EINVAL; /* cannot remove root */
    empty = rw_dir_empty(fs, &ci);
    if (empty < 0)
        return MX_EIO;
    if (!empty)
        return MX_ENOTEMPTY;
    e = mx_lookup(fs, parent, &pino, &pin);
    if (e)
        return e;
    e = rw_dir_remove(fs, pino, name, &cino);
    if (e)
        return e;
    rw_free_all_zones(fs, &ci);
    rw_write_inode(fs, cino, &ci);
    rw_free_inode(fs, cino);
    if (mx_read_inode(fs, pino, &np) == MX_OK && np.nlinks > 0) {
        np.nlinks = (uint16_t)(np.nlinks - 1);
        rw_write_inode(fs, pino, &np);
    }
    return MX_OK;
}

int mx_rename_samedir(mx_fs_t *fs, const char *old_path, const char *new_path)
{
    char op[RW_PATH_MAX], on[MX_NAME_MAX + 1], np2[RW_PATH_MAX], nn[MX_NAME_MAX + 1];
    uint16_t opino = 0, npino = 0, cino = 0, xino = 0;
    mx_inode_t opin, npin, tmp;
    uint32_t pos = 0;
    int e;

    if (!fs || !fs->write_blk512)
        return MX_EROFS;
    e = rw_split(old_path, op, sizeof op, on, sizeof on);
    if (e)
        return e;
    e = rw_split(new_path, np2, sizeof np2, nn, sizeof nn);
    if (e)
        return e;
    e = mx_lookup(fs, op, &opino, &opin);
    if (e)
        return e;
    e = mx_lookup(fs, np2, &npino, &npin);
    if (e)
        return e;
    if (opino != npino)
        return MX_EINVAL; /* same-directory only */
    if (!mx_is_dir(&opin))
        return MX_ENOTDIR;
    if (mx_lookup(fs, new_path, &xino, &tmp) == MX_OK)
        return MX_EEXIST;
    e = rw_dir_find(fs, &opin, on, slen(on), &pos, &cino);
    if (e)
        return e;
    {
        uint8_t ent[MX_DIRENT_SIZE];
        uint8_t i, nlen = slen(nn);
        int32_t w;
        for (i = 0; i < MX_DIRENT_SIZE; ++i)
            ent[i] = 0;
        wr16(ent, cino);
        for (i = 0; i < nlen; ++i)
            ent[2 + i] = (uint8_t)nn[i];
        w = mx_write(fs, opino, pos, ent, MX_DIRENT_SIZE);
        if (w != (int32_t)MX_DIRENT_SIZE)
            return w < 0 ? (int)w : MX_EIO;
    }
    return MX_OK;
}

int mx_sync(mx_fs_t *fs)
{
    uint8_t *sb;
    if (!fs || !fs->write_blk512)
        return MX_EROFS;
    sb = mx_cache_get_mut(fs, (uint32_t)1);
    if (!sb)
        return MX_EIO;
    wr16(sb + 18, (uint16_t)1); /* s_state = clean */
    return mx_flush(fs);
}
