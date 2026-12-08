; b59p1.s -- A2-568: the page-1 code template carried by the Bank-59 image
; at the fixed ABI address BANK59_P1TPL ($0208), so the flat kernel does
; not store it. bank59.ld places .bank59_p1tpl right after the 6-byte
; .bank59_entry vector. The bytes are the raw output of p1code.s.
        .section .bank59_p1tpl,"a",@progbits
        .globl  bank59_p1tpl
bank59_p1tpl:
        .incbin "p1code.bin"
