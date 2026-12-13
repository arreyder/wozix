; W5100 indirect-bus driver, linked in shared LC RAM. See w5100-abi.md.
        .setcpu "65C02"
        .include "drv.inc"

; Why a call fails (mailbox reason byte; 0 after a success)
R_ABSENT  = 1                   ; no W5100 was found at boot
R_BADOP   = 2                   ; no such operation
R_BADBUF  = 3                   ; the buffer is not main memory below $C000, or does not fit there
R_STATE   = 4                   ; the socket is not in a state that allows it (mode, OPEN, connection)
R_NOSPACE = 5                   ; the TX ring has less room than the send needs
R_TIMEOUT = 6                   ; a command was not accepted, or a register would not hold still
R_REFUSED = 7                   ; a receive that stays pending: too big for the buffer or malformed

        .segment "CODE"
        drv_header "w5100", DRVT_GENERIC, DRVF_RESIDENT, init, entry
        .word mailbox           ; discoverable at header + 24

; Each I/O instruction is absolute, never indexed. patch_io changes only the
; low operand byte in this writable image; it never writes to indexed I/O.
get_mr: lda $C0B4
        rts
put_mr: sta $C0B4
        rts
get_hi: lda $C0B5
        rts
put_hi: sta $C0B5
        rts
get_lo: lda $C0B6
        rts
put_lo: sta $C0B6
        rts
get_dat: lda $C0B7
        rts
put_dat: sta $C0B7
        rts

; A is the slot 1..7. Only code bytes in this driver image are modified.
patch_io:
        asl a
        asl a
        asl a
        asl a
        clc
        adc #$84
        sta get_mr+1
        sta put_mr+1
        inc a
        sta get_hi+1
        sta put_hi+1
        inc a
        sta get_lo+1
        sta put_lo+1
        inc a
        sta get_dat+1
        sta put_dat+1
        sta tx_dat0+1
        sta tx_dat1+1
        sta tx_dat2+1
        sta tx_dat3+1
        sta rx_dat0+1
        sta rx_dat1+1
        sta rx_dat2+1
        sta rx_dat3+1
        rts

; Probe without resetting the chip, restoring its mode and address even on a
; miss. The reset retry registers discriminate floating and echo-only buses.
probe:  jsr get_mr
        and #$7F               ; never write the reset bit
        sta oldmr
        jsr get_hi
        sta oldhi
        jsr get_lo
        sta oldlo
        lda #3
        jsr put_mr
        lda #0
        jsr put_hi
        lda #$17
        jsr put_lo
        jsr get_dat
        sta val1
        jsr get_dat
        sta val2
        jsr get_dat
        sta val3
        lda oldhi
        jsr put_hi
        lda oldlo
        jsr put_lo
        lda oldmr
        jsr put_mr
        lda val1
        cmp #$07
        bne @miss
        lda val2
        cmp #$D0
        bne @miss
        lda val3
        cmp #$08
        bne @miss
        clc
        rts
@miss:  sec
        rts

init:   stz mailbox             ; slot 0 means absent
        lda #3                  ; the documented Uthernet II bench slot first
        jsr patch_io
        jsr probe
        bcc @found3
        lda #1
        sta scan
@next:  lda scan
        cmp #8
        bcs @none
        cmp #3
        beq @skip
        tax
        lda $031A,x             ; a2boot slot type, read-only boot info
        bne @skip               ; never touch a recognized occupied slot
        lda scan
        jsr patch_io
        jsr probe
        bcc @found
@skip:  inc scan
        bra @next
@found3: lda #3
        sta scan
@found: lda scan
        sta mailbox
        lda #3                  ; indirect mode with auto increment
        jsr put_mr
        lda #0
        jsr put_hi
        lda #$1A                ; reset allocation: 2 KiB per socket
        jsr put_lo
        lda #$55
        jsr put_dat             ; RMSR
        jsr put_dat             ; TMSR
        jsr configure
        lda scan
        clc
        adc #'0'
        sta found_slot
        lda #<found
        ldx #>found
        clc
        rts
@none:  lda #<none
        ldx #>none
        clc                     ; absence is not a loader error
        rts

; Write the configured gateway, mask, MAC and IP from the mailbox to the
; contiguous common-register range $0001..$0012.
configure:
        lda #0
        jsr put_hi
        lda #1
        jsr put_lo
        ldx #0
@loop:  lda config,x
        jsr put_dat
        inx
        cpx #18
        bne @loop
        rts

; Address ah:al in the chip's indirect register space.
address:
        lda ah
        jsr put_hi
        lda al
        jmp put_lo
readreg:
        jsr address
        jmp get_dat
writereg:
        pha
        jsr address
        pla
        jmp put_dat

; A=operation. Caller keeps LC main RAM mapped and holds exclusive W5100
; ownership. No zero page is borrowed; IRQs retain their incoming state.
; Result A=0/C clear on success, A=1/C set on an error or timeout, and the
; mailbox's reason byte says which.
entry:  sta operation
        php
        cld
        stz reason
        lda mailbox
        bne :+
        lda #R_ABSENT
        bra @fails
:       lda #3                  ; indirect bus with auto-increment, whatever MR was left as
        jsr put_mr
        lda operation
        beq @config
        cmp #1
        beq @open
        cmp #2
        beq @connect
        cmp #3
        beq @close
        cmp #4
        beq @send
        cmp #5
        beq @recv
        cmp #6
        beq @status
        cmp #7
        beq @drop
        lda #R_BADOP
@fails: sta reason
        sec
        bra @finish
@config: jsr configure
        clc
        bra @finish
@open:  jsr socket_open
        bra @finish
@connect: lda #4
        jsr command
        bra @finish
@close: lda #$10
        jsr command
        bra @finish
@send:  jsr socket_send
        bra @finish
@recv:  jsr socket_recv
        bra @finish
@drop:  jsr socket_drop
        bra @finish
@status: lda #3               ; Sn_SR, then Sn_IR
        jsr sockaddr
        jsr readreg
        sta socket_state
        lda #2
        jsr sockaddr
        jsr readreg
        sta socket_irq
        clc
@finish:
        lda #0
        adc #0                  ; carry from operation becomes 0/1
        sta err
        plp                     ; restore caller's I and decimal flags
        lda err
        beq @ok
        sec
        rts
@ok:    clc
        rts

; Socket 0 registers at $0400. A=register offset in sockaddr.
sockaddr:
        sta al
        lda #4
        sta ah
        rts

; Issue A as Sn_CR and wait a bounded 256 reads for the hardware to accept it.
command:
        pha
        lda #1
        jsr sockaddr
        pla
        jsr writereg
        ldx #0
@poll:  jsr readreg
        beq @ok
        dex
        bne @poll
        lda #R_TIMEOUT
        sta reason
        sec
        rts
@ok:    clc
        rts

socket_open:
        lda mode
        cmp #1
        beq @valid
        cmp #2
        bne @bad
@valid: lda #$10
        jsr command
        bcs @out
        lda #0
        jsr sockaddr
        lda mode
        jsr writereg
        lda #4
        jsr sockaddr
        jsr address
        lda local_port
        jsr put_dat
        lda local_port+1
        jsr put_dat
        lda #$0C
        jsr sockaddr
        jsr address
        ldx #0
@remote: lda remote,x
        jsr put_dat
        inx
        cpx #6
        bne @remote
        lda #1
        jsr command
        bcs @out
        lda #3
        jsr sockaddr
        jsr readreg
        ldx mode
        cpx #1
        bne @udp
        cmp #$13               ; SOCK_INIT
        beq @ok
        bra @bad
@udp:   cmp #$22               ; SOCK_UDP
        beq @ok
@bad:   lda #R_STATE
        sta reason
        sec
@out:   rts
@ok:    clc
        rts

; Read a changing 16-bit register twice until both samples agree. A is its
; socket-register offset. Bound retries rather than spin forever on hardware.
stable16:
        jsr sockaddr
        ldx #8
@again: jsr readreg
        sta hi1
        inc al
        jsr readreg
        sta lo1
        dec al
        jsr readreg
        cmp hi1
        bne @retry
        inc al
        jsr readreg
        dec al
        cmp lo1
        beq @ok
@retry: dex
        bne @again
        lda #R_TIMEOUT
        sta reason
        sec
        rts
@ok:    clc
        rts

; Main-memory buffer with a bounded length, never I/O or language-card RAM.
bufcheck:
        lda buffer+1
        cmp #2
        bcc @bad
        cmp #$C0
        bcs @bad
        clc                     ; the end, one past the last byte, may be $C000 itself
        lda buffer
        adc length
        tax
        lda buffer+1
        adc #0
        cmp #$C0
        bcc @ok
        bne @bad
        cpx #0
        bne @bad
@ok:    clc
        rts
@bad:   lda #R_BADBUF
        sta reason
        sec
        rts

; Read the host-owned pointer at register A into ptrhi:ptrlo.
getptr: jsr sockaddr
        jsr address
        jsr get_dat
        sta ptrhi
        jsr get_dat
        sta ptrlo
        rts

; Store ptrhi:ptrlo to the host-owned pointer at register A.
putptr: jsr sockaddr
        jsr address
        lda ptrhi
        jsr put_dat
        lda ptrlo
        jmp put_dat

; ptr += cnt
addptr: clc
        lda ptrlo
        adc cnt
        sta ptrlo
        bcc :+
        inc ptrhi
:       rts

; Point the chip's address register at socket 0's ring (ringbase $40 TX, $60 RX)
; at the logical pointer ptrhi:ptrlo, and say in X how many of cnt bytes (1..255)
; come before the 2 KiB ring ends: the rest wraps to its start.
ring_seek:
        lda ptrhi
        and #7
        sta tmp                 ; the offset's high byte
        ora ringbase
        jsr put_hi
        lda ptrlo
        jsr put_lo
        sec                     ; room = $800 - offset
        lda #0
        sbc ptrlo
        tax                     ; room's low byte
        lda #8
        sbc tmp                 ; room's high byte, 1..8, or 0 if less than 256 remain
        bne @all
        cpx cnt                 ; fewer than 256 left: the shorter of that and cnt
        bcc @x
@all:   ldx cnt
@x:     rts

; The next segment of a transfer starts at the ring's start. X = what is left.
ring_wrap:
        lda ringbase
        jsr put_hi
        lda #0
        jsr put_lo
        tya                     ; X = cnt - Y
        eor #$FF
        sec
        adc cnt
        tax
        rts

; Copy cnt bytes between memory and the ring at ptr, advancing ptr. One address
; setting a segment, then the data port alone: the chip's address register counts up.
; Each nonempty segment enters a four-byte loop partway through its
; first group. X = ceil(span/4), Y stays cumulative across ring_wrap.
; Use (span-1) so a 255-byte span cannot overflow during rounding.
.macro burst buffer_addr, transmit
        .local segment, loop, three, two, one, done
        lda buffer_addr
        .repeat 4, i
        sta .ident(.sprintf("mem%d_%d", transmit, i))+1
        .endrepeat
        lda buffer_addr+1
        .repeat 4, i
        sta .ident(.sprintf("mem%d_%d", transmit, i))+2
        .endrepeat
        jsr ring_seek
        ldy #0
segment:
        dex
        txa
        lsr
        lsr
        pha
        txa
        and #3
        plx
        inx
        cmp #1
        bcc one
        beq two
        cmp #2
        beq three
loop:
        .repeat 4, i
        .if i = 1
three:
        .elseif i = 2
two:
        .elseif i = 3
one:
        .endif
        .if transmit
.ident(.sprintf("mem%d_%d", transmit, i)): lda $FFFF,y
.ident(.sprintf("tx_dat%d", i)): sta $C0B7
        .else
.ident(.sprintf("rx_dat%d", i)): lda $C0B7
.ident(.sprintf("mem%d_%d", transmit, i)): sta $FFFF,y
        .endif
        iny
        .endrepeat
        dex
        bne loop
        cpy cnt
        beq done
        jsr ring_wrap
        bra segment
done:   jmp addptr
.endmacro

tx_copy:
        burst buffer, 1

rx_copy:
        burst dst, 0

; The socket may send: a TCP connection is established (or the peer has closed its side),
; a UDP socket is open.
sendable:
        lda #3
        jsr sockaddr
        jsr readreg
        ldx mode
        cpx #2
        beq @udp
        cmp #$17                ; SOCK_ESTABLISHED
        beq @yes
        cmp #$1C                ; SOCK_CLOSE_WAIT
        beq @yes
        bra @no
@udp:   cmp #$22
        beq @yes
@no:    lda #R_STATE
        sta reason
        sec
        rts
@yes:   clc
        rts

socket_send:
        jsr bufcheck
        bcs send_bad
        lda length
        beq send_ok
        jsr sendable
        bcs send_bad
        lda #$20               ; Sn_TX_FSR
        jsr stable16
        bcs send_bad
        lda hi1
        bne send_space
        lda lo1
        cmp length
        bcs send_space
        lda #R_NOSPACE
        sta reason
        bra send_bad
send_space: lda #$24           ; Sn_TX_WR
        jsr getptr
        lda #$40               ; socket 0 TX starts at $4000
        sta ringbase
        lda length
        sta cnt
        jsr tx_copy
        lda #$24
        jsr putptr
        lda #2                 ; clear prior SEND_OK and TIMEOUT bits
        jsr sockaddr
        lda #$18
        jsr writereg
        lda #$20               ; SEND is queued; completion is asynchronous
        jmp command
send_ok:    clc
        rts
send_bad:   sec
        rts

socket_recv:
        stz actual
        jsr bufcheck
        bcc :+
        sec
        rts
:
        lda #$26               ; Sn_RX_RSR
        jsr stable16
        bcc :+
        sec
        rts
:
        lda hi1
        ora lo1
        bne :+
        clc
        rts
:
        lda #$28               ; Sn_RX_RD
        jsr getptr
        lda #$60               ; socket 0 RX starts at $6000
        sta ringbase
        lda mode
        cmp #2
        beq recv_udp
        cmp #1
        beq :+
        jmp recv_state
:       lda length             ; TCP: min(available, caller's capacity)
        ldx hi1
        bne recv_setlen
        cmp lo1
        bcc recv_setlen
        lda lo1
recv_setlen: sta actual
        bra recv_copy
recv_udp:   lda hi1                ; UDP header: IP(4), port(2), length(2)
        bne recv_hdr
        lda lo1
        cmp #8
        bcc recv_bad
recv_hdr:   lda #8
        sta cnt
        lda #<peer
        sta dst
        lda #>peer
        sta dst+1
        jsr rx_copy
        lda peer+6             ; mailbox supports packets up to 255 bytes
        bne recv_bad
        lda peer+7
        cmp length
        bcc :+
        beq :+
        bra recv_bad
:       sta actual
        clc
        adc #8
        sta needlo
        lda #0
        adc #0
        cmp hi1
        bcc recv_copy
        bne recv_bad
        lda lo1
        cmp needlo
        bcc recv_bad
recv_copy:  lda actual
        beq recv_ack               ; zero-length UDP datagram still consumes header
        sta cnt
        lda buffer
        sta dst
        lda buffer+1
        sta dst+1
        jsr rx_copy
recv_ack:   lda #$28
        jsr putptr
        lda #$40               ; RECV commits the new read pointer
        jmp command
recv_state: lda #R_STATE       ; no socket is open
        sta reason
        sec
        rts
recv_bad:   lda #R_REFUSED
        sta reason
        sec
        rts

; Throw away what is at the head of the receive ring: the UDP datagram that is there (the
; one a receive refused as too big), or everything pending on a TCP socket. The way out for
; a datagram that would otherwise stay pending for ever.
socket_drop:
        lda #$26               ; Sn_RX_RSR
        jsr stable16
        bcc :+
        sec
        rts
:       lda hi1
        ora lo1
        bne :+
        clc                    ; nothing pending: nothing to do
        rts
:       lda #$28
        jsr getptr
        lda #$60
        sta ringbase
        lda mode
        cmp #2
        beq @udp
        cmp #1
        bne recv_state
        lda ptrlo              ; TCP: the pointer to the end of what is there
        clc
        adc lo1
        sta ptrlo
        lda ptrhi
        adc hi1
        sta ptrhi
        bra @commit
@udp:   lda #8                 ; the datagram is IP(4), port(2), length(2) and its data
        sta cnt
        lda ptrhi
        pha
        lda ptrlo
        pha
        lda #<peer
        sta dst
        lda #>peer
        sta dst+1
        jsr rx_copy            ; ptr is past the header
        pla
        sta needlo             ; the pointer before it
        pla
        sta needhi
        clc                    ; total = 8 + length, at most what the chip has
        lda peer+7
        adc #8
        tay
        lda peer+6
        adc #0
        tax                    ; X:Y = total
        cpx hi1
        bcc @fits
        bne @all
        cpy lo1
        bcc @fits
        beq @fits
@all:   ldx hi1                ; a damaged header: all there is
        ldy lo1
@fits:  clc
        tya
        adc needlo
        sta ptrlo
        txa
        adc needhi
        sta ptrhi
@commit: lda #$28
        jsr putptr
        lda #$40
        jmp command

found:  .byte "W5100 slot "
found_slot: .byte '0',0
none:   .byte "no W5100 found",0
oldmr:  .byte 0
oldhi:  .byte 0
oldlo:  .byte 0
val1:   .byte 0
val2:   .byte 0
val3:   .byte 0
scan:   .byte 0
ah:     .byte 0
al:     .byte 0
operation: .byte 0
err:    .byte 0
hi1:    .byte 0
lo1:    .byte 0
ptrhi:  .byte 0
ptrlo:  .byte 0
ringbase: .byte 0
needlo: .byte 0
needhi: .byte 0
cnt:    .byte 0
tmp:    .byte 0
dst:    .word 0
; mailbox layout begins with slot, followed by the default bench profile.
mailbox: .byte 0
config: .byte 10,42,0,1, 255,255,255,0, 2,$A2,$2E,$19,$83,$01, 10,42,0,2
mode:   .byte 0                 ; 1 TCP, 2 UDP
local_port: .word 0             ; network byte order
remote: .res 6                  ; destination IPv4, port, network byte order
buffer: .word 0                 ; main-memory buffer, not an LC or I/O address
length: .byte 0                 ; requested transfer, 0..255
actual: .byte 0                 ; bytes received
peer:   .res 8                  ; UDP source IP, port and length
socket_state: .byte 0           ; opcode 6: Sn_SR
socket_irq:   .byte 0           ; opcode 6: Sn_IR
reason: .byte 0                 ; why the last call failed (R_*), 0 after a success
drv_end:
