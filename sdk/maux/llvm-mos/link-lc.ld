/* LLVM-MOS link script with Language Card code overlay ($D000-$FEFF) for
 * large maux 1.0 processes (e.g. msh, awk).
 *
 * Cold load places .lc.text/.lc.rodata at the tail of the flat BIN image in
 * `ram` (below $BE00 so maux's 256-byte spawn-zero page BC_ZPAGE stays below
 * $BF00). crt0-lc.S (.init.020) copies .lc into process LC RAM ($D000-$FEFF,
 * LCBANK2_RAM $C08B) once per bank and stamps __maux_lc_done = $5A.
 *
 * .bss, .maux_datasave and heap then overlay the low copy of .lc in `ram`,
 * reclaiming up to 12,032 bytes of $0800-$BEFF for heap! */
__rc0 = 0x00;
INCLUDE imag-regs.ld
ASSERT(__rc31 == 0x1f, "Inconsistent zero page map.")

MEMORY {
    zp       : ORIGIN = 0x60,   LENGTH = 0x9f
    ram (rw) : ORIGIN = 0x0800, LENGTH = 0xb600   /* $0800-$BDFF: leaves $BE00-$BEFF for BC_ZPAGE */
    lc  (rx) : ORIGIN = 0xd000, LENGTH = 0x2f00   /* $D000-$FEFF: 12,032 B process LC RAM */
}
REGION_ALIAS("c_readonly", ram)
REGION_ALIAS("c_writeable", ram)

SECTIONS {
    .maux_entry : { KEEP(*(.maux_entry)) } >ram
    INCLUDE zp.ld
    INCLUDE text.ld
    INCLUDE rodata.ld
    INCLUDE data.ld

    /* Cold-load image of LC section is appended immediately after .data by
     * OUTPUT_FORMAT { TRIM(ram) TRIM(lc) }, so its ProDOS load address in
     * `ram` is __maux_lc_lma = ADDR(.data) + SIZEOF(.data). */
    PROVIDE(__maux_lc_build_id = 0);
    __maux_lc_lma = ABSOLUTE(.);
    .lc 0xd000 : {
        __maux_lc_vma = ABSOLUTE(.);
        KEEP(*(.lc.sig))
        *(.lc .lc.*)
        __maux_lc_vma_end = ABSOLUTE(.);
    } >lc
    __maux_lc_size = SIZEOF(.lc);
    __maux_file_end = __maux_lc_lma + __maux_lc_size;
    ASSERT(__maux_file_end <= 0xbe00, "maux BIN image + LC payload exceeds $BE00")

    /* Runtime .bss / .maux_datasave / .noinit overlay the low copy of .lc! */
    . = __maux_lc_lma;
    .bss (NOLOAD) : {
        __bss_start = ABSOLUTE(.);
        *(.bss .bss.* COMMON)
        __bss_end = ABSOLUTE(.);
    } >ram
    __bss_size = SIZEOF(.bss);

    .maux_datasave (NOLOAD) : {
        __maux_datasave = ABSOLUTE(.);
        . += SIZEOF(.data);
    } >ram

    .noinit (NOLOAD) : {
        *(.noinit .noinit.*)
        __heap_start = ABSOLUTE(.);
    } >ram
}
__maux_data = ADDR(.data);
/* Ensure .maux_datasave cannot overlap the 256-byte BC_ZPAGE at __maux_file_end. */
ASSERT(__maux_datasave + SIZEOF(.data) <= __maux_file_end || __maux_datasave >= __maux_file_end + 256,
       "maux .data save area overlaps spawn-zeroed page")
ASSERT(ADDR(.maux_entry) == 0x0800, "maux entry must be $0800")

__stack = 0xbf00;
__heap_default_limit = __stack - 0x800 - __heap_start;
OUTPUT_FORMAT {
    TRIM(ram)
    TRIM(lc)
}
