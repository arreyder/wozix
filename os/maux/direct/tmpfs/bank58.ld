__rc0 = 0;
INCLUDE imag-regs.ld
MEMORY {
    ram (rw) : ORIGIN = 0x0200, LENGTH = 0xba00
    zp (rw) : ORIGIN = 0x60, LENGTH = 0x9f
}
REGION_ALIAS("c_readonly", ram)
REGION_ALIAS("c_writeable", ram)
SECTIONS {
    .entry : { KEEP(*(.entry)) } >ram
    INCLUDE zp.ld
    INCLUDE text.ld
    INCLUDE rodata.ld
    INCLUDE data.ld
    INCLUDE bss.ld
    INCLUDE noinit.ld
}
__stack = 0xc000;
OUTPUT_FORMAT { TRIM(ram) }
__file_pages = ALIGN(ADDR(.noinit) + SIZEOF(.noinit), 256);
ASSERT(__file_pages < 0xbc00, "no file storage below the backend stack")
