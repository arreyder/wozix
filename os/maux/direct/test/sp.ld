/* A2-879 test fixture: the slot 7 card of sp.S. */
MEMORY { rom (rx) : ORIGIN = 0xC700, LENGTH = 0x300 }
ENTRY(smartport)
SECTIONS {
    .rom : { KEEP(*(.rom)) } >rom
    .exp 0xC800 : { KEEP(*(.exp)) } >rom   /* A2-934: the serve code, at $C800 for any slot */
}
ASSERT(smartport == 0xC723, "SmartPort dispatch must be at $C723")
OUTPUT_FORMAT { TRIM(rom) }
