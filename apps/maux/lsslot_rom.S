; lss_read_page(A = $D0..$FF). Process code, data and stack remain in aux.
; Copy 16 bytes per IRQ gap. Only absolute STORES to odd LC switches:
; these change read mapping without toggling the unobservable write enable.
; When ROM is already visible leave the switches entirely alone.
        .bss
        .globl lss_page
lss_page:
        .space 256

        .text
        .globl lss_read_page
lss_read_page:
        sta     read_rom+2
        ldx     #0
chunk:
        php
        sei
        lda     $C012
        bpl     copy
        lda     $C011
        sta     $C081
        bmi     bank2
        jsr     copy16
        sta     $C08B
        bra     restored
bank2:
        jsr     copy16
        sta     $C083
        bra     restored
copy:
        jsr     copy16
restored:
        plp
        cpx     #0
        bne     chunk
        rts
copy16:
        ldy     #16
read_rom:
        lda     $D000,x
        sta     lss_page,x
        inx
        dey
        bne     read_rom
        rts
