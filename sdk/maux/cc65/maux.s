; maux system-call layer for the cc65 runtime: exit, read, write.
;
; ABI (maux docs/SYSCALL.md items 1-4): Y = call number, A/X = pointer to
; the parameter block, JSR $FF00. Carry clear = success; carry set = error
; with the code in A. File calls take real ProDOS MLI parameter lists with
; ref_num = the maux file descriptor.
;
; fds 0-2 default to maux text (high-bit ASCII with $8D line ends).
; maux_set_binary(fd, 1) enables raw pass-through for binary stdin/stdout.
; fds 3+ always pass bytes verbatim.

        .import         _maux_nbmask
        .export         exit, _read, _write
        .export         _maux_syscall, _maux_syscall_a
        .export         _maux_set_binary, _maux_get_binary, _maux_rw_reset
        .import         popax, popa, ___mappederrno
        .importzp       ptr1, ptr2, ptr3, tmp1, tmp2, tmp3

SYSCALL   = $FF00
SYS_EXIT  = 2
SYS_READ  = $CA
SYS_WRITE = $CB
CHUNK     = 255                 ; tty translation buffer (one WRITE per chunk)

        .bss
parm:   .res    8               ; param_count, ref, buf(2), req(2), trans(2)
tbuf:   .res    CHUNK
total:  .res    2
exitp:  .res    1
linebuf: .res   255             ; <= 255 so linelen never overflows 8 bits
linelen: .res   1
linepos: .res   1
binmask: .res   1               ; bit 0..2: binary mode for fd 0..2

        .code

; void exit (int status) -- from crt0 (A = status low byte)
exit:   sta     exitp
        lda     #<exitp
        ldx     #>exitp
        ldy     #SYS_EXIT
        jsr     SYSCALL
@hang:  jmp     @hang           ; not reached

; void __fastcall__ maux_rw_reset (int fd)
_maux_rw_reset:
        ora     #0
        bne     @done
        cpx     #0
        bne     @done
        sta     linelen
        sta     linepos
@done:  rts

; int maux_get_binary (int fd)  (cdecl / fastcall-safe: arg in A/X)
_maux_get_binary:
        cpx     #0
        bne     @bad
        cmp     #8
        bcs     @bad
        cmp     #3
        bcc     @chk
        lda     #1
        ldx     #0
        rts
@chk:   tax
        lda     bitmask,x
        and     binmask
        beq     @zero
        lda     #1
@zero:  ldx     #0
        rts
@bad:   lda     #$43            ; EBADF
        jmp     ___mappederrno

; int __fastcall__ maux_set_binary (int fd, int on)  (on in A/X, fd on stack)
_maux_set_binary:
        sta     tmp2
        stx     tmp3
        jsr     popax           ; fd
        cpx     #0
        bne     @bad
        cmp     #8
        bcs     @bad
        cmp     #3
        bcc     @do
        lda     #1
        ldx     #0
        rts
@do:    sta     tmp1            ; save fd
        tax
        lda     bitmask,x
        and     binmask
        beq     @prev0
        lda     #1
@prev0: pha                     ; save prev (0 or 1)
        lda     tmp2
        ora     tmp3
        beq     @clr
        lda     bitmask,x
        ora     binmask
        sta     binmask
        jmp     @rst
@clr:   lda     bitmask,x
        eor     #$FF
        and     binmask
        sta     binmask
@rst:   lda     tmp1
        bne     @ret
        sta     linelen
        sta     linepos
@ret:   pla
        ldx     #0
        rts
@bad:   lda     #$43            ; EBADF
        jmp     ___mappederrno

bitmask: .byte  1, 2, 4
nbbit:  .byte   1, 2, 4, 8, 16, 32, 64, 128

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

; unsigned char __fastcall__ maux_syscall_a (unsigned char call, void* parm)
; returns A in the low byte, carry in bit 8.
_maux_syscall_a:
        sta     ptr1
        stx     ptr1+1
        jsr     popa
        tay
        lda     ptr1
        ldx     ptr1+1
        jsr     SYSCALL
        ldx     #0
        bcc     @ok
        inx
@ok:    rts

; set up parm for fd (tmp3), buffer ptr2, length A/X; Y = call; do it.
; Returns carry/A as the kernel did; transferred count in parm+6.
dosys:  sta     parm+4
        cpx     #$80            ; A2-961: bit 15 of the count asks the kernel not to
        bcc     :+              ; wait (O_NONBLOCK), so a count is at most $7FFF
        lda     #$FF
        sta     parm+4
        ldx     #$7F
:       stx     parm+5
        ldx     tmp3
        lda     nbbit,x
        and     _maux_nbmask
        beq     :+
        lda     parm+5
        ora     #$80
        sta     parm+5
:       lda     #4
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
        jsr     SYSCALL         ; MUST be JSR (not JMP): PRC_BLCK_RTRY rewinds PC-3!
        rts

; int __fastcall__ write (int fd, const void* buf, unsigned count)
_write: sta     ptr3            ; count
        stx     ptr3+1
        jsr     popax           ; buf
        sta     ptr1
        stx     ptr1+1
        jsr     popax           ; fd
        cpx     #0              ; reject fd < 0 or fd >= 8 (no 8-bit truncation!)
        bne     @wbadfd
        cmp     #8
        bcs     @wbadfd
        sta     tmp3
        lda     #0
        sta     total
        sta     total+1
        lda     tmp3
        cmp     #3
        bcs     @raw
        tax
        lda     bitmask,x
        and     binmask
        bne     @raw
        jmp     @tty
@wbadfd: lda    #$43            ; EBADF
        jmp     ___mappederrno
@raw:   ; raw: loop until all bytes written or error (blocking fds/pipes)
        lda     ptr3
        ora     ptr3+1
        bne     :+
        jmp     @done
:       lda     ptr1
        sta     ptr2
        lda     ptr1+1
        sta     ptr2+1
        lda     ptr3
        ldx     ptr3+1
        ldy     #SYS_WRITE
        jsr     dosys
        bcc     :+
        jmp     @werr
:       lda     parm+6
        ora     parm+7
        bne     :+
        jmp     @done           ; zero progress: avoid infinite loop
:       clc
        lda     total
        adc     parm+6
        sta     total
        lda     total+1
        adc     parm+7
        sta     total+1
        clc
        lda     ptr1
        adc     parm+6
        sta     ptr1
        lda     ptr1+1
        adc     parm+7
        sta     ptr1+1
        sec
        lda     ptr3
        sbc     parm+6
        sta     ptr3
        lda     ptr3+1
        sbc     parm+7
        sta     ptr3+1
        jmp     @raw
@tty:   ; translate CHUNK bytes at a time into tbuf
@more:  lda     ptr3
        ora     ptr3+1
        bne     :+
        jmp     @done
:       ldy     #0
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
        lda     #<tbuf
        sta     ptr2
        lda     #>tbuf
        sta     ptr2+1
@floop: lda     tmp2
        ldx     #0
        ldy     #SYS_WRITE
        jsr     dosys
        bcs     @werr
        lda     parm+6
        beq     @done           ; zero progress: avoid infinite loop
        clc
        lda     total
        adc     parm+6
        sta     total
        lda     total+1
        adc     #0
        sta     total+1
        clc
        lda     ptr2
        adc     parm+6
        sta     ptr2
        lda     ptr2+1
        adc     #0
        sta     ptr2+1
        sec
        lda     tmp2
        sbc     parm+6
        sta     tmp2
        bne     @floop
        jmp     @more
@werr:  ldx     total
        bne     @done
        ldx     total+1
        bne     @done
        jmp     @fail
@done:  lda     total
        ldx     total+1
        rts
@fail:  jmp     ___mappederrno  ; A = error -> _oserror/errno, return -1

; int __fastcall__ read (int fd, void* buf, unsigned count)
;
; tty reads go through linebuf (255 bytes max request so linelen never wraps
; 256 -> 0 when reading from a redirected file or pipe).
_read:  sta     ptr3            ; count
        stx     ptr3+1
        jsr     popax           ; buf
        sta     ptr1
        stx     ptr1+1
        jsr     popax           ; fd
        cpx     #0              ; reject fd < 0 or fd >= 8 (no 8-bit truncation!)
        bne     @rbadfd
        cmp     #8
        bcs     @rbadfd
        sta     tmp3
        cmp     #3
        bcs     @raw
        tax
        lda     bitmask,x
        and     binmask
        bne     @raw
        jmp     @tty
@rbadfd: lda    #$43            ; EBADF
        jmp     ___mappederrno
@raw:   lda     ptr1            ; raw fd: straight through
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
@fail:  jmp     ___mappederrno

@tty:   lda     ptr3            ; read(fd, buf, 0) -> 0
        ora     ptr3+1
        bne     @want
        tax
        rts
@want:  lda     linepos
        cmp     linelen
        bcc     @serve          ; buffered bytes left
        lda     #<linebuf       ; refill: up to 255 bytes (no 8-bit wrap!)
        sta     ptr2
        lda     #>linebuf
        sta     ptr2+1
        lda     #255
        ldx     #0
        ldy     #SYS_READ
        jsr     dosys
        bcc     @got
        cmp     #$4C
        bne     @fail
        lda     #0
        sta     parm+6
@got:   lda     parm+6
        sta     linelen
        lda     #0
        sta     linepos
        lda     linelen
        bne     @serve
        tax                     ; ^D or EOF -> 0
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
