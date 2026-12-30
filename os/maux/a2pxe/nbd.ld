/* a2nbd (A2-938): a payload for a2pxe, at $4000 (a2pxed's default load address). Its bss and two
 * soft stacks (one for its own C code, one for the entries a caller outside it uses) follow the
 * image; the self-test leaves what it reads from $8000 up (a2nbd.h), so nothing here goes
 * past $7FFF. The C registers are at $60-$7F, its zero page at $80-$9F. */
__rc0 = 0x60;
INCLUDE imag-regs.ld
ASSERT(__rc31 == 0x7f, "unexpected zero page map")

MEMORY {
    zp : ORIGIN = 0x80, LENGTH = 0x20
    ram (rw) : ORIGIN = 0x4000, LENGTH = 0x4000
}
REGION_ALIAS("c_readonly", ram)
REGION_ALIAS("c_writeable", ram)

SECTIONS {
    .header : { KEEP(*(.header)) } >ram
    INCLUDE zp.ld
    INCLUDE text.ld
    INCLUDE rodata.ld
    INCLUDE data.ld
    INCLUDE bss.ld
    INCLUDE noinit.ld
}
__bss_end = ADDR(.bss) + SIZEOF(.bss);
__stack = (__bss_end + 0x2FF) & ~0xFF;              /* a page of soft stack above the bss ... */
__shim_stack = __stack + 0x200;                     /* ... and another above it */
ASSERT(__shim_stack <= 0x8000, "a2nbd reaches the self-test's buffers at $8000")
OUTPUT_FORMAT { TRIM(ram) }
