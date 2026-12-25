/* b59.ld -- the VFS bank of the ProDOS-free kernel (A2-882). The pinned
 * bank59.ld with the fixed page and stack moved up: nothing outside the image
 * refers to them here, and the file layer needs the room.
 *   $0200        entry; $0208-$023F page-1 code template
 *   $0240-$BCAF  text, rodata, data, bss (free headroom ends at $BCB0)
 *   $BCB0-$BCDF  zero-page save area, mailbox (A2-3676: relocated from
 *                $BBD0-$BBFF into the 224 B below the 800 B stack floor)
 *   $BCE0-$BFFF  gated C software stack (top $C000; 800 B gate, 1 KiB top)
 */
__rc0 = 0x00;
INCLUDE imag-regs.ld
ASSERT(__rc31 == 0x1f, "Inconsistent zero page map.")

MEMORY {
    zp : ORIGIN = 0xa0, LENGTH = 0x30   /* $A0-$CF: outside SmartPort's $60-$9F clobber zone (A2-1029) and below kernel high ZP $D0-$FF (A2-3646) */
    ram (rw) : ORIGIN = 0x0200, LENGTH = 0xbab0   /* $0200-$BCAF */
    abi (rw) : ORIGIN = 0xbcb0, LENGTH = 0x0030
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
    /* A2-3648/A2-3649/A2-3660: no-storage aliases into pdos.c's static pools
       for minix_rw.c (direct-vfs patch 0022). The ASSERTs below fail the link
       if the pdos.c .bss layout drifts away from these offsets. A2-3660's
       alias-invalidation text (+39 B plain / +3 B tmpfs) is offset by the
       per-variant b59asm .bss pad (32/68 B); B59_ALIAS_DELTA is 39 plain and
       3 tmpfs, keeping both pools at their existing addresses. */
    pd_resolved_ram = __bss_start + 0x994 - B59_ALIAS_DELTA;
    pd_scratch = __bss_start + 0xa08 - B59_ALIAS_DELTA;
    ASSERT(pd_resolved_ram == pd + 0x92b,
           "pd_resolved_ram offset must match pdos resolved[] (pd+0x92b)")
    ASSERT(pd_scratch == pd + 0x99f,
           "pd_scratch offset must match pdos scratch (pd+0x99f)")
    INCLUDE noinit.ld
    .bank59_zpsave 0xbcb0 (NOLOAD) : { KEEP(*(.bank59_zpsave)) } >abi
    .bank59_mbox   0xbcd0 (NOLOAD) : { KEEP(*(.bank59_mbox)) } >abi
}

__bank59_end = ADDR(.noinit) + SIZEOF(.noinit);
ASSERT(__bank59_end <= 0xbcb0, "bank-59 image overruns the fixed page at $BCB0")
ASSERT(ADDR(.zp.bss) + SIZEOF(.zp.bss) <= 0xd0,
       "bank-59 .zp.bss must stay below kernel high ZP $D0-$FF")
__stack = 0xc000;
/* A2-3676: the fixed ABI page lives above the image limit and below the
   800 B gate floor (check-b59-stack.py), leaving the same 800 B stack
   window ($BCE0-$BFFF) the gate guarantees. */
ASSERT((0xc000 - 800) >= ADDR(.bank59_mbox) + SIZEOF(.bank59_mbox),
       "bank-59 fixed ABI page overlaps the 800 B soft-stack floor")
ASSERT(ADDR(.bank59_p1tpl) == 0x0208, "page-1 template must sit at $0208")
ASSERT(SIZEOF(.bank59_p1tpl) == 56, "page-1 template must be 56 bytes")
OUTPUT_FORMAT { TRIM(ram) }
