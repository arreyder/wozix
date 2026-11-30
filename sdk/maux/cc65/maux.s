; maux system-call layer for the cc65 runtime: exit, read, write.
;
; ABI (maux docs/SYSCALL.md items 1-4): Y = call number, A/X = pointer to
; the parameter block, JSR $FF00. Carry clear = success; carry set = error
; with the code in A. File calls take real ProDOS MLI parameter lists with
; ref_num = the maux file descriptor.
;
; fds 0-2 are the tty, whose text convention is high-bit ASCII with $8D
; as the line end. read/write translate there ("\n" <-> $8D, bit 7), like
; a text-mode stream; other fds pass bytes verbatim.

        .export         exit, _read, _write, _open, _close
        .export         __sysremove, ___osmaperrno
        .export         _maux_syscall
        .import         popax, popa, addysp, ___directerrno
        .importzp       ptr1, ptr2, ptr3, tmp1, tmp2, tmp3

SYSCALL   = $FF00
SYS_EXIT  = 2
SYS_READ  = $CA
SYS_WRITE = $CB
CHUNK     = 64                  ; tty translation buffer

        .bss
parm:   .res    8               ; param_count, ref, buf(2), req(2), trans(2)
tbuf:   .res    CHUNK
total:  .res    2
exitp:  .res    1
linebuf: .res   256             ; tty line (see _read)
linelen: .res   1
linepos: .res   1

        .code

; void exit (int status) -- from crt0 (A = status low byte)
exit:   sta     exitp
        lda     #<exitp
        ldx     #>exitp
        ldy     #SYS_EXIT
        jsr     SYSCALL
@hang:  jmp     @hang           ; not reached

; unsigned char __fastcall__ maux_syscall (unsigned char call, void* parm)
; returns 0 on success, else the maux/MLI error code.
_maux_syscall:
        sta     ptr1            ; parm
        stx     ptr1+1
        jsr     popa            ; call number
        tay
        lda     ptr1
        ldx     ptr1+1
        jsr     SYSCALL
        bcs     @err
        lda     #0
@err:   ldx     #0
        rts

; set up parm for fd (tmp3), buffer ptr2, length A/X; Y = call; do it.
; Returns carry/A as the kernel did; transferred count in parm+6.
dosys:  sta     parm+4
        stx     parm+5
        lda     #4
        sta     parm
        lda     tmp3
        sta     parm+1
        lda     ptr2
        sta     parm+2
        lda     ptr2+1
        sta     parm+3
        lda     #0
        sta     parm+6
        sta     parm+7
        lda     #<parm
        ldx     #>parm
        jmp     SYSCALL

; int __fastcall__ write (int fd, const void* buf, unsigned count)
_write: sta     ptr3            ; count
        stx     ptr3+1
        jsr     popax           ; buf
        sta     ptr1
        stx     ptr1+1
        jsr     popax           ; fd
        sta     tmp3
        lda     #0
        sta     total
        sta     total+1
        lda     tmp3
        cmp     #3
        bcc     @tty
        ; raw: one call
        lda     ptr1
        sta     ptr2
        lda     ptr1+1
        sta     ptr2+1
        lda     ptr3
        ldx     ptr3+1
        ldy     #SYS_WRITE
        jsr     dosys
        bcs     @fail
        lda     parm+6
        ldx     parm+7
        rts
@tty:   ; translate CHUNK bytes at a time into tbuf
@more:  lda     ptr3
        ora     ptr3+1
        beq     @done
        ldy     #0
@fill:  lda     ptr3
        ora     ptr3+1
        beq     @flush
        sty     tmp1
        ldy     #0
        lda     (ptr1),y
        ldy     tmp1
        cmp     #$0A            ; '\n' -> maux newline
        bne     @hi
        lda     #$0D
@hi:    ora     #$80
        sta     tbuf,y
        inc     ptr1
        bne     :+
        inc     ptr1+1
:       lda     ptr3
        bne     :+
        dec     ptr3+1
:       dec     ptr3
        iny
        cpy     #CHUNK
        bcc     @fill
@flush: tya
        beq     @done
        sta     tmp2
        clc
        adc     total
        sta     total
        bcc     :+
        inc     total+1
:       lda     #<tbuf
        sta     ptr2
        lda     #>tbuf
        sta     ptr2+1
        lda     tmp2
        ldx     #0
        ldy     #SYS_WRITE
        jsr     dosys
        bcs     @fail
        jmp     @more
@done:  lda     total
        ldx     total+1
        rts
@fail:  jmp     ___directerrno  ; A = error -> _oserror/errno, return -1

; int __fastcall__ read (int fd, void* buf, unsigned count)
;
; maux 1.0 bug worked around here: a cooked-tty READ ignores request_count
; and copies the whole committed line (up to the console's 128-byte input
; buffer) into the caller's buffer, so a 1-byte read overruns it. tty reads
; therefore go through linebuf (256 bytes) and are served from there.
_read:  sta     ptr3            ; count
        stx     ptr3+1
        jsr     popax           ; buf
        sta     ptr1
        stx     ptr1+1
        jsr     popax           ; fd
        sta     tmp3
        cmp     #3
        bcc     @tty
        lda     ptr1            ; raw fd: straight through
        sta     ptr2
        lda     ptr1+1
        sta     ptr2+1
        lda     ptr3
        ldx     ptr3+1
        ldy     #SYS_READ
        jsr     dosys
        bcc     @rawok
        cmp     #$4C            ; MLI end of file -> 0
        bne     @fail
        lda     #0
        tax
        rts
@rawok: lda     parm+6
        ldx     parm+7
        rts
@fail:  jmp     ___directerrno

@tty:   lda     ptr3            ; read(fd, buf, 0) -> 0
        ora     ptr3+1
        bne     @want
        tax
        rts
@want:  lda     linepos
        cmp     linelen
        bcc     @serve          ; buffered bytes left
        lda     #<linebuf       ; refill: one committed line
        sta     ptr2
        lda     #>linebuf
        sta     ptr2+1
        lda     #<256
        ldx     #>256
        ldy     #SYS_READ
        jsr     dosys
        bcc     @got
        cmp     #$4C
        bne     @fail
        lda     #0
        sta     parm+6
@got:   lda     parm+6          ; <= 128 by the console's buffer size
        sta     linelen
        lda     #0
        sta     linepos
        lda     linelen
        bne     @serve
        tax                     ; ^D on an empty line: EOF -> 0
        rts
@serve: lda     #0
        sta     total
        sta     total+1
@copy:  lda     ptr3
        ora     ptr3+1
        beq     @done
        ldy     linepos
        cpy     linelen
        bcs     @done
        lda     linebuf,y
        inc     linepos
        and     #$7F
        cmp     #$0D            ; maux newline -> '\n'
        bne     :+
        lda     #$0A
:       ldy     #0
        sta     (ptr1),y
        inc     ptr1
        bne     :+
        inc     ptr1+1
:       inc     total
        bne     :+
        inc     total+1
:       lda     ptr3
        bne     :+
        dec     ptr3+1
:       dec     ptr3
        jmp     @copy
@done:  lda     total
        ldx     total+1
        rts

; Not provided yet: files by name (maux OPEN needs a 7-bit length-prefixed
; pathname and an io buffer; see sdk/maux/README.md).
_open:  jsr     addysp          ; open() is variadic: Y = argument bytes
        lda     #1              ; reported as an OS error: not implemented
        jmp     ___directerrno
_close: lda     #0              ; nothing to close for fds 0-2
        tax
        rts
__sysremove:
        lda     #1
        rts
___osmaperrno:
        ldx     #0
        rts
