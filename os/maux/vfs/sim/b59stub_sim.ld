/* b59stub_sim.ld -- A2-579 mos-sim link script for the Bank-59 stub harness.
 *
 * Differs from mos-platform/sim/lib/link.ld in two ways:
 *   - zp is $20-$F6 (215 B) so the C runtime can never allocate over the
 *     kernel copy cells K_CPY_PROC..K_CPY_ERR at $F7-$FC (nor K_LCBANK at
 *     $FF), which the stubs read and write;
 *   - ram is $0200-$BFFF, matching the stub guard range, so every pointer the
 *     harness hands the stubs is inside the accepted window.
 * The soft stack sits at the top of that window.
 */
__rc0 = 0x00;
INCLUDE imag-regs.ld
ASSERT(__rc31 == 0x001f, "Inconsistent zero page map.")

MEMORY {
    zp : ORIGIN = 0x20, LENGTH = 0xD7           /* $20-$F6 */
    ram (rw) : ORIGIN = 0x0200, LENGTH = 0xBE00 /* $0200-$BFFF */
}
REGION_ALIAS("c_readonly", ram)
REGION_ALIAS("c_writeable", ram)

SECTIONS {
    /* Fixed addresses so the real b59stub.s can be assembled with plain
       numeric --defsym values and stay byte-identical to the shipped file.
       They come first so the region allocator places c.ld's sections after
       them. */
    .sim_p1     0x0300 : { KEEP(*(.sim_p1)) } >ram
    .sim_bounce 0x0A00 (NOLOAD) : { KEEP(*(.sim_bounce)) } >ram
    INCLUDE c.ld
}

__stack = 0xBFF0;

OUTPUT_FORMAT {
    SHORT(0x0200)
    SHORT(__data_end - 0x0200)
    TRIM(ram)

    SHORT(0xFFFA)
    SHORT(6)
    SHORT(0)
    SHORT(_start)
    SHORT(0)
}
