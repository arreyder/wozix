/* a2boot.h -- Direct Minix Boot, Phase A (A2-878): what the two boot stages,
 * the kernel they load and the image builder agree on. */
#ifndef A2BOOT_H
#define A2BOOT_H

typedef unsigned char u8;
typedef unsigned short u16;
#ifdef A2BOOT_HOST
typedef unsigned int u32;
#else
typedef unsigned long u32;
#endif

/* ---- boot-info block ---------------------------------------------------
 * Left at $0300 in main memory for the kernel, which must copy it before it
 * uses page 3. Byte offsets; multi-byte fields little-endian.
 *
 * A2-1294: the `bye -u N` chain-boot handoff sits just past this block, at
 * $03E0-$03E2 (magic + unit); handoff.h documents it and stage1.S is its
 * only consumer. It is not a BI_* field: stage 1 reads and clears it before
 * it writes any of the fields below. */
#define BI_ADDR       0x0300
#define BI_MAGIC      0     /* 'A' '2' 'B' 'I' */
#define BI_VERSION    4     /* 1 */
#define BI_LENGTH     5     /* BI_SIZE */
#define BI_CPU        6     /* 1 = 65C02 */
#define BI_MACHINE    7     /* BIM_* */
#define BI_HW         8     /* BIH_* bits */
#define BI_BANKS      9     /* 64 KiB aux banks found, 1..128 */
#define BI_SLOT       10    /* boot slot 1..7 */
#define BI_UNIT       11    /* SmartPort unit */
#define BI_SP_ENTRY   12    /* u16: SmartPort dispatch; 0: booted from a Disk II (A2-932) */
#define BI_BLK_ENTRY  14    /* u16: ProDOS block-driver entry; 0 from a Disk II */
#define BI_FS_START   16    /* u24: first sector of the Minix file system */
#define BI_COLS       19    /* 40 or 80, the mode the screen is in */
#define BI_FLAGS      20    /* BIF_* bits */
#define BI_BAUDCODE   21    /* 6551 baud code for BI_BAUD */
#define BI_BAUD       22    /* u32 */
#define BI_SLOTS      26    /* 8 bytes, BIS_* per slot 0..7 */
#define BI_KERNEL     34    /* 0 = /boot/maux, 1 = /boot/maux.old, 2 = /boot/wozix128 */
#define BI_BADBANK    35    /* BIH_MEMOK clear: 0 main, n+1 = aux bank n */
#define BI_CMDLINE    36    /* NUL-terminated, BI_CMDMAX with the NUL */
#define BI_CMDMAX     64
#define BI_SIZE       (BI_CMDLINE + BI_CMDMAX)

#define BIM_UNKNOWN   0
#define BIM_IIE       1     /* unenhanced IIe */
#define BIM_IIE_ENH   2

#define BIH_80COL     0x01  /* auxiliary text page present */
#define BIH_AUX       0x02  /* 64 KiB auxiliary memory */
#define BIH_LC        0x04  /* language card reads back */
#define BIH_MEMOK     0x08  /* the quick memory test passed */

#define BIF_SINGLE    0x01
#define BIF_QUIET     0x02
#define BIF_VERBOSE   0x04
#define BIF_SERIAL    0x08  /* console=serial */
#define BIF_TIMER_OFF 0x10  /* timer=off */

#define BIS_EMPTY     0
#define BIS_SMARTPORT 1
#define BIS_BLOCK     2     /* ProDOS block device */
#define BIS_SERIAL    3     /* Super Serial Card */
#define BIS_MOUSE     4
#define BIS_OTHER     5
#define BIS_80COL     6     /* slot 3, not probed */

/* ---- kernel image ("A2K1") ---------------------------------------------
 * Sector 0 is the header; the segments follow in order from sector 1, each
 * padded to 512 bytes.
 *   0  'A' '2' 'K' '1'
 *   4  version, 1..4 (2 = LC bank 1 segment; 3 = top-relative VFS/tmpfs;
 *      4 = version 3 plus the top-relative dedicated kernel bank)
 *   5  segment count, 1..A2K_MAXSEG
 *   6  u16 entry address (main)
 *  16  segments, 8 bytes each: type (0 main, 1 aux, 2 LC bank 1), bank, u16
 *      load address, u16 length, 2 reserved
 * Main segments may lie anywhere in $0800-$BFFF: a2boot parks them in the
 * highest aux bank and a page-1 stub moves them into place just before the
 * jump, so no aux segment may use that bank and together they must fit it.
 * An LC bank 1 segment (type 2, version 2 only, bank byte 0) must lie in
 * $D000-$DFFF and is written with the Language Card selected to Apple bank
 * 1 ($C08B, $C011 bit 7 clear). The loader needs the has_lc probe first
 * (BIH_LC) and restores ROM ($C082) before the next read and before the
 * jump. An old stage 2 accepts version 1 only, so a version-2 image fails
 * cleanly there and /boot/maux.old still loads.
 *
 * The entry is jumped to with interrupts off, decimal clear, the stack at
 * $FF, main memory, ZP and stack selected, RamWorks bank 0, ROM at
 * $D000-$FFFF, text mode in BI_COLS columns. */
#define A2K_VERSION   4
#define A2K_VERSION_1 1     /* accepted: no LC bank 1 segments */
#define A2K_VERSION_2 2     /* accepted: LC bank 1 segments */
#define A2K_VERSION_3 3     /* accepted: top-relative VFS/tmpfs aux banks */
#define A2K_VERSION_4 4     /* accepted: version 3 + dedicated kernel bank */
/* Version 3 adds top-relative aux banks.  An aux segment's bank byte is
 * 1: the VFS, the top bank (banks-1); or 2: the tmpfs, banks-3 -- left out
 * entirely, and only there, below A2K_TMPFS_BANKS.  Main segments park in
 * banks-2 until the jump, so no aux segment may name that bank.  An older
 * stage refuses a version-3 image, and a version-1/2 image keeps its
 * literal banks, so /boot/maux.old rollback stays clean.
 *
 * Version 4 adds the dedicated kernel extension bank (A2-4230, Option C
 * PR1): bank byte 3 names banks-4, loaded only on cards with at least
 * A2K_KEXT_MIN_BANKS (9) banks and skipped like the tmpfs below that floor.
 * It is the last segment; an old stage refuses the version and 4..8 bank
 * machines simply stop after the required segments, so existing boots stay
 * byte-for-byte compatible. */
/* A2K_MIN_BANKS is the STRUCTURAL floor: below it the placement (VFS at
 * banks-1, parking at banks-2, tmpfs at banks-3) has no room for the
 * annex, the pid bank and the VFS at once.  A card this small loads and
 * boots, but cannot schedule a shell.  The OPERATIONAL floor is 7 banks
 * (448 KiB): the VFS + the idle process + a shell + a foreground program;
 * 8 banks (512 KiB) add the tmpfs (A2-1122).  4 banks / 256 KiB is routed
 * to Wozix-128's process swapping. */
#define A2K_MIN_BANKS 4     /* 256 KiB: the structural floor (loads, no shell) */
#define A2K_TMPFS_BANKS 8   /* 512 KiB: VFS + tmpfs + room for processes */
#define A2K_KEXT_MIN_BANKS 9 /* 576 KiB: VFS + tmpfs + KEXT + 3 process banks */
/* The loader leaves the placement in main zero page for the kernel: the
 * VFS bank, the tmpfs bank and the live bulk-copy bank, which a Bank-58
 * call swaps to the tmpfs bank for its duration (A2-1108).  A missing
 * tmpfs is A2K_TMPFS_NONE, NOT 0: the bulk copy tests the tmpfs bank with
 * `cpx $53`, and X=0/2/4/6 are the P1 vector indices -- a 0 there made a
 * COPYIN upcall jump into bank 0 (A2-1119/A2-1122). */
#define A2K_ZP_VFS    0x54
#define A2K_ZP_TMPFS  0x53
#define A2K_ZP_CUR    0x52
#define A2K_ZP_KEXT   0x55
#define A2K_TMPFS_NONE 0xFF /* no tmpfs: no real bank number, no P1 index */
#define A2K_KEXT_NONE  0xFF /* no dedicated kernel bank below 9 banks */
/* The placement itself: the VFS is the top bank, the tmpfs two below it
 * (or none below A2K_TMPFS_BANKS), and the main segments park in banks-2.
 * Every image parks from $0800 (A2-2094): the $0200-$07FF text window must
 * never receive parked kernel bytes.  On one bank the parking bank 0 IS the
 * text page bank (A2-1218); on 4+ banks the parked bytes still landed in
 * the window a write-snooping card mirrors to the text page (A2-2086).
 * Keep these the only copy of the arithmetic. */
#define A2K_VFS_BANK(banks)   ((u8)((banks) - 1))
#define A2K_TMPFS_BANK(banks) ((banks) >= A2K_TMPFS_BANKS ? (u8)((banks) - 3) : A2K_TMPFS_NONE)
#define A2K_KEXT_BANK(banks)  ((banks) >= A2K_KEXT_MIN_BANKS ? (u8)((banks) - 4) : A2K_KEXT_NONE)
#define A2K_PARK_BANK(banks)  ((u8)((banks) == 1 ? 0 : (banks) - 2))
#define A2K_STAGE_LO(banks)   ((u16)0x0800)  /* always above the text window */
#define A2K_AUX_VFS     1   /* version 3 aux bank byte: the VFS */
#define A2K_AUX_TMPFS   2   /* version 3 aux bank byte: the tmpfs */
#define A2K_AUX_KEXT    3   /* version 4 aux bank byte: dedicated kernel bank */
#define A2K_MAXSEG    12    /* 10 used by the direct image; headroom */
#define A2K_SEGS      16
#define A2K_SEGSIZE   8
#define A2K_MAIN      0
#define A2K_AUX       1
#define A2K_LC1       2
#define A2K_MAIN_LO   0x0800    /* below: stack, boot-info, screen */
#define A2K_AUX_LO    0x0200
#define A2K_LC_LO     0xD000    /* Apple bank 1 window ($C08B) */
#define A2K_LC_HI     0xE000
#define A2K_HI        0xC000

/* Where a2boot leaves the list of moves for the page-1 stub. */
#define MOVES_ADDR    0x0180

/* Stage 2 starts with 'A' '2' 'S' '2' and is entered four bytes in. */
#define STAGE2_ADDR   0x0C00
#define STAGE2_MAX    0x2200    /* bytes of image: 17 sectors */

#endif
