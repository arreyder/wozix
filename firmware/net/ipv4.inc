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
.ifdef NATIVE_TCP
        cmp #IP_MTU+1
        bcc :+
        lda #IP_LENGTH
        rts
:       ldx #0
ipv4_datagram = *
        stx ip_length_hi
        sta ip_length
        cpx #0
        bne @header_start        ; adapter checked the 16-bit buffer limit
.endif
        sta ip_length
        cmp #28
        bcc @length
.ifndef NATIVE_TCP
        cmp #IP_MTU+1
        bcs @length
.endif
@header_start:
        ldy #0
        lda (ip_ptr),y
        cmp #$45
        bne @header
        ldy #2
        lda (ip_ptr),y
.ifdef NATIVE_TCP
        cmp ip_length_hi
.endif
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
.ifdef NATIVE_TCP
        bne :+
        jmp ip_udp
:       cmp #6
        bne @protocol
        jmp ip_tcp
.else
        bne @protocol
        jmp ip_udp
.endif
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
.ifdef NATIVE_TCP
        jsr ip_payload_sum
.else
        lda ip_length
        jsr ip_checksum
.endif
        bne @sum
        lda #0
        ldy #20
        sta (ip_ptr),y          ; ICMP Echo Reply
        ldy #22
        sta (ip_ptr),y
        iny
        sta (ip_ptr),y
        ldy #20
.ifdef NATIVE_TCP
        jsr ip_payload_sum
.else
        lda ip_length
        jsr ip_checksum
.endif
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
.ifdef NATIVE_TCP
        lda ip_length
        sec
        sbc #20
        sta udp_length
        lda ip_length_hi
        sbc #0
        sta udp_length_hi
        iny
        cmp (ip_ptr),y
        bne @length
        lda udp_length
.else
        iny
        lda (ip_ptr),y
        bne @length
        lda ip_length
        sec
        sbc #20
        sta udp_length
.endif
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

.ifdef NATIVE_TCP
; Long payload checksum, with the same seed and end-around carry as the
; short path. Y starts at an even offset. Wrap the pointer at each page
; and restore it before returning to the protocol handler.
.proc ip_payload_sum
        ldx ip_length_hi
        beq @short
        lda #0
        sta ip_sumlo
        sta ip_sumhi
        lda ip_length
        jmp ip_add_pages
@short: lda ip_length
        jmp ip_checksum
.endproc

.proc ip_add_pages
        stx ip_pages
        tax
        and #$FE
        sta ip_limit
        txa
        and #1
        sta ip_odd
        lda ip_ptr+1
        sta ip_base_hi
@pair:  lda (ip_ptr),y
        tax
        iny
        lda (ip_ptr),y
        clc
        adc ip_sumlo
        sta ip_sumlo
        txa
        adc ip_sumhi
        sta ip_sumhi
        bcc :+
        inc ip_sumlo
        bne :+
        inc ip_sumhi
:       iny
        bne @remaining
        inc ip_ptr+1
        dec ip_pages
@remaining:
        lda ip_pages
        bne @pair
        cpy ip_limit
        bne @pair
        lda ip_odd
        beq @end
        lda (ip_ptr),y
        clc
        adc ip_sumhi
        sta ip_sumhi
        bcc @end
        inc ip_sumlo
        bne @end
        inc ip_sumhi
@end:   lda ip_base_hi
        sta ip_ptr+1
        lda ip_sumlo
        and ip_sumhi
        cmp #$FF
        rts
.endproc
.endif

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
.ifdef NATIVE_TCP
        lda udp_length_hi
        clc
        adc ip_sumhi
        sta ip_sumhi
        bcc :+
        inc ip_sumlo
        bne :+
        inc ip_sumhi
:       lda ip_length
        ldx ip_length_hi
        beq :+
        jmp ip_add_pages
:
.endif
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
.ifdef FAST_INET_SUM
        ; All protocol regions start at even offsets. Hoist the odd-tail
        ; test out of the word loop.
        and #1
        beq @even
        dec ip_limit
        jsr @pairs
        lda (ip_ptr),y
        clc
        adc ip_sumhi
        sta ip_sumhi
        bcc @valid
        inc ip_sumlo
        bne @valid
        inc ip_sumhi
        jmp @valid
@even:  jsr @pairs
@valid:
        lda ip_sumlo
        and ip_sumhi
        cmp #$FF
        rts
@pairs: lda (ip_ptr),y
        tax
        iny
        clc
        lda (ip_ptr),y
        adc ip_sumlo
        sta ip_sumlo
        txa
        adc ip_sumhi
        sta ip_sumhi
        bcc @next
        inc ip_sumlo
        bne @next
        inc ip_sumhi
@next:  iny
        cpy ip_limit
        bcc @pairs
        rts
.else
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
.endif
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

.ifndef HIGHSPEED
.ifndef NET_STANDALONE
        .zeropage
ip_sumlo: .res 1
ip_sumhi: .res 1
ip_limit: .res 1
.endif
.endif
        .segment "DATA"
ip_length: .res 1
.ifdef NATIVE_TCP
ip_length_hi: .res 1
.endif
udp_length: .res 1
.ifdef NATIVE_TCP
udp_length_hi: .res 1
ip_pages: .res 1
ip_odd: .res 1
ip_base_hi: .res 1
.endif
