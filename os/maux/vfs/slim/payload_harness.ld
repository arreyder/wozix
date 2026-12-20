__rc0 = 0x00;
INCLUDE imag-regs.ld
ASSERT(__rc31 == 0x1f, "Inconsistent zero page map.")

MEMORY {
    zp : ORIGIN = 0x60, LENGTH = 0x9f
    ram (rw) : ORIGIN = 0x1400, LENGTH = 0x2C00   /* harness code/BSS, $1400-$3FFF;
                                                   $0800-$13FF stays clear for the
                                                   kernel SP bounce ($0800) and the
                                                   fake spblk driver + cells
                                                   (A2-1159 production proof) */
    slot : ORIGIN = 0xc800, LENGTH = 0x200        /* fetch-safe during RAMRD windows */
}
REGION_ALIAS("c_readonly", ram)
REGION_ALIAS("c_writeable", ram)

ENTRY(main)
SECTIONS {
    .slotcode : { *(.slotcode) } >slot
    INCLUDE zp.ld
    INCLUDE text.ld
    INCLUDE rodata.ld
    INCLUDE data.ld
    INCLUDE bss.ld
    INCLUDE noinit.ld
}

__stack = 0xa000;
