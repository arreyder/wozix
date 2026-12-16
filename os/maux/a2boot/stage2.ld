/* a2boot stage 2 (A2-878): up to 8 KiB of image at $0C00, its bss above,
 * the soft stack down from $3000. The kernel may overwrite all of it: its
 * main segments wait in aux memory until the page-1 stub moves them. The C
 * registers are at $60-$7F and its zero page at $80-$9F, clear of the
 * monitor's and the block firmware's. */
__rc0 = 0x60;
INCLUDE imag-regs.ld
ASSERT(__rc31 == 0x7f, "unexpected zero page map")

MEMORY {
    zp : ORIGIN = 0x80, LENGTH = 0x20
    ram (rw) : ORIGIN = 0x0C00, LENGTH = 0x2400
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
__stack = 0x3000;
__bss_end = ADDR(.bss) + SIZEOF(.bss);
/* The file cap is exact: 17 sectors * 512 = 8704 B = 8.5 KiB above the
 * $0C00 image base (STAGE2_MAX), which a2boot_image.py also enforces.
 * A2-1155 aligns this assert with that cap (was $2D00 = 8.25 KiB). */
ASSERT(ADDR(.data) + SIZEOF(.data) <= 0x2E00, "a2boot stage 2 exceeds 8.5 KiB")
ASSERT(__bss_end <= 0x2F00, "a2boot stage 2 leaves no room for its stack")
OUTPUT_FORMAT { TRIM(ram) }
