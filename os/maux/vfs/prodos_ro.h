/* prodos_ro.h -- read-only ProDOS 8 .po filesystem core for M7+ Phase 5a
 * (docs/architecture/minix-v2-vfs.md section 3.4 / pdcp).
 *
 * Strictly freestanding (only <stdint.h>, zero malloc, zero libc, 16-bit-safe):
 * after ProDOS 8 MLI eviction the legacy .po volumes stay readable through the
 * same 512 B block-read callback as the Minix core. Write support is
 * deliberately absent (avoids split-brain between Minix root and legacy vols).
 */
#ifndef MAUX_PRODOS_RO_H
#define MAUX_PRODOS_RO_H

#include <stdint.h>

#define PD_BLOCK_SIZE 512u
#define PD_ENTRY_LEN  0x27u   /* 39 bytes */
#define PD_EPB        0x0Du   /* 13 entries per directory block */
#define PD_VOL_BLOCK  2u      /* volume directory key block */
#define PD_NAME_MAX   15u
#define PD_DIR_BLOCKS_MAX 64u /* cycle/bound guard */

/* storage types (high nibble of entry byte 0) */
#define PD_ST_DEL     0x0u
#define PD_ST_SEED    0x1u    /* <= 512 B, key = data block */
#define PD_ST_SAP     0x2u    /* <= 128 KiB, key = index block */
#define PD_ST_TREE    0x3u    /* <= 16 MiB, key = master index block */
#define PD_ST_SUB     0xDu    /* subdirectory, key = subdir key block */
#define PD_ST_SUBHDR  0xEu
#define PD_ST_VOLHDR  0xFu

/* common file types */
#define PD_FT_TXT 0x04u
#define PD_FT_BIN 0x06u
#define PD_FT_DIR 0x0Fu
#define PD_FT_SYS 0xFFu

/* self-contained errno-style codes */
#define PD_OK       0
#define PD_ENOENT (-2)
#define PD_EIO    (-5)
#define PD_ENOTDIR (-20)
#define PD_EINVAL (-22)
#define PD_EROFS  (-30)

/* 512-byte block read. Return 0 on success, non-zero on failure. */
typedef int (*pd_read_blk512_fn)(void *ctx, uint32_t blk512, uint8_t *buf512);

typedef struct {
    uint8_t  storage_type;
    uint8_t  name_len;
    char     name[PD_NAME_MAX + 1]; /* NUL-terminated */
    uint8_t  file_type;
    uint16_t key_block;
    uint16_t blocks_used;
    uint32_t eof;                   /* 24-bit on disk */
    uint16_t aux_type;
    uint16_t header_ptr;
} pd_entry_t;

typedef struct {
    pd_read_blk512_fn read_blk512;
    void *ctx;
    char     volume[PD_NAME_MAX + 1];
    uint8_t  volume_len;
    uint16_t total_blocks;
    uint32_t dev_blocks;      /* device size in 512 B blocks (0 = unknown) */
    uint16_t bitmap_block;
    uint8_t  entry_length;
    uint8_t  entries_per_block;
} pd_fs_t;

/* Mount: read + validate the volume directory header (block 2). */
/* dev_blocks = device size in 512 B blocks (0 = unknown); a volume whose
 * total_blocks exceeds it is rejected with PD_EINVAL. */
int pd_mount(pd_fs_t *fs, pd_read_blk512_fn rfn, void *ctx, uint32_t dev_blocks);

/* Fill out with the volume directory pseudo-entry (key block 2). */
int pd_root(pd_fs_t *fs, pd_entry_t *out);

/* Iterate a directory (volume or subdir): *pos is a raw slot cursor (start 0).
 * Returns 1 on an entry, 0 at EOF, < 0 on error. */
int pd_readdir(pd_fs_t *fs, const pd_entry_t *dir, uint32_t *pos, pd_entry_t *out);

/* Resolve an absolute path (case-insensitive, optional leading volume name,
 * ".", ".." not present in ProDOS). */
int pd_lookup(pd_fs_t *fs, const char *path, pd_entry_t *out);

/* Read up to len bytes at offset, clamping at eof; unaligned + cross-block;
 * seed/sap/tree; sparse (index 0) blocks read as zeros. */
int32_t pd_read(pd_fs_t *fs, const pd_entry_t *e, uint32_t offset, void *buf, uint32_t len);

static inline int pd_is_dir(const pd_entry_t *e)
{
    return e->storage_type == PD_ST_SUB || e->storage_type == PD_ST_VOLHDR;
}

#endif /* MAUX_PRODOS_RO_H */
