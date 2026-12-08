/* bank59.ld -- freestanding llvm-mos link script for the resident Bank-59 VFS
 * image (A2-555; fixed ABI page A2-561; A2-577 adds the A2-568 page-1 code
 * template at $0208).
 *
 * Aux Bank 59, ALTZP=0, gives $0200-$BFFF (48,640 B). Layout:
 *   $0200           pinned entry vector (.bank59_entry -> bank59_entry, 3 B jmp)
 *   $0208-$0237     A2-568: page-1 code template (.bank59_p1tpl, 48 B),
 *                   copied to Main $0148 at boot by vfs_p1_install
 *   $0238..$B7CF    contiguous .text / .rodata / .data / .bss / .noinit
 *   $B7D0-$B7EF     fixed ABI page: 32 B bank59_zp_save ($00-$1F save area)
 *   $B7F0-$B7FF     fixed ABI page: 16 B bank59_mbox (copy of Main $BF10-$BF1F)
 *   $B800-$BFFF     2 KiB C software stack (grows down from __stack = $C000)
 * The ABI page addresses are constant across .text growth so the separately
 * assembled ca65 trampoline can hard-code them (os/maux/vfs/bank59_abi.inc).
 * Zero page $00-$1F (rc0..rc31) stays in Main RAM.
 */
__rc0 = 0x00;
INCLUDE imag-regs.ld
ASSERT(__rc31 == 0x1f, "Inconsistent zero page map.")

MEMORY {
    zp : ORIGIN = 0x60, LENGTH = 0x9f
    ram (rw) : ORIGIN = 0x0200, LENGTH = 0xb5d0   /* $0200-$B7CF */
    abi (rw) : ORIGIN = 0xb7d0, LENGTH = 0x0030   /* $B7D0-$B7FF */
}
REGION_ALIAS("c_readonly", ram)
REGION_ALIAS("c_writeable", ram)

SECTIONS {
    .bank59_entry : { KEEP(*(.bank59_entry)) } >ram
    .bank59_p1tpl 0x0208 : { KEEP(*(.bank59_p1tpl)) } >ram   /* A2-568/A2-577 */
    INCLUDE zp.ld
    INCLUDE text.ld
    INCLUDE rodata.ld
    INCLUDE data.ld
    INCLUDE bss.ld
    INCLUDE noinit.ld
    /* Fixed ABI page (explicit addresses, NOLOAD: never zeroed by C). */
    .bank59_zpsave 0xb7d0 (NOLOAD) : { KEEP(*(.bank59_zpsave)) } >abi
    .bank59_mbox   0xb7f0 (NOLOAD) : { KEEP(*(.bank59_mbox)) } >abi
}

/* Resident image end; must stay strictly below the ABI page at $B7D0. */
__bank59_end = ADDR(.noinit) + SIZEOF(.noinit);
ASSERT(__bank59_end <= 0xb7d0, "Bank-59 image overruns the fixed ABI page at $B7D0")

/* 2 KiB C software stack at $B800-$BFFF; __stack is the initial top SP. */
__stack = 0xc000;
ASSERT(ADDR(.bank59_p1tpl) == 0x0208, "page-1 template must sit at $0208")
ASSERT(SIZEOF(.bank59_p1tpl) == 48, "page-1 template must be 48 bytes")
