/* pdos.h -- ProDOS 8 MLI calls served from a Minix v2 file system (A2-879).
 *
 * The direct-boot kernel has no ProDOS. Its file code still speaks the MLI
 * ($BF00: JSR, command, parameter-list pointer), so this layer implements
 * those calls natively on minix_ro/minix_rw. Paths are Minix paths from "/";
 * there is no volume name. Files are Minix inodes; a ProDOS refnum is an
 * index into the table here.
 *
 * Differences from ProDOS that callers can see:
 *  - SET_MARK past EOF is allowed (POSIX lseek); a later WRITE leaves a hole.
 *  - a directory reads as synthesized ProDOS directory blocks; names are
 *    verbatim (each entry's case word is marked valid with no bits set).  A
 *    directory whose entries all fit ProDOS's 15 characters uses the
 *    standard 39-byte entries; one holding a longer Minix v2 name (up to 30)
 *    uses 56-byte entries with the continuation at e[39..54] (A2-1920).
 *  - there is no clock: SET_FILE_INFO and CREATE do not write dates.
 *  - aux_type is the inode's group id (the a2minix convention); file_type is
 *    $0F for a directory, $06 for an executable file, else $04.
 */
#ifndef PDOS_H
#define PDOS_H

#include <stdint.h>
#include "minix_rw.h"
#include "mount_core.h"

#define PD_MAXFD 8
#define PD_PATH_MAX 64          /* ProDOS pathname length */

#define PD_MOUNT 0xF0           /* private: parms = 6 bytes (u24 device blocks,
                                 * +4 the $54 VFS bank, +5 the $53 tmpfs
                                 * bank or $FF); on a successful mount
                                 * parms+6..10 get the boot log facts --
                                 * inodes u16 LE, VFS bank, tmpfs bank and
                                 * the clean flag (A2-1385) */
/* A2-1391: the SYS_VROOT MOUNT/UMOUNT/MNTROW calls the kernel forwards to
 * the Bank-59 mount table. The parmlist is the 4-byte SYS_VROOT block
 * {op, path/out pointer(2), unit/arg} -- op 1 mounts, op 2 unmounts, op 6
 * copies the MXM_SLOTS unit bytes to the pointer. */
#define PD_MMOUNT 0xF1
#define PD_UMOUNT 0xF2
#define PD_MNTLST 0xF3
/* private: the kernel's SETATTR syscall (octal chmod, chown): parms = count 6,
 * path, mask (1 mode, 2 uid, 4 gid, 8 mtime), mode, uid, gid, mtime (u32) */
#define PD_SETATTR 0xD8
/* private: hard link (parms = count 2, old path, new path) and statfs
 * (count 2, path, address for the 24-byte block: total, free, inodes, free
 * inodes as u32, block size, state as u16, first data zone u32) */
#define PD_LINK    0xDA
#define PD_STATFS  0xDB
#define PD_STATFS_LEN 28        /* mx_statfs_t (A2-726); 24 before A2-1391,
                                 * which dropped the reserved root identity */
/* gh#33 (P1a): native directory read beside the MLI. parms = count 6,
 * ref (u8), buffer (u16 Main), buf_len (u16, capped to 512 -- the kernel
 * XFER bounce), flags (u8); transferred (u16 LE) is written at parms+7.
 * Records are packed little-endian, never straddle a call, and "." / ".."
 * are skipped in-kernel:
 *   flags == 0 (dirent): u16 ino, u8 d_type (DT_*), u8 namelen, name
 *   PD_GD_WITH_STAT: u16 ino, u16 mode, u16 uid, u16 gid, u16 nlink,
 *     u32 size, u16 blocks (= blocks_of(size): (size+511)/512, 1 if
 *     empty), u32 mtime, u8 namelen, name
 *   PD_GD_NO_TYPE: no inode load; d_type is DT_UNKNOWN and the stat
 *     fields are zero.
 * Cursor: the fd's pos is opaque (Minix: the mx_readdir byte offset; tmpfs:
 * the next file-table slot, so unlinking an earlier entry skips nothing).
 * A record that does not fit restores pos and ends the call; zero records fitting
 * short of EOF is E_PARAM with pos unmoved; EOF is 0 bytes, success.
 * A call is all or nothing: a directory or inode read error (E_IO, never
 * EOF) or a failed copy-out (E_PARAM) restores pos to what it was on entry,
 * even if records were already packed, so a retry delivers them again.
 * lseek(fd, 0) rewinds. Mixing with legacy READ(512) on the SAME fd is
 * not supported (separate fds on one directory are independent). */
#define PD_GETDENTS 0xDC
#define PD_GD_NO_TYPE 0x01
#define PD_GD_WITH_STAT 0x02
/* gh#35 P2 slice 1 (A2-3860): native PD_STAT, opcode 0xDE (0xDD is the
 * legacy E_DIRTY reply and is never reused for a command). The parm block
 * is 6 bytes, little-endian where multi-byte:
 *   kind (u8), a (u16), b (u16), pad (u8)
 * kind 2 = path stat: a = MLI-shaped path pointer, b = 22-byte out pointer.
 * kind 3 = fd stat:   a = open maux fd (the kernel door resolves it through
 *                     the open-file table to the pd ref; pdos itself accepts
 *                     pd fds 1..PD_MAXFD), b = 22-byte out pointer.
 * kind 4 = access:    a = MLI-shaped path pointer, b low byte = F/R/W/X mask.
 * A reply is 22 bytes at b, explicit little-endian offsets:
 *   +0  ino    u16   +2  mode   u16 (S_IFMT | 07777)
 *   +4  uid    u16   +6  gid    u16
 *   +8  nlink  u16   +10 size   u32
 *   +14 blocks u16   +16 mtime  u32 (exact Unix seconds)
 *   +20 dev    u16 (0 Minix/synthetic, 0x80 tmpfs)
 * PD_STAT, PD_SETATTR, PD_LINK, PD_STATFS and PD_GETDENTS return direct
 * POSIX errno values (kernel protocol canonical), not legacy ProDOS codes:
 * 1 EPERM, 2 ENOENT, 5 EIO, 9 EBADF, 13 EACCES, 16 EBUSY, 17 EEXIST,
 * 19 ENODEV, 20 ENOTDIR, 21 EISDIR, 22 EINVAL, 24 EMFILE, 28 ENOSPC,
 * 30 EROFS, 38 ENOSYS, 39 ENOTEMPTY. Legacy MLI commands keep ProDOS
 * codes. PD_GETDENTS revision 1 originally returned legacy ProDOS codes;
 * the kernel now translates them at the Bank-59 boundary and the SDK
 * accepts both forms for compatibility. */
#define PD_STAT 0xDE
#define PD_STAT_PATH 2
#define PD_STAT_REF 3
#define PD_STAT_ACCESS 4
#define PD_STAT_LEN 22
/* PD_SETATTR with this as its whole mask is not a file: it sets the clock to
 * mtime (root only; the path is not looked at), the kernel passing it on as it
 * does any other. PD_MOUNT answers E_DIRTY (0xDD) when the volume was not
 * clean. */
#define PD_SA_CLOCK 0x80
/* ... and this alone is a sync: flush everything and write VALID back (anyone). */
#define PD_SA_SYNC  0x40

typedef struct {
    uint16_t ino;               /* 0 = free */
    uint16_t nfiles;            /* directories: entries */
    uint32_t pos;
    uint8_t flags;              /* PD_F_* */
    uint8_t mnt;                /* which mount table slot the inode is on */
} pd_fd_t;

/* A2-1402: cur/mnt/mounted/slot come FIRST so their offsets do not move
 * with MX_CACHE_SLOTS (the 65C02 mount helpers address them absolutely). */
typedef struct {
    uint8_t cur;                /* 0: table slot pd.fs holds now (0xFF = none) */
    uint8_t mnt[MXM_SLOTS];     /* 1: units, 0 root, 1 /mnt, 2 /home; 0 = off */
    uint8_t mounted;            /* 4 */
    uint8_t slot;               /* 5: boot slot, for ON_LINE */
    mx_fs_t fs;                 /* 6 */
    pd_fd_t fd[PD_MAXFD];
    char prefix[PD_PATH_MAX + 2];       /* "/.../", always ends in '/' */
} pd_t;

/* The one instance: absolute addressing is far smaller 6502 code than a
 * pointer passed around. */
extern pd_t pd;

/* Main memory, supplied by the caller (the bank stubs, or a test). Return
 * nonzero for an address that may not be touched. */
int pd_cin(void *dst, uint16_t src, uint16_t len);
int pd_cout(uint16_t dst, const void *src, uint16_t len);

/* A2-2134/A2-2932/A2-3816: mx_cache_get(&pd.fs, z), except for a direct READ
 * whose next destination xbuf + xdone is page-aligned (no 16-bit wrap)
 * within Main RAM and z is not in the cache (a cached zone may be dirty):
 *  - the kernel loader's read: a loader fd (PD_F_EXEC), at the first block of
 *    zone z (inblk = pos & 1023 is 0) with at least 1 KB still requested and
 *    room for 1 KB below $C000 (start $0200-$BC00), reads volume blocks
 *    z * 2 and z * 2 + 1 straight into xbuf + xdone;
 *  - an ordinary full 512-byte block read (want = n = 512, inblk 0 or 512)
 *    with room for 512 B below $C000 (start $0200-$BE00): reads volume block
 *    z * 2 + inblk / 512 straight into xbuf + xdone.
 * The bounce -> cache -> buffer copies are gone and nothing is cached. It
 * returns PD_IN_XFER - inblk, so src + inblk is PD_IN_XFER, which pd_cout
 * takes as done. The loader's whole zone lands inside the requested buffer
 * even when EOF transfers less of it; a READ never writes past the bytes it
 * was asked for (the kernel keeps live state in XFER_BUF past a short chunk),
 * so an ordinary read must have n == 512. NULL on a driver error. The bank
 * stub (b59tb.s) or a test supplies it. */
/* never a source pdos.c copies from (the bank's entry code), and
 * PD_IN_XFER - 512 is not NULL */
#define PD_IN_XFER ((const uint8_t *)0x0201)
const uint8_t *pd_zone_src(uint32_t z, uint16_t inblk, uint16_t want);

void pd_init(mx_read_blk512_fn rfn, mx_write_blk512_fn wfn);

/* Who makes the next calls: pid, uid and gid (A2-893). uid 0 is root. */
void pd_who(uint8_t pid, uint16_t uid, uint8_t gid);

/* One MLI call: parms is the Main address of the parameter list. Returns the
 * command's error code, 0 for success: legacy ProDOS codes for legacy
 * commands, POSIX errno values for the native opcodes (PD_STAT etc). */
uint8_t pd_call(uint8_t cmd, uint16_t parms);

#endif /* PDOS_H */
