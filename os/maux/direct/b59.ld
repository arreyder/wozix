/* b59.ld -- the VFS bank of the ProDOS-free kernel (A2-882). The pinned
 * bank59.ld with the fixed page and stack moved up: nothing outside the image
 * refers to them here, and the file layer needs the room.
 *   $0200        entry; $0208-$0237 page-1 code template
 *   $0238-$BBCF  text, rodata, data, bss
 *   $BBD0-$BBFF  zero-page save area, mailbox
 *   $BC00-$BFFF  C software stack (1 KiB)
 */
__rc0 = 0x00;
INCLUDE imag-regs.ld
ASSERT(__rc31 == 0x1f, "Inconsistent zero page map.")

MEMORY {
    zp : ORIGIN = 0x60, LENGTH = 0x9f
    ram (rw) : ORIGIN = 0x0200, LENGTH = 0xb9d0   /* $0200-$BBCF */
    abi (rw) : ORIGIN = 0xbbd0, LENGTH = 0x0030
}
REGION_ALIAS("c_readonly", ram)
REGION_ALIAS("c_writeable", ram)

SECTIONS {
    .bank59_entry : { KEEP(*(.bank59_entry)) } >ram
    .bank59_p1tpl 0x0208 : { KEEP(*(.bank59_p1tpl)) } >ram
    INCLUDE zp.ld
    INCLUDE text.ld
    INCLUDE rodata.ld
    INCLUDE data.ld
    INCLUDE bss.ld
    INCLUDE noinit.ld
    .bank59_zpsave 0xbbd0 (NOLOAD) : { KEEP(*(.bank59_zpsave)) } >abi
    .bank59_mbox   0xbbf0 (NOLOAD) : { KEEP(*(.bank59_mbox)) } >abi
}

__bank59_end = ADDR(.noinit) + SIZEOF(.noinit);
ASSERT(__bank59_end <= 0xbbd0, "bank-59 image overruns the fixed page at $BBD0")
__stack = 0xc000;
ASSERT(ADDR(.bank59_p1tpl) == 0x0208, "page-1 template must sit at $0208")
ASSERT(SIZEOF(.bank59_p1tpl) == 48, "page-1 template must be 48 bytes")
OUTPUT_FORMAT { TRIM(ram) }
