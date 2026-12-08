/* Raw flat Bank-59 image: bank59.ld plus TRIM so ld.lld emits the $0200.. bytes. */
INCLUDE bank59.ld
OUTPUT_FORMAT { TRIM(ram) }
