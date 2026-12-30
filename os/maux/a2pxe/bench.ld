/* a2bench's resident part (A2-944): linked at BN_BASE (a2bench.h), copied there by the stub at
 * $4000 that a2pxe enters. Image, bss and two soft stacks (one for the main loop, one for a
 * reset) must end at $BEFF. The C registers are at $60-$7F, its zero page at $80-$9F. */
__rc0 = 0x60;
INCLUDE imag-regs.ld
ASSERT(__rc31 == 0x7f, "unexpected zero page map")

MEMORY {
    zp : ORIGIN = 0x80, LENGTH = 0x20
    ram (rw) : ORIGIN = 0x8000, LENGTH = 0x3F00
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
__stack = __bss_end + 0x130;                       /* main soft stack (was $180; A2-2368 gave $50 of the
                                                    * reservation to the Slot-6 probe, which overflowed
                                                    * the assert by $3A) */
__reset_stack = __stack + 0x80;                    /* a reset's, on top of it */
ASSERT(__reset_stack <= 0xBF00, "a2bench's resident part reaches the ProDOS global page")
OUTPUT_FORMAT { TRIM(ram) }
