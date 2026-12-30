/* a2boot stage 1 (A2-878): one boot sector at $0800. */
MEMORY {
    boot (rwx) : ORIGIN = 0x0800, LENGTH = 512
}
ENTRY(stage1)
SECTIONS {
    .boot : { KEEP(*(.boot)) } >boot
}
ASSERT(stage1 == 0x0801, "stage 1 must start at $0801")
OUTPUT_FORMAT { TRIM(boot) }
