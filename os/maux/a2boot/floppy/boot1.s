; boot1.s -- the rest of an a2boot floppy's bootstrap (A2-932): physical sectors 2
; and 4 of track 0, which boot0 reads to $0900 and enters with X = slot * 16.
;
; Reads stage 2 (a2boot's stage2.bin, NPAGES pages of 256 bytes) to $0C00 with
; boot0's `rdsec`, seeking the head a half-track at a time to the next track when
; one is done, and tries each sector RETRIES times before it gives up and says so.
; Then it checks stage 2's mark, tells it where it was booted from, and enters it.
;
; Where stage 2 is: track 0 (physical sectors 6, 8, 10, 12, 14, 1, 3, 5, 7, 9, 11,
; 13, 15), then each next track from physical sector 0: the sectors taken in the
; order 0 2 4 6 8 10 12 14 1 3 5 7 9 11 13 15. After a sector the decoder needs
; about half a turn's worth of a sector time to finish, so the next one wanted is
; two sectors further round, not the next: a track takes two turns, not sixteen.
        .setcpu "6502"
        .include "boot0.inc"            ; rdsec, nib: their addresses in boot0

ptr       = $26
slot      = $2B
tmp       = $34
want_trk  = $37
want_sec  = $38
ht        = $39                         ; the head, in half-tracks (track 2 is 4)
tgt       = $3A
old       = $3B
idx       = $3C                         ; the next sector of the track, in reading order
pages     = $3D                         ; pages still to read
tries     = $3E

STAGE2    = $0C00
BOOTINFO  = $0300
SCRLINE   = $07D0                       ; row 23 of text page 1
RETRIES   = 6
STEP_MS   = 12                          ; each half-track: a phase on 12 ms, the old one off 12 ms
.ifndef NPAGES
        .error "NPAGES: the pages of stage 2"
.endif

        .org $0900
boot1:  lda     #0                      ; the ROM left the head on track 0
        sta     ht
        sta     want_trk
        sta     ptr
        lda     #>STAGE2
        sta     ptr+1
        lda     #NPAGES
        sta     pages
        lda     #3                      ; boot0 and boot1 have the first three of track 0
        sta     idx
@sec:   lda     idx                     ; the physical sector: (idx & 7) * 2 + idx / 8
        and     #7
        asl     a
        sta     tmp
        lda     idx
        lsr     a
        lsr     a
        lsr     a
        ora     tmp
        sta     want_sec
        lda     #RETRIES
        sta     tries
@try:   jsr     rdsec
        bcc     @got
        dec     tries
        bne     @try
        ldx     #msg_rd - msgs
        jmp     fail
@got:   inc     ptr+1
        dec     pages
        beq     @done
        inc     idx
        lda     idx
        cmp     #16
        bcc     @sec
        lda     #0                      ; the next track, two half-tracks in
        sta     idx
        inc     want_trk
        lda     ht
        clc
        adc     #2
        jsr     seek
        jmp     @sec
@done:  ldx     #3                      ; stage 2 starts with "A2S2"
@mark:  lda     STAGE2,x
        cmp     magic,x
        bne     @nos2
        dex
        bpl     @mark
        lda     slot                    ; boot info: the slot, drive 1, no SmartPort and
        lsr     a                       ; no block driver, the volume is the whole medium
        lsr     a
        lsr     a
        lsr     a
        sta     BOOTINFO+10             ; BI_SLOT
        ldx     #6
        lda     #0
@bi:    sta     BOOTINFO+12,x           ; BI_SP_ENTRY, BI_BLK_ENTRY, BI_FS_START: 0
        dex
        bpl     @bi
        lda     #1
        sta     BOOTINFO+11             ; BI_UNIT: drive 1
        ldx     slot
        jmp     STAGE2+4
@nos2:  ldx     #msg_s2 - msgs

; message at msgs,x on the last line of the screen, and stop
fail:   ldy     #0
        sty     $C000                   ; 80STORE off
        sty     $C00C                   ; 40 columns
        sty     $C054                   ; page 1
        sty     $C051                   ; text
@say:   lda     msgs,x
        beq     @stop
        ora     #$80
        sta     SCRLINE,y
        inx
        iny
        bne     @say
@stop:  jmp     @stop

; the head to half-track A, a half-track at a time: the next phase on, a wait, the
; one it was on off, a wait
seek:   sta     tgt
@next:  lda     ht
        cmp     tgt
        beq     @rts
        sta     old
        bcc     @in
        dec     ht
        bcs     @go
@in:    inc     ht
@go:    lda     ht
        sec                             ; on
        jsr     phase
        lda     #STEP_MS
        jsr     ms
        lda     old
        clc                             ; off
        jsr     phase
        lda     #STEP_MS
        jsr     ms
        jmp     @next
@rts:   rts

; phase (A & 3) on if carry is set, off if clear: $C0E0 + 2 * phase + carry
phase:  and     #3
        rol     a
        ora     slot
        tax
        lda     $C080,x
        ldx     slot
        rts

; A milliseconds (about: 1,005 cycles each)
ms:     sta     tmp
@o:     ldx     #200
@i:     dex
        bne     @i
        dec     tmp
        bne     @o
        ldx     slot
        rts

msgs:
msg_rd: .asciiz "A2BOOT: DISK II READ ERROR"
msg_s2: .asciiz "A2BOOT: NO STAGE 2"
magic:  .byte   'A', '2', 'S', '2'
boot1_end:
