; payload.S -- A2-935: the test payload a2pxed serves to the A2PXE loader. Entered at its first
; byte with X = the boot slot * 16 (the loader's contract); keeps that where the test looks,
; then C runs.
        .section .text.start,"ax",@progbits
        .globl  start
start:
        stx     $0200
        jmp     payload_main
