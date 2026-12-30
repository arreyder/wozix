/* the A2PXE test payload: at $4000 (a2pxed's default load address), start first */
__rc0 = 0x60;
INCLUDE imag-regs.ld
MEMORY { ram (rwx) : ORIGIN = 0x4000, LENGTH = 0x1000 }
SECTIONS {
    .text : { KEEP(*(.text.start)) *(.text*) *(.rodata*) *(.data*) } >ram
}
ENTRY(start)
OUTPUT_FORMAT { TRIM(ram) }
