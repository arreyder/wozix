; Direct-only Main-LC bulk I/O. Enable IRQs with ALTZP main. Change this
; state and the mapping only with IRQs masked. The Main IRQ path services
; devices and defers scheduling to the syscall exit.
BULK_IRQ       = $E100
BULK_VFS       = $E103
BULK_FILE      = $E106
BULK_IRQ_EXIT  = $E109
BULK_BANK      = $E0F8          ; selected auxiliary bank
BULK_MODE      = $E0F9          ; zero outside a mapped window
B1_BULK_SETUP  = $D030          ; bank 1 island copy engine (A2-4063)
B1_BULK_LOOP   = $D033
BULK_READ_AUX  = $80
BULK_WRITE_AUX = $40
