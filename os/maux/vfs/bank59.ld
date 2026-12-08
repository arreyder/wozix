/* bank59.ld -- freestanding llvm-mos link script for the resident Bank-59 VFS
 * image (A2-555, per docs/architecture/minix-v2-phase4-cutover-abi.md).
 *
 * Aux Bank 59, ALTZP=0, gives $0200-$BFFF (48,640 B). Layout:
 *   $0200          pinned entry vector (.bank59_entry -> bank59_entry)
 *   $0202..        contiguous .text / .rodata / .data / .bss
 *   $B800-$BFFF    2 KiB C software stack (grows down from __stack)
 * Zero page $00-$1F (llvm-mos imaginary registers rc0..rc31) stays in Main RAM
 * and is saved/restored by the ca65 trampoline; this image uses no ZP data
 * ($60-$FE reserved for it should that ever change).
 */
__rc0 = 0x00;
INCLUDE imag-regs.ld
ASSERT(__rc31 == 0x1f, "Inconsistent zero page map.")

MEMORY {
    zp : ORIGIN = 0x60, LENGTH = 0x9f
    ram (rw) : ORIGIN = 0x0200, LENGTH = 0xb600   /* $0200-$B7FF */
}
REGION_ALIAS("c_readonly", ram)
REGION_ALIAS("c_writeable", ram)

SECTIONS {
    .bank59_entry : { KEEP(*(.bank59_entry)) } >ram
    INCLUDE zp.ld
    INCLUDE text.ld
    INCLUDE rodata.ld
    INCLUDE data.ld
    INCLUDE bss.ld
    INCLUDE noinit.ld
}

/* Resident image end; must stay strictly below the stack at $B800. */
__bank59_end = ADDR(.noinit) + SIZEOF(.noinit);
ASSERT(__bank59_end <= 0xb800, "Bank-59 image overruns the 2 KiB stack at $B800")

/* 2 KiB C software stack at $B800-$BFFF; __stack is the initial top SP. */
__stack = 0xc000;
