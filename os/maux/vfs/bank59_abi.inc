; bank59_abi.inc -- shared Bank-59 ABI addresses (A2-561), ca65 syntax.
; Must match os/maux/vfs/bank59_abi.h and the reservations in bank59.ld.
BANK59_ENTRY         = $0200
BANK59_P1TPL         = $0208   ; A2-568: 48 B page-1 code template
BANK59_ZPSAVE        = $B7D0
BANK59_MBOX          = $B7F0
BANK59_IMAGE_END_MAX = $B7D0
BANK59_STACK_BASE    = $B800
BANK59_STACK_TOP     = $BFFF
