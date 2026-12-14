; copyin.s -- COPYIN_ENTRY, in the Language Card (A2-909).
;
; COPYIN_ENTRY (aux -> Main) must run with RAMRD on, and RAMRD governs the fetch
; of every instruction in $0200-$BFFF, so its code can only be in page 1 or in
; the Language Card (ALTZP and the card do not follow RAMRD). Page 1 has 64 bytes
; for it, room for a plain loop. The kernel's page-1 entry (patch 0010) jumps here
; when the card reads RAM (RDLCRAM) and does the whole call itself, slowly, when it
; reads ROM: __init and the SmartPort windows. __init copies this to $E000.
;
; Contract of the entry: K_CPY_PROC the source in the process's aux, K_CPY_MAIN the
; target, K_CPY_LEN 0-255; I set, ALTZP main, RAMRD and RAMWRT main. K_CPY_ERR out:
; 0 done (also for no bytes), 1 the source page is $C0-$CF (I/O), 2 it is $D0 or
; more. A, X, Y and the flags are not kept (the page-1 code did not either).
;   - under 32 bytes: the odd byte, then pairs, (zp),y: 15.5 cycles a byte
;   - 32 or more: four lda abs,y / sta abs,y pairs whose operands are patched with
;     the two addresses (RAMWRT is main and the card is write-enabled, so the stores
;     land here), four bytes a round, as COPYOUT_ENTRY does (A2-890): 12.25 cycles a
;     byte; the 0-3 past the groups go through the pointers.
;
; $E000 is the card's common half: the same code is there under either $D000 bank.
; THE CARD MUST BE WRITE-ENABLED, and it is whenever it reads RAM: the only maux
; code that selects RAM is $C083 / $C08B, each of which write-enables (check-lc),
; and the glue's ROM windows read ROM. sim.c saw 338,000 calls and none with the
; card reading RAM and write-protected. No switch of the card is touched here.

K_CPY_PROC  = $F7
K_CPY_MAIN  = $F9
K_CPY_LEN   = $FB
K_CPY_ERR   = $FC
RAMRDMAIN   = $C002
RAMRDAUX    = $C003

        .include "kbind.inc"
        .export copyin_lc
copyin_lc:
        lda K_CPY_PROC+1
        cmp #$C0
        bcc @inrange
        cmp #$D0
        bcc @io
        lda #2                  ; >= $D0: the card is not process memory
        sta K_CPY_ERR
        rts
@io:    lda #1                  ; $C0-$CF: I/O, refused
        sta K_CPY_ERR
        rts
@inrange:
        lda K_CPY_LEN
        beq @empty              ; nothing to copy is success
        cmp #32
        bcs @long
@short: ldy #0                  ; the 2x loop: the odd byte first, then pairs
        lsr
        tax
        sta RAMRDAUX
        bcc @pairs
        lda (K_CPY_PROC),y
        sta (K_CPY_MAIN),y
        iny
@pairs: txa
        beq @done
@lp:    lda (K_CPY_PROC),y
        sta (K_CPY_MAIN),y
        iny
        lda (K_CPY_PROC),y
        sta (K_CPY_MAIN),y
        iny
        dex
        bne @lp
@done:  sta RAMRDMAIN
@empty: stz K_CPY_ERR
        rts
@long:
        lda K_CPY_PROC          ; the source, in the process's aux
        sta @l1+1
        sta @l2+1
        sta @l3+1
        sta @l4+1
        lda K_CPY_PROC+1
        sta @l1+2
        sta @l2+2
        sta @l3+2
        sta @l4+2
        lda K_CPY_MAIN          ; the target, in Main
        sta @s1+1
        sta @s2+1
        sta @s3+1
        sta @s4+1
        lda K_CPY_MAIN+1
        sta @s1+2
        sta @s2+2
        sta @s3+2
        sta @s4+2
        lda K_CPY_LEN
        lsr
        lsr
        tax                     ; X = groups of four
        ldy #0
        sta RAMRDAUX
@l1:    lda $0000,y             ; RAMRD is aux: the process's memory
@s1:    sta $0000,y             ; RAMWRT is main
        iny
@l2:    lda $0000,y
@s2:    sta $0000,y
        iny
@l3:    lda $0000,y
@s3:    sta $0000,y
        iny
@l4:    lda $0000,y
@s4:    sta $0000,y
        iny
        dex
        bne @l1
@tail:  cpy K_CPY_LEN           ; 0-3 bytes past the groups
        beq @done
        lda (K_CPY_PROC),y
        sta (K_CPY_MAIN),y
        iny
        bra @tail

; FD columns live in aux bank 0. The flat entry selects bank 0
; with IRQs masked, checks RDLCRAM and passes the index in X.
        .assert * = K_FD_COL_READ, lderror, "FD lookup entry"
        .assert <K_FD_COLS = 0, error, "FD columns must be page aligned"
        sta RAMRDAUX
        bcc @fdlo
        lda K_FD_COLS+$100,x
        bra @fddone
@fdlo:  lda K_FD_COLS,x
@fddone:
        sta RAMRDMAIN
        rts
        .assert * <= $E0C0, lderror, "socket mailbox overlap"
