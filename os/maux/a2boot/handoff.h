/* handoff.h -- A2-1294: the `bye -u N` chain-boot handoff.
 *
 * `bye -u N` chain-boots the card into SmartPort unit N: the direct
 * kernel's K_BYE_CHAIN (src/kernel/byeunit.s, applied by
 * os/maux/direct/kernel/0036-A2-1294-bye-unit-chainboot.patch) reads
 * block 0 of unit N into $0800 through the card's own SmartPort dispatch
 * and enters the boot block at $0801, as the card ROM would -- but it
 * first leaves the requested unit here, in main RAM page 3, outside the
 * boot-info block ($0300-$0363) the ROM, ProDOS and the kernel use.
 *
 * stage 1 (stage1.S) is the only consumer: at entry it checks the two
 * magic bytes and a unit in 1..BYE_HANDOFF_MAX, uses the unit for every
 * read of that boot and records it in BI_UNIT (so stage 2 and the
 * kernel's root mount follow it), then clears the magic. A Ctrl-Reset
 * after the chain boot therefore falls back to unit 1: the card ROM
 * always loads block 0 of unit 1 and stage 1 finds no signature.
 *
 * The magic is written ONLY after the READ_BLOCK succeeded, immediately
 * before the jump to $0801, so a failed read never leaves a stale
 * request behind.
 *
 * The kernel side writes the same three bytes; its source is Merlin32
 * (a patch to the maux tree) and cannot include this file, so
 * scripts/check-bye-unit.py asserts that the applied byeunit.s carries
 * the same values as this header. */
#ifndef A2BOOT_HANDOFF_H
#define A2BOOT_HANDOFF_H

#define BYE_HANDOFF       0x03E0    /* magic0, magic1, unit */
#define BYE_HANDOFF_M0    0x42      /* 'B' */
#define BYE_HANDOFF_M1    0x59      /* 'Y' */
#define BYE_HANDOFF_UNIT  0x03E2  /* BYE_HANDOFF + 2, spelled out so
                                     * the assembler sees an address, not
                                     * an indirect operand */
#define BYE_HANDOFF_MAX   8         /* units 1..8 */

#endif
