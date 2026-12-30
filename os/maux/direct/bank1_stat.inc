; bank1_stat.inc -- A2-3860: native PD_STAT (0xDE) broker, in the
; Apple LC bank 1 island. The flat PRC_STAT stub is a 6-byte
; B1_CALL to b1_stat; the island keeps the direct kernel's flat
; headroom above 1024 B. Calls only flat (bank-independent)
; routines and the flat PMLI_ST_CALL interrupt-bracket wrapper.
; Replies are direct POSIX errno values; only the 22-byte result
; is copied back to the caller's bank through K_CPY_*.

K_CPY_PROC = $F7
K_CPY_MAIN = $F9
K_CPY_LEN  = $FB
K_CPY_ERR  = $FC

b1_stat:
        lda     #6
        jsr     K_PCPI_CALLPARM
        bcc     @parmsok
        lda     #22
        jmp     K_PRC_FAIL_A
@parmsok: lda    K_PRC_PARM
        cmp     #3
        bne     @kind_path
        jmp     @ref
@kind_path: cmp  #4
        beq     @path_entry
        cmp     #2
        beq     @path_entry
        jmp     @e_inval
@path_entry: jsr K_PCPY_MLI_RAW
        bcc     @path_ok
        jmp     @p_fail
@path_ok: lda    K_VR_PEND
        bne     @path_virt
        jmp     @real
@path_virt: jsr  K_PRC_SYNCLASS
        beq     @path_nosyn
        jmp     @synthetic
@path_nosyn: jsr K_VR_XLATE_P
        bcc     @path_xok
        jmp     @p_fail
@path_xok: jmp   @real
@ref:    lda     K_PRC_PARM+2
        beq     @ref_lo
        lda     #9              ; EBADF: fd is 16-bit, high byte must be 0
        jmp     K_PRC_FAIL_A
@ref_lo: lda    K_PRC_PARM+1
        sta     K_P_FD
        jsr     K_PRC_CUR_FDOBJ
        bcc     @obj_ok
        lda     #9              ; EBADF
        jmp     K_PRC_FAIL_A
@obj_ok: cmp     #K_FD_DEV_BASE
        bcc     @oft_obj
        lda     #22             ; EINVAL: not an OFT file
        jmp     K_PRC_FAIL_A
@oft_obj: tax
        lda     K_OFT_TYPE,x
        cmp     #K_OFT_FILE
        beq     @is_file
        lda     #22
        jmp     K_PRC_FAIL_A
@is_file: jsr    K_PRC_OFT_RES
        bcc     @res_ok
        lda     #5              ; EIO: parked reopen failed
        jmp     K_PRC_FAIL_A
@res_ok: sta     K_PRC_PARM+1
@real:   lda     K_PRC_PARM
        cmp     #3
        bne     @real_path
        jmp     @save_out
@real_path: jsr  K_PRC_PBUF_PARM
        lda     K_PRC_PARM
        cmp     #2
        beq     @save_out
        jmp     @call
@save_out: lda   K_PRC_PARM+3
        sta     K_PRC_USER_PTR
        lda     K_PRC_PARM+4
        sta     K_PRC_USER_PTR+1
        jsr     @range_ok
        beq     @out_ok
@out_bad: lda   #22
        jmp     K_PRC_FAIL_A
@out_ok: lda    #<K_PMLI_XFER_BUF
        sta     K_PRC_PARM+3
        lda     #>K_PMLI_XFER_BUF
        sta     K_PRC_PARM+4
@call:   jsr     K_PMLI_ST_CALL
        beq     @mli_ok
        jmp     K_PRC_FAIL_A
@mli_ok: lda     K_PRC_PARM
        cmp     #4
        bne     @copy_out
        jmp     K_PRC_RET_OK0
@copy_out: lda   K_PRC_USER_PTR
        sta     K_CPY_PROC
        lda     K_PRC_USER_PTR+1
        sta     K_CPY_PROC+1
        lda     #<K_PMLI_XFER_BUF
        sta     K_CPY_MAIN
        lda     #>K_PMLI_XFER_BUF
        sta     K_CPY_MAIN+1
        lda     #22
        sta     K_CPY_LEN
        jsr     K_COPYOUT_ENTRY
        lda     K_CPY_ERR
        bne     @copy_bad
        jmp     K_PRC_RET_OK0
@copy_bad: lda   #22
        jmp     K_PRC_FAIL_A
@range_ok: lda  K_PRC_PARM+4
        cmp     #$02
        bcc     @range_bad
        cmp     #$C0
        bcs     @range_bad
        cmp     #$BF
        bne     @range_yes
        lda     K_PRC_PARM+3
        cmp     #$EB
        bcc     @range_yes
@range_bad: lda #1
        rts
@range_yes: lda  #0
        rts
@e_inval: lda    #22
        jmp     K_PRC_FAIL_A
@p_fail: lda     K_RESULT
        cmp     #$46
        bne     @p_notnoent
        lda     #2
        jmp     K_PRC_FAIL_A
@p_notnoent: cmp #$4E
        bne     @p_other
        lda     #13
        jmp     K_PRC_FAIL_A
@p_other: lda    #22
        jmp     K_PRC_FAIL_A
@synthetic: lda  K_PRC_PARM
        cmp     #4
        bne     @syn_stat
        lda     K_PRC_PARM+4
        bne     @e_inval
        lda     K_PRC_PARM+3
        and     #$F8
        beq     @syn_acc
        jmp     @e_inval
@syn_acc: lda    K_PRC_PARM+3
        and     #1
        beq     @syn_acc_ok
        lda     K_PML_GFI_PARMS+7
        cmp     #$0D
        beq     @syn_acc_ok
        lda     #13
        jmp     K_PRC_FAIL_A
@syn_acc_ok: jmp K_PRC_RET_OK0
@syn_stat: lda   K_PRC_PARM
        cmp     #2
        beq     @syn_go
        jmp     @e_inval
@syn_go: lda     K_PRC_PARM+3
        sta     K_PRC_USER_PTR
        lda     K_PRC_PARM+4
        sta     K_PRC_USER_PTR+1
        jsr     @range_ok
        beq     @syn_range_ok
        jmp     @out_bad
@syn_range_ok: ldx #21
        lda     #0
@syn_z:  sta     K_PMLI_XFER_BUF,x
        dex
        bpl     @syn_z
        lda     K_PML_GFI_PARMS+7
        cmp     #$0D
        beq     @syn_dir
        ldx     #$21            ; S_IFCHR
        ldy     #$B6            ; 0666
        lda     K_PML_GFI_PARMS+7
        cmp     #$0B
        bne     @syn_put
        ldx     #$61            ; S_IFBLK
        bra     @syn_put
@syn_dir: ldx    #$41            ; S_IFDIR
        ldy     #$FF            ; 0777
@syn_put: sty    K_PMLI_XFER_BUF+2
        stx     K_PMLI_XFER_BUF+3
        lda     #1
        sta     K_PMLI_XFER_BUF+14
        lda     #1
        sta     K_PMLI_XFER_BUF+8
        lda     K_PML_GFI_PARMS+7
        cmp     #$0D
        bne     @syn_copy
        lda     #2
        sta     K_PMLI_XFER_BUF+8
@syn_copy: jmp   @copy_out
