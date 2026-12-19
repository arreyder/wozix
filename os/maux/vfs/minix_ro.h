/* minix_ro.h -- read-only Minix v2 (0x2478, mkfs.minix -2 -n 30) VFS core for
 * the M7+ maux native VFS (docs/architecture/minix-v2-vfs.md sections 2 and 4).
 *
 * Standalone, zero-malloc, 16-bit-safe C99: no libc beyond freestanding
 * <stdint.h>, every field an explicit uint8_t/uint16_t/uint32_t so the same
 * code is correct on host (32-bit int) and llvm-mos (16-bit int).
 *
 * The only I/O primitive is a 512-byte SmartPort block-read callback (spec
 * 2.6); a 1 KiB Minix zone is fetched as two consecutive 512 B blocks
 * (zone*2, zone*2+1) through a small fixed-size LRU cache embedded in mx_fs_t.
 */
#ifndef MAUX_MINIX_RO_H
#define MAUX_MINIX_RO_H

#include <stdint.h>

#define MX_MAGIC        0x2478u
#define MX_BLOCK512     512u
#define MX_ZONE_SIZE    1024u
#define MX_INODE_SIZE   64u
#define MX_DIRENT_SIZE  32u
#define MX_NAME_MAX     30u
#define MX_INODES_PER_ZONE 16u       /* 1024 / 64 */
#define MX_DIRECT_ZONES 7u
#define MX_INDIRECT_PER 256u         /* 1024 / 4 */
#ifndef MX_CACHE_SLOTS
#define MX_CACHE_SLOTS  4u           /* 4 x 1 KiB = 4 KiB embedded, no heap */
#endif

#define MX_IFMT  0170000u
#define MX_IFDIR 0040000u
#define MX_IFREG 0100000u

/* Self-contained errno-style codes (negative). */
#define MX_OK        0
#define MX_EPERM    (-1)
#define MX_ENOENT   (-2)
#define MX_EIO      (-5)
#define MX_EEXIST  (-17)
#define MX_ENOTDIR (-20)
#define MX_EISDIR  (-21)
#define MX_EINVAL  (-22)
#define MX_ENOSPC  (-28)
#define MX_EROFS   (-30)
#define MX_ENOTEMPTY (-39)

/* 512-byte SmartPort block read/write. Return 0 on success, non-zero else. */
typedef int (*mx_read_blk512_fn)(void *ctx, uint32_t blk512, uint8_t *buf512);
typedef int (*mx_write_blk512_fn)(void *ctx, uint32_t blk512, const uint8_t *buf512);

/* 64-byte Minix v2 inode. */
typedef struct {
    uint16_t mode;
    uint16_t nlinks;
    uint16_t uid;
    uint16_t gid;
    uint32_t size;
    uint32_t atime;
    uint32_t mtime;
    uint32_t ctime;
    uint32_t zone[10];   /* 7 direct, single-, double-, triple-indirect */
} mx_inode_t;

/* One directory entry, name copied and NUL-terminated. */
typedef struct {
    uint16_t ino;
    uint8_t  name_len;
    char     name[MX_NAME_MAX + 1];
} mx_dirent_t;

typedef struct {
    uint32_t zone;   /* absolute zone number */
    uint8_t  valid;
    uint8_t  dirty;  /* needs writeback before eviction */
    uint8_t  age;    /* LRU stamp */
    uint8_t  pad;
    uint8_t  data[MX_ZONE_SIZE]; /* the 1 KiB cached zone */
} mx_cache_slot_t;

typedef struct {
    mx_read_blk512_fn read_blk512;
    mx_write_blk512_fn write_blk512; /* NULL for read-only mounts */
    void *ctx;

    /* superblock fields we need (zone 1) */
    uint16_t s_ninodes;
    uint16_t s_imap_blocks;
    uint16_t s_zmap_blocks;
    uint16_t s_firstdatazone;
    uint16_t s_log_zone_size;
    uint16_t s_magic;
    uint16_t s_state;
    uint32_t s_zones;

    uint32_t dev_blocks;       /* device size in 512 B blocks (0 = unknown) */
    uint32_t inode_tab_zone;   /* zone holding inode 1 */
    uint32_t imap_bits;        /* valid inode-bitmap bits (mount-computed) */
    uint32_t zmap_bits;        /* valid zone-bitmap bits (mount-computed) */

    mx_cache_slot_t cache[MX_CACHE_SLOTS];
    uint8_t  lru_tick;
    uint32_t cache_hits;
    uint32_t cache_misses;
} mx_fs_t;

/* Mount: read + validate the superblock. dev_blocks is the device size in
 * 512 B blocks (0 = unknown); when known, a superblock whose s_zones need more
 * than that many blocks is rejected with MX_EINVAL before any further I/O.
 * Returns MX_OK or a negative code. */
int mx_mount(mx_fs_t *fs, mx_read_blk512_fn read_fn, void *ctx, uint32_t dev_blocks);

/* Read the 64-byte inode ino (1-based). Returns MX_OK / negative. */
int mx_read_inode(mx_fs_t *fs, uint16_t ino, mx_inode_t *out);

/* Resolve an absolute path ("/", "/bin/msh", handling ".", "..", "//",
 * trailing "/", 30-char names). On success fills ino_out/inode_out. */
int mx_lookup(mx_fs_t *fs, const char *path, uint16_t *ino_out, mx_inode_t *inode_out);

/* Iterate a directory: *pos is a byte cursor (start 0). Returns 1 on an entry,
 * 0 at EOF, < 0 on error. */
int mx_readdir(mx_fs_t *fs, const mx_inode_t *dir, uint32_t *pos, mx_dirent_t *out);

/* Names-only fast path (A2-1388): deliver every active dirent of dir to cb
 * in ONE zone-at-a-time pass over the directory blocks. Unlike a
 * mx_readdir + mx_read_inode-per-entry walk, this never fetches an inode
 * and never re-maps the zone per 32-byte entry: mx_zone_at runs once per
 * 1 KiB zone and the 32 dirents in it are scanned straight from the cache
 * slot. Callers that need metadata (size/mtime/mode) fetch the inode for
 * the entries they actually print -- plain `ls` names cost no inode read.
 * cb returns non-zero to stop early (delivered count is still returned).
 * Returns the number of entries delivered, or a negative MX_E* code. */
typedef int (*mx_dirent_fn)(void *ctx, const mx_dirent_t *ent);
int mx_readdir_names(mx_fs_t *fs, const mx_inode_t *dir, mx_dirent_fn cb, void *ctx);

/* Read up to len bytes at offset (arbitrary alignment, cross-zone, sparse
 * zero-holes), clamping at ino->size. Returns bytes read or negative. */
int32_t mx_read(mx_fs_t *fs, const mx_inode_t *ino, uint32_t offset, void *buf, uint32_t len);

/* Resolve logical block -> absolute zone (0 = hole). Returns MX_OK, or MX_EIO
 * when any zone taken from the inode or an indirect block falls outside
 * [s_firstdatazone, s_zones) -- no block callback is issued in that case. */
int mx_zone_at(mx_fs_t *fs, const mx_inode_t *ino, uint32_t block, uint32_t *z_out);

/* 0 = hole (allowed); otherwise true iff z is in [s_firstdatazone, s_zones). */
int mx_zone_valid(const mx_fs_t *fs, uint32_t z);

/* Scan dir for name (length nlen): fills the entry byte offset and inode
 * number. Shared by the RO lookup and the RW insert/remove/rename paths.
 * Returns MX_OK / MX_ENOENT / MX_EIO. */
int mx_dir_scan(mx_fs_t *fs, const mx_inode_t *dir, const char *name, unsigned nlen,
                uint32_t *pos_out, uint16_t *ino_out);

/* Read the 32-byte dirent at *pos (advancing by 32). 1 = entry (raw valid,
 * ino may be 0), 0 = past end, < 0 = error. */
int mx_dir_step(mx_fs_t *fs, const mx_inode_t *dir, uint32_t *pos, uint8_t *raw);

/* Read entry idx of indirect block blk. MX_OK + *z (0 = hole) / MX_EIO. */
int mx_ind_get(mx_fs_t *fs, uint32_t blk, uint32_t idx, uint32_t *z);

/* Shared LRU-cache primitives (used by the RW core in minix_rw.c).
 * mx_cache_get never dirties a slot; mx_cache_get_mut marks it dirty and
 * flushes a dirty victim before reuse. mx_flush writes all dirty zones. */
const uint8_t *mx_cache_get(mx_fs_t *fs, uint32_t zone);
uint8_t *mx_cache_get_mut(mx_fs_t *fs, uint32_t zone);
int mx_flush(mx_fs_t *fs);

static inline int mx_is_dir(const mx_inode_t *in) {
    return (in->mode & MX_IFMT) == MX_IFDIR;
}
static inline int mx_is_reg(const mx_inode_t *in) {
    return (in->mode & MX_IFMT) == MX_IFREG;
}

#endif /* MAUX_MINIX_RO_H */
