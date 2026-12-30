/* slim.ld -- freestanding llvm-mos link script for the slim-VFS size
 * harness (A2-1113). Same fragment pattern as ../bank59.ld, placed at
 * the Wozix-128 process LOAD_BASE $0800 with the C stack top at $C000.
 * Size-measurement only: no entry vector, no ABI page. */
__rc0 = 0x00;
INCLUDE imag-regs.ld
ASSERT(__rc31 == 0x1f, "Inconsistent zero page map.")

MEMORY {
    zp : ORIGIN = 0x60, LENGTH = 0x9f
    ram (rw) : ORIGIN = 0xe000, LENGTH = 0x1ff0   /* $E000-$FFF0 LC hi */
    slot : ORIGIN = 0xc800, LENGTH = 0x200    /* slot-space copy window */
    mainbuf : ORIGIN = 0x4000, LENGTH = 0x2300 /* main-RAM bounce/args window */
}
REGION_ALIAS("c_readonly", ram)
REGION_ALIAS("c_writeable", ram)

ENTRY(main)
SECTIONS {
    .wzcopy : { *(.wzcopy) } >slot
    .wzsmc : { *(.wzsmc) } >mainbuf
    .wzbuf : { *(.wzbuf) } >mainbuf
    .wzargs : { *(.wzargs) } >mainbuf
    INCLUDE zp.ld
    INCLUDE text.ld
    INCLUDE rodata.ld
    INCLUDE data.ld
    INCLUDE bss.ld
    INCLUDE noinit.ld
}

__stack = 0xc000;
