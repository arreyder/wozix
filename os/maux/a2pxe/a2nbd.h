/* a2nbd.h -- A2-938: what a2nbd.bin offers to whatever runs after it, and what the tests check.
 *
 * a2nbd.bin is a payload for a2pxe.po (tools/a2pxed.py serves it as the default payload; it
 * is linked at $4000, a2pxed's default load address). It reads 512-byte blocks of a disk
 * image from a2pxed (--blockdev FILE) over the Uthernet II's UDP socket a2pxe left open, and
 * boots from them: it does what a2boot's stage 1 does (reads block 0, finds the sectors of
 * stage 2 in its S2@ table, loads them to $0C00, enters $0C04 with X = slot * 16), except that
 * a2boot's stage 2 is told that the SmartPort is a2nbd's: BI_SP_ENTRY (and BI_BLK_ENTRY) point
 * at the entries below, so stage 2 reads the kernel from the network.
 *
 *     NBD_BASE + 0   jmp start      where a2pxe enters, X = slot * 16 (not for callers)
 *     NBD_BASE + 3   SmartPort      JSR here; .byte cmd; .word list. ReadBlock (1) and Status
 *                                   (0, code 0: status byte $B4, 3 bytes of blocks) for unit 1.
 *                                   Errors as firmware gives them: $01 bad command, $04 bad
 *                                   parameter count, $11 bad unit, $21 bad status code, $27
 *                                   I/O error, $28 no device, $2B write protected (Write), $2D
 *                                   bad block. Carry set on error, A = the code. It saves and
 *                                   restores $60-$9F, uses its own stack, keeps interrupts as
 *                                   they are and needs main memory selected (RAMRD/RAMWRT off).
 *     NBD_BASE + 6   ProDOS block   JSR here with $42 = command (0 status, 1 read), $43 = unit
 *                                   (any), $44/$45 = buffer, $46/$47 = block. A = 0 and carry
 *                                   clear, or A = error and carry set ($27 I/O, $28 no device,
 *                                   $2B write, $2D bad block, $01 bad call). Status: X, Y = the
 *                                   block count (at most 65535).
 */
#ifndef A2NBD_H
#define A2NBD_H

#define NBD_BASE        0x4000
#define NBD_SP_ENTRY    (NBD_BASE + 3)
#define NBD_PD_ENTRY    (NBD_BASE + 6)

/* where the self-test (key T) leaves what it read, for a harness to compare with the image */
#define NBD_TEST_SEQ    0x8000  /* blocks 0..15 */
#define NBD_TEST_RND    0xA000  /* 13 blocks: block(i) from the xorshift16 sequence below */
#define NBD_TEST_NSEQ   16
#define NBD_TEST_NRND   13
#define NBD_TEST_SEED   0xACE1u /* x ^= x << 7; x ^= x >> 9; x ^= x << 8 (16 bits); block = x,
                                 * less nblocks as often as it takes to be below it */
#define NBD_TEST_ABI    0xBE00  /* a block read through the SmartPort entry */
#define NBD_TEST_ABI2   0xBC00  /* and through the ProDOS entry */

#endif
