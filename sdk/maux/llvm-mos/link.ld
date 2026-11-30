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

/* c.ld, split to add a save area for .data. maux restarts a program in its
 * old bank without reloading the image (warm respawn, maux
 * src/kernel/lazyfree.s), so crt0 saves .data on a cold start and restores
 * it on a warm one. The save area must survive between runs: maux zeroes
 * the 256 bytes after the image on every spawn (BC_ZPAGE, kernel
 * bankcopy.s), so it starts at least that far past the image end, and
 * before .noinit, whose end is where the heap starts. */
SECTIONS {
    .maux_entry : { KEEP(*(.maux_entry)) } >ram
    INCLUDE zp.ld
    INCLUDE text.ld
    INCLUDE rodata.ld
    INCLUDE data.ld
    INCLUDE bss.ld
    .maux_datasave (NOLOAD) : {
        . = MAX(ABSOLUTE(.), ADDR(.data) + SIZEOF(.data) + 256);
        __maux_datasave = ABSOLUTE(.);
        . += SIZEOF(.data);
    } >ram
    INCLUDE noinit.ld
}
__maux_data = ADDR(.data);
__maux_image_end = ADDR(.data) + SIZEOF(.data);
ASSERT(__maux_datasave >= __maux_image_end + 256, "maux .data save area inside the spawn-zeroed page")
ASSERT(ADDR(.maux_entry) == 0x0800, "maux entry must be $0800")

__stack = 0xbf00;
/* The common libc's heap limit defaults to 4 KiB (weak __heap_default_limit).
 * A maux process owns its bank: let the heap use everything from the end of
 * .noinit up to a 2 KiB soft stack below __stack (cc65's SDK uses the same
 * 2 KiB). */
__heap_default_limit = __stack - 0x800 - __heap_start;
OUTPUT_FORMAT { TRIM(ram) }
