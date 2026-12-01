; NMOS IPv4 receive core. A is the byte count, ip_ptr points to a writable
; contiguous packet, and ip_address contains the local address in wire order.
; A=0 returns an in-place reply of the same size. A nonzero result leaves
; the incoming packet unchanged. Clobbers X/Y, flags, and private scratch.
; Call in binary arithmetic mode. No link, platform, or I/O dependencies.
IP_MTU = 240
IP_LENGTH = 1
IP_HEADER = 2
IP_DEST = 3
IP_HEADER_SUM = 4
IP_PROTOCOL = 5
IP_KIND = 6
IP_BODY_SUM = 7
IP_FRAGMENT = 8

        .segment "CODE"
.proc ipv4_packet
        sta ip_length
        cmp #28
        bcc @length
        cmp #IP_MTU+1
        bcs @length
        ldy #0
        lda (ip_ptr),y
        cmp #$45
        bne @header
        ldy #2
        lda (ip_ptr),y
        bne @length
        iny
        lda (ip_ptr),y
        cmp ip_length
        bne @length
        ldy #6
        lda (ip_ptr),y
        and #$BF                ; allow DF only
        iny
        ora (ip_ptr),y
        bne @fragment
        iny
        lda (ip_ptr),y
        beq @header
        ldy #16
        ldx #0
@dest:  lda (ip_ptr),y
        cmp ip_address,x
        bne @address
        iny
        inx
        cpx #4
        bne @dest
        ldy #0
        lda #20
        jsr ip_checksum
        bne @header_sum
        ldy #9
        lda (ip_ptr),y
        cmp #1
        bne @next_protocol
        jmp ip_icmp
@next_protocol:
        cmp #17
        bne @protocol
        jmp ip_udp
@length:
        lda #IP_LENGTH
        rts
@header:
        lda #IP_HEADER
        rts
@fragment:
        lda #IP_FRAGMENT
        rts
@address:
        lda #IP_DEST
        rts
@header_sum:
        lda #IP_HEADER_SUM
        rts
@protocol:
        lda #IP_PROTOCOL
        rts
.endproc

.proc ip_icmp
        ldy #20
        lda (ip_ptr),y
        cmp #8
        bne @kind
        iny
        lda (ip_ptr),y
        bne @kind
        dey
        lda ip_length
        jsr ip_checksum
        bne @sum
        lda #0
        ldy #20
        sta (ip_ptr),y          ; ICMP Echo Reply
        ldy #22
        sta (ip_ptr),y
        iny
        sta (ip_ptr),y
        ldy #20
        lda ip_length
        jsr ip_checksum
        ldy #22
        jsr ip_store_sum
        jmp ip_reply_header
@kind:  lda #IP_KIND
        rts
@sum:   lda #IP_BODY_SUM
        rts
.endproc

.proc ip_udp
        ldy #20
        lda (ip_ptr),y
        iny
        ora (ip_ptr),y
        beq @port
        iny
        lda (ip_ptr),y
        bne @port
        iny
        lda (ip_ptr),y
        cmp #7                  ; standalone echo service
        bne @port
        iny
        lda (ip_ptr),y
        bne @length
        lda ip_length
        sec
        sbc #20
        sta udp_length
        iny
        cmp (ip_ptr),y
        bne @length
        iny
        lda (ip_ptr),y
        iny
        ora (ip_ptr),y
        beq @echo               ; IPv4 permits a zero UDP checksum
        jsr udp_checksum
        bne @sum
@echo:  ldy #20
        lda (ip_ptr),y
        tax
        lda #0
        sta (ip_ptr),y
        iny
        lda (ip_ptr),y
        pha
        lda #7
        sta (ip_ptr),y
        iny
        txa
        sta (ip_ptr),y
        iny
        pla
        sta (ip_ptr),y
        ldy #26
        lda #0
        sta (ip_ptr),y
        iny
        sta (ip_ptr),y
        jsr udp_checksum
        beq :+                  ; a computed zero is transmitted as $FFFF
        ldy #26
        jsr ip_store_sum
        jmp ip_reply_header
:       lda #$FF
        ldy #26
        sta (ip_ptr),y
        iny
        sta (ip_ptr),y
        jmp ip_reply_header
@port:  lda #IP_KIND
        rts
@length:
        lda #IP_LENGTH
        rts
@sum:   lda #IP_BODY_SUM
        rts
.endproc

; IPv4 UDP pseudo-header is both addresses, then protocol and UDP length.
; Address exchange leaves this sum unchanged.
.proc udp_checksum
        ldy #12
        lda #20
        jsr ip_checksum
        lda ip_sumlo
        clc
        adc #17
        bcc :+
        inc ip_sumhi
        bne :+
        adc #0
:       clc
        adc udp_length
        bcc :+
        inc ip_sumhi
        bne :+
        adc #0
:       sta ip_sumlo
        lda ip_length
        ldy #20
        jmp ip_add_words
.endproc

.proc ip_reply_header
        ldy #12
@swap:  lda (ip_ptr),y
        tax
        iny
        iny
        iny
        iny
        lda (ip_ptr),y
        pha
        txa
        sta (ip_ptr),y
        dey
        dey
        dey
        dey
        pla
        sta (ip_ptr),y
        iny
        cpy #16
        bne @swap
        ldy #8
        lda #64
        sta (ip_ptr),y
        ldy #10
        lda #0
        sta (ip_ptr),y
        iny
        sta (ip_ptr),y
        ldy #0
        lda #20
        jsr ip_checksum
        ldy #10
        jsr ip_store_sum
        lda #0
        rts
.endproc

; Big-endian one's complement sum from Y through A-1. An odd final
; byte occupies the high byte of the last word. Z means valid checksum.
ip_checksum:
        ldx #0
        stx ip_sumlo
        stx ip_sumhi
ip_add_words:
.proc ip_sum_words
        sta ip_limit
@word:  lda (ip_ptr),y
        tax
        iny
        cpy ip_limit
        clc
        beq @high
        lda (ip_ptr),y
        adc ip_sumlo
        sta ip_sumlo
        iny
@high:  txa
        adc ip_sumhi
        sta ip_sumhi
        bcc @next
        inc ip_sumlo
        bne @next
        inc ip_sumhi
@next:  cpy ip_limit
        bcc @word
        lda ip_sumlo
        and ip_sumhi
        cmp #$FF
        rts
.endproc

.proc ip_store_sum
        lda ip_sumhi
        eor #$FF
        sta (ip_ptr),y
        iny
        lda ip_sumlo
        eor #$FF
        sta (ip_ptr),y
        rts
.endproc

        .zeropage
ip_sumlo: .res 1
ip_sumhi: .res 1
ip_limit: .res 1
        .segment "DATA"
ip_length: .res 1
udp_length: .res 1
