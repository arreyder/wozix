/* A2-878: the Phase A stand-in kernel, loaded and entered at $2000. */
MEMORY {
    ram (rwx) : ORIGIN = 0x2000, LENGTH = 0x4000
}
ENTRY(stub_entry)
SECTIONS {
    .stub : { KEEP(*(.stub)) } >ram
    .halt 0x3F00 : { KEEP(*(.halt)) } >ram
}
ASSERT(stub_entry == 0x2000, "the stub is entered at its first byte")
OUTPUT_FORMAT { TRIM(ram) }
