/* A2-878 test fixture: slot 7 ROM at $C700, running on into $C800. */
MEMORY { rom (rx) : ORIGIN = 0xC700, LENGTH = 0x300 }
ENTRY(smartport)
SECTIONS { .rom : { KEEP(*(.rom)) } >rom }
ASSERT(smartport == 0xC723, "SmartPort dispatch must be at $C723")
OUTPUT_FORMAT { TRIM(rom) }
