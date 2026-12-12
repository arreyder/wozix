; vfsmaux.s -- A2-587: the maux-side glue that serves a read-only Minix v2
; mount from the Bank-59 VFS. Assembled with the A2-568/A2-580 no-LC pieces
; (vfsp1_asm.s, spblk.s, unchanged) into two raw files that the maux kernel
; (patch 0018) loads at boot:
;
;   VRES  -> Main $1000-$12FF, resident. Jump table + request block first,
;            then vfs_req / up_sp_* (vfsp1_asm.s CODE+DATA) and the
;            SmartPort call path (spblk.s CODE+DATA).
;   VBOOT -> Main $0800-$09FF, boot only (the reserved VFS bounce/boot area,
;            patch 0016). Runs once from the kernel's VFS_BOOT, before the
;            bounce buffer is ever used for SmartPort blocks.
;
; Kernel ABI (fixed addresses, kernel side inc/vfs.equ):
;   $0800 VBOOT entry   A/X = the kernel's VFS_END (binding check). Loads VRES and
;                       B59VFS (relative to the ProDOS prefix, which is the
;                       boot directory at KSEG_BOOT time), installs the
;                       page-1 windows, finds SmartPort, reads unit 2's
;                       block count and stages a READ-ONLY VFS_MOUNT in
;                       VREQ. C=1 + A = stage<<4 | detail on failure.
;   $1000 VSEG_REQ      A = the kernel's current $C073 bank (the kernel has
;                       set K_NOSWITCH; this clears it on the way out). Swaps VREQ
;                       with Main $BF10-$BF1F (ProDOS DEVADR, which the
;                       Bank-59 image reads its mailbox from), calls
;                       vfs_call, swaps back. Out: VREQ = the reply,
;                       C/A = the translated VFS error byte (0 = OK).
;   $1003 VSEG_NEW      A = opcode: VREQ zeroed, VREQ[0] = A.
;   $1006 VSEG_PATH     Y = VH_OPEN / VH_GFI: the /mnt/MINIX path ops
;                       (kernel VFS_HOOK contract, see vfs_path below).
;   $1009 VREQ          16-byte request/reply block (vfs_disp.h MXM_*).
;
; vfs_path calls kernel routines and touches kernel cells by address:
; kbind.inc is GENERATED from the patched kernel's merlin32 listing by
; scripts/build-maux-vfs.sh. The kernel hands VBOOT its VFS_END (above
; every symbol bound here); VBOOT refuses to mount unless it equals the bound value,
; so a VRES built against another kernel can never run.
;
; The DEVADR swap: maux runs with ProDOS resident, so the image's fixed
; Main mailbox $BF10 is ProDOS's slot/drive vector table. Nothing calls
; ProDOS while a request is in flight (SmartPort upcalls go straight to the
; firmware), so the 16 bytes are exchanged out and back around vfs_call.
; This keeps the Bank-59 image byte-identical to the integration line.

        .setcpu "65SC02"
        .include "../vfsp1.inc"
        .include "../spblk.inc"
        .include "kbind.inc"
        .include "gfiblk.inc"

        .import vfs_p1_install, p1_vtab_src, vfs_cur_bank
        .import sp_vfs_unit
        .export COPYOUT_ENTRY

; vfsp1_asm.s takes COPYOUT_ENTRY for its vector table: bound from the
; kernel listing (kbind.inc: K_COPYOUT), checked through VFS_END at boot.
COPYOUT_ENTRY = K_COPYOUT

MLI        = $BF00
RWBANK     = $C073
CLR80STORE = $C000
SET80STORE = $C001
RAMWRTOFF  = $C004
RAMWRTON   = $C005
RD80STORE  = $C018
RDRAMRD    = $C013
RDRAMWRT   = $C014
RDALTZP    = $C016
RDPAGE2    = $C01C
PAGE2OFF   = $C054
PAGE2ON    = $C055

IOBUF      = $A800      ; kernel io_buffer pool slot 0 (free at KSEG_BOOT)
XFER       = $B800      ; kernel xfer buffer (free at KSEG_BOOT)
VFS_UNIT   = 2          ; SmartPort unit of the Minix image (2nd card unit)
B59_DEST   = BANK59_ENTRY

VFS_MOUNT  = $01
VFSOP_OPEN = $02
VFSOP_STAT = $0B          ; vfs_disp.h VFS_STAT
VK_MNT     = 3          ; inc/proc.const.equ VR_TAB kinds
VK_VFS     = 4
OFT_VFS    = 5          ; inc/mm.annex2.equ
OFT_SLOT_MRK = 65       ; inc/proc.const.equ
MLI_GFI_ACC  = 3
MLI_GFI_RLEN = 15
P_PTR3     = $D4        ; kernel zero page (inc/proc.const.equ)

; zero page: two pointers inside $00-$1F, which the kernel never uses
; (entry.s keeps clear of the ROM/Monitor range) and which the Bank-59
; entry saves/restores around every downcall anyway.
zsrc = $16
zdst = $18

; ================================================================ VRES
        .segment "VHDR"
VSEG_REQ:  jmp vfs_req
VSEG_NEW:  jmp vfs_new
VSEG_PATH: jmp vfs_path
VREQ:      .res 16
gap_cpy:   .res 6              ; scratch after the fixed request block
gap_bank = vfs_cur_bank        ; VSEG_REQ saves the process bank before entry
        .assert * = $101F, lderror, "page-1 gap address"
        .include "../irq-gap.inc"

        .segment "CODE"
; vfs_req does vfs_call's job inline (A2-603): the kernel always calls with
; I=1 and D=0, so there is no P to save, and the 80STORE/PAGE2 state goes to
; a cell -- the downcall runs 4 bytes shallower than jsr vfs_call (its
; return address + php + pha), which is what the IRQ that lands in the
; SmartPort firmware stacks on top of.
vfs_req:
        sta vfs_cur_bank
        bit RDALTZP
        bmi @state
        bit RDRAMRD
        bmi @state
        bit RDRAMWRT
        bmi @state
        jsr swap
        sei
        cld
        lda #0
        bit RD80STORE
        bpl :+
        ora #$80
        bit RDPAGE2
        bpl :+
        ora #$40
        sta PAGE2OFF            ; memory select only (80STORE on)
:       sta vr_80st
        sta CLR80STORE
        lda #RW_VFS_BANK
        sta RWBANK
        jsr P1_AUXCALL
        sta vr_err
        lda vfs_cur_bank
        sta RWBANK
        lda vr_80st
        bpl :+
        sta SET80STORE
        asl a
        bpl :+
        sta PAGE2ON
:       jsr swap
        lda vr_err
        cmp #1                  ; C = (error byte <> 0)
        bra @out
@state: lda #$F2
        sec
@out:   stz K_NOSWITCH          ; the kernel's VFS_GO tail-calls here
        ora #0                  ; (lab 0019): A/Z/C = the error byte
        rts

vfs_new:
        ldx #15
:       stz VREQ,x
        dex
        bpl :-
        sta VREQ
        rts

swap:   ldx #15
:       lda VREQ,x
        ldy RW_MBOX,x
        sta RW_MBOX,x
        tya
        sta VREQ,x
        dex
        bpl :-
        rts


; ---------------------------------------------------------------- vfs_path
; Y = VH_OPEN (0) or VH_GFI (1). The kernel's virtual path is in
; PRC_PATHBUF at slot PRC_PATH_DST (VR_PEND set for a typed "/..." path).
; /mnt/MINIX[/...] is matched by two VR_LOOKs: kind VK_MNT, then the kind
; VK_VFS row "MINIX" (vroot.s). The remainder, NUL-terminated in place
; ("/" for the mount point itself), is the mount-relative Minix path.
; Exits (PRC_DEVOPEN / PRC_GFI contracts):
;   C=1                 not a /mnt/MINIX path
;   C=0, A=0 (Z=1)      error posted through PRC_FAIL_A
;   C=0, A<>0 (Z=0)     OPEN: A = OFT index of a new OFT_VFS entry
;                       GFI:  PML_GFI_PARMS result fields filled
vfs_path:
        sty vp_op
        lda K_VR_PEND
        beq @no
        ldx K_PRC_PATH_DST
        lda K_PRC_PATHBUF,x
        clc
        adc K_PRC_PATH_DST
        sta vp_last
        tay
        inx
        inx
        jsr K_VR_LOOK
        bcs @no
        cmp #VK_MNT
        bne @no
        ldx K_VR_END
        inx
        ldy vp_last
        jsr K_VR_LOOK
        bcs @no
        cmp #VK_VFS
        beq @ours
@no:    sec
        rts
@ours:  ldy vp_last
        iny                     ; one past the last char
        cpy K_VR_END
        bne :+
        lda #'/'                ; the mount point itself
        sta K_PRC_PATHBUF,y
        iny
:       lda #0
        sta K_PRC_PATHBUF,y
        lda K_VR_END
        clc
        adc #<K_PRC_PATHBUF
        sta vp_ptr
        lda #>K_PRC_PATHBUF
        adc #0
        sta vp_ptr+1
        lda #VFSOP_STAT         ; both ops start with a STAT
        jsr preq0               ; (no preq frame: A2-603 stack depth)
        jsr K_VFS_GO
        bne fail
        lda vp_op
        beq vp_ro               ; OPEN: any intent opens read-write
        jmp gfi                 ; (A2-625: the mount is read-write)
fail:   jsr K_PRC_FAIL_A
        lda #0
        clc
        rts
vp_ro:  ldx #2
:       lda VREQ+6,x            ; the size, for GET_EOF
        sta vp_eof,x
        dex
        bpl :-
        lda #VFSOP_OPEN
        jsr preq0
        lda #3                  ; MXM_FLAGS = read + write (A2-625)
        sta VREQ+15
        jsr K_VFS_GO
        bne fail
        lda VREQ+1
        ora #$80                ; never a ProDOS refnum (1-8)
        sta K_P_TMP
        stz K_PRC_IOBUF_ID      ; IOBUF 0: no io_buffer behind it
        jsr K_PALOBJ_FILE
        bcc @obj
        lda K_P_TMP             ; OFT full (error posted): give the
        jsr K_VFS_CLSA          ; Bank-59 fd back
        lda #0
        clc
        rts
@obj:   tax
        lda #OFT_VFS
        sta K_OFT_TYPE,x
        jsr K_PRC_OFT_SLOTP     ; P_PTR3 = the slot (X kept)
        ldy #OFT_SLOT_MRK+2     ; EOF in the slot's mark bytes
        phx
        ldx #2
:       lda vp_eof,x
        sta (P_PTR3),y
        dey
        dex
        bpl :-
        pla
        clc
        rts

; GET_FILE_INFO from the STAT reply: access $C3 (A2-625: destroy, rename,
; write, read -- the mount is read-write), DIR $0F/$0D, else
; BIN $06 (any x bit) or TXT $04 as a seedling, blocks = size/512+1, no
; dates (the STAT reply carries no mtime).
gfi:    ldx #MLI_GFI_RLEN-1
:       stz K_PML_GFI_PARMS+MLI_GFI_ACC,x
        dex
        bpl :-
        lda #$C3
        sta K_PML_GFI_PARMS+MLI_GFI_ACC
        ldx #$0D
        ldy #$0F
        lda VREQ+1              ; is_dir
        bne @put
        ldx #$01
        ldy #$04
        lda VREQ+10             ; mode: any x bit -> BIN
        and #$49
        beq @put
        ldy #$06
@put:   sty K_PML_GFI_PARMS+MLI_GFI_ACC+1
        stx K_PML_GFI_PARMS+MLI_GFI_ACC+4
        GFI_BLOCKS VREQ+7, VREQ+8, K_PML_GFI_PARMS+MLI_GFI_ACC+5, K_PML_GFI_PARMS+MLI_GFI_ACC+6
        lda #1                  ; Z=0: filled
        clc
        rts

preq0:  jsr vfs_new
        lda vp_ptr
        sta VREQ+2
        lda vp_ptr+1
        sta VREQ+3
        rts

        .segment "DATA"
vr_80st: .byte 0
vr_err:  .byte 0
vp_op:   .byte 0
vp_last: .byte 0
vp_ptr:  .word 0
vp_eof:  .res 3

; ================================================================ VBOOT
        .segment "VBOOT"
vboot:
        cmp #<K_VFS_END        ; the binding check
        bne @bind
        cpx #>K_VFS_END
        beq :+
@bind:  lda #$60
        sec
        rts
:
        ; 1. VRES (3 pages) to $1000
        lda #<s_vres
        ldx #>s_vres
        jsr fopen
        bcc :+
        jmp @f1
:
        lda #<$1000
        sta rd_buf
        lda #>$1000
        sta rd_buf+1
        lda #<$0300
        sta rd_req
        lda #>$0300
        sta rd_req+1
        jsr fread
        php
        jsr fclose
        plp
        bcc :+
        jmp @f1
:
        ; 2. B59VFS to bank 59 at $0200, 512 B per read via XFER
        lda #<s_b59
        ldx #>s_b59
        jsr fopen
        bcc :+
        jmp @f2
:
        lda #<B59_DEST
        sta dst
        lda #>B59_DEST
        sta dst+1
@chunk: lda #<XFER
        sta rd_buf
        lda #>XFER
        sta rd_buf+1
        stz rd_req
        lda #2
        sta rd_req+1
        jsr fread
        bcc @copy
        cmp #$4C                ; EOF: done
        beq @eof
        jsr fclose
        jmp @f2
@copy:  jsr b59put
        lda rd_tr+1             ; a short read was the last one
        cmp #2
        beq @chunk
@eof:   jsr fclose
        ; 3. page-1 windows from the image
        jsr vfs_p1_install
        lda #$30
        bcs @fail
        ; 4. SmartPort + the data unit's block count
        lda #VFS_UNIT
        sta sp_vfs_unit
        jsr sp_find
        lda #$40
        bcs @fail
        lda #<XFER
        sta sp_buf
        lda #>XFER
        sta sp_buf+1
        lda #VFS_UNIT
        ldx #0
        jsr sp_status
        lda #$50
        bcs @fail
        ; 5. stage the read-only MOUNT (ref 0 = ro, D0 = block count)
        lda #VFS_MOUNT
        jsr vfs_new
        lda XFER+1
        sta VREQ+6
        lda XFER+2
        sta VREQ+7
        lda XFER+3
        sta VREQ+8
        clc
        rts
@f1:    lda #$10
        bra @fail
@f2:    lda #$20
@fail:  sec
        rts

; b59put: copy the whole 512-byte XFER chunk to bank 59 at (dst), dst += 512.
; The last chunk also copies stale XFER bytes past the image end, which
; stays far below the image ceiling (BANK59_IMAGE_END_MAX $B7D0). Main code,
; RAMWRT only (writes go to bank 59, reads/fetches stay Main); 80STORE is
; forced off so $0400-$07FF follows RAMWRT too.
b59put: php
        sei
        lda #0
        bit RD80STORE
        bpl :+
        lda #$80
:       pha
        sta CLR80STORE
        lda #RW_VFS_BANK
        sta RWBANK
        lda dst
        sta zdst
        lda dst+1
        sta zdst+1
        lda #>XFER
        sta zsrc+1
        stz zsrc
        ldx #2
        ldy #0
        sta RAMWRTON
@pg:
:       lda (zsrc),y
        sta (zdst),y
        iny
        bne :-
        inc zsrc+1
        inc zdst+1
        dex
        bne @pg
        sta RAMWRTOFF
        lda zdst+1
        sta dst+1
        lda vfs_cur_bank
        sta RWBANK
        pla
        bpl :+
        sta SET80STORE
:       plp
        rts

; fopen: A/X = length-prefixed path. C=1 on error.
fopen:  sta op_path
        stx op_path+1
        jsr MLI
        .byte $C8
        .word op_parm
        bcs :+
        lda op_ref
        sta rd_ref
        sta cl_ref
:       rts
fread:  jsr MLI
        .byte $CA
        .word rd_parm
        rts
fclose: jsr MLI
        .byte $CC
        .word cl_parm
        rts

op_parm: .byte 3
op_path: .word 0
         .word IOBUF
op_ref:  .byte 0
rd_parm: .byte 4
rd_ref:  .byte 0
rd_buf:  .word 0
rd_req:  .word 0
rd_tr:   .word 0
cl_parm: .byte 1
cl_ref:  .byte 0
dst:     .word 0
s_vres:  .byte 4, "VRES"
s_b59:   .byte 6, "B59VFS"

