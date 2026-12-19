/* The A2PXE loader (A2-935), in the place of a2boot's stage 2: up to 8 KiB of image at $0C00
 * (stage 1 reads at most 16 sectors), its bss above, the soft stack down from $3000. The
 * loader owns $0800-$2FFF (the CRC-32 table is at $0800, where stage 1 was); a payload loads from $3000 up (PX_LOAD_MIN). The C registers are at
 * $60-$7F and its zero page at $80-$9F, clear of the monitor's. */
__rc0 = 0x60;
INCLUDE imag-regs.ld
ASSERT(__rc31 == 0x7f, "unexpected zero page map")

MEMORY {
    zp : ORIGIN = 0x80, LENGTH = 0x20
    ram (rw) : ORIGIN = 0x0C00, LENGTH = 0x2400
    tbl (rw) : ORIGIN = 0x0800, LENGTH = 0x0400  /* where stage 1 was: the CRC-32 table */
}
REGION_ALIAS("c_readonly", ram)
REGION_ALIAS("c_writeable", ram)

SECTIONS {
    .header : { KEEP(*(.header)) } >ram
    INCLUDE zp.ld
    INCLUDE text.ld
    INCLUDE rodata.ld
    INCLUDE data.ld
    .tbl (NOLOAD) : { *(.bss.crc32tbl) } >tbl
    INCLUDE bss.ld
    INCLUDE noinit.ld
}
__stack = 0x3000;
__bss_end = ADDR(.bss) + SIZEOF(.bss);
ASSERT(ADDR(.data) + SIZEOF(.data) <= 0x2C00, "the A2PXE loader exceeds 8 KiB: stage 1 reads at most 16 sectors")
ASSERT(__bss_end <= 0x2F00, "the A2PXE loader leaves no room for its stack")
OUTPUT_FORMAT { TRIM(ram) }
