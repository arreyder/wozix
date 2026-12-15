/* A2-1074: the a2emu65 rig is one flat image at $6000 -- the core is all
 * code and read-only data, so .text and .rodata are nearly the whole
 * program.  TRIM emits the region's used part, which is what --load
 * wants; _start is placed first so the image's first byte is the entry
 * point.  The imaginary registers are the LLVM-MOS ABI's zero page
 * (apps/maux/chime_core.h has no static data, but a C function needs
 * them); the software stack is the standard llvm-mos apple2 one.
 */
__rc0 = 0x00;
INCLUDE imag-regs.ld
ASSERT(__rc31 == 0x1f, "Inconsistent zero page map.")

MEMORY {
    zp (rw) : ORIGIN = 0x60, LENGTH = 0x9f
    ram (rwx) : ORIGIN = 0x6000, LENGTH = 0x2000
}
ENTRY(_start)
SECTIONS {
    .text : {
        *(.text.start)
        *(.text*)
        *(.rodata*)
    } >ram
    .data : { *(.data*) } >ram
    .bss (NOLOAD) : { *(.bss*) *(.noinit*) } >ram
    .zp (NOLOAD) : { *(.zp*) } >zp
}
__stack = 0x7f00;
ASSERT(_start == 0x6000, "the rig must start at the image's first byte")
OUTPUT_FORMAT { TRIM(ram) }
