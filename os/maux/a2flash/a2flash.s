; a2flash (A2-958): write a disk image to a SmartPort unit in slot 5 as it arrives over the
; Uthernet II, on the W5100's socket 1 (UDP, port 6504). tools/a2flash.py is the other end;
; docs/architecture/a2flash.md has the protocol.
;
; Loaded at $4000. $4000 runs it on its own (a payload of a2pxe); $4003 is a subroutine
; (a2bench's RUN) that returns a status in A. It relies on the W5100 as a2pxe and a2bench
; leave it: our address set, 2 KB of buffer for each socket. Socket 0 is not touched.
;
; 1,024 bytes a datagram, two blocks. An ACK goes back as soon as a datagram has checked and
; before it is written, so the next one crosses the wire while the disk is busy.
        .setcpu "65C02"

SPSLOT    = 5
PX_INFO   = $0380               ; a2pxe's netboot block: 'A2PX', the W5100's slot
COUT      = $FDED
KBD       = $C000
KBDSTRB   = $C010

BUF       = $5000               ; 1,024 bytes
CRCHI     = $5400               ; CRC-16/CCITT-FALSE, a table of 256 in two halves
CRCLO     = $5500

; socket 1's registers and buffers
S1_MR     = $0500
S1_CR     = $0501
S1_IR     = $0502
S1_SR     = $0503
S1_PORT   = $0504
S1_DIPR   = $050C
S1_DPORT  = $0510
S1_TX_WR  = $0524
S1_RX_RSR = $0526
S1_RX_RD  = $0528
TXBASE    = $4800
RXBASE    = $6800
MYPORT    = 6504
SOCK_UDP  = $22

; what an 'E' answer says
E_FRAME   = 1
E_UNIT    = 2                   ; unit 0, or unit 1 without being told it may
E_NODEV   = 3
E_SIZE    = 4
E_WRITE   = 5
E_SEQ     = 6
E_CRC     = 7
E_PROT    = 8
E_STATE   = 9

; how it ends (A from $4003)
X_OK      = 0
X_NOSP    = 1                   ; no SmartPort in slot 5
X_NOW5    = 2                   ; no W5100 as expected
X_SOCK    = 3
X_TIMEOUT = 4
X_ABORT   = 5                   ; Esc
X_WRITE   = 6                   ; a block would not write

ST_IDLE   = 0
ST_DATA   = 1
ST_DONE   = 2
FL_UNIT1  = 1                   ; START's flags
FL_NOCRC  = 2

; zero page: none of SmartPort's $40-$4F
ptr       = $06                 ; 2
crcl      = $EB
crch      = $EC
rdp       = $ED                 ; 2: where in the receive ring we are (the chip's pointer)
cnt       = $FA                 ; 2
dst       = $FC                 ; 2
usecrc    = $FE
upto      = $FF

; A SmartPort card may trash zero page well beyond the $40-$4F the protocol names; the lab's test
; card writes $20-$4F and $60-$9F. $20-$39 is COUT's: the window, the cursor and CSW (a2bench's
; hook, when it ran us). Our copy of it is current whenever no one is inside COUT.
ZPSCR     = $20
ZPSCRN    = 26

.macro  CRCBYTE                 ; A = the byte: crc = crc << 8 ^ T[crc >> 8 ^ A]
        eor crch
        tax
        lda CRCHI,x
        eor crcl
        sta crch
        lda CRCLO,x
        sta crcl
.endmacro

        .segment "CODE"
        jmp standalone          ; $4000
callable:                       ; $4003
        php
        sei
        cld
        jsr zpkeep
        jsr flash
        jsr zpback
        plp
        rts

standalone:
        sei
        cld
        ldx #$FF
        txs
        jsr zpkeep
        jsr flash
        jsr zpback              ; the monitor and the reset handler find the screen as it was
        ldx #<m_keys
        ldy #>m_keys
        jsr print
        sta KBDSTRB
@key:   lda KBD
        bpl @key
        sta KBDSTRB
        and #$DF
        cmp #$D2                ; R
        bne @m
        jmp ($FFFC)
@m:     cmp #$CD                ; M
        bne @key
        jmp $FF69

; ---- the session ------------------------------------------------------------
flash:  ldx #<m_banner
        ldy #>m_banner
        jsr print
        lda $C501               ; a SmartPort: $Cn01=$20 $Cn03=$00 $Cn05=$03 $Cn07=$00
        cmp #$20
        bne @nosp
        lda $C503
        bne @nosp
        lda $C505
        cmp #$03
        bne @nosp
        lda $C507
        beq @sp
@nosp:  ldx #<m_nosp
        ldy #>m_nosp
        jsr print
        lda #X_NOSP
        rts
@sp:    lda $C5FF               ; the SmartPort entry is the ProDOS entry + 3
        clc
        adc #3
        sta spcall+1
        lda #$C0+SPSLOT
        sta spcall+2
        ; the W5100: where a2pxe found it, else slot 3
        ldx #3
        lda PX_INFO
        cmp #'A'
        bne @slot
        lda PX_INFO+1
        cmp #'2'
        bne @slot
        lda PX_INFO+2
        cmp #'P'
        bne @slot
        lda PX_INFO+3
        cmp #'X'
        bne @slot
        ldx PX_INFO+4
@slot:  txa
        jsr patch_w5
        lda #3                  ; indirect, address auto-increment
        jsr w_mode
        ldx #<$0017             ; RTR and RCR as after a reset, 2 KB a socket
        lda #>$0017
        jsr w_addr
        jsr w_get
        cmp #$07
        bne @now5
        jsr w_get
        cmp #$D0
        bne @now5
        jsr w_get
        cmp #$08
        bne @now5
        ldx #<$001A
        lda #>$001A
        jsr w_addr
        jsr w_get
        cmp #$55
        bne @now5
        jsr w_get
        cmp #$55
        beq @w5
@now5:  ldx #<m_now5
        ldy #>m_now5
        jsr print
        lda #X_NOW5
        rts
@w5:    jsr make_table
        ; socket 1: UDP on MYPORT
        lda #$10                ; CLOSE
        jsr s1_command
        ldx #<S1_MR
        lda #>S1_MR
        jsr w_addr
        lda #2
        jsr w_put
        ldx #<S1_PORT
        lda #>S1_PORT
        jsr w_addr
        lda #>MYPORT
        jsr w_put
        lda #<MYPORT
        jsr w_put
        lda #$01                ; OPEN
        jsr s1_command
        ldx #<S1_SR
        lda #>S1_SR
        jsr w_addr
        jsr w_get
        cmp #SOCK_UDP
        beq @open
        ldx #<m_sock
        ldy #>m_sock
        jsr print
        lda #X_SOCK
        rts
@open:  stz state               ; (a second run without a new load starts afresh)
        stz sticky
        stz detail
        stz flags
        ldx #<m_listen
        ldy #>m_listen
        jsr print

session:
        jsr wait_packet
        bcc @got
        jmp leave               ; A = why
@got:   jsr receive
        bcs session             ; not a frame of ours, or one already answered
        lda fhdr+2
        cmp #'D'
        bne @notd
        jmp do_data
@notd:  cmp #'S'
        bne @nots
        jmp do_start
@nots:  cmp #'F'
        bne session
        jmp do_finish

; how the session ends: A = status
leave:  pha
        lda state
        cmp #ST_DONE
        bne @say
        pla                     ; silence after FINISH is how it should end
        lda #X_OK
        pha
@say:   lda #$10
        jsr s1_command
        ldx #<m_end
        ldy #>m_end
        jsr print
        pla
        pha
        ora #'0'
        jsr putc
        lda #$0D
        jsr putc
        pla
        rts

; ---- START: unit, flags, first block, blocks --------------------------------
do_start:
        lda fhdr+6
        cmp #6
        beq @len
        lda #E_FRAME
        jmp refuse
@len:   lda small
        sta unit
        lda small+1
        sta flags
        lda unit
        beq @unit               ; 0 is the controller, not a disk
        cmp #1
        bne @status
        lda flags               ; unit 1 holds what booted the machine: only when told
        and #FL_UNIT1
        bne @status
@unit:  lda #E_UNIT
        jmp refuse
@status:
        lda unit
        sta stparm+1
        lda #0                  ; SmartPort STATUS
        sta spcmd
        lda #<stparm
        sta spwhich
        lda #>stparm
        sta spwhich+1
        jsr spcall
        bcc @here
        sta detail
        lda #E_NODEV
        jmp refuse
@here:  lda statbuf             ; bit 6 write allowed, bit 2 write protected
        and #$44
        cmp #$40
        beq @writable
        lda #E_PROT
        jmp refuse
@writable:
        lda small+2
        sta first
        lda small+3
        sta first+1
        lda small+4
        sta blocks
        lda small+5
        sta blocks+1
        ora blocks
        beq @size
        clc                     ; first + blocks, 17 bits, against the unit's 24
        lda first
        adc blocks
        sta ptr
        lda first+1
        adc blocks+1
        sta ptr+1
        lda #0
        rol a
        sta upto                ; bit 16 of the end
        lda statbuf+3
        cmp upto
        bcc @size
        bne @fits
        lda statbuf+2
        cmp ptr+1
        bcc @size
        bne @fits
        lda statbuf+1
        cmp ptr
        bcs @fits
@size:  lda #E_SIZE
        jmp refuse
@fits:  lda blocks              ; datagrams = (blocks + 1) / 2
        clc
        adc #1
        sta npkts
        lda blocks+1
        adc #0
        ror a
        sta npkts+1
        ror npkts
        stz expected
        stz expected+1
        stz written
        stz written+1
        stz sticky
        lda #ST_DATA
        sta state
        stz rbody               ; 0, the unit's size, version 1
        lda statbuf+1
        sta rbody+1
        lda statbuf+2
        sta rbody+2
        lda statbuf+3
        sta rbody+3
        lda #1
        sta rbody+4
        lda #5
        jsr ack
        jmp session

; ---- DATA -------------------------------------------------------------------
do_data:
        lda state
        cmp #ST_DATA
        beq @in
        lda #E_STATE
        jmp refuse
@in:    lda sticky
        beq @fine
        sta detail
        lda #E_WRITE
        jmp refuse
@fine:  lda fhdr+5              ; which datagram
        cmp expected+1
        bcc @again
        bne @ahead
        lda fhdr+4
        cmp expected
        bcc @again
        bne @ahead
        ; the one wanted: as long as what is left of the image asks
        sec
        lda blocks
        sbc written
        sta ptr
        lda blocks+1
        sbc written+1
        bne @two
        lda ptr
        cmp #1
        bne @two
        lda #2                  ; one block: 512 bytes
        bra @want
@two:   lda #4
@want:  cmp fhdr+7
        bne @bad
        lda fhdr+6
        bne @bad
        lda #0
        jsr ack                 ; checked and held: the next one may come
        jsr write_blocks
        inc expected
        bne @n
        inc expected+1
@n:     jmp session
@again: lda #0                  ; it was written; the ACK did not arrive
        jsr ack
        jmp session
@ahead: lda #E_SEQ
        jmp refuse
@bad:   lda #E_FRAME
        jmp refuse

; BUF to first + written, one block or two
write_blocks:
        lda #<BUF
        sta wrparm+2
        lda #>BUF
        sta wrparm+3
        jsr write_one
        bcs @out
        lda fhdr+7
        cmp #4
        bne @out
        lda #>(BUF+512)
        sta wrparm+3
        jsr write_one
@out:   rts

write_one:
        clc
        lda first
        adc written
        sta wrparm+4
        lda first+1
        adc written+1
        sta wrparm+5
        lda #0
        rol a
        sta wrparm+6
        lda unit
        sta wrparm+1
        lda #2                  ; WRITE_BLOCK
        sta spcmd
        lda #<wrparm
        sta spwhich
        lda #>wrparm
        sta spwhich+1
        jsr spcall
        bcc @ok
        sta sticky              ; told with the next answer
        sec
        rts
@ok:    inc written
        bne @dot
        inc written+1
@dot:   lda written
        and #63                 ; a dot every 32 KB
        bne @done
        lda #'.'
        jsr putc
@done:  clc
        rts

; ---- FINISH -----------------------------------------------------------------
do_finish:
        lda state
        cmp #ST_DONE
        beq @say
        cmp #ST_DATA
        beq @data
        lda #E_STATE
        jmp refuse
@data:  lda sticky
        beq @fine
        sta detail
        lda #E_WRITE
        sta code
        jsr send_error
        lda #X_WRITE
        jmp leave
@fine:  lda expected
        cmp npkts
        bne @short
        lda expected+1
        cmp npkts+1
        beq @done
@short: lda #E_SEQ
        jmp refuse
@done:  lda #ST_DONE
        sta state
        ldx #<m_done
        ldy #>m_done
        jsr print
@say:   stz rbody               ; 0, blocks written; heard again for a few seconds
        lda written
        sta rbody+1
        lda written+1
        sta rbody+2
        lda #3
        jsr ack
        jmp session

; ---- answers ----------------------------------------------------------------
; A = the body's length, at rbody; sequence = the request's
ack:    sta rlen
        lda #'A'
        sta rtype
        jmp send

; A = the code
refuse: sta code
        jsr send_error
        jmp session

send_error:
        lda code
        sta rbody
        lda detail
        sta rbody+1
        lda expected
        sta rbody+2
        lda expected+1
        sta rbody+3
        stz detail
        lda #4
        sta rlen
        lda #'E'
        sta rtype
; The frame, in txbuf and then in the socket's send ring, to whoever sent the last datagram.
send:   lda #'A'
        sta txbuf
        lda #'F'
        sta txbuf+1
        lda rtype
        sta txbuf+2
        stz txbuf+3
        lda fhdr+4
        sta txbuf+4
        lda fhdr+5
        sta txbuf+5
        lda rlen
        sta txbuf+6
        stz txbuf+7
        ldx #0
@copy:  cpx rlen
        beq @crc
        lda rbody,x
        sta txbuf+8,x
        inx
        bra @copy
@crc:   txa
        clc
        adc #8
        sta upto                ; header and body
        lda #$FF
        sta crcl
        sta crch
        ldy #0
@sum:   lda txbuf,y
        CRCBYTE
        iny
        cpy upto
        bne @sum
        lda crcl
        sta txbuf,y
        iny
        lda crch
        sta txbuf,y
        iny
        sty upto                ; the whole frame
        ldx #<S1_DIPR           ; to the sender: address and port from its UDP header
        lda #>S1_DIPR
        jsr w_addr
        ldx #0
@ip:    lda udph,x
        jsr w_put
        inx
        cpx #4
        bne @ip
        ldx #<S1_DPORT
        lda #>S1_DPORT
        jsr w_addr
        lda udph+4
        jsr w_put
        lda udph+5
        jsr w_put
        ldx #<S1_TX_WR
        lda #>S1_TX_WR
        jsr w_addr
        jsr w_get
        sta ptr+1
        jsr w_get
        sta ptr
        ldy #0
@out:   lda ptr+1               ; a byte at a time: it is short, and the ring wraps
        and #7
        ora #>TXBASE
        ldx ptr
        jsr w_addr
        lda txbuf,y
        jsr w_put
        inc ptr
        bne @p
        inc ptr+1
@p:     iny
        cpy upto
        bne @out
        ldx #<S1_TX_WR
        lda #>S1_TX_WR
        jsr w_addr
        lda ptr+1
        jsr w_put
        lda ptr
        jsr w_put
        ldx #<S1_IR
        lda #>S1_IR
        jsr w_addr
        lda #$1F
        jsr w_put
        lda #$20                ; SEND
        jsr s1_command
        ldx #0                  ; wait, bounded, for SEND_OK or TIMEOUT
        ldy #0
@sent:  phx
        ldx #<S1_IR
        lda #>S1_IR
        jsr w_addr
        plx
        jsr w_get
        and #$18
        bne @ok
        dex
        bne @sent
        dey
        bne @sent
@ok:    rts

; A to Sn_CR, waited for (bounded)
s1_command:
        pha
        ldx #<S1_CR
        lda #>S1_CR
        jsr w_addr
        pla
        jsr w_put
        ldy #0
@busy:  ldx #<S1_CR
        lda #>S1_CR
        jsr w_addr
        jsr w_get
        beq @done
        dey
        bne @busy
@done:  rts

; ---- receiving --------------------------------------------------------------
; Wait for a datagram. Carry clear when one is there; set, A = why not.
wait_packet:
        lda #12                 ; about a minute for START (a poll is some 80 cycles)
        ldx state
        beq @units
        lda #3                  ; about 15 s between datagrams
        cpx #ST_DATA
        beq @units
        lda #1                  ; a few seconds more after FINISH
@units: sta units
        stz wait0
        stz wait1
@poll:  ldx #<S1_RX_RSR
        lda #>S1_RX_RSR
        jsr w_addr
        jsr w_get
        sta ptr+1
        jsr w_get
        ora ptr+1
        bne @got
        lda KBD
        cmp #$9B                ; Esc
        beq @esc
        inc wait0
        bne @poll
        inc wait1
        bne @poll
        dec units
        bne @poll
        lda #X_TIMEOUT
        sec
        rts
@esc:   sta KBDSTRB
        stz state               ; so an Esc is never taken for the end
        lda #X_ABORT
        sec
        rts
@got:   clc
        rts

; Take the datagram at the head of the ring: its UDP header, our frame header, the body (a
; DATA's to BUF) and the CRC. Carry clear: fhdr and the body are good. Carry set: dropped, or
; answered here.
receive:
        ldx #<S1_RX_RD
        lda #>S1_RX_RD
        jsr w_addr
        jsr w_get
        sta rdp+1
        jsr w_get
        sta rdp
        stz usecrc
        lda #<udph
        sta dst
        lda #>udph
        sta dst+1
        lda #8
        sta cnt
        stz cnt+1
        jsr rcopy
        clc                     ; where the next datagram begins
        lda rdp
        adc udph+7
        sta after
        lda rdp+1
        adc udph+6
        sta after+1
        lda udph+7              ; 10 bytes of ours at least, 1,034 at most
        cmp #<1035
        lda udph+6
        sbc #>1035
        bcs @drop
        lda udph+6
        bne @hdr
        lda udph+7
        cmp #10
        bcc @drop
@hdr:   lda #$FF
        sta crcl
        sta crch
        inc usecrc
        lda #<fhdr
        sta dst
        lda #>fhdr
        sta dst+1
        lda #8
        sta cnt
        stz cnt+1
        jsr rcopy
        lda fhdr
        cmp #'A'
        bne @drop
        lda fhdr+1
        cmp #'F'
        bne @drop
        clc                     ; its length must be the datagram's
        lda fhdr+6
        adc #10
        tax
        lda fhdr+7
        adc #0
        cmp udph+6
        bne @drop
        cpx udph+7
        bne @drop
        lda fhdr+2
        cmp #'D'
        bne @short
        lda fhdr+6              ; 512 or 1,024
        bne @drop
        lda fhdr+7
        cmp #2
        beq @data
        cmp #4
        bne @drop
@data:  sta cnt+1
        stz cnt
        lda #<BUF
        sta dst
        lda #>BUF
        sta dst+1
        lda flags
        and #FL_NOCRC           ; START said the datagram's own checksum is enough
        beq @body
        stz usecrc
        jsr rcopy
        jsr commit
        clc
        rts
@drop:  jsr commit
        sec
        rts
@short: lda fhdr+7
        bne @drop
        lda fhdr+6
        cmp #17
        bcs @drop
        sta cnt
        stz cnt+1
        lda #<small
        sta dst
        lda #>small
        sta dst+1
@body:  jsr rcopy
        stz usecrc
        lda #<rxcrc
        sta dst
        lda #>rxcrc
        sta dst+1
        lda #2
        sta cnt
        stz cnt+1
        jsr rcopy
        jsr commit
        lda rxcrc
        cmp crcl
        bne @crc
        lda rxcrc+1
        cmp crch
        bne @crc
        clc
        rts
@crc:   lda fhdr+2
        cmp #'D'
        bne @quiet
        lda #E_CRC
        sta code
        jsr send_error
@quiet: sec
        rts

; the datagram is taken: RX_RD past it, RECV
commit: ldx #<S1_RX_RD
        lda #>S1_RX_RD
        jsr w_addr
        lda after+1
        jsr w_put
        lda after
        jsr w_put
        lda #$40
        jmp s1_command

; cnt bytes of the receive ring at rdp to (dst), through the CRC when usecrc; rdp, dst move on.
rcopy:  lda cnt
        ora cnt+1
        bne @more
        rts
@more:  lda rdp                 ; offset in the 2 KB ring, and what is left before it ends
        sta offs
        lda rdp+1
        and #7
        sta offs+1
        sec
        lda #0
        sbc offs
        sta n
        lda #8
        sbc offs+1
        sta n+1
        cmp cnt+1
        bcc @seg
        bne @all
        lda n
        cmp cnt
        bcc @seg
@all:   lda cnt
        sta n
        lda cnt+1
        sta n+1
@seg:   lda offs+1
        ora #>RXBASE
        ldx offs
        jsr w_addr
        clc
        lda rdp
        adc n
        sta rdp
        lda rdp+1
        adc n+1
        sta rdp+1
        sec
        lda cnt
        sbc n
        sta cnt
        lda cnt+1
        sbc n+1
        sta cnt+1
        jsr copy_n
        bra rcopy

; n bytes from the data port to (dst), which moves on: four to a turn, then the odd ones.
copy_n: lda dst
        ldx dst+1
        sta c0+1
        stx c0+2
        sta c1+1
        stx c1+2
        sta c2+1
        stx c2+2
        sta c3+1
        stx c3+2
        sta c4+1
        stx c4+2
        sta p0+1
        stx p0+2
        sta p1+1
        stx p1+2
        sta p2+1
        stx p2+2
        sta p3+1
        stx p3+2
        sta p4+1
        stx p4+2
        clc
        lda dst
        adc n
        sta dst
        lda dst+1
        adc n+1
        sta dst+1
        lda n+1
        sta pages
        ldy #0
        lda usecrc
        bne crc_turn
        jmp plain_turn
crc_turn:
        lda pages
        beq crc_part
crc_page:
c_dat0: lda $C0B7
c0:     sta $FFFF,y
        CRCBYTE
        iny
c_dat1: lda $C0B7
c1:     sta $FFFF,y
        CRCBYTE
        iny
c_dat2: lda $C0B7
c2:     sta $FFFF,y
        CRCBYTE
        iny
c_dat3: lda $C0B7
c3:     sta $FFFF,y
        CRCBYTE
        iny
        bne crc_page
        inc c0+2
        inc c1+2
        inc c2+2
        inc c3+2
        inc c4+2
        dec pages
        bne crc_page
crc_part:                       ; the part of a page, a byte a turn, until Y is n's low byte
        cpy n
        beq crc_done
c_dat4: lda $C0B7
c4:     sta $FFFF,y
        CRCBYTE
        iny
        bra crc_part
crc_done:
        rts
plain_turn:
        lda pages
        beq plain_part
plain_page:
p_dat0: lda $C0B7
p0:     sta $FFFF,y
        iny
p_dat1: lda $C0B7
p1:     sta $FFFF,y
        iny
p_dat2: lda $C0B7
p2:     sta $FFFF,y
        iny
p_dat3: lda $C0B7
p3:     sta $FFFF,y
        iny
        bne plain_page
        inc p0+2
        inc p1+2
        inc p2+2
        inc p3+2
        inc p4+2
        dec pages
        bne plain_page
plain_part:
        cpy n
        beq plain_done
p_dat4: lda $C0B7
p4:     sta $FFFF,y
        iny
        bra plain_part
plain_done:
        rts

; ---- the W5100: absolute accesses, the slot patched in ------------------------
patch_w5:                       ; A = slot
        and #7
        asl a
        asl a
        asl a
        asl a
        ora #$84                ; $C0n4
        sta wm+1
        inc a
        sta wa0+1
        inc a
        sta wa1+1
        inc a
        sta wg+1
        sta wp+1
        sta c_dat0+1
        sta c_dat1+1
        sta c_dat2+1
        sta c_dat3+1
        sta c_dat4+1
        sta p_dat0+1
        sta p_dat1+1
        sta p_dat2+1
        sta p_dat3+1
        sta p_dat4+1
        rts
w_mode:
wm:     sta $C0B4
        rts
w_addr:                         ; A = high, X = low
wa0:    sta $C0B5
wa1:    stx $C0B6
        rts
w_get:
wg:     lda $C0B7
        rts
w_put:
wp:     sta $C0B7
        rts

make_table:
        ldx #0
@entry: stx crch
        stz crcl
        ldy #8
@bit:   asl crcl
        rol crch
        bcc @next
        lda crch
        eor #$10
        sta crch
        lda crcl
        eor #$21
        sta crcl
@next:  dey
        bne @bit
        lda crch
        sta CRCHI,x
        lda crcl
        sta CRCLO,x
        inx
        bne @entry
        rts

; ---- SmartPort --------------------------------------------------------------
spcall: jsr $C50D               ; patched: the card's entry
spcmd:  .byte 0
spwhich:
        .word 0
        rts

; ---- the screen, through COUT (a2bench collects it) -------------------------
print:  stx ptr
        sty ptr+1
@next:  lda (ptr)
        beq @done
        jsr putc
        inc ptr
        bne @next
        inc ptr+1
        bra @next
@done:  rts
putc:   phx
        phy
        ora #$80
        jsr zpback
        jsr COUT
        jsr zpkeep
        ply
        plx
        rts

zpkeep: pha                     ; $20-$39 into our copy
        ldx #ZPSCRN-1
@l:     lda ZPSCR,x
        sta zpcopy,x
        dex
        bpl @l
        pla
        rts
zpback: pha                     ; and back
        ldx #ZPSCRN-1
@l:     lda zpcopy,x
        sta ZPSCR,x
        dex
        bpl @l
        pla
        rts

m_banner:  .byte "A2FLASH", $0D, 0
m_nosp:    .byte "NO SMARTPORT IN SLOT 5", $0D, 0
m_now5:    .byte "NO W5100", $0D, 0
m_sock:    .byte "SOCKET 1 WILL NOT OPEN", $0D, 0
m_listen:  .byte "LISTENING ON 6504", $0D, 0
m_done:    .byte $0D, "WRITTEN", $0D, 0
m_end:     .byte "END ", 0
m_keys:    .byte "R)EBOOT  M)ONITOR ", 0

stparm:  .byte 3, 0
         .word statbuf
         .byte 0                ; status code 0
wrparm:  .byte 3, 0
         .word BUF
         .byte 0, 0, 0
state:   .byte 0
sticky:  .byte 0
detail:  .byte 0
code:    .byte 0
units:   .byte 0
wait0:   .byte 0
wait1:   .byte 0
unit:    .byte 0
flags:   .byte 0
first:   .word 0
blocks:  .word 0
written: .word 0
zpcopy:  .res ZPSCRN
npkts:   .word 0
expected: .word 0
after:   .word 0
offs:    .word 0
n:       .word 0
pages:   .byte 0
rtype:   .byte 0
rlen:    .byte 0
statbuf: .res 4
udph:    .res 8                 ; sender IP, port, length
fhdr:    .res 8                 ; 'A' 'F' type flags, seq, length
small:   .res 16
rxcrc:   .res 2
rbody:   .res 8
txbuf:   .res 18
end_of_image:
