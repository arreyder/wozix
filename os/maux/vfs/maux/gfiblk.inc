; gfiblk.inc -- A2-614 (N4): GET_FILE_INFO blocks_used from a STAT size.
; blocks = size/512 + 1 for a 24-bit size (mid, hi = size bits 8-15 and
; 16-23). The +1 carries into the high byte: sizes 130,560-131,071 B
; give size/512 = $00FF and used to report 0 blocks. Clobbers A and X.
; Shared by vfsmaux.s (gfi) and tests/vfs-gfi (sim65).
.macro GFI_BLOCKS mid, hi, dlo, dhi
        lda hi
        lsr a
        tax
        lda mid
        ror a
        inc a
        bne :+
        inx
:       sta dlo
        stx dhi
.endmacro
