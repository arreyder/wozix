/* cogs6 (A2-2368): a payload for a2pxe at $4000 (a2pxed's default load address), entered by
 * BC_CHAIN kind 2. Its bss and soft stack follow the image; nothing here goes past $7FFF, so
 * the $8000 resident window (a2bench) is untouched. The C registers are at $60-$7F, its zero
 * page at $80-$9F. */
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
__stack = (__bss_end + 0x2FF) & ~0xFF;              /* a page of soft stack above the bss */
ASSERT(__stack <= 0x8000, "cogs6 reaches the resident window at $8000")
OUTPUT_FORMAT { TRIM(ram) }
