/* LLVM-MOS link script for maux 1.0 processes (sdk/maux/README.md).
 * maux loads a BIN image at $0800 in the process's own RamWorks bank and
 * jumps to $0800. $0800-$BEFF is image + heap; the soft stack grows down
 * from $BF00. Zero page is the process's own except $FF (kernel), and
 * argv lives at $0200-$07FF. */
__rc0 = 0x00;
INCLUDE imag-regs.ld
ASSERT(__rc31 == 0x1f, "Inconsistent zero page map.")

MEMORY {
    zp : ORIGIN = 0x60, LENGTH = 0x9f      /* $60-$FE: $FF is the kernel's */
    ram (rw) : ORIGIN = 0x0800, LENGTH = 0xb700
}
REGION_ALIAS("c_readonly", ram)
REGION_ALIAS("c_writeable", ram)

SECTIONS {
    .maux_entry : { KEEP(*(.maux_entry)) } >ram
    INCLUDE c.ld
}
ASSERT(ADDR(.maux_entry) == 0x0800, "maux entry must be $0800")

__stack = 0xbf00;
OUTPUT_FORMAT { TRIM(ram) }
