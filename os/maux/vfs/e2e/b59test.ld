/* b59test.ld -- A2-568 test-only Bank-59 handler image at $0200 (raw).
 * Same pinned layout as the proposed bank59.ld: $0200 entry vector,
 * $0208 page-1 code template (48 B), then code. */
MEMORY {
    ram (rwx) : ORIGIN = 0x0200, LENGTH = 0xb5d0   /* $0200-$B7CF */
}
SECTIONS {
    .b59entry : { KEEP(*(.b59entry)) } >ram
    .bank59_p1tpl 0x0208 : { KEEP(*(.bank59_p1tpl)) } >ram
    .text     : { *(.text*) } >ram
    .rodata   : { *(.rodata*) } >ram
}
OUTPUT_FORMAT { TRIM(ram) }
