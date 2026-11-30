; argc/argv for main(): maux stages them at $0200 (ARGC) / $0201 (ARGV, a
; C-compatible array of 2-byte pointers). Strings are maux text (bit 7
; set); clear bit 7 in place so C sees plain ASCII.

        .constructor    initmainargs, 24
        .import         __argc, __argv
        .import         _maux_envinit
        .export         initenv
        .include        "zeropage.inc"

MAUX_ARGC = $0200
MAUX_ARGV = $0201

        .segment        "ONCE"

initmainargs:
        lda     MAUX_ARGC
        sta     __argc
        lda     #0
        sta     __argc+1
        lda     #<MAUX_ARGV
        sta     __argv
        lda     #>MAUX_ARGV
        sta     __argv+1
        ldx     #0              ; X = 2 * arg index
@arg:   txa
        lsr     a
        cmp     MAUX_ARGC
        bcs     @done
        lda     MAUX_ARGV,x
        sta     ptr1
        lda     MAUX_ARGV+1,x
        sta     ptr1+1
        ldy     #0
@ch:    lda     (ptr1),y
        beq     @next
        and     #$7F
        sta     (ptr1),y
        iny
        bne     @ch
@next:  inx
        inx
        bne     @arg
@done:  jmp     _maux_envinit   ; environment table, argv[argc] = NULL

; _environ.o's constructor; maux_envinit has already set it up.
initenv:
        rts
