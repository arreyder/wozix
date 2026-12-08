/* prodos_ro.c -- read-only ProDOS 8 core. See prodos_ro.h. Freestanding. */
#include "prodos_ro.h"

static uint16_t rd16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | (uint16_t)((uint16_t)p[1] << 8));
}
static uint32_t rd24(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16);
}
static char pd_upper(char c)
{
    if (c >= 'a' && c <= 'z')
        return (char)(c - 32);
    return c;
}

/* Decode a 39-byte directory entry. Returns PD_OK, or PD_ENOENT when the
 * storage type is 0 (deleted / unused slot). */
static int decode_entry(const uint8_t *e, pd_entry_t *out)
{
    uint8_t st = (uint8_t)(e[0] >> 4);
    uint8_t nl = (uint8_t)(e[0] & 0x0Fu);
    uint8_t i;
    if (st == PD_ST_DEL)
        return PD_ENOENT;
    out->storage_type = st;
    if (nl > PD_NAME_MAX)
        nl = PD_NAME_MAX;
    out->name_len = nl;
    for (i = 0; i < nl; ++i)
        out->name[i] = (char)e[1 + i];
    out->name[nl] = '\0';
    out->file_type = e[16];
    out->key_block = rd16(e + 17);
    out->blocks_used = rd16(e + 19);
    out->eof = rd24(e + 21);
    out->aux_type = rd16(e + 31);
    out->header_ptr = rd16(e + 37);
    return PD_OK;
}

int pd_mount(pd_fs_t *fs, pd_read_blk512_fn rfn, void *ctx, uint32_t dev_blocks)
{
    uint8_t b[PD_BLOCK_SIZE];
    uint8_t nl, i;

    if (!fs || !rfn)
        return PD_EINVAL;
    fs->read_blk512 = rfn;
    fs->ctx = ctx;
    fs->dev_blocks = dev_blocks;
    if (rfn(ctx, PD_VOL_BLOCK, b) != 0)
        return PD_EIO;
    if ((uint8_t)(b[4] >> 4) != PD_ST_VOLHDR)
        return PD_EINVAL;
    nl = (uint8_t)(b[4] & 0x0Fu);
    if (nl < 1 || nl > PD_NAME_MAX)
        return PD_EINVAL;
    if (b[4 + 0x1F] != (uint8_t)PD_ENTRY_LEN)
        return PD_EINVAL;
    if (b[4 + 0x20] != (uint8_t)PD_EPB)
        return PD_EINVAL;
    fs->volume_len = nl;
    for (i = 0; i < nl; ++i)
        fs->volume[i] = (char)b[5 + i];
    fs->volume[nl] = '\0';
    fs->bitmap_block = rd16(b + 4 + 0x23);
    fs->total_blocks = rd16(b + 4 + 0x25);
    if (fs->dev_blocks != 0 && (uint32_t)fs->total_blocks > fs->dev_blocks)
        return PD_EINVAL; /* volume claims more blocks than the device has */
    fs->entry_length = b[4 + 0x1F];
    fs->entries_per_block = b[4 + 0x20];
    return PD_OK;
}

int pd_root(pd_fs_t *fs, pd_entry_t *out)
{
    uint8_t i;
    if (!fs || !out)
        return PD_EINVAL;
    out->storage_type = PD_ST_VOLHDR;
    out->name_len = fs->volume_len;
    for (i = 0; i < fs->volume_len; ++i)
        out->name[i] = fs->volume[i];
    out->name[fs->volume_len] = '\0';
    out->file_type = PD_FT_DIR;
    out->key_block = (uint16_t)PD_VOL_BLOCK;
    out->blocks_used = 0;
    out->eof = 0;
    out->aux_type = 0;
    out->header_ptr = 0;
    return PD_OK;
}

/* Find slot n in the directory chain starting at key; returns 0/-1 and fills
 * buf (the 512-byte block) and *off (entry offset within it). */
static int pd_dir_slot(pd_fs_t *fs, uint16_t key, uint32_t n, uint8_t *buf, int *off)
{
    uint16_t blk = key;
    int first = 1;
    uint32_t guard = 0;

    while (blk != 0) {
        if (guard++ >= PD_DIR_BLOCKS_MAX)
            return PD_EIO; /* directory chain too long / cyclic */
        int base, slots;
        if (fs->read_blk512(fs->ctx, blk, buf) != 0)
            return PD_EIO;
        base = first ? (int)(4 + PD_ENTRY_LEN) : 4;
        slots = first ? 12 : 13;
        if (n < (uint32_t)slots) {
            *off = base + (int)n * (int)PD_ENTRY_LEN;
            return PD_OK;
        }
        n -= (uint32_t)slots;
        blk = rd16(buf + 2);
        first = 0;
    }
    return PD_ENOENT; /* normal end of directory */
}

int pd_readdir(pd_fs_t *fs, const pd_entry_t *dir, uint32_t *pos, pd_entry_t *out)
{
    if (!fs || !dir || !pos || !out)
        return PD_EINVAL;
    for (;;) {
        uint8_t buf[PD_BLOCK_SIZE];
        int off;
        int r = pd_dir_slot(fs, dir->key_block, *pos, buf, &off);
        if (r == PD_ENOENT)
            return 0; /* clean EOF */
        if (r != PD_OK)
            return r; /* PD_EIO: over-long/cyclic chain */
        (*pos)++;
        if (decode_entry(buf + off, out) == PD_OK)
            return 1;
        /* deleted / unused slot: keep scanning */
    }
}

static int pd_name_eq(const char *a, unsigned alen, const char *b, unsigned blen)
{
    uint8_t i;
    if (alen != blen)
        return 0;
    for (i = 0; i < alen; ++i)
        if (pd_upper(a[i]) != pd_upper(b[i]))
            return 0;
    return 1;
}

static int pd_lookup_in(pd_fs_t *fs, const pd_entry_t *dir, const char *name,
                        unsigned nlen, pd_entry_t *out)
{
    uint32_t pos = 0;
    pd_entry_t e;
    int r;
    while ((r = pd_readdir(fs, dir, &pos, &e)) == 1) {
        if (pd_name_eq(name, nlen, e.name, e.name_len)) {
            *out = e;
            return PD_OK;
        }
    }
    if (r < 0)
        return r;
    return PD_ENOENT;
}

int pd_lookup(pd_fs_t *fs, const char *path, pd_entry_t *out)
{
    pd_entry_t cur;
    const char *p;
    int first = 1;

    if (!fs || !path || !out || path[0] != '/')
        return PD_EINVAL;
    if (pd_root(fs, &cur) != PD_OK)
        return PD_EIO;
    p = path;
    while (*p == '/')
        ++p;
    if (*p == '\0') {
        *out = cur;
        return PD_OK;
    }
    while (*p) {
        char name[PD_NAME_MAX + 1];
        unsigned nlen = 0; /* unsigned: a 256-byte component must not wrap */
        int trailing;
        while (*p && *p != '/') {
            if (nlen < PD_NAME_MAX)
                name[nlen] = *p;
            ++nlen;
            ++p;
        }
        if (nlen > PD_NAME_MAX)
            return PD_ENOENT;
        name[nlen] = '\0';
        while (*p == '/')
            ++p;
        trailing = (*p == '\0') && (p > path && p[-1] == '/');
        if (nlen == 0)
            continue;
        /* optional leading volume name */
        if (first && pd_name_eq(name, nlen, fs->volume, fs->volume_len)) {
            first = 0;
            if (*p == '\0' && !trailing) {
                *out = cur;
                return PD_OK;
            }
            continue;
        }
        first = 0;
        if (!pd_is_dir(&cur))
            return PD_ENOTDIR;
        {
            int r = pd_lookup_in(fs, &cur, name, nlen, &cur);
            if (r != PD_OK)
                return r;
        }
        if (trailing && !pd_is_dir(&cur))
            return PD_ENOTDIR;
    }
    *out = cur;
    return PD_OK;
}

/* Physical block for logical block lb (0 = sparse). ib is a scratch block. */
/* Resolve logical block -> physical block (0 = sparse). Returns PD_OK, or
 * PD_EIO when a key/index block is out of range -- no block callback issued. */
static int pd_block_at(pd_fs_t *fs, const pd_entry_t *e, uint32_t lb, uint8_t *ib, uint16_t *out)
{
    switch (e->storage_type) {
    case PD_ST_SEED:
        *out = lb == 0 ? e->key_block : 0;
        return PD_OK;
    case PD_ST_SAP:
        if (lb >= 256 || e->key_block == 0) {
            *out = 0;
            return PD_OK;
        }
        if (e->key_block >= fs->total_blocks)
            return PD_EIO;
        if (fs->read_blk512(fs->ctx, e->key_block, ib) != 0)
            return PD_EIO;
        *out = (uint16_t)((uint16_t)ib[lb] | (uint16_t)((uint16_t)ib[256 + lb] << 8));
        return PD_OK;
    case PD_ST_TREE: {
        uint32_t si = lb / 256;
        uint32_t di = lb % 256;
        uint8_t mb[PD_BLOCK_SIZE];
        uint16_t sub;
        if (si >= 256 || e->key_block == 0) {
            *out = 0;
            return PD_OK;
        }
        if (e->key_block >= fs->total_blocks)
            return PD_EIO;
        if (fs->read_blk512(fs->ctx, e->key_block, mb) != 0)
            return PD_EIO;
        sub = (uint16_t)((uint16_t)mb[si] | (uint16_t)((uint16_t)mb[256 + si] << 8));
        if (sub == 0) {
            *out = 0;
            return PD_OK;
        }
        if (sub >= fs->total_blocks)
            return PD_EIO;
        if (fs->read_blk512(fs->ctx, sub, ib) != 0)
            return PD_EIO;
        *out = (uint16_t)((uint16_t)ib[di] | (uint16_t)((uint16_t)ib[256 + di] << 8));
        return PD_OK;
    }
    default:
        *out = 0;
        return PD_OK;
    }
}

int32_t pd_read(pd_fs_t *fs, const pd_entry_t *e, uint32_t offset, void *buf, uint32_t len)
{
    uint8_t *out = (uint8_t *)buf;
    uint8_t blk[PD_BLOCK_SIZE];
    uint32_t done = 0;

    if (!fs || !e || (!buf && len != 0))
        return PD_EINVAL;
    if (e->storage_type != PD_ST_SEED && e->storage_type != PD_ST_SAP &&
        e->storage_type != PD_ST_TREE)
        return PD_EINVAL;
    if (offset >= e->eof)
        return 0;
    if (len > e->eof - offset)
        len = e->eof - offset;

    while (done < len) {
        uint32_t pos = offset + done;
        uint32_t lb = pos / PD_BLOCK_SIZE;
        uint32_t inblk = pos % PD_BLOCK_SIZE;
        uint32_t n = PD_BLOCK_SIZE - inblk;
        uint16_t phys = 0;
        uint32_t i;

        if (n > len - done)
            n = len - done;
        if (pd_block_at(fs, e, lb, blk, &phys) != PD_OK)
            return PD_EIO;
        if (phys != 0 && phys >= fs->total_blocks)
            return PD_EIO; /* out-of-range key block: no I/O issued */
        if (phys == 0) {
            for (i = 0; i < n; ++i)
                out[done + i] = 0; /* sparse block */
        } else {
            if (fs->read_blk512(fs->ctx, phys, blk) != 0)
                return PD_EIO;
            for (i = 0; i < n; ++i)
                out[done + i] = blk[inblk + i];
        }
        done += n;
    }
    return (int32_t)done;
}
