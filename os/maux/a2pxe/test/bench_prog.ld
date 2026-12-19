/* test programs for a2bench (A2-944): at $2000, free RAM, the entry first */
MEMORY { ram (rwx) : ORIGIN = 0x2000, LENGTH = 0x2000 }
SECTIONS { .text : { KEEP(*(.text.start)) *(.text*) *(.rodata*) *(.data*) } >ram }
ENTRY(start)
OUTPUT_FORMAT { TRIM(ram) }
