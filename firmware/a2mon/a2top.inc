; Diskless NMOS dashboard. The main text page is borrowed while enabled.
; Bulk painting occurs before an ACK. The receive idle path redraws one
; field at a time, bounded below one 9600-baud character time.
        .segment "CODE"

top_init:
        lda #0
        ldx #top_state_end-top_state-1
@zero:  sta top_state,x
        dex
        bpl @zero
        lda $C019
        and #$80
        sta top_vstate
        rts

; TOP subcommands: off/on/snapshot/progress. The snapshot is a packed
; little-endian block, including counters even when the screen is off.
top_command:
        lda rxbuf+2
        beq @bad
        lda rxbuf+3
        cmp #3
        beq @progress
        ldx rxbuf+2
        cpx #1
        bne @bad
        cmp #2
        beq @report
        cmp #1
        beq @on
        cmp #0
        bne @bad
        jsr top_off
        jmp @report
@on:    jsr top_on
        bcs @unavail
        jmp @report
@progress:
        ldx rxbuf+2
        cpx #11
        bne @bad
        ldx #9
@copy:  lda rxbuf+4,x
        sta top_progress,x
        dex
        bpl @copy
@report:
        ldx #top_snapshot_end-top_state-1
@get:   lda top_state,x
        sta txbuf+4,x
        dex
        bpl @get
        lda #top_snapshot_end-top_state+1
        sta tlen
        lda #ST_OK
        jmp reply
@bad:   lda #ST_BADLEN
        jmp reply
@unavail:
        lda #ST_UNAVAIL
        jmp reply

top_on:
        lda top_enabled
        beq :+
        clc
        rts
:
        ; Never change the mapping of executing code or ZP and stack.
        lda $C013
        ora $C014
        ora $C016
        bpl :+
        sec
        rts
:
        lda $C018
        sta top_store
        lda $C01A
        sta top_text
        lda $C01C
        sta top_page
        lda $C01F
        sta top_80col
        sta $C000               ; 80STORE off
        sta $C00C               ; 40 columns
        bit $C054               ; page 1
        bit $C051               ; text mode
        ldx #0
@save:
        .repeat 4, page
        lda $0400+$100*page,x
        sta top_saved+$100*page,x
        .endrepeat
        inx
        bne @save
        ldx #0
@row:   lda top_rows,x
        sta top_ptr
        lda top_rows+1,x
        sta top_ptr+1
        ldy #39
        lda #$A0
@blank: sta (top_ptr),y
        dey
        bpl @blank
        lda top_labels,x
        sta ptr
        lda top_labels+1,x
        sta ptr+1
        ldy #0
@label: lda (ptr),y
        beq @next
        ora #$80
        sta (top_ptr),y
        iny
        bne @label
@next:  inx
        inx
        cpx #top_labels_end-top_labels
        bne @row
        ; The row pointer still selects row 23.
        ldx #21
        lda #>(mon_end-start)
        jsr top_hex
        lda #<(mon_end-start)
        jsr top_hex
        lda #1
        sta top_enabled
.ifdef BAUD_SWITCH
        jsr top_baud
.endif
        lda #0
        sta top_index
@first: jsr top_tick
        lda top_index
        cmp #top_fields_end-top_fields
        bcc @first
        clc
        rts

top_off:
        lda top_enabled
        bne @restore
        rts
@restore:
        lda #0
        sta top_enabled
        ldx #0
@row:   lda top_rows,x
        sta top_ptr
        sta top_backup
        lda top_rows+1,x
        sta top_ptr+1
        clc
        adc #>top_saved-4
        sta top_backup+1
        ldy #39
@load:  lda (top_backup),y
        sta (top_ptr),y
        dey
        bpl @load
        inx
        inx
        cpx #48
        bne @row
        bit top_80col
        bpl :+
        sta $C00D
:       bit top_page
        bpl :+
        bit $C055
:       bit top_text
        bmi :+
        bit $C050
:       bit top_store
        bpl :+
        sta $C001
:       rts

; Sample VBL only when waiting for input. Busy periods can hide edges.
; Both polarities occur once per frame. Count just one transition per cycle.
top_tick:
        lda $C019
        and #$80
        cmp top_vstate
        beq @draw
        sta top_vstate
        bit top_vstate          ; CMP sets N from subtraction, not input polarity
        bpl @draw
        topinc top_vbl, 2
@draw:  lda top_enabled
        bne @screen
        rts
@screen:
        topinc top_updates, 2
        ldx top_index
        cpx #top_fields_end-top_fields
        bcc :+
        ldx #0
:       lda top_fields,x
        sta top_ptr
        lda top_fields+1,x
        sta top_ptr+1
        lda top_fields+2,x
        tay
        lda top_fields+3,x
        sta top_digits
        txa
        clc
        adc #4
        sta top_index
        lda top_digits
        beq @command
        ldx #21                 ; hexadecimal values aligned in column 22
@number:
        lda top_state,y
        jsr top_hex
        dey
        dec top_digits
        bne @number
        rts
@command:
        lda top_state,y
.ifdef NATIVE_IPV4
        cmp #17
.else
        cmp #14
.endif
        bcc :+
        lda #0
:       asl a
        tax
        lda top_ops,x
        sta top_backup
        lda top_ops+1,x
        sta top_backup+1
.ifdef BAUD_SWITCH
        lda top_ptr
        clc
        adc #21
        sta top_ptr
        bcc :+
        inc top_ptr+1
:
.endif
        ldy #0
@name:  lda (top_backup),y
        ora #$80
.ifdef BAUD_SWITCH
        sta (top_ptr),y
        iny
.else
        pha
        tya
        clc
        adc #21
        tay
        pla
        sta (top_ptr),y
        tya
        sec
        sbc #20
        tay
.endif
        cpy #13
        bne @name
        rts

; Present the actual CALL address before handing off. During arbitrary
; native code, the monitor cannot update the display or sample the UART.
top_calling:
        lda top_enabled
        beq @done
        ldx #0
@text:  lda top_native,x
        beq @addr
        ora #$80
        sta $0580+21,x          ; row 3
        inx
        bne @text
@addr:
.ifdef NATIVE_IPV4
        rts                     ; network layout uses row 17 for counters
.else
        lda #<$04D0             ; row 17
        sta top_ptr
        lda #>$04D0
        sta top_ptr+1
        ldx #21
        lda top_call+1
        jsr top_hex
        lda top_call
        jmp top_hex
.endif
@done:  rts

top_polling:
        lda top_enabled
        beq @done
        ldx #0
@text:  lda top_polled,x
        beq @done
        ora #$80
        sta $0580+21,x          ; row 3
        inx
        bne @text
@done:  rts

; A=value, X=column, Y preserved.
top_hex:
        pha
        lsr a
        lsr a
        lsr a
        lsr a
        jsr top_nybble
        pla
        and #$0F
top_nybble:
        ora #$B0
        cmp #$BA
        bcc :+
        adc #6                  ; carry set: ':' to 'A'
:       sty top_y
        pha
        txa
        tay
        pla
        sta (top_ptr),y
        inx
        ldy top_y
        rts

.ifdef BAUD_SWITCH
; Row 1 baud field and row 2 link state. Called at request boundaries.
top_baud:
        lda top_enabled
        bne :+
        rts
:       ldx #0
        lda rate_state
        bne @fast
@slow:  lda top_9600,x
        ora #$80
        sta $048C,x
        inx
        cpx #6
        bne @slow
        jmp @state
@fast:  lda top_19200,x
        ora #$80
        sta $048C,x
        inx
        cpx #6
        bne @fast
@state: lda rate_state
        asl a
        tax
        lda top_link,x
        sta top_backup
        lda top_link+1,x
        sta top_backup+1
        ldy #0
@text:  lda (top_backup),y
        ora #$80
        sta $0500,y
        iny
        cpy #20
        bne @text
        rts
.endif

        .segment "DATA"
top_state:
top_enabled:  .res 1
top_rx:       .res 4
top_tx:       .res 4
top_reads:    .res 4
top_writes:   .res 4
top_uart:     .res 2
top_overrun:  .res 2
top_crc:      .res 2
top_retry:    .res 2
top_vbl:      .res 2
top_updates:  .res 2
top_cmd:      .res 1
top_last:     .res 1
top_call:     .res 2
top_progress:
top_dest:     .res 2
top_done:     .res 2
top_total:    .res 2
top_up:       .res 2
top_down:     .res 2
top_snapshot_end:
top_vstate:   .res 1
top_index:    .res 1
top_digits:   .res 1
top_y:        .res 1
.ifdef NATIVE_IPV4
net_rx:       .res 2
net_tx:       .res 2
net_icmp:     .res 2
net_drop:     .res 2
net_crc:      .res 2
net_rx_bytes: .res 4
net_tx_bytes: .res 4
net_last:     .res 1
net_udp:      .res 2
net_end:
.endif
.ifdef NATIVE_TCP
packet_phase: .byte 0
packet_id:    .res 1
packet_count: .res 1
packet_total: .res 2
packet_next:  .res 2
packet_end:   .res 2
.endif
top_state_end:
top_store:    .res 1
top_text:     .res 1
top_page:     .res 1
top_80col:    .res 1
        .segment "SCREEN"
top_saved:    .res $400

        .segment "RODATA"
top_native: .asciiz "NATIVE CALL"
top_polled: .asciiz "POLLING    "
.ifdef BAUD_SWITCH
top_9600:  .byte " 9600 "
top_19200: .byte "19200 "
top_link: .word top_link_base,top_link_wait,top_link_fast
top_link_base: .byte "LINK  BASE RATE     "
top_link_wait: .byte "LINK  SYNC PENDING  "
top_link_fast: .byte "LINK  CONFIRMED     "
.endif
top_rows:
        .repeat 24, row
        .word $0400 + (row & 7)*$80 + (row / 8)*$28
        .endrepeat
top_labels:
.ifdef NATIVE_IPV4
.ifdef NATIVE_TCP
        .word label0,label1,net_label2,label3,label4,label5,tcp_label6,label7
.else
        .word label0,label1,net_label2,label3,label4,label5,empty,label7
.endif
        .word label8,net_label9,net_label10,label11,label12,label13,label14,label15
        .word label16,net_label17,net_label18,net_label19,net_label20,net_label21,net_label22,label23
.else
        .word label0,label1,empty,label3,label4,label5,empty,label7
        .word label8,label9,label10,label11,label12,label13,label14,label15
        .word label16,label17,label18,label19,label20,label21,label22,label23
.endif
top_labels_end:
empty:   .byte 0
label0:  .asciiz "A2TOP   APPLE IIE   NMOS 6502"
.ifdef BAUD_SWITCH
label1:  .byte "SSC SLOT ", '0'+SLOT, "  9600  8N1   HEX COUNTERS", 0
.else
label1:  .byte "SSC SLOT ", '0'+SLOT, "  9600 8N1    HEX COUNTERS", 0
.endif
label3:  .asciiz "MONITOR STATE        POLLING"
label4:  .asciiz "MOST RECENT CMD"
label5:  .asciiz "LAST COMPLETE"
label7:  .asciiz "UART RX BYTES"
label8:  .asciiz "UART TX BYTES"
label9:  .asciiz "MEM READ BYTES"
label10: .asciiz "MEM WRITE BYTES"
label11: .asciiz "UART ERRORS"
label12: .asciiz "RX OVERRUNS"
label13: .asciiz "REQUEST CRC ERRORS"
label14: .asciiz "CACHED REPLIES"
label15: .asciiz "VBL EDGES OBSERVED"
label16: .asciiz "DISPLAY HEARTBEAT"
label17: .asciiz "NATIVE CALL ENTRY"
label18: .asciiz "UPLOAD DESTINATION"
label19: .asciiz "UPLOAD BYTES DONE"
label20: .asciiz "UPLOAD BYTES TOTAL"
label21: .asciiz "HOST UP BYTES/S"
label22: .asciiz "HOST DOWN BYTES/S"
label23: .asciiz "IMAGE BYTES          "
.ifdef NATIVE_IPV4
net_label2:  .asciiz "                     IP 10.77.0.2"
net_label9:  .asciiz "IP RX / TX PACKETS"
net_label10: .asciiz "IP DROP / BAD SUM"
.ifdef NATIVE_TCP
tcp_label6:  .asciiz "TCP CONNECTION SLOTS"
net_label17: .asciiz "TCP STATE / RETRIES"
net_label18: .asciiz "TCP LOCAL / REMOTE"
net_label19: .asciiz "TCP WINDOW / BUFFER"
net_label20: .asciiz "TCP RX / TX SEGMENTS"
net_label21: .asciiz "IP LAST RESULT"
.else
net_label17: .asciiz "ICMP ECHO REQ/REPLY"
net_label18: .asciiz "IP RX BYTES"
net_label19: .asciiz "IP TX BYTES"
net_label20: .asciiz "IP LAST RESULT"
net_label21: .asciiz "UDP ECHOES PORT 7"
.endif
.ifdef NATIVE_TCP
net_label22: .asciiz "MTU 576  STAGE / USED"
.else
net_label22: .asciiz "MTU 240   IP QUEUE 0   ONE CREDIT"
.endif
.endif
top_fields:
.macro topfield row, counter, bytes, offset
        .ifblank offset
        .word $0400 + (row & 7)*$80 + (row / 8)*$28
        .else
        .word $0400 + (row & 7)*$80 + (row / 8)*$28 + offset
        .endif
        .byte counter + bytes - 1 - top_state, bytes
.endmacro
        .word $0600
        .byte top_cmd-top_state, 0
        .word $0680
        .byte top_last-top_state, 0
.ifdef BAUD_SWITCH
.macro topwide row, counter
        topfield row, counter+2, 2
        .word $0404 + (row & 7)*$80 + (row / 8)*$28
        .byte counter + 1 - top_state, 2
.endmacro
        topwide 7, top_rx
        topwide 8, top_tx
.ifndef NATIVE_IPV4
        topwide 9, top_reads
        topwide 10, top_writes
.endif
.else
        topfield 7, top_rx, 4
        topfield 8, top_tx, 4
        topfield 9, top_reads, 4
        topfield 10, top_writes, 4
.endif
        topfield 11, top_uart, 2
        topfield 12, top_overrun, 2
        topfield 13, top_crc, 2
        topfield 14, top_retry, 2
        topfield 15, top_vbl, 2
        topfield 16, top_updates, 2
.ifdef NATIVE_IPV4
        topfield 9, net_rx, 2
        topfield 9, net_tx, 2, 6
        topfield 10, net_drop, 2
        topfield 10, net_crc, 2, 6
.ifdef NATIVE_TCP
        topfield 6, tcp_slots, 1
        topfield 6, tcp_slots+TCP_FLOW, 1, 6
        topfield 17, tcp_state, 1
        topfield 17, tcp_retx, 1, 6
        topfield 18, tcp_local, 1
        topfield 18, tcp_local+1, 1, 2
        topfield 18, tcp_remote, 1, 6
        topfield 18, tcp_remote+1, 1, 8
        topfield 19, tcp_window, 1
        topfield 19, tcp_window+1, 1, 2
        topfield 19, tcp_pending_len, 1, 6
        topfield 20, tcp_rx, 1
        topfield 20, tcp_tx, 1, 6
        topfield 21, net_last, 1
        topfield 22, packet_phase, 1
        topfield 22, packet_next, 2, 6
.else
        topfield 17, net_icmp, 2
        topfield 17, net_icmp, 2, 6
        topwide 18, net_rx_bytes
        topwide 19, net_tx_bytes
        topfield 20, net_last, 1
        topfield 21, net_udp, 2
.endif
.else
        topfield 17, top_call, 2
        topfield 18, top_dest, 2
        topfield 19, top_done, 2
        topfield 20, top_total, 2
        topfield 21, top_up, 2
        topfield 22, top_down, 2
.endif
top_fields_end:
top_ops:
        .word op_other,op_hello,op_read,op_write,op_call,op_status,op_echo
        .word op_other,op_other,op_other,op_other,op_other,op_exit,op_top
.ifdef NATIVE_IPV4
        .word op_baud,op_ipv4,op_netstats
op_baud:     .byte "BAUD SYNC    "
op_ipv4:     .byte "NATIVE IPV4  "
op_netstats: .byte "IP COUNTERS  "
.endif
op_other:  .byte "WAITING      "
op_hello:  .byte "HELLO        "
op_read:   .byte "READ MEMORY  "
op_write:  .byte "WRITE MEMORY "
op_call:   .byte "CALL         "
op_status: .byte "STATUS       "
op_echo:   .byte "BINARY ECHO  "
op_exit:   .byte "EXIT         "
op_top:    .byte "DASHBOARD    "
