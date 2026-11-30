; crt0 for cc65 programs on maux (maux 1.0 process ABI, docs/SYSCALL.md
; items 11 and 13 in the maux tree):
;   entry at $0800 (LOAD_BASE), S = $FF, A = X = Y = 0, I clear
;   ARGC at $0200, ARGV pointers at $0201 (argc x 2 bytes, then envc and
;   envp), strings in the process's $0300+ area: high-bit ASCII, NUL-ended.
; The C stack grows down from $BF00; exit goes through SYS_EXIT.
;
; WARM RESPAWN. maux keeps a dead process's bank tagged with its program
; and starts the next run of that program in it WITHOUT reloading the
; image (maux src/kernel/lazyfree.s: "there is no data segment to restore
; because there is no data segment" -- true of maux's own programs, not of
; C). So the first (cold) start copies the DATA segment to a save area
; just past BSS, and every warm start copies it back before any C code
; runs. The heap starts above the save area. The save area must not lie
; in the 256 bytes after the image, which maux zeroes on every spawn
; (BC_ZPAGE, kernel bankcopy.s): it is the end of BSS, or image end + 256
; when BSS is shorter than that.

        .export         _exit
        .export         startup
        .export         __STARTUP__ : absolute = 1
        .import         zerobss, callmain, initlib, donelib
        .import         exit
        .import         __MAIN_START__, __MAIN_SIZE__, __STACKSIZE__
        .import         __DATA_RUN__, __DATA_SIZE__, __BSS_RUN__, __BSS_SIZE__
        .import         ___heaporg, ___heapptr
        .include        "zeropage.inc"


        .data
warm:   .byte   0                       ; 0 in the image file: cold start

        .segment        "STARTUP"

startup:
        cld
        lda     #<(__BSS_RUN__ + __BSS_SIZE__)          ; ptr3 = save area
        ldx     #>(__BSS_RUN__ + __BSS_SIZE__)
        ldy     #>__BSS_SIZE__
        bne     @big                    ; BSS >= 256: its end is far enough
        lda     #<(__DATA_RUN__ + __DATA_SIZE__ + 256)
        ldx     #>(__DATA_RUN__ + __DATA_SIZE__ + 256)
@big:   sta     ptr3
        stx     ptr3+1
        lda     warm
        bne     @restore
        lda     ptr3                    ; cold: DATA -> save
        sta     ptr2
        lda     ptr3+1
        sta     ptr2+1
        lda     #<__DATA_RUN__
        ldx     #>__DATA_RUN__
        jsr     copydata
        jmp     @warmed
@restore:
        lda     #<__DATA_RUN__          ; warm: save -> DATA
        sta     ptr2
        lda     #>__DATA_RUN__
        sta     ptr2+1
        lda     ptr3
        ldx     ptr3+1
        jsr     copydata
@warmed:
        lda     #1
        sta     warm
        clc                             ; heap above the save area
        lda     ptr3
        adc     #<__DATA_SIZE__
        sta     ___heaporg
        sta     ___heapptr
        lda     ptr3+1
        adc     #>__DATA_SIZE__
        sta     ___heaporg+1
        sta     ___heapptr+1
        lda     #<(__MAIN_START__ + __MAIN_SIZE__ + __STACKSIZE__)
        ldx     #>(__MAIN_START__ + __MAIN_SIZE__ + __STACKSIZE__)
        sta     c_sp
        stx     c_sp+1
        jsr     zerobss
        jsr     initlib
        jsr     callmain
_exit:  pha
        jsr     donelib
        pla
        jmp     exit

; Copy __DATA_SIZE__ bytes from A/X to (ptr2).
        .segment        "STARTUP"
copydata:
        sta     ptr1
        stx     ptr1+1
        ldx     #>__DATA_SIZE__
        ldy     #0
        cpx     #0
        beq     @tail
@page:  lda     (ptr1),y
        sta     (ptr2),y
        iny
        bne     @page
        inc     ptr1+1
        inc     ptr2+1
        dex
        bne     @page
@tail:  cpy     #<__DATA_SIZE__
        beq     @done
        lda     (ptr1),y
        sta     (ptr2),y
        iny
        bne     @tail
@done:  rts
