/* slim.ld -- freestanding llvm-mos link script for the slim-VFS size
 * harness (A2-1113). Same fragment pattern as ../bank59.ld, placed at
 * the Wozix-128 process LOAD_BASE $0800 with the C stack top at $C000.
 * Size-measurement only: no entry vector, no ABI page. */
__rc0 = 0x00;
INCLUDE imag-regs.ld
ASSERT(__rc31 == 0x1f, "Inconsistent zero page map.")

MEMORY {
    zp : ORIGIN = 0x60, LENGTH = 0x9f
    ram (rw) : ORIGIN = 0x0800, LENGTH = 0xb800   /* $0800-$BFFF */
}
REGION_ALIAS("c_readonly", ram)
REGION_ALIAS("c_writeable", ram)

ENTRY(main)
SECTIONS {
    INCLUDE zp.ld
    INCLUDE text.ld
    INCLUDE rodata.ld
    INCLUDE data.ld
    INCLUDE bss.ld
    INCLUDE noinit.ld
    .wzcopy : { *(.wzcopy) } >ram
    .wzsmc : { *(.wzsmc) } >ram
}

__stack = 0xc000;
