/* b59.ld -- the VFS bank of the ProDOS-free kernel (A2-882). The pinned
 * bank59.ld with the fixed page and stack moved up: nothing outside the image
 * refers to them here, and the file layer needs the room.
 *   $0200        entry; $0208-$023F page-1 code template
 *   $0240-$BBCF  text, rodata, data, bss
 *   $BBD0-$BBFF  zero-page save area, mailbox
 *   $BC00-$BFFF  C software stack (1 KiB)
 */
__rc0 = 0x00;
INCLUDE imag-regs.ld
ASSERT(__rc31 == 0x1f, "Inconsistent zero page map.")

MEMORY {
    zp : ORIGIN = 0xa0, LENGTH = 0x30   /* $A0-$CF: outside SmartPort's $60-$9F clobber zone (A2-1029) and below kernel high ZP $D0-$FF (A2-3646) */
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
    /* A2-3648: no-storage aliases into pdos.c's static pools for minix_rw.c
       (direct-vfs patch 0022). The offsets are pinned by
       scripts/check-banked-kernel-abi.py against pdos.c's layout. */
    pd_resolved_ram = __bss_start + 0x968;
    pd_scratch = __bss_start + 0x9dc;
    INCLUDE noinit.ld
    .bank59_zpsave 0xbbd0 (NOLOAD) : { KEEP(*(.bank59_zpsave)) } >abi
    .bank59_mbox   0xbbf0 (NOLOAD) : { KEEP(*(.bank59_mbox)) } >abi
}

__bank59_end = ADDR(.noinit) + SIZEOF(.noinit);
ASSERT(__bank59_end <= 0xbbd0, "bank-59 image overruns the fixed page at $BBD0")
ASSERT(ADDR(.zp.bss) + SIZEOF(.zp.bss) <= 0xd0,
       "bank-59 .zp.bss must stay below kernel high ZP $D0-$FF")
__stack = 0xc000;
ASSERT(ADDR(.bank59_p1tpl) == 0x0208, "page-1 template must sit at $0208")
ASSERT(SIZEOF(.bank59_p1tpl) == 56, "page-1 template must be 56 bytes")
OUTPUT_FORMAT { TRIM(ram) }
