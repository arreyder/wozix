; W5100 indirect-bus driver, linked in shared LC RAM. See w5100-abi.md.
        .setcpu "65C02"
        .include "drv.inc"
        .include "../bulkio.inc"

; Why a call fails (mailbox reason byte; 0 after a success)
R_ABSENT  = 1                   ; no W5100 was found at boot
R_BADOP   = 2                   ; no such operation
R_BADBUF  = 3                   ; the buffer is not main memory below $C000, or does not fit there
R_STATE   = 4                   ; the socket is not in a state that allows it (mode, OPEN, connection)
R_NOSPACE = 5                   ; the TX ring has less room than the send needs
R_TIMEOUT = 6                   ; a command was not accepted, or a register would not hold still
R_REFUSED = 7                   ; a receive that stays pending: too big for the buffer or malformed

        .include "sock.inc"

SK_SOCKETS = 4
SK_CAP     = 512                ; TCP bytes one call moves: bounds time to the next syscall exit
SK_UDP_CAP = 2048               ; UDP datagram bytes one call moves: a datagram goes whole.
                                ; The chip's 2 KiB socket ring bounds what can be queued;
                                ; a2flash DATA (1034) fits a drained ring (A2-1296).

SKF_WASUP = $01                 ; the socket has been connected
SKF_PEND  = $02                 ; a SEND is not yet acknowledged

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
        ldx #4
:       asl a
        dex
        bne :-
        clc
        adc #$84
@stubs: sta get_mr+1,x
        sta put_mr+1,x
        inc a
        inx
        inx
        inx
        inx
        inx
        inx
        inx
        inx
        cpx #32
        bne @stubs
        dec a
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
; A card that reads $A2 at +5 is an A2CoGS (its ID), where +4 is CONTROL and a write of the
; mode byte below would soft-reset it: nothing is written to it. (A W5100 has its address
; high byte there, $00 after a reset and never $A2 in its 32 KB of registers and buffers.)
probe:  jsr get_hi
        cmp #$A2
        beq @miss
        jsr get_mr
        and #$7F               ; never write the reset bit
        pha                    ; save MR, HI on the stack; LO in Y
        jsr get_hi
        pha
        jsr get_lo
        tay
        lda #3
        jsr put_mr
        lda #0
        jsr put_hi
        lda #$17
        jsr put_lo
        ldx #0
@vals:  jsr get_dat
        sta val1,x
        inx
        cpx #3
        bne @vals
        pla
        jsr put_hi
        tya
        jsr put_lo
        pla
        jsr put_mr
        ldx #0
@checks: lda val1,x
        cmp expect,x
        bne @miss
        inx
        cpx #3
        bne @checks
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
        lda SK_HOOK+1          ; the first socket driver keeps the hook
        bne :+
        lda #<sk_entry
        sta SK_HOOK
        lda #>sk_entry
        sta SK_HOOK+1
:       lda scan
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
putreg: pha
        txa
        jsr sockaddr
        pla
        bra writereg

; A=operation. Caller keeps LC main RAM mapped and holds exclusive W5100
; ownership. No zero page is borrowed; IRQs retain their incoming state.
; Result A=0/C clear on success, A=1/C set on an error or timeout, and the
; mailbox's reason byte says which.
entry:  php
        sei
        ldx sk_busy
        beq :+
        plp
        lda #1
        sec
        rts
:       inc sk_busy
        plp                     ; keep the diagnostic caller's IRQ policy
        php
        sta operation
        cld
        ldx #4                  ; the mailbox's operations are socket 0's
        stx sockpage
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
        jsr readreg2
        sta socket_state
        lda #2
        jsr readreg2
        sta socket_irq
        clc
@finish:
        lda #0
        rol a                   ; carry from operation becomes 0/1
        stz sk_busy
        plp                     ; restore caller's I and decimal flags
        cmp #0
        beq @ok
        sec
        rts
@ok:    clc
        rts

; A socket's registers are at $0400 + $100 * n (sockpage = 4 + n). A=register offset.
sockaddr:
        sta al
        lda sockpage
        sta ah
        rts
addrreg:
        jsr sockaddr
        jmp address
readreg2:
        jsr sockaddr
        jmp readreg

; Issue A as Sn_CR and wait a bounded 256 reads for the hardware to accept it.
command:
        ldx #1
        jsr putreg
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
        bcc @bad
        cmp #4
        bcs @bad
@valid: lda #$10
        jsr command
        bcs @out
        ldx #0
        lda mode
        jsr putreg
        ldx #$14               ; Sn_PROTO = 1 (ICMP); IPRAW only, ignored elsewhere
        lda #1
        jsr putreg
        lda #4
        jsr addrreg
        lda local_port
        jsr put_dat
        lda local_port+1
        jsr put_dat
        lda #$0C
        jsr addrreg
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
        jsr readreg2
        ldx mode
        cpx #1
        bne @udp
        cmp #$13               ; SOCK_INIT
        beq @ok
        bra @bad
@udp:   and #$0F               ; SOCK_UDP $22 and SOCK_IPRAW $32 both end in 2
        cmp #2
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
        jsr readreg2
        ldx mode
        dex
        dex
        cpx #2
        bcc @udp
        cmp #$17                ; SOCK_ESTABLISHED
        beq @yes
        cmp #$1C                ; SOCK_CLOSE_WAIT
        beq @yes
        bra @no
@udp:   and #$0F                ; SOCK_UDP $22 / SOCK_IPRAW $32
        cmp #2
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
        ldx #2                 ; clear prior SEND_OK and TIMEOUT bits
        lda #$18
        jsr putreg
        lda #$20               ; SEND is queued; completion is asynchronous
        jmp command
send_ok:    clc
        rts
send_bad:   sec
        rts

; Mailbox socket mode -> its datagram header (A2-1636). Carry set: a datagram socket,
; X = hdrlen = 8 (UDP) or 6 (IPRAW). Carry clear: Z set for TCP, clear for no socket.
dg_hdr: ldx #8
        lda mode
        cmp #2
        beq dg_set
        ldx #6
        cmp #3
        beq dg_set
        cmp #1
        clc
        rts
dg_set: stx hdrlen
        sec
        rts

; Copy the hdrlen-byte datagram header at the ring pointer to peer; X = hdrlen after.
dg_peer: lda hdrlen
        sta cnt
        lda #<peer
        sta dst
        lda #>peer
        sta dst+1
        jsr rx_copy
        ldx hdrlen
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
        jsr dg_hdr             ; X = datagram header length, Z: TCP
        bcs recv_udp
        beq @arm
        bra recv_state
@arm:   lda length             ; TCP/IPRAW: min(available, caller's capacity)
        ldx hi1
        bne recv_setlen
        cmp lo1
        bcc recv_setlen
        lda lo1
recv_setlen: sta actual
        bra recv_copy
; UDP header: IP(4), port(2), length(2); IPRAW (A2-1636, W5100 datasheet 5.2.3): IP(4),
; length(2). X = its length; the length word is its last two bytes.
recv_udp:   lda hi1
        bne recv_hdr
        cpx lo1
        beq recv_hdr
        bcs recv_bad
recv_hdr:   jsr dg_peer
        lda peer-2,x           ; mailbox supports packets up to 255 bytes
        bne recv_bad
        lda peer-1,x
        cmp length
        bcc :+
        beq :+
        bra recv_bad
:       sta actual
        clc
        adc hdrlen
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
        jsr dg_hdr
        bcs @udp
        bne recv_state
@tcpdrop: lda ptrlo            ; TCP/IPRAW: the pointer to the end of what is there
        clc
        adc lo1
        sta ptrlo
        lda ptrhi
        adc hi1
        sta ptrhi
        bra @commit
@udp:   lda ptrhi              ; the datagram is its header (X bytes) and its data
        pha
        lda ptrlo
        pha
        jsr dg_peer            ; ptr is past the header
        pla
        sta needlo             ; the pointer before it
        pla
        sta needhi
        clc                    ; total = header + length, at most what the chip has
        lda peer-1,x
        adc hdrlen
        tay
        lda peer-2,x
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

; ---------------------------------------------------------------- kernel sockets (A2-982)
; A = SKOP_*, X = the handle. The kernel calls with interrupts masked, ALTZP, RAMRD and
; RAMWRT main, the card reading and writing this LC bank. Carry clear: success. Carry set:
; A = the error byte.
sk_entry:
        php
        sei
        ldy sk_busy
        beq :+
        plp
        lda #SKE_AGAIN
        sec
        rts
:       inc sk_busy
        cld
        sta sk_op
        stx sk_n
        cli                     ; main IRQs service devices and defer task switches
        lda mailbox
        beq @nochip
        lda #3                  ; indirect bus with auto-increment
        jsr put_mr
        lda sk_op
        cmp #SKOP_OPEN
        beq @open
        cmp #SKOP_LISTEN
        beq @listen
        ldx sk_n
        cpx #SK_SOCKETS
        bcs @server
        jsr sk_page
        lda sk_op
        beq @stat
        cmp #SKOP_READ
        beq @read
        cmp #SKOP_WRITE
        beq @write
        cmp #SKOP_CLOSE
        beq @close
@inval: lda #SKE_INVAL
        bra @fail
@nochip: lda #SKE_IO
@fail:  stz sk_busy
        plp
        sec
        rts
@server: cpx #2*SK_SOCKETS
        bcs @inval
        txa
        sec
        sbc #SK_SOCKETS
        sta sk_l
        tax
        lda ls_live,x
        beq @inval
        lda sk_op
        beq @lstat
        cmp #SKOP_ACCEPT
        beq @accept
        cmp #SKOP_CLOSE
        bne @inval              ; a listener is not read or written
        jsr ls_close
        stz ls_live,x
        bra @done
@open:  jsr sk_open
        bra @done
@listen: jsr ls_listen
        bra @done
@lstat: jsr ls_stat
        bra @done
@accept: jsr ls_accept
        bra @done
@stat:  jsr sk_stat
        bra @done
@read:  jsr sk_read
        bra @done
@write: jsr sk_write
        bra @done
@close: jsr sk_close
@done:  bcs @fail
        stz sk_busy
        plp
        clc
        rts

; The register page of socket X.
sk_page:
        txa
        clc
        adc #4
        sta sockpage
        rts

; A socket nobody holds, in X and sk_n with its page set. A closed one is preferred, then
; one whose data has all been acknowledged (closing it loses nothing), and then, for
; A = 0, any. Carry set: none.
sk_find:
        sta sk_strict
        stz sk_n
        lda #$FF
        sta sk_pick
        sta sk_any
@scan:  ldx sk_n
        lda sk_used,x
        bne @next
        jsr sk_page
        lda #3                  ; Sn_SR
        jsr readreg2
        beq @take
        ldx sk_n
        stx sk_any
        lda #$20                ; Sn_TX_FSR: all 2 KiB free is all acknowledged
        jsr sk_size
        bcs @next
        lda lo1
        bne @next
        lda hi1
        cmp #8
        bne @next
        lda sk_n
        sta sk_pick
@next:  inc sk_n
        lda sk_n
        cmp #SK_SOCKETS
        bcc @scan
        ldx sk_pick
        bpl @got
        lda sk_strict
        bne @none
        ldx sk_any
        bpl @got
@none:  sec
        rts
@got:   stx sk_n
@take:  ldx sk_n
        jsr sk_page
        clc
        rts

; Forget the socket's old events and set it up: mode A (1 TCP, 2 UDP), nothing pending.
sk_fresh:
        sta mode
        ldx #2                  ; Sn_IR
        lda #$1F
        jsr putreg
        ldx sk_n
        stz sk_flags,x
        lda mode
        sta sk_proto,x
        rts

sk_open:
        lda SK_PROTO
        beq @inval
        cmp #4
        bcs @inval
        lda #0
        jsr sk_find
        bcs @nfile
        lda SK_PROTO
        jsr sk_fresh
        lda SK_LPORT
        ora SK_LPORT+1
        bne @port
        inc sk_eph+1            ; an ephemeral port, 49152 and up
        bne :+
        inc sk_eph
        bne :+
        lda #$C0
        sta sk_eph
:       lda sk_eph
        sta local_port
        lda sk_eph+1
        sta local_port+1
        bra @peer
@port:  lda SK_LPORT
        sta local_port
        lda SK_LPORT+1
        sta local_port+1
@peer:  ldx #5
:       lda SK_RADDR,x
        sta remote,x
        dex
        bpl :-
        jsr socket_open         ; CLOSE, mode, ports, peer, OPEN, and the state checked
        bcs @io
        ldx sk_n
        lda sk_proto,x
        cmp #1
        bne @ok
        lda #4                  ; CONNECT: the caller sees it through poll
        jsr command
        bcs @io
@ok:    ldx sk_n
        inc sk_used,x
        txa
        clc
        rts
@io:    lda #$10
        jsr command
        lda #SKE_IO
        sec
        rts
@inval: lda #SKE_INVAL
        sec
        rts
@nfile: lda #SKE_NFILE
        sec
        rts

; ---------------------------------------------------------------- listeners (A2-986)
; The chip has no accept queue: a socket in LISTEN becomes the connection. So a listener is
; the driver's own: a port and whichever socket is listening for it (ls_sock, $FF: none).
; accept() hands that socket to the caller and listens on another. With none to be had the
; listener is deaf until one is free; poll and accept try again.

; Give listener sk_l a socket and listen on it. A as for sk_find. Carry set: none.
; Register contract (DRV-01): ls_arm, ls_pending, ls_listen, ls_disarm, ls_accept
; and ls_close all preserve X == sk_l on every path used by their callers
; (ls_listen's @live inc ls_live,x, ls_disarm's sta ls_sock,x, ls_accept's
; ldx sk_l, and the listener dispatcher's stz ls_live,x after ls_close).  Only
; ls_arm's @fail tail may leave X at sk_n; every caller tests its carry and
; returns before touching an X-indexed listener table.
ls_arm: ldy ls_sock,x
        bmi @arm
        clc
        rts
@arm:   jsr sk_find
        bcs @out
        lda #1
        jsr sk_fresh
        ldx sk_l
        lda ls_hi,x
        sta local_port
        lda ls_lo,x
        sta local_port+1
        ldx #5
:       stz remote,x
        dex
        bpl :-
        jsr socket_open         ; to SOCK_INIT
        bcs @fail
        lda #2                  ; LISTEN
        jsr command
        bcs @fail
        ldx sk_n
        inc sk_used,x
        txa
        ldx sk_l
        sta ls_sock,x
        clc
@out:   rts
@fail:  lda #$10
        jsr command
        sec
        rts

ls_listen:
        lda SK_LPORT
        ora SK_LPORT+1
        beq @inval
        ldx #SK_SOCKETS-1
@slot:  lda ls_live,x
        beq @got
        dex
        bpl @slot
@nfile: lda #SKE_NFILE
        sec
        rts
@inval: lda #SKE_INVAL
        sec
        rts
@got:   stx sk_l
        lda SK_LPORT
        sta ls_hi,x
        lda SK_LPORT+1
        sta ls_lo,x
        lda #$FF
        sta ls_sock,x
        lda SK_MODE
        beq @armit
        lda #$FE
        sta ls_sock,x
        bra @live
@armit: lda #0
        jsr ls_arm
        bcs @nfile
@live:  inc ls_live,x
        txa
        clc
        adc #SK_SOCKETS
        rts

; Is a connection waiting on listener sk_l? Carry clear: yes, on socket sk_n. A socket
; whose handshake failed is put back to listening, and a deaf listener looks for one.
ls_pending:
        ldx sk_l
        lda ls_sock,x
        cmp #$FE
        beq @no                ; explicitly disarmed: stay deaf
        bcs @arm                ; only $FF: sockets 0-3 are below $FE (C clear)
        sta sk_n
        tax
        jsr sk_page
        jsr sk_look
        lda sk_sr
        cmp #$17                ; ESTABLISHED
        beq @yes
        cmp #$1C                ; CLOSE_WAIT: it came, spoke and left
        beq @yes
        cmp #$14                ; LISTEN, SYNSENT, SYNRECV: not yet
        bcc @again
        cmp #$17
        bcc @no
@again: ldx sk_n
        stz sk_used,x
        ldx sk_l
        lda #$FF
        sta ls_sock,x
@arm:   lda #1                  ; only a socket that loses nothing
        jsr ls_arm
@no:    sec
        rts
@yes:   clc
        rts

ls_stat:
        lda SK_MODE
        beq ls_stat_n
        cmp #2
        beq @arm
        cmp #3
        beq @disarm
        lda #SKE_INVAL
        sec
        rts
@arm:   lda #1
        jmp ls_arm
@disarm: jmp ls_disarm
ls_stat_n:
        jsr ls_pending
        lda #0
        bcs :+
        lda #SKS_IN
:       clc
        rts

; Explicit disarm: close the armed listener socket (if any) and mark the
; listener deaf so ls_pending does not auto-arm it (A2-3525).
ls_disarm:
        jsr ls_close            ; returns X == sk_l (reloads after sk_close)
        lda #$FE
        sta ls_sock,x
        rts

ls_accept:
        jsr ls_pending
        bcc @take
        lda #SKE_AGAIN
        rts                     ; (the carry is still set)
@take:  ldx sk_l
        lda sk_n
        pha
        lda SK_MODE
        beq @auto
        lda #$FE
        sta ls_sock,x
        bra @out
@auto:  lda #$FF
        sta ls_sock,x           ; the socket is the connection's now
        lda #1
        jsr ls_arm              ; listen again at once, if there is a socket for it
@out:   pla
        clc
        rts

ls_close:
        ldx sk_l
        lda ls_sock,x
        bmi @done
        sta sk_n
        tax
        jsr sk_page
        jsr sk_close            ; a connection nobody accepted gets its FIN
        ldx sk_l
        lda #$FF
        sta ls_sock,x
@done:  clc
        rts

; Sn_SR in sk_sr, Sn_IR in sk_ir; SEND_OK acknowledged. Notes that the socket was up.
sk_look:
        lda #3
        jsr readreg2
        sta sk_sr
        lda #2
        jsr readreg2
        sta sk_ir
        ldx sk_n
        and #$10                ; SEND_OK: the last send is done
        beq :+
        lda sk_flags,x
        and #<~SKF_PEND
        sta sk_flags,x
        lda #$10
        jsr writereg            ; (the address is still Sn_IR)
:       lda sk_sr
        cmp #$17                ; ESTABLISHED
        beq @up
        cmp #$1C                ; CLOSE_WAIT
        bne @out
@up:    ldx sk_n
        lda sk_flags,x
        ora #SKF_WASUP
        sta sk_flags,x
@out:   rts

; Sn_RX_RSR (A = $26) or Sn_TX_FSR (A = $20) in hi1:lo1; A = their OR. Carry set: the
; register would not hold still.
sk_size:
        jsr stable16
        bcs @bad
        lda hi1
        ora lo1
        clc
        rts
@bad:   lda #SKE_IO
        sec
        rts

sk_stat:
        jsr sk_look
        stz sk_st
        lda #$26
        jsr sk_size
        bcc @sized
        rts
@sized: beq :+
        lda #SKS_IN
        tsb sk_st
:       ldx sk_n
        lda sk_proto,x
        cmp #2
        bcs @udp
        lda sk_ir
        and #$08                ; TIMEOUT
        beq :+
        lda #SKS_ERR|SKS_TIMEO|SKS_IN
        tsb sk_st
:       lda sk_sr
        cmp #$17
        beq @open
        cmp #$1C
        beq @peerfin
        cmp #$00
        beq @closed
        cmp #$18                ; FIN_WAIT, CLOSING, TIME_WAIT, LAST_ACK: the end
        bcc @ready              ; INIT, LISTEN, SYNSENT, SYNRECV: not yet
        lda #SKS_IN|SKS_HUP
        tsb sk_st
        bra @ready
@closed: lda #SKS_IN|SKS_HUP
        tsb sk_st
        ldx sk_n
        lda sk_flags,x
        and #SKF_WASUP
        bne @ready
        lda #SKS_ERR            ; never connected: refused, or timed out
        tsb sk_st
        bra @ready
@peerfin: lda #SKS_IN|SKS_HUP
        tsb sk_st
@open:  lda #SKS_CONN
        tsb sk_st
        bra @room
@udp:   lda sk_sr
        and #$0F                ; SOCK_UDP $22 / SOCK_IPRAW $32
        cmp #2
        beq @room
        lda #SKS_ERR|SKS_IN
        tsb sk_st
        bra @ready
@room:  ldx sk_n
        lda sk_flags,x
        and #SKF_PEND
        bne @ready
        lda #$20
        jsr sk_size
        bcs @out
        beq @ready
        lda #SKS_OUT
        tsb sk_st
@ready: lda sk_st
        clc
@out:   rts

; The caller's buffer, SK_LEN bytes, must lie in $0200..$BFFF; sk_want = the lesser of
; SK_LEN and the cap for this socket's protocol (SK_CAP TCP, SK_UDP_CAP UDP:
; a UDP write must move its whole datagram or it is refused as EINVAL).
; Carry set: it does not.
sk_checkbuf:
        lda SK_BUF+1
        cmp #2
        bcc @bad
        cmp #$C0
        bcs @bad
        clc
        lda SK_BUF
        adc SK_LEN
        tax
        lda SK_BUF+1
        adc SK_LEN+1
        bcs @bad
        cmp #$C0
        bcc @ok
        bne @bad
        cpx #0
        bne @bad
@ok:    lda SK_LEN
        sta sk_want
        lda SK_LEN+1
        sta sk_want+1
        ldx sk_n
        lda sk_proto,x
        cmp #2
        bcs @udpcap
        lda #<SK_CAP
        ldy #>SK_CAP
        bra @capset
@udpcap: lda #<SK_UDP_CAP
        ldy #>SK_UDP_CAP
@capset: sta needlo
        sty needhi
        lda sk_want+1
        cmp needhi
        bcc @done
        bne @cap
        lda sk_want
        cmp needlo
        bcc @done
@cap:   lda needlo
        sta sk_want
        lda needhi
        sta sk_want+1
@done:  clc
        rts
@bad:   lda #SKE_INVAL
        sec
        rts

; sk_want = the lesser of sk_want and hi1:lo1
sk_min: lda hi1
        cmp sk_want+1
        bcc @take
        bne @out
        lda lo1
        cmp sk_want
        bcs @out
@take:  lda lo1
        sta sk_want
        lda hi1
        sta sk_want+1
@out:   rts

sk_nothing:                     ; a read or a write of no bytes, or the end of a stream
        stz SK_LEN
        stz SK_LEN+1
        clc
        rts

sk_read:
        lda SK_LEN
        ora SK_LEN+1
        beq sk_nothing
        jsr sk_checkbuf
        bcs @out
        jsr sk_look
        lda #$26
        jsr sk_size
        bcs @out
        bne @data
        ; nothing buffered: the end, a failure, or wait
        ldx sk_n
        lda sk_proto,x
        cmp #2
        bcs @udpidle
        lda sk_ir
        and #$08
        bne @io
        lda sk_sr
        beq @closed
        cmp #$18
        bcc @again              ; INIT .. ESTABLISHED ($17): not yet
        bra sk_nothing          ; the peer has closed
@closed: lda sk_flags,x
        and #SKF_WASUP
        beq @io
        bra sk_nothing
@udpidle: lda sk_sr
        and #$0F                ; SOCK_UDP $22 / SOCK_IPRAW $32
        cmp #2
        bne @io
@again: lda #SKE_AGAIN
        sec
        rts
@io:    lda #SKE_IO
        sec
@out:   rts
@data:  lda #$28                ; Sn_RX_RD
        jsr getptr
        lda sk_n
        asl a
        asl a
        asl a
        ora #$60
        sta ringbase
        lda SK_BUF
        sta dst
        lda SK_BUF+1
        sta dst+1
        ldx sk_n
        lda sk_proto,x
        ldx #8                  ; UDP: IP(4), port(2), length(2), data
        cmp #2
        beq @udp
        ldx #6                  ; IPRAW (A2-1636): IP(4), length(2), the IP payload
        bcs @udp
        jsr sk_min              ; TCP: what is there, up to what was asked
        jsr sk_fill
        bra @commit
@udp:   stx hdrlen
        lda dst
        pha
        lda dst+1
        pha
        jsr dg_peer
        lda peer-2,x            ; the length word ends the header
        sta hi1
        lda peer-1,x
        sta lo1
        pla
        sta dst+1
        pla
        sta dst
        ; point this socket's destination at the sender (peer+0..5 = IP,
        ; port, as on the wire) so the next write replies to it, not only
        ; to the peer given at open (A2-1296). IPRAW: Sn_DIPR is the IP;
        ; Sn_DPORT gets the length word, which an IPRAW socket ignores.
        lda #$0C                ; Sn_DIPR
        jsr addrreg
        ldy #0
@peerputs: lda peer,y
        jsr put_dat
        iny
        cpy #6
        bne @peerputs
        jsr sk_min              ; what does not fit is lost, as recv() loses it
        sec
        lda lo1
        sbc sk_want
        sta sk_skip
        lda hi1
        sbc sk_want+1
        sta sk_skip+1
        jsr sk_fill
        clc                     ; past the rest of the datagram
        lda ptrlo
        adc sk_skip
        sta ptrlo
        lda ptrhi
        adc sk_skip+1
        sta ptrhi
@commit: lda #$28
        jsr putptr
        lda #$40                ; RECV
        jsr command
        bcc :+
        lda #SKE_IO             ; (the carry stays set)
:       rts

; sk_want bytes (0..SK_CAP) from the ring into the caller's bank; SK_LEN = how many.
sk_fill:
        lda sk_want
        sta SK_LEN
        lda sk_want+1
        sta SK_LEN+1
@more:  jsr sk_chunk
        beq @done
        jsr sk_map
        lda #BULK_WRITE_AUX
        sta BULK_MODE
        sta $C005
        cli
        jsr rx_copy
        jsr sk_unmap
        clc
        lda dst
        adc cnt
        sta dst
        bcc @more
        inc dst+1
        bra @more
@done:  rts

; cnt = the next burst of sk_want, at most 255; sk_want less it. Z: nothing left.
sk_chunk:
        lda sk_want+1
        beq @last
        lda #255
        sta cnt
        sec
        lda sk_want
        sbc #255
        sta sk_want
        bcs :+
        dec sk_want+1
:       lda cnt
        rts
@last:  lda sk_want
        sta cnt
        stz sk_want
        cmp #0
        rts

; The caller's bank for the burst. 80STORE off: with it on, RAMRD and RAMWRT do not govern
; the text and hi-res pages.
sk_map: sei
        lda $C018
        sta sk_80
        sta $C000
        lda SK_BANK
        sta BULK_BANK
        sta $C073
        rts
sk_unmap:
        sei
        sta $C002
        sta $C004
        stz BULK_MODE
        cli
        bit sk_80
        bpl :+
        sta $C001
:       rts

sk_write:
        lda SK_LEN
        ora SK_LEN+1
        bne :+
        jmp sk_nothing
:       jsr sk_checkbuf
        bcc :+
        rts
:       jsr sk_look
        ldx sk_n
        lda sk_proto,x
        cmp #2
        bcs @udp
        lda sk_ir
        and #$08
        bne @io
        lda sk_sr
        cmp #$17
        beq @ready
        cmp #$1C
        beq @ready
        cmp #0
        beq @closed
        cmp #$18
        bcc @again              ; still connecting
        bra @pipe
@closed: lda sk_flags,x
        and #SKF_WASUP
        beq @io
@pipe:  lda #SKE_PIPE
        sec
        rts
@udp:   lda sk_sr
        and #$0F                ; SOCK_UDP $22 / SOCK_IPRAW $32
        cmp #2
        bne @pipe
        lda SK_LEN+1            ; a datagram goes whole or not at all
        cmp sk_want+1
        bne @inval
        lda SK_LEN
        cmp sk_want
        bne @inval
@ready: jsr sk_sent             ; the send before this one
        bcs @out
        lda #$20
        jsr sk_size
        bcs @out
        beq @again
        ldx sk_n
        lda sk_proto,x
        cmp #2
        bcc @tcp
        lda hi1                 ; UDP/IPRAW: room for all of it
        cmp sk_want+1
        bcc @again
        bne @copy
        lda lo1
        cmp sk_want
        bcc @again
        bra @copy
@inval: lda #SKE_INVAL
        sec
        rts
@again: lda #SKE_AGAIN
        sec
        rts
@io:    lda #SKE_IO
        sec
@out:   rts
@tcp:   jsr sk_min
@copy:  lda #$24                ; Sn_TX_WR
        jsr getptr
        lda sk_n
        asl a
        asl a
        asl a
        ora #$40
        sta ringbase
        lda SK_BUF
        sta buffer
        lda SK_BUF+1
        sta buffer+1
        lda sk_want
        sta SK_LEN
        lda sk_want+1
        sta SK_LEN+1
@more:  jsr sk_chunk
        beq @send
        jsr sk_map
        lda #BULK_READ_AUX
        sta BULK_MODE
        sta $C003
        cli
        jsr tx_copy
        jsr sk_unmap
        clc
        lda buffer
        adc cnt
        sta buffer
        bcc @more
        inc buffer+1
        bra @more
@send:  lda #$24
        jsr putptr
        lda #2                  ; SEND_OK and TIMEOUT from before
        jsr sockaddr
        lda #$18
        jsr writereg
        lda #$20                ; SEND
        jsr command
        bcs @io
        ldx sk_n
        lda sk_flags,x
        ora #SKF_PEND
        sta sk_flags,x
        clc
        rts

; The chip takes one SEND at a time. Wait a little for the last to be acknowledged (a LAN
; peer answers well inside this); past that the caller sleeps and tries again.
sk_sent:
        ldx sk_n
        lda sk_flags,x
        and #SKF_PEND
        beq @ok
        lda #64
        sta sk_spin
@again: jsr sk_look
        ldx sk_n
        lda sk_flags,x
        and #SKF_PEND
        beq @ok
        lda sk_ir
        and #$08
        bne @io
        dec sk_spin
        bne @again
        lda #SKE_AGAIN
        sec
        rts
@io:    lda #SKE_IO
        sec
        rts
@ok:    clc
        rts

; A connected stream is closed with a FIN (DISCON); anything else is just closed.
sk_close:
        jsr sk_look
        ldx sk_n
        stz sk_used,x
        stz sk_flags,x
        lda sk_proto,x
        stz sk_proto,x
        cmp #1
        bne @hard
        lda sk_sr
        cmp #$17
        beq @fin
        cmp #$1C
        bne @hard
@fin:   lda #$08
        bra :+
@hard:  lda #$10
:       jsr command
        clc                     ; the descriptor is gone whatever the chip said
        rts

found:  .byte "W5100 slot "
found_slot: .byte '0',0
none:   .byte "no W5100 found",0
expect: .byte $07,$D0,$08
val1:   .byte 0
val2:   .byte 0
val3:   .byte 0
scan:   .byte 0
ah:     .byte 0
al:     .byte 0
operation: .byte 0
hi1:    .byte 0
lo1:    .byte 0
ptrhi:  .byte 0
ptrlo:  .byte 0
ringbase: .byte 0
needlo: .byte 0
needhi: .byte 0
cnt:    .byte 0
hdrlen: .byte 0                 ; datagram RX header: 8 UDP, 6 IPRAW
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
sockpage: .byte 4               ; the register page of the socket in hand
sk_busy: .byte 0                ; shared indirect bus and driver scratch
sk_op:  .byte 0
sk_n:   .byte 0
sk_pick: .byte 0
sk_any: .byte 0
sk_strict: .byte 0
sk_l:   .byte 0                 ; the listener in hand
sk_used: .res SK_SOCKETS        ; held by a connection or a listener
ls_live: .res SK_SOCKETS
ls_sock: .res SK_SOCKETS
ls_hi:  .res SK_SOCKETS         ; the port, network byte order
ls_lo:  .res SK_SOCKETS
sk_sr:  .byte 0
sk_ir:  .byte 0
sk_st:  .byte 0
sk_80:  .byte 0
sk_spin: .byte 0
sk_want: .word 0
sk_skip: .word 0
sk_eph: .byte $C0, 0            ; network byte order, counting up from 49152
sk_flags: .res SK_SOCKETS
sk_proto: .res SK_SOCKETS
drv_end:
