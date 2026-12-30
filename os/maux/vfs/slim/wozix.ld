/* wozix.ld -- Wozix-128 segment placement link (A2-1120).
 *
 * Places the RO slim VFS + swap128 + glue into the Phase-0 segments with
 * hard per-segment caps (region LENGTH overflow fails the link):
 *   flat   $A9E8  1713 B  flat-kernel headroom above the 512 B floor
 *   kseg   $DC00  1147 B  KSEG free (real window $D400 LC bank 2; origin
 *                         shifted here only so lld sees distinct regions)
 *   bank1  $D000  2777 B  LC Bank-1 island spare (no-MMIO functions only)
 *   arena  $E200  7424 B  LC-high driver arena (glue + state live here)
 * Caps are the A2-1107 floor-respecting free spaces (sum 13,061 B =
 * 13,081 B budget minus the 20 B COPYIN tail). Function assignment was
 * packed against measured per-function section sizes (see A2-1120
 * report); unmatched input sections fall through to the arena.
 * Bank discipline the placement respects: bank1-resident code never
 * calls kseg-resident code directly (kseg's only entry is the flat
 * KSEG_CALL-style trampoline wz_kseg_store_trampoline); glue with
 * softswitch MMIO lives in the arena (LC-high, fetch-safe under RAMRD).
 */
__rc0 = 0x00;
INCLUDE imag-regs.ld
ASSERT(__rc31 == 0x1f, "Inconsistent zero page map.")

MEMORY {
    zp    : ORIGIN = 0x60,   LENGTH = 0x9f
    flat  : ORIGIN = 0xa9e8, LENGTH = 1713
    bank1 : ORIGIN = 0xd000, LENGTH = 2777
    kseg  : ORIGIN = 0xdc00, LENGTH = 1147
    arena : ORIGIN = 0xe200, LENGTH = 7424
}

REGION_ALIAS("c_readonly", arena)
REGION_ALIAS("c_writeable", arena)

ENTRY(wz_mount)
SECTIONS {
    INCLUDE zp.ld

    .flat.text : {
        *(.text.slot_base)
        *(.text.wz_mount)
        *(.text.wz_kseg_store_trampoline)
        *(.text.wz_blk_rd_b1)
        *(.text.memcpy)
        *(.wzsmc)
    } >flat
    .flat.rodata : {
        *(.rodata.slot_base)
        *(.rodata.wz_mount)
        *(.rodata.wz_kseg_store_trampoline)
        *(.rodata.wz_blk_rd_b1)
        *(.rodata.memcpy)
    } >flat
    .flat.data : { *(.data.slot_base) } >flat
    .flat.bss : {
               *(.wzargs) *(.bss.wz_slab)
    } >flat

    /* A2-1157 trampolines ride the kseg segment in this placement link
     * (the dedicated link puts them in Main RAM flat instead); placement
     * caps leave no arena slack for them. */
    .kseg.text : {
        *(.text.sw128_store)
        *(.text.wz_blk_wr_b1)
    } >kseg
    .kseg.rodata : {
        *(.rodata.sw128_store)
        *(.rodata.wz_blk_wr_b1)
    } >kseg
    .kseg.data : { *(.data.sw128_store) } >kseg
    .kseg.bss : { *(.bss.sw128_store) } >kseg

    .bank1.text : {
        *(.text.wz_blk_rd) *(.text.wz_blk_wr)
        *(.text.wz_aux_rd) *(.text.wz_aux_wr)
    } >bank1
    .bank1.rodata : {
        *(.rodata.wz_blk_rd) *(.rodata.wz_blk_wr)
        *(.rodata.wz_aux_rd) *(.rodata.wz_aux_wr)
        *(.rodata.str1.1)
    } >bank1
    .bank1.data : { *(.data.sum_bytes) *(.data.zero512) } >bank1
    .bank1.bss : { *(.bss.sum_bytes) *(.bss.zero512) } >bank1

    .arena.text : {
        *(.text) *(.text.*) *(.wzcopy)
    } >arena
    .arena.rodata : {
        *(.rodata) *(.rodata.*)
    } >arena
    .arena.data : {
        *(.data) *(.data.*)
    } >arena
    .arena.bss : {
        *(.bss.wz_dev)
        *(.bss) *(.bss.*) *(.sbss) *(.sbss.*) *(COMMON)
    } >arena
    .arena.noinit : {
        *(.noinit) *(.noinit.*)
    } >arena
}

__stack = 0xc000;
