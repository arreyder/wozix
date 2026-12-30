/* core.h -- the parts of a2boot that are not hardware (A2-878): boot options,
 * the Minix v2 reader and the kernel loader. Built for the 6502 and for host
 * tests; the caller supplies sector reads and segment copies. */
#ifndef A2BOOT_CORE_H
#define A2BOOT_CORE_H

#include "a2boot.h"

/* ---- boot options ------------------------------------------------------ */
struct bootopts {
    u8 flags;           /* BIF_* */
    u8 cols;            /* 80 or 40; 0 = not given */
    u8 baud_code;
    u8 unknown;         /* words that were not understood */
    u32 baud;
};

/* Read the words of `line` over *o. Later words win. */
void opts_parse(const char *line, struct bootopts *o);

/* ---- Minix v2 ----------------------------------------------------------- */

/* Read one 512-byte sector of the file system into buf; 0 on success. */
u8 a2b_read(u16 sector, u8 *buf);

#define MX_OK        0
#define MX_EREAD     1      /* the device */
#define MX_ENOFS     2      /* not a Minix v2 file system we can read */
#define MX_ENOENT    3
#define MX_ENOTDIR   4
#define MX_ETOOBIG   5      /* needs a double indirect block */
#define MX_EBADK     6      /* not a loadable kernel image */

struct mxfile {
    u16 mode;
    u16 sectors;            /* 512-byte sectors in the file */
    u16 last;               /* bytes used in the last of them, 1..512 */
    u16 zone[8];            /* 7 direct, then the indirect zone */
};

/* meta is a 512-byte buffer the reader owns between calls. */
u8 mx_mount(u8 *meta);
u8 mx_open(const char *path, struct mxfile *f, u8 *meta);
/* Sector n of a file, into buf. */
u8 mx_sector(const struct mxfile *f, u16 n, u8 *buf, u8 *meta);

/* ---- kernel selection (P6.10) -------------------------------------------
 * A universal card carries both kernels: /boot/wozix128 is the stock
 * 128 KB enhanced //e image (ONE auxiliary bank, literal segments) and
 * /boot/maux the RamWorks machines (four banks and up).  The countdown's
 * default entry (the 1 key and Return) boots /boot/maux, except on a
 * one-bank machine where a present /boot/wozix128 takes it; the explicit
 * 2 (/boot/maux.old) choice is never diverted. */
#define A2B_MAUX      0     /* /boot/maux */
#define A2B_OLD       1     /* /boot/maux.old */
#define A2B_WOZIX128  2     /* /boot/wozix128 */
#define A2B_WOZIX128_PATH "/boot/wozix128"

/* The kernel to boot: `which` is A2B_MAUX or A2B_OLD, `banks` the machine's
 * 64 KiB aux banks and `wozix128` whether the volume carries the slim image. */
static inline u8 a2b_select(u8 banks, u8 which, u8 wozix128)
{
    if (!which && banks == 1 && wozix128)
        return A2B_WOZIX128;
    return which;
}

/* ---- kernel images ------------------------------------------------------ */

/* Copy len bytes at src (main) into aux bank at dst. bank $FF instead
 * selects the Apple Language Card bank 1 window: $C08B (read RAM + write
 * enable) is latched for the copy and $C082 (ROM) restored at the end. */
void a2b_copy(u8 bank, u16 dst, const u8 *src, u16 len);

/* One main segment parked in aux, to be moved before the jump. len 0 ends
 * the list. */
struct a2k_move {
    u16 src, dst, len;
};

/* Check the header in sector 0 of an image of `sectors` sectors on a machine
 * with `banks` aux banks and (lc) a Language Card. Version 1 images carry no
 * LC bank 1 segments; version 2 may; version 3 aux banks are top-relative
 * (a k = 2 tmpfs segment is left out below A2K_TMPFS_BANKS); version 4 adds
 * the top-relative dedicated kernel bank (k = 3, banks-4, left out below
 * A2K_KEXT_MIN_BANKS). MX_OK or MX_EBADK. */
u8 a2k_check(const u8 *hdr, u8 banks, u16 sectors, u8 lc);

/* Load every segment of an open image: aux segments into place, LC bank 1
 * segments into $D000-$DFFF with $C08B selected, main segments into bank
 * banks-1, listed in moves[A2K_MAXSEG+1]. *entry receives the entry address.
 * data and meta are 512-byte buffers. */
u8 a2k_load(const struct mxfile *f, u8 banks, u16 *entry,
            struct a2k_move *moves, u8 *data, u8 *meta, u8 lc);

#endif
