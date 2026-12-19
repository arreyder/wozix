/* a2bench.bin as a2pxe loads it: at $4000, the stub first */
MEMORY { ram (rwx) : ORIGIN = 0x4000, LENGTH = 0x4000 }
SECTIONS { .text : { KEEP(*(.text.stub)) *(.text*) *(.rodata*) *(.data*) } >ram }
ENTRY(stub_start)
OUTPUT_FORMAT { TRIM(ram) }
