        .section .text.runtime,"ax",@progbits
        .global __memset
__memset:
        .byte $a4, $04, $d0, $04, $e0, $00, $f0, $17
        .byte $92, $02, $e6, $02, $d0, $02, $e6, $03
        .byte $ca, $e0, $ff, $d0, $02, $c6, $04, $a4
        .byte $04, $d0, $ed, $e0, $00, $d0, $e9, $60

        .global __memcpy
__memcpy:
        .byte $a8, $8a, $d0, $03, $98, $f0, $24, $a5
        .byte $02, $85, $06, $a5, $03, $85, $07, $b2
        .byte $04, $92, $06, $e6, $06, $d0, $02, $e6
        .byte $07, $e6, $04, $d0, $02, $e6, $05, $88
        .byte $c0, $ff, $d0, $01, $ca, $8a, $d0, $e7
        .byte $98, $d0, $e4, $60
        .global memcpy
        .set memcpy, __memcpy
