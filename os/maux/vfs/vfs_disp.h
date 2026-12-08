/* vfs_disp.h -- Bank-59 mailbox dispatcher + 32-entry open-file table for the
 * M7+ Phase-4 cutover ABI (docs/architecture/minix-v2-phase4-cutover-abi.md
 * sections 2-3).
 *
 * Cross-bank note (A2-557): while the Bank-59 C image runs, RAMRD/RAMWRT map
 * $0200-$BFFF to Aux Bank 59, so guest (Main-RAM) path/data buffers CANNOT be
 * dereferenced directly. All guest traffic goes through copy hooks:
 *   copy_in  : Main RAM -> Bank 59
 *   copy_out : Bank 59 -> Main RAM
 * A hook returns non-zero on any fault (guest+len crossing $10000, or any byte
 * outside $0200-$BFFF); the dispatcher maps that to $53 (MX_EINVAL).
 *
 * The mailbox is the fixed 16-byte Main-RAM struct at $BF10-$BF1F; the
 * trampoline copies it into the Bank-59 `bank59_mbox` before the downcall and
 * back after (bank59_entry.c).
 *
 * Mailbox wire layout (byte 0 = opcode, little-endian operands):
 *   [0]      opcode
 *   [1]      u8  refnum / MOUNT rw flag / STAT is_dir (out)
 *   [2..3]   u16 path (OPEN/CREATE/MKDIR/UNLINK/RMDIR/RENAME old/STAT)
 *   [4..5]   u16 buffer address (READ/WRITE); out aux type / load address
 *                 (STAT, A2-590: the inode gid verbatim, including 0 --
 *                 A2-593 withdrew any 0 -> $0800 substitution)
 *   [6..9]   u32 offset/len/size  (READ/WRITE len; TRUNC size; SEEK off; out count/size)
 *   [10..11] u16 mode (CREATE/MKDIR); out STAT mode
 *   [12..13] u16 new path (RENAME); out ino (CREATE/MKDIR/STAT)
 *   [14]     u8  nlinks (STAT out)
 *   [15]     u8  OPEN flags (MX_VFS_RD / MX_VFS_WR)
 */
#ifndef MAUX_VFS_DISP_H
#define MAUX_VFS_DISP_H

#include <stdint.h>

#include "minix_rw.h"

#define MX_MBOX_SIZE 16u
#define MX_VFS_MAXFDS 32u
#define MX_VFS_FD_BASE 3u                              /* refnums 3..34 */
#define MX_VFS_FD_MAX (MX_VFS_FD_BASE + MX_VFS_MAXFDS - 1u)
#define MX_PATH_MAX 256u        /* max guest path length, excluding the NUL */
#define MX_STAGE_SIZE 512u      /* cross-bank data staging = one SmartPort block */

/* opcodes */
#define VFS_MOUNT  0x01u
#define VFS_OPEN   0x02u
#define VFS_READ   0x03u
#define VFS_WRITE  0x04u
#define VFS_CLOSE  0x05u
#define VFS_CREATE 0x06u
#define VFS_MKDIR  0x07u
#define VFS_UNLINK 0x08u
#define VFS_RMDIR  0x09u
#define VFS_RENAME 0x0Au
#define VFS_STAT   0x0Bu
#define VFS_TRUNC  0x0Cu
#define VFS_SYNC   0x0Du
#define VFS_SEEK   0x0Eu

/* open-file flags */
#define MX_VFS_RD  0x01u
#define MX_VFS_WR  0x02u
#define MX_VFS_DIR 0x04u

/* mailbox byte offsets (see the layout comment above) */
#define MXM_OP    0u
#define MXM_REF   1u
#define MXM_PTR1  2u
#define MXM_BUF   4u
#define MXM_D0    6u
#define MXM_MODE  10u
#define MXM_PTR2  12u
#define MXM_NLINK 14u
#define MXM_FLAGS 15u

/* exact 16-byte wire mailbox */
typedef struct {
    uint8_t b[MX_MBOX_SIZE];
} mx_mbox_t;

/* compile-time wire-size assertion (C99 typedef trick) */
typedef char mx_mbox_size_assert[(sizeof(mx_mbox_t) == MX_MBOX_SIZE) ? 1 : -1];

/* 8-byte open-file table entry (inode + position + flags + in-use) */
typedef struct {
    uint16_t ino;
    uint32_t pos;
    uint8_t flags;
    uint8_t in_use;
} mx_fd_t;

/* Cross-bank copy hooks (Main RAM <-> Bank 59). Return 0 on success. */
typedef int (*mx_copy_in_fn)(void *ctx, void *dst, uint16_t guest_src, uint16_t len);
typedef int (*mx_copy_out_fn)(void *ctx, uint16_t guest_dst, const void *src, uint16_t len);

typedef struct {
    mx_fs_t fs;
    int rw;                       /* mounted read-write */
    mx_fd_t fds[MX_VFS_MAXFDS];
    mx_copy_in_fn copy_in;        /* Main RAM -> Bank 59 */
    mx_copy_out_fn copy_out;      /* Bank 59 -> Main RAM */
    void *copy_ctx;
} mx_vfs_state_t;

/* Initialise the state (zeroes the fd table; leaves transports unset). */
void mx_vfs_init(mx_vfs_state_t *st);

/* Install the 512 B block transport used by VFS_MOUNT. */
void mx_vfs_set_transport(mx_vfs_state_t *st, mx_read_blk512_fn rfn,
                          mx_write_blk512_fn wfn, void *ctx);

/* Install the cross-bank copy hooks. */
void mx_vfs_set_copy(mx_vfs_state_t *st, mx_copy_in_fn cin, mx_copy_out_fn cout, void *ctx);

/* Execute one mailbox request. Returns the translated error byte (0 = OK);
 * the trampoline maps it to carry (non-zero) + A. */
uint8_t mx_vfs_dispatch(mx_vfs_state_t *st, mx_mbox_t *m);

/* MX_E* -> ProDOS/maux error byte (section 3.2 table). */
uint8_t mx_vfs_err(int mx_err);

#endif /* MAUX_VFS_DISP_H */
