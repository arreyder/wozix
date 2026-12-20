/* swap128.h -- Wozix-128 raw SmartPort process-swap engine (A2-1117/1118).
 *
 * Stock 128 KB Enhanced //e (1 Main + 1 Aux bank, no RamWorks): the single
 * foreground process lives in Aux Bank 0. swap128 stores/restores that
 * process image to raw 512 B SmartPort blocks with zero VFS involvement.
 *
 * Slot layout (SW_BLOCKS = 94 consecutive 512 B blocks at slot * 94):
 *   +0      header block: magic "W128SWP1", version, slot, block counts,
 *           image length, payload checksum, saved A/X/Y/P/SP, and the
 *           Aux zero page ($0000-$00FF) at offset 32. Rest zero.
 *           Written LAST on store, so a torn store leaves no valid slot.
 *   +1      hardware stack page: Aux $0100-$01FF at offset 0, rest zero.
 *   +2..+93 process image: Aux $0800-$BFFF (47,104 B, 92 blocks).
 * Checksum: 16-bit byte sum (mod 65536) over the stack page (256 B) then
 * the process image, accumulated while streaming in both directions.
 *
 * A2-1118 trim: block numbers are uint16_t (65535 blocks = 32 MiB volumes
 * cover every stock SmartPort device), the 512 B scratch buffer is
 * caller-owned (co-residency shares `mx_fs_t`'s cache zone buffer; VFS
 * and swap never run concurrently single-task), and load is single-pass:
 * it restores while summing and only then compares the checksum, so a
 * corrupt slot returns SW_EBADCKSUM with the (corrupt) image already
 * restored -- restore-then-fail semantics, unlike A2-1117's verify pass.
 * Header magic/version/slot/bounds are still validated before any restore.
 */
#ifndef MAUX_SWAP128_H
#define MAUX_SWAP128_H

#include <stdint.h>

#define SW_HDR_MAGIC "W128SWP1"
#define SW_VERSION   2u
#define SW_IMG_BASE  0x0800u
#define SW_IMG_LEN   47104u                 /* $0800-$BFFF */
#define SW_IMG_BLOCKS 92u                   /* 47104 / 512 */
#define SW_TOTAL_BLOCKS 94u                 /* header + stack + image */
#define SW_MAX_SLOTS 16u

#define SW_OK          0
#define SW_EIO         (-5)
#define SW_EINVAL      (-22)
#define SW_EBADMAGIC   (-100)
#define SW_EBADCKSUM   (-101)
#define SW_ESLOT       (-102)  /* slot base + SW_TOTAL_BLOCKS exceeds device */
#define SW_EVERSION    (-103)

typedef int (*sw_blk_rd_fn)(void *ctx, uint16_t blk512, uint8_t *buf512);
typedef int (*sw_blk_wr_fn)(void *ctx, uint16_t blk512, const uint8_t *buf512);
typedef void (*sw_mem_rd_fn)(void *ctx, uint16_t addr, uint8_t *buf, uint32_t len);
typedef void (*sw_mem_wr_fn)(void *ctx, uint16_t addr, const uint8_t *buf, uint32_t len);

typedef struct {
    sw_blk_rd_fn blk_rd;
    sw_blk_wr_fn blk_wr;
    sw_mem_rd_fn mem_rd;
    sw_mem_wr_fn mem_wr;
    void *ctx;
    uint16_t dev_blocks;   /* device size in 512 B blocks (0 = unknown: rejected) */
    uint8_t *buf;          /* caller-owned 512 B scratch (may alias VFS cache) */
} sw128_t;

/* Store Aux Bank 0 process image (ZP + stack + $0800-$BFFF) and regs[5]
 * (A, X, Y, P, SP) to raw slot `slot`. Header block is written last. */
int sw128_store(sw128_t *sw, uint8_t slot, const uint8_t regs[5]);

/* Validate slot header, then single-pass restore (ZP/stack/image +
 * regs_out[5]) accumulating the payload checksum; checksum mismatch
 * returns SW_EBADCKSUM after the restore (restore-then-fail). */
int sw128_load(sw128_t *sw, uint8_t slot, uint8_t regs_out[5]);

#endif /* MAUX_SWAP128_H */
